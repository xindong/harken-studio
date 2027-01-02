#pragma once

#include "../Engine.h"
#include "../HarkenApiInternal.h"
#include "../playback/ChildHandoff.h"
#include "../playback/FrontierOwnership.h"
#include "../playback/InitialAttempts.h"
#include "../playback/InitialFrontier.h"
#include "../playback/PreparationContracts.h"
#include "../schedule/LeafPreparation.h"
#include "../schedule/MaterializedSchedule.h"
#include "ContainerSelection.h"
#include "FrontierPath.h"
#include "TraversalPlan.h"

namespace harken_api {

template <typename Visitor>
bool VisitPreparedQueueFutureCommands(harken::Engine& engine,
    const harken::EngineActionPlayScratch& parent, Visitor&& visit) noexcept {
    const auto append = [&](const harken::EngineActionPlayScratch& future) noexcept {
        for (std::uint32_t index = 0; index < future.queueSuccessorVoiceStartCount; ++index) {
            const auto& prepared = future.queueSuccessorVoiceStarts[index];
            if (!harken::ValidatePreparedTimelineVoiceStartRoutingV1(engine, prepared)) return false;
            for (std::uint32_t i = 0; i < prepared.commandCount; ++i)
                if (!visit(prepared.commands[i])) return false;
        }
        for (std::uint32_t i = 0; i < future.queueSourceCommandCount; ++i)
            if (!visit(future.queueSourceCommands[i])) return false;
        return true;
    };
    if (!append(parent)) return false;
    const auto parentSlot = engine.actionPlayScratch.IndexOf(parent);
    for (std::uint32_t index = 0; index < parent.queueFutureAttemptCount; ++index) {
        const auto* future = FindFrontierAttempt(engine, parent.storage.queueFutureAttempts[index]);
        if (future == nullptr || !future->queueFutureExecution ||
            future->queueFutureParent.slot != parentSlot ||
            future->queueFutureParent.generation != parent.storage.generation || !append(*future)) return false;
    }
    return true;
}

template <typename WorldView>
bool PrepareScheduledQueueChildPath(harken::Engine& engine,
    harken::EngineActionPlayScratch& scratch, harken::EnginePlayableServiceRow& row,
    const WorldView& world, std::uint32_t ordinal,
    harken::PlayableRefV1& terminal, harken::PlayableInstanceHandle& parent,
    std::uint64_t& parentEpoch) noexcept {
    if (terminal.kind != harken::PlayableKindV1::Container) return true;
    PreparedFrontierPath path{};
    if (row.containerInstanceCount > row.containerInstances.size()) return false;
    const auto owner = std::find(row.containerInstances.begin(),
        row.containerInstances.begin() + row.containerInstanceCount, row.ownerInstance);
    if (owner == row.containerInstances.begin() + row.containerInstanceCount) return false;
    const auto prefix = static_cast<std::uint32_t>(owner - row.containerInstances.begin()) + 1u;
    if (prefix >= path.path.size() || prefix > row.selectionCount) return false;
    std::copy_n(row.selectionPath.begin(), prefix, path.path.begin());
    std::copy_n(row.selectedChildOrdinals.begin(), prefix, path.ordinals.begin());
    std::copy_n(row.containerInstances.begin(), prefix, path.containers.begin());
    path.path[prefix - 1u].childOrdinal = ordinal;
    path.ordinals[prefix - 1u] = ordinal;
    path.selectionCount = prefix;
    const auto child = terminal;
    harken::PlayableRefV1 staticTerminal{};
    if (!ResolveStaticQueueChildTerminal(world, child, &staticTerminal,
            static_cast<std::uint32_t>(path.path.size()) - prefix)) return false;
    auto& tree = scratch.playableTreeExecutor;
    for (std::uint32_t depth = 0; terminal.kind == harken::PlayableKindV1::Container; ++depth) {
        const auto* program = FindVariableControlNestedContainer(world, terminal);
        if (program == nullptr) return false;
        path.containers[prefix + depth] = parent;
        path.ordinals[prefix + depth] = program->children[0].stableChildOrdinal;
        path.path[prefix + depth] = MakeContainerSelectionPathNode(
            program->containerStableId, program->children[0].stableChildOrdinal);
        path.adoptedSelectionCount = prefix + depth + 1u;
        if (!tree.PrepareContainer(engine.playableInstances, engine.containerPlayback, parent,
                parentEpoch, program->containerStableId, program->programSemanticFingerprint,
                static_cast<std::uint8_t>(program->mode), 1)) return false;
        terminal = program->children[0].playable;
        const auto kind = terminal.kind == harken::PlayableKindV1::Sound ? harken::PlayableKind::Sound :
            terminal.kind == harken::PlayableKindV1::Track ? harken::PlayableKind::Track :
            terminal.kind == harken::PlayableKindV1::Segment ? harken::PlayableKind::Segment :
            harken::PlayableKind::Container;
        if (!tree.PrepareInstance(engine.playableInstances, kind, parent)) return false;
        const auto slot = tree.InstanceReservationCount() - 1u;
        parent = tree.PreparedInstanceHandle(slot);
        parentEpoch = tree.PreparedInstanceEpoch(slot);
        ObservePreparedContent(engine, tree, parent, MonitorContentFor(world, terminal));
    }
    // A standalone Queue binds these instances to its own program bank. Only a
    // parented Queue promotes members through a separate frontier service.
    if (!row.parentService.Valid()) return true;
    const auto authority = [&]() {
        if constexpr (std::is_same_v<WorldView, harken::PackPlaybackView>) return harken::PlayableExecutionAuthority::Pack(world);
        else return harken::PlayableExecutionAuthority::Current(world);
    }();
    const auto fingerprint = [&]() {
        if constexpr (std::is_same_v<WorldView, harken::PackPlaybackView>) return world.WorldSemanticFingerprint();
        else return world.identity.runtimeSemanticFingerprint;
    }();
    if (!PrepareFrontierContainerPath(engine, scratch, row, authority, world, child, row.ownerInstance,
            row.ownerEpoch, fingerprint, 0, row.ticket, row.QueuePayload().queueCompletionFrame, 0, path)) return false;
    auto* resource = engine.ResolvePlayableService(path.resourceService);
    if (resource == nullptr || resource == &row || !path.rootService.Valid()) return false;
    resource->activeLeafInstance = parent;
    scratch.frontierResourceService = path.resourceService;
    for (std::uint32_t index = 0; index < scratch.frontierServiceCount; ++index) {
        auto* service = engine.ResolvePlayableService(scratch.storage.frontierServices[index].service);
        if (service == nullptr) return false;
        service->phase = harken::EnginePlayableStartPhase::AwaitingArmAck;
        service->pendingFutureCount = 1;
        service->startFrame = row.QueuePayload().queueCompletionFrame;
    }
    return true;
}

template <typename PreparationIdentity>
bool PrepareInitialScheduleReadCuts(harken::Engine& engine,
    harken::EngineActionPlayScratch& root, const PreparationIdentity& issue) noexcept {
    return VisitInitialScheduleAttempts(engine, root, [&](auto& attempt) noexcept {
        auto& storage = attempt.storage;
        const bool nativeForest = attempt.initialNativeForestOwner.Valid();
        auto* forest = nativeForest ? ResolveInitialNativeQueueForest(engine, attempt) : nullptr;
        if (nativeForest && (forest == nullptr ||
            (root.initialNativeForestOwner.Valid() && forest != &root))) return false;
        if (!storage.initialVariableCut.Valid() || (!nativeForest && !OwnsScheduledSelectionReadCut(attempt))) return true;
        if (attempt.initialForestCancellationSealed) return false;
        if constexpr (std::is_same_v<PreparationIdentity, harken::LogicCommitCoordinator::PreparedIssue>) {
            if (!engine.logicCommits.IsOriginalPreparedIssueFor(issue)) return false;
        } else if (!issue.HasPreparation()) return false;

        if (storage.initialVariableService != &engine.variables) return false;
        // A signal-driven Queue can enter a Track or Segment directly. Its
        // continuation owns the read frame even when no container selection was made.
        auto frame = storage.initialSelection.executeFrame;
        if (forest == &attempt && IsInitialQueueRootForest(engine, attempt)) {
            // Immediate Action selection has no authored deadline. Its descendant
            // bindings borrowed the Queue's admitted frame when capturing this cut.
            frame = attempt.row->startFrame;
        } else if (!storage.initialSelection.BoundFor(storage.generation)) {
            const auto* successor = attempt.continuationScheduleChild.get();
            if (forest != &attempt || attempt.initialQueueSignalAdmission == nullptr || attempt.row == nullptr ||
                successor == nullptr || (successor->content.kind != harken::PlayableKindV1::Track &&
                successor->content.kind != harken::PlayableKindV1::Segment) ||
                attempt.continuationOrder.executeFrame != attempt.row->startFrame) return false;
            frame = attempt.continuationOrder.executeFrame;
        }
        // The VC factory has already prepared and published its own cut. Queue
        // and ordinary shared cuts remain capturing until their forest is complete.
        if (!attempt.variableControl && !engine.variables.PrepareActionReadCutSources(
                engine, storage.initialVariableCut, issue)) return false;
        return engine.variables.PublishReadCut(storage.initialVariableCut, frame) != harken::VariableReadCutStatus::Failed;
    });
}

template <typename WorldView>
bool PrepareInitialFrontierPathServices(harken::Engine& engine,
    harken::EngineActionPlayScratch& scratch, harken::EnginePlayableServiceRow& row,
    const harken::PlayableExecutionAuthority& authority, const WorldView& world,
    std::uint64_t worldFingerprint, std::uint64_t callerSeed,
    std::uint64_t ticket, std::uint64_t startFrame, QueueActionInitialization action = {}) noexcept {
    PreparedFrontierPath path{};
    path.path = row.selectionPath;
    path.ordinals = row.selectedChildOrdinals;
    path.containers = row.containerInstances;
    path.adoptedSelectionCount = row.containerInstanceCount;
    if (!PrepareFrontierContainerPath(engine, scratch, row, authority, world,
            row.root, 0, 0, worldFingerprint, callerSeed, ticket, startFrame, 0, path, false, action) ||
        (path.terminal.kind != harken::PlayableKindV1::Sound &&
         path.terminal.kind != harken::PlayableKindV1::Track &&
         path.terminal.kind != harken::PlayableKindV1::Segment) || !path.rootService.Valid()) return false;
    auto* resource = engine.ResolvePlayableService(path.resourceService);
    if (resource == nullptr) return false;
    resource->activeLeafInstance = row.activeLeafInstance;
    scratch.frontierInitialChild = path.rootService;
    scratch.frontierResourceService = path.resourceService;
    return true;
}

template <typename Visitor>
bool VisitNativeTransitionQueueResources(harken::Engine& engine,
    harken::EngineActionPlayScratch& root, Visitor&& visit) noexcept {
    return VisitInitialScheduleAttempts(engine, root, [&](auto& initial) noexcept {
        if (initial.queueFutureAttemptCount > initial.storage.queueFutureAttempts.size() ||
            !visit(initial)) return false;
        for (std::uint32_t i = 0; i < initial.queueFutureAttemptCount; ++i) {
            auto* future = FindFrontierAttempt(engine, initial.storage.queueFutureAttempts[i]);
            if (future == nullptr || !future->queueFutureExecution ||
                FindFrontierAttempt(engine, future->queueFutureParent) != &initial || !visit(*future)) return false;
        }
        return true;
    });
}

} // namespace harken_api
