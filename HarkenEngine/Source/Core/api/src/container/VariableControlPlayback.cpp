#include "VariableControlPlayback.h"

#include <harken/Harken.h>
#if HARKEN_ENGINE_DEV
#include <harken/HarkenDevelopment.h>
#endif

#include "../CallbackByteSource.h"
#include "../Engine.h"
#include "../EngineNativeBackingEnvelope.h"
#include "../HarkenApiInternal.h"
#include "../PlayableRuntime.h"
#include "../PrivateVcPageCohortFaultForTest.h"
#include "../TopologySlotPlan.h"
#include "../action/EntryOwnership.h"
#include "../action/ImmediatePlan.h"
#include "../container/RandomSequencePlayback.h"
#include "../playback/ChildHandoff.h"
#include "../playback/FrontierOwnership.h"
#include "../playback/InitialAttempts.h"
#include "../playback/InitialFrontier.h"
#include "../playback/PlaybackCancellation.h"
#include "../playback/PlaybackPreparation.h"
#include "../playback/PlaybackRetirement.h"
#include "../playback/PreparationContracts.h"
#include "../playback/PreparedTimelineStarts.h"
#include "../playback/ServicePreparation.h"
#include "../playback/SharedStart.h"
#include "../playback/StartPublication.h"
#include "../playback/VoiceInstallPlan.h"
#include "../playback/VoicePublication.h"
#include "../schedule/LeafPreparation.h"
#include "../schedule/MaterializeSchedule.h"
#include "../schedule/MaterializedSchedule.h"
#include "../schedule/NativeTransition.h"
#include "CompositeSelection.h"
#include "ContainerSelection.h"
#include "FrontierPath.h"
#include "MusicPlayback.h"
#include "NestedVariableFrontier.h"
#include "PreparationContext.h"
#include "QueuePlayback.h"
#include "QueueResources.h"
#include "TraversalPlan.h"
#include "VariableControlInitial.h"
#include "VariableControlReplacement.h"
#include "VariableSelection.h"

#include "harken/core/LogicAllocCheckpoint.h"
#include "harken/core/PackReadinessContract.h"
#include "harken/core/PlayablePropertyCut.h"
#include "harken/core/VariableControlGrid.h"
#include "harken/media/ExternalMediaRoot.h"
#include "harken/media/PackLogicImage.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstddef>
#include <memory>
#include <new>
#include <tuple>
#include <utility>
#include <vector>

