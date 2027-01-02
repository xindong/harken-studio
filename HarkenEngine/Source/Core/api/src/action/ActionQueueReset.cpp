#include "ActionQueueReset.h"

#include <harken/Harken.h>
#if HARKEN_ENGINE_DEV
#include <harken/HarkenDevelopment.h>
#endif

#include "../CallbackByteSource.h"
#include "../Engine.h"
#include "../EngineNativeBackingEnvelope.h"
#include "../HarkenApiInternal.h"
#include "../PlayableRuntime.h"
#include "../TopologySlotPlan.h"
#include "../container/FrontierPath.h"
#include "../container/MusicActionHistory.h"
#include "../container/MusicCandidate.h"
#include "../container/MusicTransition.h"
#include "../container/QueueContinuation.h"
#include "../container/TrackPlayback.h"
#include "../container/QueueResources.h"
#include "../container/QueueResourcesVisit.h"
#include "../container/RandomSequencePlayback.h"
#include "../container/TraversalPlan.h"
#include "../container/VariableSelection.h"
#include "../control/VoiceControl.h"
#include "../playback/ChildHandoff.h"
#include "../playback/FrontierOwnership.h"
#include "../playback/PlaybackCancellation.h"
#include "../playback/PlaybackControl.h"
#include "../playback/PlaybackPreparation.h"
#include "../playback/PlaybackRetirement.h"
#include "../playback/PreparationContracts.h"
#include "../playback/ServicePreparation.h"
#include "../playback/StartPublication.h"
#include "../playback/VoiceInstallPlan.h"
#include "../playback/VoicePublication.h"
#include "../schedule/LeafPreparation.h"
#include "../schedule/MaterializedSchedule.h"
#include "ActionPublication.h"
#include "ActionSelection.h"
#include "ActionStop.h"
#include "EntryOwnership.h"
#include "ImmediatePlan.h"

#include "harken/core/LogicAllocCheckpoint.h"
#include "harken/core/PlayablePropertyCut.h"
#include "harken/media/ExternalMediaRoot.h"
#include "harken/media/PackLogicImage.h"
#include "harken/render/BusActivityPlan.h"

#include <algorithm>
#include <array>
#include <cassert>
#include <cstddef>
#include <memory>
#include <new>
#include <tuple>
#include <utility>

using namespace harken_api;

