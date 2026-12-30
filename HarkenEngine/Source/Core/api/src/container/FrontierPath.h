#pragma once

#include "../Engine.h"
#include "../HarkenApiInternal.h"
#include "../PlayableRuntime.h"
#include "../playback/ChildHandoff.h"
#include "../playback/FrontierOwnership.h"
#include "../playback/InitialFrontier.h"
#include "../playback/PreparationContracts.h"
#include "../playback/ServicePreparation.h"
#include "../schedule/LeafPreparation.h"
#include "../schedule/MaterializedSchedule.h"
#include "TraversalPlan.h"

namespace harken {

class PreparedQueueProjection {
public:
    explicit PreparedQueueProjection(harken::Engine& engine) noexcept : engine_(engine) {
        if (!engine_.queueProjectionInUse) {
            engine_.queueProjectionInUse = true;
            engine_.queueProjectionCount = 0;
            owned_ = true;
        }
    }
    ~PreparedQueueProjection() {
        if (owned_) {
            engine_.queueProjectionCount = 0;
            engine_.queueProjectionInUse = false;
        }
    }
    PreparedQueueProjection(const PreparedQueueProjection&) = delete;
    PreparedQueueProjection& operator=(const PreparedQueueProjection&) = delete;

    bool Resolve(const harken::PlayableWorldViewV1& world,
                 const harken::PackPlaybackView* pack, std::uint64_t worldGeneration,
                 const harken::EnginePlayableServiceRow& row,
                 const harken::ContainerProgramViewV3& program,
                 const harken::RandomQueueSeedContext& seed,
                 const harken::EffectiveQueueState& current,
                 harken::EffectiveQueueState* next, bool allowElision = true) noexcept;

    const harken::EffectiveQueueState& Previous() const noexcept { return previous_; }
    const ResolvedQueueResetProjection& Resolved() const noexcept { return resolved_; }

private:
    harken::Engine& engine_;
    harken::EffectiveQueueState previous_{};
    ResolvedQueueResetProjection resolved_;
    bool owned_ = false;
};

} // namespace harken