namespace harken_api {

bool ResolveVariableScheduleMember(harken::Engine&, const harken::EnginePlayableServiceRow&,
    const harken::EnginePlayableMemberReference&, bool*) noexcept;

harken::GridEvaluationStatus CollectSharedVariableControlInputs(
    const harken::ContainerProgramViewV3& program,
    SharedVariableControlDecisionPlan* out) noexcept {
    if (out == nullptr) return harken::GridEvaluationStatus::Invalid;
    *out = {};
    const bool discretePresent = program.discreteRowCount != 0;
    const bool continuousPresent = program.continuousRowCount != 0;
    if (program.discreteTiming > 1 || program.continuousTiming > 1 ||
        (program.discreteTiming == 1 &&
         program.evaluationPeriodFrames == 0) ||
        program.discreteAxisCount > 32 || program.continuousAxisCount > 32 ||
        discretePresent != (program.discreteAxisCount != 0) ||
        (!continuousPresent && program.continuousAxisCount != 0) ||
        (!discretePresent && !continuousPresent)) {
        return harken::GridEvaluationStatus::Invalid;
    }
    out->variableCount =
        program.discreteAxisCount + program.continuousAxisCount;
    for (std::uint32_t axis = 0; axis < program.discreteAxisCount; ++axis) {
        out->variableIds[axis] = program.discreteAxes[axis].variableId;
    }
    for (std::uint32_t axis = 0; axis < program.continuousAxisCount; ++axis) {
        out->variableIds[program.discreteAxisCount + axis] =
            program.continuousAxes[axis].variableId;
    }
    for (std::uint32_t axis = 0; axis < out->variableCount; ++axis) {
        bool duplicate = false;
        for (std::uint32_t unique = 0; unique < out->uniqueVariableCount;
             ++unique) {
            duplicate = out->uniqueVariableIds[unique] ==
                        out->variableIds[axis];
            if (duplicate) break;
        }
        if (!duplicate) {
            out->uniqueVariableIds[out->uniqueVariableCount++] =
                out->variableIds[axis];
        }
    }
    return harken::GridEvaluationStatus::Ok;
}

ScheduleMaterializeStatus PrefixContainerChildSchedule(
    const harken::ContainerProgramViewV3& program,
    std::uint32_t childStableOrdinal,
    MaterializedScheduleSet* out) noexcept {
    if (out == nullptr) return ScheduleMaterializeStatus::Invalid;
    const harken::ContainerChildProgramViewV2* child =
        FindQueueChild(program, childStableOrdinal);
    if (child == nullptr) return ScheduleMaterializeStatus::Invalid;
    if (child->playable.kind == harken::PlayableKindV1::Sound) {
        // Reset the output in place to avoid another full schedule on the stack.
        std::fill(out->leaves.begin(), out->leaves.end(), MaterializedScheduleLeaf{});
        out->leafCount = 1;
        out->zeroWorkCompletionOffsetFrames = 0;
        out->hasZeroWorkCompletion = false;
        out->leaves[0].leaf = child->playable;
        out->leaves[0].selectionCount = 1;
        out->leaves[0].selectedOrdinals[0] = childStableOrdinal;
        out->leaves[0].stableLeafOrdinal = 1;
        return ScheduleMaterializeStatus::Ok;
    }
    if (child->playable.kind == harken::PlayableKindV1::Container) {
        return ScheduleMaterializeStatus::Ok;
    }
    if (child->playable.kind != harken::PlayableKindV1::Track &&
        child->playable.kind != harken::PlayableKindV1::Segment) {
        return ScheduleMaterializeStatus::Dynamic;
    }
    return ScheduleMaterializeStatus::Ok;
}

bool PrefixNestedQueueSchedule(const harken::EnginePlayableServiceRow& row,
    MaterializedScheduleSet& materialized) noexcept {
    if (!row.parentService.Valid()) return true;
    if (row.selectionCount == 0) return false;
    const auto prefix = row.selectionCount - 1u;
    for (std::uint32_t index = 0; index < materialized.leafCount; ++index) {
        auto& leaf = materialized.leaves[index];
        if (prefix > leaf.selectedOrdinals.size() - leaf.selectionCount) return false;
        std::move_backward(leaf.selectedOrdinals.begin(), leaf.selectedOrdinals.begin() + leaf.selectionCount,
            leaf.selectedOrdinals.begin() + leaf.selectionCount + prefix);
        std::move_backward(leaf.pathTrackIds.begin(), leaf.pathTrackIds.begin() + leaf.selectionCount,
            leaf.pathTrackIds.begin() + leaf.selectionCount + prefix);
        for (std::uint32_t parent = 0; parent < prefix; ++parent) {
            leaf.selectedOrdinals[parent] = row.selectionPath[parent].childOrdinal;
            leaf.pathTrackIds[parent] = {};
        }
        leaf.selectionCount += prefix;
    }
    return true;
}

ScheduleMaterializeStatus MaterializeContainerChildSchedule(
    const harken::PlayableWorldViewV1& world,
    const harken::ContainerProgramViewV3& program,
    std::uint32_t childStableOrdinal, std::uint64_t sampleRate,
    MaterializedScheduleSet* out) noexcept {
    const ScheduleMaterializeStatus prefix =
        PrefixContainerChildSchedule(program, childStableOrdinal, out);
    if (prefix != ScheduleMaterializeStatus::Ok) return prefix;
    const harken::ContainerChildProgramViewV2* child =
        FindQueueChild(program, childStableOrdinal);
    if (child == nullptr) return ScheduleMaterializeStatus::Invalid;
    if (child->playable.kind == harken::PlayableKindV1::Container) {
        return MaterializeVariableControlNestedSchedule(
            world, program, childStableOrdinal, sampleRate, out);
    }
    if (child->playable.kind == harken::PlayableKindV1::Sound) {
        return ScheduleMaterializeStatus::Ok;
    }
    MaterializedScheduleSet materialized{};
    const ScheduleMaterializeStatus status = MaterializeSchedule(
        world, child->playable, sampleRate, &materialized);
    if (status != ScheduleMaterializeStatus::Ok &&
        status != ScheduleMaterializeStatus::ZeroWork) {
        return status;
    }
    for (std::uint32_t index = 0; index < materialized.leafCount; ++index) {
        MaterializedScheduleLeaf& leaf = materialized.leaves[index];
        if (leaf.selectionCount >= leaf.selectedOrdinals.size()) {
            return ScheduleMaterializeStatus::Capacity;
        }
        std::move_backward(
            leaf.selectedOrdinals.begin(),
            leaf.selectedOrdinals.begin() + leaf.selectionCount,
            leaf.selectedOrdinals.begin() + leaf.selectionCount + 1u);
        std::move_backward(
            leaf.pathTrackIds.begin(),
            leaf.pathTrackIds.begin() + leaf.selectionCount,
            leaf.pathTrackIds.begin() + leaf.selectionCount + 1u);
        leaf.pathTrackIds[0] = {};
        leaf.selectedOrdinals[0] = childStableOrdinal;
        ++leaf.selectionCount;
    }
    *out = materialized;
    return status;
}

ScheduleMaterializeStatus MaterializeContainerChildSchedule(
    const harken::PackPlaybackView& world,
    const harken::ContainerProgramViewV3& program,
    std::uint32_t childStableOrdinal, std::uint64_t sampleRate,
    std::uint32_t maxKnownScheduleLeaves,
    std::uint32_t maxTrackSegmentScheduleDepth,
    MaterializedScheduleSet* out) noexcept {
    const ScheduleMaterializeStatus prefix =
        PrefixContainerChildSchedule(program, childStableOrdinal, out);
    if (prefix != ScheduleMaterializeStatus::Ok) return prefix;
    const harken::ContainerChildProgramViewV2* child =
        FindQueueChild(program, childStableOrdinal);
    if (child == nullptr) return ScheduleMaterializeStatus::Invalid;
    if (child->playable.kind == harken::PlayableKindV1::Sound) {
        return ScheduleMaterializeStatus::Ok;
    }
    if (child->playable.kind == harken::PlayableKindV1::Container) {
        return MaterializeVariableControlNestedSchedule(
            world, program, childStableOrdinal, sampleRate, out);
    }
    MaterializedScheduleSet materialized{};
    const ScheduleMaterializeStatus status = MaterializeSchedule(
        world, child->playable, sampleRate, maxKnownScheduleLeaves,
        maxTrackSegmentScheduleDepth, &materialized);
    if (status != ScheduleMaterializeStatus::Ok &&
        status != ScheduleMaterializeStatus::ZeroWork) {
        return status;
    }
    for (std::uint32_t index = 0; index < materialized.leafCount; ++index) {
        MaterializedScheduleLeaf& leaf = materialized.leaves[index];
        if (leaf.selectionCount >= leaf.selectedOrdinals.size()) {
            return ScheduleMaterializeStatus::Capacity;
        }
        std::move_backward(
            leaf.selectedOrdinals.begin(),
            leaf.selectedOrdinals.begin() + leaf.selectionCount,
            leaf.selectedOrdinals.begin() + leaf.selectionCount + 1u);
        std::move_backward(
            leaf.pathTrackIds.begin(),
            leaf.pathTrackIds.begin() + leaf.selectionCount,
            leaf.pathTrackIds.begin() + leaf.selectionCount + 1u);
        leaf.pathTrackIds[0] = {};
        leaf.selectedOrdinals[0] = childStableOrdinal;
        ++leaf.selectionCount;
    }
    *out = materialized;
    return status;
}

VnObjectId PlayableWorldProjectId(const harken::PlayableWorldViewV1& world) noexcept {
    return world.identity.projectId;
}

VnObjectId PlayableWorldProjectId(const harken::PackPlaybackView& world) noexcept {
    return world.ProjectId();
}

std::uint64_t VariableControlWorldGeneration(
    const harken::PlayableWorldViewV1& world,
    const harken::PackPartitionLease*) noexcept {
    return world.generation;
}

std::uint64_t VariableControlWorldGeneration(
    const harken::PackPlaybackView& world,
    const harken::PackPartitionLease* packLease) noexcept {
    return packLease != nullptr ? packLease->compositeGeneration
                                : world.CompositeGeneration();
}

void BindVariableControlWorldAuthority(
    harken::Engine& engine,
    harken::EnginePlayableServiceRow& row,
    const harken::PlayableWorldViewV1& world) noexcept {
    const harken::PlayableWorldViewV1 currentWorld =
        engine.variables.CurrentPlayableWorld();
    row.variableControlWorldUsesCurrentAuthority =
        world.generation == currentWorld.generation &&
        world.properties == currentWorld.properties &&
        world.occurrences == currentWorld.occurrences &&
        world.trackSchedules == currentWorld.trackSchedules &&
        world.segmentSchedules == currentWorld.segmentSchedules &&
        world.containers == currentWorld.containers;
    row.VariableControlWorld() =
        row.variableControlWorldUsesCurrentAuthority
            ? harken::PlayableWorldViewV1{}
            : world;
    // A nested queue may first resolve its successor after the initial
    // scheduling window. Its parent must carry the same world as the control.
    row.containerLoopAuthorityKind = row.variableControlWorldUsesCurrentAuthority
        ? harken::PlayableExecutionAuthorityKind::CurrentWorld
        : harken::PlayableExecutionAuthorityKind::FrozenWorld;
    row.ContainerLoopWorld() = world;
}

void BindVariableControlWorldAuthority(
    harken::Engine&,
    harken::EnginePlayableServiceRow& row,
    const harken::PackPlaybackView&) noexcept {
    row.variableControlWorldUsesCurrentAuthority = false;
    row.VariableControlWorld() = {};
    row.containerLoopAuthorityKind = harken::PlayableExecutionAuthorityKind::Pack;
    row.ContainerLoopWorld() = {};
}

ScheduleMaterializeStatus MaterializeVariableControlDiscreteSchedule(
    const harken::PlayableWorldViewV1& world,
    const harken::ContainerProgramViewV3& program,
    std::uint32_t childStableOrdinal,
    std::uint64_t sampleRate,
    MaterializedScheduleSet* out) noexcept {
    // VariableControl selections may point at a nested Container. Resolve
    // its deterministic one-child path just like the Pack authority path;
    // treating the Container as a leaf would make the retarget preflight
    // reject a valid nested tree before any transition is prepared.
    const auto* child = FindQueueChild(program, childStableOrdinal);
    if (child != nullptr && child->playable.kind ==
                                harken::PlayableKindV1::Container) {
        return MaterializeVariableControlNestedSchedule(
            world, program, childStableOrdinal, sampleRate, out);
    }
    return MaterializeContainerChildSchedule(
        world, program, childStableOrdinal, sampleRate, out);
}

ScheduleMaterializeStatus MaterializeVariableControlDiscreteSchedule(
    const harken::PackPlaybackView& world,
    const harken::ContainerProgramViewV3& program,
    std::uint32_t childStableOrdinal,
    std::uint64_t sampleRate,
    MaterializedScheduleSet* out) noexcept {
    return MaterializeVariableControlSoundChildSchedule(
        world, program, childStableOrdinal, sampleRate, out);
}

struct VariableControlRetargetSelectionGuard {
    harken::Engine* engine = nullptr;
    VariableControlRetargetTreeScratch* tree = nullptr;
    ~VariableControlRetargetSelectionGuard() noexcept {
        if (engine == nullptr || tree == nullptr) return;
        for (std::uint32_t index = tree->selectionPlayCount; index-- > 0;) {
            if (tree->selectionPlays[index].Valid()) {
                (void)engine->selectionMemory.CancelPreparedPlay(
                    &tree->selectionPlays[index]);
            }
        }
        tree->selectionPlayCount = 0;
    }
};

bool SetNestedVariableControlPropertyPath(harken::EnginePlayableServiceRow& service,
    const harken::EnginePlayableServiceRow& parent,
    const std::vector<harken::EngineFrontierWorkItem>& policies,
    std::uint32_t policyCount, std::uint32_t policyIndex,
    bool includeSelectedChild) noexcept {
    std::array<std::uint32_t, harken::kSelectionPathNodeCapacity> reverse{};
    std::uint32_t count = 0;
    while (policyIndex != UINT32_MAX) {
        if (policyIndex >= policyCount || policyCount > policies.size() || count == reverse.size()) return false;
        const auto& node = policies[policyIndex];
        if (node.parentIndex != UINT32_MAX && node.parentIndex >= policyIndex) return false;
        reverse[count++] = policyIndex;
        policyIndex = node.parentIndex;
    }
    const bool inherited = parent.VariableControlPropertyRoot().stableId != VnObjectId{};
    const auto prefix = inherited ? parent.selectionCount : 0u;
    const auto suffix = count + static_cast<std::uint32_t>(includeSelectedChild);
    if (count == 0 || suffix > service.selectedChildOrdinals.size() ||
        prefix > service.selectedChildOrdinals.size() - suffix ||
        prefix > parent.containerInstanceCount || parent.ownerInstance == 0) return false;
    const auto root = inherited ? parent.VariableControlPropertyRoot() : parent.root;
    service.selectionPath.Clear();
    service.selectedChildOrdinals.Clear();
    service.containerInstances.Clear();
    std::copy_n(parent.selectionPath.begin(), prefix, service.selectionPath.begin());
    std::copy_n(parent.selectedChildOrdinals.begin(), prefix, service.selectedChildOrdinals.begin());
    std::copy_n(parent.containerInstances.begin(), prefix, service.containerInstances.begin());
    const auto firstOrdinal = policies[reverse[count - 1u]].occurrenceOrdinal;
    service.selectionPath[prefix] = MakeContainerSelectionPathNode(parent.root.stableId, firstOrdinal);
    service.selectedChildOrdinals[prefix] = firstOrdinal;
    service.containerInstances[prefix] = parent.ownerInstance;
    for (std::uint32_t index = 1; index < suffix; ++index) {
        const auto& ancestor = policies[reverse[count - index]];
        const auto ordinal = index < count
            ? policies[reverse[count - index - 1u]].occurrenceOrdinal : ancestor.selectedOrdinal;
        if (ancestor.authored.kind != harken::PlayableKindV1::Container || ancestor.instance == 0 ||
            ancestor.instanceEpoch == 0) return false;
        service.selectionPath[prefix + index] = MakeContainerSelectionPathNode(ancestor.authored.stableId, ordinal);
        service.selectedChildOrdinals[prefix + index] = ordinal;
        service.containerInstances[prefix + index] = ancestor.instance;
    }
    service.selectionCount = service.containerInstanceCount = prefix + suffix;
    if (includeSelectedChild) service.root = root;
    else service.VariableControlPropertyRoot() = root;
    return true;
}

// A prepared outer controller may alias a leaf through another controller.
// Drop those unpublished references before resetting services in reverse order.
static void DetachRetargetControllerMembers(harken::Engine& engine,
    const VariableControlRetargetTreeScratch& tree) noexcept {
    for (std::uint32_t i = 0; i < tree.nestedVariableControlCount; ++i) {
        if (auto* controller = engine.ResolvePlayableService(tree.nestedServices[i]))
            engine.ClearPlayableMemberReferences(StorageBasesForRow(engine, *controller).member,
                                                 engine.playableStorage.memberStride);
    }
}

bool CancelVariableControlRetargetSubtree(
    harken::Engine& engine, VariableControlRetargetTreeScratch* tree,
    std::array<harken::PreparedPlayableInstance,
               harken::kMaxKnownScheduleLeaves>& leafPrepared) noexcept {
    if (tree == nullptr) return false;
    DetachRetargetControllerMembers(engine, *tree);
    for (std::uint32_t index = tree->containerCount; index-- > 0;) {
        auto& queue = tree->containerQueues[index];
        if (queue.current.active && !CancelRetargetQueueCurrent(queue)) {
            engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
            return false;
        }
        if (queue.engine != nullptr && !CancelQueueInstanceOwner(&queue)) {
            engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
            return false;
        }
        queue = {};
    }
    for (std::uint32_t index = tree->selectionPlayCount; index-- > 0;) {
        if (tree->selectionPlays[index].Valid()) {
            (void)engine.selectionMemory.CancelPreparedPlay(
                &tree->selectionPlays[index]);
        }
    }
    tree->selectionPlayCount = 0;
    if (tree->queueSuccessor.Valid()) {
        (void)engine.playableInstances.CancelPrepared(&tree->queueSuccessor);
    }
    for (std::uint32_t index = tree->nestedCount; index-- > 0;) {
        if (tree->nestedInstances[index].Valid()) {
            (void)engine.playableInstances.CancelPrepared(
                &tree->nestedInstances[index]);
        }
    }
    for (std::uint32_t index = tree->nestedVariableControlCount; index-- > 0;) {
        if (tree->nestedContinuousDecisions[index].Valid())
            (void)engine.decisions.CancelPreparedReservation(&tree->nestedContinuousDecisions[index]);
        if (tree->committedNestedContinuousDecisions[index].Valid() &&
            !RetireNestedVariableControlDecision(engine, tree->committedNestedContinuousDecisions[index])) {
            engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
            return false;
        }
        tree->committedNestedContinuousDecisions[index] = {};
        if (tree->nestedVariableControlDecisions[index].Valid()) {
            (void)engine.decisions.CancelPreparedReservation(
                &tree->nestedVariableControlDecisions[index]);
        }
        if (tree->committedNestedVariableControlDecisions[index].Valid()) {
            if (!RetireNestedVariableControlDecision(
                    engine, tree->committedNestedVariableControlDecisions[index])) {
                engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
                return false;
            }
            tree->committedNestedVariableControlDecisions[index] = {};
        }
        if (tree->nestedVariableControlInstances[index].Valid()) {
            (void)engine.variableControlInstances.CancelPreparedAcquire(
                &tree->nestedVariableControlInstances[index]);
        } else if (tree->committedNestedVariableControls[index].Valid()) {
            (void)engine.variableControlInstances.Release(
                tree->committedNestedVariableControls[index]);
        }
        if (auto* service = engine.ResolvePlayableService(tree->nestedServices[index])) {
            if (!service->frontierLifetimePin.Release()) {
                engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
                return false;
            }
            service->frontierLifetimeEntry = {};
            if (ResetPlayableStartRow(engine, *service) !=
                PlayableStartResetResult::Released) return false;
            tree->nestedServices[index] = {};
        }
    }
    for (std::uint32_t index = harken::kMaxKnownScheduleLeaves; index-- > 0;) {
        if (leafPrepared[index].Valid()) {
            (void)engine.playableInstances.CancelPrepared(&leafPrepared[index]);
        }
    }
    for (std::uint32_t index = tree->containerCount; index-- > 0;) {
        if (tree->containerRows[index].Valid()) {
            (void)engine.containerPlayback.Cancel(&tree->containerRows[index]);
        }
        if (auto* service = engine.ResolvePlayableService(tree->containerServices[index])) {
            if (ResetPlayableStartRow(engine, *service) !=
                PlayableStartResetResult::Released) return false;
        }
    }
    tree->Reset();
    return true;
}

bool CommitVariableControlRetargetSubtree(
    harken::Engine& engine, VariableControlRetargetTreeScratch* tree,
    std::array<harken::PreparedPlayableInstance,
               harken::kMaxKnownScheduleLeaves>& leafPrepared,
    harken::LogicCommitSequence sequence, PreparedTimelineStarts& starts) noexcept {
    if (tree == nullptr || sequence == 0) return false;
    const auto rollbackCommitted = [&]() noexcept {
        starts.Cancel();
        DetachRetargetControllerMembers(engine, *tree);
        for (std::uint32_t index = tree->containerCount; index-- > 0;) {
            auto& queue = tree->containerQueues[index];
            if (!queue.current.active) continue;
            if (!CancelRetargetQueueCurrent(queue)) {
engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
                return;
            }
            queue.current = {};
        }
        // The incoming root is already live when this helper is called. It
        // owns every committed descendant, so retiring it removes the whole
        // partial subtree while prepared tails remain cancellable below.
        const auto root = tree->containerCount == 0
            ? harken::PlayableInstanceHandle{}
            : tree->containerInstances[0];
        if (root != 0 && engine.playableInstances.Classify(root).live) {
            RetirePlayableInstanceTree(
                engine, root, harken::PlayableTerminalKind::ParentCancellation);
        }
        for (std::uint32_t index = tree->nestedCount; index-- > 0;) {
            if (tree->nestedInstances[index].Valid()) {
                (void)engine.playableInstances.CancelPrepared(
                    &tree->nestedInstances[index]);
            }
        }
        for (std::uint32_t index = tree->nestedVariableControlCount; index-- > 0;) {
            if (tree->nestedContinuousDecisions[index].Valid())
                (void)engine.decisions.CancelPreparedReservation(&tree->nestedContinuousDecisions[index]);
            if (tree->committedNestedContinuousDecisions[index].Valid() &&
                !RetireNestedVariableControlDecision(engine, tree->committedNestedContinuousDecisions[index])) {
engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
                return;
            }
            tree->committedNestedContinuousDecisions[index] = {};
            if (tree->nestedVariableControlDecisions[index].Valid()) {
                (void)engine.decisions.CancelPreparedReservation(
                    &tree->nestedVariableControlDecisions[index]);
            }
            if (tree->committedNestedVariableControlDecisions[index].Valid()) {
                const auto decision =
                    tree->committedNestedVariableControlDecisions[index];
                if (!RetireNestedVariableControlDecision(engine, decision)) {
engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
                    return;
                }
                tree->committedNestedVariableControlDecisions[index] = {};
            }
            if (tree->committedNestedVariableControls[index].Valid()) {
                (void)engine.variableControlInstances.Release(
                    tree->committedNestedVariableControls[index]);
                tree->committedNestedVariableControls[index] = {};
            } else if (tree->nestedVariableControlInstances[index].Valid()) {
                (void)engine.variableControlInstances.CancelPreparedAcquire(
                    &tree->nestedVariableControlInstances[index]);
            }
            if (auto* service = engine.ResolvePlayableService(tree->nestedServices[index])) {
                if (!service->frontierLifetimePin.Release()) {
engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
                    return;
                }
                service->frontierLifetimeEntry = {};
                if (ResetPlayableStartRow(engine, *service) !=
                    PlayableStartResetResult::Released) {
                    engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
                    return;
                }
                tree->nestedServices[index] = {};
            }
        }
        for (std::uint32_t index = harken::kMaxKnownScheduleLeaves;
             index-- > 0;) {
            if (leafPrepared[index].Valid()) {
                (void)engine.playableInstances.CancelPrepared(
                    &leafPrepared[index]);
            }
        }
        for (std::uint32_t index = tree->containerCount; index-- > 0;) {
            if (tree->containerRows[index].Valid()) {
                (void)engine.containerPlayback.Cancel(
                    &tree->containerRows[index]);
            }
        }
        for (std::uint32_t index = tree->selectionPlayCount; index-- > 0;) {
            if (tree->selectionPlays[index].Valid()) {
                (void)engine.selectionMemory.CancelPreparedPlay(
                    &tree->selectionPlays[index]);
            }
        }
        tree->selectionPlayCount = 0;
    };
    for (std::uint32_t index = 0; index < tree->nestedCount; ++index) {
        if (!engine.playableInstances.CommitPrepared(
                &tree->nestedInstances[index])) {
            rollbackCommitted();
            return false;
        }
        tree->committedNestedCount = index + 1u;
    }
    for (std::uint32_t index = 0;
         index < tree->nestedVariableControlCount; ++index) {
        auto* service = engine.ResolvePlayableService(tree->nestedServices[index]);
        if (service == nullptr) { rollbackCommitted(); return false; }
        harken::DecisionToken committedDecision{};
        if (!engine.decisions.CommitPreparedReservation(
                &tree->nestedVariableControlDecisions[index], sequence,
                &committedDecision)) {
            rollbackCommitted();
            return false;
        }
        tree->committedNestedVariableControlDecisions[index] =
            committedDecision;
        if (!engine.variableControlInstances.CommitPreparedAcquire(
                &tree->nestedVariableControlInstances[index],
                &service->variableControlInstance)) {
            rollbackCommitted();
            return false;
        }
        tree->committedNestedVariableControls[index] = service->variableControlInstance;
        const auto side =
            tree->nestedVariableControlDecisionContinuous[index]
                ? harken::VariableControlSide::Continuous
                : harken::VariableControlSide::Discrete;
        if (!engine.variableControlInstances.ActivateSide(
                tree->committedNestedVariableControls[index], side,
                committedDecision, tree->nestedVariableControlBanks[index])) {
            rollbackCommitted();
            return false;
        }
        if (tree->nestedContinuousDecisions[index].Valid()) {
            auto& continuous = tree->committedNestedContinuousDecisions[index];
            if (!engine.decisions.CommitPreparedReservation(&tree->nestedContinuousDecisions[index],
                    sequence, &continuous) ||
                !engine.variableControlInstances.ActivateSide(service->variableControlInstance,
                    harken::VariableControlSide::Continuous, continuous, tree->nestedVariableControlBanks[index])) {
                rollbackCommitted();
                return false;
            }
            service->variableControlContinuousDecision = continuous;
        }
    }
    for (std::uint32_t index = 0; index < harken::kMaxKnownScheduleLeaves;
         ++index) {
        if (!leafPrepared[index].Valid()) continue;
        if (!engine.playableInstances.CommitPrepared(&leafPrepared[index])) {
            rollbackCommitted();
            return false;
        }
    }
    if (tree->queueSuccessor.Valid() &&
        !engine.playableInstances.CommitPrepared(&tree->queueSuccessor)) {
        rollbackCommitted();
        return false;
    }
    for (std::uint32_t index = 0; index < tree->containerCount; ++index) {
        auto& queue = tree->containerQueues[index];
        if (queue.engine != nullptr && !CommitQueueInstanceOwner(&queue)) {
            rollbackCommitted();
            return false;
        }
        if (queue.current.active && !CommitRetargetQueueCurrent(queue, sequence)) {
            rollbackCommitted();
            return false;
        }
        if (!engine.containerPlayback.Commit(&tree->containerRows[index])) {
            rollbackCommitted();
            return false;
        }
        tree->committedContainerCount = index + 1u;
        if (tree->containerPrograms[index] != nullptr &&
            tree->containerPrograms[index]->mode == harken::ContainerModeV1::VariableControl) continue;
        if (!engine.containerPlayback.SetActiveChild(
                tree->containerInstances[index],
                tree->containerActiveChildren[index],
                engine.playableInstances.Classify(
                    tree->containerActiveChildren[index]).scheduleEpoch)) {
            rollbackCommitted();
            return false;
        }
    }
    if (tree->selectionPlayCount != 0) {
        if (tree->selectionTicket == 0) {
            rollbackCommitted();
            return false;
        }
        for (std::uint32_t index = 0; index < tree->selectionPlayCount;
             ++index) {
            if (engine.selectionMemory.CommitPreparedPlay(
                    &tree->selectionPlays[index], tree->selectionTicket) !=
                harken::SelectionMemoryStatusV1::Ok) {
                rollbackCommitted();
                return false;
            }
        }
        tree->selectionPlayCount = 0;
    }
    for (std::uint32_t index = 0; index < tree->containerCount; ++index) {
        auto* service = engine.ResolvePlayableService(tree->containerServices[index]);
        if (service == nullptr || !CommitPreparedServiceOwner(&engine, service)) {
            rollbackCommitted();
            return false;
        }
    }
    return true;
}

bool PrepareRetargetNestedDecisions(PreparedTimelineStarts& starts,
    harken::PlayableInstanceHandle root, std::uint64_t onset,
    const VariableControlRetargetTreeScratch& tree) noexcept {
    if (!starts.PrepareDecisions(root, onset, tree.nestedVariableControlDecisions.data(),
            tree.nestedVariableControlCount)) return false;
    for (std::uint32_t index = 0; index < tree.nestedVariableControlCount; ++index)
        if (tree.nestedContinuousDecisions[index].Valid() &&
            !starts.PrepareDecision(root, onset, tree.nestedContinuousDecisions[index].Token())) return false;
    for (std::uint32_t index = 0; index < tree.containerCount; ++index)
        if (tree.containerQueues[index].current.decision.Valid() &&
            !starts.PrepareDecision(root, onset, tree.containerQueues[index].current.decision.Token())) return false;
    return true;
}

InitialFrontierPrepareStatus PrepareInitialVariableControlFrontier(harken::Engine& engine,
    harken::EngineActionPlayScratch& scratch, harken::LogicCommitSequence sequence) noexcept {
    if (engine.initialFrontierWorkspaceOccupied) return InitialFrontierPrepareStatus::Failed;
    engine.initialFrontierWorkspaceOccupied = true;
    struct WorkspaceRelease {
        bool& occupied;
        ~WorkspaceRelease() { occupied = false; }
    } workspaceRelease{engine.initialFrontierWorkspaceOccupied};
    auto& row = *scratch.row;
    auto& storage = scratch.storage;
    auto& privateBatch = scratch.privateInitialVcPageCohort;
    const bool variableControl = scratch.variableControl || scratch.variableControlCommitted;
    auto* signal = scratch.initialQueueSignalAdmission.get();
    auto* signalParent = signal != nullptr ? engine.ResolvePlayableService(signal->service) : nullptr;
    const auto findQueue = [&](const harken::EngineInitialFrontierSide& side) noexcept {
        harken::EngineActionPlayScratch::InitialSourceAdmission* found = nullptr;
        for (auto& owned : scratch.initialSourceAdmissions) {
            if (owned == nullptr || !SameCanonicalDecision(owned->decision, side.decision) ||
                !harken::Engine::SameSelectionServiceReference(owned->service, side.service)) continue;
            if (found != nullptr) return static_cast<harken::EngineActionPlayScratch::InitialSourceAdmission*>(nullptr);
            found = owned.get();
        }
        return found;
    };
    std::uint64_t entryFrame = row.startFrame;
    for (const auto& queue : scratch.initialSourceAdmissions) {
        if (queue == nullptr) return InitialFrontierPrepareStatus::Failed;
        entryFrame = std::min(entryFrame, queue->entryFrame);
    }
    if (signal != nullptr && (signalParent == nullptr || !scratch.frontierSignal.Valid() ||
        privateBatch.pageBatchSelected || row.pendingImmediateEntry)) return InitialFrontierPrepareStatus::Failed;
    const bool reusePrivateBatch = privateBatch.pageBatchSelected;
    const auto* sourceRoot = ScheduleSourceNativeForestOwner(engine, scratch);
    const auto executionOrdinal = sourceRoot != nullptr ? sourceRoot->continuationOrder.executionOrdinal
        : signal != nullptr ? scratch.continuationOrder.executionOrdinal
        : row.Invocation().actionFiring != 0 ? row.Invocation().actionExecutionOrdinal : 0u;
    if (executionOrdinal == UINT32_MAX) return InitialFrontierPrepareStatus::Failed;
    if (row.frontierEntry.Valid() || (reusePrivateBatch
            ? !ValidatePrivateInitialVcPageBatch(engine, scratch)
            : scratch.queueTransactions.Valid())) return InitialFrontierPrepareStatus::Failed;
    scratch.continuationTransportEpoch = engine.timelinePool.Epoch();
    scratch.continuationOrder.logicCommitSequence = sequence;
    VnRuntimeFaultCategory coordinatorFailure = VN_RUNTIME_FAULT_INTERNAL_STATE;
    if (row.pendingImmediateEntry) {
        return PrepareFrontierCoordinator(engine, scratch, NativeEntryOwnerIdentity(engine, row),
            row.Invocation().worldGeneration,
            row.root.expectedProgramSemanticFingerprint, entryFrame,
            sequence, true, &coordinatorFailure)
            ? InitialFrontierPrepareStatus::Ready
            : FrontierFailure(coordinatorFailure);
    }
    if (scratch.initialForestCancellationSealed) return InitialFrontierPrepareStatus::Failed;
    if (scratch.nativeEntryCoordinatorReserved) {
        const auto& descriptor = scratch.frontierDescriptor;
        harken::DecisionReserveRequest reserved{};
        reserved.ticket.sequence = sequence;
        reserved.world = row.Invocation().worldGeneration;
        reserved.transport = scratch.continuationTransportEpoch;
        reserved.expectedContinuationGeneration = storage.generation;
        reserved.sliceCount = 1;
        if ((signal == nullptr && sourceRoot != &scratch) || !(descriptor.entry.owner == NativeEntryOwnerIdentity(engine, row)) ||
            descriptor.entry.attempt != storage.generation || !descriptor.primary.Exact() ||
            descriptor.worldGeneration != reserved.world ||
            !MatchesNativeEntryCoordinatorReservation(engine, scratch, reserved) ||
            !engine.timelinePool.MatchesCommittedScheduleGroupSlice(scratch.frontierPrimary, descriptor.primary))
            return InitialFrontierPrepareStatus::Failed;
    } else if (!PrepareFrontierCoordinator(engine, scratch, NativeEntryOwnerIdentity(engine, row), row.Invocation().worldGeneration,
            row.root.expectedProgramSemanticFingerprint, entryFrame, sequence, false, &coordinatorFailure))
        return FrontierFailure(coordinatorFailure);
    auto& captures = engine.timelineGroupCaptureScratch;
    const auto groupCount = engine.timelinePool.CaptureLiveScheduleGroups(captures.data(), captures.size());
    if (groupCount > captures.size()) return InitialFrontierPrepareStatus::Failed;
    scratch.initialFrontierSideCount = 0;
    const auto addSide = [&](harken::EnginePlayableServiceRow& service,
        harken::DecisionToken decision, harken::ArmGroupToken armGroup) {
        if (!decision.Valid()) return true;
        if (scratch.initialFrontierSideCount >= storage.initialFrontierSides.size()) return false;
        auto& side = storage.initialFrontierSides[scratch.initialFrontierSideCount];
        side = {PlayableServiceReference(service), decision, armGroup, {}};
        for (std::size_t index = 0; index < groupCount; ++index)
            if (captures[index].identity.decision.slot == decision.slot &&
                captures[index].identity.decision.generation == decision.generation &&
                captures[index].identity.sliceIndex == 0) side.group = captures[index].identity;
        if (!side.group.Exact()) return false;
        auto& participant = storage.initialFrontierParticipants[scratch.initialFrontierSideCount++];
        participant = {};
        participant.kind = harken::DecisionParticipantKind::Subdecision;
        participant.slot = decision.slot;
        participant.generation = decision.generation;
        return true;
    };
    const auto addControl = [&](harken::EnginePlayableServiceRow& service) {
        return addSide(service, service.variableControlDiscreteDecision, service.variableControlDiscreteArmGroup) &&
            addSide(service, service.variableControlContinuousDecision, service.variableControlContinuousArmGroup);
    };
    if ((signal != nullptr && !addSide(*signalParent, signal->decision, signal->armGroup)) ||
        (variableControl && !addControl(row))) return InitialFrontierPrepareStatus::Failed;
    for (std::uint32_t index = 0; index < scratch.variableControlNestedVariableControlCount; ++index) {
        auto* service = engine.ResolvePlayableService(scratch.variableControlNestedServices[index]);
        if (service == nullptr || !addControl(*service)) return InitialFrontierPrepareStatus::Failed;
    }
    for (const auto& queue : scratch.initialSourceAdmissions) {
        auto* service = queue == nullptr ? nullptr : engine.ResolvePlayableService(queue->service);
        if (service == nullptr || queue->entryFrame != entryFrame ||
            !addSide(*service, queue->decision, queue->armGroup)) return InitialFrontierPrepareStatus::Failed;
    }
    scratch.initialFrontierParticipantCount = scratch.initialFrontierSideCount;
    if ((signal != nullptr || scratch.nativeEntryForestRoot) &&
        !VisitInitialScheduleAttempts(engine, scratch, [&](auto& child) noexcept {
        if (&child == &scratch || !child.nativeEntryDomain) return true;
        const auto parentEntry = signal != nullptr ? scratch.frontierDescriptor.entry
            : row.nativeEntryDependency != nullptr ? row.nativeEntryDependency->entry : harken::FrontierEntryReceiptRef{};
        if (child.row == nullptr || child.row->nativeEntryDependency == nullptr ||
            !(child.row->nativeEntryDependency->entry == parentEntry) ||
            !child.frontierDescriptor.entry.Valid()) return false;
        if (child.row->startFrame != entryFrame) return true;
        if (scratch.initialFrontierParticipantCount >= storage.initialFrontierParticipants.size()) return false;
        auto& participant = storage.initialFrontierParticipants[scratch.initialFrontierParticipantCount++];
        participant = {};
        participant.kind = harken::DecisionParticipantKind::Subdecision;
        participant.slot = child.frontierCoordinator.slot;
        participant.generation = child.frontierCoordinator.generation;
        return true;
    })) return InitialFrontierPrepareStatus::Failed;
    scratch.frontierDescriptor.expectedMemberCount = scratch.initialFrontierParticipantCount;
    std::uint32_t eventCount = 0;
    std::uint32_t requestCount = 0;
    std::uint32_t entryEventCount = 0;
    const auto addEvent = [&](const harken::EnginePlayableServiceRow& service,
        harken::TimelineTransactionProgramRef program, harken::TimelineArmToken arm,
        harken::ScheduleGroupSliceIdentity group, const harken::EventTemplate* original,
        std::uint64_t frame, harken::PlayableInstanceHandle resourceOwner, std::uint64_t resourceEpoch) {
        if (eventCount == UINT32_MAX || !engine.PrepareInitialFrontierStorage(eventCount + 1u, true)) return false;
        auto& event = engine.initialFrontierEvents[eventCount];
        event = {};
        event.executeFrame = frame;
        event.logicCommitSequence = sequence;
        event.executionOrdinal = executionOrdinal;
        event.subeventPhase = signal != nullptr ? 10u : scratch.nativeEntryForestRoot ? 15u : 20u;
        if (original != nullptr) {
            event.executionOrdinal = original->executionOrdinal;
            event.eventIndex = original->eventIndex;
            event.subeventPhase = original->subeventPhase;
            event.payload = original->payload;
        }
        event.armToken = arm;
        const bool delayed = arm.Valid() && frame > entryFrame;
        if (frame < entryFrame) return false;
        event.frontier.kind = delayed ? harken::FrontierOperationKind::Dependent : harken::FrontierOperationKind::Entry;
        event.frontier.entry = scratch.frontierDescriptor.entry;
        event.frontier.owner = NativeEntryOwnerIdentity(engine, service);
        for (const auto& admission : scratch.initialSourceAdmissions)
            if (admission->kind == InitialSourceAdmission::Kind::ScheduleSource &&
                SameCanonicalDecision(admission->decision, group.decision))
                event.frontier.owner = scratch.frontierDescriptor.entry.owner;
        event.frontier.group = delayed ? harken::ScheduleGroupSliceIdentity{} : group;
        event.frontier.transport = scratch.continuationTransportEpoch;
        event.frontier.world = row.Invocation().worldGeneration;
        event.frontier.operationEventCount = 1;
        event.frontier.operationOrdinal = delayed ? group.sliceIndex : 0;
        event.frontier.entryEventOrdinal = delayed ? 0 : entryEventCount++;
        ++eventCount;
        auto& request = engine.initialFrontierRequests[requestCount++];
        request = {};
        request.transactionId = sequence;
        request.transportEpoch = scratch.continuationTransportEpoch;
        request.ownerInstanceHandle = resourceOwner;
        request.ownerInstanceScheduleEpoch = resourceEpoch;
        request.program = program;
        request.armToken = arm;
        request.eventCount = 1;
        return true;
    };
    harken::TimelineTransactionProgramRef capturedCoordinator{};
    const auto* coordinator = reusePrivateBatch
        ? (engine.decisions.CaptureFrontierControlProgram(scratch.frontierCoordinator, &capturedCoordinator)
            ? capturedCoordinator.program : nullptr)
        : engine.decisions.PrepareFrontierControlProgram(scratch.frontierCoordinator, storage.generation);
    if (coordinator == nullptr || !addEvent(row, {coordinator->generation, coordinator}, {},
            scratch.frontierDescriptor.primary, nullptr, entryFrame, row.ownerInstance, row.ownerEpoch)) return InitialFrontierPrepareStatus::Failed;
    for (std::uint32_t index = 0; index < scratch.initialFrontierSideCount; ++index) {
        const auto& side = storage.initialFrontierSides[index];
        const auto* service = engine.ResolvePlayableService(side.service);
        const auto* admission = findQueue(side);
        if (admission != nullptr && admission->kind == InitialSourceAdmission::Kind::ScheduleSource) continue;
        harken::TimelineTransactionProgramRef capturedSide{};
        const auto* program = reusePrivateBatch
            ? (engine.decisions.CaptureFrontierControlProgram(side.decision, &capturedSide)
                ? capturedSide.program : nullptr)
            : engine.decisions.PrepareFrontierControlProgram(side.decision, storage.generation);
        if (service == nullptr || program == nullptr || !addEvent(*service, {program->generation, program}, {},
                side.group, nullptr, entryFrame, service->ownerInstance, service->ownerEpoch)) return InitialFrontierPrepareStatus::Failed;
    }
    const auto addSource = [&](const harken::EnginePlayableServiceRow& service,
        const harken::ProgramView& program, const harken::ScheduleGroupSliceIdentity& group) {
        const auto* runtime = program.runtimeProgram.program;
        if (program.events == nullptr || program.eventCount == 0 || runtime == nullptr ||
            program.runtimeProgram.programGeneration != runtime->generation ||
            runtime->role != harken::TimelineProgramRole::Voice || runtime->payloads == nullptr ||
            runtime->payloadCount != program.eventCount || !program.armToken.Valid()) return false;
        const auto firstEvent = eventCount;
        const auto firstRequest = requestCount;
        for (std::size_t index = 0; index < program.eventCount; ++index) {
            const auto& original = program.events[index];
            if (original.payload >= runtime->payloadCount ||
                !harken::Engine::SameOriginalSingleArm(original.armToken, program.armToken)) return false;
            const auto frame = harken::AnchoredFrame(program.entryAnchorFrame, original.frameOffsetFromEntry);
            if (!addEvent(service, program.runtimeProgram, program.armToken, group, &original,
                    frame, program.ownerInstance, program.ownerInstanceScheduleEpoch)) return false;
            auto& copied = engine.initialFrontierEvents[eventCount - 1u];
            copied.transactionOrdinal = original.transactionOrdinal;
            copied.authoredFadeOutCandidate = original.authoredFadeOutCandidate;
        }
        // Preserve Lead r70: a delayed Start and its same-frame envelope share
        // the actual transaction that identifies their single dependent operation.
        requestCount = firstRequest;
        for (auto first = firstEvent; first < eventCount;) {
            const auto& event = engine.initialFrontierEvents[first];
            auto end = first + 1u;
            if (event.frontier.kind == harken::FrontierOperationKind::Dependent) {
                while (end < eventCount && engine.initialFrontierEvents[end].executeFrame == event.executeFrame) ++end;
                for (auto index = first; index < end; ++index)
                    engine.initialFrontierEvents[index].frontier.operationEventCount = end - first;
            }
            auto request = engine.initialFrontierRequests[firstRequest + first - firstEvent];
            request.eventCount = end - first;
            engine.initialFrontierRequests[requestCount++] = request;
            first = end;
        }
        return true;
    };
    std::uint32_t sourceCount = 0;
    const auto addOwnedSource = [&](const harken::ProgramView* program, harken::TimelineArmToken originalArm,
        bool independentNativeSource) {
        harken::TimelineArmObservation arm{};
        if (!engine.timelineArms.Observe(originalArm, &arm)) return false;
        const harken::EngineInitialFrontierSide* side = nullptr;
        for (std::uint32_t index = 0; index < scratch.initialFrontierSideCount; ++index) {
            const auto& candidate = storage.initialFrontierSides[index];
            if (!SameCanonicalDecision(candidate.decision, arm.parentGroup.decision)) continue;
            if (side != nullptr) return false;
            side = &candidate;
        }
        if (side == nullptr) return independentNativeSource ||
            IsInitialNativeAdmissionDecision(engine, scratch, arm.parentGroup.decision);
        if (program == nullptr || !harken::Engine::SameOriginalSingleArm(program->armToken, originalArm)) return false;
        const auto* service = engine.ResolvePlayableService(side->service);
        harken::SchedulePageGroupView group{};
        if (service == nullptr || !engine.timelinePool.ResolveScheduleGroupSliceProducer(side->group, &group) ||
            arm.memberIndex >= group.memberCount || group.members == nullptr ||
            !harken::Engine::SameOriginalSingleArm(group.members[arm.memberIndex], originalArm)) return false;
        for (std::uint32_t index = 0; index < eventCount; ++index)
            if (harken::Engine::SameOriginalSingleArm(engine.initialFrontierEvents[index].armToken, originalArm))
                return false;
        if (!addSource(*service, *program, side->group)) return false;
        ++sourceCount;
        return true;
    };
    const auto addLeaves = [&](const harken::EnginePlayableServiceRow& service,
        std::uint32_t offset, std::uint32_t count) {
        const auto bases = StorageBasesForRow(engine, service);
        for (std::uint32_t index = 0; index < count; ++index) {
            const auto slot = bases.member + offset + index;
            const auto reference = engine.ReadPlayableMemberReference(slot);
            bool nativeScheduleMember = false;
            if (!ResolveVariableScheduleMember(engine, service, reference, &nativeScheduleMember)) return false;
            const auto* program = ResolveInitialMemberProgram(engine, slot);
            std::size_t physical = 0;
            if (!engine.ResolvePlayableMemberSlot(slot, &physical)) return false;
            const auto& member = engine.ReadPlayableMember(physical);
            bool independentNativeSource = false;
            if (nativeScheduleMember) {
                const auto* resource = engine.ResolvePlayableService(reference.service);
                if (resource == nullptr || resource->partition.generation != reference.partitionGeneration) return false;
                // A signal traverses every child attempt. Its actual owner
                // publishes this Start once, even when the control has an alias.
                if (signal && resource != &service) continue;
                if (resource->HasFeatureArrays() && resource->QueuePayload().queueCurrentProgramBank != nullptr)
                    program = ResolveQueueCurrentProgram(*resource, reference.memberOffset);
                else if (program == nullptr && resource->scheduleLeafCount <= 1u)
                    program = &resource->schedule;
                if (!scratch.initialForestPublication && !scratch.initialNativeForestOwner.Valid()) {
                    const auto* source = engine.sourceTerminals.Resolve(member.completion.source);
                    if (source == nullptr || engine.ResolveSourceResourceOwner(source->resourceOwner) != resource ||
                        source->leaf != reference.leaf || source->acceptedEpoch != reference.leafEpoch ||
                        source->render != member.render) return false;
                    // This ordinary child publishes its own original Start; the VC only observes its alias.
                    independentNativeSource = true;
                }
            }
            if (!addOwnedSource(program, member.arm, independentNativeSource)) return false;
        }
        return true;
    };
    if (signal != nullptr || !variableControl) {
        const bool ready = VisitInitialScheduleAttempts(engine, scratch, [&](auto& attempt) noexcept {
            if (attempt.row == nullptr) return false;
            auto& native = *attempt.row;
            if (attempt.variableControl || attempt.variableControlCommitted) {
                return native.variableControlInstance.Valid() && native.variableControlIndependentFrontier &&
                    addLeaves(native, 0, native.variableControlDiscreteMemberCount) &&
                    addLeaves(native, native.variableControlContinuousMemberOffset, native.variableControlContinuousMemberCount);
            }
            for (std::uint32_t index = 0; index < attempt.voiceStartCount; ++index) {
                harken::TimelineArmObservation arm{};
                const auto token = attempt.voiceStarts[index].arm;
                if (!engine.timelineArms.Observe(token, &arm)) return false;
                bool ownDomain = false;
                for (std::uint32_t side = 0; side < scratch.initialFrontierSideCount; ++side)
                    ownDomain = ownDomain || SameCanonicalDecision(arm.parentGroup.decision,
                        storage.initialFrontierSides[side].decision);
                if (!ownDomain) {
                    if (!IsInitialNativeAdmissionDecision(engine, scratch, arm.parentGroup.decision)) return false;
                    continue;
                }
                const bool frozen = native.HasFeatureArrays() && native.QueuePayload().queueCurrentProgramBank != nullptr;
                const auto* program = frozen ? ResolveQueueCurrentProgram(native, index)
                    : native.scheduleLeafCount > 1u
                        ? ResolveInitialMemberProgram(engine, StorageBasesForRow(engine, native).member + index)
                        : &native.schedule;
                if (!addOwnedSource(program, token, false)) return false;
            }
            return true;
        });
        if (!ready) return InitialFrontierPrepareStatus::Failed;
    } else if (!addLeaves(row, 0, row.variableControlDiscreteMemberCount) ||
        !addLeaves(row, row.variableControlContinuousMemberOffset, row.variableControlContinuousMemberCount)) {
        return InitialFrontierPrepareStatus::Failed;
    }
    std::uint32_t expectedSources = 0;
    for (std::uint32_t index = 0; index < scratch.initialFrontierSideCount; ++index) {
        harken::SchedulePageGroupView group{};
        if (!engine.timelinePool.ResolveScheduleGroupSliceProducer(storage.initialFrontierSides[index].group, &group) ||
            group.memberCount > UINT32_MAX - expectedSources) return InitialFrontierPrepareStatus::Failed;
        expectedSources += group.memberCount;
    }
    if (sourceCount != expectedSources) return InitialFrontierPrepareStatus::Failed;
    // Requests cover consecutive ranges. Bind them only after both scratch
    // vectors have stopped growing and before any consumer borrows a pointer.
    std::uint32_t offset = 0;
    for (std::uint32_t i = 0; i < requestCount; ++i) {
        auto& request = engine.initialFrontierRequests[i];
        if (request.eventCount > eventCount - offset) return InitialFrontierPrepareStatus::Failed;
        request.events = engine.initialFrontierEvents.data() + offset;
        offset += static_cast<std::uint32_t>(request.eventCount);
    }
    if (offset != eventCount) return InitialFrontierPrepareStatus::Failed;
    if (reusePrivateBatch) {
        if (eventCount != privateBatch.pageBatchOriginalEvents.size() ||
            !engine.timelinePool.MatchesFrozenPreparedTransactionEvents(scratch.queueTransactions,
                sequence, privateBatch.pageBatchTransport, privateBatch.pageBatchOriginalEvents.data(), eventCount))
            return InitialFrontierPrepareStatus::Failed;
        std::array<harken::FrontierEventBinding, 5> bindings{};
        for (std::uint32_t index = 0; index < eventCount; ++index) {
            const auto& original = privateBatch.pageBatchOriginalEvents[index];
            const auto& input = engine.initialFrontierEvents[index];
            const auto& request = engine.initialFrontierRequests[index];
            if (input.executeFrame != original.executeFrame || input.logicCommitSequence != sequence ||
                input.executionOrdinal != original.executionOrdinal || input.eventIndex != original.eventIndex ||
                input.transactionOrdinal != original.transactionOrdinal || input.subeventPhase != original.subeventPhase ||
                input.payload != original.payload || input.authoredFadeOutCandidate != original.authoredFadeOutCandidate ||
                input.armToken.slot != original.armToken.slot || input.armToken.generation != original.armToken.generation ||
                input.armToken.renderSlot != original.armToken.renderSlot ||
                input.armToken.renderGeneration != original.armToken.renderGeneration ||
                request.program.program != original.program.program ||
                request.program.programGeneration != original.program.programGeneration ||
                request.transportEpoch != privateBatch.pageBatchTransport ||
                request.ownerInstanceHandle != original.ownerInstanceHandle ||
                request.ownerInstanceScheduleEpoch != original.ownerInstanceScheduleEpoch ||
                !input.frontier.Valid() || input.frontier.entryEventOrdinal != index ||
                input.frontier.operationEventCount != 1) return InitialFrontierPrepareStatus::Failed;
            bindings[index] = input.frontier;
            if (!(bindings[index] == privateBatch.pageBatchPlannedBindings[index]))
                return InitialFrontierPrepareStatus::Failed;
        }
        if (!MatchesPrivateInitialVcPageBatchProof(engine, scratch, sequence))
            return InitialFrontierPrepareStatus::Failed;
        privateBatch.pageBatchBindingsStarted = true;
#if defined(HARKEN_TEST_CORE_INJECTION)
        if (engine.privateInitialVcPageBatchHookForTest != nullptr)
            engine.privateInitialVcPageBatchHookForTest(engine, scratch, 1,
                engine.privateInitialVcPageBatchContextForTest);
#endif
    } else {
        const auto batchRefusal = engine.timelinePool.PrepareTransactionBatch(
            engine.initialFrontierRequests.data(), requestCount,
            engine.timelinePool.PublishCutoffFrame(), &scratch.queueTransactions);
        if (harken::IsTransientReserveRefusal(batchRefusal))
            return InitialFrontierPrepareStatus::TransientAdmission;
        if (batchRefusal != harken::ReserveRefusal::None)
            return FrontierFailure(RuntimeFaultForReserveRefusal(batchRefusal));
    }
    if (!BindPreparedFrontierCoordinator(engine, scratch, entryEventCount)) return InitialFrontierPrepareStatus::Failed;
    for (std::uint32_t index = 0; index < scratch.initialFrontierSideCount; ++index) {
        const auto& side = storage.initialFrontierSides[index];
        auto* service = engine.ResolvePlayableService(side.service);
        auto* queue = findQueue(side);
        const bool sourceOnly = queue != nullptr && queue->kind == InitialSourceAdmission::Kind::ScheduleSource;
        const bool signalSide = signal != nullptr && SameCanonicalDecision(signal->decision, side.decision);
        if (signalSide && queue != nullptr) return InitialFrontierPrepareStatus::Failed;
        harken::VariableControlActivationProof proof{};
        harken::QueueInstanceSnapshot queueSnapshot{};
        harken::ConsumedEvent event{};
        std::uint32_t sideRequest = UINT32_MAX;
        for (std::uint32_t request = 0; request < requestCount; ++request) {
            const auto& transaction = engine.initialFrontierRequests[request];
            if (transaction.eventCount != 0 && transaction.events != nullptr &&
                transaction.events[0].frontier.group == side.group) {
                sideRequest = request;
                break;
            }
        }
        if (service == nullptr || sideRequest == UINT32_MAX || (queue != nullptr && !sourceOnly &&
            (!engine.queueInstances.Capture(service->queueInstance, &queueSnapshot) ||
             queueSnapshot.rootInstance != service->ownerInstance)) ||
            (!signalSide && queue == nullptr &&
            !engine.variableControlInstances.ProveActivation(service->variableControlInstance,
                side.decision, &proof)) || !engine.timelinePool.CapturePreparedTransactionEvent(
                scratch.queueTransactions, sideRequest, 0, &event)) return InitialFrontierPrepareStatus::Failed;
        harken::FrontierGroupBinding binding{};
        binding.role = harken::FrontierGroupRole::EntryMember;
        binding.entry = scratch.frontierDescriptor.entry;
        binding.primary = scratch.frontierDescriptor.primary;
        binding.operation.kind = harken::FrontierOperationKind::Entry;
        binding.sourceOnly = sourceOnly;
        binding.operation.owner = sourceOnly ? scratch.frontierDescriptor.entry.owner : NativeEntryOwnerIdentity(engine, *service);
        binding.operation.order = {event.executeFrame, event.logicCommitSequence, event.executionOrdinal,
            event.eventIndex, event.transactionOrdinal, event.subeventPhase, event.rowSequence};
        binding.operation.group = side.group;
        binding.operation.transport = scratch.continuationTransportEpoch;
        binding.operation.world = row.Invocation().worldGeneration;
        binding.operation.program = engine.initialFrontierRequests[sideRequest].program.program;
        binding.operation.programGeneration = engine.initialFrontierRequests[sideRequest].program.programGeneration;
        if (signalSide) {
            if (!engine.queueInstances.CaptureFrontierSignal(scratch.frontierSignal, &binding.queueSignal))
                return InitialFrontierPrepareStatus::Failed;
        } else if (queue != nullptr && !sourceOnly) binding.queueInitial = {service->queueInstance.slot,
            service->queueInstance.generation, queueSnapshot.logicMirror.version, queueSnapshot.programSemanticFingerprint};
        else if (!sourceOnly) binding.variableSide = {proof.instance.slot, proof.instance.generation, static_cast<std::uint8_t>(proof.side),
            proof.sideGeneration, proof.bank.slot, proof.bank.generation};
        harken::SchedulePageGroupView group{};
        if (!engine.timelinePool.BindScheduleGroupFrontier(side.group, binding) ||
            !engine.timelinePool.ResolveScheduleGroupSliceProducer(side.group, &group) || group.frontier == nullptr)
            return InitialFrontierPrepareStatus::Failed;
        if (signalSide) {
            if (!engine.queueInstances.BindFrontierSignal(scratch.frontierSignal, *group.frontier, engine.timelinePool))
                return InitialFrontierPrepareStatus::Failed;
            signal->signalBound = true;
        } else if (queue != nullptr) {
            if (!sourceOnly && !engine.queueInstances.BindFrontierInitial(service->queueInstance, *group.frontier, engine.timelinePool))
                return InitialFrontierPrepareStatus::Failed;
            queue->initialBound = true;
        } else if (!engine.variableControlInstances.BindFrontierSide(proof.instance, *group.frontier, engine.timelinePool))
            return InitialFrontierPrepareStatus::Failed;
        if (!engine.decisions.BindFrontierDecision(side.decision, *group.frontier, engine.timelinePool))
            return InitialFrontierPrepareStatus::Failed;
        if (!signalSide && !service->frontierLifetimePin.Valid()) {
            if (!engine.decisions.AcquireFuturePin(binding.entry.coordinator, &service->frontierLifetimePin)) return InitialFrontierPrepareStatus::Failed;
            service->frontierLifetimeEntry = binding.entry;
        } else if (!signalSide && !(service->frontierLifetimeEntry == binding.entry)) return InitialFrontierPrepareStatus::Failed;
        for (std::uint32_t member = 0; member < group.memberCount; ++member) {
            const auto arm = group.members[member];
            if (arm.slot >= engine.initialFrontierArmPins.size()) return InitialFrontierPrepareStatus::Failed;
            auto& owned = engine.initialFrontierArmPins[arm.slot];
            if (owned.pin.Valid() || !engine.timelineArms.PinFrontierReader(arm, &owned.pin)) return InitialFrontierPrepareStatus::Failed;
            owned.arm = arm;
            owned.entry = scratch.frontierDescriptor.entry;
            if (!engine.timelineArms.BindFrontierAdmission(arm, *group.frontier, *group.lease)) return InitialFrontierPrepareStatus::Failed;
        }
        harken::DecisionParticipantRef participant{};
        participant.kind = signalSide || queue != nullptr
            ? harken::DecisionParticipantKind::QueueInstance : harken::DecisionParticipantKind::Variable;
        participant.slot = signalSide ? binding.queueSignal.slot
            : queue != nullptr ? binding.queueInitial.slot : proof.instance.slot;
        participant.generation = signalSide ? binding.queueSignal.generation
            : queue != nullptr ? binding.queueInitial.generation : proof.instance.generation;
        harken::DecisionCommitPayload commit{};
        commit.participants = &participant;
        commit.participantCount = 1;
        if (sourceOnly) {
            if (queue->memberCount == 0 || queue->memberCount != group.memberCount ||
                queue->memberCount > queue->participants.size()) return InitialFrontierPrepareStatus::Failed;
            for (std::uint32_t member = 0; member < group.memberCount; ++member) {
                const auto arm = group.members[member];
                queue->participants[member] = {harken::DecisionParticipantKind::TimelineArm, arm.slot, arm.generation};
            }
            commit.participants = queue->participants.data();
            commit.participantCount = queue->memberCount;
        }
        if (signalSide || queue != nullptr) {
            std::uint32_t page = UINT32_MAX;
            if (!engine.timelinePool.PageForFrame(entryFrame, &page)) return InitialFrontierPrepareStatus::Failed;
            commit.pages = {page + 1u, static_cast<std::uint32_t>(side.group.pageGeneration)};
        } else commit.pages = proof.side == harken::VariableControlSide::Discrete
            ? service->variableControlDiscretePages : service->variableControlContinuousPages;
        commit.armGroup = side.armGroup;
        if (!engine.decisions.Commit(side.decision, commit)) return InitialFrontierPrepareStatus::Failed;
        if (signalSide) signal->decisionCommitted = true;
        else if (queue != nullptr) queue->decisionCommitted = true;
        else (proof.side == harken::VariableControlSide::Discrete ? service->variableControlDiscreteDecisionCommitted
            : service->variableControlContinuousDecisionCommitted) = true;
        auto* pendingNative = InitialNativePlacementOwner(engine, scratch);
        auto* sourceNative = ScheduleSourceNativeForestOwner(engine, scratch);
        if ((pendingNative != nullptr && !pendingNative->initialNativeSourcesPublished) || sourceNative != nullptr) {
            auto& originalForest = sourceNative != nullptr ? *sourceNative : *pendingNative;
            for (std::uint32_t member = 0; member < group.memberCount; ++member) {
                const auto arm = group.members[member];
                harken::EnginePreparedTimelineVoiceStart* original = nullptr;
                if (!VisitInitialScheduleAttempts(engine, originalForest, [&](auto& attempt) noexcept {
                        for (std::uint32_t voice = 0; voice < attempt.voiceStartCount; ++voice) {
                            auto& start = attempt.voiceStarts[voice];
                            if (!harken::Engine::SameOriginalSingleArm(start.arm, arm)) continue;
                            if (original != nullptr) return false;
                            original = &start;
                        }
                        return true;
                    }) || original == nullptr || group.lease == nullptr) return InitialFrontierPrepareStatus::Failed;
                std::uint32_t startRequest = UINT32_MAX, startEvent = UINT32_MAX;
                for (std::uint32_t request = 0; request < requestCount; ++request) {
                    const auto& transaction = engine.initialFrontierRequests[request];
                    const auto* program = transaction.program.program;
                    if (program == nullptr || program->payloads == nullptr) continue;
                    for (std::uint32_t event = 0; event < transaction.eventCount; ++event) {
                        const auto& candidate = transaction.events[event];
                        if (!harken::Engine::SameOriginalSingleArm(candidate.armToken, arm) ||
                            candidate.payload >= program->payloadCount ||
                            program->payloads[candidate.payload].kind != harken::TimelineEventKind::Start) continue;
                        if (startRequest != UINT32_MAX) return InitialFrontierPrepareStatus::Failed;
                        startRequest = request;
                        startEvent = event;
                    }
                }
                if (startRequest == UINT32_MAX ||
                    !engine.BindPrivateInitialNativePageSourceStart(*original,
                        engine.initialFrontierArmPins[arm.slot].pin, *group.frontier, *group.lease,
                        scratch.queueTransactions, startRequest, startEvent, side.armGroup))
                    return InitialFrontierPrepareStatus::Failed;
            }
        }
    }
    harken::DecisionCommitPayload commit{};
    commit.participants = storage.initialFrontierParticipants.data();
    commit.participantCount = scratch.initialFrontierParticipantCount;
    std::uint32_t primaryPage = UINT32_MAX;
    if (!engine.timelinePool.PageForFrame(entryFrame, &primaryPage)) return InitialFrontierPrepareStatus::Failed;
    commit.pages = {primaryPage + 1u,
        static_cast<std::uint32_t>(scratch.frontierDescriptor.primary.pageGeneration)};
    commit.armGroup = scratch.frontierCoordinatorGroup;
    if (reusePrivateBatch && (!MatchesPrivateInitialVcPageBatchProof(engine, scratch, sequence) ||
        scratch.continuationOrder.logicCommitSequence != sequence)) return InitialFrontierPrepareStatus::Failed;
    if (!engine.decisions.Commit(scratch.frontierCoordinator, commit)) {
        return InitialFrontierPrepareStatus::Failed;
    }
    if (reusePrivateBatch) {
        auto publicationOwner = harken::ScheduledTransactionPool::ConsumePreparedPageBatchTransfer(
            std::move(privateBatch.pageBatchTransferProof));
        scratch.queueTransactions = std::move(publicationOwner);
        privateBatch.pageBatchConsumed = true;
#if defined(HARKEN_TEST_CORE_INJECTION)
        if (engine.privateInitialVcPageBatchHookForTest != nullptr)
            engine.privateInitialVcPageBatchHookForTest(engine, scratch, 3,
                engine.privateInitialVcPageBatchContextForTest);
#endif
    } else if (!engine.timelinePool.CommitPreparedTransactionBatch(&scratch.queueTransactions, sequence, true)) {
        return InitialFrontierPrepareStatus::Failed;
    }
    if (signal == nullptr && storage.initialVariableCut.Valid()) {
        const auto cut = storage.initialVariableCut;
        if (!engine.variables.PrepareFrontierEntryReadUse(cut, engine.decisions,
                engine.timelinePool, scratch.frontierDescriptor) ||
            !engine.variables.CommitFrontierEntryReadUse(cut)) return InitialFrontierPrepareStatus::Failed;
        // The native forest retains its cuts until every leaf use is preflighted.
        // Entry uses can still cancel while their activations remain private.
        if (!scratch.initialNativeForestOwner.Valid()) {
            if (!engine.variables.TransferReadCutToTimelineUses(cut)) return InitialFrontierPrepareStatus::Failed;
            storage.initialVariableCut = {};
            storage.initialVariableService = nullptr;
        }
    }
    return InitialFrontierPrepareStatus::Ready;
}

bool CanPublishInitialVariableControlFrontier(harken::Engine& engine,
    const harken::EngineActionPlayScratch& scratch) noexcept {
    if (scratch.initialForestCancellationSealed) return false;
    if (scratch.row != nullptr && scratch.row->pendingImmediateEntry) return true;
    if (!scratch.frontierCoordinator.Valid()) return true;
    const auto* activation = engine.decisions.ResolveFrontierActivation(scratch.frontierCoordinator);
    const auto* receiptOwner = scratch.initialQueueSignalAdmission != nullptr
        ? engine.ResolvePlayableService(scratch.initialQueueSignalAdmission->service) : scratch.row;
    return scratch.row != nullptr && receiptOwner != nullptr &&
        (!receiptOwner->frontierEntry.Valid() || (scratch.initialQueueSignalAdmission && scratch.initialQueueSignalAdmission->staged)) &&
        activation != nullptr && activation->Descriptor().entry == scratch.frontierDescriptor.entry &&
        ValidateNativeEntryPrerequisite(engine, scratch) &&
        engine.decisions.CanPublishFrontierActivation(scratch.frontierCoordinator) &&
        engine.timelinePool.CanReleasePreparedTransactionPublication(scratch.queueTransactions);
}

bool PublishInitialVariableControlFrontier(harken::Engine& engine,
    harken::EngineActionPlayScratch& scratch,
    harken::DecisionTable::FrontierPublicationProof* publication) noexcept {
    if (scratch.initialForestCancellationSealed) return false;
    if (scratch.row != nullptr && scratch.row->pendingImmediateEntry) return true;
    if (!scratch.frontierCoordinator.Valid()) return true;
    if (publication != nullptr) {
        if (!engine.decisions.IsFrontierPublicationProofFor(*publication, scratch.frontierDescriptor)) return false;
        harken::DecisionTable::ApplyFrontierActivationPublication(std::move(*publication));
    } else if (!CanPublishInitialVariableControlFrontier(engine, scratch) ||
        !engine.decisions.PublishFrontierActivation(scratch.frontierCoordinator)) return false;
    if (!engine.timelinePool.ReleasePreparedTransactionPublication(&scratch.queueTransactions)) return false;
    auto* receiptOwner = scratch.initialQueueSignalAdmission != nullptr
        ? engine.ResolvePlayableService(scratch.initialQueueSignalAdmission->service) : scratch.row;
    if (!receiptOwner) return false;
    if (scratch.initialQueueSignalAdmission && scratch.initialQueueSignalAdmission->staged) {
        auto& entries = receiptOwner->QueuePayload().stagedSignals;
        if (entries.empty() || entries.back().entry.Valid() || !entries.back().accepted.Valid()) return false;
        entries.back().entry = scratch.frontierDescriptor.entry;
        entries.back().coordinatorGroup = scratch.frontierCoordinatorGroup;
        return true;
    }
    if (receiptOwner->frontierEntry.Valid()) return false;
    receiptOwner->frontierEntry = scratch.frontierDescriptor.entry;
    receiptOwner->frontierCoordinatorGroup = scratch.frontierCoordinatorGroup;
    return true;
}

bool DefersOrdinarySelection(const harken::EnginePlayableServiceRow* row) noexcept {
    return row != nullptr && row->scheduleAggregate != nullptr && row->scheduleAggregate->ordinary != nullptr &&
        row->scheduleAggregate->ordinary->selectAtSoundOnset;
}

harken::EnginePlayableServiceRow* OrdinarySelectionSound(harken::Engine& engine,
    harken::EngineActionPlayScratch& attempt) noexcept {
    if (attempt.pendingScheduleChild != nullptr && DefersOrdinarySelection(engine.ResolvePlayableService(attempt.continuationService)))
        return attempt.row;
    if (!DefersOrdinarySelection(attempt.row) || attempt.storage.scheduleChildren == nullptr ||
        attempt.storage.scheduleChildren->count != 1u) return nullptr;
    const auto& owner = attempt.storage.scheduleChildren->owners.front();
    auto* child = FindFrontierAttempt(engine, owner.child);
    return child != nullptr ? child->row : nullptr;
}

bool CollectMusicSelectionPublication(harken::Engine& engine, harken::EngineActionPlayScratch& root,
    std::vector<harken::EnginePendingSelectionBatch*>& owners,
    std::vector<harken::PendingSelectionBatchCommitV1>& inputs) noexcept {
    return VisitInitialScheduleAttempts(engine, root, [&](auto& scratch) noexcept {
        auto& storage = scratch.storage;
        auto& batch = storage.initialSelectionBatch;
        if (storage.selectionProducer.Valid() || !storage.musicSelection.enabled || batch.Empty()) return true;
        if (!storage.initialSelection.BoundFor(storage.generation) ||
            !batch.MatchesOwner(&engine.selectionMemory, storage.initialSelection.identity) ||
            !batch.CertifyMaterialized(storage.initialSelection.executeFrame,
                storage.musicSelection.ordinals.data(), storage.musicSelection.count,
                storage.initialSelection.identity.perOperationFrames ? storage.musicSelection.frames.data() : nullptr)) return false;
        if (auto* sound = OrdinarySelectionSound(engine, scratch)) {
            if (storage.musicSelection.count != 1 || sound->selectionCommitted) return false;
            if (sound->onsetSelection == nullptr) {
                try { sound->onsetSelection = std::make_unique<harken::EnginePendingSelectionBatch>(); }
                catch (const std::bad_alloc&) { harken::detail::RecordCurrentLogicAllocFailure(harken::detail::LogicAllocSite::EngineStorage); return false; }
            }
            return sound->onsetSelection->Empty();
        }
        auto input = batch.CommitInput();
        if (input.batch == nullptr || inputs.size() == UINT32_MAX) return false;
        try {
            owners.push_back(&batch);
            inputs.push_back(input);
        } catch (const std::bad_alloc&) { harken::detail::RecordCurrentLogicAllocFailure(harken::detail::LogicAllocSite::EngineStorage); return false; }
        return true;
    });
}

bool PrepareMusicSelectionPublication(harken::Engine& engine, harken::EngineActionPlayScratch& root) noexcept {
    auto& owners = root.storage.musicPublicationOwners;
    auto& inputs = root.storage.musicPublicationCommits;
    owners.clear();
    inputs.clear();
    return CollectMusicSelectionPublication(engine, root, owners, inputs) &&
        (inputs.empty() || engine.selectionMemory.CanCommitPendingBatches(inputs.data(),
            static_cast<std::uint32_t>(inputs.size())) == harken::SelectionMemoryStatusV1::Ok);
}

bool CommitMusicSelectionPublication(harken::Engine& engine, harken::EngineActionPlayScratch& root) noexcept {
    auto& owners = root.storage.musicPublicationOwners;
    auto& inputs = root.storage.musicPublicationCommits;
    if (owners.size() != inputs.size()) return false;
    if (auto* sound = OrdinarySelectionSound(engine, root); sound != nullptr && sound->onsetSelection != nullptr &&
        !root.storage.initialSelectionBatch.Empty() && !root.storage.initialSelectionBatch.MoveTo(*sound->onsetSelection))
        return false;
    if (inputs.empty()) return true;
    if (engine.selectionMemory.CommitPendingBatches(inputs.data(), static_cast<std::uint32_t>(inputs.size())) !=
        harken::SelectionMemoryStatusV1::Ok) return false;
    for (auto* owner : owners) if (owner == nullptr || !owner->ReturnAfterCommit()) return false;
    owners.clear();
    inputs.clear();
    return true;
}

bool CanPublishInitialScheduleFrontiers(harken::Engine& engine,
    harken::EngineActionPlayScratch& root, bool individualSelectionCohort) noexcept {
    if (individualSelectionCohort && !PrepareMusicSelectionPublication(engine, root)) return false;
    if (root.initialNativeForestOwner.Valid() && !CanCommitQueueScheduleReadUses(engine, root)) return false;
    return VisitInitialScheduleAttempts(engine, root, [&](auto& scratch) noexcept {
        return CanPublishInitialVariableControlFrontier(engine, scratch);
    });
}

bool PublishInitialScheduleFrontiers(harken::Engine& engine,
    harken::EngineActionPlayScratch& root,
    std::size_t publicationCount) noexcept {
    if (root.initialForestCancellationSealed || !CommitMusicSelectionPublication(engine, root)) return false;
    std::size_t publicationIndex = 0;
    return VisitInitialScheduleAttempts(engine, root, [&](auto& scratch) noexcept {
        auto* publication = publicationCount != 0 && scratch.frontierCoordinator.Valid() &&
            scratch.row != nullptr && !scratch.row->pendingImmediateEntry
                ? (publicationIndex < publicationCount ? &engine.initialRootActivationPublicationProofs[publicationIndex++] : nullptr) : nullptr;
        if ((publicationCount != 0 && scratch.frontierCoordinator.Valid() && publication == nullptr) ||
            !PublishInitialVariableControlFrontier(engine, scratch, publication) ||
            !ReleaseInitialSourceAdmissionOwners(engine, scratch)) return false;
        while (scratch.actionResourceOwnerContext.groupSlicesCommitted != 0) {
            const auto index = scratch.actionResourceOwnerContext.groupSlicesCommitted - 1u;
            if (!engine.timelinePool.ReleaseCommittedScheduleGroupSliceOwnership(
                    &scratch.queueCommittedGroupSlices[index])) return false;
            --scratch.actionResourceOwnerContext.groupSlicesCommitted;
        }
        scratch.queueGroupSliceCount = 0;
        while (scratch.variableControlInitialCommittedSliceCount != 0) {
            auto& slice = scratch.variableControlInitialCommittedSlices[
                scratch.variableControlInitialCommittedSliceCount - 1u];
            if (!engine.timelinePool.ReleaseCommittedScheduleGroupSliceOwnership(&slice)) return false;
            --scratch.variableControlInitialCommittedSliceCount;
        }
        return true;
    });
}

bool CompletePrivateInitialNativePages(harken::Engine& engine,
    harken::EngineActionPlayScratch& root) noexcept {
    if (InitialNativePlacementOwner(engine, root) != &root || root.row == nullptr ||
        root.storage.phase != harken::EngineFrontierAttemptPhase::PrivateCommitted ||
        !PrepareInitialSourcePages(engine, root)) return false;
    return VisitInitialScheduleAttempts(engine, root, [&](auto& attempt) noexcept {
        if (attempt.row == nullptr || attempt.prepared) return false;
        if (attempt.variableControlCommitted)
            return CompleteVariableControlInitialPlacement(engine, &attempt, root.row->ticket, nullptr);
        if (!attempt.initialSourceAdmissions.empty())
            return PrepareInitialVariableControlFrontier(engine, attempt, root.row->ticket) ==
                InitialFrontierPrepareStatus::Ready;
        return true;
    });
}

static bool ReleaseRetiredVariableMembers(
    harken::Engine& engine, harken::EnginePlayableServiceRow& row,
    const harken::EnginePlayableServiceRow* retiredChild) noexcept {
    const auto owner = engine.playableInstances.Classify(row.ownerInstance);
    const bool naturalDrain = row.controlReason == harken::PlayableControlReason::Natural &&
        (row.controlLifecycle == harken::PlayableControlLifecycle::LogicalComplete ||
         row.controlLifecycle == harken::PlayableControlLifecycle::AudibleRetiring) &&
        owner.live && owner.scheduleEpoch == row.ownerEpoch &&
        owner.lifecycle >= harken::PlayableLifecycle::LogicalComplete &&
        owner.terminalOutcome.kind == harken::PlayableTerminalKind::NaturalCompletion &&
        owner.terminalOutcome.naturalCompletionOrdinal != 0;
    const bool stoppedChild = retiredChild != nullptr &&
        retiredChild->controlReason == harken::PlayableControlReason::StopRequested;
    const bool replacingSource = stoppedChild && row.variableControlDiscreteRetargetApplied &&
        !row.variableControlDiscreteRetargetSourceExited &&
        (row.variableControlDiscreteRetargetReplacement || !row.variableControlDiscreteRetargetEntering);
    if (row.variableControlInstance.Valid() &&
        (retiredChild != nullptr || row.phase == harken::EnginePlayableStartPhase::Cancelling || naturalDrain) &&
        (replacingSource || (!row.variableControlDiscreteRetargetPrepared && !row.variableControlRetargetPrepared))) {
        const auto base = StorageBasesForRow(engine, row).member;
        const auto discrete = row.variableControlDiscreteMemberCount;
        const auto continuous = row.variableControlContinuousMemberCount;
        const auto observed = engine.mixer.BlocksRendered();
        std::array<bool, harken::kMaxKnownScheduleLeaves> remove{};
        const auto inspect = [&](std::uint32_t offset, std::uint32_t count,
                                 std::uint32_t packed) noexcept {
            if (offset > engine.playableStorage.memberStride ||
                count > engine.playableStorage.memberStride - offset) return false;
            for (std::uint32_t index = 0; index < count; ++index) {
                const auto reference = engine.ReadPlayableMemberReference(base + offset + index);
                if (retiredChild != nullptr) {
                    const auto* owner = engine.ResolvePlayableService(reference.service);
                    if (owner == nullptr || !IsPlayableServiceDescendant(engine, *owner, *retiredChild)) continue;
                } else if (row.phase == harken::EnginePlayableStartPhase::Cancelling) {
                    // A controller can retain an older descendant after a nested replacement.
                    // Its alias must not keep the cancelled subtree's storage pinned.
                    const auto* owner = engine.ResolvePlayableService(reference.service);
                    if (owner == nullptr || owner == &row || !IsPlayableServiceDescendant(engine, *owner, row)) continue;
                } else {
                    bool native = false;
                    if (!ResolveVariableScheduleMember(engine, row, reference, &native)) return false;
                    if (!native) continue;
                }
                harken::EnginePlayableServiceRow* resource = nullptr;
                std::size_t slot = 0;
                if (!engine.ResolvePlayableMember(reference, &resource, &slot) || resource == &row) return false;
                const auto& record = engine.ReadPlayableMember(slot);
                const auto& completion = record.completion;
                if ((naturalDrain || (retiredChild != nullptr && !stoppedChild)) &&
                    (completion.completedSource.kind != harken::SourceTerminalKind::Natural ||
                     completion.sourceCompletionSequence == 0 || observed < completion.sourceCompletionSequence)) continue;
                if (!completion.resourcesRetired || completion.source.Valid() ||
                    completion.completedSource.kind == harken::SourceTerminalKind::None ||
                    completion.sourceRender != record.render ||
                    !harken::Engine::SameOriginalSingleArm(completion.sourceStartArm, record.arm) ||
                    completion.sourceReleaseSequence == 0 || observed <= completion.sourceReleaseSequence ||
                    completion.sourceArmTombstoneSequence == 0 || observed <= completion.sourceArmTombstoneSequence ||
                    !record.release.Valid() || !engine.voices.ReleaseObserved(record.release) ||
                    TimelineArmHasStorageReaders(engine, record.arm) ||
                    engine.playableInstances.Classify(reference.leaf).live) continue;
                remove[packed + index] = true;
            }
            return true;
        };
        if (discrete > remove.size() || continuous > remove.size() - discrete ||
            discrete > row.variableControlLeafInstances.size() ||
            continuous > row.variableControlLeafInstances.size() - discrete ||
            continuous > row.VariablePayload().variableControlMemberWeights.size() ||
            row.scheduleLeafCount != discrete + continuous ||
            !inspect(0, discrete, 0) ||
            (!row.variableControlRetargetPrepared &&
             !inspect(row.variableControlContinuousMemberOffset, continuous, discrete))) {
            return false;
        }
        // Retarget may place a static member after a native alias. Compact all
        // eligible observations in stable order, retaining every resource fence.
        std::uint32_t nextDiscrete = 0, nextContinuous = 0;
        for (std::uint32_t index = 0; index < discrete; ++index) {
            if (remove[index]) continue;
            engine.MovePlayableMemberReference(base + index, base + nextDiscrete);
            row.variableControlLeafInstances[nextDiscrete] = row.variableControlLeafInstances[index];
            row.variableControlLeafEpochs[nextDiscrete++] = row.variableControlLeafEpochs[index];
        }
        engine.ClearPlayableMemberReferences(base + nextDiscrete, discrete - nextDiscrete);
        for (std::uint32_t index = 0; index < continuous; ++index) {
            if (remove[discrete + index]) continue;
            engine.MovePlayableMemberReference(base + row.variableControlContinuousMemberOffset + index,
                base + row.variableControlContinuousMemberOffset + nextContinuous);
            row.variableControlLeafInstances[nextDiscrete + nextContinuous] = row.variableControlLeafInstances[discrete + index];
            row.variableControlLeafEpochs[nextDiscrete + nextContinuous] = row.variableControlLeafEpochs[discrete + index];
            row.VariablePayload().variableControlMemberWeights[nextContinuous++] =
                row.VariablePayload().variableControlMemberWeights[index];
        }
        engine.ClearPlayableMemberReferences(base + row.variableControlContinuousMemberOffset + nextContinuous,
            continuous - nextContinuous);
        for (std::uint32_t index = nextDiscrete + nextContinuous; index < discrete + continuous; ++index) {
            row.variableControlLeafInstances[index] = 0;
            row.variableControlLeafEpochs[index] = 0;
        }
        row.variableControlDiscreteMemberCount = nextDiscrete;
        row.variableControlContinuousMemberCount = nextContinuous;
        row.scheduleLeafCount = nextDiscrete + nextContinuous;
    }
    return true;
}

bool ReleaseAncestorVariableMembers(
    harken::Engine& engine, const harken::EnginePlayableServiceRow& retiredChild) noexcept {
    auto* parent = engine.ResolvePlayableService(retiredChild.parentService);
    for (std::size_t depth = 0; parent != nullptr && depth < engine.playableServices.size(); ++depth) {
        if (parent->variableControlInstance.Valid() && !ReleaseRetiredVariableMembers(engine, *parent, &retiredChild))
            return false;
        parent = engine.ResolvePlayableService(parent->parentService);
    }
    return true;
}

bool ServiceScheduleVariableChildren(
    harken::Engine& engine, harken::EnginePlayableServiceRow& row) noexcept {
    if (!ReleaseRetiredVariableMembers(engine, row, nullptr)) {
        engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
        return true;
    }
    if (row.scheduleVariableChildren == nullptr) return false;
    const auto owner = engine.playableInstances.Classify(row.ownerInstance);
    for (auto& child : *row.scheduleVariableChildren) {
        if (!child.lifecycleOwned) continue;
        if ((owner.live && owner.kind != harken::PlayableKind::Container) ||
            !ServiceScheduleChildRecord(engine, row, child)) {
            engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
            return true;
        }
    }
    std::erase_if(*row.scheduleVariableChildren, [&](const auto& child) noexcept {
        if (row.ordinaryChildHandoff && row.phase != harken::EnginePlayableStartPhase::Cancelling)
            for (const auto& future : row.ordinaryChildHandoff->published)
                if (harken::Engine::SameSelectionServiceReference(child.service, future)) return false;
        return child.lifecycleOwned && child.logicalComplete && child.resourcesReleased &&
            child.naturalClipDeadline.Empty() && child.sourceExits.empty() && child.QueueCompletionReleased();
    });
    return false;
}

std::uint64_t RollingPlayablePublicationFrame(const harken::Engine& engine,
    std::uint64_t observedAudioSequence, std::uint64_t requestedFrame) noexcept {
    const auto blockFrames = engine.config.blockFrames;
    const auto observedFrame = blockFrames == 0 || observedAudioSequence > UINT64_MAX / blockFrames
        ? UINT64_MAX : observedAudioSequence * blockFrames;
    const auto leadQuanta = engine.timelinePool.PublishLeadQuanta();
    const auto lead = (std::max<std::uint64_t>({leadQuanta, 1, engine.controlUpdateQuanta + 1u}) - 1u) * blockFrames;
    const auto rollingFrame = observedFrame > UINT64_MAX - lead ? UINT64_MAX : observedFrame + lead;
    return std::min(requestedFrame, rollingFrame);
}

// Member storage has separate ranges for each side. Leaf identities are packed,
// so a change to the discrete range moves the entire continuous suffix.
void UpdateDiscreteMemberCount(harken::Engine& engine, harken::EnginePlayableServiceRow& row,
    std::uint32_t count) noexcept {
    const auto previous = row.scheduleLeafCount;
    row.variableControlDiscreteMemberCount = count;
    row.scheduleLeafCount = count + row.variableControlContinuousMemberCount;
    for (std::uint32_t index = 0; index < row.variableControlContinuousMemberCount; ++index) {
        const auto reference = engine.ReadPlayableMemberReference(
            row.scheduleStorageBase + row.variableControlContinuousMemberOffset + index);
        row.variableControlLeafInstances[count + index] = reference.leaf;
        row.variableControlLeafEpochs[count + index] = reference.leafEpoch;
    }
    for (auto index = row.scheduleLeafCount; index < previous; ++index) {
        row.variableControlLeafInstances[index] = 0;
        row.variableControlLeafEpochs[index] = 0;
    }
}

// Accepted membership can outlive every incoming Sound and its source record.
// Transfer only live tree ownership; the member descriptor keeps the outcome.
bool PromoteVariableControlDiscreteRetargetSubtree(
    harken::Engine& engine, harken::EnginePlayableServiceRow& row) noexcept {
    const auto incomingRoot =
        row.VariablePayload().variableControlDiscreteRetargetIncomingChild;
    const auto incomingLeafCount =
        row.VariablePayload().variableControlDiscreteRetargetIncomingLeafCount;
    const auto incomingNestedCount =
        row.VariablePayload().variableControlDiscreteRetargetIncomingNestedCount;
    const auto incomingContainerCount =
        row.VariablePayload().variableControlDiscreteRetargetIncomingContainerCount;
    auto& incoming = row.VariableControlRetargetIncoming();
    if (incomingRoot == 0 ||
        incomingLeafCount > incoming.leaves.size() ||
        incomingNestedCount > incoming.nestedInstances.size() ||
        incomingContainerCount > incoming.containers.size() ||
        row.VariablePayload().variableControlDiscreteRetargetIncomingNestedVariableControlCount > incoming.controllers.size() ||
        row.VariablePayload().variableControlDiscreteRetargetIncomingSelectionCount > incoming.selectionPath.size() ||
        incomingLeafCount > row.variableControlLeafInstances.size() ||
        incomingNestedCount > row.variableControlChildInstances.size()) {
        return false;
    }
    const auto incomingView = engine.playableInstances.Classify(incomingRoot);
    if (incomingLeafCount == 0 && !incomingView.live) return false;
    if (incomingView.live) {
        if (incomingView.parent != row.rootInstance || incomingView.scheduleEpoch !=
            row.VariablePayload().variableControlDiscreteRetargetIncomingChildEpoch) return false;
    } else {
        if (row.VariablePayload().variableControlDiscreteRetargetIncomingNestedVariableControlCount != 0)
            return false;
        for (std::uint32_t index = 0; index < incomingLeafCount; ++index) {
            std::size_t slot = 0;
            const auto logicalSlot = row.scheduleStorageBase + index +
                (row.variableControlDiscreteRetargetReplacement
                    ? row.variableControlDiscreteTransitionOffset : 0u);
            if (!engine.ResolvePlayableMemberSlot(logicalSlot, &slot) ||
                !VariableControlDiscreteTargetStarted(engine, row, index, engine.mixer.BlocksRendered()) ||
                !engine.ReadPlayableMember(slot).completion.resourcesRetired ||
                engine.playableInstances.Classify(
                    row.VariableControlRetargetIncoming().leaves[index].handle).live) return false;
        }
        for (std::uint32_t index = 0; index < incomingNestedCount; ++index) {
            if (engine.playableInstances.Classify(
                    row.VariableControlRetargetIncoming().nestedInstances[index]).live) return false;
        }
    }
    // A silent initial match has no discrete slot. Preserve every continuous
    // child and its exact epoch when the first match arrives.
    const bool insert = row.variableControlChildCount == row.variableControlChildWeightCount;
    if ((insert && row.variableControlChildCount == row.variableControlChildInstances.size()) ||
        row.variableControlContinuousMemberCount > row.variableControlLeafInstances.size() - incomingLeafCount)
        return false;
    const auto outgoingRoot = insert
        ? harken::PlayableInstanceHandle{}
        : row.variableControlChildInstances[0];
    if (outgoingRoot != 0 && outgoingRoot != incomingRoot) {
        const auto* ownedSchedule = FindDirectScheduleAggregateChild(
            row, outgoingRoot, row.variableControlChildEpochs[0]);
        // Native schedules retain the tree until their original service has
        // consumed source completion and returned every child and read fence.
        // Promotion only replaces the VC membership in that lifecycle.
        if (ownedSchedule == nullptr || !ownedSchedule->lifecycleOwned) {
            RetirePlayableInstanceTree(
                engine, outgoingRoot,
                harken::PlayableTerminalKind::ReplacementReset);
        }
    }
    auto controllerCount = row.VariablePayload().variableControlDiscreteRetargetIncomingNestedVariableControlCount;
    auto containerCount = incomingView.live ? incomingContainerCount : 0u;
    for (std::uint32_t index = 0; index < row.variableControlNestedContainerCount; ++index) {
        const auto& container = row.variableControlContainers[index];
        if (!IsContinuousVariableDescendant(engine, row, container.handle, container.epoch)) continue;
        if (containerCount >= incoming.containers.size()) return false;
        incoming.containers[containerCount++] = container;
    }
    const auto outgoingNestedVariableControlCount =
        row.variableControlNestedVariableControlCount;
    for (std::uint32_t index = 0;
         index < outgoingNestedVariableControlCount; ++index) {
        const auto& reference = row.variableControlControllers[index].service;
        if (reference.Valid() && IsContinuousVariableDescendant(engine, row, reference.owner, reference.epoch)) {
            if (controllerCount >= incoming.controllers.size()) return false;
            incoming.controllers[controllerCount++] = row.variableControlControllers[index];
            continue;
        }
        if (reference.Valid()) {
            if (!RetireNestedVariableControlService(engine, row.variableControlControllers[index].service)) return false;
            row.variableControlControllers[index].instance = {};
            row.variableControlControllers[index].decision = {};
            continue;
        }
        if (row.variableControlControllers[index].instance.Valid()) {
            (void)engine.variableControlInstances.Release(
                row.variableControlControllers[index].instance);
            row.variableControlControllers[index].instance = {};
        }
        const auto decision = row.variableControlControllers[index].decision;
        if (decision.Valid()) {
            if (!RetireNestedVariableControlDecision(engine, decision)) {
engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
                return false;
            }
            row.variableControlControllers[index].decision = {};
        }
    }
    if (insert) {
        for (auto index = row.variableControlChildCount; index > 0; --index) {
            row.variableControlChildInstances[index] = row.variableControlChildInstances[index - 1u];
            row.variableControlChildKinds[index] = row.variableControlChildKinds[index - 1u];
            row.variableControlChildEpochs[index] = row.variableControlChildEpochs[index - 1u];
        }
        ++row.variableControlChildCount;
    }
    row.variableControlChildInstances[0] = incomingView.live ? incomingRoot : 0;
    row.variableControlChildKinds[0] = incomingView.kind;
    row.variableControlChildEpochs[0] = incomingView.scheduleEpoch;
    row.variableControlNestedChildCount = incomingView.live
        ? 1u + incomingNestedCount + incomingLeafCount : 0u;
    row.variableControlNestedContainerCount = containerCount;
    row.variableControlNestedVariableControlCount = controllerCount;
    row.variableControlControllers.swap(row.VariableControlRetargetIncoming().controllers);
    row.variableControlContainers.swap(row.VariableControlRetargetIncoming().containers);
    row.VariablePayload().variableControlDiscreteRetargetIncomingNestedVariableControlCount = 0;
    row.VariablePayload().variableControlDiscreteRetargetIncomingContainerCount = 0;
    for (std::uint32_t index = 0; index < incomingLeafCount; ++index) {
        row.variableControlLeafInstances[index] =
            engine.playableInstances.Classify(
                row.VariableControlRetargetIncoming().leaves[index].handle).live
                ? row.VariableControlRetargetIncoming().leaves[index].handle : 0;
        row.variableControlLeafEpochs[index] =
            row.variableControlLeafInstances[index] != 0
                ? row.VariableControlRetargetIncoming().leaves[index].epoch : 0;
    }
    row.variableControlNestedQueueSuccessorInstance =
        row.VariablePayload().variableControlDiscreteRetargetIncomingQueueSuccessorInstance;
    row.variableControlNestedQueueSuccessorEpoch =
        row.VariablePayload().variableControlDiscreteRetargetIncomingQueueSuccessorEpoch;
    row.variableControlNestedQueueSuccessorOrdinal =
        row.VariablePayload().variableControlDiscreteRetargetIncomingQueueSuccessorOrdinal;
    row.variableControlNestedQueueOwnerInstance =
        row.VariablePayload().variableControlDiscreteRetargetIncomingQueueOwnerInstance;
    row.variableControlNestedQueueOwnerEpoch =
        row.VariablePayload().variableControlDiscreteRetargetIncomingQueueOwnerEpoch;
    row.variableControlNestedQueueOwnerIndex =
        row.VariablePayload().variableControlDiscreteRetargetIncomingQueueOwnerIndex;
    if (row.VariableControlPropertyRoot().stableId == VnObjectId{}) {
        row.selectionPath.Clear();
        row.selectionCount =
            std::min(row.VariablePayload().variableControlDiscreteRetargetIncomingSelectionCount,
                     static_cast<std::uint32_t>(row.selectionPath.size()));
        for (std::uint32_t index = 0; index < row.selectionCount; ++index) {
            row.selectionPath[index] =
                row.VariableControlRetargetIncoming().selectionPath[index];
        }
    }
    row.variableControlDiscreteHasZeroWorkCompletion =
        row.variableControlDiscreteRetargetHasZeroWorkCompletion;
    row.variableControlDiscreteZeroWorkCompletionFrame =
        row.VariablePayload().variableControlDiscreteRetargetZeroWorkCompletionFrame;
    row.variableControlDiscreteRetargetHasZeroWorkCompletion = false;
    row.VariablePayload().variableControlDiscreteRetargetZeroWorkCompletionFrame = 0;
    RefreshVariableControlZeroWorkCompletion(row);
    return true;
}

VariableRetargetPrepareStatus PrepareVariableControlRetarget(
    harken::Engine& engine,
    harken::EnginePlayableServiceRow& row,
    const harken::ContainerProgramViewV3& program,
    std::uint64_t observedAudioSequence) noexcept {
    if (!row.variableControlInstance.Valid() ||
        program.continuousAxisCount == 0 ||
        program.continuousAxisCount > 32 ||
        program.evaluationPeriodFrames == 0) {
        return VariableRetargetPrepareStatus::Fatal;
    }
    std::array<VnVariableId, 32> variableIds{};
    std::array<float, 32> values{};
    for (std::uint32_t axis = 0; axis < program.continuousAxisCount;
         ++axis) {
        variableIds[axis] = program.continuousAxes[axis].variableId;
    }
    harken::BankVersionToken bank{};
    if (!engine.variables.CaptureCurrentBank(
            row.variableControlEmitter, variableIds.data(),
            program.continuousAxisCount, values.data(), &bank)) {
        return VariableRetargetPrepareStatus::Retry;
    }
    harken::VariableControlInstanceSnapshot control{};
    if (!engine.variableControlInstances.Capture(
            row.variableControlInstance, &control) ||
        control.continuous.state !=
            harken::VariableControlSideState::Committed ||
        !control.continuous.lastApplied.Valid()) {
        return VariableRetargetPrepareStatus::Retry;
    }
    if (bank.slot == control.continuous.lastApplied.slot &&
        bank.generation == control.continuous.lastApplied.generation) {
        return VariableRetargetPrepareStatus::NoChange;
    }
    if (bank.slot != control.continuous.lastApplied.slot ||
        bank.generation < control.continuous.lastApplied.generation) {
        return VariableRetargetPrepareStatus::Fatal;
    }
    const auto advanceUnchangedBank = [&]() noexcept {
        const harken::VariableControlInstanceStatus status =
            engine.variableControlInstances.AdvanceCommittedSideBank(
                row.variableControlInstance,
                harken::VariableControlSide::Continuous,
                control.continuous.lastApplied, bank);
        if (status == harken::VariableControlInstanceStatus::Ok) {
            return VariableRetargetPrepareStatus::NoChange;
        }
        return status == harken::VariableControlInstanceStatus::Stale
            ? VariableRetargetPrepareStatus::Retry
            : VariableRetargetPrepareStatus::Fatal;
    };

    std::array<harken::ContinuousGridWeight, 64> weights{};
    std::uint32_t weightCount = 0;
    const harken::GridEvaluationStatus evaluation =
        harken::EvaluateContinuousGrid(
            program, values.data(), program.continuousAxisCount,
            weights.data(), static_cast<std::uint32_t>(weights.size()),
            &weightCount);
    if (evaluation == harken::GridEvaluationStatus::Capacity) {
        return VariableRetargetPrepareStatus::Capacity;
    }
    if (evaluation != harken::GridEvaluationStatus::Ok) {
        return VariableRetargetPrepareStatus::Fatal;
    }
    std::uint32_t priorMemberCount = 0;
    std::array<harken::EnginePlayableMemberReference, 64> currentReferences{};
    std::array<harken::WeightSegmentV1, 64> currentWeights{};
    if (!CaptureCurrentContinuousMembers(engine, row, currentReferences, currentWeights, &priorMemberCount))
        return VariableRetargetPrepareStatus::Retry;
    const PlayableStorageBases bases = StorageBasesForRow(engine, row);
    const std::size_t currentBase =
        bases.member +
        row.variableControlContinuousMemberOffset;
    if (weightCount > program.maxActiveRows ||
        weightCount > engine.config.maxVariableControlActiveRows ||
        priorMemberCount > row.variableControlLeafInstances.size() ||
        row.variableControlDiscreteMemberCount > row.variableControlLeafInstances.size() - priorMemberCount) {
        return VariableRetargetPrepareStatus::Capacity;
    }
    if (!row.VariablePayload().variableControlRetargetMembers.empty() ||
        currentBase + priorMemberCount >
            engine.PlayableMemberCount()) {
        return VariableRetargetPrepareStatus::Fatal;
    }
    std::array<float, 64> targetWeights{};
    std::array<std::uint32_t, 64> pendingLogicalOrdinals{};
    std::array<std::uint64_t, 64> pendingLogicalCompletionFrames{};
    std::array<bool, 64> pendingLogicalCompleted{};
    std::uint32_t pendingLogicalCount = 0;
    std::array<std::size_t, 64> currentMemberSlots{};
    for (std::uint32_t index = 0; index < priorMemberCount; ++index) {
        harken::EnginePlayableServiceRow* owner = nullptr;
        if (!engine.ResolvePlayableMember(currentReferences[index], &owner, &currentMemberSlots[index]))
            return VariableRetargetPrepareStatus::Retry;
    }
    for (std::uint32_t index = 0; index < priorMemberCount; ++index) {
        const std::uint32_t ordinal = currentReferences[index].authoredChildOrdinal;
        if (!engine.ReadPlayableMember(currentMemberSlots[index]).completion.resourcesRetired &&
             engine.voices.Resolve(
                engine.ReadPlayableMember(
                    currentMemberSlots[index]).render) ==
                nullptr) {
            return VariableRetargetPrepareStatus::Retry;
        }
        bool matched = false;
        for (std::uint32_t desired = 0; desired < weightCount; ++desired) {
            if (!std::isfinite(weights[desired].weight) ||
                weights[desired].weight < 0.0f) {
                return VariableRetargetPrepareStatus::Fatal;
            }
            if (weights[desired].childStableOrdinal == ordinal) {
                matched = true;
                targetWeights[index] = weights[desired].weight;
                break;
            }
        }
        if (!matched) return VariableRetargetPrepareStatus::Fatal;
    }
    const bool packVariableControl =
        !row.variableControlWorldUsesCurrentAuthority &&
        row.Invocation().packLease.leaseToken != 0;
    harken::PlayableWorldViewV1 world{};
    if (!packVariableControl) {
        world = row.variableControlWorldUsesCurrentAuthority
                    ? engine.variables.CurrentPlayableWorld()
                    : row.VariableControlWorld();
        if (world.generation != row.Invocation().worldGeneration) {
            return VariableRetargetPrepareStatus::Fatal;
        }
    }
    for (std::uint32_t current = 0;
         current < row.variableControlContinuousLogicalCount; ++current) {
        const std::uint32_t ordinal =
            row.variableControlContinuousLogicalOrdinals[current];
        const bool retained = std::any_of(
            weights.begin(), weights.begin() + weightCount,
            [&](const harken::ContinuousGridWeight& desired) {
                return desired.childStableOrdinal == ordinal;
            });
        if (!retained) continue;
        if (pendingLogicalCount >= pendingLogicalOrdinals.size()) {
            return VariableRetargetPrepareStatus::Capacity;
        }
        pendingLogicalOrdinals[pendingLogicalCount] = ordinal;
        pendingLogicalCompletionFrames[pendingLogicalCount] =
            row.variableControlContinuousLogicalCompletionFrames[current];
        pendingLogicalCompleted[pendingLogicalCount] =
            row.variableControlContinuousLogicalCompleted[current];
        ++pendingLogicalCount;
    }
    if (weightCount != row.variableControlChildWeightCount) return VariableRetargetPrepareStatus::Fatal;
    std::array<float, 64> childTargetWeights{};
    bool desiredEquivalent = true;
    for (std::uint32_t index = 0; index < row.variableControlChildWeightCount; ++index) {
        const auto& child = row.VariablePayload().variableControlMemberWeights.Children()[index];
        const auto desired = std::find_if(weights.begin(), weights.begin() + weightCount,
            [&](const harken::ContinuousGridWeight& weight) { return weight.childStableOrdinal == child.ordinal; });
        if (desired == weights.begin() + weightCount || !std::isfinite(desired->weight) || desired->weight < 0.0f)
            return VariableRetargetPrepareStatus::Fatal;
        childTargetWeights[index] = desired->weight;
        desiredEquivalent = desiredEquivalent && desired->weight == child.current.endWeight;
    }
    for (std::uint32_t index = 0; index < priorMemberCount; ++index)
        desiredEquivalent = desiredEquivalent && targetWeights[index] == currentWeights[index].endWeight;
    if (desiredEquivalent) return advanceUnchangedBank();
    // The same pending write would supersede this unclaimed cut on the next
    // visit. Leave the members available for the incoming bank instead.
    if (engine.variables.HasPendingBankWrite(row.variableControlEmitter, variableIds.data(), program.continuousAxisCount))
        return VariableRetargetPrepareStatus::Retry;
    if (row.variableControlChildWeightCount > program.maxLiveRows) return VariableRetargetPrepareStatus::Capacity;

    const std::uint64_t blockFrames = engine.config.blockFrames;
    const std::uint64_t observedFrame =
        observedAudioSequence > UINT64_MAX / blockFrames
            ? UINT64_MAX
            : observedAudioSequence * blockFrames;
    const std::uint64_t configuredLead =
        engine.timelinePool.PublishLeadQuanta();
    const std::uint64_t consumerFrontier =
        engine.timelinePool.ConsumerFrontier().load(
            std::memory_order_acquire);
    const std::uint64_t catchUpBacklog =
        observedAudioSequence > consumerFrontier
            ? observedAudioSequence - consumerFrontier
            : 0;
    const std::uint64_t configuredRunway = configuredLead == UINT64_MAX
        ? UINT64_MAX
        : std::max<std::uint64_t>(4u, configuredLead + 2u);
    const std::uint64_t leadQuanta =
        configuredRunway == UINT64_MAX ||
                catchUpBacklog > UINT64_MAX - configuredRunway
            ? UINT64_MAX
            : configuredRunway + catchUpBacklog;
    const std::uint64_t leadFrames =
        leadQuanta > UINT64_MAX / blockFrames
            ? UINT64_MAX
            : leadQuanta * blockFrames;
    const std::uint64_t firstOpen =
        observedFrame > UINT64_MAX - leadFrames
            ? UINT64_MAX
            : std::max(engine.timelinePool.PublishCutoffFrame(),
                       observedFrame + leadFrames);
    const std::uint64_t cadenceFloor =
        std::max(firstOpen, row.VariablePayload().variableControlNextEvaluationFrame);
    std::uint64_t decisionFrame = 0;
    if (!harken::ResolveVariableControlCadenceFrame(
            row.startFrame, program.evaluationPeriodFrames,
             cadenceFloor, &decisionFrame)) {
        return VariableRetargetPrepareStatus::Fatal;
    }
    std::uint64_t clipDuration = UINT64_MAX;
    const auto clipStatus = LimitInheritedNaturalClipDuration(engine, &row, row.ownerInstance,
        decisionFrame, &clipDuration);
    if (clipStatus == harken::NaturalClipStartStatus::Invalid) return VariableRetargetPrepareStatus::Fatal;
    if (clipStatus == harken::NaturalClipStartStatus::Ended) return VariableRetargetPrepareStatus::NoChange;
    std::uint64_t retargetZeroWorkCompletionFrame = 0;
    bool retargetHasZeroWorkCompletion = false;
    for (std::uint32_t index = 0; index < pendingLogicalCount; ++index) {
        if (pendingLogicalCompleted[index]) continue;
        retargetHasZeroWorkCompletion = true;
        retargetZeroWorkCompletionFrame = std::max(
            retargetZeroWorkCompletionFrame,
            pendingLogicalCompletionFrames[index]);
    }
    // A queue can promote another member before this control cut. Preserve
    // the new weight for it without publishing an arm on the expired voice.
    std::array<bool, 64> active{};
    std::uint32_t audioMemberCount = 0;
    for (std::uint32_t i = 0; i < priorMemberCount; ++i) {
        const auto& member = engine.ReadPlayableMember(currentMemberSlots[i]);
        if (member.completion.resourcesRetired) continue;
        const auto* queue = engine.ResolvePlayableService(currentReferences[i].service);
        if (queue && queue->queueMode && queue->parentService.Valid()) {
            const auto& completion = member.render == queue->renderHandle ?
                queue->QueuePayload().queueCurrentCompletion : member.nativeCompletion;
            if (harken::IsBoundKnownCompletionPredicate(completion) &&
                completion.absoluteLogicalCompleteFrame <= decisionFrame) continue;
        }
        active[i] = true;
        ++audioMemberCount;
    }
    const harken::ScheduleGroupReserveStatus groupPreflight =
        engine.timelinePool.PreflightScheduleGroupSlices(decisionFrame, 1);
    if (decisionFrame >= engine.timelinePool.WindowEndFrame() ||
        groupPreflight != harken::ScheduleGroupReserveStatus::Committed ||
        !engine.timelineArms.PrepareAvailable(audioMemberCount) ||
        !engine.armGroups.PrepareAvailable(1u) ||
        audioMemberCount > engine.playLedBatchScratch.size() ||
        !AtomicBatchFitsCapacities(engine, audioMemberCount) ||
        !AdmitCommandBatch(engine, audioMemberCount)) {
        return VariableRetargetPrepareStatus::Retry;
    }
    if (audioMemberCount != 0 &&
        engine.timelinePool.PreflightSingleEventTransactions(
            decisionFrame, audioMemberCount,
            engine.timelinePool.PublishCutoffFrame()) !=
            harken::ReserveRefusal::None) {
        return VariableRetargetPrepareStatus::Retry;
    }

    if (!engine.PrepareVariableControlMemberWeights(row, priorMemberCount))
        return VariableRetargetPrepareStatus::Retry;
    harken::StableStoragePreparation relationBacking;
    if (!engine.PrepareMemberRelationWrite(priorMemberCount, &relationBacking))
        return VariableRetargetPrepareStatus::Retry;
    // The cut owns the selected references until publication and retirement finish.
    // Current weights remain authoritative until its envelope has completed.
    struct RetargetMemberPreparation {
        using Members = std::vector<harken::EnginePlayableServiceRow::VariableControlRetargetMember>;
        Members& members;
        bool retained = false;
        ~RetargetMemberPreparation() {
            if (!retained) Members{}.swap(members);
        }
    } memberPreparation{row.VariablePayload().variableControlRetargetMembers};
    if (priorMemberCount != 0) {
        if (!engine.AllowNativeBackingAllocation()) return VariableRetargetPrepareStatus::Retry;
        try { row.VariablePayload().variableControlRetargetMembers.resize(priorMemberCount); }
        catch (...) { return VariableRetargetPrepareStatus::Retry; }
    }
    auto& retargetMembers = row.VariablePayload().variableControlRetargetMembers;
    struct ControlProgramReservations {
        std::array<harken::EngineControlProgramRecord*, 64> records{};
        ~ControlProgramReservations() {
            for (auto* record : records) if (record != nullptr) record->reserved = false;
        }
    } programs;
    for (std::uint32_t index = 0; index < priorMemberCount; ++index) {
        if (!active[index]) continue;
        programs.records[index] = engine.AcquireVariableControlRetargetProgram(row.identity);
        if (programs.records[index] == nullptr) return VariableRetargetPrepareStatus::Retry;
    }

    PreparedTimelineStarts starts(engine);
    harken::DecisionToken decision{};
    harken::LogicCommitSequence ticket = 0;
    harken::ArmGroupToken group{};
    std::uint32_t reservedArmCount = 0;
    std::array<std::size_t, 64> transitionMemberSlots{};
    bool sidePrepared = false;
    const auto rollback = [&]() {
        starts.Cancel();
        if (decision.Valid()) {
            (void)engine.decisions.Cancel(decision);
            (void)engine.decisions.ReclaimCancelled(decision);
        }
        RestorePreparedVariableSide(engine, row, harken::VariableControlSide::Continuous,
            decision, control.continuous.decision, sidePrepared);
    };
    if (!ReserveQueueDecision(engine, row, &decision, &ticket, {}, 1)) {
        rollback();
        return VariableRetargetPrepareStatus::Retry;
    }
    if (!starts.PrepareDecision(row.rootInstance, decisionFrame, decision)) {
        rollback();
        return VariableRetargetPrepareStatus::Retry;
    }
    const harken::PlayableInstanceView instance =
        engine.playableInstances.Classify(row.rootInstance);
    if (!instance.live) {
        rollback();
        return VariableRetargetPrepareStatus::Fatal;
    }
    for (std::uint32_t index = 0; index < row.variableControlChildWeightCount; ++index) {
        auto& child = row.VariablePayload().variableControlMemberWeights.Children()[index];
        if (harken::RetargetWeightSegment(&child.current, decisionFrame, std::max(2u, program.envelopeFrames),
                childTargetWeights[index], decision, bank, &child.pending) != harken::WeightSegmentStatus::Ok) {
            rollback();
            return VariableRetargetPrepareStatus::Fatal;
        }
    }
    const std::uint64_t armDeadline =
        (decisionFrame / blockFrames) * blockFrames;
    std::array<harken::TimelineArmToken, 64> audioArms{};
    std::uint16_t audioArmCount = 0;
    for (; reservedArmCount < priorMemberCount; ++reservedArmCount) {
        std::size_t& memberSlot = transitionMemberSlots[reservedArmCount];
        auto& member = retargetMembers[reservedArmCount];
        auto& pending = member.pendingWeight;
        const std::uint32_t envelopeFrames =
            program.envelopeFrames == 0 ? 2u : program.envelopeFrames;
        const std::size_t currentSlot =
            currentMemberSlots[reservedArmCount];
        member.reference = currentReferences[reservedArmCount];
        memberSlot = currentSlot;
        if (!active[reservedArmCount]) {
            if (harken::RetargetWeightSegment(&currentWeights[reservedArmCount],
                    decisionFrame, envelopeFrames, targetWeights[reservedArmCount], decision, bank,
                    &pending) != harken::WeightSegmentStatus::Ok) {
                ++reservedArmCount;
                rollback();
                return VariableRetargetPrepareStatus::Fatal;
            }
            continue;
        }
        const VnVoiceHandle render =
            engine.ReadPlayableMember(memberSlot).render;
        if (!starts.PrepareControlArm(
                static_cast<std::uint32_t>(render),
                static_cast<std::uint32_t>(render >> 32),
                decisionFrame, armDeadline, row.rootInstance,
                engine.ReadPlayableMember(memberSlot).voice.Facts().target,
                harken::ParentAudioGroupRef{decision},
                audioArmCount,
                &member.arm) ||
            harken::RetargetWeightSegment(
                &currentWeights[reservedArmCount],
                decisionFrame, envelopeFrames,
                targetWeights[reservedArmCount], decision, bank,
                &pending) != harken::WeightSegmentStatus::Ok) {
            ++reservedArmCount;
            rollback();
            return VariableRetargetPrepareStatus::Fatal;
        }
        audioArms[audioArmCount++] = member.arm;
    }
    if (!starts.PrepareArmGroup(
            decision, audioArms.data(), audioArmCount, &group)) {
        rollback();
        return VariableRetargetPrepareStatus::Retry;
    }
    harken::DecisionToken superseded{};
    const auto prepareStatus =
        engine.variableControlInstances.PrepareNewerSide(
            row.variableControlInstance,
            harken::VariableControlSide::Continuous, decision, bank,
            &superseded);
    sidePrepared = prepareStatus == harken::VariableControlInstanceStatus::Ok;
    if (!sidePrepared) {
        rollback();
        return VariableRetargetPrepareStatus::Retry;
    }

    for (std::uint32_t index = 0; index < priorMemberCount; ++index) {
        const std::size_t memberSlot = transitionMemberSlots[index];
        const auto& member = retargetMembers[index];
        if (!member.arm.Valid()) continue;
        harken::EnginePlayableServiceRow* resourceService = nullptr;
        std::size_t checkedSlot = 0;
        const auto& memberReference = member.reference;
        if (!engine.ResolvePlayableMember(memberReference, &resourceService, &checkedSlot) ||
            checkedSlot != memberSlot) {
            rollback();
            return VariableRetargetPrepareStatus::Fatal;
        }
        auto& controlProgram = *programs.records[index];
        auto& payload = controlProgram.payload;
        payload = {};
        payload.kind = harken::TimelineEventKind::VariableWeight;
        payload.target = engine.ReadPlayableMember(memberSlot).voice.Facts().target;
        payload.variableWeight = member.pendingWeight;
        if (row.variableControlIndependentFrontier)
            payload.variableWeightOwner = {row.ownerInstance, row.ownerEpoch, 1};
        auto& event = controlProgram.event;
        event = {};
        event.logicCommitSequence = ticket;
        event.eventIndex = index;
        event.transactionOrdinal = index;
        event.subeventPhase = 30u;
        event.payload = 0;
        event.armToken = member.arm;
        auto& runtime = controlProgram.runtime;
        runtime = {};
        runtime.generation = row.rootInstance;
        runtime.payloads = &payload;
        runtime.payloadCount = 1;
        auto& schedule = controlProgram.schedule;
        schedule = {};
        schedule.ownerInstance = row.rootInstance;
        schedule.ownerInstanceScheduleEpoch = instance.scheduleEpoch;
        schedule.transactionId = ticket;
        schedule.entryAnchorFrame = decisionFrame;
        schedule.events = &event;
        schedule.eventCount = 1;
        schedule.runtimeProgram = {row.rootInstance, &runtime};
        schedule.armToken = event.armToken;
        if (!starts.PrepareProgram(schedule)) {
            rollback();
            return starts.PermanentFailure() ? FatalRetarget(starts.FailureCategory())
                                             : VariableRetargetPrepareStatus::Retry;
        }
    }
    harken::ScheduleGroupSliceInput groupSlice{};
    groupSlice.executeFrame = decisionFrame;
    groupSlice.decision = decision;
    groupSlice.members = audioArms.data();
    groupSlice.memberCount = audioArmCount;
    if (!starts.PrepareGroup(groupSlice)) {
        rollback();
        return starts.PermanentFailure() ? FatalRetarget(starts.FailureCategory())
                                         : VariableRetargetPrepareStatus::Retry;
    }
    std::uint32_t page = 0;
    const harken::HorizonPageHeader* header = nullptr;
    if (!engine.timelinePool.PageForFrame(decisionFrame, &page) ||
        page == UINT32_MAX ||
        (header = engine.timelinePool.Page(page)) == nullptr ||
        header->pageGeneration == 0 ||
        header->pageGeneration > UINT32_MAX) {
engine.RequireRecreation(header != nullptr && header->pageGeneration > UINT32_MAX ? VN_RUNTIME_FAULT_GENERATION_EXHAUSTED : VN_RUNTIME_FAULT_INTERNAL_STATE);
        rollback();
        return VariableRetargetPrepareStatus::Fatal;
    }
    std::array<harken::CommandRecord, harken::kMaxKnownScheduleLeaves> controlCommands{};
    for (std::uint32_t index = 0; index < priorMemberCount; ++index) {
        const std::size_t memberSlot = transitionMemberSlots[index];
        harken::CommandRecord& command = controlCommands[index];
        command = {};
        command.opcode = harken::kOpcodePlay;
        command.payload.play.batch.batchVersion =
            harken::kPlayLedBatchVersion;
        command.payload.play.batch.batchKind =
            harken::PlayLedBatchKind::TimelineControlArm;
        command.payload.play.batch.batchCommandCount = 1;
        const harken::TimelineArmToken arm = retargetMembers[index].arm;
        command.payload.play.batch.armToken =
            (static_cast<std::uint64_t>(arm.generation) << 32) |
            arm.slot;
        command.payload.play.handle =
            engine.ReadPlayableMember(memberSlot).render;
        command.payload.play.sourceIdentity =
            engine.ReadPlayableMember(memberSlot).render;
    }
    for (std::uint32_t index = 0; index < priorMemberCount; ++index) {
        if (!retargetMembers[index].arm.Valid()) continue;
        if (!starts.AddCommand(controlCommands[index])) {
            rollback();
            return VariableRetargetPrepareStatus::Retry;
        }
    }
    if (!starts.ReserveCommands()) {
        rollback();
        return VariableRetargetPrepareStatus::Retry;
    }
    std::array<harken::EnginePlayableMemberReference, 64> verifiedReferences{};
    std::array<harken::WeightSegmentV1, 64> verifiedWeights{};
    std::uint32_t verifiedCount = 0;
    bool currentMembersValid = CaptureCurrentContinuousMembers(engine, row, verifiedReferences,
        verifiedWeights, &verifiedCount) && verifiedCount == priorMemberCount;
    for (std::uint32_t index = 0; index < priorMemberCount && currentMembersValid; ++index) {
        const auto& expected = currentReferences[index];
        const auto& actual = verifiedReferences[index];
        currentMembersValid = expected.service.token == actual.service.token &&
            expected.service.owner == actual.service.owner && expected.service.epoch == actual.service.epoch &&
            expected.service.invocationGeneration == actual.service.invocationGeneration &&
            expected.partitionGeneration == actual.partitionGeneration && expected.memberOffset == actual.memberOffset &&
            expected.leaf == actual.leaf && expected.leafEpoch == actual.leafEpoch &&
            expected.authoredChildOrdinal == actual.authoredChildOrdinal &&
            currentWeights[index].segmentGeneration == verifiedWeights[index].segmentGeneration &&
            currentWeights[index].decision.slot == verifiedWeights[index].decision.slot &&
            currentWeights[index].decision.generation == verifiedWeights[index].decision.generation;
    }
    const auto relationUse = relationBacking.Use();
    if (!currentMembersValid || !starts.PrepareServiceFrontier(row, decision, ticket) || !starts.Commit(ticket)) {
        rollback();
        if (!currentMembersValid) return VariableRetargetPrepareStatus::Retry;
        engine.RequireRecreation(starts.FailureCategory());
        return VariableRetargetPrepareStatus::Fatal;
    }
    for (std::uint32_t index = 0; index < priorMemberCount; ++index) {
        if (!engine.SetPlayableMemberReference(currentBase + index, currentReferences[index])) {
            engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
            return VariableRetargetPrepareStatus::Fatal;
        }
        row.VariablePayload().variableControlMemberWeights[index] = currentWeights[index];
        row.variableControlLeafInstances[row.variableControlDiscreteMemberCount + index] = currentReferences[index].leaf;
        row.variableControlLeafEpochs[row.variableControlDiscreteMemberCount + index] = currentReferences[index].leafEpoch;
    }
    for (std::uint32_t index = priorMemberCount; index < row.variableControlContinuousMemberCount; ++index)
        engine.ClearPlayableMemberReferences(currentBase + index, 1);
    row.variableControlContinuousMemberCount = priorMemberCount;
    row.VariablePayload().variableControlRetargetDecision = decision;
    row.VariablePayload().variableControlRetargetTicket = ticket;
    row.VariablePayload().variableControlRetargetBank = bank;
    row.VariablePayload().variableControlRetargetArmGroup = group;
    row.VariablePayload().variableControlRetargetPages = {
        page + 1u,
        static_cast<std::uint32_t>(header->pageGeneration)};
    row.VariableControlRetargetSlice() = {
        decisionFrame / engine.config.blockFrames,
        header->pageGeneration, decision, 0};
    row.VariablePayload().variableControlRetargetFrame = decisionFrame;
    row.VariablePayload().variableControlRetargetEnvelopeEndFrame = decisionFrame +
        (program.envelopeFrames == 0 ? 2u : program.envelopeFrames);
    row.variableControlRetargetHasZeroWorkCompletion =
        retargetHasZeroWorkCompletion;
    row.VariablePayload().variableControlRetargetZeroWorkCompletionFrame =
        retargetZeroWorkCompletionFrame;
    row.VariablePayload().variableControlRetargetLogicalOrdinals.Clear();
    row.VariablePayload().variableControlRetargetLogicalCompletionFrames.Clear();
    row.VariablePayload().variableControlRetargetLogicalCompleted.Clear();
    row.VariablePayload().variableControlRetargetLogicalCount = pendingLogicalCount;
    std::copy_n(pendingLogicalOrdinals.begin(), pendingLogicalCount,
                row.VariablePayload().variableControlRetargetLogicalOrdinals.begin());
    std::copy_n(pendingLogicalCompletionFrames.begin(), pendingLogicalCount,
                row.VariablePayload().variableControlRetargetLogicalCompletionFrames.begin());
    std::copy_n(pendingLogicalCompleted.begin(), pendingLogicalCount,
                row.VariablePayload().variableControlRetargetLogicalCompleted.begin());
    PublishPlayableServiceOwnership(engine, &row);
    row.scheduleLeafCount = row.variableControlDiscreteMemberCount +
        priorMemberCount;
    row.variableControlRetargetPrepared = true;
    row.variableControlRetargetDecisionCommitted = false;
    row.variableControlRetargetApplied = false;
    row.variableControlRetargetCleanupStarted = false;
    row.variableControlRetargetExitsIssued = false;
    row.variableControlRetargetMembershipFinalized = false;
    row.variableControlRetargetSuperseded = false;
    memberPreparation.retained = true;
    return VariableRetargetPrepareStatus::Prepared;
}

bool HasPlayableMemberSource(const harken::Engine& engine,
    const harken::EnginePlayableMemberRecord& record) noexcept {
    const auto& member = record.completion;
    const auto render = record.render;
    if (member.leafInstance == 0 || member.leafEpoch == 0 || render == 0) return false;
    const auto* source = engine.sourceTerminals.Resolve(member.source);
    if (source != nullptr)
        return source->leaf == member.leafInstance && source->acceptedEpoch == member.leafEpoch &&
            source->render == render;
    const auto arm = record.arm;
    return member.resourcesRetired && member.completedSource.kind != harken::SourceTerminalKind::None &&
        member.sourceRender == render && member.sourceStartArm.slot == arm.slot &&
        member.sourceStartArm.generation == arm.generation &&
        member.sourceStartArm.renderSlot == arm.renderSlot &&
        member.sourceStartArm.renderGeneration == arm.renderGeneration;
}

bool HasPlayableMemberSource(const harken::Engine& engine, std::size_t slot) noexcept {
    return HasPlayableMemberSource(engine, engine.ReadPlayableMember(slot));
}

std::uint64_t PlayableMemberStartSequence(const harken::Engine& engine,
    const harken::EnginePlayableMemberRecord& record) noexcept {
    if (!HasPlayableMemberSource(engine, record)) return 0;
    const auto arm = record.arm;
    harken::TimelineArmObservation observed{};
    if (engine.timelineArms.Observe(arm, &observed)) return observed.startedBlockSequence;
    const auto& member = record.completion;
    return member.sourceRender == record.render &&
        member.sourceStartArm.slot == arm.slot && member.sourceStartArm.generation == arm.generation &&
        member.sourceStartArm.renderSlot == arm.renderSlot && member.sourceStartArm.renderGeneration == arm.renderGeneration
        ? member.sourceStartedBlockSequence : 0;
}

std::uint64_t PlayableMemberStartSequence(const harken::Engine& engine, std::size_t slot) noexcept {
    return PlayableMemberStartSequence(engine, engine.ReadPlayableMember(slot));
}

bool CaptureRetiredQueueSourceProof(const harken::Engine& engine,
    const harken::EnginePlayableServiceRow& row, harken::RetiredQueueSourceProof* proof) noexcept {
    if (proof == nullptr) return false;
    *proof = {};
    std::size_t slot = 0;
    if ((row.HasFeatureArrays() && row.QueuePayload().queueCurrentScheduleLeafCount > 1u) ||
        !engine.ResolvePlayableMemberSlot(row.scheduleStorageBase, &slot) ||
        !HasPlayableMemberSource(engine, slot)) return false;
    const auto& record = engine.ReadPlayableMember(slot);
    const auto& member = record.completion;
    if (record.render != row.renderHandle ||
        !harken::Engine::SameOriginalSingleArm(record.arm, row.arm)) return false;
    harken::SourceTerminalPayload terminal{};
    std::uint64_t completedSequence = 0;
    const auto observed = row.scheduleSourceSyncOwner.Valid() &&
        engine.scheduleSourceServicePhase == harken::EngineScheduleSourceServicePhase::Settling
        ? engine.scheduleSourceObservedAudioSequence : engine.mixer.BlocksRendered();
    const auto* source = engine.sourceTerminals.Resolve(member.source);
    if (source != nullptr) {
        if (!engine.voices.ReleaseObserved(source->release) ||
            !engine.sourceTerminals.Capture(member.source, observed, &terminal)) return false;
        completedSequence = source->completedSequence.load(std::memory_order_acquire);
    } else if (member.resourcesRetired) {
        terminal = member.completedSource;
        completedSequence = member.sourceCompletionSequence;
    }
    if (terminal.kind != harken::SourceTerminalKind::Natural ||
        completedSequence == 0 || completedSequence > observed) return false;
    harken::TimelineArmObservation arm{};
    std::uint64_t tombstoneSequence = 0;
    if (engine.timelineArms.Observe(row.arm, &arm)) {
        if (arm.state != harken::ArmState::Tombstoned) return false;
        tombstoneSequence = arm.tombstoneAudioSequence;
    } else if (member.sourceRender == record.render &&
        harken::Engine::SameOriginalSingleArm(member.sourceStartArm, record.arm)) {
        tombstoneSequence = member.sourceArmTombstoneSequence;
    }
    if (tombstoneSequence == 0 || tombstoneSequence > completedSequence) return false;
    *proof = {row.arm, row.renderHandle, completedSequence, tombstoneSequence};
    return true;
}

// Lifecycle consumers need source completion, independently of Start-arm retirement.
// This observation must not be used as an arm publication or mutation proof.
bool ObservePlayableSourceLifecycle(const harken::Engine& engine,
    const harken::EnginePlayableServiceRow& row, harken::TimelineArmObservation* observation,
    const harken::EnginePlayableMemberRecord* resolvedMember) noexcept {
    const bool armObserved = engine.timelineArms.Observe(row.arm, observation);
    if (engine.playableMemberRecords.ConstructedCount() == 0) return armObserved;
    std::size_t slot = 0;
    if (resolvedMember == nullptr) {
        if (!engine.ResolvePlayableMemberSlot(row.scheduleStorageBase, &slot)) return armObserved;
        resolvedMember = &engine.ReadPlayableMember(slot);
    }
    const auto& record = *resolvedMember;
    if (!HasPlayableMemberSource(engine, record)) return armObserved;
    const auto arm = record.arm;
    if (record.render != row.renderHandle ||
        arm.slot != row.arm.slot || arm.generation != row.arm.generation ||
        arm.renderSlot != row.arm.renderSlot || arm.renderGeneration != row.arm.renderGeneration)
        return armObserved;
    const auto& member = record.completion;
    const bool retainedStart = member.sourceRender == row.renderHandle &&
        member.sourceStartArm.slot == arm.slot && member.sourceStartArm.generation == arm.generation &&
        member.sourceStartArm.renderSlot == arm.renderSlot &&
        member.sourceStartArm.renderGeneration == arm.renderGeneration;
    const auto started = armObserved ? observation->startedBlockSequence
        : retainedStart ? member.sourceStartedBlockSequence : 0;
    if (!armObserved && started == 0 && !member.resourcesRetired) return false;
    observation->startedBlockSequence = started;
    if (!armObserved && retainedStart)
        observation->actualStartFrame = member.sourceActualStartFrame;
    observation->logicalCompletionSequence = member.sourceCompletionSequence;
    observation->tombstoneAudioSequence = 0;
    if (member.resourcesRetired) {
        observation->state = harken::ArmState::Tombstoned;
        observation->tombstoneAudioSequence = member.sourceReleaseSequence;
    } else if (started != 0) {
        observation->state = harken::ArmState::Started;
    }
    return true;
}

void ReanchorOrdinarySoundSuccessor(harken::Engine& engine, harken::EnginePlayableServiceRow& sound,
    const harken::TimelineArmObservation& started) noexcept {
    if (started.actualStartFrame == UINT64_MAX || started.actualStartFrame <= sound.startFrame) return;
    auto* parent = engine.ResolvePlayableService(sound.parentService);
    if (!DefersOrdinarySelection(parent)) return;
    auto& cursor = *parent->scheduleAggregate->ordinary;
    // Only move an unplanned successor of this exact Sound. A scheduled
    // sibling, a replacement, or a parent crop retains its own timing.
    if (cursor.exhausted || cursor.awaitingChildEnd || cursor.unpublished || !cursor.tail ||
        cursor.tail != FindDirectScheduleAggregateChild(*parent, sound.ownerInstance, sound.ownerEpoch)) return;
    const auto delay = started.actualStartFrame - sound.startFrame;
    if (cursor.nextOffsetFrames >= cursor.inheritedEndOffsetFrames ||
        delay >= cursor.inheritedEndOffsetFrames - cursor.nextOffsetFrames) {
        cursor.exhausted = true;
        return;
    }
    cursor.nextOffsetFrames += delay;
}

void ReanchorQueueCurrentCompletionFromStart(
    harken::EnginePlayableServiceRow& row,
    const harken::TimelineArmObservation& started) noexcept {
    if (!row.HasFeatureArrays()) return;
    auto& completion = row.QueuePayload().queueCurrentCompletion;
    if (!harken::IsBoundKnownCompletionPredicate(completion)) return;
    if (started.startedBlockSequence != 0 && started.actualStartFrame != UINT64_MAX &&
        started.actualStartFrame >= completion.absoluteLogicalStartFrame) {
        const auto delay = started.actualStartFrame - completion.absoluteLogicalStartFrame;
        if (completion.absoluteLogicalCompleteFrame <= UINT64_MAX - delay) {
            completion.absoluteLogicalStartFrame += delay;
            completion.absoluteLogicalCompleteFrame += delay;
            row.startFrame = started.actualStartFrame;
        }
    }
    row.QueuePayload().queueCompletionFrame = std::max(
        completion.absoluteLogicalCompleteFrame,
        row.hasZeroWorkCompletion ? row.zeroWorkCompletionFrame : UINT64_C(0));
}

void RefreshPlayableChildObservation(
    const harken::Engine& engine,
    harken::EnginePlayableServiceRow& row) noexcept {
    const PlayableStorageBases storageBases =
        StorageBasesForRow(engine, row);
    struct StartOccurrence {
        std::uint32_t armSlot;
        std::uint32_t armGeneration;
        VnVoiceHandle render;
    };
    constexpr std::size_t kMaxObservedStarts = 130;
    // Only the fully assigned prefix below observedCount is read.
    std::array<StartOccurrence, kMaxObservedStarts> observed;
    std::size_t observedCount = 0;
    std::uint32_t liveCount = 0;
    std::uint32_t retiringCount = 0;
    std::uint32_t pendingCount = 0;
    const bool acceptsPending =
        row.controlLifecycle == harken::PlayableControlLifecycle::Preparing ||
        row.controlLifecycle == harken::PlayableControlLifecycle::Active;
    const auto renderForArm = [](harken::TimelineArmToken arm) {
        return (static_cast<std::uint64_t>(arm.renderGeneration) << 32) |
            arm.renderSlot;
    };
    const auto add = [&](harken::TimelineArmToken arm,
                         VnVoiceHandle render,
                         const harken::VariableControlMemberCompletion* member = nullptr) {
        if (!arm.Valid() || render == 0) return;
        for (std::size_t index = 0; index < observedCount; ++index) {
            const StartOccurrence& prior = observed[index];
            if (prior.armSlot == arm.slot &&
                prior.armGeneration == arm.generation &&
                prior.render == render) {
                return;
            }
        }
        if (observedCount == observed.size()) return;
        observed[observedCount++] = {arm.slot, arm.generation, render};
        harken::TimelineArmObservation observation{};
        const bool armObserved = engine.timelineArms.Observe(arm, &observation);
        const bool retainedOnset = member != nullptr && member->sourceRender == render &&
            member->sourceStartArm.slot == arm.slot && member->sourceStartArm.generation == arm.generation &&
            member->sourceStartArm.renderSlot == arm.renderSlot &&
            member->sourceStartArm.renderGeneration == arm.renderGeneration;
        const auto startedSequence = armObserved ? observation.startedBlockSequence
            : retainedOnset ? member->sourceStartedBlockSequence : 0;
        if (member != nullptr && !member->resourcesRetired && startedSequence != 0) {
            const auto* source = engine.sourceTerminals.Resolve(member->source);
            if (source != nullptr && source->leaf == member->leafInstance &&
                source->acceptedEpoch == member->leafEpoch && source->render == render &&
                !engine.voices.ReleaseObserved(source->release)) {
                harken::SourceTerminalPayload terminal{};
                const bool completed = engine.sourceTerminals.Capture(member->source,
                    engine.mixer.BlocksRendered(), &terminal);
                if (completed || (armObserved && observation.logicalCompletionSequence != 0 &&
                    observation.state != harken::ArmState::Tombstoned)) ++retiringCount;
                else ++liveCount;
                if (row.lastAppliedBlockSequence == 0 ||
                    startedSequence < row.lastAppliedBlockSequence)
                    row.lastAppliedBlockSequence = startedSequence;
            }
            return;
        }
        if (!armObserved ||
            observation.state == harken::ArmState::Tombstoned) {
            return;
        }
        if (observation.startedBlockSequence != 0 &&
            (row.lastAppliedBlockSequence == 0 ||
             observation.startedBlockSequence <
                 row.lastAppliedBlockSequence)) {
            row.lastAppliedBlockSequence =
                observation.startedBlockSequence;
        }
        if (observation.state == harken::ArmState::Started) {
            if (observation.logicalCompletionSequence == 0) {
                ++liveCount;
            } else {
                ++retiringCount;
            }
            return;
        }
        if (acceptsPending &&
            (observation.state == harken::ArmState::PendingApply ||
             observation.state == harken::ArmState::Armed ||
             observation.state == harken::ArmState::Published)) {
            ++pendingCount;
        }
    };

    const std::size_t base = row.scheduleStorageBase;
    for (std::uint32_t index = 0;
         index < row.variableControlDiscreteMemberCount; ++index) {
        std::size_t slot = 0;
        if (!engine.ResolvePlayableMemberSlot(base + index, &slot)) break;
        const auto& member = engine.ReadPlayableMember(slot);
        add(member.arm, member.render, &member.completion);
    }
    for (std::uint32_t index = 0;
         index < row.variableControlContinuousMemberCount; ++index) {
        std::size_t slot = 0;
        if (!engine.ResolvePlayableMemberSlot(base +
                row.variableControlContinuousMemberOffset + index, &slot)) break;
        const auto& member = engine.ReadPlayableMember(slot);
        add(member.arm, member.render, &member.completion);
    }
    for (std::uint32_t index = 0;
         index < row.variableControlInitialContinuousMemberCount; ++index) {
        if (index >= row.variableControlInitialArms.Continuous().size()) break;
        const auto arm = row.variableControlInitialArms.Continuous()[index];
        add(arm, renderForArm(arm));
    }
    if (row.variableControlDiscreteRetargetEntering) {
        for (std::uint32_t index = 0; row.HasFeatureArrays() && index < row.VariablePayload().variableControlDiscreteRetargetIncomingLeafCount; ++index) {
            std::size_t slot = 0;
            if (!engine.ResolvePlayableMemberSlot(base + index +
                    (row.variableControlDiscreteRetargetReplacement ? row.variableControlDiscreteTransitionOffset : 0u),
                    &slot)) break;
            const auto& member = engine.ReadPlayableMember(slot);
            add(member.arm, member.render, &member.completion);
        }
    }
    row.childLiveCount = liveCount;
    row.childAudibleRetiringCount = retiringCount;
    row.pendingFutureCount = pendingCount;
}

bool PrepareVariableScheduleBranches(ContainerPreparationContext& context,
    harken::EngineActionPlayScratch& scratch,
    const harken::ContainerProgramViewV3& program,
    std::span<const std::uint8_t> dynamic,
    std::span<const std::uint32_t> ordinals,
    std::uint64_t startFrame, std::uint64_t endFrame,
    harken::VariablePlaybackOrder originalOrder, bool haveDiscrete) noexcept {
    auto& engine = *context.engine;
    auto* row = scratch.row;
    if (row == nullptr || !row->variableControlInstance.Valid() ||
        dynamic.size() != ordinals.size() || dynamic.size() > scratch.variableControlChildCount ||
        scratch.storage.variableControlScheduleOwned.size() < dynamic.size()) return false;
    const auto count = static_cast<std::size_t>(std::count(dynamic.begin(), dynamic.end(), std::uint8_t{1}));
    if (count == 0) return true;
    if (row->Invocation().schedulePublicRoot == 0) {
        harken::PlayableInstanceHandle publicRoot = 0;
        std::uint64_t epoch = 0;
        if (!ResolveNativeEntryPublicIdentity(engine, *row, &publicRoot, &epoch)) return false;
        row->Invocation().schedulePublicRoot = publicRoot;
        row->Invocation().schedulePublicRootEpoch = epoch;
    }
    if (row->scheduleVariableChildren != nullptr || scratch.storage.scheduleChildren != nullptr ||
        !ReserveScheduleAttemptChildren(scratch, count)) return false;
    try {
        row->scheduleVariableChildren =
            std::make_unique<std::vector<harken::EngineScheduleAggregateChild>>(count);
        std::size_t destination = 0;
        for (std::size_t top = 0; top < dynamic.size(); ++top) {
            if (dynamic[top] == 0) continue;
            const auto* selected = FindQueueChild(program, ordinals[top]);
            auto& root = scratch.variableControlChildren[top];
            if (selected == nullptr || !root.Valid() ||
                (selected->playable.kind != harken::PlayableKindV1::Sound &&
                 selected->playable.kind != harken::PlayableKindV1::Container &&
                 selected->playable.kind != harken::PlayableKindV1::Track &&
                 selected->playable.kind != harken::PlayableKindV1::Segment) ||
                root.Parent() != row->ownerInstance ||
                scratch.storage.variableControlScheduleOwned[top] != 0) return false;
            auto& record = (*row->scheduleVariableChildren)[destination++];
            record.content = selected->playable;
            record.variableControlSide = top == 0 && haveDiscrete
                ? harken::VariableControlSide::Discrete : harken::VariableControlSide::Continuous;
            record.sourceOffsetFrames = context.sourceOffsetFrames;
            record.musicFromEntry = context.musicFromEntry;
            record.stableLeafOrdinal = ordinals[top];
            auto& properties = record.properties;
            properties.propertyRoot = context.propertyRoot.stableId == VnObjectId{}
                ? context.root : context.propertyRoot;
            properties.ordinals.assign(context.prefixOrdinals.begin(), context.prefixOrdinals.end());
            properties.trackIds.assign(context.prefixTrackIds.begin(), context.prefixTrackIds.end());
            properties.typedPrefix.assign(context.typedPrefix.begin(), context.typedPrefix.end());
            if (properties.ordinals.size() != properties.trackIds.size() ||
                row->selectionCount > row->selectionPath.size() ||
                properties.ordinals.size() + row->selectionCount + 1u > harken::kSelectionPathNodeCapacity ||
                properties.typedPrefix.size() + row->selectionCount + 1u > harken::kSelectionPathNodeCapacity)
                return false;
            for (std::uint32_t index = 0; index < row->selectionCount; ++index) {
                properties.ordinals.push_back(row->selectedChildOrdinals[index]);
                properties.trackIds.push_back({});
                properties.typedPrefix.push_back(row->selectionPath[index]);
            }
            properties.ordinals.push_back(ordinals[top]);
            properties.trackIds.push_back({});
            properties.typedPrefix.push_back(MakeContainerSelectionPathNode(program.containerStableId, ordinals[top]));
            ContainerPreparationContext childContext = context;
            BindScheduleChildPreparation(childContext, *row, record);
            childContext.preparedScheduleRoot = &root;
            childContext.preparedScheduleRootOwnedFlag = &scratch.storage.variableControlScheduleOwned[top];
            childContext.startFrame = startFrame;
            childContext.endFrame = endFrame;
            childContext.originalReadFrame = originalOrder.frame;
            childContext.initialForestReadCutOwner = &scratch.storage;
            if (context.initialNativeForestOwner.Valid() || context.queueSignalEntryOwner.Valid()) {
                const bool discreteSide = *record.variableControlSide == harken::VariableControlSide::Discrete;
                const auto decision = discreteSide ? row->variableControlDiscreteDecision
                    : row->variableControlContinuousDecision;
                if (!decision.Valid() || !row->variableControlIndependentFrontier) return false;
                childContext.initialAdmissionGroup = {decision};
                childContext.initialAdmissionMemberCursor = discreteSide
                    ? &row->variableControlInitialDiscreteMemberCount : &row->variableControlInitialContinuousMemberCount;
            }
            if (!PrepareScheduleChildAttempt(context, scratch, childContext, record) ||
                scratch.storage.variableControlScheduleOwned[top] != 1) return false;
        }
    } catch (const std::bad_alloc&) { harken::detail::RecordCurrentLogicAllocFailure(harken::detail::LogicAllocSite::EngineStorage); return false; }
    return true;
}

bool ResolveVariableScheduleMember(harken::Engine& engine,
    const harken::EnginePlayableServiceRow& row,
    const harken::EnginePlayableMemberReference& member, bool* native) noexcept {
    if (native == nullptr) return false;
    *native = false;
    if (row.scheduleVariableChildren == nullptr) return true;
    auto* branch = engine.ResolvePlayableService(member.service);
    if (branch == nullptr || branch->partition.generation != member.partitionGeneration)
        return false;
    if (branch == &row) return true;
    for (std::size_t depth = 0; branch->parentService.Valid(); ++depth) {
        if (depth >= engine.playableServices.size()) return false;
        auto* parent = engine.ResolvePlayableService(branch->parentService);
        if (parent == nullptr || parent->invocation != row.invocation ||
            parent->invocationGeneration != row.invocationGeneration) return false;
        if (parent == &row) {
            const auto reference = PlayableServiceReference(*branch);
            for (const auto& child : *row.scheduleVariableChildren) {
                if (child.service.owner != reference.owner) continue;
                if (!harken::Engine::SameSelectionServiceReference(child.service, reference)) return false;
                *native = true;
                break;
            }
            return true;
        }
        branch = parent;
    }
    return false;
}

bool CancelVariableScheduleChildren(harken::Engine& engine,
    harken::EngineActionPlayScratch& scratch) noexcept {
    auto* children = scratch.storage.scheduleChildren.get();
    if (children == nullptr || children->count == 0) return true;
    if (children->count > children->owners.size() || scratch.row == nullptr ||
        scratch.row->scheduleVariableChildren == nullptr ||
        scratch.storage.phase == harken::EngineFrontierAttemptPhase::Published ||
        scratch.row->variableControlDiscreteRetargetPrepared || scratch.row->variableControlRetargetPrepared)
        return false;
    auto& row = *scratch.row;
    for (const auto& record : *row.scheduleVariableChildren)
        if (record.lifecycleOwned) return false;
    const auto bases = StorageBasesForRow(engine, row);
    const auto detach = [&](std::uint32_t offset, std::uint32_t& count) {
        std::uint32_t nativeCount = 0;
        bool reachedOriginal = false;
        for (std::uint32_t index = count; index-- > 0;) {
            bool native = false;
            if (!ResolveVariableScheduleMember(engine, row,
                    engine.ReadPlayableMemberReference(bases.member + offset + index), &native)) return false;
            if (native && reachedOriginal) return false;
            if (native) ++nativeCount;
            else reachedOriginal = true;
        }
        // Cancellation consumes pending playback before private member aliases return.
        const bool pendingCancelled = row.phase == harken::EnginePlayableStartPhase::Cancelling &&
            row.pendingFutureCount == 0;
        if (row.scheduleLeafCount < nativeCount || (!pendingCancelled && row.pendingFutureCount < nativeCount)) return false;
        // These private aliases never enter the parent's initial frontier: every
        // Source and native Start retains the descendant's exact resource owner.
        // Detach only this attempt's appended observations before its child owner
        // clears the resource partition. Published records use normal lifecycle.
        if (nativeCount != 0) engine.ClearPlayableMemberReferences(
            bases.member + offset + count - nativeCount, nativeCount);
        count -= nativeCount;
        row.scheduleLeafCount -= nativeCount;
        if (!pendingCancelled) row.pendingFutureCount -= nativeCount;
        return true;
    };
    if (!detach(0, row.variableControlDiscreteMemberCount) ||
        !detach(row.variableControlContinuousMemberOffset, row.variableControlContinuousMemberCount)) return false;
    for (std::uint32_t index = children->count; index-- > 0;) {
        auto& owner = children->owners[index];
        if (owner.engine != &engine || !CancelScheduleChildAttemptOwner(&owner)) return false;
    }
    // The transfer flags survive cancellation because their reservation
    // addresses remain in the parent scratch until its exact safe reset.
    return true;
}

bool BindVariableScheduleMembers(harken::Engine& engine,
    harken::EngineActionPlayScratch& parent) noexcept {
    if (parent.row == nullptr) return false;
    auto& row = *parent.row;
    if (row.scheduleVariableChildren == nullptr) return true;
    struct Member {
        harken::EnginePlayableMemberReference reference{};
        std::uint32_t ordinal = 0;
        bool discrete = false;
    };
    std::array<Member, harken::kMaxKnownScheduleLeaves> members{};
    std::uint32_t count = 0, discrete = 0, continuous = 0;
    const bool collected = VisitInitialScheduleAttempts(engine, parent,
        [&](harken::EngineActionPlayScratch& attempt) noexcept {
            if (&attempt == &parent) return true;
            if (attempt.voiceStartCount > attempt.voiceStarts.size()) return false;
            for (std::uint32_t index = 0; index < attempt.voiceStartCount; ++index) {
                const auto& voice = attempt.voiceStarts[index];
                const auto* source = engine.sourceTerminals.Resolve(voice.sourceTerminal);
                auto* resource = source == nullptr ? nullptr : engine.ResolveSourceResourceOwner(source->resourceOwner);
                if (resource == nullptr || !voice.prepared) return false;
                const auto* branch = resource;
                std::size_t depth = 0;
                while (branch->parentService.Valid()) {
                    if (++depth > engine.playableServices.size()) return false;
                    const auto* ancestor = engine.ResolvePlayableService(branch->parentService);
                    if (ancestor == nullptr) return false;
                    if (ancestor == &row) break;
                    branch = ancestor;
                }
                if (!branch->parentService.Valid() ||
                    engine.ResolvePlayableService(branch->parentService) != &row) return false;
                const auto* ownedBranch = FindVariableScheduleBranch(row, *branch);
                if (ownedBranch == nullptr || !ownedBranch->variableControlSide.has_value()) return false;
                const auto ordinal = branch->parentChildOrdinal;
                const bool discreteMember = *ownedBranch->variableControlSide == harken::VariableControlSide::Discrete;
                harken::WeightSegmentV1 weight{};
                if (!discreteMember && !CaptureVariableControlChildWeight(row, ordinal, &weight)) return false;
                const harken::EnginePlayableMemberRecord* found = nullptr;
                std::uint32_t offset = 0;
                for (; offset < resource->members.size(); ++offset) {
                    const auto* candidate = engine.FindPlayableMember(*resource, offset);
                    if (candidate != nullptr && candidate->render == voice.renderHandle &&
                        candidate->arm.slot == voice.arm.slot && candidate->arm.generation == voice.arm.generation) {
                        found = candidate;
                        break;
                    }
                }
                if (found == nullptr || found->completion.leafInstance == 0 ||
                    found->completion.leafEpoch == 0 || count >= members.size()) return false;
                const harken::EnginePlayableMemberReference reference{
                    PlayableServiceReference(*resource), resource->partition.generation, offset,
                    found->completion.leafInstance, found->completion.leafEpoch, ordinal};
                for (std::uint32_t prior = 0; prior < count; ++prior)
                    if (harken::Engine::SameSelectionServiceReference(members[prior].reference.service, reference.service) &&
                        members[prior].reference.partitionGeneration == reference.partitionGeneration &&
                        members[prior].reference.memberOffset == reference.memberOffset) return false;
                members[count++] = {reference, ordinal, discreteMember};
                if (discreteMember) ++discrete;
                else ++continuous;
            }
            return true;
        });
    if (!collected || row.scheduleLeafCount > engine.config.maxKnownScheduleLeaves ||
        count > engine.config.maxKnownScheduleLeaves - row.scheduleLeafCount ||
        discrete > engine.config.maxKnownScheduleLeaves - row.variableControlDiscreteMemberCount ||
        row.variableControlContinuousMemberCount > engine.config.maxVariableControlLiveRows ||
        continuous > engine.config.maxVariableControlLiveRows - row.variableControlContinuousMemberCount)
        return false;
    if (!engine.PrepareVariableControlMemberWeights(row, row.variableControlContinuousMemberCount + continuous))
        return false;
    harken::StableStoragePreparation backing;
    if (!engine.PrepareMemberRelationWrite(count, &backing)) return false;
    const auto use = backing.Use();
    const auto bases = StorageBasesForRow(engine, row);
    for (std::uint32_t index = 0; index < count; ++index) {
        const auto& member = members[index];
        const auto offset = member.discrete ? row.variableControlDiscreteMemberCount
            : row.variableControlContinuousMemberOffset + row.variableControlContinuousMemberCount;
        if (!engine.SetPlayableMemberReference(bases.member + offset, member.reference)) return false;
        engine.SetPlayableMemberOrdinal(bases.member + offset, member.ordinal);
        if (member.discrete) ++row.variableControlDiscreteMemberCount;
        else {
            harken::WeightSegmentV1 weight{};
            if (!CaptureVariableControlChildWeight(row, member.ordinal, &weight)) return false;
            row.VariablePayload().variableControlMemberWeights[row.variableControlContinuousMemberCount++] = weight;
        }
        const auto leaf = row.scheduleLeafCount++;
        if (leaf == 0) {
            std::size_t physical = 0;
            if (!engine.ResolvePlayableMemberSlot(bases.member + offset, &physical)) return false;
            const auto& actual = engine.ReadPlayableMember(physical);
            row.leaf = actual.leaf;
            row.arm = actual.arm;
            row.renderHandle = actual.render;
        }
        ++row.pendingFutureCount;
    }
    for (std::uint32_t index = 0; index < row.scheduleLeafCount; ++index) {
        const auto offset = index < row.variableControlDiscreteMemberCount ? index
            : row.variableControlContinuousMemberOffset + index - row.variableControlDiscreteMemberCount;
        const auto& reference = engine.ReadPlayableMemberReference(bases.member + offset);
        if (!reference.service.Valid()) return false;
        row.variableControlLeafInstances[index] = reference.leaf;
        row.variableControlLeafEpochs[index] = reference.leafEpoch;
    }
    // Each descendant keeps its original native Start and control group. These
    // exact references let the VC observe completion and apply branch controls.
    return true;
}

} // namespace harken_api