namespace harken_api {

bool ReserveImmediateActionSelectionResets(void* opaque,
                                           std::uint32_t count) noexcept {
    auto* plan = static_cast<ImmediateActionPlan*>(opaque);
    if (plan == nullptr || plan->engine == nullptr ||
        count != plan->selectionResetCount + plan->musicResetCount) {
        return false;
    }
    if (plan->engine->logicCommits.Current() == UINT64_MAX) {
        plan->result = VN_RUNTIME_RECREATE_REQUIRED;
        return false;
    }
    const harken::LogicCommitSequence expectedSequence =
        plan->engine->logicCommits.Current() + 1u;
    std::uint32_t preparedCount = 0;
    for (std::uint32_t index = 0; index < plan->stepCount; ++index) {
        const auto& planned = plan->engine->actionStepPlanScratch[index];
        if (planned.deferred ||
            planned.step->opcode != harken::ActionOpcodeV1::Reset ||
            planned.container == nullptr ||
            (planned.container->mode != harken::ContainerModeV1::Random &&
             planned.container->mode != harken::ContainerModeV1::Sequence)) {
            continue;
        }
        harken::SelectionMemoryKeyV1 key{};
        const harken::MemoryScopeV1 memoryScope =
            planned.step->scope == harken::ActionScopeV1::Global
                ? harken::MemoryScopeV1::Global
                : harken::MemoryScopeV1::Emitter;
        if (!harken::MakeSelectionMemoryResetKey(
                plan->engine->variables.CurrentWorldGeneration(),
                *planned.container, memoryScope, plan->emitter, &key)) {
            for (std::uint32_t prior = index; prior-- > 0;) {
                (void)plan->engine->selectionMemory.CancelPreparedReset(
                    &plan->engine->actionSelectionResetScratch[prior]);
            }
            plan->result = VN_INVALID_ARG;
            return false;
        }
        std::uint32_t selectionEvent = 0;
        const bool eventValid = harken::EngineActionPlayStorage::InitialSelectionContext::EventBegin(
            planned.executionOrdinal, &selectionEvent);
        const harken::SelectionMemoryStatusV1 status = !eventValid
            ? harken::SelectionMemoryStatusV1::Capacity
            : (plan->nativeFixedSelection || plan->nativeMusicSelection)
            ? plan->engine->selectionMemory.PreparePendingReset(
                key, expectedSequence, selectionEvent,
                &plan->engine->actionSelectionResetScratch[index], planned.deferredFrame)
            : plan->engine->selectionMemory.PrepareReset(
                key, expectedSequence, selectionEvent,
                &plan->engine->actionSelectionResetScratch[index],
                planned.deferredFrame);
        if (status != harken::SelectionMemoryStatusV1::Ok) {
            for (std::uint32_t prior = index; prior-- > 0;) {
                (void)plan->engine->selectionMemory.CancelPreparedReset(
                    &plan->engine->actionSelectionResetScratch[prior]);
            }
            plan->result =
                status == harken::SelectionMemoryStatusV1::Capacity
                    ? VN_BACKPRESSURE
                    : status == harken::SelectionMemoryStatusV1::RuntimeRecreateRequired
                          ? VN_RUNTIME_RECREATE_REQUIRED
                          : VN_DEVICE_ERROR;
            return false;
        }
        if (!(plan->nativeFixedSelection || plan->nativeMusicSelection) && plan->engine->actionSelectionResetScratch[index].Idempotent()) {
            const auto& firing =
                plan->engine
                    ->actionFiringPlanScratch[planned.firingIndex];
            const harken::ActionFiringStepResult result =
                MakeImmediateActionStepResult(
                    *plan, planned, harken::ActionStepState::NoOp);
            if (!plan->engine->actionFirings.SetPreparedStep(
                    firing.prepared, planned.step->authoredEventIndex,
                    result)) {
                (void)plan->engine->selectionMemory.CancelPreparedReset(
                    &plan->engine->actionSelectionResetScratch[index]);
                for (std::uint32_t prior = index; prior-- > 0;) {
                    (void)plan->engine->selectionMemory.CancelPreparedReset(
                        &plan->engine->actionSelectionResetScratch[prior]);
                }
                plan->result = VN_DEVICE_ERROR;
                return false;
            }
        }
        ++preparedCount;
    }
    const auto music = preparedCount == plan->selectionResetCount ? PrepareMusicResets(*plan) : VN_DEVICE_ERROR;
    if (music != VN_OK) {
        for (std::uint32_t index = plan->stepCount; index-- > 0;) {
            (void)plan->engine->selectionMemory.CancelPreparedReset(
                &plan->engine->actionSelectionResetScratch[index]);
        }
        plan->result = music;
        return false;
    }
    plan->result = VN_OK;
    return true;
}

void ReleaseImmediateActionSelectionResets(void* opaque,
                                           std::uint32_t count) noexcept {
    auto* plan = static_cast<ImmediateActionPlan*>(opaque);
    if (plan == nullptr || plan->engine == nullptr ||
        count != plan->selectionResetCount + plan->musicResetCount) {
        return;
    }
    plan->musicHistory.reset();
    for (std::uint32_t index = plan->stepCount; index-- > 0;) {
        (void)plan->engine->selectionMemory.CancelPreparedReset(
            &plan->engine->actionSelectionResetScratch[index]);
    }
}

void CommitImmediateActionSelectionResets(
    void* opaque, std::uint32_t count,
    harken::LogicCommitSequence sequence) noexcept {
    auto* plan = static_cast<ImmediateActionPlan*>(opaque);
    if (plan == nullptr || plan->engine == nullptr ||
        count != plan->selectionResetCount + plan->musicResetCount) {
        return;
    }
    if (plan->musicResetCount) CommitMusicHistory(*plan);
    for (std::uint32_t index = 0; index < plan->stepCount; ++index) {
        if ((plan->nativeFixedSelection || plan->nativeMusicSelection) && !plan->engine->actionSelectionResetScratch[index].Valid()) continue;
        const auto status =
            (plan->nativeFixedSelection || plan->nativeMusicSelection) ? plan->engine->selectionMemory.AcceptPreparedPendingReset(
                &plan->engine->actionSelectionResetScratch[index], sequence) :
            plan->engine->selectionMemory.CommitPreparedReset(
                &plan->engine->actionSelectionResetScratch[index],
                sequence);
        if (status != harken::SelectionMemoryStatusV1::Ok &&
            plan->engine->actionSelectionResetScratch[index].Valid()) {
            plan->engine->RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
        }
    }
    if ((plan->nativeFixedSelection || plan->nativeMusicSelection)) {
        plan->fixedSelectionCommitReady = !plan->engine->runtimeRecreateRequired &&
            (plan->queueMusicSelectionCohort ? PrepareQueueMusicSelectionCohort(*plan, false) :
            PrepareFixedInitialSelectionInputs(*plan, false) &&
            plan->engine->selectionMemory.CanCommitPendingBatches(
                plan->engine->actionFixedSelectionCommitInputs.data(), plan->preparedPlayCount) ==
                harken::SelectionMemoryStatusV1::Ok);
        if (!plan->fixedSelectionCommitReady) plan->engine->RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
    }
}

VnResult MapQueueResetStatus(harken::QueueResetStatusV1 status) noexcept {
    if (status == harken::QueueResetStatusV1::Backpressure) {
        return VN_BACKPRESSURE;
    }
    if (status == harken::QueueResetStatusV1::RuntimeRecreateRequired) {
        return VN_RUNTIME_RECREATE_REQUIRED;
    }
    return VN_DEVICE_ERROR;
}

bool IsImmediateActionQueueReset(
    const harken::EngineActionStepPlanRow& planned) noexcept {
    return !planned.deferred &&
           planned.step->opcode == harken::ActionOpcodeV1::Reset &&
           planned.container != nullptr &&
           (planned.container->mode == harken::ContainerModeV1::RandomQueue ||
            planned.container->mode ==
                harken::ContainerModeV1::SequenceQueue);
}

harken::QueueResetTargetV1 MakeImmediateActionQueueResetTarget(
    const ImmediateActionPlan& plan,
    const harken::EngineActionStepPlanRow& planned) noexcept {
    return harken::MakeQueueResetTarget(
        plan.claimedResetOrder.Valid() && plan.targetPackLease.leaseToken != 0
            ? plan.targetPackLease.compositeGeneration : plan.engine->variables.CurrentWorldGeneration(),
        *planned.container, plan.emitter);
}

bool SameImmediateActionQueueTarget(
    const harken::QueueInstanceSnapshot& queue,
    const harken::QueueResetTargetV1& target) noexcept {
    return queue.world == target.world &&
           queue.containerStableId == target.containerStableId &&
           queue.programSemanticFingerprint ==
               target.programSemanticFingerprint &&
           queue.emitterSlot == target.emitterSlot &&
           queue.emitterGeneration == target.emitterGeneration;
}

bool PreparePlaysBeforeNativeMusicReset(const ImmediateActionPlan& plan) noexcept {
    if (plan.playCount == 0 || plan.queueResetCount == 0) return false;
    auto& engine = *plan.engine;
    for (const auto& row : engine.playableServices) {
        if (row.phase == harken::EnginePlayableStartPhase::Free || !row.queueMode ||
            !row.HasFeatureArrays() || !row.QueuePayload().nativeTransitionPending) continue;
        harken::QueueInstanceSnapshot queue{};
        if (!engine.queueInstances.Capture(row.queueInstance, &queue)) continue;
        for (std::uint32_t index = 0; index < plan.stepCount; ++index) {
            const auto& step = engine.actionStepPlanScratch[index];
            if (IsImmediateActionQueueReset(step) &&
                SameImmediateActionQueueTarget(queue, MakeImmediateActionQueueResetTarget(plan, step))) return true;
        }
    }
    return false;
}

bool ReleaseImmediateActionQueueReplacement(
    harken::Engine& engine,
    harken::EngineActionQueueReplacementScratch& scratch) noexcept {
    const auto retry = [&]() noexcept {
        for (std::uint32_t slot = 0; slot < engine.actionQueueReplacementScratch.size(); ++slot) {
            if (&engine.actionQueueReplacementScratch[slot] != &scratch) continue;
            engine.originalQueueReplacementAbandonCount = std::max(
                engine.originalQueueReplacementAbandonCount, slot + 1u);
            break;
        }
        return false;
    };
    if (scratch.musicCandidate != nullptr) {
        if (scratch.conditional.Valid() && engine.queueInstances.CancelPreparedConditionalReplacement(
                &scratch.conditional) != harken::QueueResetStatusV1::Ok) return retry();
        if (!scratch.musicCandidate->Cancel()) return retry();
        scratch.musicCandidate.reset();
        scratch.oldPageReceiver = nullptr;
    }
    if (!CancelPreparedAuthoredStop(engine, scratch.inheritedStop)) return retry();
    if (!engine.CancelOriginalQueueReplacementBody(scratch)) return retry();
    if (scratch.oldContinuation != nullptr && scratch.programBank != nullptr &&
        !scratch.programBank->continuationLane.Retire(engine.mixer.BlocksRendered())) return retry();
    if (scratch.transactions.Valid()) {
        if (!engine.timelinePool.CancelPreparedTransactionBatch(&scratch.transactions)) return retry();
    }
    if (scratch.conditional.Valid()) {
        if (engine.queueInstances.CancelPreparedConditionalReplacement(
                &scratch.conditional) != harken::QueueResetStatusV1::Ok) return retry();
    }
    for (std::uint16_t index = scratch.groupSliceCount;
         index-- > 0;) {
        if (scratch.groupSlices[index].Valid()) {
            if (!engine.timelinePool.CancelPreparedScheduleGroupSliceReplacement(
                    &scratch.groupSlices[index])) return retry();
        }
    }
    scratch.groupSliceCount = 0;
    if (scratch.armGroup.Valid()) {
        if (!engine.armGroups.CancelBeforePublication(scratch.armGroup)) return retry();
        scratch.armGroup = {};
    }
    if (scratch.transition.Valid()) {
        if (!engine.transitionInstances.CancelBeforePublication(scratch.transition)) return retry();
        scratch.transition = {};
    }
    for (std::uint32_t index = scratch.sourceControlCount;
         index-- > 0;) {
        if (scratch.sourceArms[index].Valid()) {
            if (!engine.timelineArms.CancelPrepared(scratch.sourceArms[index])) return retry();
            scratch.sourceArms[index] = {};
        }
    }
    if (scratch.successorCompositeOwner.Valid()) {
        if (!engine.compositeCompletionOwners.CancelPrepared(scratch.successorCompositeOwner)) return retry();
        scratch.successorCompositeOwner = {};
    }
    for (std::uint32_t index = scratch.successorLeafCount;
         index-- > 0;) {
        if (scratch.successorStarts[index].prepared) {
            if (!CancelPreparedTimelineVoiceStart(engine, &scratch.successorStarts[index])) return retry();
        }
        if (scratch.successorLeafCount > 1 &&
            scratch.successorLeafOccurrences[index].generation != 0) {
            if (!engine.timelineOccurrences.CancelPreparedAcquire(
                    scratch.successorLeafOccurrences[index])) return retry();
            scratch.successorLeafOccurrences[index] = {};
        }
    }
    if (scratch.successorTree != nullptr) {
        for (auto& reference : scratch.successorMembers) {
            if (!reference.service.Valid()) continue;
            harken::EnginePlayableServiceRow* owner = nullptr;
            std::size_t slot = 0;
            if (!engine.ResolvePlayableMember(reference, &owner, &slot) || owner == nullptr ||
                !IsPlayableServiceDescendant(engine, *owner, *scratch.row) ||
                !engine.ReleasePlayableMember(*owner, reference.memberOffset)) return retry();
            reference = {};
        }
        if (!scratch.successorTree->playableTreeExecutor.RollbackCommitted(engine.playableInstances) ||
            !ReleaseCancelledFrontierServices(engine, *scratch.successorTree) ||
            !ResetImmediateActionPlayScratch(engine, scratch.successorTree)) return retry();
        scratch.successorTree = nullptr;
    }
    if (scratch.successorOccurrencePrepared &&
        scratch.successorOwner.kind == harken::CompletionOwnerKind::SingleQueue) {
        harken::CompletionOwnerRef owner{};
        if (engine.timelineOccurrences.CaptureCompletionOwner(scratch.successorOccurrence, &owner) &&
            harken::SameCompletionOwner(owner, scratch.successorOwner) &&
            !engine.timelineOccurrences.RollbackCompletionOwnerPinExact(
                scratch.successorOccurrence, scratch.successorOwner)) return retry();
    }
    if (scratch.successorOccurrencePrepared) {
        if (!engine.timelineOccurrences.CancelPreparedAcquire(scratch.successorOccurrence)) return retry();
        scratch.successorOccurrencePrepared = false;
    }
    if (scratch.successorDecision.Valid()) {
        if (!engine.decisions.CancelPreparedReservation(&scratch.successorDecision)) return retry();
    }
    if (scratch.decision.Valid()) {
        if (!engine.decisions.CancelPreparedReservation(&scratch.decision)) return retry();
    }
    for (auto* held : {&scratch.nativeSourceDecision, &scratch.nativeMemberDecision}) {
        const auto token = *held;
        if (!token.Valid()) continue;
        if (!engine.decisions.ReclaimCancelled(token) &&
            (!engine.decisions.Cancel(token) || !engine.decisions.ReclaimCancelled(token))) return retry();
        *held = {};
    }
    if (!CancelQueueProgramBank(engine, scratch.programBank)) return retry();
    std::destroy_at(&scratch);
    std::construct_at(&scratch);
    return true;
}

struct ImmediateActionQueueResetResolution {
    std::uint64_t expectedCurrentVersion = 0;
    harken::EffectiveQueueState next{};
    MaterializedScheduleSet materialized{};
    std::unique_ptr<std::array<PreparedScheduleLeafStart,
                               harken::kMaxKnownScheduleLeaves>>
        leaves;
    harken::PlayableRefV1 targetPlayable{};
    harken::PlayableProgramKey targetProgram{};
    const harken::ContainerProgramViewV3* container = nullptr;
    const harken::TransitionRuleViewV1* transitionRule = nullptr;
    std::uint64_t startFrame = 0;
    std::uint64_t zeroWorkCompletionFrame = 0;
    bool successorHasContinuation = false;
    bool hasZeroWorkCompletion = false;
    bool sameProgramKey = false;
};

bool PrepareNestedQueueReplacementTree(harken::Engine& engine,
    harken::EngineActionQueueReplacementScratch& scratch,
    const ImmediateActionQueueResetResolution& resolution) noexcept {
    auto& row = *scratch.row;
    const auto oldRoot = row.variableControlNestedQueueSuccessorInstance;
    if (oldRoot != 0) {
        const auto old = engine.playableInstances.Classify(oldRoot);
        if (!old.live || old.scheduleEpoch != row.variableControlNestedQueueSuccessorEpoch ||
            row.QueueFiling().queueSuccessorProgramBank == nullptr || row.QueueFiling().queueSuccessorProgramBank->supersededRoot != 0)
            return false;
    } else if (row.parentService.Valid() && !row.QueueFiling().queueSameProgramKey) return false;
    if (resolution.sameProgramKey) return true;
    const auto count = resolution.materialized.leafCount;
    const auto base = engine.playableStorage.MemberBase(row.partition.slot) +
        std::max(1u, row.scheduleLeafCount);
    if (std::max(1u, row.scheduleLeafCount) + count > engine.playableStorage.memberStride) return false;
    if (row.parentService.Valid() &&
        !engine.PrepareMemberRelationBacking(count, &scratch.successorRelationBacking)) return false;
    try {
        if (count != 0 && !engine.AllowNativeBackingAllocation()) return false;
        scratch.successorMembers.resize(count);
    } catch (const std::bad_alloc&) { harken::detail::RecordCurrentLogicAllocFailure(harken::detail::LogicAllocSite::EngineStorage); return false; }
    scratch.successorTree = AcquireFrontierAttempt(engine);
    if (scratch.successorTree == nullptr) return false;
    auto& tree = scratch.successorTree->playableTreeExecutor;
    const auto kind = resolution.targetPlayable.kind == harken::PlayableKindV1::Sound ? harken::PlayableKind::Sound :
        resolution.targetPlayable.kind == harken::PlayableKindV1::Track ? harken::PlayableKind::Track :
        resolution.targetPlayable.kind == harken::PlayableKindV1::Segment ? harken::PlayableKind::Segment :
        harken::PlayableKind::Container;
    if (!tree.PrepareInstance(engine.playableInstances, kind, row.ownerInstance)) return false;
    const auto root = tree.PreparedInstanceHandle(0);
    harken::PlayableWorldViewV1 world{};
    const harken::ContainerProgramViewV3* program = nullptr;
    if (ResolveQueueProgram(engine, row, &world, &program) != QueueProgramResolveStatus::Ok) return false;
    const auto content = [&](const harken::PlayableRefV1& leaf) {
        return !row.queueWorldUsesCurrentAuthority && row.Invocation().packLease.leaseToken != 0
            ? MonitorContentFor(row.Invocation().packPlaybackView, leaf) : MonitorContentFor(world, leaf);
    };
    ObservePreparedContent(engine, tree, root, content(resolution.targetPlayable));
    auto leafParent = root;
    auto leafParentEpoch = tree.PreparedInstanceEpoch(0);
    auto terminal = resolution.targetPlayable;
    const bool pathPrepared = !row.queueWorldUsesCurrentAuthority && row.Invocation().packLease.leaseToken != 0
        ? PrepareScheduledQueueChildPath(engine, *scratch.successorTree, row, row.Invocation().packPlaybackView,
            resolution.next.currentChildOrdinal, terminal, leafParent, leafParentEpoch)
        : PrepareScheduledQueueChildPath(engine, *scratch.successorTree, row, world,
            resolution.next.currentChildOrdinal, terminal, leafParent, leafParentEpoch);
    if (!pathPrepared) return false;
    auto& resource = ScheduledQueueResource(engine, *scratch.successorTree, row);
    for (std::uint32_t index = 0; index < count; ++index) {
        auto leaf = leafParent;
        auto epoch = leafParentEpoch;
        if (terminal.kind != harken::PlayableKindV1::Sound) {
            if (!tree.PrepareInstance(engine.playableInstances, harken::PlayableKind::Sound, leafParent)) return false;
            const auto instanceIndex = tree.InstanceReservationCount() - 1u;
            leaf = tree.PreparedInstanceHandle(instanceIndex);
            epoch = tree.PreparedInstanceEpoch(instanceIndex);
        }
        ObservePreparedContent(engine, tree, leaf, content((*resolution.leaves)[index].leaf));
        if (!row.parentService.Valid()) {
            scratch.successorMembers[index].leaf = leaf;
            scratch.successorMembers[index].leafEpoch = epoch;
            continue;
        }
        std::size_t slot = 0;
        if (!PreparePlayableMemberStorage(engine, resource, base + index, leaf, epoch, &slot,
                &scratch.successorMembers[index], true)) return false;
        scratch.successorMembers[index].authoredChildOrdinal = resolution.next.currentChildOrdinal;
    }
    return tree.Validate();
}

bool ReplaceNestedQueueSuccessorIdentity(harken::Engine& engine,
    harken::EngineActionQueueReplacementScratch& scratch) noexcept {
    auto& row = *scratch.row;
    if (!row.parentService.Valid()) {
        auto* bank = row.QueueFiling().queueSuccessorProgramBank;
        const auto* member = engine.FindQueueProgramMember(bank, row.QueueFiling().queueSuccessorPrograms.first);
        auto root = member != nullptr ? member->completion.leafInstance : bank != nullptr ? bank->logicalChild : 0;
        auto view = engine.playableInstances.Classify(root);
        while (view.live && view.parent != 0 && view.parent != row.ownerInstance) {
            root = view.parent;
            view = engine.playableInstances.Classify(root);
        }
        if (view.live && view.parent == row.ownerInstance) {
            if (bank->supersededRoot != 0) return false;
            bank->supersededRoot = root;
            bank->supersededEpoch = view.scheduleEpoch;
            (void)RetirePlayableInstanceTree(engine, root, harken::PlayableTerminalKind::ReplacementReset);
        }
        return true;
    }
    const auto base = engine.playableStorage.MemberBase(row.partition.slot) +
        std::max(1u, row.scheduleLeafCount);
    const auto oldRoot = row.variableControlNestedQueueSuccessorInstance;
    if (oldRoot != 0) {
        auto* old = row.QueueFiling().queueSuccessorProgramBank;
        if (old == nullptr || old->supersededRoot != 0) return false;
        old->supersededRoot = oldRoot;
        old->supersededEpoch = row.variableControlNestedQueueSuccessorEpoch;
        for (std::uint32_t index = 0; index < row.QueueFiling().queueSuccessorPrograms.count; ++index) {
            auto* member = engine.FindQueueProgramMember(old, row.QueueFiling().queueSuccessorPrograms.first + index);
            if (member == nullptr || !member->primaryOwned ||
                engine.FindLogicalPlayableMember(base + index) != member) return false;
            member->retirePrimary = true;
            engine.ClearPlayableMemberReferences(base + index, 1);
        }
        for (auto& service : engine.playableServices) {
            if (service.ownerInstance != oldRoot || service.ownerEpoch != row.variableControlNestedQueueSuccessorEpoch ||
                engine.ResolvePlayableService(service.parentService) != &row) continue;
            service.controlLifecycle = harken::PlayableControlLifecycle::Cancelling;
            service.controlReason = harken::PlayableControlReason::ContentRevision;
            service.phase = harken::EnginePlayableStartPhase::Cancelling;
            service.pendingFutureCount = 0;
        }
        if (!HasOrdinaryRetirementOwner(engine, oldRoot, row.variableControlNestedQueueSuccessorEpoch))
            (void)RetirePlayableInstanceTree(engine, oldRoot, harken::PlayableTerminalKind::ReplacementReset);
    }
    row.variableControlNestedQueueSuccessorInstance = 0;
    row.variableControlNestedQueueSuccessorEpoch = 0;
    row.variableControlNestedQueueSuccessorOrdinal = 0;
    if (scratch.successorTree != nullptr) {
        auto& tree = scratch.successorTree->playableTreeExecutor;
        if (!tree.Committed()) return false;
        const auto relationUse = scratch.successorRelationBacking.Use();
        for (std::uint32_t index = 0; index < scratch.successorMembers.size(); ++index)
            if (!engine.SetPlayableMemberReference(base + index, scratch.successorMembers[index])) return false;
        row.variableControlNestedQueueSuccessorInstance = tree.PreparedInstanceHandle(0);
        row.variableControlNestedQueueSuccessorEpoch = tree.PreparedInstanceEpoch(0);
        row.variableControlNestedQueueSuccessorOrdinal = scratch.next.currentChildOrdinal;
    } else if (scratch.sameProgramKey) {
        row.QueueFiling().queueSuccessorProgramBank = nullptr;
        row.QueueFiling().queueSuccessorPrograms = {};
    }
    return true;
}

bool ResolveImmediateActionQueueReset(
    harken::Engine& engine, harken::EnginePlayableServiceRow& row,
    ImmediateActionQueueResetResolution* out, PreparedQueueProjection& projection) noexcept {
    if (out == nullptr) {
        return false;
    }
    out->leaves = AllocatePreparedScheduleLeaves(engine);
    if (!out->leaves) return false;
    auto& leaves = *out->leaves;
    harken::PlayableWorldViewV1 world{};
    const harken::ContainerProgramViewV3* program = nullptr;
    if (ResolveQueueProgram(engine, row, &world, &program) !=
            QueueProgramResolveStatus::Ok ||
        program == nullptr) {
        return false;
    }
    const bool packAuthority = !row.queueWorldUsesCurrentAuthority &&
        row.Invocation().packLease.leaseToken != 0;
    if (packAuthority) {
        if (engine.packComposition.ValidateLease(row.Invocation().packLease) != VN_OK ||
            row.Invocation().packLease.compositeGeneration == 0) {
            return false;
        }
    } else if (row.queueWorldUsesCurrentAuthority &&
               world.generation != row.Invocation().worldGeneration) {
        return false;
    }
    harken::QueueInstanceSnapshot queueSnapshot{};
    if (!engine.queueInstances.Capture(row.queueInstance, &queueSnapshot) ||
        queueSnapshot.world != row.Invocation().worldGeneration ||
        queueSnapshot.containerStableId != row.QueuePayload().queueContainerStableId ||
        queueSnapshot.programSemanticFingerprint !=
            row.QueuePayload().queueProgramSemanticFingerprint) {
        return false;
    }
    const harken::PlayableExecutionAuthority authority = packAuthority
        ? harken::PlayableExecutionAuthority::Pack(row.Invocation().packPlaybackView)
        : row.queueWorldUsesCurrentAuthority
            ? harken::PlayableExecutionAuthority::Current(world)
            : harken::PlayableExecutionAuthority::Frozen(row.QueueWorld());
    harken::EffectiveQueueState current{};
    harken::EffectiveQueueState next{};
    if (!engine.queueInstances.ResolveResetSelection(
            row.queueInstance, &current, &next)) {
        return false;
    }
    out->expectedCurrentVersion = current.version;
    if (!projection.Resolve(world, packAuthority ? &row.Invocation().packPlaybackView : nullptr,
            packAuthority ? row.Invocation().packLease.compositeGeneration : world.generation,
            row, *program, row.QueueRandomSeed(), current, &next)) return false;
    harken::EffectiveQueueState resetInitial{};
    harken::EffectiveQueueState afterNext{};
    harken::QueueSequenceStepStatus afterNextStatus =
        harken::QueueSequenceStepStatus::Invalid;
    const harken::ContainerChildProgramViewV2* selectedChild = nullptr;
    if (!ResolveSharedQueueFrontier(
            engine, *program, row.QueueRandomSeed(),
            program->mode == harken::ContainerModeV1::RandomQueue, &next,
            &resetInitial, &afterNext, &selectedChild, &afterNextStatus) ||
        selectedChild == nullptr ||
        !ResolveSharedContainerChild(
            authority, *program, next.currentChildOrdinal, &selectedChild)) {
        return false;
    }
    const auto materializeStatus = [&]() noexcept {
        if (packAuthority) {
            return MaterializeContainerChildSchedule(
                row.Invocation().packPlaybackView, *program, next.currentChildOrdinal,
                engine.config.mixRate.SampleRate(),
                harken::kMaxKnownScheduleLeaves,
                harken::kSelectionPathNodeCapacity, &out->materialized);
        }
        const auto& resolvedWorld = row.queueWorldUsesCurrentAuthority
            ? world : row.QueueWorld();
        return MaterializeContainerChildSchedule(
            resolvedWorld, *program, next.currentChildOrdinal,
            engine.config.mixRate.SampleRate(), &out->materialized);
    }();
    if ((materializeStatus != ScheduleMaterializeStatus::Ok &&
         materializeStatus != ScheduleMaterializeStatus::ZeroWork) ||
        (out->materialized.leafCount == 0 &&
         !out->materialized.hasZeroWorkCompletion)) {
        return false;
    }
    if (!PrefixNestedQueueSchedule(row, out->materialized)) return false;
    if (!ResolveZeroWorkCompletionFrame(
            out->materialized, row.QueuePayload().queueCompletionFrame,
            &out->zeroWorkCompletionFrame)) {
        return false;
    }
    out->hasZeroWorkCompletion = out->materialized.hasZeroWorkCompletion;
    const auto selectedKind = selectedChild->playable.kind;
    const auto timingHintKind = selectedChild->timingHint.kind;
    if (selectedKind == harken::PlayableKindV1::Track ||
        selectedKind == harken::PlayableKindV1::Segment) {
        if (timingHintKind !=
            harken::ChildTimingHintKindV2::ScheduleReference) {
            return false;
        }
        std::uint64_t scheduleFingerprint = 0;
        const bool fingerprintResolved = packAuthority
            ? ResolveScheduleFingerprint(
                  row.Invocation().packPlaybackView, selectedChild->playable,
                  &scheduleFingerprint)
            : ResolveScheduleFingerprint(
                  row.queueWorldUsesCurrentAuthority ? world : row.QueueWorld(),
                  selectedChild->playable, &scheduleFingerprint);
        if (!fingerprintResolved ||
            !SameScheduleKey(selectedChild->timingHint.payload.schedule,
                             selectedChild->playable,
                             scheduleFingerprint)) {
            return false;
        }
    } else if (selectedKind == harken::PlayableKindV1::Sound) {
        if (timingHintKind != harken::ChildTimingHintKindV2::InlineSound &&
            timingHintKind != harken::ChildTimingHintKindV2::Unknown) {
            return false;
        }
    } else if (selectedKind == harken::PlayableKindV1::Container) {
        if (timingHintKind != harken::ChildTimingHintKindV2::Unknown) {
            return false;
        }
    } else {
        return false;
    }
    for (std::uint32_t index = 0;
         index < out->materialized.leafCount; ++index) {
        const auto leafStatus = packAuthority
            ? BuildScheduleLeafStart(
                  engine, row.Invocation().packPlaybackView, row.root,
                  out->materialized.leaves[index], row.Invocation().packLease,
                  &leaves[index])
            : BuildScheduleLeafStart(
                  engine,
                  row.queueWorldUsesCurrentAuthority ? world : row.QueueWorld(),
                  row.root, out->materialized.leaves[index],
                  &leaves[index]);
        if (leafStatus != harken::PlayableStartStatus::Accepted) {
            return false;
        }
        leaves[index].voice.target.programSemanticFingerprint =
            program->programSemanticFingerprint;
        leaves[index].voice.target.subjectId =
            leaves[index].leaf.stableId;
        leaves[index].voice.target.occurrenceOrdinal =
            leaves[index].occurrenceOrdinal;
        if (leaves[index].startOffsetFrames >
            UINT64_MAX - row.QueuePayload().queueCompletionFrame) {
            return false;
        }
    }
    out->targetPlayable = selectedChild->playable;
    if (out->materialized.leafCount != 0) {
        const PreparedScheduleLeafStart& first = leaves[0];
        out->targetProgram.kind = harken::PlayableKindV1::Sound;
        out->targetProgram.stableId = first.leaf.stableId;
        out->targetProgram.world = packAuthority
            ? row.Invocation().packLease.compositeGeneration
            : (row.queueWorldUsesCurrentAuthority ? world : row.QueueWorld())
                  .generation;
        out->targetProgram.runtimeSemanticFingerprint =
            first.leaf.expectedProgramSemanticFingerprint;
        out->startFrame =
            row.QueuePayload().queueCompletionFrame + first.startOffsetFrames;
    } else {
        out->targetProgram = {};
        out->startFrame = row.QueuePayload().queueCompletionFrame;
    }
    out->next = next;
    out->container = program;
    if (program->transitionProgramIndex != UINT32_MAX) {
        const harken::ContainerChildProgramViewV2* currentChild = nullptr;
        if (!ResolveSharedContainerChild(
                authority, *program, projection.Previous().currentChildOrdinal,
                &currentChild)) {
            return false;
        }
        out->transitionRule = packAuthority
            ? ResolveBasicTransitionRule(row.Invocation().packPlaybackView, *program,
                currentChild->playable, selectedChild->playable)
            : ResolveBasicTransitionRule(row.queueWorldUsesCurrentAuthority ? world : row.QueueWorld(),
                *program, currentChild->playable, selectedChild->playable);
        if (out->transitionRule == nullptr) return false;
    }
    out->successorHasContinuation =
        afterNextStatus == harken::QueueSequenceStepStatus::Successor;
    out->sameProgramKey =
        CanContinueSameProgramQueueSource(out->materialized) &&
        harken::IsBoundKnownCompletionPredicate(row.QueuePayload().queueCurrentCompletion) &&
        harken::SamePlayableProgramKey(
            row.QueuePayload().queueCurrentCompletion.program, out->targetProgram) &&
        !harken::QueueSuccessorRestartsCycle(current, next);
    return true;
}

bool PrepareImmediateActionNativeMusicReplacement(ImmediateActionPlan& plan,
    harken::EnginePlayableServiceRow& row, harken::EngineActionQueueReplacementScratch& scratch,
    std::uint32_t executionOrdinal, const harken::MonitorControlCause& cause) noexcept {
    auto& engine = *plan.engine;
    auto& filing = row.QueueFiling();
    // A published parent already depends on the selected nested exit.
    if (HasAcceptedQueueAncestor(engine, row)) return false;
    if (!row.QueuePayload().nativeTransitionPending || row.QueuePayload().nativeTransitionApplied ||
        row.scheduleTerminalChild == nullptr || !filing.queueConditional.Valid() ||
        !filing.queueDecision.Valid() || !filing.queueTransition.Valid()) return false;
    if (plan.materializingDeferred && !plan.claimedResetOrder.Valid() &&
        !engine.actionFirings.IsPreparedChildActive(plan.deferredChildIdentity)) return false;
    harken::TransitionInstanceSnapshot transition{};
    if (!engine.transitionInstances.Capture(filing.queueTransition, &transition) ||
        transition.state != harken::TransitionAudibleGateState::Replaceable) return false;
    harken::EngineSourceExit* oldExit = nullptr;
    for (auto& exit : row.scheduleTerminalChild->sourceExits)
        if (exit->queueReceiver.MatchesConditional(engine.queueInstances, row.queueInstance,
                filing.queueConditional, filing.queueDecision)) {
            if (oldExit != nullptr) return false;
            oldExit = exit.get();
        }
    if (oldExit == nullptr || oldExit->control.fadeStartFrame < scratch.resetExecuteFrame) return false;
    const std::uint16_t slices = oldExit->control.fadeStartFrame < oldExit->control.stopFrame ? 2u : 1u;
    harken::DecisionCommittedSnapshot decision{};
    if (engine.decisions.CaptureCommitted(filing.queueDecision, &decision)) {
        if (decision.audioState != harken::AudioGroupState::Pending || decision.consumedSlices != 0 ||
            decision.sliceCount != slices || decision.authoredStopInvalidated) return false;
    } else if (!engine.decisions.IsOpen(filing.queueDecision)) return false;
    if (!oldExit->queueReceiver.PrepareLocalReplacementCheck(slices, engine.mixer.BlocksRendered())) return false;
    if (!plan.materializingDeferred && !plan.originalSingleIssue.Valid() && engine.logicCommits.PrepareIssue(&plan.originalSingleIssue) !=
        harken::LogicCommitCoordinator::IssueStatus::Issued) return false;
    harken::PlayableWorldViewV1 world{};
    const harken::ContainerProgramViewV3* program = nullptr;
    auto* source = engine.ResolvePlayableService(row.scheduleTerminalChild->service);
    if (source == nullptr || ResolveQueueProgram(engine, row, &world, &program) != QueueProgramResolveStatus::Ok ||
        program == nullptr) return false;
    try { scratch.musicCandidate.reset(new harken::EngineNativeQueueMusicCandidate(engine)); }
    catch (const std::bad_alloc&) { harken::detail::RecordCurrentLogicAllocFailure(harken::detail::LogicAllocSite::EngineStorage); return false; }
    auto& candidate = *scratch.musicCandidate;
    candidate.effectiveResetFrame = scratch.resetExecuteFrame;
    if (plan.claimedResetOrder.Valid()) candidate.native.borrowedReset = plan.claimedResetOrder;
    else if (plan.materializingDeferred) {
        candidate.native.borrowedChild = &plan.deferredChildIdentity;
        candidate.native.deferredParent = plan.deferredParentFiring;
    } else candidate.native.borrowedIssue = &plan.originalSingleIssue;
    candidate.native.selectionEventCursor = &plan.queueMusicSelectionCursor;
    candidate.native.readExecutionOrdinal = executionOrdinal;
    scratch.row = &row;
    scratch.resetCause = cause;
    scratch.oldPageReceiver = &oldExit->queueReceiver;
    if (!PrepareNativeQueueMusicCandidate(engine, row, *program, world, *source, candidate, true) ||
        engine.queueInstances.PreparePageConditionalReplacement(row.queueInstance, filing.queueConditional,
            filing.queueDecision, candidate.request, &scratch.conditional, *scratch.oldPageReceiver,
            &candidate.exit->queueChain.original) !=
                harken::QueueResetStatusV1::Ok) {
        (void)ReleaseImmediateActionQueueReplacement(engine, scratch);
        return false;
    }
    auto* incoming = oldExit;
    auto version = row.QueueNextState().version;
    auto occurrence = filing.queueSuccessorOccurrence;
    try {
        while (incoming != nullptr) {
            harken::EngineScheduleAggregateChild* child = nullptr;
            if (row.scheduleVariableChildren != nullptr) for (auto& record : *row.scheduleVariableChildren) {
                if (record.queueSelectionVersion != version || record.queueRetiringOccurrence.generation != 0) continue;
                if (child != nullptr) { (void)ReleaseImmediateActionQueueReplacement(engine, scratch); return false; }
                child = &record;
            }
            auto* target = child == nullptr ? nullptr : engine.ResolvePlayableService(child->service);
            if (target == nullptr || target->rootInstance != target->ownerInstance ||
                !harken::Engine::SameSelectionServiceReference(target->parentService, PlayableServiceReference(row)) ||
                target->invocation != row.invocation || target->invocationGeneration != row.invocationGeneration ||
                candidate.oldTargets.size() >= engine.playableInstances.Capacity()) {
                (void)ReleaseImmediateActionQueueReplacement(engine, scratch); return false;
            }
            candidate.oldTargets.emplace_back();
            auto& captured = candidate.oldTargets.back();
            captured.service = child->service;
            captured.version = version;
            captured.occurrence = occurrence;
            captured.incoming = incoming;
            if (harken::BeginPlayableCancellation(engine, target->rootInstance, 0,
                    harken::PlayableCancellationIntent::Stop, true, nullptr, false, nullptr, false, true, cause,
                    &captured.stop) != harken::PlayableControlStatus::Ok || !captured.stop.ready) {
                (void)ReleaseImmediateActionQueueReplacement(engine, scratch); return false;
            }
            incoming = nullptr;
            for (auto& exit : child->sourceExits) {
                if (exit->queueFollowingFiling == nullptr) continue;
                if (incoming != nullptr) { (void)ReleaseImmediateActionQueueReplacement(engine, scratch); return false; }
                incoming = exit.get();
            }
            if (incoming != nullptr) {
                version = incoming->queueChain.next.version;
                occurrence = incoming->queueFollowingFiling->queueSuccessorOccurrence;
            }
        }
    } catch (const std::bad_alloc&) { harken::detail::RecordCurrentLogicAllocFailure(harken::detail::LogicAllocSite::EngineStorage);
        (void)ReleaseImmediateActionQueueReplacement(engine, scratch); return false;
    }
    scratch.prepared = true;
    return true;
}

bool CommitImmediateActionNativeMusicReplacement(harken::Engine& engine,
    harken::EngineActionQueueReplacementScratch& scratch, harken::LogicCommitSequence sequence) noexcept {
    auto& row = *scratch.row;
    auto& filing = row.QueueFiling();
    auto& candidate = *scratch.musicCandidate;
    if (!candidate.privatelyCommitted || candidate.sequence != sequence ||
        filing.queueDecision.slot >= engine.decisionRetirements.size()) return false;
    auto& retired = engine.decisionRetirements[filing.queueDecision.slot];
    if (retired.decision.Valid() || !engine.originalQueueReplacementBatch->CommitPage(scratch.conditional, sequence)) return false;
    if (!PrepareNativeQueueMusicPublication(candidate, {candidate.next.version})) return false;
    const auto oldDecision = filing.queueDecision;
    harken::DecisionCommittedSnapshot committedDecision{};
    const bool decisionCommitted = engine.decisions.CaptureCommitted(oldDecision, &committedDecision);
    const bool stopped = decisionCommitted
        ? engine.decisions.Invalidate(oldDecision) == harken::DecisionInvalidationDisposition::NewlyInvalidated
        : engine.decisions.IsOpen(oldDecision);
    if (!stopped || !engine.armGroups.BeginRetire(filing.queueArmGroup)) return false;
    retired.decision = oldDecision;
    retired.cancelled = !decisionCommitted;
    retired.group = filing.queueArmGroup;
    retired.transition = filing.queueTransition;
    retired.rootInstance = row.rootInstance;
    retired.rootScheduleEpoch = engine.playableInstances.Classify(row.rootInstance).scheduleEpoch;
    retired.phase = harken::EngineDecisionOwnershipPhase::ActiveArrival;
    for (auto& captured : candidate.oldTargets) {
        auto* child = FindNativeQueueMusicChild(row, captured.service);
        if (child == nullptr || child->queueSelectionVersion != captured.version ||
            child->queueRetiringOccurrence.generation != 0) return false;
        if (captured.incoming->queueFollowingFiling != nullptr) {
            auto& owned = captured.incoming->queueFollowingFiling->queueSuccessorOccurrence;
            if (owned.slot != captured.occurrence.slot || owned.generation != captured.occurrence.generation) return false;
            owned = {};
        }
        child->queueRetiringOccurrence = captured.occurrence;
        if (harken::BeginPlayableCancellation(engine, captured.stop.root, 0,
                harken::PlayableCancellationIntent::Stop, false, nullptr, true, nullptr, false, false,
                scratch.resetCause, &captured.stop) != harken::PlayableControlStatus::Ok) return false;
    }
    engine.queueInstances.RecordMonitorResetSelection(row.queueInstance,
        {scratch.resetExecuteFrame, sequence, scratch.resetExecutionOrdinal}, scratch.resetCause);
    scratch.prepared = false;
    return true;
}

// Keep replacement-only workspace off the common reservation callback's stack.
#if defined(_MSC_VER)
__declspec(noinline)
#elif defined(__GNUC__) || defined(__clang__)
__attribute__((noinline))
#endif
bool PrepareImmediateActionQueueReplacement(
    ImmediateActionPlan& plan, harken::EnginePlayableServiceRow& row,
    harken::EngineActionQueueReplacementScratch& scratch,
    const harken::QueueInstanceTable::PreparedCatalogResetScope* nativeScope,
    const harken::PreparedQueueReplacementOrder* nativeOrder,
    std::uint32_t executionOrdinal,
    const harken::MonitorControlCause& cause) noexcept {
    harken::Engine& engine = *plan.engine;
    if (row.QueuePayload().nativeTransitionPending)
        return PrepareImmediateActionNativeMusicReplacement(plan, row, scratch, executionOrdinal, cause);
    if (!row.queueContinuationPrepared ||
        !row.QueueFiling().queueDecision.Valid() || !row.QueueFiling().queueConditional.Valid() ||
        row.queueArrivalDecision.Valid() ||
        row.QueueFiling().queueSourceControlArmCount >
            row.QueueFiling().queueTransitionGroupArmCount ||
        engine.config.blockFrames == 0) {
        return false;
    }
    if (row.QueueFiling().queueTransition.Valid()) {
        harken::TransitionInstanceSnapshot transition{};
        if (!engine.transitionInstances.Capture(
                row.QueueFiling().queueTransition, &transition) ||
            transition.state !=
                harken::TransitionAudibleGateState::Replaceable) {
            return false;
        }
    }
    ImmediateActionQueueResetResolution resolution{};
    PreparedQueueProjection projection(engine);
    if (!ResolveImmediateActionQueueReset(engine, row, &resolution, projection)) {
        return false;
    }
    // An accepted outer handoff already owns a specific exit frame. A
    // different inner selection would extend or truncate that source.
    if (resolution.next.currentChildOrdinal != row.QueueNextState().currentChildOrdinal) {
        for (auto parent = row.parentService; parent.Valid();) {
            const auto* ancestor = engine.ResolvePlayableService(parent);
            if (ancestor == nullptr) return false;
            if (ancestor->queueMode && (ancestor->frontierAcceptedSignal.Valid() || !ancestor->QueuePayload().stagedSignals.empty() ||
                (ancestor->QueuePayload().nativeTransitionPending &&
                    !ancestor->QueuePayload().nativeTransitionApplied))) return false;
            parent = ancestor->parentService;
        }
    }
    auto* continuation = row.QueueFiling().queueSuccessorProgramBank != nullptr &&
        row.QueueFiling().queueSuccessorProgramBank->continuationLane.Active()
        ? &row.QueueFiling().queueSuccessorProgramBank->continuationLane : nullptr;
    if (continuation != nullptr && !continuation->Replaceable()) return false;
    // Bank admission is common to native and Page futures. In particular a
    // deferred Reset must settle real exhaustion instead of retrying forever
    // behind the placement-specific checks below.
    struct PreparedBank {
        harken::Engine& engine;
        harken::EngineQueueProgramBank* value = nullptr;
        ~PreparedBank() {
            if (!CancelQueueProgramBank(engine, value))
                engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
        }
    } bank{engine};
    if (!resolution.sameProgramKey || continuation != nullptr) {
        bank.value = ReserveQueueProgramBank(engine);
        if (bank.value == nullptr) {
            plan.queueProgramCapacityRefused = true;
            plan.result = VN_BACKPRESSURE;
            return false;
        }
    }
    const bool native = !row.QueuePayload().queuePreparedPages.Valid();
    // A replacement source needs an input cut before its native entry.
    if (native && row.QueuePayload().queueCompletionFrame / engine.config.blockFrames <=
        engine.mixer.BlocksRendered()) return false;
    if (native && (nativeScope == nullptr || nativeOrder == nullptr ||
            !nativeScope->Valid() || !nativeOrder->Valid() ||
            engine.OriginalQueueConditionalForService(row) == nullptr ||
            resolution.transitionRule != nullptr ||
            (!resolution.sameProgramKey && (resolution.materialized.leafCount != 1 ||
                !resolution.successorHasContinuation)))) return false;
    std::array<std::uint64_t, 2> sliceFrames{
        row.QueuePayload().queueCompletionFrame, 0};
    std::uint16_t sliceCount = 1;
    if (!native && row.QueueFiling().queueTransition.Valid()) {
        if (row.QueueFiling().queueSourceControlArmCount != 0) {
            const std::uint64_t sourceFrame =
                row.QueueFiling().queueSourceSchedule.entryAnchorFrame;
            if (sourceFrame > row.QueuePayload().queueCompletionFrame) {
                return false;
            }
            if (sourceFrame < row.QueuePayload().queueCompletionFrame) {
                sliceFrames[0] = sourceFrame;
                sliceFrames[1] = row.QueuePayload().queueCompletionFrame;
                sliceCount = 2;
            }
        } else {
            std::uint64_t targetStartFrame = row.QueuePayload().queueCompletionFrame;
            if (row.QueueFiling().queueSuccessorScheduleLeafCount > 1) {
                targetStartFrame = UINT64_MAX;
                for (std::uint32_t index = 0; index < row.QueueFiling().queueSuccessorScheduleLeafCount; ++index) {
                    const auto* member = engine.FindQueueSuccessorMember(row, index);
                    if (member == nullptr) return false;
                    targetStartFrame = std::min(targetStartFrame, member->startFrame);
                }
            } else if (row.QueueFiling().queueSuccessorArm.Valid()) {
                targetStartFrame = row.QueueFiling().queueSuccessorProgramPlane == 0
                    ? row.schedule.entryAnchorFrame
                    : row.QueueFiling().queueSuccessorSchedule.entryAnchorFrame;
            }
            if (targetStartFrame < row.QueuePayload().queueCompletionFrame) {
                return false;
            }
            if (targetStartFrame > row.QueuePayload().queueCompletionFrame) {
                sliceFrames[1] = targetStartFrame;
                sliceCount = 2;
            }
        }
    }
    harken::DecisionCommittedSnapshot oldDecision{};
    const bool oldCommitted = engine.decisions.CaptureCommitted(
        row.QueueFiling().queueDecision, &oldDecision);
    if (!native && ((oldCommitted &&
         (oldDecision.audioState != harken::AudioGroupState::Pending ||
          oldDecision.sliceCount != sliceCount ||
          oldDecision.consumedSlices != 0)) ||
        (!oldCommitted && !engine.decisions.IsOpen(row.QueueFiling().queueDecision)))) {
        return false;
    }
    std::array<harken::ScheduleGroupSliceIdentity, 2> oldSlices{};
    for (std::uint16_t sliceIndex = 0;
         !native && sliceIndex < sliceCount; ++sliceIndex) {
        if (continuation != nullptr) oldSlices[sliceIndex] = continuation->GroupIdentity(sliceIndex);
        else {
        std::uint32_t page = 0;
        if (!engine.timelinePool.PageForFrame(
                sliceFrames[sliceIndex], &page)) {
            return false;
        }
        const harken::HorizonPageHeader* header =
            engine.timelinePool.Page(page);
        if (header == nullptr || header->pageGeneration == 0) {
            return false;
        }
        oldSlices[sliceIndex] = {
            sliceFrames[sliceIndex] / engine.config.blockFrames,
            header->pageGeneration, row.QueueFiling().queueDecision, sliceIndex};
        }
        harken::SchedulePageGroupView oldGroup{};
        if (!engine.timelinePool.ResolveScheduleGroupSliceProducer(
                oldSlices[sliceIndex], &oldGroup) ||
            oldGroup.lease == nullptr ||
            oldGroup.lease->Capture().state !=
                harken::AudioSliceState::Ready ||
            oldGroup.sourceControlCount !=
                row.QueueFiling().queueSourceControlArmCount ||
            oldGroup.memberCount !=
                row.QueueFiling().queueTransitionGroupArmCount ||
            (oldGroup.memberCount != 0 && oldGroup.members == nullptr)) {
            return false;
        }
        for (std::uint32_t memberIndex = 0;
             memberIndex < oldGroup.memberCount; ++memberIndex) {
            const harken::TimelineArmToken expected =
                row.QueueFiling().queueTransitionGroupArms[memberIndex];
            const harken::TimelineArmToken captured =
                oldGroup.members[memberIndex];
            harken::TimelineArmObservation observation{};
            if (captured.slot != expected.slot ||
                captured.generation != expected.generation ||
                !engine.timelineArms.Observe(captured, &observation) ||
                (observation.state != harken::ArmState::PendingApply &&
                 observation.state != harken::ArmState::Armed &&
                 observation.state != harken::ArmState::Published)) {
                return false;
            }
        }
    }
    const harken::PlayableInstanceView instance =
        engine.playableInstances.Classify(row.rootInstance);
    if (!instance.live) {
        return false;
    }
    harken::DecisionReserveRequest decisionRequest{};
    decisionRequest.world = row.Invocation().worldGeneration;
    decisionRequest.transport = engine.timelinePool.Epoch();
    decisionRequest.expectedContinuationGeneration =
        instance.scheduleEpoch;
    decisionRequest.sliceCount = sliceCount;
    if (!(native ? engine.PrepareOriginalQueueDecisionReservation(decisionRequest, &scratch.decision)
                 : engine.decisions.PrepareReservation(decisionRequest, &scratch.decision))) {
        return false;
    }
    scratch.resetCause = cause;
    scratch.row = &row;
    scratch.oldContinuation = continuation;
    scratch.next = resolution.next;
    scratch.successorHasContinuation =
        resolution.successorHasContinuation;
    scratch.terminalSound = !resolution.successorHasContinuation && resolution.transitionRule == nullptr &&
        resolution.targetPlayable.kind == harken::PlayableKindV1::Sound;
    scratch.successorHasZeroWorkCompletion =
        resolution.hasZeroWorkCompletion;
    scratch.successorZeroWorkCompletionFrame =
        resolution.zeroWorkCompletionFrame;
    scratch.sameProgramKey = resolution.sameProgramKey;
    scratch.oldDecisionCommitted = oldCommitted;
    scratch.programBank = std::exchange(bank.value, nullptr);
    if (!PrepareNestedQueueReplacementTree(engine, scratch, resolution)) {
        plan.result = VN_BACKPRESSURE;
        (void)ReleaseImmediateActionQueueReplacement(engine, scratch);
        return false;
    }
    if (!row.parentService.Valid() && scratch.successorTree != nullptr &&
        resolution.materialized.leafCount == 0 && resolution.hasZeroWorkCompletion &&
        (resolution.targetPlayable.kind == harken::PlayableKindV1::Track ||
         resolution.targetPlayable.kind == harken::PlayableKindV1::Segment))
        scratch.programBank->logicalChild = scratch.successorTree->playableTreeExecutor.PreparedInstanceHandle(0);
    const harken::DecisionToken replacementDecision =
        scratch.decision.Token();
    if (native && !engine.BeginOriginalQueueReplacement(scratch, row, *nativeOrder)) {
        (void)ReleaseImmediateActionQueueReplacement(engine, scratch);
        return false;
    }
    if (resolution.successorHasContinuation &&
        !(native ? engine.PrepareOriginalQueueDecisionReservation(decisionRequest, &scratch.successorDecision)
                 : engine.decisions.PrepareReservation(decisionRequest, &scratch.successorDecision))) {
        (void)ReleaseImmediateActionQueueReplacement(engine, scratch);
        return false;
    }
    if (resolution.sameProgramKey) {
        if ((!native && !PrepareInheritedAuthoredStopDecision(engine, row.rootInstance,
                resolution.startFrame, replacementDecision, scratch.inheritedStop)) ||
            !engine.armGroups.Reserve(replacementDecision, nullptr, 0,
                                      &scratch.armGroup)) {
            (void)ReleaseImmediateActionQueueReplacement(engine, scratch);
            return false;
        }
    } else {
        const bool transitionBacked = resolution.transitionRule != nullptr;
        const bool naturalEnd = transitionBacked &&
            resolution.transitionRule->sourceExit ==
                harken::TransitionSourceExitV1::NaturalEnd;
        const bool targetFadeActive =
            resolution.materialized.leafCount != 0 && transitionBacked &&
            resolution.transitionRule->targetFade.active != 0;
        const std::uint32_t sourceFadeFrames = transitionBacked &&
                resolution.transitionRule->sourceFade.active != 0
            ? resolution.transitionRule->sourceFade.durationFrames
            : 0;
        const std::uint32_t targetFadeFrames = targetFadeActive
            ? resolution.transitionRule->targetFade.durationFrames
            : 0;
        const bool sourceFadeActive = transitionBacked &&
            resolution.transitionRule->sourceFade.active != 0;
        if (resolution.container == nullptr ||
            (naturalEnd &&
             (row.QueuePayload().queueCompletionFrame < row.startFrame ||
              sourceFadeFrames >
                  row.QueuePayload().queueCompletionFrame - row.startFrame)) ||
            (!naturalEnd &&
             sourceFadeFrames > UINT64_MAX - row.QueuePayload().queueCompletionFrame) ||
            targetFadeFrames > UINT64_MAX - resolution.startFrame ||
            (sourceFadeActive &&
             !BakeTransitionFadeCurve(
                 *resolution.container,
                 resolution.transitionRule->sourceFade,
                 &scratch.programBank->curves[0])) ||
            (targetFadeActive &&
             !BakeTransitionFadeCurve(
                 *resolution.container,
                 resolution.transitionRule->targetFade,
                 &scratch.programBank->curves[1]))) {
            (void)ReleaseImmediateActionQueueReplacement(engine, scratch);
            return false;
        }
        scratch.naturalEnd = naturalEnd;
        scratch.sourcePhaseFrame = naturalEnd
            ? row.QueuePayload().queueCompletionFrame - sourceFadeFrames
            : row.QueuePayload().queueCompletionFrame;
        scratch.sourceStopFrame = naturalEnd
            ? row.QueuePayload().queueCompletionFrame
            : row.QueuePayload().queueCompletionFrame + sourceFadeFrames;
        QueueTransitionSourceSet sourceSet{};
        if (transitionBacked &&
            !ResolveQueueTransitionSources(
                engine, row, naturalEnd,
                naturalEnd && sourceFadeFrames != 0,
                scratch.sourcePhaseFrame, &sourceSet)) {
            (void)ReleaseImmediateActionQueueReplacement(engine, scratch);
            return false;
        }
        scratch.transitionEndFrame = std::max(
            scratch.sourceStopFrame,
            resolution.startFrame + targetFadeFrames);
        if (transitionBacked &&
            (!engine.transitionInstances.Acquire(
                 {sourceSet.count != 0
                      ? scratch.sourcePhaseFrame
                      : resolution.startFrame,
                  (sourceSet.count != 0
                       ? scratch.sourcePhaseFrame
                       : resolution.startFrame) /
                      engine.config.blockFrames,
                  engine.CaptureMonitorOwner(scratch.row->ownerInstance)},
                 &scratch.transition) ||
             !engine.decisions.AttachTransitionGateBeforeCommit(
                 replacementDecision, scratch.transition, sliceCount))) {
            (void)ReleaseImmediateActionQueueReplacement(engine, scratch);
            return false;
        }
        if (sourceSet.count >
                harken::kMaxKnownScheduleLeaves ||
            resolution.materialized.leafCount >
                harken::kMaxKnownScheduleLeaves ||
            sourceSet.count +
                    resolution.materialized.leafCount >
                engine.config.maxArmsPerGroup) {
            (void)ReleaseImmediateActionQueueReplacement(engine, scratch);
            return false;
        }
        const auto successorLeafCount = resolution.materialized.leafCount;
        const auto sourceEventCount = sourceSet.count *
            (static_cast<std::uint32_t>(sourceFadeActive) +
             static_cast<std::uint32_t>(!naturalEnd));
        const auto successorEventCount = successorLeafCount * (targetFadeActive ? 2u : 1u);
        if (!PrepareQueueProgramColumns(engine, *scratch.programBank,
                {sourceSet.count + successorLeafCount, sourceEventCount + successorEventCount})) {
            plan.queueProgramCapacityRefused = true;
            plan.result = VN_BACKPRESSURE;
            (void)ReleaseImmediateActionQueueReplacement(engine, scratch);
            return false;
        }
        auto& programBank = *scratch.programBank;
        std::fill_n(programBank.payloads.begin(), sourceEventCount + successorEventCount,
            harken::TimelineEventPayload{});
        std::fill_n(programBank.events.begin(), sourceEventCount + successorEventCount,
            harken::EventTemplate{});
        std::fill_n(programBank.runtimes.begin(), sourceSet.count + successorLeafCount,
            harken::TimelineProgramView{});
        std::fill_n(programBank.schedules.begin(), sourceSet.count + successorLeafCount,
            harken::ProgramView{});
        scratch.sourcePayloads = std::span{programBank.payloads}.first(sourceEventCount);
        scratch.sourceEvents = std::span{programBank.events}.first(sourceEventCount);
        scratch.sourceRuntimes = std::span{programBank.runtimes}.first(sourceSet.count);
        scratch.sourceSchedules = std::span{programBank.schedules}.first(sourceSet.count);
        scratch.successorPayloads = std::span{programBank.payloads}.subspan(sourceEventCount, successorEventCount);
        scratch.successorEvents = std::span{programBank.events}.subspan(sourceEventCount, successorEventCount);
        scratch.successorRuntimes = std::span{programBank.runtimes}.subspan(sourceSet.count, successorLeafCount);
        scratch.successorSchedules = std::span{programBank.schedules}.subspan(sourceSet.count, successorLeafCount);
        try {
            const auto resizeColumn = [&](auto& column, std::size_t count) {
                if (count != 0 && !engine.AllowNativeBackingAllocation()) throw std::bad_alloc{};
                column.resize(count);
            };
            resizeColumn(scratch.successorVoices, successorLeafCount);
            resizeColumn(scratch.successorLeaves, successorLeafCount);
            resizeColumn(scratch.successorStarts, successorLeafCount);
            resizeColumn(scratch.successorLeafOccurrences, successorLeafCount);
            resizeColumn(scratch.successorLeafCompletions, successorLeafCount);
            resizeColumn(scratch.successorStartFrames, successorLeafCount);
            resizeColumn(scratch.successorLeafEventCounts, successorLeafCount);
            resizeColumn(scratch.sourceRenderHandles, sourceSet.count);
            resizeColumn(scratch.sourceTargets, sourceSet.count);
            resizeColumn(scratch.sourceArms, sourceSet.count);
            resizeColumn(scratch.sourceCommands, sourceSet.count);
            resizeColumn(scratch.sourceLeafEventCounts, sourceSet.count);
            resizeColumn(scratch.replacementGroupArms, sourceSet.count + successorLeafCount);
        } catch (const std::bad_alloc&) { harken::detail::RecordCurrentLogicAllocFailure(harken::detail::LogicAllocSite::EngineStorage);
            plan.result = VN_BACKPRESSURE;
            (void)ReleaseImmediateActionQueueReplacement(engine, scratch);
            return false;
        }
        scratch.sourceControlCount = sourceSet.count;
        scratch.successorLeafCount = successorLeafCount;
        const std::uint64_t sourceArmDeadline =
            (scratch.sourcePhaseFrame / engine.config.blockFrames) *
            engine.config.blockFrames;
        for (std::uint32_t sourceIndex = 0;
             sourceIndex < scratch.sourceControlCount; ++sourceIndex) {
            scratch.sourceRenderHandles[sourceIndex] =
                sourceSet.renderHandles[sourceIndex];
            scratch.sourceTargets[sourceIndex] =
                sourceSet.targets[sourceIndex];
            const VnVoiceHandle handle =
                scratch.sourceRenderHandles[sourceIndex];
            if (!engine.timelineArms.PrepareGrouped(
                    static_cast<std::uint32_t>(handle),
                    static_cast<std::uint32_t>(handle >> 32),
                    scratch.sourcePhaseFrame, sourceArmDeadline,
                    row.rootInstance, scratch.sourceTargets[sourceIndex],
                    harken::ParentAudioGroupRef{replacementDecision},
                    static_cast<std::uint16_t>(sourceIndex),
                    &scratch.sourceArms[sourceIndex])) {
                (void)ReleaseImmediateActionQueueReplacement(engine,
                                                              scratch);
                return false;
            }
            scratch.replacementGroupArms[sourceIndex] =
                scratch.sourceArms[sourceIndex];
            harken::CommandRecord& command =
                scratch.sourceCommands[sourceIndex];
            command.opcode = harken::kOpcodePlay;
            command.payload.play.batch.batchVersion =
                harken::kPlayLedBatchVersion;
            command.payload.play.batch.batchKind =
                harken::PlayLedBatchKind::TimelineControlArm;
            command.payload.play.batch.batchCommandCount = 1;
            command.payload.play.batch.armToken =
                (static_cast<std::uint64_t>(
                     scratch.sourceArms[sourceIndex].generation) << 32) |
                scratch.sourceArms[sourceIndex].slot;
            command.payload.play.handle = handle;
            command.payload.play.sourceIdentity = handle;
            const std::uint32_t eventBase = scratch.sourceEventCount;
            if (sourceFadeActive) {
                auto& fade = scratch.sourcePayloads[
                    scratch.sourceEventCount];
                fade.kind = harken::TimelineEventKind::Envelope;
                fade.envelopeDirection =
                    harken::TimelineEnvelopeDirection::FadeOut;
                fade.reserved =
                    harken::kTimelineEventTransientControlArm;
                fade.envelopeIndex = 1;
                fade.target = scratch.sourceTargets[sourceIndex];
                fade.envelopeStartFrame = scratch.sourcePhaseFrame;
                fade.envelopeEndFrame = scratch.sourceStopFrame;
                fade.envelopeCurve = &programBank.curves[0];
                fade.authoredFadeOutCandidate = true;
                auto& event =
                    scratch.sourceEvents[scratch.sourceEventCount];
                event.eventIndex = scratch.sourceEventCount;
                event.transactionOrdinal = sourceIndex;
                event.subeventPhase = 30;
                event.payload = scratch.sourceEventCount - eventBase;
                event.authoredFadeOutCandidate = true;
                event.armToken = scratch.sourceArms[sourceIndex];
                ++scratch.sourceEventCount;
            }
            if (!naturalEnd) {
                auto& stop = scratch.sourcePayloads[
                    scratch.sourceEventCount];
                stop.kind = harken::TimelineEventKind::Stop;
                stop.controlCause = scratch.resetCause;
                stop.reserved = harken::kTimelineEventTransientControlArm;
                stop.target = scratch.sourceTargets[sourceIndex];
                stop.envelopeEndFrame = scratch.sourceStopFrame;
                stop.authoredFadeOutCandidate = sourceFadeActive;
                auto& event =
                    scratch.sourceEvents[scratch.sourceEventCount];
                event.frameOffsetFromEntry = static_cast<std::int64_t>(
                    scratch.sourceStopFrame -
                    scratch.sourcePhaseFrame);
                event.eventIndex = scratch.sourceEventCount;
                event.transactionOrdinal = sourceIndex;
                event.subeventPhase = 50;
                event.payload = scratch.sourceEventCount - eventBase;
                event.authoredFadeOutCandidate = sourceFadeActive;
                event.armToken = scratch.sourceArms[sourceIndex];
                ++scratch.sourceEventCount;
            }
            scratch.sourceLeafEventCounts[sourceIndex] =
                scratch.sourceEventCount - eventBase;
            auto& runtime = scratch.sourceRuntimes[sourceIndex];
            runtime.generation = row.rootInstance;
            runtime.payloads =
                scratch.sourcePayloads.data() + eventBase;
            runtime.payloadCount =
                scratch.sourceLeafEventCounts[sourceIndex];
            auto& schedule = scratch.sourceSchedules[sourceIndex];
            schedule.ownerInstance = row.rootInstance;
            schedule.ownerInstanceScheduleEpoch = instance.scheduleEpoch;
            schedule.transactionId = sourceIndex + 1u;
            schedule.entryAnchorFrame = scratch.sourcePhaseFrame;
            schedule.events = scratch.sourceEvents.data() + eventBase;
            schedule.eventCount =
                scratch.sourceLeafEventCounts[sourceIndex];
            schedule.runtimeProgram = {row.rootInstance, &runtime};
            schedule.armToken = scratch.sourceArms[sourceIndex];
        }
        harken::OccurrenceKey successorKey{};
        successorKey.arrangingInstance = row.rootInstance;
        successorKey.clipId = resolution.targetPlayable.stableId;
        successorKey.occurrenceOrdinal =
            resolution.next.currentChildOrdinal;
        if (!engine.PrepareOriginalOccurrence(
                successorKey, &scratch.successorOccurrence)) {
            (void)ReleaseImmediateActionQueueReplacement(engine, scratch);
            return false;
        }
        scratch.successorOccurrencePrepared = true;
        if (successorLeafCount != 0 &&
            PreflightScheduleLeafStarts(
                engine, resolution.leaves->data(),
                successorLeafCount,
                row.QueuePayload().queueCompletionFrame, 0, native || continuation != nullptr) !=
                harken::PlayableStartStatus::Accepted) {
            (void)ReleaseImmediateActionQueueReplacement(engine, scratch);
            return false;
        }
        std::array<harken::KnownScheduleLeafV1,
                   harken::kMaxKnownScheduleLeaves> knownLeaves{};
        std::array<std::array<harken::ScheduledEventInput, 2>,
                   2u * harken::kMaxKnownScheduleLeaves>
            preflightEvents{};
        std::array<harken::TransactionRequest,
                   2u * harken::kMaxKnownScheduleLeaves>
            transactions{};
        for (std::uint32_t sourceIndex = 0;
             sourceIndex < scratch.sourceControlCount; ++sourceIndex) {
            std::uint32_t preflightCount = 0;
            if (sourceFadeActive) {
                preflightEvents[sourceIndex][preflightCount++].executeFrame =
                    scratch.sourcePhaseFrame;
            }
            if (!naturalEnd) {
                preflightEvents[sourceIndex][preflightCount++].executeFrame =
                    scratch.sourceStopFrame;
            }
            auto& transaction = transactions[sourceIndex];
            transaction.transactionId = sourceIndex + 1u;
            transaction.transportEpoch = engine.timelinePool.Epoch();
            transaction.ownerInstanceHandle = row.rootInstance;
            transaction.ownerInstanceScheduleEpoch = instance.scheduleEpoch;
            transaction.program =
                scratch.sourceSchedules[sourceIndex].runtimeProgram;
            transaction.armToken = scratch.sourceArms[sourceIndex];
            transaction.events = preflightEvents[sourceIndex].data();
            transaction.eventCount = preflightCount;
        }
        scratch.successorProgramPlane =
            row.QueuePayload().queueCurrentProgramPlane == 0 ? 1 : 0;
        scratch.successorEventCount = 0;
        for (std::uint32_t index = 0;
             index < scratch.successorLeafCount; ++index) {
            const PreparedScheduleLeafStart& leaf =
                (*resolution.leaves)[index];
            const std::uint64_t startFrame =
                row.QueuePayload().queueCompletionFrame + leaf.startOffsetFrames;
            if (targetFadeFrames > UINT64_MAX - startFrame) {
                (void)ReleaseImmediateActionQueueReplacement(engine,
                                                              scratch);
                return false;
            }
            harken::OccurrenceToken* progressOccurrence = nullptr;
            harken::PlayableProgramKey completionProgram{};
            if (resolution.successorHasContinuation) {
                if (scratch.successorLeafCount == 1) {
                    scratch.successorLeafOccurrences[index] =
                        scratch.successorOccurrence;
                } else {
                    harken::OccurrenceKey leafKey{};
                    leafKey.arrangingInstance = row.rootInstance;
                    leafKey.clipId = leaf.leaf.stableId;
                    leafKey.occurrenceOrdinal = leaf.occurrenceOrdinal;
                    if (!engine.PrepareOriginalOccurrence(
                            leafKey,
                            &scratch.successorLeafOccurrences[index])) {
                        (void)ReleaseImmediateActionQueueReplacement(
                            engine, scratch);
                        return false;
                    }
                }
                progressOccurrence =
                    &scratch.successorLeafOccurrences[index];
                completionProgram.kind = harken::PlayableKindV1::Sound;
                completionProgram.stableId = leaf.leaf.stableId;
                completionProgram.world = row.Invocation().worldGeneration;
                completionProgram.runtimeSemanticFingerprint =
                    leaf.leaf.expectedProgramSemanticFingerprint;
            }
            if (CaptureTimelineVoiceInstall(leaf.voice, &scratch.successorVoices[index]) !=
                harken::PlayableStartStatus::Accepted) {
                plan.result = VN_BACKPRESSURE;
                (void)ReleaseImmediateActionQueueReplacement(engine, scratch);
                return false;
            }
            std::size_t memberSlot = 0;
            harken::EnginePlayableMemberRecord* retainedMember = nullptr;
            auto* resource = scratch.successorTree != nullptr
                ? &ScheduledQueueResource(engine, *scratch.successorTree, row) : nullptr;
            if (scratch.successorTree != nullptr && row.parentService.Valid()) {
                harken::EnginePlayableServiceRow* owner = nullptr;
                if (engine.ResolvePlayableMember(scratch.successorMembers[index], &owner, &memberSlot) && owner == resource)
                    retainedMember = RetainQueueProgramMemberAt(engine, programBank,
                        scratch.sourceControlCount + index, *resource, memberSlot);
            } else retainedMember = engine.AcquireQueueProgramMember(programBank, scratch.sourceControlCount + index);
            if (retainedMember == nullptr) {
                plan.result = VN_BACKPRESSURE;
                (void)ReleaseImmediateActionQueueReplacement(engine, scratch);
                return false;
            }
            const TimelineVoiceInstallResult installed =
                InstallTimelineVoiceStart(
                    engine, scratch.successorVoices[index].Input(), scratch.successorTree != nullptr
                        ? scratch.successorMembers[index].leaf : row.rootInstance, startFrame,
                    row.parentService.Valid() ? row.ownerInstance : row.rootInstance,
                    row.rootInstance, progressOccurrence,
                    resolution.successorHasContinuation
                        ? &completionProgram : nullptr,
                    harken::ParentAudioGroupRef{replacementDecision},
                    static_cast<std::uint16_t>(
                        scratch.sourceControlCount + index), nullptr,
                    &scratch.successorStarts[index], nullptr,
                    resource, resource, native, native, false, native,
                    nullptr, {}, false, 0, &scratch.resetCause);
            if (installed.status != VN_OK ||
                (resolution.successorHasContinuation &&
                 installed.completionPredictability !=
                     harken::CompletionPredictability::KnownFinite)) {
                (void)ReleaseImmediateActionQueueReplacement(engine,
                                                              scratch);
                return false;
            }
            scratch.successorLeaves[index] = leaf.leaf;
            scratch.successorStartFrames[index] = startFrame;
            scratch.successorLeafCompletions[index] =
                installed.completionPredicate;
            retainedMember->voice = scratch.successorVoices[index].Share();
            if (scratch.successorTree != nullptr && row.parentService.Valid()) {
                const auto& reference = scratch.successorMembers[index];
                engine.SetPlayableMemberCompletion(memberSlot,
                    {reference.leaf, reference.leafEpoch, installed.sourceTerminal});
            } else if (scratch.successorTree != nullptr) {
                const auto& reference = scratch.successorMembers[index];
                engine.SetPlayableMemberCompletion(*retainedMember, {reference.leaf, reference.leafEpoch, installed.sourceTerminal});
            }
            SetQueueProgramMemberFacts(*retainedMember, leaf.leaf,
                installed, startFrame, resolution.successorHasContinuation
                    ? scratch.successorLeafOccurrences[index] : scratch.successorOccurrence);
            scratch.replacementGroupArms[
                scratch.sourceControlCount + index] = installed.armToken;
            if (resolution.successorHasContinuation &&
                scratch.successorLeafCount > 1) {
                harken::KnownScheduleLeafV1& known = knownLeaves[index];
                known.stableLeafOrdinal =
                    resolution.materialized.leaves[index].
                        stableLeafOrdinal;
                known.authoredOffset.domain =
                    harken::AuthoredTimeDomainV1::SourceFrames;
                known.authoredOffset.numerator =
                    static_cast<std::int64_t>(leaf.startOffsetFrames);
                known.authoredOffset.denominator = 1;
                known.occurrence =
                    scratch.successorLeafOccurrences[index];
                known.renderGeneration = static_cast<std::uint32_t>(
                    installed.renderHandle >> 32);
                known.absoluteLeafStartFrame = startFrame;
                known.predicate = installed.completionPredicate;
            }

            const std::uint32_t eventBase =
                scratch.successorEventCount;
            auto& start = scratch.successorPayloads[eventBase];
            start.kind = harken::TimelineEventKind::Start;
            if (native) start.reserved = harken::kTimelineEventTransientStartArm;
            start.target = leaf.voice.target;
            auto& startEvent = scratch.successorEvents[eventBase];
            startEvent.frameOffsetFromEntry =
                static_cast<std::int64_t>(
                    startFrame - resolution.startFrame);
            startEvent.eventIndex = eventBase;
            startEvent.transactionOrdinal = index;
            startEvent.subeventPhase = 20;
            startEvent.payload = 0;
            startEvent.armToken = installed.armToken;
            std::uint32_t leafEventCount = 1;
            const std::uint32_t transactionIndex =
                scratch.sourceControlCount + index;
            preflightEvents[transactionIndex][0].executeFrame = startFrame;
            preflightEvents[transactionIndex][0].subeventPhase = 20;
            preflightEvents[transactionIndex][0].armToken =
                installed.armToken;
            if (targetFadeActive) {
                auto& fade = scratch.successorPayloads[eventBase + 1u];
                fade.kind = harken::TimelineEventKind::Envelope;
                fade.envelopeDirection =
                    harken::TimelineEnvelopeDirection::FadeIn;
                fade.envelopeIndex = 0;
                fade.target = leaf.voice.target;
                fade.envelopeStartFrame = startFrame;
                fade.envelopeEndFrame = startFrame + targetFadeFrames;
                fade.envelopeCurve = &programBank.curves[1];
                auto& fadeEvent =
                    scratch.successorEvents[eventBase + 1u];
                fadeEvent.frameOffsetFromEntry =
                    startEvent.frameOffsetFromEntry;
                fadeEvent.eventIndex = eventBase + 1u;
                fadeEvent.transactionOrdinal = index;
                fadeEvent.subeventPhase = 30;
                fadeEvent.payload = 1;
                fadeEvent.armToken = installed.armToken;
                preflightEvents[transactionIndex][1].executeFrame =
                    startFrame;
                preflightEvents[transactionIndex][1].subeventPhase = 30;
                preflightEvents[transactionIndex][1].armToken =
                    installed.armToken;
                leafEventCount = 2;
                scratch.transitionEndFrame = std::max(
                    scratch.transitionEndFrame,
                    startFrame + targetFadeFrames);
            }
            scratch.successorLeafEventCounts[index] = leafEventCount;
            scratch.successorEventCount += leafEventCount;
            auto& runtime = scratch.successorRuntimes[index];
            runtime.generation = scratch.successorTree != nullptr ? scratch.successorMembers[index].leaf : row.rootInstance;
            runtime.payloads =
                scratch.successorPayloads.data() + eventBase;
            runtime.payloadCount = leafEventCount;
            auto& schedule = scratch.successorSchedules[index];
            schedule.ownerInstance = row.rootInstance;
            schedule.ownerInstanceScheduleEpoch = instance.scheduleEpoch;
            schedule.transactionId = index + 1u;
            schedule.entryAnchorFrame = resolution.startFrame;
            schedule.events =
                scratch.successorEvents.data() + eventBase;
            schedule.eventCount = leafEventCount;
            schedule.runtimeProgram = {runtime.generation, &runtime};
            schedule.armToken = installed.armToken;
            auto& transaction = transactions[transactionIndex];
            transaction.transactionId = transactionIndex + 1u;
            transaction.transportEpoch = engine.timelinePool.Epoch();
            transaction.ownerInstanceHandle = row.rootInstance;
            transaction.ownerInstanceScheduleEpoch = instance.scheduleEpoch;
            transaction.program = schedule.runtimeProgram;
            transaction.armToken = installed.armToken;
            transaction.events = preflightEvents[transactionIndex].data();
            transaction.eventCount = leafEventCount;
        }
        if (resolution.successorHasContinuation &&
            scratch.successorLeafCount > 1) {
            if (engine.PrepareOriginalCompositeCompletion(
                    scratch.successorOccurrence, 1, knownLeaves.data(),
                    scratch.successorLeafCount,
                    engine.timelineOccurrences,
                    &scratch.successorCompositeOwner, &scratch.successorOriginalComposite) !=
                harken::CompositeCompletionAcquireStatus::Ok) {
                (void)ReleaseImmediateActionQueueReplacement(engine,
                                                              scratch);
                return false;
            }
            for (std::uint32_t index = 0;
                 index < scratch.successorLeafCount; ++index) {
                harken::KnownScheduleLeafV1 bound{};
                if (!engine.compositeCompletionOwners.CapturePreparedLeaf(
                        scratch.successorCompositeOwner, index, &bound)) {
                    (void)ReleaseImmediateActionQueueReplacement(
                        engine, scratch);
                    return false;
                }
                scratch.successorLeafCompletions[index] =
                    bound.predicate;
                if (auto* member = engine.FindQueueProgramMember(&programBank, scratch.sourceControlCount + index))
                    member->nativeCompletion = bound.predicate;
            }
        } else if (resolution.successorHasContinuation &&
                   scratch.successorLeafCount != 0) {
            scratch.successorOwner = harken::CompletionOwnerRef::Single(
                scratch.successorDecision.Token(),
                scratch.successorLeafCompletions[0].
                    playbackFactsRevision);
            if (!harken::BindKnownCompletionPredicate(
                    scratch.successorLeafCompletions[0],
                    resolution.targetProgram, scratch.successorOwner,
                    &scratch.successorCompletion) ||
                (native && (!engine.PinOriginalSingleCompletionOwner(
                        scratch.successorOccurrence, scratch.successorOwner) ||
                    !engine.ledger.BindPreparedSingleCompletionMutation(
                        &scratch.successorStarts[0].ledgerPreparation,
                        {scratch.successorOccurrence, scratch.successorOwner}) ||
                    !engine.ProveOriginalSingleCompletionPreparation(scratch.successorStarts[0])))) {
                (void)ReleaseImmediateActionQueueReplacement(engine,
                                                              scratch);
                return false;
            }
        }
        if (!engine.armGroups.Reserve(
                replacementDecision,
                scratch.replacementGroupArms.data(),
                static_cast<std::uint16_t>(
                    scratch.sourceControlCount +
                    scratch.successorLeafCount),
                &scratch.armGroup)) {
            (void)ReleaseImmediateActionQueueReplacement(engine, scratch);
            return false;
        }
        const auto transactionCount = scratch.sourceControlCount + scratch.successorLeafCount;
        for (std::uint32_t index = 0; index < transactionCount; ++index) {
            auto& mirror = index < scratch.sourceControlCount
                ? scratch.sourceSchedules[index]
                : scratch.successorSchedules[index - scratch.sourceControlCount];
            const auto* frozen = FreezeQueueProgram(engine, *scratch.programBank, mirror);
            if (frozen == nullptr) {
                (void)ReleaseImmediateActionQueueReplacement(engine, scratch);
                return false;
            }
            transactions[index].program = frozen->runtimeProgram;
            for (std::size_t eventIndex = 0; eventIndex < frozen->eventCount; ++eventIndex) {
                const auto& source = frozen->events[eventIndex];
                auto& event = preflightEvents[index][eventIndex];
                event.executeFrame = frozen->entryAnchorFrame + source.frameOffsetFromEntry;
                event.logicCommitSequence = source.logicCommitSequence;
                event.executionOrdinal = source.executionOrdinal;
                event.eventIndex = source.eventIndex;
                event.transactionOrdinal = source.transactionOrdinal;
                event.subeventPhase = source.subeventPhase;
                event.payload = source.payload;
                event.authoredFadeOutCandidate = source.authoredFadeOutCandidate;
                event.frontier = source.frontier;
                event.armToken = source.armToken;
            }
        }
        harken::ProgramView aggregate{};
        if (scratch.successorLeafCount != 0) {
            aggregate = scratch.successorSchedules[0];
            if (!FreezeQueueAggregate(
                    *scratch.programBank, aggregate,
                    scratch.sourceControlCount,
                    scratch.successorLeafCount)) {
                (void)ReleaseImmediateActionQueueReplacement(engine, scratch);
                return false;
            }
        }
        if (scratch.sourceControlCount != 0) {
            aggregate = scratch.sourceSchedules[0];
            if (!FreezeQueueAggregate(*scratch.programBank, aggregate, 0, scratch.sourceControlCount)) {
                (void)ReleaseImmediateActionQueueReplacement(engine, scratch);
                return false;
            }
        }
        const auto replacementTransactionStatus =
            native || continuation != nullptr || transactionCount == 0
                ? harken::ReserveRefusal::None
                : engine.timelinePool.PrepareTransactionBatch(
                      transactions.data(), transactionCount,
                      engine.timelinePool.PublishCutoffFrame(),
                      &scratch.transactions);
        if (replacementTransactionStatus != harken::ReserveRefusal::None) {
            (void)ReleaseImmediateActionQueueReplacement(engine, scratch);
            return false;
        }
    }
    if (scratch.successorTree != nullptr && scratch.programBank != nullptr &&
        !BindScheduledQueueChildPrograms(engine, *scratch.successorTree, *scratch.programBank,
            scratch.sourceControlCount, scratch.successorLeafCount, resolution.startFrame,
            resolution.hasZeroWorkCompletion, resolution.zeroWorkCompletionFrame)) {
        (void)ReleaseImmediateActionQueueReplacement(engine, scratch);
        return false;
    }
    if (native) {
        scratch.replacementCompletion = row.QueuePayload().queueCurrentCompletion;
        if (!scratch.sameProgramKey) {
            scratch.successorLeafCompletions[0] = scratch.successorCompletion;
            scratch.successorLeafOccurrences[0] = scratch.successorOccurrence;
        }
        if (!engine.FreezeOriginalQueueReplacement(scratch, *nativeScope, *nativeOrder, &projection.Resolved())) {
            (void)ReleaseImmediateActionQueueReplacement(engine, scratch);
            return false;
        }
        scratch.prepared = true;
        if (!engine.PrepareOriginalQueueReplacementExecution(scratch) ||
            (scratch.sameProgramKey && !PrepareInheritedAuthoredStopDecision(engine,
                row.rootInstance, resolution.startFrame, scratch.nativeMemberDecision, scratch.inheritedStop)) ||
            (!scratch.sameProgramKey && !PrepareInheritedAuthoredStop(engine, row.rootInstance,
                scratch.successorCompletion.absoluteLogicalStartFrame, scratch.nativeMemberDecision,
                scratch.successorStarts[0], &scratch))) {
            (void)ReleaseImmediateActionQueueReplacement(engine, scratch);
            return false;
        }
        return true;
    }
    const bool logicalCurrent = QueueCurrentCompletionIsLogical(row);
    scratch.replacementCompletion = row.QueuePayload().queueCurrentCompletion;
    if (logicalCurrent) {
        scratch.replacementCompletion = {};
        scratch.oldCompletionOwner = {};
        scratch.replacementCompletionOwner = {};
    } else if (row.QueuePayload().queueCurrentCompositeOwner.Valid()) {
        harken::CompositeCompletionOwnerInfo info{};
        if (!engine.compositeCompletionOwners.Capture(
                row.QueuePayload().queueCurrentCompositeOwner, &info) ||
            info.composedOccurrence.slot !=
                row.QueuePayload().queueCurrentOccurrence.slot ||
            info.composedOccurrence.generation !=
                row.QueuePayload().queueCurrentOccurrence.generation ||
            info.aggregateRevision == 0 ||
            info.leafCount != row.QueuePayload().queueCurrentScheduleLeafCount) {
            (void)ReleaseImmediateActionQueueReplacement(engine, scratch);
            return false;
        }
        scratch.oldCompletionOwner =
            harken::CompletionOwnerRef::Composite(
                row.QueuePayload().queueCurrentCompositeOwner, info.aggregateRevision);
        scratch.replacementCompletionOwner =
            scratch.oldCompletionOwner;
    } else {
        scratch.oldCompletionOwner = row.QueuePayload().queueCurrentCompletion.owner;
        scratch.replacementCompletionOwner =
            harken::CompletionOwnerRef::Single(
                replacementDecision,
                row.QueuePayload().queueCurrentCompletion.playbackFactsRevision);
        scratch.replacementCompletion.owner =
            scratch.replacementCompletionOwner;
        harken::CompletionOwnerRef capturedOwner{};
        const harken::VoiceLedger::RenderOwner renderOwner =
            engine.ledger.OwnerForRender(row.renderHandle);
        harken::CompletionMutationBinding capturedBinding{};
        if (!renderOwner.live ||
            !engine.timelineOccurrences.CaptureCompletionOwner(
                row.QueuePayload().queueCurrentOccurrence, &capturedOwner) ||
            !harken::SameCompletionOwner(capturedOwner,
                                        scratch.oldCompletionOwner) ||
            !engine.ledger.CaptureCompletionMutationForSlot(
                renderOwner.ledgerSlot, &capturedBinding) ||
            !harken::SameCompletionMutationBinding(
                capturedBinding,
                {row.QueuePayload().queueCurrentOccurrence,
                 scratch.oldCompletionOwner})) {
            (void)ReleaseImmediateActionQueueReplacement(engine, scratch);
            return false;
        }
        scratch.currentLedgerSlot = renderOwner.ledgerSlot;
        const auto* original = harken::Engine::ResolveOriginalSingleOccurrenceBaseline(
            &engine, engine.timelineOccurrences, row.QueuePayload().queueCurrentOccurrence);
        if (original != nullptr) {
            harken::EngineTimelineVoiceInstallIdentity installation{};
            if (!engine.CaptureTimelineVoiceInstallIdentity(row.renderHandle, &installation) ||
                installation.rootInstance != row.rootInstance ||
                !harken::Engine::SameOriginalSingleArm(installation.startArm, row.arm) ||
                !installation.releaseObserver.Valid() ||
                engine.voices.ReleaseObserved(installation.releaseObserver)) {
                (void)ReleaseImmediateActionQueueReplacement(engine, scratch);
                return false;
            }
            scratch.retainsOriginalCurrent = true;
            scratch.replacementCompletionOwner = scratch.oldCompletionOwner;
            scratch.replacementCompletion.owner = scratch.oldCompletionOwner;
            scratch.retainedCurrentRelease = installation.releaseObserver;
        }
    }
    harken::ConditionalQueuePrepareRequest replacement{};
    replacement.expectedCurrentVersion = resolution.expectedCurrentVersion;
    replacement.rootDecision = replacementDecision;
    replacement.expectedCurrentOccurrence = row.QueuePayload().queueCurrentOccurrence;
    replacement.successorOccurrence = resolution.sameProgramKey
        ? row.QueuePayload().queueCurrentOccurrence : scratch.successorOccurrence;
    AttachQueueCurrentCompletion(
        row, scratch.replacementCompletion,
        scratch.replacementCompletionOwner, replacement);
    replacement.next = resolution.next;
    AttachQueueProjection(engine, replacement);
    const auto* originalCurrent = scratch.retainsOriginalCurrent
        ? harken::Engine::ResolveOriginalSingleOccurrenceBaseline(
            &engine, engine.timelineOccurrences, row.QueuePayload().queueCurrentOccurrence) : nullptr;
    const auto* originalDecision = scratch.retainsOriginalCurrent
        ? harken::Engine::ResolveOriginalSingleDecisionBaseline(
            &engine, engine.decisions, scratch.oldCompletionOwner.singleDecision) : nullptr;
    const auto replacementStatus = scratch.retainsOriginalCurrent
        ? (originalCurrent != nullptr && originalDecision != nullptr
            ? engine.queueInstances.PrepareConditionalReplacementRetainingOriginalCurrent(
                row.queueInstance, row.QueueFiling().queueConditional, row.QueueFiling().queueDecision, replacement,
                engine.timelineOccurrences, *originalCurrent, engine.decisions, *originalDecision,
                &scratch.conditional, continuation) : harken::QueueResetStatusV1::InvalidInput)
        : engine.queueInstances.PrepareConditionalReplacement(row.queueInstance, row.QueueFiling().queueConditional,
            row.QueueFiling().queueDecision, replacement, &scratch.conditional, continuation);
    // Keep the replacement as a real predecessor for a short following sound.
    const bool chainable = !native && resolution.successorHasContinuation &&
        !resolution.sameProgramKey && resolution.transitionRule == nullptr &&
        resolution.targetPlayable.kind == harken::PlayableKindV1::Sound && scratch.programBank != nullptr;
    if (replacementStatus != harken::QueueResetStatusV1::Ok ||
        (chainable && engine.queueInstances.ReserveReplacementConditional(&scratch.conditional,
            engine.originalQueueLifetimeHolders[row.queueInstance.slot], &scratch.programBank->chain.original) !=
            harken::QueueResetStatusV1::Ok)) {
        (void)ReleaseImmediateActionQueueReplacement(engine, scratch);
        return false;
    }
    if (continuation != nullptr && (row.queueInstance.slot >= engine.originalQueueLifetimeHolders.size() ||
        !scratch.programBank->continuationLane.Begin(engine.queueInstances, row.queueInstance,
            engine.originalQueueLifetimeHolders[row.queueInstance.slot], engine.decisions, replacementDecision,
            engine.immediateActionLane, engine.timelinePool, scratch.programBank->eventCount))) {
        (void)ReleaseImmediateActionQueueReplacement(engine, scratch);
        return false;
    }
    for (std::uint16_t sliceIndex = 0;
         sliceIndex < sliceCount; ++sliceIndex) {
        harken::ScheduleGroupSliceInput newSlice{};
        newSlice.executeFrame = sliceFrames[sliceIndex];
        newSlice.decision = replacementDecision;
        newSlice.sliceIndex = sliceIndex;
        if (!resolution.sameProgramKey) {
            newSlice.members = scratch.replacementGroupArms.data();
            newSlice.memberCount = static_cast<std::uint16_t>(
                scratch.sourceControlCount +
                scratch.successorLeafCount);
            newSlice.sourceControlCount = static_cast<std::uint16_t>(
                scratch.sourceControlCount);
        }
        if (continuation != nullptr) {
            if (!scratch.programBank->continuationLane.ReserveGroup(newSlice, engine.timelineArms)) {
                (void)ReleaseImmediateActionQueueReplacement(engine, scratch);
                return false;
            }
            continue;
        }
        if (engine.timelinePool.PrepareScheduleGroupSliceReplacement(
                oldSlices[sliceIndex], newSlice, engine.timelineArms,
                &scratch.groupSlices[sliceIndex]) !=
                harken::ScheduleGroupReserveStatus::Committed) {
            (void)ReleaseImmediateActionQueueReplacement(engine, scratch);
            return false;
        }
        scratch.groupSliceCount = sliceIndex + 1u;
    }
    if (continuation != nullptr) {
        auto& bank = *scratch.programBank;
        auto& events = engine.timelineStartScratch.queueEvents;
        std::uint32_t count = 0;
        bool valid = !engine.timelineStartScratch.occupied;
        for (std::uint32_t index = 0; valid && index < bank.programCount; ++index)
            valid = AppendQueueLaneProgram(bank.schedules[index], {events.data(), events.size()}, count);
        if (!valid || !bank.continuationLane.PrepareReplacement(events.data(), count,
                engine.timelineArms, scratch.conditional)) {
            (void)ReleaseImmediateActionQueueReplacement(engine, scratch);
            return false;
        }
    }
    if (scratch.successorTree != nullptr && !scratch.successorTree->playableTreeExecutor.Validate()) {
        (void)ReleaseImmediateActionQueueReplacement(engine, scratch);
        return false;
    }
    scratch.prepared = true;
    return true;
}

bool ReserveImmediateActionQueueReplacements(
    void* opaque, std::uint32_t count) noexcept {
    auto* plan = static_cast<ImmediateActionPlan*>(opaque);
    if (plan == nullptr || plan->engine == nullptr ||
        count != plan->queueResetCount) {
        return false;
    }
    plan->queueReplacementCount = 0;
    plan->continuationResetPrepared = false;
    plan->queueReplacementCommandCount = 0;
    plan->queueReplacementCommandsReserved = false;
    auto& engine = *plan->engine;
    if (engine.originalQueueReplacementAbandonCount != 0 ||
        engine.originalQueueReplacementBatch == nullptr || !engine.originalQueueReplacementBatch->Close()) {
        plan->result = VN_BACKPRESSURE;
        return false;
    }
    const auto refuseCommands = [&]() noexcept {
        for (std::uint32_t prior = plan->queueReplacementCount; prior-- > 0;)
            if (!ReleaseImmediateActionQueueReplacement(engine, engine.actionQueueReplacementScratch[prior]))
                engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
        plan->queueReplacementCount = 0;
        plan->queueReplacementCommandCount = 0;
        plan->continuationResetPrepared = false;
        plan->result = engine.runtimeRecreateRequired ? VN_RUNTIME_RECREATE_REQUIRED : VN_BACKPRESSURE;
        return false;
    };
    std::uint64_t nextSelectionDomain = 0;
    for (std::uint32_t index = 0; index < plan->stepCount; ++index)
        nextSelectionDomain = std::max(nextSelectionDomain,
            std::uint64_t{engine.actionStepPlanScratch[index].executionOrdinal} + 1u);
    const auto selectionBase = 0x80000000ull + nextSelectionDomain *
        engine.actionPlayScratch.size() * harken::kSelectionPathNodeCapacity;
    if (selectionBase > UINT32_MAX) { plan->result = VN_BACKPRESSURE; return false; }
    plan->queueMusicSelectionCursor = static_cast<std::uint32_t>(selectionBase);
    for (std::uint32_t index = 0; index < plan->stepCount; ++index) {
        const auto& step = engine.actionStepPlanScratch[index];
        if (!IsImmediateActionQueueReset(step)) continue;
        const auto target = MakeImmediateActionQueueResetTarget(*plan, step);
        const auto status = plan->nativeResetScope.Valid()
            ? engine.queueInstances.ExtendCatalogResetScope(plan->nativeResetScope, target)
            : engine.queueInstances.PrepareNativeConditionalCatalogResetScope(target, &plan->nativeResetScope);
        if (status != harken::QueueResetStatusV1::Ok) {
            plan->result = MapQueueResetStatus(status);
            return false;
        }
    }
    if (plan->nativeResetScope.Valid() && plan->nativeResetScope.MatchedCount() == 0)
        plan->nativeResetScope.Release();
    if (plan->nativeResetScope.Valid() && !plan->materializingDeferred &&
        !plan->originalSingleIssue.Valid() &&
        engine.logicCommits.PrepareIssue(&plan->originalSingleIssue) !=
            harken::LogicCommitCoordinator::IssueStatus::Issued) {
        plan->result = VN_BACKPRESSURE;
        return false;
    }
    const harken::PreparedQueueReplacementOrder nativeOrder = plan->claimedResetOrder.Valid()
        ? harken::PreparedQueueReplacementOrder(plan->claimedResetOrder)
        : plan->materializingDeferred
        ? harken::PreparedQueueReplacementOrder(engine.actionFiringPlanScratch[0].prepared)
        : harken::PreparedQueueReplacementOrder(plan->originalSingleIssue);
    auto& selectedQueues = engine.queueResetSelectionWords;
    std::fill(selectedQueues.begin(), selectedQueues.end(), UINT64_C(0));
    std::uint32_t selectedSpanCount = 0;
    for (const auto& row : engine.playableServices) {
        if (!row.queueMode || !row.queueInstance.Valid() || !row.queueContinuationPrepared ||
            row.QueuePayload().queuePreparedPages.Valid() || row.queueInstance.slot >= engine.originalQueueReplacementHolders.size() ||
            engine.originalQueueReplacementHolders[row.queueInstance.slot].phase !=
                harken::Engine::OriginalQueueReplacementHolder::Phase::Empty ||
            engine.OriginalQueueConditionalForService(row) == nullptr) continue;
        harken::QueueInstanceSnapshot queue{};
        if (!engine.queueInstances.Capture(row.queueInstance, &queue)) continue;
        for (std::uint32_t index = 0; index < plan->stepCount; ++index) {
            const auto& step = engine.actionStepPlanScratch[index];
            if (!IsImmediateActionQueueReset(step) ||
                !SameImmediateActionQueueTarget(queue, MakeImmediateActionQueueResetTarget(*plan, step))) continue;
            auto& word = selectedQueues[row.queueInstance.slot / 64u];
            const auto bit = std::uint64_t{1} << (row.queueInstance.slot % 64u);
            if ((word & bit) == 0) { word |= bit; ++selectedSpanCount; }
            break;
        }
    }
    harken::PrivateSelectedQueueFutureSpanPool::BackingPreparation selectedBacking;
    if (selectedSpanCount != 0 && (engine.originalQueueReplacementSpans == nullptr ||
        !engine.originalQueueReplacementSpans->PrepareBacking(selectedSpanCount, &selectedBacking))) {
        plan->result = VN_BACKPRESSURE;
        return false;
    }
    const auto selectedUse = selectedBacking.Use();
    for (std::uint32_t stepIndex = 0;
         stepIndex < plan->stepCount; ++stepIndex) {
        const auto& planned =
            plan->engine->actionStepPlanScratch[stepIndex];
        if (!IsImmediateActionQueueReset(planned)) continue;
        const harken::QueueResetTargetV1 target =
            MakeImmediateActionQueueResetTarget(*plan, planned);
        for (harken::EnginePlayableServiceRow& row :
             plan->engine->playableServices) {
            if (!row.queueMode || !row.queueInstance.Valid()) continue;
            harken::QueueInstanceSnapshot queue{};
            if (!plan->engine->queueInstances.Capture(
                    row.queueInstance, &queue) ||
                !SameImmediateActionQueueTarget(queue, target) ||
                (!row.queueContinuationPrepared && !row.QueuePayload().nativeTransitionPending)) {
                continue;
            }
            if (plan->queueReplacementCount < engine.actionQueueReplacementScratch.size()) {
                auto& replacement = engine.actionQueueReplacementScratch[plan->queueReplacementCount];
                replacement.resetExecuteFrame = planned.deferredFrame == 0
                    ? plan->admittedImmediateFrame : planned.deferredFrame;
                replacement.resetExecutionOrdinal = planned.executionOrdinal;
            }
            if (plan->queueReplacementCount >=
                    plan->engine->actionQueueReplacementScratch.size() ||
                !PrepareImmediateActionQueueReplacement(
                    *plan, row,
                    plan->engine->actionQueueReplacementScratch[
                        plan->queueReplacementCount], &plan->nativeResetScope, &nativeOrder,
                    planned.executionOrdinal,
                    harken::MakeMonitorControlCause(plan->playbackRequest,
                        engine.actionFiringPlanScratch[planned.firingIndex].handle,
                        0, planned.executionOrdinal))) {
                for (std::uint32_t prior =
                         plan->queueReplacementCount;
                     prior-- > 0;) {
                    (void)ReleaseImmediateActionQueueReplacement(
                        *plan->engine,
                        plan->engine->actionQueueReplacementScratch[
                            prior]);
                }
                plan->queueReplacementCount = 0;
                plan->result = VN_BACKPRESSURE;
                return false;
            }
            auto& prepared = engine.actionQueueReplacementScratch[plan->queueReplacementCount];
            plan->continuationResetPrepared = plan->continuationResetPrepared || prepared.oldContinuation != nullptr ||
                prepared.oldPageReceiver != nullptr;
            prepared.resetExecuteFrame = planned.deferredFrame == 0
                ? plan->admittedImmediateFrame : planned.deferredFrame;
            prepared.resetExecutionOrdinal = planned.executionOrdinal;
            ++plan->queueReplacementCount;
        }
    }
    for (std::uint32_t index = 0;
         index < plan->queueReplacementCount; ++index) {
        const auto& replacement =
            plan->engine->actionQueueReplacementScratch[index];
        if (replacement.musicCandidate != nullptr) {
            const auto append = [&](const auto& commands) noexcept {
                if (commands.size() > engine.playLedBatchScratch.size() - plan->queueReplacementCommandCount) return false;
                std::copy(commands.begin(), commands.end(), engine.playLedBatchScratch.begin() + plan->queueReplacementCommandCount);
                plan->queueReplacementCommandCount += static_cast<std::uint32_t>(commands.size());
                return true;
            };
            for (const auto& captured : replacement.musicCandidate->oldTargets)
                if (!append(captured.stop.commands)) return refuseCommands();
            if (!append(replacement.musicCandidate->storage.extraCommands)) return refuseCommands();
            continue;
        }
        if (replacement.sourceControlCount >
            plan->engine->playLedBatchScratch.size() -
                plan->queueReplacementCommandCount) {
            for (std::uint32_t prior = plan->queueReplacementCount;
                 prior-- > 0;) {
                (void)ReleaseImmediateActionQueueReplacement(
                    *plan->engine,
                    plan->engine->actionQueueReplacementScratch[prior]);
            }
            plan->queueReplacementCount = 0;
            plan->result = VN_BACKPRESSURE;
            return false;
        }
        std::copy_n(
            replacement.sourceCommands.begin(),
            replacement.sourceControlCount,
            plan->engine->playLedBatchScratch.begin() +
                plan->queueReplacementCommandCount);
        plan->queueReplacementCommandCount +=
            replacement.sourceControlCount;
        for (std::uint32_t leafIndex = 0;
             leafIndex < replacement.successorLeafCount; ++leafIndex) {
            const auto& prepared =
                replacement.successorStarts[leafIndex];
            if (!prepared.prepared) continue;
            if (!harken::ValidatePreparedTimelineVoiceStartRoutingV1(*plan->engine, prepared) ||
                prepared.commandCount > plan->engine->playLedBatchScratch.size() -
                    plan->queueReplacementCommandCount) {
                for (std::uint32_t prior =
                         plan->queueReplacementCount;
                     prior-- > 0;) {
                    (void)ReleaseImmediateActionQueueReplacement(
                        *plan->engine,
                        plan->engine->actionQueueReplacementScratch[
                            prior]);
                }
                plan->queueReplacementCount = 0;
                plan->result = VN_BACKPRESSURE;
                return false;
            }
            std::copy_n(
                prepared.commands.begin(), prepared.commandCount,
                plan->engine->playLedBatchScratch.begin() +
                    plan->queueReplacementCommandCount);
            plan->queueReplacementCommandCount += prepared.commandCount;
        }
    }
    if (plan->queueReplacementCommandCount != 0 &&
        plan->nativeMusicResetPlaysFirst) {
        if (plan->playCommandCount > engine.actionPlayCommandScratch.size() ||
            plan->queueReplacementCommandCount > engine.actionPlayCommandScratch.size() - plan->playCommandCount)
            return refuseCommands();
        std::copy_n(engine.playLedBatchScratch.begin(), plan->queueReplacementCommandCount,
            engine.actionPlayCommandScratch.begin() + plan->playCommandCount);
        plan->playCommandCount += plan->queueReplacementCommandCount;
    }
    if (plan->queueReplacementCommandCount != 0 &&
        plan->playCount + plan->stopCount == 0) {
        if (!plan->engine->commands.ReserveBatch(
                plan->queueReplacementCommandCount,
                &plan->queueReplacementCommands) ||
            !PrepareVoiceCommandBatch(*plan->engine, &plan->queueReplacementCommands,
                {plan->engine->playLedBatchScratch.data(), plan->queueReplacementCommandCount}, nullptr,
                !plan->prepareActivityAfterSources)) {
            for (std::uint32_t prior = plan->queueReplacementCount;
                 prior-- > 0;) {
                (void)ReleaseImmediateActionQueueReplacement(
                    *plan->engine,
                    plan->engine->actionQueueReplacementScratch[prior]);
            }
            plan->queueReplacementCount = 0;
            plan->queueReplacementCommandCount = 0;
            plan->result = VN_BACKPRESSURE;
            return false;
        }
        plan->queueReplacementCommandsReserved = true;
    }
    plan->result = VN_OK;
    return true;
}

void ReleaseImmediateActionQueueReplacements(
    void* opaque, std::uint32_t count) noexcept {
    auto* plan = static_cast<ImmediateActionPlan*>(opaque);
    if (plan == nullptr || plan->engine == nullptr ||
        count != plan->queueResetCount) {
        return;
    }
    if (plan->queueReplacementCommandsReserved) {
        plan->engine->commands.CancelReservedBatch(&plan->queueReplacementCommands);
        plan->queueReplacementCommandsReserved = false;
    }
    plan->queueReplacementCommandCount = 0;
    if (plan->nativeResetBatchPrepared && !plan->engine->originalQueueReplacementBatch->Close()) {
        // The actual old native capture still owns the shared admission read.
        // Keep every private candidate at its fixed Engine address until it ends.
        plan->engine->originalQueueReplacementAbandonCount = std::max(
            plan->engine->originalQueueReplacementAbandonCount, plan->queueReplacementCount);
        plan->queueReplacementCount = 0;
        plan->nativeResetBatchPrepared = false;
        return;
    }
    plan->nativeResetBatchPrepared = false;
    for (std::uint32_t index = plan->queueReplacementCount;
         index-- > 0;) {
        (void)ReleaseImmediateActionQueueReplacement(
            *plan->engine, plan->engine->actionQueueReplacementScratch[index]);
    }
    plan->queueReplacementCount = 0;
}

bool AcceptImmediateActionNativeQueueResets(ImmediateActionPlan& plan,
    harken::ActionCommitBundle& bundle, harken::LogicCommitSequence* accepted) noexcept {
    if (accepted == nullptr || plan.engine == nullptr ||
        (!plan.nativeResetScope.Valid() && !plan.continuationResetPrepared)) return false;
    auto& engine = *plan.engine;
    if (!plan.materializingDeferred && !plan.originalSingleIssue.Valid() &&
        engine.logicCommits.PrepareIssue(&plan.originalSingleIssue) !=
            harken::LogicCommitCoordinator::IssueStatus::Issued) return false;
    for (std::uint32_t index = 0; index < plan.queueReplacementCount; ++index) {
        auto& scratch = engine.actionQueueReplacementScratch[index];
        if (scratch.musicCandidate != nullptr && !scratch.musicCandidate->CommitPrivate()) return false;
        if (scratch.nativeReplacement.Valid() && !engine.SealOriginalQueueReplacementSource(scratch)) return false;
    }
    plan.queueMusicSelectionCohort = false;
    for (std::uint32_t index = 0; index < plan.queueReplacementCount; ++index)
        plan.queueMusicSelectionCohort |= engine.actionQueueReplacementScratch[index].musicCandidate != nullptr;
    if (plan.queueMusicSelectionCohort &&
        !PrepareQueueMusicSelectionCohort(plan, false, plan.selectionResetCount == 0)) return false;
    std::uint32_t cancellationCount = plan.stopCaptureCount;
    for (std::uint32_t index = 0; index < plan.queueReplacementCount; ++index) {
        const auto* candidate = engine.actionQueueReplacementScratch[index].musicCandidate.get();
        if (candidate == nullptr) continue;
        if (candidate->oldTargets.size() > UINT32_MAX - cancellationCount) return false;
        cancellationCount += static_cast<std::uint32_t>(candidate->oldTargets.size());
    }
    if (!engine.playableInstances.CanBumpScheduleEpochs(cancellationCount)) return false;
    auto& batch = *engine.originalQueueReplacementBatch;
    const bool prepared = plan.claimedResetOrder.Valid()
        ? (plan.nativeResetScope.Valid()
            ? batch.PrepareDeferred(engine.queueInstances, &plan.nativeResetScope, plan.claimedResetOrder)
            : batch.PrepareContinuations(engine.queueInstances, plan.claimedResetOrder))
        : plan.nativeResetScope.Valid()
        ? (plan.materializingDeferred
            ? batch.PrepareDeferred(engine.queueInstances, &plan.nativeResetScope, engine.actionFiringPlanScratch[0].prepared)
            : batch.Prepare(engine.queueInstances, &plan.nativeResetScope, &plan.originalSingleIssue))
        : (plan.materializingDeferred
            ? batch.PrepareContinuations(engine.queueInstances, engine.actionFiringPlanScratch[0].prepared)
            : batch.PrepareContinuations(engine.queueInstances, &plan.originalSingleIssue));
    if (!prepared) return false;
    plan.nativeResetBatchPrepared = true;
    if (batch.Scope().Valid() && !engine.AttachOriginalQueueReplacementBatch(plan.queueReplacementCount)) return false;
    for (std::uint32_t index = 0; index < plan.queueReplacementCount; ++index) {
        auto& scratch = engine.actionQueueReplacementScratch[index];
        if (scratch.musicCandidate != nullptr && scratch.oldPageReceiver != nullptr) {
            for (const auto& captured : scratch.musicCandidate->oldTargets) {
                if (&captured.incoming->queueReceiver == scratch.oldPageReceiver) continue;
                const auto& control = captured.incoming->control;
                if (!batch.AttachPageWithdrawal(captured.incoming->queueReceiver, *scratch.oldPageReceiver,
                        control.fadeStartFrame < control.stopFrame ? 2u : 1u, engine.mixer.BlocksRendered())) return false;
            }
        }
        if (scratch.oldPageReceiver != nullptr && !batch.AttachPage(*scratch.oldPageReceiver, scratch.conditional)) return false;
        if (scratch.oldContinuation != nullptr && (scratch.programBank == nullptr ||
            !batch.AttachContinuation(*scratch.oldContinuation, scratch.programBank->continuationLane,
                scratch.conditional))) return false;
        if ((scratch.oldContinuation != nullptr || scratch.nativeReplacement.Valid()) && scratch.row != nullptr &&
            scratch.row->QueueFiling().queueSuccessorProgramBank != nullptr) {
            const auto* native = scratch.nativeReplacement.Valid()
                ? engine.OriginalQueueConditionalForService(*scratch.row) : nullptr;
            for (auto* suffix = scratch.row->QueueFiling().queueSuccessorProgramBank->chain.following;
                 suffix != nullptr; suffix = suffix->chain.following) {
                const bool attached = scratch.oldContinuation != nullptr
                    ? batch.AttachContinuationWithdrawal(suffix->continuationLane, *scratch.oldContinuation)
                    : native != nullptr && batch.AttachContinuationWithdrawal(suffix->continuationLane, native->projection);
                if (!attached)
                    return false;
            }
        }
    }
    if (!batch.TryAccept(bundle)) return false;
    *accepted = batch.ConsumeAcceptedOrder(plan.materializingDeferred ? nullptr : &plan.consumedIssue);
    for (std::uint32_t index = 0; index < plan.queueReplacementCount; ++index) {
        auto& scratch = engine.actionQueueReplacementScratch[index];
        if (!scratch.nativeReplacement.Valid()) continue;
        auto* holder = engine.OriginalQueueReplacementFor(scratch);
        assert(holder != nullptr && holder->sequence == *accepted);
        holder->resetCause = scratch.resetCause;
        engine.queueInstances.RecordMonitorResetSelection(holder->queue,
            {scratch.resetExecuteFrame, *accepted, scratch.resetExecutionOrdinal}, scratch.resetCause);
        holder->phase = harken::Engine::OriginalQueueReplacementHolder::Phase::Selected;
    }
    return true;
}

void FinishImmediateActionNativeQueueResets(ImmediateActionPlan& plan) noexcept {
    if (!plan.nativeResetBatchPrepared) return;
    // Busy old readers retain the batch in Engine storage until service retries.
    (void)plan.engine->originalQueueReplacementBatch->Close();
    plan.nativeResetBatchPrepared = false;
}

bool CommitNativeImmediateActionQueueReplacement(harken::Engine& engine,
    harken::EngineActionQueueReplacementScratch& scratch,
    harken::LogicCommitSequence sequence) noexcept {
    auto* holder = engine.OriginalQueueReplacementFor(scratch);
    if (holder == nullptr || holder->phase != harken::Engine::OriginalQueueReplacementHolder::Phase::Selected ||
        !holder->physicalPrepared || holder->sequence != sequence || scratch.row == nullptr) return false;
    auto& row = *scratch.row;
    harken::PrivateSelectedQueueFutureSpanPool::ConditionalBacking selected{};
    if (!holder->conditionalReader.Capture(&selected)) return false;
    if (scratch.successorTree != nullptr &&
        !scratch.successorTree->playableTreeExecutor.Commit(engine.playableInstances, sequence)) return false;
    if (!scratch.sameProgramKey) {
        auto* occurrence = harken::Engine::ResolveOriginalSingleOccurrenceCommit(
            &engine, engine.timelineOccurrences, scratch.successorOccurrence);
        if (occurrence == nullptr || !occurrence->Valid()) return false;
        harken::OccurrenceStatePool::ConsumePreparedSingleCompletionCommit(std::move(*occurrence));
        scratch.successorOccurrencePrepared = false;
        if (!CommitPreparedTimelineVoiceStart(engine, &scratch.successorStarts[0], sequence,
                &holder->sourceArmCommit, true, nullptr, &holder->sourceVoiceCommit,
                &holder->sourceEffectCommits)) return false;
    } else if (!CommitPreparedAuthoredStop(engine, scratch.inheritedStop, sequence)) return false;
    if (!ReplaceNestedQueueSuccessorIdentity(engine, scratch)) return false;
    if (auto* oldBank = row.QueueFiling().queueSuccessorProgramBank;
        oldBank != nullptr && oldBank->chain.following != nullptr) {
        if (SameCanonicalDecision(holder->oldSourceDecision, oldBank->chain.following->chain.decision))
            holder->oldSourceDecision = {};
        DetachQueueFollowingChain(row);
    }
    row.QueueFiling().queueDecision = scratch.nativeMemberDecision;
    row.queueSuccessorDecision = scratch.nativeSourceDecision;
    row.QueuePayload().queueTicket = sequence;
    row.QueuePayload().queueSuccessorTicket = scratch.nativeSourceDecision.Valid() ? sequence : 0;
    row.QueueNextState() = scratch.next;
    row.QueueFiling().queueConditional = selected.version;
    row.QueueFiling().queueArmGroup = scratch.armGroup;
    row.QueuePayload().queueSourceArm = {};
    row.QueueFiling().queueSourceControlArmCount = 0;
    row.ClearQueueSourcePrograms();
    row.QueueFiling().queueTransitionGroupArms.Clear();
    row.QueueFiling().queueTransitionGroupArmCount = 0;
    row.QueueFiling().queueTransition = {};
    row.QueueFiling().queueTransitionEndFrame = 0;
    row.QueueFiling().queueSuccessorCompletion = {};
    row.QueueFiling().queueSuccessorSignalOnlyNoOverlap = false;
    row.QueuePayload().queueSuccessorOwner = {};
    row.QueueFiling().queueSuccessorCompositeOwner = {};
    row.QueueFiling().queueSuccessorOccurrence = {};
    row.QueueSuccessorLeaf() = {};
    row.QueueFiling().queueSuccessorArm = {};
    row.QueueFiling().queueSuccessorScheduleBase = row.QueueFiling().queueSuccessorScheduleLeafCount = 0;
    row.QueuePayload().queueSuccessorTailFrames = 0;
    row.QueueFiling().queueSuccessorHasZeroWorkCompletion = false;
    row.QueueFiling().queueSuccessorZeroWorkCompletionFrame = 0;
    row.QueueFiling().queueSuccessorProgramBank = nullptr;
    row.QueueFiling().queueSuccessorPrograms = {};
    row.QueueFiling().queueSameProgramKey = scratch.sameProgramKey;
    row.QueueFiling().queueDecisionCommitted = true;
    row.queueContinuationPrepared = true;
    row.pendingFutureCount = 1;
    if (!scratch.sameProgramKey) {
        const auto& start = scratch.successorStarts[0];
        auto& bank = *scratch.programBank;
        row.QueueFiling().queueSuccessorProgramPlane = scratch.successorProgramPlane;
        row.QueueFiling().queueSuccessorOccurrence = scratch.successorOccurrence;
        row.QueueFiling().queueSuccessorCompletion = scratch.successorCompletion;
        row.QueuePayload().queueSuccessorOwner = scratch.successorOwner;
        auto* member = engine.FindQueueProgramMember(&bank, 0);
        if (member == nullptr || !member->voice.Valid()) return false;
        member->nativeCompletion = scratch.successorCompletion;
        row.QueueSuccessorLeaf() = scratch.successorLeaves[0];
        row.QueueFiling().queueSuccessorArm = start.arm;
        row.QueueFiling().queueMonitorSelection = start.monitorSelection;
        row.QueuePayload().queueSuccessorRenderHandle = start.renderHandle;
        row.QueuePayload().queueSuccessorTailFrames = start.postSourceTailFrames;
        row.QueueFiling().queueTransitionGroupArms[0] = start.arm;
        row.QueueFiling().queueTransitionGroupArmCount = 1;
        auto& schedule = scratch.successorProgramPlane == 0 ? row.schedule : row.QueueFiling().queueSuccessorSchedule;
        schedule = bank.schedules[0];
        bank.groups[0] = scratch.armGroup;
        bank.published = true;
        row.QueueFiling().queueSuccessorProgramBank = &bank;
        row.QueueFiling().queueSuccessorPrograms = {0, 1};
        if (scratch.successorTree != nullptr && row.parentService.Valid() &&
            engine.playableInstances.Classify(row.variableControlNestedQueueSuccessorInstance).kind != harken::PlayableKind::Sound)
            row.QueueFiling().queueSuccessorScheduleLeafCount = 1;
        scratch.programBank = nullptr;
    }
    if (scratch.successorDecision.Valid()) {
        if (!scratch.sameProgramKey && scratch.successorHasContinuation) {
            if (!engine.decisions.CommitPreparedReservation(&scratch.successorDecision, sequence,
                    &row.queueSuccessorDecision)) return false;
            row.QueuePayload().queueSuccessorTicket = sequence;
        } else if (!engine.decisions.CancelPreparedReservation(&scratch.successorDecision)) return false;
    }
    if (!scratch.sameProgramKey)
        PublishMonitorSelection(engine, row.QueueFiling().queueMonitorSelection, row.QueueFiling().queueSuccessorArm,
            row.QueuePayload().queueSuccessorRenderHandle, scratch.resetCause);
    if (scratch.successorTree != nullptr) {
        auto& tree = *scratch.successorTree;
        for (std::uint32_t index = 0; index < tree.frontierServiceCount; ++index) {
            auto* service = engine.ResolvePlayableService(tree.storage.frontierServices[index].service);
            if (service == nullptr || !engine.playablePartitions.Publish(service->partition, service->identity)) return false;
            service->actionPrepared = false;
        }
        if (!tree.playableTreeExecutor.ReleasePublishedOwnership() ||
            (tree.frontierOwnerBatchRegistered && !tree.storage.ownerLedger.Transfer(tree.storage.generation)) ||
            !ResetImmediateActionPlayScratch(engine, &tree)) return false;
        scratch.successorTree = nullptr;
    }
    holder->preparation = nullptr;
    std::destroy_at(&scratch);
    std::construct_at(&scratch);
    return true;
}

void CommitImmediateActionQueueReplacements(
    void* opaque, std::uint32_t count,
    harken::LogicCommitSequence sequence) noexcept {
    auto* plan = static_cast<ImmediateActionPlan*>(opaque);
    if (plan == nullptr || plan->engine == nullptr ||
        count != plan->queueResetCount) {
        return;
    }
    harken::Engine& engine = *plan->engine;
    for (std::uint32_t index = 0;
         index < plan->queueReplacementCount; ++index) {
        auto& scratch =
            engine.actionQueueReplacementScratch[index];
        if (scratch.musicCandidate != nullptr) {
            if (!CommitImmediateActionNativeMusicReplacement(engine, scratch, sequence)) {
                plan->queueReplacementCommitSucceeded = false;
                engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
            }
            continue;
        }
        if (scratch.nativeReplacement.Valid()) {
            if (!CommitNativeImmediateActionQueueReplacement(engine, scratch, sequence)) {
                plan->queueReplacementCommitSucceeded = false;
                engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
            }
            continue;
        }
        harken::EnginePlayableServiceRow& row = *scratch.row;
        const harken::DecisionToken oldDecision = row.QueueFiling().queueDecision;
        const harken::ArmGroupToken oldArmGroup = row.QueueFiling().queueArmGroup;
        const harken::TimelineArmToken oldSuccessorArm =
            row.QueueFiling().queueSuccessorArm;
        const std::uint32_t oldSourceControlCount =
            row.QueueFiling().queueSourceControlArmCount;
        const std::uint32_t oldGroupArmCount =
            row.QueueFiling().queueTransitionGroupArmCount;
        const harken::TimelineArmToken oldSourceArm =
            row.QueuePayload().queueSourceArm;
        const harken::TransitionInstanceToken oldTransition =
            row.QueueFiling().queueTransition;
        const std::uint32_t oldScheduleBase =
            row.QueueFiling().queueSuccessorScheduleBase;
        const std::uint32_t oldScheduleLeafCount =
            row.QueueFiling().queueSuccessorScheduleLeafCount;
        const bool oldSameProgramKey = row.QueueFiling().queueSameProgramKey;
        const bool sameProgramKey = scratch.sameProgramKey;
        const bool continuation = scratch.oldContinuation != nullptr;
        auto* const replacementBank = scratch.programBank;

        harken::DecisionToken replacementDecision{};
        harken::DecisionToken replacementSuccessorDecision{};
        bool ok = scratch.successorTree == nullptr ||
            scratch.successorTree->playableTreeExecutor.Commit(engine.playableInstances, sequence);
        ok = engine.decisions.CommitPreparedReservation(
            &scratch.decision, sequence, &replacementDecision) && ok;
        if (ok && scratch.successorHasContinuation) {
            ok = engine.decisions.CommitPreparedReservation(
                &scratch.successorDecision, sequence,
                &replacementSuccessorDecision);
        }
        const bool compositeCurrent =
            scratch.oldCompletionOwner.kind ==
            harken::CompletionOwnerKind::Composite;
        const bool logicalCurrent =
            scratch.oldCompletionOwner.kind ==
            harken::CompletionOwnerKind::None;
        if (ok && !compositeCurrent && !logicalCurrent && !scratch.retainsOriginalCurrent) {
            ok = engine.timelineOccurrences.ReplaceCompletionOwnerExact(
                row.QueuePayload().queueCurrentOccurrence,
                scratch.oldCompletionOwner,
                scratch.replacementCompletionOwner);
        }
        if (ok && !compositeCurrent && !logicalCurrent && !scratch.retainsOriginalCurrent) {
            ok = engine.ledger.ReplaceCompletionMutationExact(
                scratch.currentLedgerSlot,
                {row.QueuePayload().queueCurrentOccurrence,
                 scratch.oldCompletionOwner},
                {row.QueuePayload().queueCurrentOccurrence,
                 scratch.replacementCompletionOwner});
            if (!ok) {
                (void)engine.timelineOccurrences.
                    ReplaceCompletionOwnerExact(
                        row.QueuePayload().queueCurrentOccurrence,
                        scratch.replacementCompletionOwner,
                        scratch.oldCompletionOwner);
            }
        }
        if (ok) {
            ok = continuation
                ? engine.originalQueueReplacementBatch->CommitContinuation(scratch.conditional, sequence)
                : engine.queueInstances.CommitPreparedConditionalReplacement(&scratch.conditional, sequence) ==
                    harken::QueueResetStatusV1::Ok;
        }
        const bool holdsCurrentDecision = scratch.retainsOriginalCurrent &&
            SameCanonicalDecision(oldDecision, scratch.oldCompletionOwner.singleDecision);
        const bool oldDecisionStopped = holdsCurrentDecision ||
            (scratch.oldDecisionCommitted
                ? engine.decisions.Invalidate(oldDecision) ==
                      harken::DecisionInvalidationDisposition::
                          NewlyInvalidated
                : engine.decisions.Cancel(oldDecision));
        ok = oldDecisionStopped && ok;

        BeginQueueSuccessorAbort(engine, row, ok ? &scratch.resetCause : nullptr);
        ok = ReplaceNestedQueueSuccessorIdentity(engine, scratch) && ok;
        row.queueArrivalDecision = oldDecision;
        row.QueuePayload().queueArrivalArmGroup = oldArmGroup;
        row.QueuePayload().queueArrivalArm = oldSameProgramKey
            ? harken::TimelineArmToken{} : oldSuccessorArm;
        row.QueuePayload().queueArrivalSourceArm = oldSourceArm;
        row.QueuePayload().queueArrivalSourceControlArmCount = oldSourceControlCount;
        row.QueuePayload().queueArrivalTransitionGroupArmCount = oldGroupArmCount;
        row.QueuePayload().queueArrivalTransition = oldTransition;
        row.QueuePayload().queueArrivalScheduleBase = oldScheduleBase;
        row.QueuePayload().queueArrivalScheduleLeafCount = oldSameProgramKey
            ? 0u
            : oldScheduleLeafCount > 1
                  ? oldScheduleLeafCount
                  : oldSuccessorArm.Valid() ? 1u : 0u;
        row.queueArrivalUsesSuccessorStorage = oldScheduleLeafCount > 1;
        row.queueArrivalCleanupStarted = false;
        row.queueArrivalDecisionCancelled =
            !scratch.oldDecisionCommitted;
        row.QueuePayload().queueArrivalCurrentRelease = holdsCurrentDecision ? scratch.retainedCurrentRelease
            : harken::VoiceReleaseObserver{};

        row.QueueFiling().queueDecision = replacementDecision;
        row.queueSuccessorDecision = replacementSuccessorDecision;
        row.QueuePayload().queueTicket = sequence;
        row.QueuePayload().queueSuccessorTicket =
            scratch.successorHasContinuation ? sequence : 0;
        row.QueuePayload().queueCurrentCompletion = scratch.replacementCompletion;
        row.QueueNextState() = scratch.next;
        row.QueueFiling().queueConditional.version = scratch.next.version;
        row.QueueFiling().queueArmGroup = scratch.armGroup;
        row.QueuePayload().queueSourceArm = {};
        row.QueueFiling().queueSourceControlArmCount = 0;
        row.ClearQueueSourcePrograms();
        row.QueueFiling().queueTransitionGroupArms.Clear();
        row.QueueFiling().queueTransitionGroupArmCount = 0;
        row.QueueFiling().queueTransition = {};
        row.QueueFiling().queueTransitionEndFrame = 0;
        row.queueSuccessorDecision = replacementSuccessorDecision;
        row.QueueFiling().queueSuccessorCompletion = {};
        row.QueueFiling().queueSuccessorSignalOnlyNoOverlap = false;
        row.QueuePayload().queueSuccessorOwner = {};
        row.QueueFiling().queueSuccessorCompositeOwner = {};
        row.QueueFiling().queueSuccessorOccurrence = {};
        row.QueueSuccessorLeaf() = {};
        row.QueueFiling().queueSuccessorArm = {};
        row.QueueFiling().queueSuccessorScheduleBase = 0;
        row.QueueFiling().queueSuccessorScheduleLeafCount = 0;
        row.QueuePayload().queueSuccessorTailFrames = 0;
        row.QueueFiling().queueSuccessorHasZeroWorkCompletion =
            scratch.successorHasZeroWorkCompletion;
        row.QueueFiling().queueSuccessorZeroWorkCompletionFrame =
            scratch.successorZeroWorkCompletionFrame;
        row.QueueFiling().queueSameProgramKey = sameProgramKey;
        row.QueueFiling().queueDecisionCommitted = sameProgramKey;
        row.queueContinuationPrepared = true;
        row.pendingFutureCount = 1;

        if (!sameProgramKey) {
            for (std::uint32_t sourceIndex = 0;
                 sourceIndex < scratch.sourceControlCount;
                 ++sourceIndex) {
                ok = engine.timelineArms.CommitPrepared(
                         scratch.sourceArms[sourceIndex]) &&
                     ok;
            }
            ok = engine.timelineOccurrences.CommitPreparedAcquire(
                     scratch.successorOccurrence) &&
                 ok;
            scratch.successorOccurrencePrepared = false;
            for (std::uint32_t leafIndex = 0;
                 leafIndex < scratch.successorLeafCount; ++leafIndex) {
                if (scratch.successorLeafCount > 1 &&
                    scratch.successorHasContinuation) {
                    ok = engine.timelineOccurrences.CommitPreparedAcquire(
                             scratch.successorLeafOccurrences[leafIndex]) &&
                         ok;
                }
                ok = CommitPreparedTimelineVoiceStart(
                         engine, &scratch.successorStarts[leafIndex], sequence) &&
                     ok;
            }
            if (scratch.successorHasContinuation &&
                scratch.successorLeafCount > 1) {
                ok = engine.compositeCompletionOwners.CommitPrepared(
                         scratch.successorCompositeOwner,
                         engine.timelineOccurrences) ==
                         harken::CompositeCompletionAcquireStatus::Ok &&
                     ok;
                for (std::uint32_t leafIndex = 0;
                     leafIndex < scratch.successorLeafCount;
                     ++leafIndex) {
                    const harken::VoiceLedger::RenderOwner renderOwner =
                        engine.ledger.OwnerForRender(
                            scratch.successorStarts[leafIndex].
                                renderHandle);
                    ok = renderOwner.live &&
                         engine.ledger.BindCompletionMutation(
                             renderOwner.ledgerSlot,
                             {scratch.successorLeafOccurrences[leafIndex],
                              scratch.successorLeafCompletions[
                                  leafIndex].owner}) &&
                         ok;
                }
            } else if (scratch.successorHasContinuation &&
                       scratch.successorLeafCount != 0) {
                const harken::VoiceLedger::RenderOwner renderOwner =
                    engine.ledger.OwnerForRender(
                        scratch.successorStarts[0].renderHandle);
                ok = engine.timelineOccurrences.TryPinCompletionOwner(
                         scratch.successorOccurrence,
                         scratch.successorOwner) &&
                     renderOwner.live &&
                     engine.ledger.BindCompletionMutation(
                         renderOwner.ledgerSlot,
                         {scratch.successorOccurrence,
                          scratch.successorOwner}) &&
                     ok;
            }

            row.QueueFiling().queueSuccessorProgramPlane =
                scratch.successorProgramPlane;
            auto& bank = *scratch.programBank;
            ok = StampQueueProgramBank(bank, sequence) && ok;
            const auto targetPrograms = harken::EngineQueueProgramRange{
                scratch.sourceControlCount, scratch.successorLeafCount}.Resolve(&bank);
            if (targetPrograms.size() != scratch.successorLeafCount) {
                ok = false;
            } else if (scratch.successorLeafCount > 1 ||
                (scratch.successorTree != nullptr && row.parentService.Valid() && scratch.successorLeafCount != 0 &&
                 engine.playableInstances.Classify(row.variableControlNestedQueueSuccessorInstance).kind !=
                     harken::PlayableKind::Sound)) {
                const PlayableStorageBases bases = StorageBasesForRow(engine, row);
                const std::size_t endpointBase = bases.endpoint;
                if (endpointBase > UINT32_MAX ||
                    endpointBase + scratch.successorLeafCount >
                        engine.PlayableEndpointCount()) {
                    ok = false;
                } else {
                    for (std::uint32_t leafIndex = 0;
                         leafIndex < scratch.successorLeafCount;
                         ++leafIndex) {
                        engine.FindQueueProgramMember(&bank, scratch.sourceControlCount + leafIndex)->
                            monitorSelection = scratch.successorStarts[leafIndex].monitorSelection;
                    }
                    row.QueueFiling().queueSuccessorScheduleBase =
                        static_cast<std::uint32_t>(endpointBase);
                    row.QueueFiling().queueSuccessorScheduleLeafCount =
                        scratch.successorLeafCount;
                    row.QueueFiling().queueSuccessorCompositeOwner =
                        scratch.successorCompositeOwner;
                    scratch.successorCompositeOwner = {};
                }
            }
            if (scratch.successorLeafCount != 0 && !targetPrograms.empty()) {
                harken::TimelineProgramView& successorRuntime =
                    row.QueueFiling().queueSuccessorProgramPlane == 0
                        ? row.runtimeProgram
                        : row.QueueRuntimeViews().queueSuccessorRuntimeProgram;
                harken::ProgramView& successorSchedule =
                    row.QueueFiling().queueSuccessorProgramPlane == 0
                        ? row.schedule
                        : row.QueueFiling().queueSuccessorSchedule;
                successorSchedule = scratch.successorLeafCount == 1
                    ? targetPrograms[0] : bank.aggregateSchedules[0];
                successorRuntime = *successorSchedule.runtimeProgram.program;
            }

            row.QueueFiling().queueSuccessorOccurrence = scratch.successorOccurrence;
            if (scratch.successorLeafCount != 0) {
                row.QueueSuccessorLeaf() = scratch.successorLeaves[0];
                row.QueueFiling().queueSuccessorArm = scratch.successorStarts[0].arm;
                row.QueueFiling().queueMonitorSelection = scratch.successorStarts[0].monitorSelection;
                row.QueuePayload().queueSuccessorRenderHandle =
                    scratch.successorStarts[0].renderHandle;
                row.QueuePayload().preparedTerminalRender =
                    scratch.terminalSound ? scratch.successorStarts[0].renderHandle : 0;
                row.QueuePayload().queueSuccessorTailFrames =
                    scratch.successorStarts[0].postSourceTailFrames;
            }
            if (scratch.successorLeafCount == 1) {
                row.QueueFiling().queueSuccessorCompletion =
                    scratch.successorCompletion;
                row.QueuePayload().queueSuccessorOwner = scratch.successorOwner;
                if (auto* member = engine.FindQueueProgramMember(&bank, scratch.sourceControlCount))
                    member->nativeCompletion = scratch.successorCompletion;
            }
            if (scratch.sourceControlCount != 0) {
                if (BindQueueSourcePrograms(row, bank, 0, 0,
                        scratch.sourceControlCount, scratch.sourceEventCount)) {
                    for (std::uint32_t sourceIndex = 0;
                         sourceIndex < scratch.sourceControlCount; ++sourceIndex) {
                        row.QueueFiling().queueTransitionGroupArms[sourceIndex] = scratch.sourceArms[sourceIndex];
                    }
                    const auto aggregateIndex = scratch.successorLeafCount != 0 ? 1u : 0u;
                    row.QueueFiling().queueSourceSchedule = bank.aggregateSchedules[aggregateIndex];
                    row.QueueRuntimeViews().queueSourceRuntimeProgram = *row.QueueFiling().queueSourceSchedule.runtimeProgram.program;
                    row.QueuePayload().queueSourceArm = scratch.sourceArms[0];
                } else {
                    ok = false;
                }
            }
            for (std::uint32_t leafIndex = 0;
                 leafIndex < scratch.successorLeafCount; ++leafIndex) {
                row.QueueFiling().queueTransitionGroupArms[
                    scratch.sourceControlCount + leafIndex] =
                    scratch.successorStarts[leafIndex].arm;
            }
            row.QueueFiling().queueSourceControlArmCount =
                scratch.sourceControlCount;
            row.QueueFiling().queueTransitionGroupArmCount =
                scratch.sourceControlCount +
                scratch.successorLeafCount;
            row.QueueFiling().queueTransition = scratch.transition;
            row.QueueFiling().queueTransitionEndFrame = scratch.transition.Valid()
                ? scratch.transitionEndFrame
                : 0;
            scratch.transition = {};

            bank.groups[0] = row.QueueFiling().queueArmGroup;
            bank.transition = row.QueueFiling().queueTransition;
            if (!continuation && scratch.sourceControlCount + scratch.successorLeafCount != 0) {
                ok = engine.timelinePool.CommitPreparedTransactionBatch(
                         &scratch.transactions, sequence) &&
                     ok;
            }
            bank.published = true;
            row.QueueFiling().queueSuccessorProgramBank = &bank;
            row.QueueFiling().queueSuccessorPrograms = {scratch.sourceControlCount, scratch.successorLeafCount};
            scratch.programBank = nullptr;
        }

        if (continuation) {
            if (replacementBank == nullptr) ok = false;
            else {
                const auto lane = replacementBank->continuationLane.Handle();
                row.QueuePayload().queuePreparedPages = {lane.slot + 1u, lane.generation};
                replacementBank->groups[0] = row.QueueFiling().queueArmGroup;
                replacementBank->published = true;
                row.QueueFiling().queueSuccessorProgramBank = replacementBank;
                scratch.programBank = nullptr;
            }
        }

        harken::DecisionParticipantRef participant{};
        participant.kind =
            harken::DecisionParticipantKind::QueueInstance;
        participant.slot = row.queueInstance.slot;
        participant.generation = row.queueInstance.generation;
        harken::DecisionCommitPayload payload{};
        payload.participants = &participant;
        payload.participantCount = 1;
        payload.pages = row.QueuePayload().queuePreparedPages;
        payload.armGroup = row.QueueFiling().queueArmGroup;
        if (sameProgramKey) {
            ok = CommitPreparedAuthoredStop(engine, scratch.inheritedStop, sequence) && ok;
            ok = engine.decisions.Commit(replacementDecision, payload) && ok;
        } else if (continuation && scratch.sourceControlCount == 0 && scratch.successorLeafCount == 1 &&
            !row.queueParentInstance.Valid() && !row.variableControlInstance.Valid() &&
            harken::IsBoundKnownCompletionPredicate(row.QueuePayload().queueCurrentCompletion) &&
            !row.QueuePayload().queueCurrentCompositeOwner.Valid() && replacementBank != nullptr &&
            replacementBank->programCount == 1 && replacementBank->eventCount == 1) {
            // The accepted replacement uses the same real Source-install publication
            // as an ordinary continuation, including when Current ends in the next block.
            ok = engine.originalSourceSubmissions.PrepareContinuationPublication(row.QueueFiling().queueSuccessorArm,
                engine.preparedVoiceCommandBatchProof, engine.armGroups, row.QueueFiling().queueArmGroup,
                replacementBank->continuationLane) && ok;
            ok = engine.decisions.Commit(replacementDecision, payload) && ok;
            row.QueueFiling().queueDecisionCommitted = ok;
        }
        for (std::uint16_t sliceIndex = 0;
             sliceIndex < scratch.groupSliceCount; ++sliceIndex) {
            ok = engine.timelinePool.
                     CommitPreparedScheduleGroupSliceReplacement(
                         &scratch.groupSlices[sliceIndex]) &&
                 ok;
        }
        scratch.groupSliceCount = 0;
        scratch.armGroup = {};
        if (scratch.successorTree != nullptr) {
            auto& tree = *scratch.successorTree;
            for (std::uint32_t serviceIndex = 0; serviceIndex < tree.frontierServiceCount; ++serviceIndex) {
                auto* service = engine.ResolvePlayableService(tree.storage.frontierServices[serviceIndex].service);
                if (service == nullptr || !engine.playablePartitions.Publish(service->partition, service->identity)) ok = false;
                else service->actionPrepared = false;
            }
            ok = tree.playableTreeExecutor.ReleasePublishedOwnership() && ok;
            if (tree.frontierOwnerBatchRegistered) ok = tree.storage.ownerLedger.Transfer(tree.storage.generation) && ok;
            ok = ResetImmediateActionPlayScratch(engine, scratch.successorTree) && ok;
            scratch.successorTree = nullptr;
        }
        std::destroy_at(&scratch);
        std::construct_at(&scratch);
        if (!ok) {
            plan->queueReplacementCommitSucceeded = false;
engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
        }
    }
    if (!plan->queueMusicSelectionCohort) plan->queueReplacementCount = 0;
}

bool ServiceReplacedOriginalQueueSource(harken::Engine& engine,
    harken::Engine::OriginalQueueReplacementHolder& holder, std::uint64_t completed) noexcept {
    const auto& future = holder.oldFuture;
    if (!holder.oldSourceAborted) {
        const auto owner = future.queueSuccessorCompletion.owner;
        if (!future.queueSameProgramKey && future.queueSuccessorArm.Valid()) {
            const auto render = (static_cast<std::uint64_t>(future.queueSuccessorArm.renderGeneration) << 32) |
                future.queueSuccessorArm.renderSlot;
            const auto ledger = engine.ledger.OwnerForRender(render);
            if (owner.kind != harken::CompletionOwnerKind::None) {
                if (!holder.oldLedgerCleared) {
                    if (ledger.live && !engine.ledger.ClearCompletionMutationExact(ledger.ledgerSlot,
                            {future.queueSuccessorOccurrence, owner})) return false;
                    holder.oldLedgerCleared = true;
                }
                if (!holder.oldOccurrenceCleared) {
                    if (!engine.timelineOccurrences.ClearCompletionOwnerExact(future.queueSuccessorOccurrence, owner) &&
                        !engine.timelineOccurrences.RollbackCompletionOwnerPinExact(future.queueSuccessorOccurrence, owner))
                        return false;
                    holder.oldOccurrenceCleared = true;
                }
            }
            if (!AbortTimelineArm(engine, future.queueSuccessorArm, &holder.resetCause)) return false;
        }
        if (future.queueArmGroup.Valid()) (void)engine.armGroups.BeginRetire(future.queueArmGroup);
        holder.oldSourceAborted = true;
    }
    if (holder.oldSourceDecision.Valid()) {
        if (!TransferDecisionRetirement(engine, holder.oldSourceDecision, true)) return false;
        holder.oldSourceDecision = {};
    }
    if (holder.oldSourceOccurrence.generation != 0)
        (void)TryReleaseOccurrenceAfterFence(engine, holder.oldSourceOccurrence, completed);
    harken::ArmGroupSnapshot oldGroup{};
    if (future.queueArmGroup.Valid() && engine.armGroups.Capture(future.queueArmGroup, &oldGroup) &&
        !engine.armGroups.Reclaim(future.queueArmGroup, completed)) return false;
    return holder.oldSourceOccurrence.generation == 0;
}

bool BindNativeQueueReplacementSource(harken::Engine& engine,
    harken::Engine::OriginalQueueReplacementHolder& holder,
    harken::EnginePlayableServiceRow& row) noexcept {
    if (row.QueueFiling().queueSameProgramKey) return true;
    auto* bank = row.QueueFiling().queueSuccessorProgramBank;
    const auto arm = row.QueueFiling().queueSuccessorArm;
    harken::QueueInstanceTable::OriginalConditionalInitialClockBinding clock{};
    harken::TimelineArmObservation observed{};
    if (!holder.clock.CaptureInitialBinding(&clock) || bank == nullptr || !holder.bankRetention.Valid() ||
        bank->programCount != 1 || bank->aggregateCount != 1 ||
        !engine.timelineArms.Observe(arm, &observed) || observed.state != harken::ArmState::Armed ||
        observed.armedCompletionSequence == 0 || clock.anchorFrame > UINT64_MAX - holder.relativeFrame) return false;
    const auto start = clock.anchorFrame + holder.relativeFrame;
    const auto* source = engine.originalSourceSubmissions.Find(arm);
    const auto* core = engine.timelineArms.RowAt(arm.slot);
    const auto* voice = engine.voices.Resolve(row.QueuePayload().queueSuccessorRenderHandle);
    harken::EngineTimelineVoiceInstallIdentity installation{};
    harken::VoiceReleaseObserver release{};
    const auto& schedule = bank->schedules[0];
    if (source == nullptr || core == nullptr || core->originalSourceSubmission != source ||
        !harken::OriginalSourceSubmissionRegistry::SameToken(source->Token(), arm)) return false;
    if (voice == nullptr || !voice->timelineGated || voice->timelineArmSlot != arm.slot ||
        voice->timelineArmGeneration != arm.generation) return false;
    if (!engine.CaptureTimelineVoiceInstallIdentity(row.QueuePayload().queueSuccessorRenderHandle, &installation) ||
        installation.rootInstance != row.rootInstance ||
        !harken::OriginalSourceSubmissionRegistry::SameToken(installation.startArm, arm)) return false;
    // The prepared bank retains the original release observer. Its native Voice
    // has already moved to the audio owner, where a new observer cannot be issued.
    release = bank->releaseObservers[0];
    if (!release.Valid() || engine.voices.ReleaseObserved(release) ||
        installation.releaseObserver.slot != release.slot || installation.releaseObserver.targetSequence != release.targetSequence)
        return false;
    if (schedule.runtimeProgram.program == nullptr || schedule.eventCount != 1 || schedule.events == nullptr ||
        schedule.events[0].frameOffsetFromEntry != 0 || schedule.runtimeProgram.program->payloadCount != 1 ||
        schedule.runtimeProgram.program->payloads[0].kind != harken::TimelineEventKind::Start) return false;
    if (!(schedule.runtimeProgram.program->payloads[0].target == installation.target)) return false;
    if (core->programGeneration != schedule.runtimeProgram.programGeneration) return false;
    if (core->memberIndex != 0 || !harken::Engine::SameOriginalSingleArm(schedule.armToken, arm)) return false;
    if (holder.sourceClockBound) return installation.onsetFrame == start;
    if (installation.onsetFrame != schedule.entryAnchorFrame ||
        row.QueueFiling().queueSuccessorCompletion.absoluteLogicalStartFrame != installation.onsetFrame) return false;
    harken::KnownCompletionPredicateV1 completion{};
    if (!harken::ReanchorKnownCompletionBeforePublication(row.QueueFiling().queueSuccessorCompletion, start, &completion) ||
        !engine.timelineArms.BindPendingImmediateStart(arm, start, start) ||
        !engine.armGroups.Acknowledge(row.QueueFiling().queueArmGroup, arm, observed.armedCompletionSequence)) return false;
    bank->schedules[0].entryAnchorFrame = start;
    bank->aggregateSchedules[0].entryAnchorFrame = start;
    auto& mirror = row.QueueFiling().queueSuccessorProgramPlane == 0 ? row.schedule : row.QueueFiling().queueSuccessorSchedule;
    mirror.entryAnchorFrame = start;
    engine.timelineVoiceInstallIdentities[arm.renderSlot].onsetFrame = start;
    row.QueueFiling().queueSuccessorCompletion = completion;
    if (auto* member = engine.FindQueueProgramMember(bank, 0)) {
        member->startFrame = start;
        member->nativeCompletion = completion;
    }
    holder.sourceClockBound = true;
    return true;
}

void ServiceNativeQueueReplacements(harken::Engine& engine, std::uint64_t completed) noexcept {
    RetireNativeQueueResetStopLanes(engine, completed);
    const bool batchClosed = engine.originalQueueReplacementBatch == nullptr ||
        engine.originalQueueReplacementBatch->Close();
    if (batchClosed) {
        while (engine.originalQueueReplacementAbandonCount != 0) {
            auto& scratch = engine.actionQueueReplacementScratch[engine.originalQueueReplacementAbandonCount - 1u];
            if (!ReleaseImmediateActionQueueReplacement(engine, scratch)) break;
            --engine.originalQueueReplacementAbandonCount;
        }
    }
    if (engine.originalQueueReplacementCount == 0) return;
    for (std::uint32_t index = 0; index < engine.originalQueueReplacementHolders.size(); ++index) {
        auto& holder = engine.originalQueueReplacementHolders[index];
        using Phase = harken::Engine::OriginalQueueReplacementHolder::Phase;
        if (holder.phase < Phase::Selected) continue;
        if (auto* activation = engine.decisions.ResolveFrontierActivation(holder.decisions[0]);
            activation != nullptr) {
            harken::FrontierActivationReceipt receipt{};
            (void)engine.decisions.ReconcileFrontierActivation(holder.decisions[0], holder.entry, completed, &receipt);
        }
        if (holder.phase == Phase::Retiring) {
            (void)ServiceReplacedOriginalQueueSource(engine, holder, completed);
            (void)engine.RetireOriginalQueueReplacementCalendar(holder, completed);
            continue;
        }
        auto* row = engine.ResolvePlayableService(holder.service);
        if (row == nullptr) { engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE); continue; }
        const auto* original = engine.OriginalQueueConditionalForService(*row);
        harken::QueueInstanceTable::OriginalConditionalLaneClockState nativeState{};
        if (holder.phase == Phase::Selected && row->phase == harken::EnginePlayableStartPhase::Cancelling) {
            harken::QueueInstanceSnapshot actual{};
            if (engine.queueInstances.Capture(holder.queue, &actual) && actual.pendingVersion != 0 &&
                row->QueueFiling().queueConditional.version == actual.pendingVersion &&
                SameCanonicalDecision(row->QueueFiling().queueDecision, holder.decisions[1]))
                (void)engine.queueInstances.RetireConditionalForAbort(holder.queue,
                    row->QueueFiling().queueConditional, holder.decisions[1]);
        }
        if (holder.phase == Phase::Retiring ||
            (holder.clock.CaptureState(&nativeState) &&
             nativeState == harken::QueueInstanceTable::OriginalConditionalLaneClockState::Retired)) {
            const auto currentDecision = holder.current.OriginalCurrentSingleDecision();
            if (currentDecision.Valid() && !TransferDecisionRetirement(engine, currentDecision, false)) continue;
            if (original != nullptr)
                (void)engine.originalQueueConditionalHolders[index].projection.TryRetireNativeConditional(engine.decisions, completed);
            (void)ServiceReplacedOriginalQueueSource(engine, holder, completed);
            (void)engine.RetireOriginalQueueReplacementCalendar(holder, completed);
            continue;
        }
        harken::QueueInstanceTable::OriginalConditionalInitialClockBinding clock{};
        if (holder.phase == Phase::Selected) {
            if (original == nullptr || !holder.clock.CaptureInitialBinding(&clock)) continue;
            // Actual first filing completed before the old Source is cancelled.
            // The original C0 receipt remains live until this selected C1 ends.
            (void)engine.originalQueueConditionalHolders[index].projection.TryRetireNativeConditional(
                engine.decisions, completed);
            (void)ServiceReplacedOriginalQueueSource(engine, holder, completed);
            if (!BindNativeQueueReplacementSource(engine, holder, *row) ||
                !engine.BindOriginalQueueReplacementCalendar(holder)) continue;
            if (!holder.calendarPinned) {
                if (!holder.calendar.PinPrivate(engine.timelineArms, engine.decisions,
                        engine.config.maxScheduleGroupHeadersPerPage)) continue;
                holder.calendarPinned = true;
            }
            if (!PublishNativeQueueResetStops(engine, holder, *row, completed)) continue;
            if (!row->QueueFiling().queueSameProgramKey && !holder.sourceArmPublished) {
                harken::SchedulePageGroupView member{};
                if (!engine.timelinePool.ResolveScheduleGroupSliceProducer(holder.groups[1], &member) ||
                    member.frontier == nullptr || member.lease == nullptr ||
                    !engine.timelineArms.BindFrontierAdmission(row->QueueFiling().queueSuccessorArm, *member.frontier, *member.lease) ||
                    !engine.timelineArms.Publish(row->QueueFiling().queueSuccessorArm)) continue;
                holder.sourceArmPublished = true;
            }
            if (!holder.calendar.PublishSelected()) continue;
            holder.phase = Phase::Published;
        }
        if (original != nullptr && original->initialGroup != nullptr) {
            (void)engine.originalQueueConditionalHolders[index].projection.TryRetireNativeConditional(
                engine.decisions, completed);
            harken::SchedulePageGroupView current{};
            harken::FrontierActivationReceipt receipt{};
            if (engine.timelinePool.ResolveScheduleGroupSliceProducer(original->initialGroup->Identity(), &current) &&
                current.frontier != nullptr &&
                engine.decisions.ReconcileFrontierActivation(current.frontier->entry.coordinator,
                    current.frontier->entry, completed, &receipt) && receipt.outcome == harken::FrontierReceiptOutcome::Applied) {
                row->queueTimingFinalized = true;
                row->queueTimingPending = false;
            }
        }
        (void)ServiceReplacedOriginalQueueSource(engine, holder, completed);
        (void)engine.RetireOriginalQueueReplacementCalendar(holder, completed);
    }
}