namespace harken_api {

using harken::PreparedQueueProjection;

struct QueueTransitionSourceSet {
    std::array<VnVoiceHandle, harken::kMaxKnownScheduleLeaves> renderHandles{};
    std::array<harken::TimelineSemanticTarget,
               harken::kMaxKnownScheduleLeaves> targets{};
    std::uint32_t count = 0;
};

struct PreparedFrontierPath {
    std::array<harken::SelectionPathNodeV1, harken::kSelectionPathNodeCapacity> path{};
    std::array<std::uint32_t, harken::kSelectionPathNodeCapacity> ordinals{};
    std::array<harken::PlayableInstanceHandle, harken::kSelectionPathNodeCapacity> containers{};
    std::uint32_t selectionCount = 0;
    std::uint32_t firstNewDepth = 0;
    harken::PlayableInstanceHandle terminalParent = 0;
    std::uint64_t terminalParentEpoch = 0;
    harken::PlayableRefV1 terminal{};
    const harken::ContainerChildProgramViewV2* terminalChild = nullptr;
    harken::EnginePlayableServiceReference rootService{};
    harken::EnginePlayableServiceReference resourceService{};
    std::uint32_t adoptedSelectionCount = 0;
    bool queueOwnsSource = false;
};

template <typename WorldView>
bool PrepareFrontierContainerPath(harken::Engine&, harken::EngineActionPlayScratch&,
    harken::EnginePlayableServiceRow&, const harken::PlayableExecutionAuthority&, const WorldView&,
    const harken::PlayableRefV1&, harken::PlayableInstanceHandle, std::uint64_t, std::uint64_t,
    std::uint64_t, std::uint64_t, std::uint64_t, std::uint64_t, PreparedFrontierPath&, bool = false,
    QueueActionInitialization = {}) noexcept;

template <typename WorldView>
bool ResolveStaticQueueChildTerminal(const WorldView& world,
    harken::PlayableRefV1 current, harken::PlayableRefV1* terminal,
    std::uint32_t capacity = harken::kSelectionPathNodeCapacity) noexcept {
    for (std::uint32_t depth = 0; current.kind == harken::PlayableKindV1::Container; ++depth) {
        const auto* program = FindVariableControlNestedContainer(world, current);
        if (depth >= capacity || program == nullptr || program->childCount != 1 ||
            program->children == nullptr ||
            (program->mode != harken::ContainerModeV1::Random &&
             program->mode != harken::ContainerModeV1::Sequence) ||
            ReadPlayableLoopCount(world, current.stableId) != 1) return false;
        current = program->children[0].playable;
    }
    *terminal = current;
    return true;
}

QueueContinuationPrepareStatus PrepareQueueContinuation(
    harken::Engine& engine, const harken::PlayableWorldViewV1& world,
    const harken::ContainerProgramViewV3& program,
    harken::EnginePlayableServiceRow& row,
    harken::RetiredQueueSourceProof retiredSource = {}) noexcept;

template <typename WorldView>
bool PrepareFrontierContainerPath(
    harken::Engine& engine, harken::EngineActionPlayScratch& scratch,
    harken::EnginePlayableServiceRow& parentService,
    const harken::PlayableExecutionAuthority& authority, const WorldView& world,
    const harken::PlayableRefV1& child, harken::PlayableInstanceHandle parent,
    std::uint64_t parentEpoch, std::uint64_t worldFingerprint,
    std::uint64_t callerSeed, std::uint64_t ticket, std::uint64_t startFrame,
    std::uint64_t loopIteration, PreparedFrontierPath& result,
    bool stopBeforeVariableControl, QueueActionInitialization action) noexcept {
    auto& workspace = engine.frontierExpansion;
    const bool adopted = result.adoptedSelectionCount != 0;
    if (workspace.occupied || !workspace.nodes.ConstructThrough(1u) || (!adopted && (parent == 0 || parentEpoch == 0)) ||
        result.selectionCount >= result.path.size()) return false;
    const auto parentView = engine.playableInstances.Classify(parent);
    if (!adopted && (!parentView.live || parentView.scheduleEpoch != parentEpoch)) return false;
    workspace.occupied = true;
    workspace.count = 1;
    struct ReleaseWorkspace {
        harken::EngineFrontierExpansionScratch& value;
        ~ReleaseWorkspace() { value.count = 0; value.occupied = false; }
    } release{workspace};
    workspace.nodes[0] = {};
    workspace.nodes[0].authored = child;
    workspace.nodes[0].parent = parent;
    workspace.nodes[0].parentEpoch = parentEpoch;
    workspace.nodes[0].depth = result.selectionCount;
    workspace.nodes[0].service = PlayableServiceReference(parentService);
    result.firstNewDepth = result.selectionCount;
    for (std::uint32_t index = 0; index < workspace.count; ++index) {
        auto& node = workspace.nodes[index];
        if (node.authored.kind != harken::PlayableKindV1::Container) {
            result.terminal = node.authored;
            result.terminalParent = node.parent;
            result.terminalParentEpoch = node.parentEpoch;
            result.resourceService = node.service;
            break;
        }
        if (node.depth >= result.path.size()) return false;
        const harken::ContainerProgramViewV3* program = nullptr;
        if (!ResolveSharedContainerProgram(authority, world, node.authored, &program) || program == nullptr)
            return false;
        if (!adopted && stopBeforeVariableControl && program->mode == harken::ContainerModeV1::VariableControl) {
            result.terminal = node.authored;
            result.terminalParent = node.parent;
            result.terminalParentEpoch = node.parentEpoch;
            result.resourceService = node.service;
            break;
        }
        const bool queue = program->mode == harken::ContainerModeV1::SequenceQueue ||
            program->mode == harken::ContainerModeV1::RandomQueue;
        const bool control = adopted && program->mode == harken::ContainerModeV1::VariableControl;
        if (!queue && !control && program->mode != harken::ContainerModeV1::Sequence &&
            program->mode != harken::ContainerModeV1::Random) return false;
        auto& tree = scratch.playableTreeExecutor;
        if (adopted) {
            if (node.depth >= result.adoptedSelectionCount) return false;
            node.instance = result.containers[node.depth];
            if (node.depth == 0 && node.instance == parentService.ownerInstance)
                node.instanceEpoch = parentService.ownerEpoch;
            else {
                for (std::size_t slot = 0; slot < tree.PreparedInstanceCensusCount(); ++slot) {
                    const auto* token = tree.PreparedInstanceCensusToken(slot);
                    if (token != nullptr && token->Valid() && token->Handle() == node.instance &&
                        token->Parent() == node.parent) node.instanceEpoch = token->ScheduleEpoch();
                }
                const auto& future = scratch.variableControlNestedQueueSuccessor;
                if (future.Valid() && future.Handle() == node.instance && future.Parent() == node.parent)
                    node.instanceEpoch = future.ScheduleEpoch();
                for (const auto& token : scratch.variableControlChildren)
                    if (token.Valid() && token.Handle() == node.instance && token.Parent() == node.parent)
                        node.instanceEpoch = token.ScheduleEpoch();
            }
            if (node.instance == 0 || node.instanceEpoch == 0) return false;
        } else {
            if (!tree.PrepareInstance(engine.playableInstances, harken::PlayableKind::Container, node.parent)) return false;
            const auto instanceSlot = tree.InstanceReservationCount() - 1u;
            node.instance = tree.PreparedInstanceHandle(instanceSlot);
            node.instanceEpoch = tree.PreparedInstanceEpoch(instanceSlot);
        }
        ObservePreparedContent(engine, tree, node.instance, MonitorContentFor(world, node.authored));
        if (!adopted && !tree.PrepareContainer(engine.playableInstances, engine.containerPlayback,
                node.instance, node.instanceEpoch, program->containerStableId,
                program->programSemanticFingerprint, static_cast<std::uint8_t>(program->mode),
                ReadPlayableLoopCount(world, program->containerStableId))) return false;
        auto* serviceParent = engine.ResolvePlayableService(node.service);
        if (serviceParent == nullptr) return false;
        const bool adoptedRoot = adopted && node.depth == 0 && node.instance == parentService.ownerInstance;
        // The root Queue's bank can own a static one-shot path directly.
        // Keep its instance and selection records without a second service.
        if (result.queueOwnsSource && (adopted || queue || program->childCount != 1)) return false;
        auto* service = adoptedRoot || result.queueOwnsSource ? &parentService : nullptr;
        if (!adoptedRoot && adopted) {
            for (auto& existing : engine.playableServices) {
                if (existing.partition.Valid() && existing.ownerInstance == node.instance &&
                    existing.ownerEpoch == node.instanceEpoch && existing.actionPrepared &&
                    existing.invocation == parentService.invocation) {
                    service = &existing;
                    service->parentService = PlayableServiceReference(*serviceParent);
                    break;
                }
            }
        }
        if (service == nullptr) service = PrepareFrontierPathService(engine, scratch, *serviceParent,
            node.instance, node.instanceEpoch, *program);
        if (service == nullptr) return false;
        if (!result.queueOwnsSource) service->ordinaryLifecycleOwned = !control;
        node.service = PlayableServiceReference(*service);
        if (!adoptedRoot && !result.queueOwnsSource) {
            if (node.depth != 0) service->parentChildOrdinal = result.ordinals[node.depth - 1u];
            if (!result.rootService.Valid()) result.rootService = node.service;
            else if (!serviceParent->variableControlInstance.Valid())
                serviceParent->frontierChildService = node.service;
        }
        result.containers[node.depth] = node.instance;
        const harken::ContainerChildProgramViewV2* selected = nullptr;
        if (queue) {
            SharedInitialFrontier frontier{};
            const SharedInitialFrontierRequest request{
                {parentService.Invocation().worldGeneration, worldFingerprint,
                 parentService.root.stableId, parentService.Invocation().invocationEmitter, callerSeed, ticket, action},
                result.ordinals.data(), node.depth, engine.config.mixRate.SampleRate(),
                engine.config.maxKnownScheduleLeaves, harken::kSelectionPathNodeCapacity};
            const auto frontierStatus = PrepareSharedInitialFrontier(
                engine, world, node.authored, program, nullptr, request, &frontier);
            if ((frontierStatus != SharedInitialFrontierStatus::Ok && frontierStatus != SharedInitialFrontierStatus::ZeroWork) ||
                frontier.authoredChild == nullptr ||
                (!service->queueInstance.Valid() && !PrepareFrontierQueueMode(engine, scratch, *service, *program,
                    frontier.queue.frontier.initial, frontier.queue.frontier.resetInitial,
                    frontier.queue.frontier.next, frontier.queue.randomSeed,
                    frontier.queue.frontier.status == harken::QueueSequenceStepStatus::Successor, action))) return false;
            node.selectedOrdinal = frontier.queue.frontier.initial.currentChildOrdinal;
            selected = frontier.authoredChild;
            if (adopted && node.selectedOrdinal != result.ordinals[node.depth]) return false;
        } else if (adopted) {
            node.selectedOrdinal = result.ordinals[node.depth];
            if (!ResolveSharedContainerChild(authority, *program, node.selectedOrdinal, &selected) || selected == nullptr)
                return false;
        } else {
            if (scratch.selectionPlayCount >= scratch.selectionPlays.size()) return false;
            harken::SelectionMemoryKeyV1 key{};
            key.world = parentService.Invocation().worldGeneration;
            key.containerStableId = program->containerStableId;
            key.programSemanticFingerprint = program->programSemanticFingerprint;
            key.memoryScope = program->memoryScope;
            key.emitterSlot = program->memoryScope == harken::MemoryScopeV1::Global
                ? UINT32_MAX : static_cast<std::uint32_t>(parentService.Invocation().invocationEmitter);
            key.emitterGeneration = program->memoryScope == harken::MemoryScopeV1::Global
                ? 0 : static_cast<std::uint32_t>(parentService.Invocation().invocationEmitter >> 32);
            const auto slot = scratch.selectionPlayCount;
            auto& prepared = scratch.selectionPlays[slot];
            OrdinarySuccessorPath selectedPath;
            if (!BuildOrdinarySuccessorPath(engine, parentService, result.ordinals.data(), result.path.data(),
                    node.depth, selectedPath)) return false;
            if (PrepareSharedSelectionPlay(engine, key, program, worldFingerprint,
                    selectedPath.root.stableId,
                    selectedPath.seed == nullptr ? callerSeed : selectedPath.seed->derivedCallerSeed,
                    selectedPath.seed == nullptr ? ticket : selectedPath.seed->acceptedPostOrdinal,
                    selectedPath.count, selectedPath.nodes.data(),
                    node.depth == 0 ? 0 : result.ordinals[node.depth - 1u], ticket, slot,
                    startFrame, &prepared, &node.selectedOrdinal, loopIteration) !=
                    harken::SelectionMemoryStatusV1::Ok) return false;
            ++scratch.selectionPlayCount;
            auto& context = scratch.selectionOwnerContexts[slot];
            context = {&engine.selectionMemory, &prepared, false};
            if ((!stopBeforeVariableControl && !RegisterFrontierPreparedOwner(scratch, &context, ValidatePreparedSelectionOwner,
                    CommitPreparedSelectionOwner, CancelPreparedSelectionOwner)) ||
                !ResolveSharedContainerChild(authority, *program, node.selectedOrdinal, &selected) || selected == nullptr)
                return false;
        }
        result.path[node.depth] = MakeContainerSelectionPathNode(program->containerStableId, node.selectedOrdinal);
        result.ordinals[node.depth] = node.selectedOrdinal;
        result.selectionCount = node.depth + 1u;
        result.terminalChild = selected;
        if (workspace.count == UINT32_MAX || !workspace.nodes.ConstructThrough(workspace.count + 1u)) return false;
        auto& next = workspace.nodes[workspace.count++];
        next = {};
        next.parentIndex = index;
        next.parent = node.instance;
        next.parentEpoch = node.instanceEpoch;
        next.depth = node.depth + 1u;
        next.authored = selected->playable;
        next.service = node.service;
    }
    if (result.terminalParent == 0) return false;
    if (result.queueOwnsSource) return result.terminal.kind == harken::PlayableKindV1::Sound;
    for (std::uint32_t index = 0; index < workspace.count; ++index) {
        const auto& node = workspace.nodes[index];
        if (node.instance == 0) continue;
        auto* service = engine.ResolvePlayableService(node.service);
        if (service == nullptr) return false;
        service->selectionPath = result.path;
        if (!service->variableControlInstance.Valid()) {
            service->root = parentService.VariableControlPropertyRoot().stableId != VnObjectId{}
                ? parentService.VariableControlPropertyRoot() : parentService.root;
            service->selectedChildOrdinals = result.ordinals;
            service->selectionCount = result.selectionCount;
        }
        service->containerInstances = result.containers;
        service->containerInstanceCount = result.selectionCount;
        if (!adopted || (service != &parentService &&
                service != engine.ResolvePlayableService(result.resourceService)))
            service->activeLeafInstance = 0;
    }
    return true;
}

template <typename WorldView>
bool PrepareVariableControlChildFrontier(harken::Engine& engine, const WorldView& world,
    const harken::PlayableStartRequest& request, const harken::ContainerProgramViewV3& controlProgram,
    harken::EngineActionPlayScratch& scratch,
    harken::EnginePlayableServiceRow& row, const MaterializedScheduleLeaf& pathLeaf,
    harken::PlayableInstanceHandle leaf, std::uint64_t ticket, std::uint64_t startFrame) noexcept {
    if (pathLeaf.selectionCount < 2u || pathLeaf.selectionCount > harken::kSelectionPathNodeCapacity) return false;
    const auto authority = [&]() {
        if constexpr (std::is_same_v<WorldView, harken::PackPlaybackView>) return harken::PlayableExecutionAuthority::Pack(world);
        else return harken::PlayableExecutionAuthority::Current(world);
    }();
    const auto fingerprint = [&]() {
        if constexpr (std::is_same_v<WorldView, harken::PackPlaybackView>) return world.WorldSemanticFingerprint();
        else return world.identity.runtimeSemanticFingerprint;
    }();
    PreparedFrontierPath path{};
    const auto prefix = row.VariableControlPropertyRoot().stableId != VnObjectId{} ? row.selectionCount : 0u;
    if (prefix > path.path.size() - pathLeaf.selectionCount || prefix > row.containerInstanceCount) return false;
    path.adoptedSelectionCount = prefix + pathLeaf.selectionCount;
    std::copy_n(row.selectionPath.begin(), prefix, path.path.begin());
    std::copy_n(row.selectedChildOrdinals.begin(), prefix, path.ordinals.begin());
    std::copy_n(row.containerInstances.begin(), prefix, path.containers.begin());
    std::copy_n(pathLeaf.selectedOrdinals.begin(), pathLeaf.selectionCount, path.ordinals.begin() + prefix);
    auto current = leaf;
    for (std::uint32_t depth = pathLeaf.selectionCount; depth != 0; --depth) {
        const harken::PreparedPlayableInstance* token = nullptr;
        for (const auto& candidate : scratch.variableControlChildren)
            if (candidate.Valid() && candidate.Handle() == current) token = &candidate;
        if (token == nullptr)
            for (const auto& candidate : scratch.variableControlLeafChildren)
                if (candidate.Valid() && candidate.Handle() == current) token = &candidate;
        if (token == nullptr) return false;
        current = token->Parent();
        path.containers[prefix + depth - 1u] = current;
    }
    if (current != row.ownerInstance) return false;
    const harken::ContainerChildProgramViewV2* selected = nullptr;
    if (!ResolveSharedContainerChild(authority, controlProgram, path.ordinals[prefix], &selected) ||
        selected == nullptr) return false;
    path.path[prefix] = MakeContainerSelectionPathNode(controlProgram.containerStableId, path.ordinals[prefix]);
    path.selectionCount = prefix + 1u;
    if (!PrepareFrontierContainerPath(engine, scratch, row, authority, world, selected->playable,
            row.ownerInstance, row.ownerEpoch, fingerprint, request.callerSeed, ticket, startFrame, 0, path)) return false;
    auto terminalInstance = leaf;
    if (path.terminal.kind == harken::PlayableKindV1::Track || path.terminal.kind == harken::PlayableKindV1::Segment) {
        if (path.selectionCount >= path.containers.size()) return false;
        terminalInstance = pathLeaf.leaf.kind == harken::PlayableKindV1::Sound
            ? path.containers[path.selectionCount] : leaf;
        const auto token = std::find_if(scratch.variableControlChildren.begin(), scratch.variableControlChildren.end(),
            [&](const auto& candidate) { return candidate.Valid() && candidate.Handle() == terminalInstance &&
                candidate.Parent() == path.terminalParent; });
        if (token == scratch.variableControlChildren.end()) return false;
        const auto policy = std::find_if(scratch.storage.frontierPolicies.begin(),
            scratch.storage.frontierPolicies.begin() + scratch.frontierPolicyCount, [&](const auto& node) {
                return node.instance == terminalInstance && node.instanceEpoch == token->ScheduleEpoch() &&
                    node.parent == path.terminalParent && node.authored.kind == path.terminal.kind &&
                    node.authored.stableId == path.terminal.stableId &&
                    node.authored.expectedProgramSemanticFingerprint == path.terminal.expectedProgramSemanticFingerprint;
            });
        if (policy == scratch.storage.frontierPolicies.begin() + scratch.frontierPolicyCount) return false;
    } else if (path.terminal.kind != harken::PlayableKindV1::Sound) return false;
    auto* resource = engine.ResolvePlayableService(path.resourceService);
    if (resource == nullptr) return false;
    resource->activeLeafInstance = terminalInstance;
    if (pathLeaf.leaf.kind == harken::PlayableKindV1::Track || pathLeaf.leaf.kind == harken::PlayableKindV1::Segment) {
        MaterializedScheduleSet materialized{};
        const auto status = [&]() noexcept {
            if constexpr (std::is_same_v<WorldView, harken::PackPlaybackView>)
                return MaterializeSchedule(world, path.terminal, engine.config.mixRate.SampleRate(),
                    engine.config.maxKnownScheduleLeaves, harken::kSelectionPathNodeCapacity, &materialized);
            else return MaterializeSchedule(world, path.terminal, engine.config.mixRate.SampleRate(), &materialized);
        }();
        if (status != ScheduleMaterializeStatus::ZeroWork ||
            materialized.zeroWorkCompletionOffsetFrames > UINT64_MAX - startFrame) return false;
        resource->hasZeroWorkCompletion = true;
        resource->zeroWorkCompletionFrame = startFrame + materialized.zeroWorkCompletionOffsetFrames;
        resource->pendingFutureCount = 1;
        if (resource->queueMode) {
            resource->QueuePayload().queueCompletionFrame = resource->zeroWorkCompletionFrame;
            if (resource->queueSignalOnlyNoOverlap && !resource->queueNaturalEnd) {
                harken::EngineFrontierQueueOwnerContext* queue = nullptr;
                for (std::uint32_t index = 0; index < scratch.frontierQueueCount; ++index) {
                    auto& candidate = scratch.storage.frontierQueues[index];
                    if (engine.ResolvePlayableService(candidate.service) != resource) continue;
                    if (queue != nullptr) return false;
                    queue = &candidate;
                }
                if (queue == nullptr || !queue->prepared.Valid()) return false;
                auto& current = queue->current;
                if (current.engine != nullptr || current.decision.Valid() ||
                    current.occurrencePrepared || resource->QueuePayload().queueCurrentOccurrence.generation != 0) return false;
                current.engine = &engine;
                current.service = queue->service;
                queue->binding.current = &current;
                if (!RegisterFrontierPreparedOwner(scratch, &current, ValidateFrontierQueueCurrentOwner,
                        CommitFrontierQueueCurrentOwner, CancelFrontierQueueCurrentOwner) ||
                    !RegisterFrontierPreparedOwner(scratch, &queue->binding, ValidateFrontierQueueBindings,
                        CommitFrontierQueueBindings, CancelFrontierQueueBindings)) return false;
                // Logical currents own a real decision and occurrence without a render source.
                harken::DecisionReserveRequest reserve{};
                reserve.world = resource->Invocation().worldGeneration;
                reserve.transport = engine.timelinePool.Epoch();
                reserve.expectedContinuationGeneration = resource->ownerEpoch;
                reserve.sliceCount = 1;
                if (!engine.PrepareOriginalQueueDecisionReservation(reserve, &current.decision)) return false;
                resource->QueueFiling().queueDecision = current.decision.Token();
                harken::OccurrenceKey key{};
                key.arrangingInstance = resource->ownerInstance;
                key.clipId = path.terminal.stableId;
                key.occurrenceOrdinal = path.ordinals[path.selectionCount - 1u];
                if (!engine.PrepareOriginalOccurrence(key, &current.occurrence)) return false;
                current.occurrencePrepared = true;
                resource->QueuePayload().queueCurrentOccurrence = current.occurrence;
                resource->queueDeferredNeedsFullPreparation = true;
            }
        }
        else {
            resource->zeroWorkMarker = true;
            resource->startFrame = resource->zeroWorkCompletionFrame;
        }
    }
    return true;
}

std::uint32_t ReadPlayableLoopCount(
    const harken::PlayableWorldViewV1& world,
    VnObjectId stableId) noexcept;

std::uint32_t ReadPlayableLoopCount(
    const harken::PackPlaybackView& world,
    VnObjectId stableId, harken::playableproperties::ContentPropertyKindV1 kind) noexcept;

const harken::PlayableWorldViewV1* ContainerLoopWorld(
    harken::Engine& engine,
    harken::EnginePlayableServiceRow& row) noexcept;

std::uint64_t RollingPlayablePublicationFrame(const harken::Engine& engine,
    std::uint64_t observedAudioSequence, std::uint64_t requestedFrame) noexcept;

std::uint64_t RollingPlayablePublicationFrame(const harken::Engine& engine,
    std::uint64_t observedAudioSequence, std::uint64_t requestedFrame) noexcept;

} // namespace harken_api
