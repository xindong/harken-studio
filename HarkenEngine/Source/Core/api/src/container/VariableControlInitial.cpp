#include <harken/Harken.h>
#if HARKEN_ENGINE_DEV
#include <harken/HarkenDevelopment.h>
#endif

#include "../Engine.h"
#include "../playback/ChildHandoff.h"
#include "../container/RandomSequencePlayback.h"
#include "../BusBindingSourceStamp.h"
#include "../CallbackByteSource.h"
#include "../EngineNativeBackingEnvelope.h"
#include <map>
#include <optional>
#include "../RealDeviceInitStage.h"
#include "../ActionAdmission.h"
#include "../PackVariablePublication.h"
#include "../MonitorSeam.h"
#include "../MonitorRequestObservation.h"
#include "../RemoteSeam.h"
#include "../PlayableRuntime.h"
#include "../TopologySlotPlan.h"
#include "../HarkenApiInternal.h"
#include "../TimelineCapacityOverrideForTest.h"
#include "../PrivateVcPageCohortFaultForTest.h"
#include "harken/core/ClockKernel.h"
#include "harken/core/CurrentWorldArtifact.h"
#include "harken/core/CurrentWorldCodec.h"
#include "harken/core/detail/CurrentWorldValidation.h"
#include "harken/core/LogicAllocCheckpoint.h"
#include "harken/core/AllocGuard.h"
#include "harken/core/MediaContentRevision.h"
#include "harken/core/PcmRegistration.h"
#include "harken/core/PlayablePropertyCut.h"
#include "harken/core/TimelineRuntimeInstall.h"
#include "harken/core/VariableControlGrid.h"
#include "harken/abi/TimelineStopContract.h"
#include "harken/core/MonitorLifecycleSink.h"
#include "harken/core/Utf8Path.h"
#include "harken/core/MonitorLifecycleSink.h"
#include "harken/media/PackFormat.h"
#include "harken/media/PackLogicImage.h"
#include "harken/media/ExternalMediaRoot.h"
#include "../ResidentPackDirectory.h"
#include "../TraceRuntimeMediaSource.h"
#include "harken/media/CanonicalAttenuationFingerprint.h"
#include "harken/core/PackComposition.h"
#include "harken/core/PlayablePropertyRuntime.h"
#include "harken/BusDefinitionFingerprintValue.h"
#include "harken/render/DynamicRoute.h"
#include "harken/render/BusActivityPlan.h"
#include "harken/core/ResamplerAdvance.h"
#include "harken/core/PackReadinessContract.h"
#include "harken/render/BuiltinEffects.h"
#include "harken/render/EffectRegistry.h"
#include "harken/dsp/GainRamp.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <mutex>
#include <thread>
#include "harken/core/StreamServiceWake.h"
#include <array>
#include <bit>
#include <cassert>
#include <cmath>
#include <cstddef>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <limits>
#include <memory>
#include <new>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <tuple>
#include <type_traits>
#include <utility>
#include <vector>
#include <map>

#include "../action/ActionStop.h"
#include "../action/EntryOwnership.h"
#include "ContainerSelection.h"
#include "QueueContinuation.h"
#include "QueuePreparation.h"
#include "QueueResources.h"
#include "VariableControlInitial.h"
#include "VariableControlPlayback.h"
#include "../playback/PlaybackCancellation.h"
#include "../playback/PlaybackOperations.h"
#include "../playback/PlaybackPreparation.h"
#include "../playback/PlaybackRetirement.h"
#include "../playback/PlaybackTemplates.h"
#include "../playback/PlaybackTypes.h"
#include "../playback/StartPublication.h"
#include "../playback/VoicePublication.h"