bool ReserveImmediateActionQueueResets(void* opaque,
                                       std::uint32_t count) noexcept {
    auto* plan = static_cast<ImmediateActionPlan*>(opaque);
    if (plan == nullptr || plan->engine == nullptr ||
        count != plan->queueResetCount) {
        return false;
    }
    std::uint32_t preparedCount = 0;
    for (std::uint32_t index = 0; index < plan->stepCount; ++index) {
        const auto& planned = plan->engine->actionStepPlanScratch[index];
        if (!IsImmediateActionQueueReset(planned)) continue;
        auto& queues = plan->engine->queueInstances;
        const auto target = MakeImmediateActionQueueResetTarget(*plan, planned);
        const auto frame = planned.deferredFrame == 0 ? plan->admittedImmediateFrame : planned.deferredFrame;
        const auto status = plan->nativeResetScope.Valid()
            ? queues.PrepareResetRemainder(target, plan->nativeResetScope,
                &plan->engine->actionQueueResetScratch[index], frame, planned.executionOrdinal)
            : queues.PrepareReset(target, &plan->engine->actionQueueResetScratch[index],
                frame, planned.executionOrdinal);
        if (status != harken::QueueResetStatusV1::Ok) {
            for (std::uint32_t prior = index; prior-- > 0;) {
                (void)plan->engine->queueInstances.CancelPreparedReset(
                    &plan->engine->actionQueueResetScratch[prior]);
            }
            plan->result = MapQueueResetStatus(status);
            return false;
        }
        ++preparedCount;
    }
    if (preparedCount != count) {
        for (std::uint32_t index = plan->stepCount; index-- > 0;) {
            (void)plan->engine->queueInstances.CancelPreparedReset(
                &plan->engine->actionQueueResetScratch[index]);
        }
        plan->result = VN_DEVICE_ERROR;
        return false;
    }
    plan->result = VN_OK;
    return true;
}

