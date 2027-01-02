#pragma once

#include "../Engine.h"
#include "../HarkenApiInternal.h"
#include "../PlayableRuntime.h"
#include "../playback/ChildHandoff.h"
#include "../playback/FrontierOwnership.h"
#include "../playback/InitialFrontier.h"
#include "../playback/PreparationContracts.h"
#include "../playback/ServicePreparation.h"
#include "../playback/StartPublication.h"
#include "../playback/VoiceInstallPlan.h"
#include "../playback/VoicePublication.h"
#include "../schedule/LeafPreparation.h"
#include "../schedule/MaterializedSchedule.h"
#include "FrontierPath.h"
#include "TrackPlayback.h"
#include "TraversalPlan.h"
#include "VariableControlPlayback.h"
#include "VariableSelection.h"

namespace harken_api {

// Both a logical marker and a finite sound need the first queue decision
// in the incoming subtree. Their voice and completion bindings differ.
inline bool PrepareRetargetQueueCurrent(harken::Engine& engine,
    harken::EngineRetargetQueueOwnerContext& queue, harken::EnginePlayableServiceRow& owner,
    VnObjectId clip, std::uint32_t ordinal) noexcept {
    auto& current = queue.current;
    if (current.active) return false;
    current.active = true;
    harken::DecisionReserveRequest request{};
    request.world = owner.Invocation().worldGeneration;
    request.transport = engine.timelinePool.Epoch();
    request.expectedContinuationGeneration = owner.ownerEpoch;
    request.sliceCount = 1;
    if (!engine.decisions.PrepareReservation(request, &current.decision)) return false;
    owner.QueueFiling().queueDecision = current.decision.Token();
    harken::OccurrenceKey key{};
    key.arrangingInstance = owner.ownerInstance;
    key.clipId = clip;
    key.occurrenceOrdinal = ordinal;
    if (!engine.timelineOccurrences.PrepareAcquire(key, &current.occurrence)) return false;
    current.occurrencePrepared = true;
    owner.QueuePayload().queueCurrentOccurrence = current.occurrence;
    return true;
}

template <typename WorldView>
bool PrepareVariableControlRetargetSelection(
    harken::Engine& engine, const WorldView& world,
    const harken::EnginePlayableServiceRow& row,
    const harken::ContainerProgramViewV3& rootProgram,
    std::uint32_t rootChildOrdinal,
    harken::LogicCommitSequence ticket,
    MaterializedScheduleSet* out,
    VariableControlRetargetTreeScratch* tree) noexcept {
    if (out == nullptr || tree == nullptr || ticket == 0) return false;
    tree->selectionPlayCount = 0;
    harken::PlayableStartRequest request{};
    request.playbackRequest = row.Invocation().playbackRequest;
    request.emitterOrigin = row.Invocation().emitterOrigin;
    request.root = row.root;
    request.callerSeed = ticket;
    request.emitter = row.variableControlEmitter;
    if (!PrepareVariableControlFrontierSelection(
            engine, world, request, rootProgram, rootChildOrdinal, ticket,
            *tree, 0, *out)) {
        for (std::uint32_t index = tree->selectionPlayCount;
             index-- > 0;) {
            if (tree->selectionPlays[index].Valid()) {
                (void)engine.selectionMemory.CancelPreparedPlay(
                    &tree->selectionPlays[index]);
            }
        }
        tree->selectionPlayCount = 0;
        return false;
    }
    tree->selectionTicket = ticket;
    if (out->leafCount != 0) {
        const auto& leaf = out->leaves[0];
        tree->selectionCount = leaf.selectionCount;
        if (tree->selectionCount > tree->selectedOrdinals.size()) {
            for (std::uint32_t index = tree->selectionPlayCount;
                 index-- > 0;) {
                if (tree->selectionPlays[index].Valid()) {
                    (void)engine.selectionMemory.CancelPreparedPlay(
                        &tree->selectionPlays[index]);
                }
            }
            tree->selectionPlayCount = 0;
            tree->selectionCount = 0;
            return false;
        }
        for (std::uint32_t index = 0; index < tree->selectionCount; ++index) {
            tree->selectedOrdinals[index] = leaf.selectedOrdinals[index];
            tree->selectionPath[index] = {};
            tree->selectionPath[index].childOrdinal =
                leaf.selectedOrdinals[index];
        }
    }
    return true;
}

template <typename WorldView>
harken::PlayableStartStatus BuildVariableControlScheduleLeafStart(
    harken::Engine& engine, const WorldView& world,
    const harken::EnginePlayableServiceRow& row,
    MaterializedScheduleLeaf materialized, PreparedScheduleLeafStart* out,
    harken::CapturedTimelineVoiceInstall* preparedCapture = nullptr) noexcept {
    const bool inherited = row.VariableControlPropertyRoot().stableId != VnObjectId{};
    if (inherited) {
        if (row.selectionCount > materialized.selectedOrdinals.size() - materialized.selectionCount)
            return harken::PlayableStartStatus::Capacity;
        std::move_backward(materialized.selectedOrdinals.begin(),
            materialized.selectedOrdinals.begin() + materialized.selectionCount,
            materialized.selectedOrdinals.begin() + materialized.selectionCount + row.selectionCount);
        std::move_backward(materialized.pathTrackIds.begin(),
            materialized.pathTrackIds.begin() + materialized.selectionCount,
            materialized.pathTrackIds.begin() + materialized.selectionCount + row.selectionCount);
        std::fill_n(materialized.pathTrackIds.begin(), row.selectionCount, VnObjectId{});
        std::copy_n(row.selectedChildOrdinals.begin(), row.selectionCount, materialized.selectedOrdinals.begin());
        materialized.selectionCount += row.selectionCount;
    }
    const auto& root = inherited ? row.VariableControlPropertyRoot() : row.root;
    if constexpr (std::is_same_v<WorldView, harken::PackPlaybackView>)
        return BuildScheduleLeafStart(engine, world, root, materialized, row.Invocation().packLease, out, true, preparedCapture);
    else return BuildScheduleLeafStart(engine, world, root, materialized, out, true, preparedCapture);
}

template <typename WorldView>
bool PrepareVariableControlRetargetSubtree(
    harken::Engine& engine, harken::EnginePlayableServiceRow& parentService, const WorldView& world,
    const harken::ContainerProgramViewV3& desiredProgram,
    const harken::ContainerChildProgramViewV2& desired,
    const MaterializedScheduleSet& schedule,
    harken::PreparedPlayableInstance& incomingRoot,
    std::array<harken::PreparedPlayableInstance,
               harken::kMaxKnownScheduleLeaves>& leafPrepared,
    std::uint32_t leafPreparedOffset,
    harken::BankVersionToken bank, std::uint64_t onset,
    VariableControlRetargetTreeScratch* out) noexcept {
    if (out == nullptr || !incomingRoot.Valid() ||
        desired.playable.kind != harken::PlayableKindV1::Container ||
        schedule.leafCount > harken::kMaxKnownScheduleLeaves ||
        leafPreparedOffset > leafPrepared.size() ||
        schedule.leafCount > leafPrepared.size() - leafPreparedOffset) {
        return false;
    }
    // The root and selected paths own these rows for this one change of target.
    // Grow before issuing any nested instance or container token.
    std::uint64_t rows = 1ull + out->frontierPolicyCount + schedule.leafCount;
    for (std::uint32_t leaf = 0; leaf < schedule.leafCount; ++leaf) {
        const auto& child = schedule.leaves[leaf];
        if (child.frontierPolicyIndex == UINT32_MAX) rows += child.selectionCount;
    }
    if (rows > UINT32_MAX || !out->PrepareRows(static_cast<std::uint32_t>(rows))) return false;
    const auto resolve = [&](const harken::PlayableRefV1& ref)
        -> const harken::ContainerProgramViewV3* {
        return FindVariableControlNestedContainer(world, ref);
    };
    const auto loopLimit = [&](VnObjectId stableId) {
        return ReadPlayableLoopCount(world, stableId);
    };
    const auto kindOf = [](harken::PlayableKindV1 kind) {
        return kind == harken::PlayableKindV1::Container
            ? harken::PlayableKind::Container
            : kind == harken::PlayableKindV1::Track
                ? harken::PlayableKind::Track
                : kind == harken::PlayableKindV1::Segment
                    ? harken::PlayableKind::Segment
                    : harken::PlayableKind::Sound;
    };
    const auto findNested = [&](harken::PlayableInstanceHandle parent,
                                std::uint32_t ordinal,
                                harken::PlayableKind kind) noexcept {
        for (std::uint32_t index = 0; index < out->nestedCount; ++index) {
            if (index >= out->nestedParents.size() ||
                index >= out->nestedOrdinals.size() ||
                index >= out->nestedKinds.size()) {
                break;
            }
            if (out->nestedParents[index] == parent &&
                out->nestedOrdinals[index] == ordinal &&
                out->nestedKinds[index] == kind) {
                return index;
            }
        }
        return UINT32_MAX;
    };
    const auto findContainer = [&](harken::PlayableInstanceHandle handle)
        noexcept {
        for (std::uint32_t index = 0; index < out->containerCount; ++index) {
            if (index < out->containerInstances.size() &&
                out->containerInstances[index] == handle) {
                return index;
            }
        }
        return UINT32_MAX;
    };
    const auto prepareNested = [&](harken::PlayableInstanceHandle parent,
                                   std::uint32_t ordinal,
                                   harken::PlayableKind kind,
                                   const harken::PlayableRefV1& content,
                                   std::uint32_t* outIndex) noexcept {
        if (outIndex == nullptr) return false;
        const std::uint32_t existing = findNested(parent, ordinal, kind);
        if (existing != UINT32_MAX) {
            *outIndex = existing;
            return true;
        }
        if (out->nestedCount >= out->nestedInstances.size() ||
            out->nestedCount >= out->nestedParents.size() ||
            out->nestedCount >= out->nestedOrdinals.size() ||
            out->nestedCount >= out->nestedKinds.size()) {
            return false;
        }
        const std::uint32_t index = out->nestedCount;
        if (!engine.playableInstances.PrepareAcquire(
                kind, parent, &out->nestedInstances[index])) {
            return false;
        }
        out->nestedParents[index] = parent;
        ObservePreparedContent(engine, out->nestedInstances[index], MonitorContentFor(world, content));
        out->nestedOrdinals[index] = ordinal;
        out->nestedKinds[index] = kind;
        ++out->nestedCount;
        *outIndex = index;
        return true;
    };
    const auto setActiveChild = [&](std::uint32_t containerIndex,
                                    harken::PlayableInstanceHandle child)
        noexcept {
        if (containerIndex >= out->containerCount || child == 0) return false;
        if (out->containerPrograms[containerIndex] != nullptr &&
            out->containerPrograms[containerIndex]->mode == harken::ContainerModeV1::VariableControl) return true;
        auto& active = out->containerActiveChildren[containerIndex];
        if (active == 0) {
            active = child;
            return true;
        }
        return active == child;
    };
    const auto prepareNestedVariableControl =
        [&](harken::PlayableInstanceHandle owner,
            std::uint64_t ownerEpoch,
            const harken::ContainerProgramViewV3* nestedProgram,
            std::uint32_t selectedOrdinal, harken::BankVersionToken ownBank) noexcept {
            if (nestedProgram == nullptr ||
                nestedProgram->mode !=
                    harken::ContainerModeV1::VariableControl) {
                return true;
            }
            for (std::uint32_t index = 0; index < out->nestedVariableControlCount; ++index) {
                const auto* existing = engine.ResolvePlayableService(out->nestedServices[index]);
                if (existing != nullptr && existing->ownerInstance == owner && existing->ownerEpoch == ownerEpoch)
                    return existing->root.stableId == nestedProgram->containerStableId;
            }
            if (!ownBank.Valid() ||
                out->nestedVariableControlCount >=
                    out->nestedVariableControlInstances.size()) {
                return false;
            }
            harken::VariableControlInstanceCreateRequest create{};
            if constexpr (std::is_same_v<WorldView,
                                          harken::PackPlaybackView>) {
                create.world = world.CompositeGeneration();
            } else {
                create.world = world.generation;
            }
            create.rootInstance = owner;
            create.containerStableId = nestedProgram->containerStableId;
            create.programSemanticFingerprint =
                nestedProgram->programSemanticFingerprint;
            const std::uint32_t index =
                out->nestedVariableControlCount;
            auto& prepared =
                out->nestedVariableControlInstances[index];
            if (engine.PrepareVariableControlInstance(parentService, create, &prepared) !=
                harken::VariableControlInstanceStatus::Ok) {
                return false;
            }
            harken::DecisionReserveRequest request{};
            request.world = create.world;
            request.transport = engine.timelinePool.Epoch();
            request.expectedContinuationGeneration = ownerEpoch;
            request.sliceCount = 1;
            auto& decision = out->nestedVariableControlDecisions[index];
            if (ownerEpoch == 0 ||
                !engine.decisions.PrepareReservation(request, &decision)) {
                (void)engine.variableControlInstances.CancelPreparedAcquire(
                    &prepared);
                return false;
            }
            const auto side = nestedProgram->discreteRowCount != 0
                ? harken::VariableControlSide::Discrete
                : harken::VariableControlSide::Continuous;
            out->nestedVariableControlDecisionContinuous[index] =
                side == harken::VariableControlSide::Continuous;
            out->nestedVariableControlBanks[index] = ownBank;
            if (engine.variableControlInstances.PrepareSide(
                    prepared.Token(), side, decision.Token(), ownBank) !=
                harken::VariableControlInstanceStatus::Ok) {
                (void)engine.decisions.CancelPreparedReservation(&decision);
                (void)engine.variableControlInstances.CancelPreparedAcquire(
                    &prepared);
                return false;
            }
            out->nestedVariableControlSelectedChildOrdinals[index] =
                selectedOrdinal;
            out->nestedVariableControlContinuationOrdinals[index] = 0;
            auto* service = PrepareNestedPlayableService(engine, parentService,
                owner, ownerEpoch, *nestedProgram);
            if (service == nullptr) {
                (void)engine.decisions.CancelPreparedReservation(&decision);
                (void)engine.variableControlInstances.CancelPreparedAcquire(&prepared);
                return false;
            }
            service->variableControlInstance = prepared.Token();
            if (side == harken::VariableControlSide::Continuous) {
                service->variableControlContinuousDecision = decision.Token();
                service->variableControlContinuousBank = ownBank;
            } else {
                service->variableControlDiscreteDecision = decision.Token();
                service->variableControlDiscreteBank = ownBank;
            }
            out->nestedServices[index] = PlayableServiceReference(*service);
            ++out->nestedVariableControlCount;
            if (!engine.PrepareVariableControlChildWeights(*service,
                    CountVariableControlContinuousChildren(*nestedProgram))) return false;
            if (nestedProgram->discreteRowCount != 0 && nestedProgram->continuousRowCount != 0) {
                auto& continuous = out->nestedContinuousDecisions[index];
                if (!engine.decisions.PrepareReservation(request, &continuous) ||
                    engine.variableControlInstances.PrepareSide(prepared.Token(),
                        harken::VariableControlSide::Continuous, continuous.Token(), ownBank) !=
                        harken::VariableControlInstanceStatus::Ok) {
                    return false;
                }
                service->variableControlContinuousDecision = continuous.Token();
                service->variableControlContinuousBank = ownBank;
            }
            return true;
        };
    const auto prepareContainerService = [&](std::uint32_t index,
        harken::EnginePlayableServiceRow& parent, std::uint64_t epoch) noexcept {
        if (index >= out->containerServices.size()) return false;
        const auto* program = out->containerPrograms[index];
        const auto owner = out->containerInstances[index];
        harken::EnginePlayableServiceRow* service = nullptr;
        for (std::uint32_t control = 0; control < out->nestedVariableControlCount; ++control) {
            auto* candidate = engine.ResolvePlayableService(out->nestedServices[control]);
            if (candidate != nullptr && candidate->ownerInstance == owner) service = candidate;
        }
        if (service == nullptr) service = PrepareNestedPlayableService(engine, parent, owner, epoch, *program);
        if (service == nullptr) return false;
        out->containerServices[index] = PlayableServiceReference(*service);
        service->parentService = PlayableServiceReference(parent);
        if (program->mode != harken::ContainerModeV1::VariableControl) service->root = parentService.root;
        service->containerLoopAuthorityKind = parentService.containerLoopAuthorityKind;
        service->ContainerLoopWorld() = parentService.ContainerLoopWorld();
        service->ordinaryLifecycleOwned = program->mode != harken::ContainerModeV1::VariableControl;
        if (&parent != &parentService && !parent.variableControlInstance.Valid())
            parent.frontierChildService = PlayableServiceReference(*service);
        if (program->mode == harken::ContainerModeV1::SequenceQueue ||
            program->mode == harken::ContainerModeV1::RandomQueue) {
            QueueRootPlan plan{};
            const auto fingerprint = [&]() {
                if constexpr (std::is_same_v<WorldView, harken::PackPlaybackView>)
                    return world.WorldSemanticFingerprint();
                else return world.identity.runtimeSemanticFingerprint;
            }();
            const QueueRootPlanRequest request{parentService.Invocation().worldGeneration, fingerprint,
                parentService.root.stableId, parentService.variableControlEmitter,
                out->selectionTicket, out->selectionTicket};
            if (PrepareSharedQueueRootPlan(engine, *program, request, &plan) != QueueRootPlanStatus::Ok ||
                !PrepareQueueInstanceOwner(engine, out->containerQueues[index], *service, *program,
                    plan.frontier.initial, plan.frontier.resetInitial,
                    plan.randomSeed,
                    plan.frontier.status == harken::QueueSequenceStepStatus::Successor)) return false;
        }
        return true;
    };
    const auto* rootProgram = resolve(desired.playable);
    if (rootProgram == nullptr || out->containerCount >=
                                      out->containerRows.size() ||
        !engine.containerPlayback.Prepare(engine.playableInstances, incomingRoot.Handle(), incomingRoot.ScheduleEpoch(),
            rootProgram->containerStableId,
            rootProgram->programSemanticFingerprint,
            static_cast<std::uint8_t>(rootProgram->mode),
            loopLimit(rootProgram->containerStableId),
            &out->containerRows[out->containerCount])) {
        return false;
    }
    out->containerInstances[out->containerCount] = incomingRoot.Handle();
    out->containerActiveChildren[out->containerCount] = 0;
    out->containerPrograms[out->containerCount] = rootProgram;
    if (out->queueProgram == rootProgram) {
        out->queueOwnerContainerIndex = out->containerCount;
    }
    const std::uint32_t rootContainerIndex = out->containerCount;
    ++out->containerCount;
    if (rootProgram->mode == harken::ContainerModeV1::VariableControl) {
        auto ownBank = bank;
        for (std::uint32_t index = 0; index < out->frontierPolicyCount; ++index) {
            const auto& node = out->storage.frontierPolicies[index];
            if (node.parentIndex == UINT32_MAX && node.occurrenceOrdinal == desired.stableChildOrdinal &&
                node.controlBank.Valid()) ownBank = node.controlBank;
        }
        const std::uint32_t selectedOrdinal =
            schedule.leafCount != 0 &&
                    schedule.leaves[0].selectionCount > 1u
                ? schedule.leaves[0].selectedOrdinals[1]
                : 0u;
        if (!prepareNestedVariableControl(
                incomingRoot.Handle(), incomingRoot.ScheduleEpoch(),
                rootProgram, selectedOrdinal, ownBank)) {
            return false;
        }
    }
    if (!prepareContainerService(rootContainerIndex, parentService, incomingRoot.ScheduleEpoch())) {
        return false;
    }

    // The selected graph also contains controllers with no selected Sound.
    // Prepare its Container owners before walking the materialized leaf paths.
    for (std::uint32_t policyIndex = 0; policyIndex < out->frontierPolicyCount; ++policyIndex) {
        auto& node = out->storage.frontierPolicies[policyIndex];
        if (node.authored.kind != harken::PlayableKindV1::Container) continue;
        std::uint32_t containerIndex = UINT32_MAX;
        if (node.parentIndex == UINT32_MAX) {
            if (node.occurrenceOrdinal != desired.stableChildOrdinal) continue;
            node.instance = incomingRoot.Handle();
            node.instanceEpoch = incomingRoot.ScheduleEpoch();
            containerIndex = rootContainerIndex;
        } else {
            if (node.parentIndex >= policyIndex) return false;
            auto& parentNode = out->storage.frontierPolicies[node.parentIndex];
            const auto parentIndex = findContainer(parentNode.instance);
            if (parentIndex == UINT32_MAX) continue;
            std::uint32_t nestedIndex = UINT32_MAX;
            if (!prepareNested(parentNode.instance, node.occurrenceOrdinal,
                    harken::PlayableKind::Container, node.authored, &nestedIndex)) return false;
            node.instance = out->nestedInstances[nestedIndex].Handle();
            node.instanceEpoch = out->nestedInstances[nestedIndex].ScheduleEpoch();
            containerIndex = findContainer(node.instance);
            if (containerIndex == UINT32_MAX) {
                const auto* nestedProgram = resolve(node.authored);
                if (nestedProgram == nullptr ||
                    out->containerCount >= out->containerRows.size()) {
                    return false;
                }
                containerIndex = out->containerCount;
                if (!engine.containerPlayback.Prepare(engine.playableInstances,
                        node.instance, node.instanceEpoch,
                        nestedProgram->containerStableId,
                        nestedProgram->programSemanticFingerprint,
                        static_cast<std::uint8_t>(nestedProgram->mode),
                        loopLimit(nestedProgram->containerStableId),
                        &out->containerRows[containerIndex])) {
                    return false;
                }
                out->containerInstances[containerIndex] = node.instance;
                out->containerActiveChildren[containerIndex] = 0;
                out->containerPrograms[containerIndex] = nestedProgram;
                ++out->containerCount;
                if (!prepareNestedVariableControl(node.instance,
                        node.instanceEpoch, nestedProgram,
                        node.selectedOrdinal, node.controlBank)) {
                    return false;
                }
                auto* parent = engine.ResolvePlayableService(out->containerServices[parentIndex]);
                if (parent == nullptr || !prepareContainerService(containerIndex, *parent, node.instanceEpoch)) return false;
            }
            if (!setActiveChild(parentIndex, node.instance)) return false;
        }
        node.service = out->containerServices[containerIndex];
        auto* service = engine.ResolvePlayableService(node.service);
        if (service == nullptr) return false;
        service->parentChildOrdinal = node.occurrenceOrdinal;
        if (!service->variableControlInstance.Valid() &&
            !SetNestedVariableControlPropertyPath(*service, parentService,
                out->storage.frontierPolicies, out->frontierPolicyCount, policyIndex, true)) return false;
        if (node.controlBank.Valid()) {
            service->root = node.authored;
            if (!SetNestedVariableControlPropertyPath(*service, parentService,
                    out->storage.frontierPolicies, out->frontierPolicyCount, policyIndex)) return false;
            const auto* program = out->containerPrograms[containerIndex];
            if (program == nullptr || !InitializeNestedVariableControl(*service, *program, onset)) return false;
            {
                service->schedule.ownerInstance = node.instance;
                service->schedule.ownerInstanceScheduleEpoch = node.instanceEpoch;
                service->variableControlIndependentFrontier = true;
                if (parentService.frontierLifetimeEntry.Valid()) {
                    const auto& entry = parentService.frontierLifetimeEntry;
                    const auto sourceToken = parentService.frontierLifetimePin.Token();
                    const auto* activation = engine.decisions.ResolveFrontierActivation(entry.coordinator);
                    if (sourceToken.slot != entry.coordinator.slot || sourceToken.generation != entry.coordinator.generation ||
                        activation == nullptr || !(activation->Descriptor().entry == entry) ||
                        !engine.decisions.CloneFuturePin(parentService.frontierLifetimePin,
                            &service->frontierLifetimePin)) return false;
                    service->frontierLifetimeEntry = parentService.frontierLifetimeEntry;
                }
            }
        }
    }

    for (std::uint32_t leafIndex = 0; leafIndex < schedule.leafCount;
         ++leafIndex) {
        const auto& leaf = schedule.leaves[leafIndex];
        const std::uint32_t leafSlot = leafPreparedOffset + leafIndex;
        if (leaf.selectionCount < 2u ||
            leaf.selectedOrdinals[0] != desired.stableChildOrdinal ||
            leafPrepared[leafSlot].Valid()) {
            return false;
        }
        const harken::ContainerProgramViewV3* currentProgram = rootProgram;
        harken::PlayableInstanceHandle parent = incomingRoot.Handle();
        std::uint32_t parentContainerIndex = rootContainerIndex;
        bool leafReady = false;
        harken::PlayableInstanceHandle terminalOwner = 0;
        std::uint64_t terminalOwnerEpoch = 0;
        for (std::uint32_t pathIndex = 1;
             pathIndex < leaf.selectionCount; ++pathIndex) {
            const auto* child = FindQueueChild(
                *currentProgram, leaf.selectedOrdinals[pathIndex]);
            if (child == nullptr) return false;
            const harken::PlayableKind childKind = kindOf(child->playable.kind);
            harken::PlayableInstanceHandle childHandle = 0;
            std::uint64_t childScheduleEpoch = 0;
            if (childKind != harken::PlayableKind::Sound) {
                std::uint32_t nestedIndex = UINT32_MAX;
                if (!prepareNested(parent, leaf.selectedOrdinals[pathIndex],
                                   childKind, child->playable, &nestedIndex)) {
                    return false;
                }
                childHandle = out->nestedInstances[nestedIndex].Handle();
                childScheduleEpoch =
                    out->nestedInstances[nestedIndex].ScheduleEpoch();
            }
            if (childKind == harken::PlayableKind::Container) {
                const auto* nestedProgram = resolve(child->playable);
                if (nestedProgram == nullptr) {
                    return false;
                }
                if (nestedProgram->mode == harken::ContainerModeV1::VariableControl) {
                    const std::uint32_t selectedOrdinal =
                        pathIndex + 1u < leaf.selectionCount
                            ? leaf.selectedOrdinals[pathIndex + 1u]
                            : 0u;
                    if (!prepareNestedVariableControl(
                            childHandle, childScheduleEpoch, nestedProgram,
                            selectedOrdinal, bank)) {
                        return false;
                    }
                }
                std::uint32_t nestedContainerIndex = findContainer(childHandle);
                if (nestedContainerIndex == UINT32_MAX) {
                    if (out->containerCount >= out->containerRows.size() ||
                        !engine.containerPlayback.Prepare(engine.playableInstances, childHandle,
                            childScheduleEpoch,
                            nestedProgram->containerStableId,
                            nestedProgram->programSemanticFingerprint,
                            static_cast<std::uint8_t>(nestedProgram->mode),
                            loopLimit(nestedProgram->containerStableId),
                            &out->containerRows[out->containerCount])) {
                        return false;
                    }
                    nestedContainerIndex = out->containerCount;
                    out->containerInstances[nestedContainerIndex] = childHandle;
                    out->containerActiveChildren[nestedContainerIndex] = 0;
                    out->containerPrograms[nestedContainerIndex] = nestedProgram;
                    ++out->containerCount;
                }
                if (!setActiveChild(parentContainerIndex, childHandle)) {
                    return false;
                }
                if (!out->containerServices[nestedContainerIndex].Valid()) {
                    auto* parentOwner = engine.ResolvePlayableService(out->containerServices[parentContainerIndex]);
                    if (parentOwner == nullptr ||
                        !prepareContainerService(nestedContainerIndex, *parentOwner, childScheduleEpoch)) return false;
                }
                parentContainerIndex = nestedContainerIndex;
                if (nestedProgram == out->queueProgram) {
                    out->queueOwnerContainerIndex = nestedContainerIndex;
                }
                currentProgram = nestedProgram;
                parent = childHandle;
                continue;
            }
            if (childKind == harken::PlayableKind::Track ||
                childKind == harken::PlayableKind::Segment) {
                if (!setActiveChild(parentContainerIndex, childHandle) ||
                    !engine.playableInstances.PrepareAcquire(
                        harken::PlayableKind::Sound, childHandle,
                        &leafPrepared[leafSlot])) {
                    return false;
                }
                terminalOwner = childHandle;
                terminalOwnerEpoch = childScheduleEpoch;
                leafReady = true;
            } else if (childKind == harken::PlayableKind::Sound) {
                if (pathIndex + 1u != leaf.selectionCount ||
                    !engine.playableInstances.PrepareAcquire(
                        harken::PlayableKind::Sound, parent,
                        &leafPrepared[leafSlot]) ||
                    !setActiveChild(parentContainerIndex,
                                    leafPrepared[leafSlot].Handle())) {
                    return false;
                }
                terminalOwner = leafPrepared[leafSlot].Handle();
                terminalOwnerEpoch = leafPrepared[leafSlot].ScheduleEpoch();
                leafReady = true;
            }
            break;
        }
        if (!leafReady) return false;
        ObservePreparedContent(engine, leafPrepared[leafSlot], MonitorContentFor(world, leaf.leaf));
        if (leaf.frontierPolicyIndex < out->frontierPolicyCount) {
            auto& node = out->storage.frontierPolicies[leaf.frontierPolicyIndex];
            node.instance = terminalOwner;
            node.instanceEpoch = terminalOwnerEpoch;
        }
        auto* resource = engine.ResolvePlayableService(out->containerServices[parentContainerIndex]);
        if (resource == nullptr) return false;
        if (resource->ordinaryLifecycleOwned) resource->activeLeafInstance = leafPrepared[leafSlot].Handle();

    }
    for (std::uint32_t index = 0; index < out->frontierPolicyCount; ++index) {
        auto& node = out->storage.frontierPolicies[index];
        if (node.parentIndex == UINT32_MAX || node.parentIndex >= index ||
            (node.authored.kind != harken::PlayableKindV1::Track && node.authored.kind != harken::PlayableKindV1::Segment)) continue;
        const auto& parent = out->storage.frontierPolicies[node.parentIndex];
        const auto containerIndex = findContainer(parent.instance);
        if (containerIndex == UINT32_MAX) return false;
        MaterializedScheduleSet logical{};
        const auto status = [&]() noexcept {
            if constexpr (std::is_same_v<WorldView, harken::PackPlaybackView>)
                return MaterializeSchedule(world, node.authored, engine.config.mixRate.SampleRate(),
                    engine.config.maxKnownScheduleLeaves, harken::kSelectionPathNodeCapacity, &logical);
            else return MaterializeSchedule(world, node.authored, engine.config.mixRate.SampleRate(), &logical);
        }();
        if (status != ScheduleMaterializeStatus::Ok && status != ScheduleMaterializeStatus::ZeroWork) return false;
        const auto originalLeafCount = logical.leafCount;
        const auto clipStatus = BoundScheduleToNaturalClip(engine, parentService, onset, logical);
        if (clipStatus == harken::NaturalClipStartStatus::Invalid ||
            clipStatus == harken::NaturalClipStartStatus::Ended) return false;
        std::uint32_t actualLeafCount = 0;
        for (std::uint32_t leaf = 0; leaf < schedule.leafCount; ++leaf)
            actualLeafCount += schedule.leaves[leaf].frontierPolicyIndex == index;
        if (logical.leafCount != actualLeafCount) return false;
        const bool markerOnly = logical.leafCount == 0;
        if (markerOnly != (node.instance == 0)) return false;
        // Keep the selected Track/Segment policy and its real parent edge. Only
        // native Sound members are removed; empty clipped work ends at its marker.
        if (!markerOnly && originalLeafCount == logical.leafCount) continue;
        if (!logical.hasZeroWorkCompletion ||
            logical.zeroWorkCompletionOffsetFrames > UINT64_MAX - onset) return false;
        if (markerOnly) {
            std::uint32_t nestedIndex = UINT32_MAX;
            if (!prepareNested(parent.instance, node.occurrenceOrdinal, kindOf(node.authored.kind),
                    node.authored, &nestedIndex)) return false;
            node.instance = out->nestedInstances[nestedIndex].Handle();
            node.instanceEpoch = out->nestedInstances[nestedIndex].ScheduleEpoch();
        }
        node.parent = parent.instance;
        node.parentEpoch = parent.instanceEpoch;
        node.service = parent.service;
        if (!setActiveChild(containerIndex, node.instance)) return false;
        auto* service = engine.ResolvePlayableService(parent.service);
        if (service == nullptr) return false;
        const auto completionFrame = onset + logical.zeroWorkCompletionOffsetFrames;
        if (service->variableControlInstance.Valid()) {
            if (node.continuousMember) {
                if (service->variableControlContinuousLogicalCount >= service->variableControlContinuousLogicalOrdinals.size()) return false;
                const auto logicalIndex = service->variableControlContinuousLogicalCount++;
                service->variableControlContinuousLogicalOrdinals[logicalIndex] = node.occurrenceOrdinal;
                service->variableControlContinuousLogicalCompletionFrames[logicalIndex] = completionFrame;
            } else {
                service->variableControlDiscreteHasZeroWorkCompletion = true;
                service->variableControlDiscreteZeroWorkCompletionFrame = completionFrame;
            }
            RefreshVariableControlZeroWorkCompletion(*service);
        } else {
            if (markerOnly) service->activeLeafInstance = node.instance;
            service->hasZeroWorkCompletion = true;
            service->zeroWorkCompletionFrame = std::max(service->zeroWorkCompletionFrame, completionFrame);
            service->pendingFutureCount = std::max<std::uint32_t>(1u, service->pendingFutureCount);
            service->startFrame = onset;
            if (service->queueMode) {
                service->QueuePayload().queueCompletionFrame = completionFrame;
                service->queueDeferredNeedsFullPreparation = !service->queueNaturalEnd;
                if (!PrepareRetargetQueueCurrent(engine, out->containerQueues[containerIndex], *service,
                        node.authored.stableId, node.occurrenceOrdinal)) return false;
            } else if (markerOnly) {
                service->zeroWorkMarker = true;
                service->startFrame = completionFrame;
            }
        }
    }
    for (std::uint32_t index = 0; index < out->frontierPolicyCount; ++index) {
        const auto& node = out->storage.frontierPolicies[index];
        if (node.parentIndex == UINT32_MAX || node.parentIndex >= index || node.instance == 0) continue;
        const auto& parent = out->storage.frontierPolicies[node.parentIndex];
        if (!parent.controlBank.Valid()) continue;
        auto* controller = engine.ResolvePlayableService(parent.service);
        if (controller == nullptr) return false;
        bool registered = false;
        for (std::uint32_t child = 0; child < controller->variableControlChildCount; ++child)
            registered = registered || controller->variableControlChildInstances[child] == node.instance;
        if (registered) continue;
        if (controller->variableControlChildCount >= controller->variableControlChildInstances.size()) return false;
        const auto child = controller->variableControlChildCount++;
        controller->variableControlChildInstances[child] = node.instance;
        controller->variableControlChildEpochs[child] = node.instanceEpoch;
        controller->variableControlChildKinds[child] = kindOf(node.authored.kind);
        if (node.continuousMember) {
            const auto* controllerProgram = resolve(parent.authored);
            if (controllerProgram == nullptr || !AddVariableControlChildWeight(*controller,
                    node.occurrenceOrdinal, node.controlWeight, *controllerProgram, onset, parent.controlBank))
                return false;
        } else {
            controller->variableControlDiscreteCurrentChildOrdinal = node.occurrenceOrdinal;
            controller->variableControlDiscreteSilent = false;
        }
    }
    if (out->queueProgram != nullptr && out->queueSuccessorOrdinal != 0) {
        const std::uint32_t ownerIndex = out->queueOwnerContainerIndex;
        const auto* successor = FindQueueChild(
            *out->queueProgram, out->queueSuccessorOrdinal);
        if (ownerIndex == UINT32_MAX || successor == nullptr ||
            ownerIndex >= out->containerInstances.size() ||
            !engine.playableInstances.PrepareAcquire(
                kindOf(successor->playable.kind),
                out->containerInstances[ownerIndex], &out->queueSuccessor)) {
            return false;
        }
        out->queueSuccessorOwner = out->containerInstances[ownerIndex];
        ObservePreparedContent(engine, out->queueSuccessor, MonitorContentFor(world, successor->playable));
        out->queueSuccessorOwnerEpoch = engine.playableInstances.Classify(
            out->queueSuccessorOwner).scheduleEpoch;
    }
    return true;
}

} // namespace harken_api