namespace harken_api {

bool CancelPreparedVariableControlInitial(
    harken::Engine& engine,
    harken::EngineActionPlayScratch* scratch,
    const ImmediateActionPlan* plan,
    ImmediateActionReleaseWait* wait) noexcept {
    if (scratch == nullptr || !scratch->variableControl) return false;
    if (scratch->storage.phase == harken::EngineFrontierAttemptPhase::PublishedGroupReclaim) return false;
    ReleasePreparedTimelineVoiceProofs(*scratch);
    // A native factory can fail before its parent invokes the child owner.
    // Seal and retire shared admissions before any child or Source is released.
    if (scratch->initialNativeForestOwner.Valid() &&
        (!SealNativeEntryPrivateOwner(engine, *scratch) ||
         !CancelNativeEntryForestAdmissions(engine, *scratch))) return false;
    if (!CancelVariableScheduleChildren(engine, *scratch)) return false;
    if (!WithdrawUnpublishedSourceLoansBeforeExposure(engine, *scratch)) return false;
    if (!CancelPrivateInitialVcPageCohort(engine, *scratch)) return false;
    if (!BeginCancellingFrontierAttempt(engine, *scratch)) return false;
    if (scratch->storage.deferredContainerOwner.active &&
        engine.forceActionVariableControlDeferredCleanupPendingOnceForTest) {
        engine.forceActionVariableControlDeferredCleanupPendingOnceForTest = false;
        if (wait != nullptr) *wait = ImmediateActionReleaseWait::DeferredContainerCleanup;
        return false;
    }
    if (!BeginVariableControlPrivateRollback(engine, *scratch)) return false;
    if (scratch->packLeaseOrigin ==
            harken::EngineActionPlayScratch::PackLeaseProvenance::DeferredRecordBorrowed &&
        !scratch->storage.deferredContainerOwner.active) {
        engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
        return false;
    }
    if (scratch->storage.variableControlRollbackStage ==
        harken::EngineActionPlayStorage::VariableControlRollbackStage::ParentReleased)
        return FinishVariableControlPrivateRollback(engine, *scratch, plan);
    if (scratch->frontierOwnerLedgerComplete)
        return CancelLedgerOwnedVariableControlInitial(engine, *scratch, plan, wait);
    if (scratch->frontierOwnerBatchRegistered &&
        !scratch->storage.ownerLedger.Cancel(scratch->storage.generation)) return false;
    if (!CancelInitialVariableControlArmGroups(engine, *scratch)) return false;
    bool ok = true;
    if (scratch->queueInitialResourcesPrepared) {
        if (!CancelPreparedActionResourceOwner(&scratch->actionResourceOwnerContext) ||
            !CancelPreparedQueueCompletionBindings(engine, *scratch)) return false;
        for (std::uint32_t index = scratch->queueSuccessorVoiceStartCount; index-- > 0;) {
            if (!RollbackCommittedTimelineVoiceStart(engine, &scratch->queueSuccessorVoiceStarts[index])) return false;
        }
        if (scratch->queueSuccessorCompositeOwnerPrepared) {
            if (!engine.compositeCompletionOwners.CancelPrepared(scratch->queueSuccessorCompositeOwner)) return false;
            scratch->queueSuccessorCompositeOwnerPrepared = false;
            scratch->queueSuccessorCompositeOwner = {};
        }
        for (std::uint32_t index = scratch->queueSuccessorLeafOccurrenceCount; index-- > 0;) {
            auto context = harken::EngineActionPlayScratch::PreparedOccurrenceOwnerContext{
                &engine.timelineOccurrences, &scratch->queueSuccessorLeafOccurrences[index],
                &scratch->queueSuccessorLeafOccurrencesPrepared[index]};
            if (!CancelPreparedOccurrenceOwner(&context)) return false;
        }
        auto successorContext = harken::EngineActionPlayScratch::PreparedOccurrenceOwnerContext{
            &engine.timelineOccurrences, &scratch->queueSuccessorOccurrence, &scratch->queueSuccessorOccurrencePrepared};
        if (!CancelPreparedOccurrenceOwner(&successorContext)) return false;
        if (scratch->queueSuccessorDecision.Valid() &&
            !engine.decisions.CancelPreparedReservation(&scratch->queueSuccessorDecision)) return false;
    }
    for (std::uint32_t index = scratch->voiceStartCount; index-- > 0;) {
        if (scratch->voiceStarts[index].prepared) {
            ok = CancelPreparedTimelineVoiceStart(
                     engine, &scratch->voiceStarts[index]) &&
                 ok;
        }
    }
    if (scratch->queueCurrentOccurrencePrepared) {
        const bool cancelled = engine.timelineOccurrences.CancelPreparedAcquire(scratch->queueCurrentOccurrence);
        if (cancelled) scratch->queueCurrentOccurrencePrepared = false;
        ok = cancelled && ok;
    }
    if (scratch->queueDecision.Valid()) {
        ok = engine.decisions.CancelPreparedReservation(&scratch->queueDecision) && ok;
    }
    if (scratch->queueInstance.Valid()) {
        ok = engine.CancelOriginalQueueAcquire(
                 &scratch->queueInstance) &&
             ok;
    }
    if (scratch->queueParentInstance.Valid()) {
        ok = engine.CancelOriginalQueueAcquire(
                 &scratch->queueParentInstance) &&
             ok;
    }
    for (std::uint32_t index = scratch->selectionPlayCount; index-- > 0;) {
        if (scratch->selectionPlays[index].Valid()) {
            ok = engine.selectionMemory.CancelPreparedPlay(
                     &scratch->selectionPlays[index]) ==
                     harken::SelectionMemoryStatusV1::Ok &&
                 ok;
        }
    }
    if (!ok || !engine.ClosePendingVariableGroupsForAttempt(scratch->storage)) return false;
    if (!scratch->variableControlTreeTokensAdopted) {
        for (std::uint32_t index = scratch->variableControlChildCount;
             index-- > 0;) {
            if (scratch->storage.variableControlScheduleOwned[index] == 0 &&
                scratch->variableControlChildren[index].Valid()) {
                ok = engine.playableInstances.CancelPrepared(
                         &scratch->variableControlChildren[index]) &&
                     ok;
            }
        }
    }
    for (std::uint32_t index =
             scratch->variableControlNestedVariableControlCount;
         index-- > 0;) {
        auto& continuous = scratch->storage.nestedContinuousDecisions[index];
        if (continuous.Valid())
            ok = engine.decisions.CancelPreparedReservation(&continuous) && ok;
        if (scratch->variableControlNestedDecisions[index].Valid()) {
            ok = engine.decisions.CancelPreparedReservation(
                     &scratch->variableControlNestedDecisions[index]) &&
                 ok;
        }
        if (scratch->variableControlNestedVariableControls[index].Valid()) {
            ok = engine.variableControlInstances.CancelPreparedAcquire(
                     &scratch->variableControlNestedVariableControls[index]) &&
                 ok;
        }
    }
    if (!scratch->variableControlTreeTokensAdopted) {
        for (std::uint32_t index = scratch->variableControlContainerRowCount;
             index-- > 0;) {
            if (scratch->variableControlContainerRows[index].Valid()) {
                ok = engine.containerPlayback.Cancel(
                         &scratch->variableControlContainerRows[index]) &&
                     ok;
            }
        }
    }
    if (!scratch->variableControlOuterTreeTokensAdopted) {
        if (scratch->variableControlOuterContainerRow.Valid()) {
            ok = engine.containerPlayback.Cancel(
                     &scratch->variableControlOuterContainerRow) &&
                 ok;
        }
        for (std::uint32_t index = scratch->variableControlOuterPathContainerRowCount;
             index-- > 0;) {
            if (scratch->variableControlOuterPathContainerRows[index].Valid()) {
                ok = engine.containerPlayback.Cancel(
                         &scratch->variableControlOuterPathContainerRows[index]) &&
                     ok;
            }
        }
    }
    if (!scratch->variableControlTreeTokensAdopted) {
        for (std::uint32_t index = scratch->variableControlLeafChildCount;
             index-- > 0;) {
            if (scratch->variableControlLeafChildren[index].Valid()) {
                ok = engine.playableInstances.CancelPrepared(
                         &scratch->variableControlLeafChildren[index]) &&
                     ok;
            }
        }
    }
    if (!scratch->variableControlTreeTokensAdopted &&
        scratch->variableControlNestedQueueSuccessor.Valid()) {
        ok = engine.playableInstances.CancelPrepared(
                 &scratch->variableControlNestedQueueSuccessor) &&
             ok;
    }
    if (!scratch->variableControlTreeTokensAdopted &&
        scratch->instance.Valid() &&
        (scratch->variableControlParentInstance != 0 && !scratch->variableControlExternalRootOwned)) {
        if (scratch->variableControlControllerRow.Valid()) {
            ok = engine.containerPlayback.Cancel(&scratch->variableControlControllerRow) && ok;
        }
        ok = engine.playableInstances.CancelPrepared(&scratch->instance) &&
             ok;
    }
    if (!scratch->variableControlOuterTreeTokensAdopted &&
        scratch->variableControlOuterRoot.Valid()) {
        ok = engine.playableInstances.CancelPrepared(
                 &scratch->variableControlOuterRoot) &&
             ok;
    }
    if (!scratch->variableControlOuterTreeTokensAdopted) {
        for (std::uint32_t index = scratch->variableControlOuterPathChildCount;
             index-- > 0;) {
            if (scratch->variableControlOuterPathChildren[index].Valid()) {
                ok = engine.playableInstances.CancelPrepared(
                         &scratch->variableControlOuterPathChildren[index]) &&
                     ok;
            }
        }
    }
    // A continuation can have reserved ordinary wrappers in the executor
    // before the variable-control factory adopts its own subtree.
    const auto& tree = scratch->playableTreeExecutor;
    const bool continuationOwnsTree = scratch->continuationExecution &&
        (tree.InstanceReservationCount() != 0 || tree.ContainerReservationCount() != 0 ||
         tree.OwnerTokenCount() != 0);
    if (scratch->variableControlTreeTokensAdopted ||
        scratch->variableControlOuterTreeTokensAdopted || continuationOwnsTree ||
        ((scratch->variableControlParentInstance == 0 || scratch->variableControlExternalRootOwned) &&
         (scratch->storage.schedulePreparedRoot != nullptr ? scratch->storage.schedulePreparedRoot->Valid() : scratch->instance.Valid()))) {
        const bool treeCancelled = scratch->playableTreeExecutor.Cancel(engine.playableInstances);
        ok = treeCancelled && ok;
        if (treeCancelled) {
            scratch->variableControlTreeTokensAdopted = false;
            scratch->variableControlOuterTreeTokensAdopted = false;
        }
    }
    if (scratch->variableControlControllerRow.Valid()) {
        ok = engine.containerPlayback.Cancel(&scratch->variableControlControllerRow) && ok;
    }
    if (scratch->variableControlContinuousDecision.Valid()) {
        ok = engine.decisions.CancelPreparedReservation(
                 &scratch->variableControlContinuousDecision) &&
             ok;
    }
    if (scratch->variableControlDiscreteDecision.Valid()) {
        ok = engine.decisions.CancelPreparedReservation(
                 &scratch->variableControlDiscreteDecision) &&
             ok;
    }
    // The parent VC token is the last owner released. Descendant playable,
    // container, nested-VC, and queue resources may still use its authority
    // while they are being cancelled.
    if (scratch->variableControlInstance.Valid()) {
        ok = engine.variableControlInstances.CancelPreparedAcquire(
                 &scratch->variableControlInstance) &&
             ok;
    }
    if (scratch->row != nullptr) {
        if (!ok) return false;
        if (!DetachVariableControlPrivateRollbackEdges(engine, *scratch)) return false;
        if (!ReleaseVariableControlRollbackNestedServices(engine, *scratch)) return false;
        if (!ReleaseCancelledFrontierServices(engine, *scratch)) return false;
        const auto reset = ResetPlayableStartRow(engine, *scratch->row, scratch);
        if (reset != PlayableStartResetResult::Released) {
            if (reset == PlayableStartResetResult::Deferred && wait != nullptr)
                *wait = ImmediateActionReleaseWait::DeferredContainerCleanup;
            return false;
        }
        scratch->row = nullptr;
    } else if (!ok || !ReleaseVariableControlRollbackNestedServices(engine, *scratch)) {
        return false;
    }
    scratch->storage.variableControlRollbackStage =
        harken::EngineActionPlayStorage::VariableControlRollbackStage::ParentReleased;
    return FinishVariableControlPrivateRollback(engine, *scratch, plan);
}

bool RollbackCommittedVariableControlInitial(
    harken::Engine& engine,
    harken::EngineActionPlayScratch* scratch,
    const ImmediateActionPlan* plan,
    ImmediateActionReleaseWait* wait) noexcept {
    if (scratch == nullptr) return false;
    if (scratch->storage.phase == harken::EngineFrontierAttemptPhase::PublishedGroupReclaim) return false;
    ReleasePreparedTimelineVoiceProofs(*scratch);
    if (scratch->initialNativeForestOwner.Valid() &&
        (!SealNativeEntryPrivateOwner(engine, *scratch) ||
         !CancelNativeEntryForestAdmissions(engine, *scratch))) return false;
    if (!CancelVariableScheduleChildren(engine, *scratch)) return false;
    if (!CancelPrivateInitialVcPageCohort(engine, *scratch)) return false;
    if (!BeginCancellingFrontierAttempt(engine, *scratch)) return false;
    if (!BeginVariableControlPrivateRollback(engine, *scratch)) return false;
    if (scratch->packLeaseOrigin ==
            harken::EngineActionPlayScratch::PackLeaseProvenance::DeferredRecordBorrowed &&
        !scratch->storage.deferredContainerOwner.active) {
        engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
        return false;
    }
    if (scratch->storage.variableControlRollbackStage ==
        harken::EngineActionPlayStorage::VariableControlRollbackStage::ParentReleased)
        return FinishVariableControlPrivateRollback(engine, *scratch, nullptr);
    if (scratch->row == nullptr) return false;
    if (scratch->frontierOwnerLedgerComplete)
        return CancelLedgerOwnedVariableControlInitial(engine, *scratch, plan, wait);
    if (scratch->frontierOwnerBatchRegistered &&
        !scratch->storage.ownerLedger.Cancel(scratch->storage.generation)) return false;
    harken::EnginePlayableServiceRow& row = *scratch->row;
    auto& queueRow = row;
    bool ok = true;
    if (scratch->queueInitialResourcesPrepared &&
        (scratch->variableControlTreeTokensAdopted || scratch->playableTreeExecutor.Committed())) {
        while (scratch->variableControlInitialCommittedSliceCount != 0) {
            auto& slice = scratch->variableControlInitialCommittedSlices[
                scratch->variableControlInitialCommittedSliceCount - 1u];
            if (!engine.timelinePool.RollbackCommittedScheduleGroupSlice(&slice)) return false;
            --scratch->variableControlInitialCommittedSliceCount;
        }
        for (auto* group : {&row.variableControlDiscreteArmGroup, &row.variableControlContinuousArmGroup}) {
            if (!group->Valid()) continue;
            if (!engine.armGroups.CancelBeforePublication(*group)) return false;
            *group = {};
        }
        if (!CancelPreparedActionResourceOwner(&scratch->actionResourceOwnerContext) ||
            !CancelPreparedQueueCompletionBindings(engine, *scratch) ||
            !engine.ClosePendingVariableGroupsForAttempt(scratch->storage) ||
            !scratch->playableTreeExecutor.RollbackCommitted(engine.playableInstances)) return false;
        scratch->variableControlTreeTokensAdopted = false;
        scratch->variableControlOuterTreeTokensAdopted = false;
        if (&queueRow != &row) {
            const auto reset = ResetPlayableStartRow(engine, queueRow);
            if (reset != PlayableStartResetResult::Released) {
                if (reset == PlayableStartResetResult::Deferred && wait != nullptr)
                    *wait = ImmediateActionReleaseWait::DeferredContainerCleanup;
                return false;
            }
        }
        if (!DetachVariableControlPrivateRollbackEdges(engine, *scratch) ||
            !ReleaseVariableControlRollbackNestedServices(engine, *scratch)) return false;
        const auto reset = ResetPlayableStartRow(engine, row, scratch);
        if (reset != PlayableStartResetResult::Released) {
            if (reset == PlayableStartResetResult::Deferred && wait != nullptr)
                *wait = ImmediateActionReleaseWait::DeferredContainerCleanup;
            return false;
        }
        scratch->row = nullptr;
        scratch->storage.variableControlRollbackStage =
            harken::EngineActionPlayStorage::VariableControlRollbackStage::ParentReleased;
        return FinishVariableControlPrivateRollback(engine, *scratch, nullptr);
    }
    if (scratch->queueInitialResourcesPrepared &&
        (!CancelPreparedActionResourceOwner(&scratch->actionResourceOwnerContext) ||
         !CancelPreparedQueueCompletionBindings(engine, *scratch))) return false;
    const std::uint64_t observedAudioSequence = engine.mixer.BlocksRendered();
    const auto rollbackTransferredDecision =
        [&](harken::DecisionToken& token, bool committed) noexcept {
            if (!token.Valid()) {
                return true;
            }
            if (!TransferDecisionRetirement(engine, token, !committed)) return false;
            token = {};
            return true;
        };
    // A commit failure may leave a later prepared token untouched while an
    // earlier owner has already become live. Unwind every prepared or live
    // descendant before releasing the parent VariableControl reservation.
    if (scratch->queueConditional.Valid()) {
        ok = engine.queueInstances.CancelPreparedConditional(
                 &scratch->queueConditional) &&
             ok;
    }
    if (scratch->queueInstance.Valid()) {
        const bool cancelled = engine.CancelOriginalQueueAcquire(
            &scratch->queueInstance);
        if (cancelled) queueRow.queueInstance = {};
        ok = cancelled && ok;
    }
    if (scratch->queueDecision.Valid()) {
        const bool cancelled = engine.decisions.CancelPreparedReservation(
            &scratch->queueDecision);
        if (cancelled) queueRow.QueueFiling().queueDecision = {};
        ok = cancelled && ok;
    }
    if (!scratch->queueDecision.Valid() && queueRow.QueueFiling().queueDecision.Valid()) {
        ok = rollbackTransferredDecision(
                 queueRow.QueueFiling().queueDecision, queueRow.QueueFiling().queueDecisionCommitted) &&
             ok;
    }
    if (scratch->queueSuccessorDecision.Valid()) {
        const bool cancelled = engine.decisions.CancelPreparedReservation(
            &scratch->queueSuccessorDecision);
        if (cancelled) queueRow.queueSuccessorDecision = {};
        ok = cancelled && ok;
    }
    if (!scratch->queueSuccessorDecision.Valid() &&
        queueRow.queueSuccessorDecision.Valid()) {
        ok = rollbackTransferredDecision(queueRow.queueSuccessorDecision, false) &&
             ok;
    }
    for (std::uint32_t index = scratch->selectionPlayCount; index-- > 0;) {
        if (scratch->selectionPlays[index].Valid()) {
            ok = engine.selectionMemory.CancelPreparedPlay(
                     &scratch->selectionPlays[index]) ==
                     harken::SelectionMemoryStatusV1::Ok &&
                 ok;
        }
    }
    if (!scratch->variableControlTreeTokensAdopted) {
        for (std::uint32_t index = scratch->variableControlLeafChildCount;
             index-- > 0;) {
            if (scratch->variableControlLeafChildren[index].Valid()) {
                ok = engine.playableInstances.CancelPrepared(
                         &scratch->variableControlLeafChildren[index]) &&
                     ok;
            }
        }
    }
    if (!scratch->variableControlTreeTokensAdopted) {
        for (std::uint32_t index = scratch->variableControlChildCount;
             index-- > 0;) {
            if (scratch->storage.variableControlScheduleOwned[index] == 0 &&
                scratch->variableControlChildren[index].Valid()) {
                ok = engine.playableInstances.CancelPrepared(
                         &scratch->variableControlChildren[index]) &&
                     ok;
            }
        }
    }
    for (std::uint32_t index =
             scratch->variableControlNestedVariableControlCount;
         index-- > 0;) {
        auto& continuous = scratch->storage.nestedContinuousDecisions[index];
        if (continuous.Valid())
            ok = engine.decisions.CancelPreparedReservation(&continuous) && ok;
        if (scratch->variableControlNestedDecisions[index].Valid()) {
            ok = engine.decisions.CancelPreparedReservation(
                     &scratch->variableControlNestedDecisions[index]) &&
                 ok;
        }
        if (scratch->variableControlNestedVariableControls[index].Valid()) {
            ok = engine.variableControlInstances.CancelPreparedAcquire(
                     &scratch->variableControlNestedVariableControls[index]) &&
                 ok;
        }
    }
    if (!scratch->variableControlTreeTokensAdopted) {
        for (std::uint32_t index = scratch->variableControlContainerRowCount;
             index-- > 0;) {
            if (scratch->variableControlContainerRows[index].Valid()) {
                ok = engine.containerPlayback.Cancel(
                         &scratch->variableControlContainerRows[index]) &&
                     ok;
            }
        }
    }
    if (!scratch->variableControlOuterTreeTokensAdopted) {
        if (scratch->variableControlOuterContainerRow.Valid()) {
            ok = engine.containerPlayback.Cancel(
                     &scratch->variableControlOuterContainerRow) &&
                 ok;
        }
        for (std::uint32_t index = scratch->variableControlOuterPathContainerRowCount;
             index-- > 0;) {
            if (scratch->variableControlOuterPathContainerRows[index].Valid()) {
                ok = engine.containerPlayback.Cancel(
                         &scratch->variableControlOuterPathContainerRows[index]) &&
                     ok;
            }
        }
    }
    if (!scratch->variableControlTreeTokensAdopted &&
        scratch->variableControlNestedQueueSuccessor.Valid()) {
        ok = engine.playableInstances.CancelPrepared(
                 &scratch->variableControlNestedQueueSuccessor) &&
             ok;
    }
    if (!scratch->variableControlTreeTokensAdopted &&
        scratch->instance.Valid() &&
        (scratch->variableControlParentInstance != 0 && !scratch->variableControlExternalRootOwned)) {
        ok = engine.playableInstances.CancelPrepared(&scratch->instance) &&
             ok;
    }
    if (!scratch->variableControlOuterTreeTokensAdopted &&
        scratch->variableControlOuterRoot.Valid()) {
        ok = engine.playableInstances.CancelPrepared(
                 &scratch->variableControlOuterRoot) &&
             ok;
    }
    if (!scratch->variableControlOuterTreeTokensAdopted) {
        for (std::uint32_t index = scratch->variableControlOuterPathChildCount;
             index-- > 0;) {
            if (scratch->variableControlOuterPathChildren[index].Valid()) {
                ok = engine.playableInstances.CancelPrepared(
                         &scratch->variableControlOuterPathChildren[index]) &&
                     ok;
            }
        }
    }
    if (!ok || !engine.ClosePendingVariableGroupsForAttempt(scratch->storage)) return false;
    if (scratch->variableControlTreeTokensAdopted ||
        scratch->variableControlOuterTreeTokensAdopted) {
        const bool released = scratch->playableTreeExecutor.Committed()
            ? scratch->playableTreeExecutor.RollbackCommitted(
                  engine.playableInstances)
            : scratch->playableTreeExecutor.Cancel(
                  engine.playableInstances);
        ok = released && ok;
        scratch->variableControlTreeTokensAdopted = false;
        scratch->variableControlOuterTreeTokensAdopted = false;
    }
    if (scratch->variableControlInstance.Valid()) {
        const bool cancelled = engine.variableControlInstances.CancelPreparedAcquire(
            &scratch->variableControlInstance);
        if (cancelled) row.variableControlInstance = {};
        ok = cancelled && ok;
    }
    if (!scratch->variableControlInstance.Valid() &&
        row.variableControlInstance.Valid()) {
        if (!row.variableControlDiscreteDecisionCommitted &&
            row.variableControlDiscreteDecision.Valid()) {
            (void)engine.variableControlInstances.CancelSide(
                row.variableControlInstance,
                harken::VariableControlSide::Discrete,
                row.variableControlDiscreteDecision);
        }
        if (!row.variableControlContinuousDecisionCommitted &&
            row.variableControlContinuousDecision.Valid()) {
            (void)engine.variableControlInstances.CancelSide(
                row.variableControlInstance,
                harken::VariableControlSide::Continuous,
                row.variableControlContinuousDecision);
        }
        const bool released = engine.variableControlInstances.Release(
            row.variableControlInstance);
        if (released) row.variableControlInstance = {};
        ok = released && ok;
    }
    if (scratch->variableControlContinuousDecision.Valid()) {
        const bool cancelled = engine.decisions.CancelPreparedReservation(
            &scratch->variableControlContinuousDecision);
        if (cancelled) row.variableControlContinuousDecision = {};
        ok = cancelled && ok;
    }
    if (!scratch->variableControlContinuousDecision.Valid() &&
        row.variableControlContinuousDecision.Valid()) {
        ok = rollbackTransferredDecision(
                 row.variableControlContinuousDecision,
                 row.variableControlContinuousDecisionCommitted) &&
             ok;
    }
    if (scratch->variableControlDiscreteDecision.Valid()) {
        const bool cancelled = engine.decisions.CancelPreparedReservation(
            &scratch->variableControlDiscreteDecision);
        if (cancelled) row.variableControlDiscreteDecision = {};
        ok = cancelled && ok;
    }
    if (!scratch->variableControlDiscreteDecision.Valid() &&
        row.variableControlDiscreteDecision.Valid()) {
        ok = rollbackTransferredDecision(
                 row.variableControlDiscreteDecision,
                 row.variableControlDiscreteDecisionCommitted) &&
             ok;
    }

    const auto clearLedgerMutation = [&](std::uint32_t ledgerSlot,
                                         const harken::OccurrenceToken& occurrence,
                                         const harken::CompletionOwnerRef& owner) {
        harken::CompletionMutationBinding captured{};
        if (!engine.ledger.CaptureCompletionMutationForSlot(
                ledgerSlot, &captured)) {
            return true;
        }
        return engine.ledger.ClearCompletionMutationExact(
            ledgerSlot, {occurrence, owner});
    };
    const auto clearCompositeMutations =
        [&](harken::CompositeCompletionOwnerToken owner,
            std::uint32_t mutationCount, const auto& voiceStarts,
            bool prepared) {
            if (!owner.Valid() || mutationCount == 0) return true;
            bool cleared = true;
            for (std::uint32_t index = 0; index < mutationCount; ++index) {
                harken::KnownScheduleLeafV1 leaf{};
                const bool captured = prepared
                    ? engine.compositeCompletionOwners.CapturePreparedLeaf(
                          owner, index, &leaf)
                    : engine.compositeCompletionOwners.CaptureLeaf(
                          owner, index, &leaf);
                if (!captured || index >= voiceStarts.size() ||
                    !clearLedgerMutation(voiceStarts[index].ledgerSlot,
                                         leaf.occurrence,
                                         leaf.predicate.owner)) {
                    cleared = false;
                }
            }
            return cleared;
        };
    if (scratch->queueCurrentCompositeOwner.Valid()) {
        ok = clearCompositeMutations(
                 scratch->queueCurrentCompositeOwner,
                 scratch->queueCompletionMutationCount,
                 scratch->voiceStarts,
                 scratch->queueCurrentCompositeOwnerPrepared) &&
             ok;
    } else if (scratch->queueCompletionMutationCount != 0 &&
               queueRow.QueuePayload().queueCurrentOccurrence.generation != 0 &&
               scratch->voiceStartCount != 0) {
        ok = clearLedgerMutation(
                 scratch->voiceStarts[0].ledgerSlot,
                 queueRow.QueuePayload().queueCurrentOccurrence,
                 scratch->queueCurrentOwner) &&
             ok;
    }
    if (scratch->queueSuccessorCompositeOwner.Valid()) {
        ok = clearCompositeMutations(
                 scratch->queueSuccessorCompositeOwner,
                 scratch->queueSuccessorCompletionMutationCount,
                 scratch->queueSuccessorVoiceStarts,
                 scratch->queueSuccessorCompositeOwnerPrepared) &&
             ok;
    } else if (scratch->queueSuccessorCompletionMutationCount != 0 &&
               queueRow.QueueFiling().queueSuccessorOccurrence.generation != 0 &&
               scratch->queueSuccessorVoiceStartCount != 0) {
        ok = clearLedgerMutation(
                 scratch->queueSuccessorVoiceStarts[0].ledgerSlot,
                 queueRow.QueueFiling().queueSuccessorOccurrence,
                 scratch->queueSuccessorOwner) &&
             ok;
    }
    if (scratch->queueCompletionOwnerPinned &&
        queueRow.QueuePayload().queueCurrentOccurrence.generation != 0) {
        ok = engine.timelineOccurrences.RollbackCompletionOwnerPinExact(
                 queueRow.QueuePayload().queueCurrentOccurrence, scratch->queueCurrentOwner) &&
             ok;
        scratch->queueCompletionOwnerPinned = false;
    }
    if (scratch->queueSuccessorCompletionOwnerPinned &&
        queueRow.QueueFiling().queueSuccessorOccurrence.generation != 0) {
        ok = engine.timelineOccurrences.RollbackCompletionOwnerPinExact(
                 queueRow.QueueFiling().queueSuccessorOccurrence, scratch->queueSuccessorOwner) &&
             ok;
        scratch->queueSuccessorCompletionOwnerPinned = false;
    }
    // Completion mutations refer to the committed voice ledger slots, so
    // unwind voice ownership only after those bindings and owner pins clear.
    for (std::uint32_t index = scratch->voiceStartCount; index-- > 0;) {
        ok = RollbackCommittedTimelineVoiceStart(
                 engine, &scratch->voiceStarts[index]) &&
             ok;
    }
    for (std::uint32_t index = scratch->queueSuccessorVoiceStartCount;
         index-- > 0;) {
        ok = RollbackCommittedTimelineVoiceStart(
                 engine, &scratch->queueSuccessorVoiceStarts[index]) &&
             ok;
    }
    const auto releaseCompositeOwner =
        [&](harken::CompositeCompletionOwnerToken& owner,
            bool prepared) {
            if (!owner.Valid()) return true;
            bool released = prepared
                ? engine.compositeCompletionOwners.CancelPrepared(owner)
                : engine.compositeCompletionOwners.RollbackBeforePublication(
                      owner, engine.timelineOccurrences);
            if (!released && !prepared) {
                released = engine.compositeCompletionOwners.Release(
                    owner, engine.timelineOccurrences, observedAudioSequence);
            }
            owner = {};
            return released;
        };
    if (scratch->queueCurrentCompositeOwner.Valid()) {
        ok = releaseCompositeOwner(
                 scratch->queueCurrentCompositeOwner,
                 scratch->queueCurrentCompositeOwnerPrepared) &&
             ok;
        scratch->queueCurrentCompositeOwnerPrepared = false;
        queueRow.QueuePayload().queueCurrentCompositeOwner = {};
    }
    if (scratch->queueSuccessorCompositeOwner.Valid()) {
        ok = releaseCompositeOwner(
                 scratch->queueSuccessorCompositeOwner,
                 scratch->queueSuccessorCompositeOwnerPrepared) &&
             ok;
        scratch->queueSuccessorCompositeOwnerPrepared = false;
        queueRow.QueueFiling().queueSuccessorCompositeOwner = {};
    }

    std::array<harken::OccurrenceToken,
               2u * harken::kMaxKnownScheduleLeaves + 2u>
        releasedOccurrences{};
    std::uint32_t releasedOccurrenceCount = 0;
    const auto releaseOccurrence = [&](harken::OccurrenceToken& token) {
        if (token.generation == 0) return true;
        for (std::uint32_t index = 0; index < releasedOccurrenceCount;
             ++index) {
            if (releasedOccurrences[index].slot == token.slot &&
                releasedOccurrences[index].generation == token.generation) {
                token = {};
                return true;
            }
        }
        if (engine.timelineOccurrences.CancelPreparedAcquire(token)) {
            if (releasedOccurrenceCount < releasedOccurrences.size()) {
                releasedOccurrences[releasedOccurrenceCount++] = token;
            }
            token = {};
            return true;
        }
        if (engine.timelineOccurrences.StageOf(token) ==
            harken::OccurrenceStage::Free) {
            token = {};
            return true;
        }
        const harken::OccurrenceToken original = token;
        const bool released = TryReleaseOccurrenceAfterFence(
            engine, token, observedAudioSequence);
        if (released && releasedOccurrenceCount < releasedOccurrences.size()) {
            releasedOccurrences[releasedOccurrenceCount++] = original;
        }
        return released;
    };
    ok = releaseOccurrence(queueRow.QueuePayload().queueCurrentOccurrence) && ok;
    ok = releaseOccurrence(queueRow.QueueFiling().queueSuccessorOccurrence) && ok;
    for (std::uint32_t index = scratch->queueCurrentLeafOccurrenceCount;
         index-- > 0;) {
        ok = releaseOccurrence(scratch->queueCurrentLeafOccurrences[index]) &&
             ok;
    }
    for (std::uint32_t index = scratch->queueSuccessorLeafOccurrenceCount;
         index-- > 0;) {
        ok = releaseOccurrence(
                 scratch->queueSuccessorLeafOccurrences[index]) &&
             ok;
    }
    const PlayableStorageBases occurrenceBases =
        StorageBasesForRow(engine, queueRow);
    if (queueRow.QueuePayload().queueCurrentScheduleLeafCount != 0 &&
        occurrenceBases.endpoint + queueRow.QueuePayload().queueCurrentScheduleLeafCount <=
            engine.PlayableEndpointCount()) {
        for (std::uint32_t index = queueRow.QueuePayload().queueCurrentScheduleLeafCount;
             index-- > 0;) {
            auto* member = engine.FindLogicalPlayableMember(occurrenceBases.member + index);
            if (member != nullptr) ok = releaseOccurrence(member->occurrence) && ok;
        }
    }
    for (std::uint32_t index = queueRow.QueueFiling().queueSuccessorScheduleLeafCount; index-- > 0;) {
        auto* member = engine.FindQueueSuccessorMember(queueRow, index);
        if (member != nullptr) ok = releaseOccurrence(member->occurrence) && ok;
    }
    if (queueRow.queueMode) {
        if (!ReleaseQueueStopOccupancy(engine, queueRow, observedAudioSequence)) return false;
    }
    ReleaseVariableControlOccupancy(engine, row, observedAudioSequence);
    row.controlReason = harken::PlayableControlReason::StartRefused;
    row.controlLifecycle = harken::PlayableControlLifecycle::FailingSourceActive;
    row.phase = harken::EnginePlayableStartPhase::Cancelling;
    row.pendingFutureCount = 0;
    if (!DetachVariableControlPrivateRollbackEdges(engine, *scratch)) return false;
    const auto parentReference = scratch->storage.variableControlRollbackParent;
    const bool retired = RetirePlayableRoot(engine, row, scratch);
    if (!ReconcileRetiredVariableControlRollbackNestedServices(engine, *scratch))
        return false;
    if (!retired || !ok || engine.ResolvePlayableService(parentReference) != nullptr)
        return false;
    for (const auto& reference : scratch->variableControlNestedServices)
        if (reference.Valid()) return false;
    scratch->row = nullptr;
    scratch->storage.variableControlRollbackStage =
        harken::EngineActionPlayStorage::VariableControlRollbackStage::ParentReleased;
    return FinishVariableControlPrivateRollback(engine, *scratch, nullptr);
}

bool PrepareNestedVariableControlInitialResources(
    harken::Engine& engine,
    harken::EngineActionPlayScratch& scratch,
    harken::EnginePlayableServiceRow& parentService,
    harken::PlayableInstanceHandle owner,
    const harken::ContainerProgramViewV3* nestedProgram,
    std::uint64_t worldGeneration,
    harken::BankVersionToken fallbackBank,
    harken::BankVersionToken ownBank) noexcept {
    if (nestedProgram == nullptr ||
        nestedProgram->mode != harken::ContainerModeV1::VariableControl) return true;
    if (scratch.variableControlNestedVariableControlCount >=
        scratch.variableControlNestedVariableControls.size()) return false;
    const auto nestedIndex = scratch.variableControlNestedVariableControlCount;
#if defined(HARKEN_TEST_TIMELINE_CAPACITY_OVERRIDE)
    if (scratch.storage.phase == harken::EngineFrontierAttemptPhase::PendingVariableChildren &&
        harken::detail::RefusePendingVariablePrepareForTest(engine, scratch,
            harken::detail::PendingVariablePrepareStageForTest::NestedControlAcquire, nestedIndex)) return false;
#endif
    harken::VariableControlInstanceCreateRequest create{};
    create.world = worldGeneration;
    create.rootInstance = owner;
    create.containerStableId = nestedProgram->containerStableId;
    create.programSemanticFingerprint = nestedProgram->programSemanticFingerprint;
    auto& preparedControl = scratch.variableControlNestedVariableControls[nestedIndex];
    if (engine.PrepareVariableControlInstance(parentService, create, &preparedControl) !=
        harken::VariableControlInstanceStatus::Ok) return false;
    auto& nestedDecision = scratch.variableControlNestedDecisions[nestedIndex];
    harken::DecisionReserveRequest decision{};
    decision.world = create.world;
    decision.transport = engine.timelinePool.Epoch();
    decision.expectedContinuationGeneration = 1;
    decision.sliceCount = 1;
    const bool replacement = scratch.storage.phase == harken::EngineFrontierAttemptPhase::PendingVariableChildren;
    const bool orderedInitial = replacement || parentService.pendingImmediateEntry;
    if (replacement) decision.expectedContinuationGeneration = scratch.pendingVariableReplacementProducer.generation;
    const auto reserveDecision = [&](harken::PreparedDecisionReservation& reservation) noexcept {
        return orderedInitial ? engine.PrepareOriginalDecisionReservation(decision, &reservation)
            : engine.decisions.PrepareReservation(decision, &reservation);
    };
    const auto prepareSide = [&](harken::VariableControlSide side,
                                 harken::DecisionToken token, harken::BankVersionToken bank) noexcept {
        return orderedInitial ? engine.variableControlInstances.PrepareSide(preparedControl, side, token, bank)
            : engine.variableControlInstances.PrepareSide(preparedControl.Token(), side, token, bank);
    };
    if (!reserveDecision(nestedDecision)) {
        (void)engine.variableControlInstances.CancelPreparedAcquire(&preparedControl);
        return false;
    }
    const auto nestedSide = nestedProgram->discreteRowCount != 0
        ? harken::VariableControlSide::Discrete : harken::VariableControlSide::Continuous;
    scratch.variableControlNestedDecisionContinuous[nestedIndex] =
        nestedSide == harken::VariableControlSide::Continuous;
    if (!ownBank.Valid()) ownBank = fallbackBank;
    if (prepareSide(nestedSide, nestedDecision.Token(), ownBank) != harken::VariableControlInstanceStatus::Ok) {
        (void)engine.decisions.CancelPreparedReservation(&nestedDecision);
        (void)engine.variableControlInstances.CancelPreparedAcquire(&preparedControl);
        return false;
    }
    scratch.variableControlNestedSelectedChildOrdinals[nestedIndex] =
        nestedProgram->children != nullptr && nestedProgram->childCount != 0
            ? nestedProgram->children[0].stableChildOrdinal : 0u;
    scratch.variableControlNestedContinuationOrdinals[nestedIndex] = 0u;
    const auto preparedOwner = std::find_if(
        scratch.variableControlChildren.begin(), scratch.variableControlChildren.end(),
        [owner](const auto& child) { return child.Valid() && child.Handle() == owner; });
    auto* service = preparedOwner == scratch.variableControlChildren.end() ? nullptr
        : PrepareNestedPlayableService(engine, parentService, owner,
            preparedOwner->ScheduleEpoch(), *nestedProgram);
    if (service == nullptr) {
        (void)engine.decisions.CancelPreparedReservation(&nestedDecision);
        (void)engine.variableControlInstances.CancelPreparedAcquire(&preparedControl);
        return false;
    }
    service->variableControlInstance = preparedControl.Token();
    if (nestedSide == harken::VariableControlSide::Continuous) {
        service->variableControlContinuousDecision = nestedDecision.Token();
        service->variableControlContinuousBank = ownBank;
    } else {
        service->variableControlDiscreteDecision = nestedDecision.Token();
        service->variableControlDiscreteBank = ownBank;
    }
    scratch.variableControlNestedServices[nestedIndex] = PlayableServiceReference(*service);
    ++scratch.variableControlNestedVariableControlCount;
    if (!engine.PrepareVariableControlChildWeights(*service,
            CountVariableControlContinuousChildren(*nestedProgram))) return false;
    if (ownBank.Valid() && nestedProgram->discreteRowCount != 0 && nestedProgram->continuousRowCount != 0) {
        auto& continuousDecision = scratch.storage.nestedContinuousDecisions[nestedIndex];
#if defined(HARKEN_TEST_TIMELINE_CAPACITY_OVERRIDE)
        if (replacement && harken::detail::RefusePendingVariablePrepareForTest(engine, scratch,
                harken::detail::PendingVariablePrepareStageForTest::ContinuousDecisionReserve, nestedIndex)) return false;
#endif
        if (!reserveDecision(continuousDecision)) return false;
        service->variableControlContinuousDecision = continuousDecision.Token();
        if (prepareSide(harken::VariableControlSide::Continuous, continuousDecision.Token(), ownBank) !=
                harken::VariableControlInstanceStatus::Ok) return false;
        service->variableControlContinuousBank = ownBank;
    }
    return true;
}

bool ConfigureNestedVariableControlInitialPolicy(
    harken::EnginePlayableServiceRow& service,
    const harken::EnginePlayableServiceRow& propertyRoot,
    harken::EngineActionPlayScratch& scratch, std::uint32_t policyIndex,
    const harken::ContainerProgramViewV3& program, VnEmitterHandle emitter,
    std::uint64_t startFrame, harken::LogicCommitSequence ticket) noexcept {
    if (policyIndex >= scratch.frontierPolicyCount ||
        !SetNestedVariableControlPropertyPath(service, propertyRoot,
            scratch.storage.frontierPolicies, scratch.frontierPolicyCount, policyIndex)) return false;
    auto& node = scratch.storage.frontierPolicies[policyIndex];
    node.service = PlayableServiceReference(service);
    service.parentChildOrdinal = node.occurrenceOrdinal;
    service.root = node.authored;
    service.variableControlIndependentFrontier = true;
    service.variableControlEmitter = emitter;
    service.startFrame = startFrame;
    service.ticket = ticket;
    service.schedule.ownerInstance = node.instance;
    service.schedule.ownerInstanceScheduleEpoch = node.instanceEpoch;
    service.schedule.entryAnchorFrame = startFrame;
    service.schedule.transactionId = ticket;
    service.VariablePayload().variableControlNextEvaluationFrame = program.continuousRowCount != 0 &&
        program.continuousAxisCount != 0 && program.continuousTiming == 1
        ? startFrame + program.evaluationPeriodFrames : 0;
    service.variableControlDiscreteNextEvaluationFrame = program.discreteTiming == 1
        ? startFrame + program.evaluationPeriodFrames : 0;
    return true;
}

harken::PlayableStartResult PrepareVariableControlInitial(
    harken::Engine& engine,
    const harken::PlayableWorldViewV1& world,
    const harken::PlayableStartRequest& request,
    const harken::ContainerProgramViewV3& program,
    const harken::DiscreteGridSelection* discrete,
    const harken::ContinuousGridWeight* continuous,
    std::uint32_t continuousCount,
    harken::BankVersionToken bank,
    harken::EnginePlayableServiceRow& row,
    harken::LogicCommitSequence provisionalTicket,
    const harken::PlayableRootMetadata& rootMetadata,
    harken::EngineActionPlayScratch* scratch,
    std::uint64_t admittedStartFrame,
    bool pendingImmediateLane,
    harken::VariableReadCutRef* initialVariableCut,
    harken::VariablePlaybackOrder initialVariableOrder,
    ContainerPreparationContext* schedulePreparation) noexcept {
    return PrepareVariableControlInitialImpl(
        engine, world, nullptr, request, program, discrete, continuous,
        continuousCount, bank, row, provisionalTicket, rootMetadata, scratch,
        admittedStartFrame, nullptr, nullptr, 0, pendingImmediateLane,
        initialVariableCut, initialVariableOrder, nullptr, nullptr, nullptr, schedulePreparation);
}

harken::PlayableStartResult PrepareVariableControlInitial(
    harken::Engine& engine,
    const harken::PackPlaybackView& world,
    const harken::PackPartitionLease& packLease,
    const harken::PlayableStartRequest& request,
    const harken::ContainerProgramViewV3& program,
    const harken::DiscreteGridSelection* discrete,
    const harken::ContinuousGridWeight* continuous,
    std::uint32_t continuousCount,
    harken::BankVersionToken bank,
    harken::EnginePlayableServiceRow& row,
    harken::LogicCommitSequence provisionalTicket,
    const harken::PlayableRootMetadata& rootMetadata,
    harken::EngineActionPlayScratch* scratch,
    std::uint64_t admittedStartFrame,
    bool pendingImmediateLane,
    harken::VariableReadCutRef* initialVariableCut,
    harken::VariablePlaybackOrder initialVariableOrder,
    ContainerPreparationContext* schedulePreparation) noexcept {
    return PrepareVariableControlInitialImpl(
        engine, world, &packLease, request, program, discrete, continuous,
        continuousCount, bank, row, provisionalTicket, rootMetadata, scratch,
        admittedStartFrame, nullptr, nullptr, 0, pendingImmediateLane,
        initialVariableCut, initialVariableOrder, nullptr, nullptr, nullptr, schedulePreparation);
}

bool CommitPreparedQueueResources(
    harken::Engine& engine, harken::EngineActionPlayScratch* scratch,
    harken::EnginePlayableServiceRow& row,
    harken::LogicCommitSequence sequence) noexcept {
    if (scratch == nullptr || sequence == 0) return false;
    bool ok = true;
    if (scratch->queueDecision.Valid()) {
        harken::DecisionToken committed{};
        const bool committedOk = engine.decisions.CommitPreparedReservation(
            &scratch->queueDecision, sequence, &committed);
        if (committedOk) {
            row.QueueFiling().queueDecision = committed;
            row.QueuePayload().queueTicket = sequence;
        }
        ok = committedOk && ok;
    }
    if (scratch->queueSuccessorDecision.Valid()) {
        harken::DecisionToken committed{};
        const bool committedOk = engine.decisions.CommitPreparedReservation(
            &scratch->queueSuccessorDecision, sequence, &committed);
        if (committedOk) {
            row.queueSuccessorDecision = committed;
            row.QueuePayload().queueSuccessorTicket = sequence;
        }
        ok = committedOk && ok;
    }
    if (scratch->queueCurrentOccurrencePrepared) {
        const bool committed = engine.timelineOccurrences.CommitPreparedAcquire(
            scratch->queueCurrentOccurrence);
        scratch->queueCurrentOccurrencePrepared = !committed;
        ok = committed && ok;
    }
    for (std::uint32_t index = 0;
         index < scratch->queueCurrentLeafOccurrenceCount; ++index) {
        ok = engine.timelineOccurrences.CommitPreparedAcquire(
                 scratch->queueCurrentLeafOccurrences[index]) &&
             ok;
    }
    if (scratch->queueSuccessorOccurrencePrepared) {
        const bool committed = engine.timelineOccurrences.CommitPreparedAcquire(
            scratch->queueSuccessorOccurrence);
        scratch->queueSuccessorOccurrencePrepared = !committed;
        ok = committed && ok;
    }
    for (std::uint32_t index = 0;
         index < scratch->queueSuccessorLeafOccurrenceCount; ++index) {
        ok = engine.timelineOccurrences.CommitPreparedAcquire(
                 scratch->queueSuccessorLeafOccurrences[index]) &&
             ok;
    }
    if (scratch->queueCurrentCompositeOwnerPrepared) {
        const bool committed =
            engine.compositeCompletionOwners.CommitPrepared(
                scratch->queueCurrentCompositeOwner,
                engine.timelineOccurrences) ==
            harken::CompositeCompletionAcquireStatus::Ok;
        scratch->queueCurrentCompositeOwnerPrepared = !committed;
        ok = committed && ok;
    }
    if (scratch->queueSuccessorCompositeOwnerPrepared) {
        const bool committed =
            engine.compositeCompletionOwners.CommitPrepared(
                scratch->queueSuccessorCompositeOwner,
                engine.timelineOccurrences) ==
            harken::CompositeCompletionAcquireStatus::Ok;
        scratch->queueSuccessorCompositeOwnerPrepared = !committed;
        ok = committed && ok;
    }
    for (std::uint32_t index = 0; index < scratch->queueSuccessorVoiceStartCount;
         ++index) {
        ok = CommitPreparedTimelineVoiceStart(
                 engine, &scratch->queueSuccessorVoiceStarts[index], sequence) &&
             ok;
    }
    if (scratch->queueArmGroupPrepared) {
        const bool committed =
            engine.armGroups.CommitPrepared(scratch->queueArmGroup);
        scratch->queueArmGroupPrepared = !committed;
        ok = committed && ok;
    }
    if (scratch->queueConditional.Valid()) {
        harken::ConditionalQueueVersionToken conditional{};
        const bool committed = engine.queueInstances.CommitPreparedConditional(
            &scratch->queueConditional, &conditional);
        if (committed) row.QueueFiling().queueConditional = conditional;
        ok = committed && ok;
    }
    for (std::uint32_t index = 0; index < scratch->queueGroupSliceCount;
         ++index) {
        ok = engine.timelinePool.CommitPreparedScheduleGroupSlice(
                 &scratch->queueGroupSlices[index]) &&
             ok;
    }
    scratch->queueGroupSliceCount = 0;
    if (!scratch->privateInitialVcPageCohort.pageBatchSelected && scratch->queueTransactions.Valid()) {
        ok = engine.timelinePool.CommitPreparedTransactionBatch(
                 &scratch->queueTransactions, sequence) &&
             ok;
    }
    if (scratch->queueInstance.Valid()) {
        harken::QueueInstanceToken committed{};
        const bool committedOk = engine.queueInstances.CommitPreparedAcquire(
            &scratch->queueInstance, &committed);
        if (committedOk) row.queueInstance = committed;
        ok = committedOk && ok;
    }
    if (scratch->queueParentInstance.Valid()) {
        harken::QueueInstanceToken committed{};
        const bool committedOk = engine.queueInstances.CommitPreparedAcquire(
            &scratch->queueParentInstance, &committed);
        if (committedOk) row.queueParentInstance = committed;
        ok = committedOk && ok;
    }
    if (row.QueueFiling().queueConditional.Valid()) {
        row.queueContinuationPrepared = true;
        ++row.pendingFutureCount;
    }
    if (row.QueueFiling().queueSuccessorProgramBank != nullptr) {
        row.QueueFiling().queueSuccessorProgramBank->groups[0] = row.QueueFiling().queueArmGroup;
        row.QueueFiling().queueSuccessorProgramBank->transition = row.QueueFiling().queueTransition;
        row.QueueFiling().queueSuccessorProgramBank->published = !row.queueTimingPending;
    }
    return ok;
}

InitialFrontierPrepareStatus FrontierFailure(VnRuntimeFaultCategory category) noexcept {
    if (category == VN_RUNTIME_FAULT_CAPACITY) return InitialFrontierPrepareStatus::FailedCapacity;
    if (category == VN_RUNTIME_FAULT_GENERATION_EXHAUSTED)
        return InitialFrontierPrepareStatus::FailedGenerationExhausted;
    return InitialFrontierPrepareStatus::Failed;
}

VnRuntimeFaultCategory FrontierFailureCategory(InitialFrontierPrepareStatus status) noexcept {
    if (status == InitialFrontierPrepareStatus::FailedCapacity) return VN_RUNTIME_FAULT_CAPACITY;
    if (status == InitialFrontierPrepareStatus::FailedGenerationExhausted)
        return VN_RUNTIME_FAULT_GENERATION_EXHAUSTED;
    return VN_RUNTIME_FAULT_INTERNAL_STATE;
}

bool CancelPreparedNestedVariableControlDecisionOwner(void* opaque) noexcept {
    auto* context = static_cast<harken::EngineActionPlayScratch::PreparedDecisionOwnerContext*>(opaque);
    if (context == nullptr || context->committed || context->reservation == nullptr ||
        !context->reservation->Valid()) return CancelPreparedDecisionOwner(opaque);
    if (context->output == nullptr ||
        !SameCanonicalDecision(context->reservation->Token(), *context->output) ||
        !CancelPreparedDecisionOwner(opaque)) return false;
    *context->output = {};
    return true;
}

bool RegisterNestedVariableControlInitialOwners(harken::Engine& engine,
    harken::EngineActionPlayScratch& scratch,
    harken::EnginePlayableServiceRow* mappingOwner) noexcept {
    const auto registerDecision = [&](auto& context, auto& reservation, auto& output) noexcept {
        context.table = &engine.decisions;
        context.reservation = &reservation;
        context.output = &output;
        context.committedTicket = nullptr;
        return RegisterFrontierPreparedOwner(scratch, &context, ValidatePreparedDecisionOwner,
            CommitPreparedDecisionOwner, CancelPreparedNestedVariableControlDecisionOwner);
    };
    for (std::uint32_t index = 0; index < scratch.variableControlNestedVariableControlCount; ++index) {
        auto* service = engine.ResolvePlayableService(scratch.variableControlNestedServices[index]);
        if (service == nullptr) return false;
        const bool continuous = scratch.variableControlNestedDecisionContinuous[index];
        auto& decision = continuous ? service->variableControlContinuousDecision
            : service->variableControlDiscreteDecision;
        auto& bank = continuous ? service->variableControlContinuousBank : service->variableControlDiscreteBank;
        auto& decisionContext = scratch.variableControlNestedDecisionOwnerContexts[index];
        if (!registerDecision(decisionContext, scratch.variableControlNestedDecisions[index], decision)) return false;
        auto& continuousReservation = scratch.storage.nestedContinuousDecisions[index];
        if (continuousReservation.Valid()) {
            auto& continuousContext = scratch.storage.nestedContinuousDecisionOwners[index];
            continuousContext = {};
            if (!registerDecision(continuousContext, continuousReservation,
                    service->variableControlContinuousDecision)) return false;
        }
        auto& context = scratch.variableControlNestedOwnerContexts[index];
        context.engine = &engine;
        context.service = service;
        context.table = &engine.variableControlInstances;
        context.prepared = &scratch.variableControlNestedVariableControls[index];
        context.output = &service->variableControlInstance;
        context.activationDecision = &decision;
        context.activationBank = &bank;
        context.activationSide = continuous ? harken::VariableControlSide::Continuous
            : harken::VariableControlSide::Discrete;
        context.activate = !service->variableControlIndependentFrontier;
        if (continuousReservation.Valid()) context.continuousDecision = &service->variableControlContinuousDecision;
        context.row = mappingOwner;
        context.nestedIndex = index;
        context.nestedCount = mappingOwner == nullptr ? nullptr : &mappingOwner->variableControlNestedVariableControlCount;
#if defined(HARKEN_TEST_TIMELINE_CAPACITY_OVERRIDE)
        if (scratch.storage.phase == harken::EngineFrontierAttemptPhase::PendingVariableChildren &&
            harken::detail::RefusePendingVariablePrepareForTest(engine, scratch,
                harken::detail::PendingVariablePrepareStageForTest::NestedControlOwnerRegister, index)) return false;
#endif
        if (!RegisterFrontierPreparedOwner(scratch, &context, ValidatePreparedVariableControlOwner,
                CommitPreparedVariableControlOwner, CancelPreparedVariableControlOwner)) return false;
    }
    return true;
}

bool CancelUncommittedNestedVariableControlInitialResources(harken::Engine& engine,
    harken::EngineActionPlayScratch& scratch) noexcept {
    for (std::uint32_t index = scratch.variableControlNestedVariableControlCount; index-- > 0;) {
        const auto& reference = scratch.variableControlNestedServices[index];
        auto* service = engine.ResolvePlayableService(reference);
        if (service == nullptr) {
            if (reference.Valid() || scratch.storage.nestedContinuousDecisions[index].Valid() ||
                scratch.variableControlNestedDecisions[index].Valid() ||
                scratch.variableControlNestedVariableControls[index].Valid()) return false;
            continue;
        }
        const auto cancelDecision = [&](auto& reservation, harken::DecisionToken& output) noexcept {
            if (!reservation.Valid()) return true;
            const auto token = reservation.Token();
            if (!SameCanonicalDecision(token, output) ||
                !engine.decisions.CancelPreparedReservation(&reservation)) return false;
            output = {};
            return true;
        };
        auto& mainDecision = scratch.variableControlNestedDecisionContinuous[index]
            ? service->variableControlContinuousDecision : service->variableControlDiscreteDecision;
        if (!cancelDecision(scratch.storage.nestedContinuousDecisions[index],
                service->variableControlContinuousDecision) ||
            !cancelDecision(scratch.variableControlNestedDecisions[index], mainDecision)) return false;
        auto& control = scratch.variableControlNestedVariableControls[index];
        if (control.Valid()) {
            const auto token = control.Token();
            if (service->variableControlInstance.slot != token.slot ||
                service->variableControlInstance.generation != token.generation ||
                !engine.variableControlInstances.CancelPreparedAcquire(&control)) return false;
            service->variableControlInstance = {};
        }
    }
    return true;
}

bool PrepareInitialVariableControlOwners(harken::Engine& engine,
    harken::EngineActionPlayScratch* scratch) noexcept {
    if (scratch == nullptr || !scratch->prepared || !scratch->variableControl ||
        scratch->row == nullptr) return false;
    auto& row = *scratch->row;
    auto& queueRow = row;
    const bool hasQueueFuture = scratch->queueFutureAttemptCount != 0;
    if (scratch->frontierOwnerLedgerComplete) {
        return (scratch->variableControlTreeTokensAdopted ||
                scratch->variableControlOuterTreeTokensAdopted) &&
            scratch->storage.ownerLedger.Validate(scratch->storage.generation) &&
            scratch->playableTreeExecutor.Validate();
    }
    if (scratch->variableControlOwnerContext.ServiceCommitProofRequired()) return false;
    if (!IssueInitialSelectionBatch(engine, *scratch)) return false;
    // Every owner must still be in its prepared state before the first commit
    // is allowed. This keeps a stale tail from publishing a partial subtree;
    // the common cancellation path can then unwind all remaining reservations.
    const auto allPrepared = [&]() noexcept {
        if (!(scratch->storage.schedulePreparedRoot != nullptr ? scratch->storage.schedulePreparedRoot->Valid()
                                                             : scratch->instance.Valid()) ||
            !scratch->variableControlControllerRow.Valid() ||
            !scratch->variableControlInstance.Valid()) {
            return false;
        }
        if (scratch->storage.initialSelection.preparation.mode == harken::EngineSelectionPreparationMode::Legacy) {
            for (std::uint32_t index = 0; index < scratch->selectionPlayCount; ++index)
                if (!scratch->selectionPlays[index].Valid()) return false;
        }
        if (scratch->storage.selectionProducer.Valid()) {
            if (ResolveSelectionProducer(engine, *scratch) == nullptr) return false;
        } else if ((scratch->storage.initialSelection.preparation.mode == harken::EngineSelectionPreparationMode::PendingInitial ||
             !scratch->storage.initialSelectionBatch.Empty()) &&
            !scratch->storage.initialSelectionBatch.MatchesOwner(&engine.selectionMemory,
                scratch->storage.initialSelection.identity)) return false;
        for (std::uint32_t index = 0;
             index < scratch->variableControlOuterPathChildCount; ++index) {
            if (!scratch->variableControlOuterPathChildren[index].Valid()) {
                return false;
            }
        }
        for (std::uint32_t index = 0;
             index < scratch->variableControlChildCount; ++index) {
            if (!scratch->variableControlChildren[index].Valid()) return false;
        }
        for (std::uint32_t index = 0;
             index < scratch->variableControlLeafChildCount; ++index) {
            if (!scratch->variableControlLeafChildren[index].Valid()) {
                return false;
            }
        }
        for (std::uint32_t index = 0;
             index < scratch->variableControlNestedVariableControlCount;
             ++index) {
            if (!scratch->variableControlNestedVariableControls[index].Valid()) {
                return false;
            }
            if (!scratch->variableControlNestedDecisions[index].Valid()) {
                return false;
            }
        }
        for (std::uint32_t index = 0;
             index < scratch->variableControlContainerRowCount; ++index) {
            if (!scratch->variableControlContainerRows[index].Valid()) {
                return false;
            }
        }
        for (std::uint32_t index = 0;
             index < scratch->variableControlOuterPathContainerRowCount;
             ++index) {
            if (!scratch->variableControlOuterPathContainerRows[index].Valid()) {
                return false;
            }
        }
        if (scratch->variableControlOuterRoot.Valid() == false &&
            scratch->variableControlNested) {
            return false;
        }
        if (scratch->variableControlOuterContainerRow.Valid() == false &&
            scratch->variableControlNested) {
            return false;
        }
        if (scratch->variableControlNestedQueueSuccessor.Valid() == false &&
            scratch->variableControlNestedQueueSuccessorOrdinal != 0) {
            return false;
        }
        if (scratch->variableControlDiscreteDecision.Valid() == false &&
            row.variableControlDiscreteDecision.Valid()) {
            return false;
        }
        if (scratch->variableControlContinuousDecision.Valid() == false &&
            row.variableControlContinuousDecision.Valid()) {
            return false;
        }
        if (scratch->queueDecision.Valid() == false &&
            queueRow.QueueFiling().queueDecision.Valid()) {
            return false;
        }
        if (!hasQueueFuture &&
            scratch->queueSuccessorDecision.Valid() == false &&
            queueRow.queueSuccessorDecision.Valid()) {
            return false;
        }
        if (scratch->queueInstance.Valid() == false &&
            queueRow.queueInstance.Valid()) {
            return false;
        }
        if (!hasQueueFuture &&
            scratch->queueConditional.Valid() == false &&
            queueRow.QueueFiling().queueConditional.Valid()) {
            return false;
        }
        for (std::uint32_t index = 0; index < scratch->voiceStartCount;
             ++index) {
            if (!scratch->voiceStarts[index].prepared) return false;
        }
        if (scratch->queueSuccessorVoiceStartCount != 0) {
            for (std::uint32_t index = 0;
                 index < scratch->queueSuccessorVoiceStartCount; ++index) {
                if (!scratch->queueSuccessorVoiceStarts[index].prepared) {
                    return false;
                }
            }
        }
        if (scratch->queueCurrentOccurrencePrepared &&
            engine.timelineOccurrences.StageOf(scratch->queueCurrentOccurrence) !=
                harken::OccurrenceStage::Preparing) {
            return false;
        }
        if (scratch->queueSuccessorOccurrencePrepared &&
            engine.timelineOccurrences.StageOf(scratch->queueSuccessorOccurrence) !=
                harken::OccurrenceStage::Preparing) {
            return false;
        }
        for (std::uint32_t index = 0;
             index < scratch->queueCurrentLeafOccurrenceCount; ++index) {
            if (engine.timelineOccurrences.StageOf(
                    scratch->queueCurrentLeafOccurrences[index]) !=
                harken::OccurrenceStage::Preparing) {
                return false;
            }
        }
        for (std::uint32_t index = 0;
             index < scratch->queueSuccessorLeafOccurrenceCount; ++index) {
            if (engine.timelineOccurrences.StageOf(
                    scratch->queueSuccessorLeafOccurrences[index]) !=
                harken::OccurrenceStage::Preparing) {
                return false;
            }
        }
        if (scratch->queueCurrentCompositeOwnerPrepared &&
            !scratch->queueCurrentCompositeOwner.Valid()) {
            return false;
        }
        if (scratch->queueSuccessorCompositeOwnerPrepared &&
            !scratch->queueSuccessorCompositeOwner.Valid()) {
            return false;
        }
        if (scratch->queueArmGroupPrepared &&
            !scratch->queueArmGroup.Valid()) {
            return false;
        }
        if (scratch->queueTransitionPrepared &&
            !scratch->queueTransition.Valid()) {
            return false;
        }
        for (std::uint32_t index = 0; index < scratch->queueGroupSliceCount;
             ++index) {
            if (!scratch->queueGroupSlices[index].Valid()) return false;
        }
        return true;
    };
    if (!allPrepared()) {
        (void)CancelPreparedVariableControlInitial(engine, scratch);
        return false;
    }
    const bool treeOwnsCommit =
        scratch->variableControlTreeTokensAdopted ||
        scratch->variableControlOuterTreeTokensAdopted;
    if (!treeOwnsCommit && !scratch->storage.initialSelectionBatch.Empty()) return false;
    if (treeOwnsCommit && scratch->queueInitialResourcesPrepared &&
        row.Invocation().actionFiring != 0 &&
        !scratch->playableTreeExecutor.EnablePreparedOwnerRollbackRetention()) {
        (void)CancelPreparedVariableControlInitial(engine, scratch);
        return false;
    }
    if (treeOwnsCommit && !scratch->authorityOwnerRegistered) {
        if (!scratch->continuationExecution) {
        scratch->authorityOwnerContext.engine = &engine;
        scratch->authorityOwnerContext.pack = (scratch->packLeaseOwned || scratch->packLeaseBorrowed);
        scratch->authorityOwnerContext.packLease = scratch->packLease;
        scratch->authorityOwnerContext.worldGeneration =
            (scratch->packLeaseOwned || scratch->packLeaseBorrowed)
                ? scratch->packLease.compositeGeneration
                : engine.variables.CurrentWorldGeneration();
        }
        scratch->authorityOwnerRegistered =
            scratch->playableTreeExecutor.AdoptPreparedOwnerToken(
                &scratch->authorityOwnerContext,
                ValidatePreparedAuthorityOwner,
                CommitPreparedAuthorityOwner,
                CancelPreparedAuthorityOwner);
        if (!scratch->authorityOwnerRegistered) {
            (void)CancelPreparedVariableControlInitial(engine, scratch);
            return false;
        }
    }
    if (treeOwnsCommit) {
        scratch->variableControlExposureOwnerContext = {&engine, scratch, &row};
        if (!RegisterFrontierPreparedOwner(*scratch,
                &scratch->variableControlExposureOwnerContext,
                ValidatePreparedVariableControlExposureOwner,
                CommitPreparedVariableControlExposureOwner,
                CancelPreparedVariableControlExposureOwner)) {
            (void)CancelPreparedVariableControlInitial(engine, scratch);
            return false;
        }
        if (scratch->queueInitialResourcesPrepared && scratch->queueCurrentOccurrencePrepared) {
            auto& context = scratch->queueCurrentOccurrenceOwnerContext;
            context = {&engine.timelineOccurrences, &scratch->queueCurrentOccurrence,
                &scratch->queueCurrentOccurrencePrepared};
            if (!RegisterFrontierPreparedOwner(*scratch, &context,
                    ValidatePreparedOccurrenceOwner, CommitPreparedOccurrenceOwner,
                    CancelPreparedOccurrenceOwner)) {
                (void)CancelPreparedVariableControlInitial(engine, scratch);
                return false;
            }
        }
        if (!RegisterCurrentFrontierVoiceOwners(engine, *scratch)) {
            (void)CancelPreparedVariableControlInitial(engine, scratch);
            return false;
        }
    }
    const bool actionOwnsVariableControlResources = treeOwnsCommit;
    if (actionOwnsVariableControlResources) {
        if (!RegisterInitialSelectionOwners(engine, *scratch)) {
            (void)CancelPreparedVariableControlInitial(engine, scratch);
            return false;
        }
        const auto registerDecision = [&](auto& context,
                                          auto& reservation,
                                          auto& output,
                                          harken::LogicCommitSequence* ticket) noexcept {
            context.table = &engine.decisions;
            context.reservation = &reservation;
            context.output = &output;
            context.committedTicket = ticket;
            return RegisterFrontierPreparedOwner(*scratch,
                &context, ValidatePreparedDecisionOwner,
                CommitPreparedDecisionOwner, CancelPreparedDecisionOwner);
        };
        if (scratch->variableControlDiscreteDecision.Valid() &&
            !registerDecision(
                scratch->variableControlDiscreteDecisionOwnerContext,
                scratch->variableControlDiscreteDecision,
                row.variableControlDiscreteDecision,
                &row.variableControlDiscreteTicket)) {
            (void)CancelPreparedVariableControlInitial(engine, scratch);
            return false;
        }
        if (scratch->variableControlContinuousDecision.Valid() &&
            !registerDecision(
                scratch->variableControlContinuousDecisionOwnerContext,
                scratch->variableControlContinuousDecision,
                row.variableControlContinuousDecision,
                &row.variableControlContinuousTicket)) {
            (void)CancelPreparedVariableControlInitial(engine, scratch);
            return false;
        }
        auto& rootContext = scratch->variableControlOwnerContext;
        rootContext.engine = &engine;
        rootContext.service = &row;
        scratch->authorityOwnerContext.service = nullptr;
        rootContext.table = &engine.variableControlInstances;
        rootContext.prepared = &scratch->variableControlInstance;
        rootContext.output = &row.variableControlInstance;
        rootContext.discreteDecision = &row.variableControlDiscreteDecision;
        rootContext.continuousDecision = &row.variableControlContinuousDecision;
        if (!RegisterFrontierPreparedOwner(*scratch,
                &rootContext, ValidatePreparedVariableControlOwner,
                CommitPreparedVariableControlOwner,
                CancelPreparedVariableControlOwner)) {
            (void)CancelPreparedVariableControlInitial(engine, scratch);
            return false;
        }
        if (!RegisterNestedVariableControlInitialOwners(engine, *scratch, &row)) {
            (void)CancelPreparedVariableControlInitial(engine, scratch);
            return false;
        }
    }
    if (treeOwnsCommit && row.Invocation().actionFiring != 0 &&
        !scratch->playableTreeExecutor.AdoptPreparedOwnerToken(
            &engine, ValidatePreparedActionFinalOwnerFault,
            CommitPreparedActionFinalOwnerFault,
            CancelPreparedActionFinalOwnerFault)) {
        (void)CancelPreparedVariableControlInitial(engine, scratch);
        return false;
    }
    if (treeOwnsCommit && scratch->playableTreeExecutor.OwnerTokenCount() > 3u) {
        (void)CancelPreparedVariableControlInitial(engine, scratch);
        return false;
    }
    scratch->frontierOwnerLedgerComplete = treeOwnsCommit &&
        (!queueRow.queueMode || scratch->queueInitialResourcesPrepared);
    if (scratch->variableControlNestedFrontierCount != scratch->variableControlContainerRowCount ||
        scratch->variableControlNestedFrontierCount > scratch->variableControlNestedModes.size()) return false;
    return !treeOwnsCommit || (scratch->storage.ownerLedger.Validate(scratch->storage.generation) &&
        scratch->playableTreeExecutor.Validate());
}

bool BuildInitialVcLaneMemberManifest(harken::Engine& engine,
    const harken::EnginePlayableServiceRow& row,
    harken::ScheduleGroupSliceIdentity identity, harken::TimelineArmToken arm,
    harken::ImmediateLaneMemberManifest* out) noexcept {
    if (out == nullptr) return false;
    const harken::ProgramView* selected = nullptr;
    for (std::uint32_t leaf = 0;
         leaf < row.scheduleLeafCount; ++leaf) {
        std::size_t logicalSlot = 0;
        std::size_t physicalSlot = 0;
        if (!ResolveImmediateInitialMemberSlots(engine, row, leaf,
                &logicalSlot, &physicalSlot)) return false;
        const auto* candidate =
            ResolveInitialMemberProgram(engine, logicalSlot);
        if (candidate == nullptr) return false;
        const auto candidateArm = candidate->armToken;
        if (candidateArm.slot == arm.slot &&
            candidateArm.generation == arm.generation &&
            candidateArm.renderSlot == arm.renderSlot &&
            candidateArm.renderGeneration == arm.renderGeneration) {
            if (selected != nullptr) return false;
            selected = candidate;
        }
    }
    if (selected == nullptr || selected->events == nullptr ||
        selected->eventCount != 1 ||
        selected->events[0].frameOffsetFromEntry < 0 ||
        selected->runtimeProgram.program == nullptr ||
        selected->events[0].payload >=
            selected->runtimeProgram.program->payloadCount)
        return false;
    *out = {};
    auto& declaration = *out;
    declaration.group = identity;
    declaration.arm = arm;
    declaration.relativeFrame = static_cast<std::uint64_t>(
        selected->events[0].frameOffsetFromEntry);
    declaration.future = declaration.relativeFrame != 0;
    declaration.programGeneration =
        selected->runtimeProgram.programGeneration;
    declaration.target =
        selected->runtimeProgram.program->payloads[
            selected->events[0].payload].target;
    declaration.ownerInstance = selected->ownerInstance;
    declaration.ownerEpoch =
        selected->ownerInstanceScheduleEpoch;
    return true;
}

bool ProveInitialVariableControlDecisionCommits(harken::Engine& engine,
    harken::EngineActionPlayScratch& scratch, harken::LogicCommitSequence sequence) noexcept {
    const auto prove = [&](auto& owner, auto& original, auto& output, auto& outputSequence) noexcept {
        if (!original.Valid()) return !output.Valid();
        owner.ticketCommitProofRequired = true;
        const auto& request = original.OriginalRequest();
        const auto token = original.Token();
        return owner.table == &engine.decisions && owner.reservation == &original && !owner.committed &&
            owner.output == &output && owner.committedTicket == &outputSequence &&
            token.slot == output.slot && token.generation == output.generation &&
            request.sliceCount == 1 && !request.transitionGate.Valid() &&
            engine.decisions.ProvePreparedReservationCommit(original, request, sequence, &owner.ticketCommitProof);
    };
    if (scratch.row == nullptr || !scratch.frontierOwnerLedgerComplete ||
        !prove(scratch.variableControlDiscreteDecisionOwnerContext, scratch.variableControlDiscreteDecision,
            scratch.row->variableControlDiscreteDecision, scratch.row->variableControlDiscreteTicket) ||
        !prove(scratch.variableControlContinuousDecisionOwnerContext, scratch.variableControlContinuousDecision,
            scratch.row->variableControlContinuousDecision, scratch.row->variableControlContinuousTicket)) {
        ReleasePreparedTimelineVoiceProofs(scratch);
        return false;
    }
    return true;
}

bool ProveInitialVariableControlInstanceCommit(harken::Engine& engine,
    harken::EngineActionPlayScratch& scratch) noexcept {
    auto& owner = scratch.variableControlOwnerContext;
    auto& original = scratch.variableControlInstance;
    owner.commitProofRequired = true;
    if (scratch.row == nullptr || !scratch.frontierOwnerLedgerComplete ||
        owner.table != &engine.variableControlInstances || owner.prepared != &original ||
        owner.output != &scratch.row->variableControlInstance || owner.service != scratch.row ||
        owner.engine != &engine || owner.committed || owner.activate || owner.nestedIndex != UINT32_MAX ||
        !original.Valid() || owner.output->slot != original.Token().slot ||
        owner.output->generation != original.Token().generation ||
        !engine.variableControlInstances.ProvePreparedCommit(original, &owner.commitProof)) {
        ReleasePreparedTimelineVoiceProofs(scratch);
        return false;
    }
    return true;
}

bool ProveInitialVariableControlContainerCommits(harken::Engine& engine,
    harken::EngineActionPlayScratch& scratch) noexcept {
    const auto& preparedRoot = scratch.storage.schedulePreparedRoot != nullptr
        ? *scratch.storage.schedulePreparedRoot : scratch.instance;
    const auto& original = scratch.variableControlControllerRow;
    if (!scratch.variableControlTreeTokensAdopted ||
        original.InstanceOwner() != &engine.playableInstances ||
        original.Instance() != preparedRoot.Handle() ||
        original.ExpectedScheduleEpoch() != preparedRoot.ScheduleEpoch() ||
        !scratch.playableTreeExecutor.ProveContainerCommits(&engine.containerPlayback, &original)) {
        ReleasePreparedTimelineVoiceProofs(scratch);
        return false;
    }
    return true;
}

bool ProveInitialVariableControlPlayableInstanceCommits(harken::Engine& engine,
    harken::EngineActionPlayScratch& scratch) noexcept {
    const auto& preparedRoot = scratch.storage.schedulePreparedRoot != nullptr
        ? *scratch.storage.schedulePreparedRoot : scratch.instance;
    // A root VC uses an external reservation. Nested VC trees adopt their
    // inner root and complete outer path into the executor itself.
    const auto* externalRoot = (scratch.variableControlParentInstance == 0 || scratch.variableControlExternalRootOwned)
        ? &preparedRoot : nullptr;
    if (!scratch.variableControlTreeTokensAdopted || !preparedRoot.Valid() ||
        scratch.variableControlControllerRow.InstanceOwner() != &engine.playableInstances ||
        scratch.variableControlControllerRow.Instance() != preparedRoot.Handle() ||
        scratch.variableControlControllerRow.ExpectedScheduleEpoch() != preparedRoot.ScheduleEpoch() ||
        !scratch.playableTreeExecutor.ProveInstanceCommits(externalRoot == nullptr ? nullptr : &engine.playableInstances, externalRoot) ||
        !scratch.playableTreeExecutor.ProveParentLinks(engine.playableInstances, externalRoot)) {
        ReleasePreparedTimelineVoiceProofs(scratch);
        return false;
    }
    return true;
}

bool ProveInitialVariableControlServicePartitionCommit(harken::Engine& engine,
    harken::EngineActionPlayScratch& scratch) noexcept {
    auto& context = scratch.variableControlOwnerContext;
    context.SelectServiceCommitProof();
    if (context.engine != &engine || context.service != scratch.row ||
        scratch.authorityOwnerContext.service != nullptr || context.activate ||
        context.nestedIndex != UINT32_MAX || context.committed ||
        context.serviceCommitProof.Valid() ||
        !context.OriginalServiceAssociationMatches(&engine, scratch.row) ||
        context.OriginalServiceInput().Pool() != &engine.playablePartitions ||
        !ValidatePreparedServiceOwner(&engine, scratch.row) ||
        !engine.playablePartitions.ProvePreparedCommit(context.OriginalServiceInput(), &context.serviceCommitProof)) {
        ReleasePreparedTimelineVoiceProofs(scratch);
        return false;
    }
    if (engine.servicePartitionProvedHookForTest != nullptr)
        engine.servicePartitionProvedHookForTest(engine, scratch, engine.servicePartitionProvedContextForTest);
    return true;
}

bool ProvePreparedFrontierVoiceRange(harken::Engine& engine,
    harken::EngineActionPlayScratch& scratch,
    std::span<harken::EnginePreparedTimelineVoiceStart> voices,
    std::span<harken::EngineActionPlayScratch::PreparedTimelineVoiceOwnerContext> owners) noexcept {
    if (!scratch.frontierOwnerLedgerComplete || voices.empty() ||
        voices.size() != owners.size()) return false;
    const auto releaseAll = [&]() noexcept {
        for (auto& owner : owners) owner.ReleaseCommitProofs();
    };
    for (std::uint32_t index = 0; index < voices.size(); ++index) {
        auto& owner = owners[index];
        auto& voice = voices[index];
        const auto& original = voice.armPreparation.arm;
        owner.preparedCommitProofsRequired = true;
        if (owner.engine != &engine || owner.token != &voice || owner.committed ||
            !voice.prepared || owner.armCommitProof.Valid() || owner.ledgerCommitProof.Valid() ||
            owner.voiceCommitProof.Valid() || owner.HasEffectCommitProofs() ||
            voice.ledgerPreparation.identity.slot != voice.ledgerSlot ||
            voice.ledgerPreparation.renderHandle != voice.renderHandle ||
            voice.voicePreparation.renderHandle != voice.renderHandle ||
            voice.voicePreparation.originalRelease.slot != voice.releaseObserver.slot ||
            voice.voicePreparation.originalRelease.targetSequence != voice.releaseObserver.targetSequence ||
            original.slot != voice.arm.slot || original.generation != voice.arm.generation ||
            original.renderSlot != voice.arm.renderSlot ||
            original.renderGeneration != voice.arm.renderGeneration ||
            (!engine.HasOriginalQueueLedgerCommit(voice) &&
             !engine.ledger.ProvePreparedPlayableCommit(voice.ledgerPreparation, &owner.ledgerCommitProof)) ||
            !engine.voices.ProvePreparedCommit(voice.voicePreparation,
                &owner.voiceCommitProof) ||
            !engine.timelineArms.ProvePreparedCommit(voice.armPreparation,
                &owner.armCommitProof)) {
            releaseAll();
            return false;
        }
        if (voice.effectCount > owner.effectCommitProofs.size()) {
            releaseAll();
            return false;
        }
        if (voice.fixedGroupSource != nullptr) {
            const auto& source = *voice.fixedGroupSource;
            if (scratch.row == nullptr || scratch.row->scheduleCohortSource != &source ||
                scratch.row->scheduleSourceCohort == nullptr ||
                !engine.originalSourceSubmissions.MatchesPreparedInitialGroupSourcePair(
                    source.source, source.body, owner.armCommitProof, owner.voiceCommitProof,
                    voice.voicePreparation, engine.preparedVoiceCommandBatchProof,
                    voice.arm, source.sourceIdentity)) {
                releaseAll();
                return false;
            }
        }
        for (std::uint32_t effect = 0; effect < voice.effectCount; ++effect) {
            if (!voice.effectOwnershipHeld[effect] ||
                !engine.effectBank.ProvePreparedCommit(voice.effects[effect],
                    voice.effectIdentities[effect], &owner.effectCommitProofs[effect])) {
                releaseAll();
                return false;
            }
        }
    }
    return true;
}

bool ProvePreparedFrontierVoiceCommits(harken::Engine& engine,
    harken::EngineActionPlayScratch& scratch) noexcept {
    if (scratch.frontierCurrentVoiceOwnerCount != scratch.voiceStartCount ||
        scratch.voiceStartCount > scratch.voiceStarts.size() ||
        scratch.voiceStartCount > scratch.voiceStarts.Owners().size()) return false;
    return ProvePreparedFrontierVoiceRange(engine, scratch,
        {scratch.voiceStarts.data(), scratch.voiceStartCount},
        {scratch.voiceStarts.Owners().data(), scratch.voiceStartCount});
}

bool ProvePreparedQueueFutureVoiceCommits(harken::Engine& engine,
    harken::EngineActionPlayScratch& scratch) noexcept {
    if (!scratch.queueFutureExecution || !scratch.prepared || scratch.row == nullptr ||
        scratch.storage.phase != harken::EngineFrontierAttemptPhase::Preparing ||
        scratch.queueSuccessorVoiceStartCount > scratch.queueSuccessorVoiceStarts.size() ||
        scratch.queueSuccessorVoiceStartCount > scratch.queueSuccessorVoiceStarts.Owners().size()) return false;
    if (scratch.queueSuccessorVoiceStartCount == 0) return true;
    return ProvePreparedFrontierVoiceRange(engine, scratch,
        {scratch.queueSuccessorVoiceStarts.data(), scratch.queueSuccessorVoiceStartCount},
        {scratch.queueSuccessorVoiceStarts.Owners().data(), scratch.queueSuccessorVoiceStartCount});
}

bool ProveInitialVariableControlVoiceCommits(harken::Engine& engine,
    harken::EngineActionPlayScratch& scratch) noexcept {
    if (scratch.voiceStartCount > scratch.voiceStarts.size()) return false;
    for (std::uint32_t index = 0; index < scratch.voiceStartCount; ++index) {
        const auto& voice = scratch.voiceStarts[index];
        if (!engine.HasOriginalQueueLedgerCommit(voice) &&
            !harken::IsCanonicalUnboundCompletionMutation(voice.ledgerPreparation.completionMutation)) return false;
    }
    return ProvePreparedFrontierVoiceCommits(engine, scratch);
}

bool PrepareQueueFutureFactoryOutputs(harken::Engine& engine,
    harken::EngineActionPlayScratch& parent,
    const harken::PlayableInstanceTable::PreparedParentLinksProof& links) noexcept {
    if (parent.row == nullptr || parent.queueFutureAttemptCount > parent.storage.queueFutureAttempts.size() ||
        parent.queueFutureAttemptCount > parent.storage.queueFutureOwners.size()) return false;
    for (std::uint32_t index = 0; index < parent.queueFutureAttemptCount; ++index) {
        const auto token = parent.storage.queueFutureAttempts[index];
        auto& owner = parent.storage.queueFutureOwners[index];
        auto* child = FindFrontierAttempt(engine, token);
        if (owner.engine != &engine || owner.committed || owner.rootLinkDeferred ||
            owner.originalParentLinks != nullptr || child == nullptr || child->row == nullptr ||
            FindFrontierAttempt(engine, owner.parent) != &parent ||
            owner.parent.generation != parent.storage.generation ||
            owner.child.slot != token.slot || owner.child.generation != token.generation ||
            !child->queueFutureExecution || child->queueFutureParent.slot != owner.parent.slot ||
            child->queueFutureParent.generation != owner.parent.generation ||
            child->storage.phase != harken::EngineFrontierAttemptPhase::Preparing ||
            engine.ResolvePlayableService(child->continuationService) != child->row ||
            child->continuationPartition.slot != child->row->partition.slot ||
            child->continuationPartition.generation != child->row->partition.generation ||
            child->row->invocation != parent.row->invocation ||
            child->row->invocationGeneration != parent.row->invocationGeneration ||
            !engine.playableInstances.MatchesPreparedOriginalAncestry(links,
                child->row->ownerInstance, parent.row->rootInstance)) return false;
        if (child->row->QueueFiling().queueSameProgramKey) {
            if (child->variableControlNestedQueueSuccessor.Handle() != 0 ||
                child->queueSuccessorVoiceStartCount != 0) return false;
            continue;
        }
        if (!child->variableControlNestedQueueSuccessor.Valid() ||
            child->variableControlNestedQueueSuccessor.Parent() != child->row->ownerInstance) return false;
        auto& tree = child->playableTreeExecutor;
        std::array<const harken::PreparedPlayableInstance*, 2u * harken::kMaxKnownScheduleLeaves + 1u> census{};
        const auto count = tree.PreparedInstanceCensusCount();
        if (count == 0 || count > census.size() || tree.InstanceCommitProofsHeld() ||
            !tree.ProveInstanceCommits(&engine.playableInstances, &child->variableControlNestedQueueSuccessor))
            return false;
        if (ScheduleSourceNativeForestOwner(engine, parent) != nullptr &&
            !tree.ProveParentLinks(engine.playableInstances, &child->variableControlNestedQueueSuccessor))
            return false;
        for (std::size_t node = 0; node < count; ++node) {
            census[node] = tree.PreparedInstanceCensusToken(node);
            if (census[node] == nullptr) return false;
        }
        if (!tree.IssueOriginalPreparedInstanceLifetimes(engine.playableInstances,
                {census.data(), count}, engine.originalPlayableLifetimeHolders) ||
            !ProvePreparedQueueFutureVoiceCommits(engine, *child)) return false;
        owner.originalParentLinks = &links;
    }
    return true;
}

bool PreparePendingReplacementQueueCurrentFactoryOutputs(harken::Engine& engine,
    harken::EngineActionPlayScratch& child, harken::EngineActionPlayScratch& producer,
    const harken::EngineImmediateEntryAttempt& attempt) noexcept {
    if (!engine.MatchesPendingVariableReplacementProducer(child, producer, attempt) ||
        !engine.MatchesPendingVariableReplacementBatch(child, producer, attempt) || child.row == nullptr ||
        child.frontierQueueCount > child.storage.frontierQueues.size() ||
        child.voiceStartCount > child.voiceStarts.size()) return false;
    const auto* links = child.playableTreeExecutor.OriginalPreparedParentLinks(engine.playableInstances);
    for (std::uint32_t index = 0; index < child.voiceStartCount; ++index) {
        auto& voice = child.voiceStarts[index];
        if (!engine.HasOriginalSingleLedgerCommit(voice)) continue;
        if (links == nullptr || !engine.preparedVoiceCommandBatchProof.Valid()) return false;
        const auto decision = voice.ledgerPreparation.completionMutation.owner.singleDecision;
        harken::EngineFrontierQueueCurrentOwnerContext* current = nullptr;
        harken::EnginePlayableServiceRow* service = nullptr;
        for (std::uint32_t queueIndex = 0; queueIndex < child.frontierQueueCount; ++queueIndex) {
            auto& queue = child.storage.frontierQueues[queueIndex];
            if (!queue.current.decision.Valid() || !SameCanonicalDecision(queue.current.decision.Token(), decision)) continue;
            if (current != nullptr || queue.current.leafCount != 1 || queue.current.voices[0] != &voice ||
                !engine.MatchesPendingVariableReplacementQueueIssuer(child, queue, attempt.root, attempt.generation))
                return false;
            current = &queue.current;
            service = engine.ResolvePlayableService(current->service);
        }
        if (current == nullptr || service == nullptr ||
            service->identity.slot >= engine.originalPlayableServiceLifetimeHolders.size()) return false;
        auto& proof = current->originalSingleDecisionCommitProof;
        if (proof.Valid()) {
            if (!proof.Associated(&engine.decisions, &current->decision) || proof.Sequence() != producer.row->ticket ||
                !SameCanonicalDecision(proof.Token(), decision)) return false;
        } else if (!engine.decisions.ProvePreparedReservationCommit(current->decision,
                current->decision.OriginalRequest(), producer.row->ticket, &proof)) return false;
        harken::Engine::OriginalSingleCurrentHolder* issued = nullptr;
        if (!engine.PrepareOriginalSingleCurrentFromFactoryOutputs(voice,
                engine.originalPlayableServiceLifetimeHolders[service->identity.slot], *links, current->decision,
                child.voiceStarts.Owners()[index].armCommitProof, child.voiceStarts.Owners()[index].voiceCommitProof,
                engine.preparedVoiceCommandBatchProof, &issued) || issued == nullptr) return false;
    }
    return true;
}

bool CompleteVariableControlInitialPlacement(
    harken::Engine& engine, harken::EngineActionPlayScratch* scratch,
    harken::LogicCommitSequence sequence, bool* transientAdmission) noexcept {
    if (scratch == nullptr || scratch->row == nullptr || sequence == 0) return false;
    auto& row = *scratch->row;
    auto& queueRow = row;
    const auto base = StorageBasesForRow(engine, row).member;
    bool ok = true;
    harken::PostInput post{};
    post.currentFrame =
        engine.mixer.BlocksRendered() >
                UINT64_MAX / engine.config.blockFrames
            ? UINT64_MAX
            : engine.mixer.BlocksRendered() * engine.config.blockFrames;
    post.transportEpoch = engine.timelinePool.Epoch();
    post.logicCommitSequence = sequence;
    if (ok && !scratch->queueInitialResourcesPrepared && queueRow.queueMode && scratch->queueHasContinuation &&
        queueRow.QueueFiling().queueDecision.Valid() && queueRow.QueuePayload().queueCurrentOccurrence.generation != 0 &&
        scratch->voiceStartCount != 0) {
        harken::PlayableProgramKey completionProgram{};
        completionProgram.kind = harken::PlayableKindV1::Sound;
        completionProgram.stableId = queueRow.leaf.stableId;
        completionProgram.world = row.Invocation().worldGeneration;
        completionProgram.runtimeSemanticFingerprint =
            queueRow.leaf.expectedProgramSemanticFingerprint;
        const harken::CompletionOwnerRef owner =
            harken::CompletionOwnerRef::Single(
                queueRow.QueueFiling().queueDecision,
                scratch->voiceStarts[0].completionPredicate
                    .playbackFactsRevision);
        scratch->queueCurrentOwner = owner;
        harken::KnownCompletionPredicateV1 bound{};
        const auto renderOwner = engine.ledger.OwnerForRender(
            scratch->voiceStarts[0].renderHandle);
        const bool pin = engine.timelineOccurrences.TryPinCompletionOwner(
            queueRow.QueuePayload().queueCurrentOccurrence, owner);
        const bool bind = harken::BindKnownCompletionPredicate(
            scratch->voiceStarts[0].completionPredicate,
            completionProgram, owner, &bound);
        const bool mutation = renderOwner.live &&
            engine.ledger.BindCompletionMutation(
                renderOwner.ledgerSlot,
                {queueRow.QueuePayload().queueCurrentOccurrence, owner});
        scratch->queueCompletionOwnerPinned = pin;
        scratch->queueCompletionMutationCount = mutation ? 1u : 0u;
        if (!pin && mutation && renderOwner.live) {
            (void)engine.ledger.ClearCompletionMutationExact(
                renderOwner.ledgerSlot,
                {queueRow.QueuePayload().queueCurrentOccurrence, owner});
            scratch->queueCompletionMutationCount = 0;
        }
        ok = pin && bind && mutation && ok;
        if (ok) {
            queueRow.QueuePayload().queueCurrentCompletion = bound;
            queueRow.QueuePayload().queueCompletionFrame = queueRow.hasZeroWorkCompletion
                ? std::max(bound.absoluteLogicalCompleteFrame,
                           queueRow.zeroWorkCompletionFrame)
                : bound.absoluteLogicalCompleteFrame;
            harken::PlayableWorldViewV1 queueWorld{};
            const harken::ContainerProgramViewV3* queueProgram = nullptr;
            const auto continuationStatus =
                ResolveQueueProgram(engine, queueRow, &queueWorld, &queueProgram) !=
                        QueueProgramResolveStatus::Ok ||
                    queueProgram == nullptr
                    ? QueueContinuationPrepareStatus::Failed
                    : PrepareQueueContinuation(engine, queueWorld,
                                               *queueProgram, queueRow, {});
            if (continuationStatus == QueueContinuationPrepareStatus::Deferred) {
                queueRow.queueSignalOnlyNoOverlap = true;
            } else if (continuationStatus !=
                       QueueContinuationPrepareStatus::Prepared) {
                ok = false;
            }
        }
    }
    std::uint32_t frozenMemberIndex = 0;
    const auto postMembers = [&](std::uint32_t offset,
                                 std::uint32_t count) noexcept {
        bool postedAll = true;
        for (std::uint32_t index = 0; index < count; ++index) {
            const std::size_t logicalSlot = base + offset + index;
            auto* program = ResolveInitialMemberProgram(engine, logicalSlot);
            const auto& reference = engine.ReadPlayableMemberReference(logicalSlot);
            auto* resourceOwner = engine.ResolvePlayableService(reference.service);
            if (program == nullptr || resourceOwner == nullptr ||
                reference.memberOffset >= engine.playableStorage.currentEventStride) return false;
            auto* record = engine.ResolveMemberProgram(reference);
            if (record == nullptr) return false;
            record->events[0].logicCommitSequence = sequence;
            program->transactionId = sequence;
            const harken::PostResult posted =
                engine.timelinePlanner.PostPlay(
                    FrozenInitialQueueProgram(*resourceOwner,
                        resourceOwner->queueMode ? 0u : frozenMemberIndex++, *program), post);
            postedAll =
                (posted.status == harken::PostStatus::Reserved ||
                 posted.status == harken::PostStatus::Rescheduled) &&
                postedAll;
        }
        return postedAll;
    };
    if (ok && !row.variableControlIndependentFrontier &&
        !row.pendingImmediateEntry) {
        ok = postMembers(0, row.variableControlDiscreteMemberCount) && ok;
        ok = postMembers(row.variableControlContinuousMemberOffset,
                         row.variableControlContinuousMemberCount) &&
             ok;
    }
    PublishInitialQueuePrograms(row);
    if (&queueRow != &row) PublishInitialQueuePrograms(queueRow);
    const auto reserveGroup = [&](harken::EnginePlayableServiceRow& service,
                                  harken::DecisionToken decision,
                                  const harken::TimelineArmToken* members,
                                  std::uint32_t count) noexcept {
        if (count == 0 && (!row.variableControlIndependentFrontier || !decision.Valid())) return true;
        harken::ScheduleGroupSliceInput group{};
        group.executeFrame = row.startFrame;
        group.decision = decision;
        group.members = members;
        group.memberCount = static_cast<std::uint16_t>(count);
        if (row.pendingImmediateEntry) {
            const bool discrete =
                decision.slot == service.variableControlDiscreteDecision.slot &&
                decision.generation == service.variableControlDiscreteDecision.generation;
            auto& identity = discrete
                ? service.InitialLaneDiscreteGroup()
                : service.InitialLaneContinuousGroup();
            auto& held = scratch->privateInitialVcPageCohort;
            if (&service == &row && held.backing ==
                    harken::EngineActionPlayScratch::PrivateInitialVcPageCohort::Backing::ImmediateLane &&
                !held.laneAcceptedOriginals) {
                const auto side = discrete ? 0u : 1u;
#if defined(HARKEN_TEST_TIMELINE_CAPACITY_OVERRIDE)
                if (side == 1 && harken::detail::ConsumePrivateVcSecondSideFailureForTest()) return false;
#endif
                const auto& frozen = held.descriptors[side];
                if (held.sequence != sequence || held.frame != row.startFrame ||
                    held.attemptGeneration != scratch->storage.generation ||
                    held.cohortRoot != row.Invocation().actionFiring || identity.Valid() ||
                    frozen.members != group.members || frozen.memberCount != group.memberCount ||
                    !SameCanonicalDecision(frozen.decision, decision) ||
                    (!held.laneTransferRequired &&
                     !ValidatePrivateInitialVcLaneGroup(engine, held.cohortRoot,
                        held.laneSides[side], group))) return false;
                if (held.laneTransferRequired) {
                    identity = engine.ConsumeOriginalQueueLaneGroup(
                        std::move(held.laneTransferProofs[side]));
                    if (!identity.Exact()) return false;
                } else {
                    identity = held.laneSides[side];
                }
                held.laneSides[side] = {};
            } else if (!engine.ReserveOriginalQueueLaneGroup(
                    row.Invocation().actionFiring, row.startFrame, group,
                    engine.timelineArms, &identity)) return false;
            if (identity.committedRow >= UINT32_MAX) return false;
            const harken::PreparedGroupToken pages{
                static_cast<std::uint32_t>(identity.committedRow),
                identity.rowClaimGeneration};
            if (discrete)
                service.variableControlDiscretePages = pages;
            else service.variableControlContinuousPages = pages;
            if (&service != &row && !engine.SealPendingVariableGroupInitialSideNativeGroup(
                    *scratch, service, discrete, identity, group)) return false;
            if (held.laneTransferRequired || held.laneAcceptedOriginals) return true;
            auto* attempt = FindImmediateEntryAttempt(
                engine, row.Invocation().actionFiring);
            if (attempt == nullptr || !attempt->lane.Valid()) return false;
            for (std::uint32_t member = 0; member < count; ++member) {
                harken::ImmediateLaneMemberManifest declaration{};
                if (!BuildInitialVcLaneMemberManifest(engine, row, identity,
                        members[member], &declaration) ||
                    !engine.immediateActionLane.DeclareMember(attempt->lane, declaration)) return false;
            }
            return true;
        }
        if (scratch->frontierOwnerBatchRegistered) {
            if (scratch->variableControlInitialCommittedSliceCount >=
                scratch->variableControlInitialCommittedSlices.size()) return false;
            auto& privatePages = scratch->privateInitialVcPageCohort;
            if (privatePages.pageTransferRequired && privatePages.sequence == 0) return false;
            if (privatePages.sequence != 0) {
                if (sequence != privatePages.sequence ||
                    scratch->storage.generation != privatePages.attemptGeneration ||
                    group.executeFrame != privatePages.frame) return false;
                for (std::size_t side = 0; side < privatePages.sides.size(); ++side) {
                    const auto& held = privatePages.descriptors[side];
                    if (held.decision.slot != decision.slot ||
                        held.decision.generation != decision.generation) continue;
                    harken::TimelineArmObservation member{};
#if defined(HARKEN_TEST_TIMELINE_CAPACITY_OVERRIDE)
                    if (side == 1 && harken::detail::ConsumePrivateVcSecondSideFailureForTest())
                        return false;
#endif
                    if (!privatePages.sides[side].Valid() ||
                        held.memberCount != group.memberCount ||
                        held.members != group.members ||
                        group.memberCount != 1 || group.members == nullptr ||
                        group.members[0].slot != privatePages.members[side].slot ||
                        group.members[0].generation != privatePages.members[side].generation ||
                        group.members[0].renderSlot != privatePages.members[side].renderSlot ||
                        group.members[0].renderGeneration != privatePages.members[side].renderGeneration ||
                        !engine.timelineArms.Observe(privatePages.members[side], &member) ||
                        member.parentGroup.decision.slot != decision.slot ||
                        member.parentGroup.decision.generation != decision.generation ||
                        member.memberIndex != 0) return false;
                    auto& destination = scratch->variableControlInitialCommittedSlices[
                        scratch->variableControlInitialCommittedSliceCount];
                    if (destination.Valid()) return false;
                    if (privatePages.pageTransferRequired) {
                        if (!privatePages.pageTransferProofs[side].MatchesOriginalScope(
                                privatePages.sides[side], privatePages.pageTransferScope,
                                group, engine.timelineArms)) return false;
                        auto consumed = harken::ScheduledTransactionPool::ConsumePreparedPageGroupTransfer(
                            std::move(privatePages.pageTransferProofs[side]));
                        privatePages.pageConsumedSideIdentities[side] = consumed.identity;
                        destination = std::move(consumed.owner);
                    } else if (!engine.timelinePool.CommitPreparedScheduleGroupSlice(
                            &privatePages.sides[side],
                            &scratch->variableControlInitialCommittedSlices[
                                scratch->variableControlInitialCommittedSliceCount],
                            row.variableControlIndependentFrontier)) return false;
                    ++scratch->variableControlInitialCommittedSliceCount;
                    return true;
                }
                return false;
            }
            harken::PreparedScheduleGroupSlice prepared{};
            if (engine.timelinePool.PrepareScheduleGroupSlice(group, engine.timelineArms, &prepared) !=
                harken::ScheduleGroupReserveStatus::Committed) return false;
            if (!engine.timelinePool.CommitPreparedScheduleGroupSlice(&prepared,
                    &scratch->variableControlInitialCommittedSlices[
                        scratch->variableControlInitialCommittedSliceCount], row.variableControlIndependentFrontier)) {
                (void)engine.timelinePool.CancelPreparedScheduleGroupSlice(&prepared);
                return false;
            }
            ++scratch->variableControlInitialCommittedSliceCount;
            return true;
        }
        return engine.timelinePool.ReserveScheduleGroupSlice(
                   group, engine.timelineArms) ==
               harken::ScheduleGroupReserveStatus::Committed;
    };
    ok = reserveGroup(row, row.variableControlDiscreteDecision,
                      row.variableControlInitialArms.Discrete().data(),
                      row.variableControlInitialDiscreteMemberCount) &&
         ok;
    ok = reserveGroup(row,
             row.variableControlContinuousDecision,
             row.variableControlInitialArms.Continuous().data(),
             row.variableControlInitialContinuousMemberCount) &&
         ok;
    if (row.variableControlIndependentFrontier) {
        for (std::uint32_t index = 0; index < scratch->variableControlNestedVariableControlCount; ++index) {
            auto* control = engine.ResolvePlayableService(scratch->variableControlNestedServices[index]);
            if (control == nullptr) { ok = false; continue; }
            ok = reserveGroup(*control, control->variableControlDiscreteDecision, control->variableControlInitialArms.Discrete().data(),
                control->variableControlInitialDiscreteMemberCount) && ok;
            ok = reserveGroup(*control, control->variableControlContinuousDecision,
                control->variableControlInitialArms.Continuous().data(),
                control->variableControlInitialContinuousMemberCount) && ok;
            control->phase = harken::EnginePlayableStartPhase::AwaitingArmAck;
        }
    }
    if (!row.pendingImmediateEntry &&
        (row.scheduleLeafCount != 0 || row.variableControlIndependentFrontier)) {
        std::uint32_t page = 0;
        const harken::HorizonPageHeader* header = nullptr;
        const bool pageResolved =
            engine.timelinePool.PageForFrame(row.startFrame, &page) &&
            page != UINT32_MAX &&
            (header = engine.timelinePool.Page(page)) != nullptr &&
            header->pageGeneration != 0 &&
            header->pageGeneration <= UINT32_MAX;
        ok = pageResolved && ok;
        if (pageResolved) {
            const harken::PreparedGroupToken pages{
                page + 1u,
                static_cast<std::uint32_t>(header->pageGeneration)};
            if (row.variableControlDiscreteDecision.Valid()) {
                row.variableControlDiscretePages = pages;
            }
            if (row.variableControlContinuousDecision.Valid()) {
                row.variableControlContinuousPages = pages;
            }
            if (row.variableControlIndependentFrontier) {
                for (std::uint32_t index = 0; index < scratch->variableControlNestedVariableControlCount; ++index) {
                    auto* control = engine.ResolvePlayableService(scratch->variableControlNestedServices[index]);
                    if (control == nullptr) { ok = false; continue; }
                    if (control->variableControlDiscreteDecision.Valid()) control->variableControlDiscretePages = pages;
                    if (control->variableControlContinuousDecision.Valid()) control->variableControlContinuousPages = pages;
                }
            }
        }
        row.phase = harken::EnginePlayableStartPhase::AwaitingArmAck;
    } else if (row.pendingImmediateEntry) {
        row.phase = harken::EnginePlayableStartPhase::PendingImmediateEntry;
    } else if (!row.pendingImmediateEntry) {
        row.phase = harken::EnginePlayableStartPhase::Started;
        row.controlLifecycle = harken::PlayableControlLifecycle::Active;
    }
    auto frontierFailure = VnRuntimeFaultCategory{VN_RUNTIME_FAULT_INTERNAL_STATE};
    if (ok && row.variableControlIndependentFrontier && scratch->initialQueueSignalAdmission == nullptr) {
        const auto frontier =
            PrepareInitialVariableControlFrontier(engine, *scratch, sequence);
        if (frontier == InitialFrontierPrepareStatus::TransientAdmission) {
            if (!RollbackCommittedVariableControlInitial(engine, scratch)) {
                if (!engine.runtimeRecreateRequired &&
                    engine.HasObservedOriginalPreparingStorageWait(scratch->storage)) {
                    if (transientAdmission != nullptr) *transientAdmission = true;
                    return false;
                }
                engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
                return false;
            }
            if (transientAdmission != nullptr) *transientAdmission = true;
            return false;
        }
        ok = frontier == InitialFrontierPrepareStatus::Ready;
        frontierFailure = FrontierFailureCategory(frontier);
    }
    if (!ok) {
        engine.RequireRecreation(frontierFailure);
        (void)RollbackCommittedVariableControlInitial(engine, scratch);
        return false;
    }
    return ok;
}

bool CommitPreparedVariableControlInitial(
    harken::Engine& engine,
    harken::EngineActionPlayScratch* scratch,
    harken::LogicCommitSequence sequence,
    bool* transientAdmission, bool publishLinks) noexcept {
    if (scratch == nullptr || !scratch->prepared ||
        !scratch->variableControl || scratch->row == nullptr ||
        sequence == 0) {
        return false;
    }
    harken::EnginePlayableServiceRow& row = *scratch->row;
    auto& queueRow = row;
    const PlayableStorageBases storageBases = StorageBasesForRow(engine, row);
    const std::size_t base = storageBases.member;
    const PlayableStorageBases bases = StorageBasesForRow(engine, row);
    if (!PrepareInitialVariableControlOwners(engine, scratch)) return false;
    const bool treeOwnsCommit = scratch->variableControlTreeTokensAdopted ||
        scratch->variableControlOuterTreeTokensAdopted;
    if (!publishLinks && (!treeOwnsCommit || !scratch->playableTreeExecutor.ParentLinkProofHeld())) return false;
    const bool actionOwnsVariableControlResources = treeOwnsCommit;
    bool ok = true;
    ok = scratch->variableControlNestedFrontierCount ==
             scratch->variableControlContainerRowCount &&
         scratch->variableControlNestedFrontierCount <=
             scratch->variableControlNestedModes.size() &&
         ok;
    if (!actionOwnsVariableControlResources) {
        for (std::uint32_t index = 0; index < scratch->selectionPlayCount;
             ++index) {
            ok = engine.selectionMemory.CommitPreparedPlay(
                     &scratch->selectionPlays[index], sequence) ==
                     harken::SelectionMemoryStatusV1::Ok &&
                 ok;
        }
    }
    if (!actionOwnsVariableControlResources) scratch->selectionPlayCount = 0;
    if (!actionOwnsVariableControlResources &&
        scratch->variableControlDiscreteDecision.Valid()) {
        harken::DecisionToken committed{};
        const bool decisionCommitted =
            engine.decisions.CommitPreparedReservation(
                &scratch->variableControlDiscreteDecision, sequence,
                &committed);
        ok = decisionCommitted &&
             committed.slot == row.variableControlDiscreteDecision.slot &&
             committed.generation ==
                 row.variableControlDiscreteDecision.generation &&
             ok;
    }
    if (!actionOwnsVariableControlResources &&
        scratch->variableControlContinuousDecision.Valid()) {
        harken::DecisionToken committed{};
        const bool decisionCommitted =
            engine.decisions.CommitPreparedReservation(
                &scratch->variableControlContinuousDecision, sequence,
                &committed);
        ok = decisionCommitted &&
             committed.slot == row.variableControlContinuousDecision.slot &&
             committed.generation ==
                 row.variableControlContinuousDecision.generation &&
             ok;
    }
    if (scratch->variableControlTreeTokensAdopted) {
        ok = scratch->playableTreeExecutor.Commit(
                 engine.playableInstances, sequence, publishLinks) &&
             ok;
    } else if (scratch->variableControlOuterTreeTokensAdopted) {
        ok = scratch->playableTreeExecutor.Commit(sequence, publishLinks) && ok;
    } else {
        if (scratch->variableControlOuterRoot.Valid()) {
            ok = engine.playableInstances.CommitPrepared(
                     &scratch->variableControlOuterRoot) &&
                 ok;
        }
        for (std::uint32_t index = 0;
             index < scratch->variableControlOuterPathChildCount; ++index) {
            ok = engine.playableInstances.CommitPrepared(
                     &scratch->variableControlOuterPathChildren[index]) &&
                 ok;
        }
    }
    if (ok && publishLinks) ok = PublishCommittedQueueFutureRootLinks(engine, *scratch) &&
        PublishCommittedScheduleChildLinks(engine, *scratch);
    if (!ok) {
        const auto* pendingParent = engine.ResolvePlayableService(scratch->continuationService);
        const bool privatePendingEntry = scratch->directExecution && scratch->continuationExecution &&
            !scratch->initialForestPublication && !scratch->queueFutureExecution &&
            !scratch->continuationParentLinked &&
            scratch->storage.phase == harken::EngineFrontierAttemptPhase::PrivateCommitted &&
            FindFrontierAttempt(engine, scratch->continuationScheduleAttempt) == scratch &&
            pendingParent != nullptr && MatchesPendingScheduleEntryParent(engine, *scratch, *pendingParent);
        // A still-private delayed entry can refuse locally only after complete native rollback.
        if (!privatePendingEntry) engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
        if (!RollbackCommittedVariableControlInitial(engine, scratch))
            engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
        return false;
    }
    if (!scratch->variableControlTreeTokensAdopted &&
        scratch->instance.Valid()) {
        ok = engine.playableInstances.CommitPrepared(&scratch->instance) &&
             ok;
    }
    if (!scratch->variableControlTreeTokensAdopted) {
        ok = engine.containerPlayback.Commit(&scratch->variableControlControllerRow) && ok;
    }
    if (!actionOwnsVariableControlResources) {
        row.variableControlNestedVariableControlCount = 0;
        for (std::uint32_t index = 0;
             index < scratch->variableControlNestedVariableControlCount;
             ++index) {
        harken::DecisionToken nestedDecision{};
        const bool decisionCommitted =
            engine.decisions.CommitPreparedReservation(
                &scratch->variableControlNestedDecisions[index], sequence,
                &nestedDecision);
        if (decisionCommitted) {
            row.variableControlControllers[index].decision = nestedDecision;
            row.variableControlControllers[index].continuous =
                scratch->variableControlNestedDecisionContinuous[index];
            // Keep a partially published decision visible to the row-level
            // cleanup even when its matching VC token fails to commit below.
            row.variableControlNestedVariableControlCount =
                std::max(row.variableControlNestedVariableControlCount,
                         index + 1u);
        }
        ok = decisionCommitted && ok;
        harken::VariableControlInstanceToken committed{};
        const bool committedControl =
            engine.variableControlInstances.CommitPreparedAcquire(
                &scratch->variableControlNestedVariableControls[index],
                &committed);
        if (committedControl) {
            row.variableControlControllers[index].instance = committed;
            row.variableControlControllers[index].selectedOrdinal =
                scratch->variableControlNestedSelectedChildOrdinals[index];
            row.variableControlControllers[index].continuationOrdinal =
                scratch->variableControlNestedContinuationOrdinals[index];
            row.variableControlNestedVariableControlCount = index + 1u;
            if (!engine.variableControlInstances.ActivateSide(
                    committed,
                    row.variableControlControllers[index].continuous
                        ? harken::VariableControlSide::Continuous
                        : harken::VariableControlSide::Discrete,
                    row.variableControlControllers[index].decision,
                    row.variableControlControllers[index].continuous
                        ? row.variableControlContinuousBank
                        : row.variableControlDiscreteBank)) {
                ok = false;
            }
        }
        ok = committedControl && ok;
        }
    } else {
        for (std::uint32_t index = 0;
             index < scratch->variableControlNestedVariableControlCount;
             ++index) {
            row.variableControlControllers[index].selectedOrdinal =
                scratch->variableControlNestedSelectedChildOrdinals[index];
            row.variableControlControllers[index].continuationOrdinal =
                scratch->variableControlNestedContinuationOrdinals[index];
        }
    }
    if (!scratch->variableControlTreeTokensAdopted) {
        for (std::uint32_t index = 0;
             index < scratch->variableControlChildCount; ++index) {
            if (scratch->storage.variableControlScheduleOwned[index] == 0 &&
                scratch->variableControlChildren[index].Valid()) {
                ok = engine.playableInstances.CommitPrepared(
                         &scratch->variableControlChildren[index]) &&
                     ok;
            }
        }
        if (scratch->variableControlNestedQueueSuccessor.Valid()) {
            ok = engine.playableInstances.CommitPrepared(
                     &scratch->variableControlNestedQueueSuccessor) &&
                 ok;
        }
        for (std::uint32_t index = 0;
             index < scratch->variableControlLeafChildCount; ++index) {
            if (scratch->variableControlLeafChildren[index].Valid()) {
                ok = engine.playableInstances.CommitPrepared(
                         &scratch->variableControlLeafChildren[index]) &&
                     ok;
            }
        }
        for (std::uint32_t index = 0;
             index < scratch->variableControlContainerRowCount; ++index) {
            if (scratch->variableControlContainerRows[index].Valid()) {
                ok = engine.containerPlayback.Commit(
                         &scratch->variableControlContainerRows[index]) &&
                     ok;
            }
        }
    }
    const auto initialChildOf = [&](harken::PlayableInstanceHandle container) {
        const auto directChild = [&](harken::PlayableInstanceHandle candidate) {
            for (std::uint32_t depth = 0; candidate != 0 &&
                 depth < engine.playableInstances.Capacity(); ++depth) {
                const auto view = engine.playableInstances.Classify(candidate);
                if (!view.live) break;
                if (view.parent == container) return candidate;
                candidate = view.parent;
            }
            return harken::PlayableInstanceHandle{};
        };
        // Future Queue attempts can commit first; only the initial prepared
        // topology identifies the child whose completion this row awaits.
        for (std::uint32_t member = 0; member < row.scheduleLeafCount; ++member)
            if (const auto child = directChild(scratch->variableControlLeafHandles[member])) return child;
        if (const auto child = directChild(row.rootInstance)) return child;
        for (std::uint32_t child = 0; child < scratch->variableControlChildCount; ++child)
            if (const auto selected = directChild(scratch->variableControlChildren[child].Handle())) return selected;
        return harken::PlayableInstanceHandle{};
    };
    for (std::uint32_t index = 0;
         index < scratch->variableControlContainerRowCount; ++index) {
        const auto container =
            scratch->variableControlContainerRows[index].Instance();
        harken::ContainerPlaybackRow nestedController{};
        if (engine.containerPlayback.Capture(container, &nestedController) &&
            nestedController.mode == static_cast<std::uint8_t>(harken::ContainerModeV1::VariableControl)) continue;
        const auto child = initialChildOf(container);
        if (child == 0) {
            ok = false;
            continue;
        }
        const auto childView = engine.playableInstances.Classify(child);
        ok = engine.containerPlayback.SetActiveChild(
                 container, child, childView.scheduleEpoch) &&
             ok;
    }
    for (std::uint32_t index = 0;
         index < scratch->variableControlOuterPathContainerRowCount; ++index) {
        auto& containerRow = scratch->variableControlOuterPathContainerRows[index];
        if (!scratch->variableControlOuterTreeTokensAdopted &&
            !engine.containerPlayback.Commit(&containerRow)) {
            ok = false;
            continue;
        }
        const auto container = containerRow.Instance();
        const auto child = initialChildOf(container);
        if (child == 0) {
            ok = false;
            continue;
        }
        const auto childView = engine.playableInstances.Classify(child);
        ok = engine.containerPlayback.SetActiveChild(
                 container, child, childView.scheduleEpoch) &&
             ok;
    }
    if (scratch->variableControlOuterContainerRow.Instance() != 0) {
        const auto outer = scratch->variableControlOuterContainerRow.Instance();
        if (!scratch->variableControlOuterTreeTokensAdopted &&
            !engine.containerPlayback.Commit(
                &scratch->variableControlOuterContainerRow)) {
            ok = false;
        } else {
            const auto child = initialChildOf(outer);
            if (child == 0) {
                ok = false;
            } else {
                const auto childView = engine.playableInstances.Classify(child);
                ok = engine.containerPlayback.SetActiveChild(
                         outer, child, childView.scheduleEpoch) &&
                     ok;
            }
        }
    }
    if (scratch->variableControlNestedQueueSuccessor.Valid()) {
        row.variableControlNestedQueueSuccessorInstance =
            scratch->variableControlNestedQueueSuccessor.Handle();
        row.variableControlNestedQueueSuccessorEpoch =
            scratch->variableControlNestedQueueSuccessor.ScheduleEpoch();
        row.variableControlNestedQueueSuccessorOrdinal =
            scratch->variableControlNestedQueueSuccessorOrdinal;
    }
    if (!scratch->queueInitialResourcesPrepared) {
        ok = CommitPreparedQueueResources(engine, scratch, queueRow, sequence) && ok;
    } else if (queueRow.QueueFiling().queueConditional.Valid()) {
        queueRow.queueContinuationPrepared = true;
        ++queueRow.pendingFutureCount;
        if (queueRow.QueueFiling().queueSuccessorProgramBank != nullptr) {
            queueRow.QueueFiling().queueSuccessorProgramBank->groups[0] = queueRow.QueueFiling().queueArmGroup;
            queueRow.QueueFiling().queueSuccessorProgramBank->transition = queueRow.QueueFiling().queueTransition;
            queueRow.QueueFiling().queueSuccessorProgramBank->published = !queueRow.queueTimingPending;
        }
    }
    if (!treeOwnsCommit) {
        for (std::uint32_t index = 0; index < scratch->voiceStartCount;
             ++index) {
            ok = CommitPreparedTimelineVoiceStart(
                     engine, &scratch->voiceStarts[index], sequence) &&
                 ok;
        }
    }
    if (!actionOwnsVariableControlResources) {
        harken::VariableControlInstanceToken committedInstance{};
        const bool instanceCommitted =
            engine.variableControlInstances.CommitPreparedAcquire(
                &scratch->variableControlInstance, &committedInstance);
        ok = instanceCommitted &&
             committedInstance.slot == row.variableControlInstance.slot &&
             committedInstance.generation ==
                 row.variableControlInstance.generation &&
             ok;
    }
    row.ticket = sequence;
    row.schedule.transactionId = sequence;
    if (!ok) {
        engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
        (void)RollbackCommittedVariableControlInitial(engine, scratch);
        return false;
    }
    const bool pendingNativePlacement = InitialNativePlacementOwner(engine, *scratch) != nullptr;
    if (!pendingNativePlacement &&
        !CompleteVariableControlInitialPlacement(engine, scratch, sequence, transientAdmission))
        return false;
    if (pendingNativePlacement) row.phase = harken::EnginePlayableStartPhase::AwaitingArmAck;
    if (!treeOwnsCommit) ok = CommitPreparedServiceOwner(&engine, &row) && ok;
    if (!treeOwnsCommit && &queueRow != &row)
        ok = CommitPreparedServiceOwner(&engine, &queueRow) && ok;
    if (!treeOwnsCommit) {
        for (std::uint32_t index = 0; index < scratch->variableControlNestedVariableControlCount; ++index) {
            auto* service = engine.ResolvePlayableService(scratch->variableControlNestedServices[index]);
            if (service == nullptr) { ok = false; continue; }
            service->variableControlInstance = row.variableControlControllers[index].instance;
            row.variableControlControllers[index].service = scratch->variableControlNestedServices[index];
            ok = CommitPreparedServiceOwner(&engine, service) && ok;
        }
    }
    row.actionPrepared = false;
    if (scratch->packLeaseOwned) {
        row.Invocation().packLease = scratch->packLease;
        row.Invocation().packPlaybackView = scratch->packPlaybackView;
        engine.TransferOriginalPreparingInvocationStorage(scratch->storage, row.Invocation());
        scratch->packLeaseOwned = false;
        scratch->packLease = {};
        scratch->packPlaybackView = {};
        scratch->packLeaseProvenance =
            harken::EngineActionPlayScratch::PackLeaseProvenance::RowOwned;
        auto& deferred = scratch->storage.deferredContainerOwner;
        if (deferred.active) {
            if (deferred.attemptGeneration != scratch->storage.generation ||
                row.Invocation().packLease.leaseToken !=
                    deferred.targetLease.leaseToken) {
                deferred.fault = true;
                engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
                return false;
            }
            deferred.service = row.identity;
            deferred.partition = row.partition;
            deferred.invocationGeneration = row.invocationGeneration;
            deferred.earliestFrame = row.startFrame;
            deferred.lease = harken::EngineActionPlayStorage::
                DeferredContainerOwner::LeaseDisposition::RowOwns;
        }
    }
    if (engine.forceActionVariableControlPostLeaseTransferFailureForTest) {
        engine.forceActionVariableControlPostLeaseTransferFailureForTest = false;
        return false;
    }
    scratch->prepared = false;
    scratch->variableControlCommitted = true;
    scratch->variableControl = false;
    return ok;
}

bool AppendPreparedQueueFutureCommands(harken::Engine& engine,
    const harken::EngineActionPlayScratch& parent, std::uint32_t& commandCount) noexcept {
    if (commandCount > engine.actionPlayCommandScratch.size()) return false;
    return VisitPreparedQueueFutureCommands(engine, parent, [&](const auto& command) noexcept {
        if (commandCount == engine.actionPlayCommandScratch.size()) return false;
        engine.actionPlayCommandScratch[commandCount++] = command;
        return true;
    });
}

harken::PlayableStartResult CommitVariableControlInitialStart(
    harken::Engine& engine, harken::EngineActionPlayScratch* scratch,
    harken::LogicCommitSequence provisionalTicket, bool ticketAlreadyIssued) noexcept {
    harken::PlayableStartResult result{};
    result.status = harken::PlayableStartStatus::Accepted;
    auto& row = *scratch->row;
    ImmediateActionPlan preparation{};
    preparation.engine = &engine;
    preparation.emitter = row.Invocation().invocationEmitter;
    preparation.admittedImmediateFrame = row.startFrame;
    if (!PrepareInitialNestedQueueActionResources(preparation, *scratch)) {
        (void)CancelPreparedVariableControlInitial(engine, scratch);
        result.status = harken::PlayableStartStatus::Backpressure;
        return result;
    }
    std::uint32_t commandCount = 0;
    for (std::uint32_t index = 0; index < scratch->voiceStartCount;
         ++index) {
        const auto& prepared = scratch->voiceStarts[index];
        if (!harken::ValidatePreparedTimelineVoiceStartRoutingV1(engine, prepared) ||
            prepared.commandCount > engine.actionPlayCommandScratch.size() - commandCount) {
            (void)CancelPreparedVariableControlInitial(engine, scratch);
            result.status = harken::PlayableStartStatus::Backpressure;
            return result;
        }
        std::copy_n(prepared.commands.begin(), prepared.commandCount,
                    engine.actionPlayCommandScratch.begin() + commandCount);
        commandCount += prepared.commandCount;
    }
    if (!AppendPreparedQueueFutureCommands(engine, *scratch, commandCount)) {
        (void)CancelPreparedVariableControlInitial(engine, scratch);
        result.status = harken::PlayableStartStatus::Backpressure;
        return result;
    }
    auto& commands = scratch->directCommandReservation;
    const bool commandsReserved = commandCount == 0 ||
        (AdmitCommandBatch(engine, commandCount) &&
         engine.commands.ReserveBatch(commandCount, &commands) &&
         PrepareVoiceCommandBatch(engine, &commands,
             {engine.actionPlayCommandScratch.data(), commandCount}));
    if (!commandsReserved) {
        (void)CancelPreparedVariableControlInitial(engine, scratch);
        result.status = harken::PlayableStartStatus::Backpressure;
        return result;
    }
    scratch->directCommandsReserved = commandCount != 0;
    harken::LogicCommitSequence sequence = provisionalTicket;
    if (!ticketAlreadyIssued && (engine.logicCommits.TryIssue(&sequence) !=
            harken::LogicCommitCoordinator::IssueStatus::Issued ||
        sequence != provisionalTicket)) {
        if (commandCount != 0) {
            engine.commands.CancelReservedBatch(&commands);
            scratch->directCommandsReserved = false;
        }
        (void)CancelPreparedVariableControlInitial(engine, scratch);
        engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
        result.status = harken::PlayableStartStatus::RuntimeRecreateRequired;
        return result;
    }
    bool transientAdmission = false;
    bool committed = CommitPreparedVariableControlInitial(
        engine, scratch, sequence, &transientAdmission);
    if (committed && scratch->continuationExecution) {
        for (std::uint32_t index = 0; index < scratch->frontierServiceCount; ++index) {
            auto* wrapper = engine.ResolvePlayableService(scratch->storage.frontierServices[index].service);
            if (wrapper == nullptr || !wrapper->frontierChildService.Valid()) continue;
            auto* child = engine.ResolvePlayableService(wrapper->frontierChildService);
            if (child == nullptr || !harken::PlayableTreeExecutor::ServiceActiveChild(
                    engine.playableInstances, engine.containerPlayback, wrapper->ownerInstance,
                    child->ownerInstance)) {
                committed = false;
                break;
            }
            wrapper->activeLeafInstance = 0;
            wrapper->pendingFutureCount = 1;
            wrapper->ticket = sequence;
            wrapper->terminalObserved = false;
            wrapper->phase = harken::EnginePlayableStartPhase::AwaitingArmAck;
        }
    }
    if (committed && scratch->continuationExecution) {
        scratch->continuationParentLinked = true;
        committed = harken::PlayableTreeExecutor::ServiceActiveChild(engine.playableInstances,
            engine.containerPlayback, scratch->continuationParentSnapshot.instance,
            scratch->continuationChildRoot);
    }
    if (committed && scratch->continuationExecution && engine.forceContainerLoopPostFailureForTest) {
        engine.forceContainerLoopPostFailureForTest = false;
        if (commandCount != 0) {
            if (!engine.commands.CancelReservedBatchExact(&commands)) {
                engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
                result.status = harken::PlayableStartStatus::RuntimeRecreateRequired;
                return result;
            }
            scratch->directCommandsReserved = false;
            scratch->storage.initialVcExactCommandAttemptGeneration = scratch->storage.generation;
            scratch->storage.initialVcExactCommandCount = commandCount;
        }
        if (!RollbackCommittedVariableControlInitial(engine, scratch)) {
            engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
            result.status = harken::PlayableStartStatus::RuntimeRecreateRequired;
        } else result.status = harken::PlayableStartStatus::Backpressure;
        return result;
    }
    if (committed) committed = PublishInitialVariableControlFrontier(engine, *scratch);
    if (committed) scratch->storage.phase = harken::EngineFrontierAttemptPhase::Published;
    if (commandCount != 0) {
        if (committed) {
            PublishVoiceCommandBatch(engine,
                &commands, {engine.actionPlayCommandScratch.data(), commandCount});
        } else if (!transientAdmission) {
            if (!engine.commands.CancelReservedBatchExact(&commands)) {
                engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
                result.status = harken::PlayableStartStatus::RuntimeRecreateRequired;
                return result;
            }
            scratch->storage.initialVcExactCommandAttemptGeneration = scratch->storage.generation;
            scratch->storage.initialVcExactCommandCount = commandCount;
        }
        scratch->directCommandsReserved = false;
    }
    if (!committed) {
        if (transientAdmission && !engine.runtimeRecreateRequired) {
            result.status = harken::PlayableStartStatus::Backpressure;
            return result;
        }
        engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
        result.status = harken::PlayableStartStatus::RuntimeRecreateRequired;
        return result;
    }
    PublishMonitorInitialSelections(engine, *scratch, !scratch->continuationExecution);
    result.instance = PublicPlayableInstance(*scratch->row);
    result.ticket = sequence;
    return result;
}

harken::QueueSequenceStepStatus ResolveQueueStep(
    harken::Engine& engine, const harken::ContainerProgramViewV3& program,
    const harken::RandomQueueSeedContext& randomSeed,
    const harken::EffectiveQueueState& current,
    harken::EffectiveQueueState* outNext) noexcept {
    if (program.mode == harken::ContainerModeV1::SequenceQueue) {
        const auto order = harken::BuildSequenceQueueOrder(program, engine.queuePermutationScratch);
        return harken::ResolveSequenceQueueStep(program, order, current, outNext);
    }
    if (program.mode != harken::ContainerModeV1::RandomQueue ||
        engine.queueSelectionChildScratch.size() < program.childCount ||
        engine.queueRemainingScratch.size() < program.childCount ||
        engine.queuePermutationScratch.size() < program.childCount) {
        return harken::QueueSequenceStepStatus::Invalid;
    }
    return harken::ResolveRandomQueueStep(
        program, randomSeed, current,
        engine.queueSelectionChildScratch.data(),
        engine.queueRemainingScratch.data(),
        engine.queuePermutationScratch.data(),
        static_cast<std::uint32_t>(engine.queuePermutationScratch.size()),
        outNext);
}

} // namespace harken_api