void ReleaseImmediateActionQueueResets(void* opaque,
                                       std::uint32_t count) noexcept {
    auto* plan = static_cast<ImmediateActionPlan*>(opaque);
    if (plan == nullptr || plan->engine == nullptr ||
        count != plan->queueResetCount) {
        return;
    }
    for (std::uint32_t index = plan->stepCount; index-- > 0;) {
        (void)plan->engine->queueInstances.CancelPreparedReset(
            &plan->engine->actionQueueResetScratch[index]);
    }
}

void CommitImmediateActionQueueResets(
    void* opaque, std::uint32_t count,
    harken::LogicCommitSequence sequence) noexcept {
    auto* plan = static_cast<ImmediateActionPlan*>(opaque);
    if (plan == nullptr || plan->engine == nullptr ||
        count != plan->queueResetCount) {
        return;
    }
    for (std::uint32_t index = 0; index < plan->stepCount; ++index) {
        const harken::QueueResetStatusV1 status =
            plan->engine->queueInstances.CommitPreparedReset(
                &plan->engine->actionQueueResetScratch[index], sequence, UINT64_MAX,
                harken::MakeMonitorControlCause(plan->playbackRequest,
                    plan->engine->actionFiringPlanScratch[plan->engine->actionStepPlanScratch[index].firingIndex].handle,
                    0, plan->engine->actionStepPlanScratch[index].executionOrdinal));
        if (status != harken::QueueResetStatusV1::Ok &&
            plan->engine->actionQueueResetScratch[index].Valid()) {
            plan->engine->RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
        }
    }
}

bool ReserveImmediateActionQueueCheckpointResets(
    void* opaque, std::uint32_t count) noexcept {
    auto* plan = static_cast<ImmediateActionPlan*>(opaque);
    if (plan == nullptr || plan->engine == nullptr ||
        count != plan->queueResetCount) {
        return false;
    }
    std::uint32_t preparedCount = 0;
    for (std::uint32_t index = 0; index < plan->stepCount; ++index) {
        const auto& planned = plan->engine->actionStepPlanScratch[index];
        if (!IsImmediateActionQueueReset(planned)) continue;
        const harken::QueueCheckpointKey key = harken::MakeQueueCheckpointResetKey(
            *plan->engine,
            MakeImmediateActionQueueResetTarget(*plan, planned));
        const harken::QueueResetStatusV1 status =
            plan->engine->queueCheckpoints.PrepareReset(
                key,
                &plan->engine->actionQueueCheckpointResetScratch[index]);
        if (status != harken::QueueResetStatusV1::Ok) {
            for (std::uint32_t prior = index; prior-- > 0;) {
                (void)plan->engine->queueCheckpoints.CancelPreparedReset(
                    &plan->engine
                         ->actionQueueCheckpointResetScratch[prior]);
            }
            plan->result = MapQueueResetStatus(status);
            return false;
        }
        const bool noInstanceState =
            plan->engine->actionQueueResetScratch[index].Idempotent();
        const bool noCheckpointState =
            plan->engine->actionQueueCheckpointResetScratch[index]
                .Idempotent();
        if (noInstanceState && noCheckpointState && !planned.initialQueueResetApplied && plan->claimedResetOrder.Valid()) {
            plan->claimedResetNoOp = plan->queueReplacementCount == 0;
        } else if (noInstanceState && noCheckpointState && !planned.initialQueueResetApplied) {
            const auto& firing =
                plan->engine
                    ->actionFiringPlanScratch[planned.firingIndex];
            const harken::ActionFiringStepResult result =
                MakeImmediateActionStepResult(
                    *plan, planned, harken::ActionStepState::NoOp);
            if (!plan->engine->actionFirings.SetPreparedStep(
                    firing.prepared, planned.step->authoredEventIndex,
                    result)) {
                (void)plan->engine->queueCheckpoints.CancelPreparedReset(
                    &plan->engine
                         ->actionQueueCheckpointResetScratch[index]);
                for (std::uint32_t prior = index; prior-- > 0;) {
                    (void)plan->engine->queueCheckpoints.CancelPreparedReset(
                        &plan->engine
                             ->actionQueueCheckpointResetScratch[prior]);
                }
                plan->result = VN_DEVICE_ERROR;
                return false;
            }
        }
        ++preparedCount;
    }
    if (preparedCount != count) {
        for (std::uint32_t index = plan->stepCount; index-- > 0;) {
            (void)plan->engine->queueCheckpoints.CancelPreparedReset(
                &plan->engine->actionQueueCheckpointResetScratch[index]);
        }
        plan->result = VN_DEVICE_ERROR;
        return false;
    }
    plan->result = VN_OK;
    return true;
}

void ReleaseImmediateActionQueueCheckpointResets(
    void* opaque, std::uint32_t count) noexcept {
    auto* plan = static_cast<ImmediateActionPlan*>(opaque);
    if (plan == nullptr || plan->engine == nullptr ||
        count != plan->queueResetCount) {
        return;
    }
    for (std::uint32_t index = plan->stepCount; index-- > 0;) {
        (void)plan->engine->queueCheckpoints.CancelPreparedReset(
            &plan->engine->actionQueueCheckpointResetScratch[index]);
    }
}

void CommitImmediateActionQueueCheckpointResets(
    void* opaque, std::uint32_t count,
    harken::LogicCommitSequence sequence) noexcept {
    auto* plan = static_cast<ImmediateActionPlan*>(opaque);
    if (plan == nullptr || plan->engine == nullptr ||
        count != plan->queueResetCount) {
        return;
    }
    for (std::uint32_t index = 0; index < plan->stepCount; ++index) {
        const harken::QueueResetStatusV1 status =
            plan->engine->queueCheckpoints.CommitPreparedReset(
                &plan->engine->actionQueueCheckpointResetScratch[index],
                sequence);
        if (status != harken::QueueResetStatusV1::Ok &&
            plan->engine->actionQueueCheckpointResetScratch[index].Valid()) {
            plan->engine->RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
        }
    }
}

} // namespace harken_api
