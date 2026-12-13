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

#include "DeferredAction.h"
#include "DeferredClaims.h"
#include "EntryOwnership.h"
#include "../playback/PlaybackCancellation.h"
#include "../playback/PlaybackControl.h"
#include "../playback/PlaybackPreparation.h"
#include "../playback/PlaybackRetirement.h"
#include "../playback/PlaybackTypes.h"

namespace harken_api {

bool CommitPlayableExecution(
    harken::Engine& engine, harken::EngineActionPlayScratch* scratch) noexcept;

void ServiceDeferredContainerRetryAfterRollback(
    harken::Engine& engine, harken::EngineActionPlayScratch& scratch) noexcept {
    auto& owner = scratch.storage.deferredContainerOwner;
    using Lease = harken::EngineActionPlayStorage::DeferredContainerOwner::LeaseDisposition;
    using Stage = harken::EngineActionPlayStorage::VariableControlRollbackStage;
    if (!owner.active || owner.fault || !owner.retryRequested ||
        !owner.resourcesReleased ||
        scratch.storage.variableControlRollbackStage != Stage::ParentReleased)
        return;
    const auto fault = [&]() noexcept {
        owner.fault = true;
        engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
    };
    harken::ActionDeferredRecordToken recordToken{};
    harken::ActionDeferredRecord record{};
    harken::ActionDeferredRecordState recordState =
        harken::ActionDeferredRecordState::Free;
    harken::DeferredIntentToken poolToken{};
    harken::ActionDeferredPairState pair{};
    if (owner.attemptGeneration != scratch.storage.generation ||
        owner.lease != Lease::RecordOwns || scratch.row != nullptr ||
        !scratch.storage.ownerLedger.Empty() ||
        scratch.playableTreeExecutor.OwnerTokenCount() != 0 ||
        !engine.actionDeferredRecords.CaptureAt(
            owner.recordToken.slot, &recordToken, &record, &recordState) ||
        recordToken.generation != owner.recordToken.generation ||
        !engine.actionDeferredRecords.PoolToken(recordToken, &poolToken) ||
        poolToken.slot != owner.poolToken.slot ||
        poolToken.generation != owner.poolToken.generation ||
        !engine.actionDeferredRecords.InspectPair(
            engine.timelineDeferred, poolToken, recordToken, &pair) ||
        pair.poolToken.slot != poolToken.slot ||
        pair.poolToken.generation != poolToken.generation ||
        pair.poolState != (owner.retryApplied
            ? harken::DeferredIntentEntryState::Held
            : harken::DeferredIntentEntryState::Claimed) ||
        record.firing != owner.firing || record.stepIndex != owner.stepIndex ||
        record.targetPackLease.leaseToken != owner.targetLease.leaseToken) {
        fault();
        return;
    }
    harken::ActionFiringSnapshot firing{};
    const bool captured = engine.actionFirings.Capture(record.firing, &firing);
    if (!captured) {
        fault();
        return;
    }
    const bool ownerCurrent = harken::ActionDeferredOwnerCurrent(engine, record);
    const bool emitterCurrent =
        record.emitter == 0 || engine.emitters.IsLive(record.emitter);
    const bool cancelled =
        recordState == harken::ActionDeferredRecordState::CancelRequested ||
        firing.cancellationEpoch != record.ownerCancellationEpoch ||
        firing.state != harken::ActionFiringState::Active ||
        !ownerCurrent || !emitterCurrent;
    const bool expired = record.intendedBoundaryFrame != 0 &&
        (engine.timelinePool.PublishCutoffFrame() >
             record.intendedBoundaryFrame ||
         engine.mixer.BlocksRendered() >
             record.intendedBoundaryFrame / engine.config.blockFrames);
    if (cancelled || expired) {
        const auto reason = expired && !cancelled
            ? harken::ActionTerminalReason::Deadline
            : !ownerCurrent &&
                    record.owner.kind == harken::ActionFiringOwnerKind::DirectWorld
                ? harken::ActionTerminalReason::WorldReplaced
                : !ownerCurrent || !emitterCurrent
                    ? harken::ActionTerminalReason::TargetGone
                    : firing.terminalReason == harken::ActionTerminalReason::None
                        ? harken::ActionTerminalReason::StopRequested
                        : firing.terminalReason;
        const auto step = harken::DeferredActionResult(
            record, expired && !cancelled
                ? harken::ActionStepState::Failed
                : harken::ActionStepState::Cancelled,
            expired && !cancelled ? VN_BACKPRESSURE : VN_OK, reason);
        if (!harken::TransitionActionDeferredStep(engine, record, step)) {
            fault();
            return;
        }
        owner.retryRequested = false;
        owner.allowFinalization = true;
        if (!FinishDeferredContainerRollbackOwner(engine, scratch) &&
            (engine.runtimeRecreateRequired ||
             !engine.HasObservedOriginalPreparingStorageWait(scratch.storage))) fault();
        return;
    }
    if (recordState != (owner.retryApplied
            ? harken::ActionDeferredRecordState::Held
            : harken::ActionDeferredRecordState::Claimed)) {
        fault();
        return;
    }
    if (!ReleaseImmediateActionPlayableLease(engine, &scratch, false)) {
        if (engine.runtimeRecreateRequired ||
            !engine.HasObservedOriginalPreparingStorageWait(scratch.storage)) fault();
        return;
    }
    if (!owner.retryApplied) {
        const std::uint64_t stamp = record.intendedBoundaryFrame != 0
            ? engine.mixer.BlocksRendered()
            : engine.timelinePool.WindowStartQuantum();
        const std::uint64_t next = stamp == UINT64_MAX ? UINT64_MAX : stamp + 1u;
        const bool retried = record.intendedBoundaryFrame != 0
            ? engine.actionDeferredRecords.RetryFixedPlayPair(
                  &engine.timelineDeferred, poolToken, recordToken, next,
                  true)
            : harken::RetryActionDeferredClaim(engine, poolToken, recordToken, next);
        if (!retried) {
            fault();
            return;
        }
        owner.retryApplied = true;
    }
    owner.active = false;
    const bool refuseResetForTest =
        engine.forceActionVariableControlDeferredRetryResetFailureOnceForTest;
    engine.forceActionVariableControlDeferredRetryResetFailureOnceForTest = false;
    harken::Engine::NativeBackingReturnPlan resetPlan;
    if (refuseResetForTest ||
        !PrepareImmediateActionPlayScratchReset(engine, &scratch, &resetPlan)) {
        owner.active = true;
        fault();
        return;
    }
    if (record.intendedBoundaryFrame != 0 &&
        !engine.actionDeferredRecords.ClearFixedPlayPairRetryReservation(
            &engine.timelineDeferred, poolToken, recordToken)) {
        owner.active = true;
        fault();
        return;
    }
    CommitImmediateActionPlayScratchReset(engine, &scratch, resetPlan);
}

bool FinishPublishedDeferredCancelledOwner(
    harken::Engine& engine, harken::EngineActionPlayScratch& scratch) noexcept {
    auto& owner = scratch.storage.deferredContainerOwner;
    const auto fault = [&]() noexcept {
        owner.fault = true;
        engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
        return false;
    };
    using Lease = harken::EngineActionPlayStorage::DeferredContainerOwner::
        LeaseDisposition;
    if (!owner.active || owner.fault || !owner.allowFinalization ||
        owner.attemptGeneration != scratch.storage.generation ||
        !owner.unpublishedDecisionTransferred || !owner.resourcesReleased ||
        !owner.leaseReleased || owner.lease != Lease::Released ||
        scratch.row != nullptr ||
        engine.packComposition.ValidateLease(owner.targetLease) == VN_OK ||
        (owner.recordFinalized && !owner.poolReleased) ||
        (owner.firingCountDischarged && !owner.recordFinalized))
        return fault();

    if (!owner.recordFinalized) {
        harken::ActionDeferredRecordToken recordToken{};
        harken::ActionDeferredRecord record{};
        harken::ActionDeferredRecordState state{};
        harken::DeferredIntentToken poolToken{};
        harken::ActionDeferredPairState pair{};
        if (!engine.actionDeferredRecords.CaptureAt(owner.recordToken.slot,
                &recordToken, &record, &state) ||
            recordToken.generation != owner.recordToken.generation ||
            !engine.actionDeferredRecords.PoolToken(recordToken, &poolToken) ||
            poolToken.slot != owner.poolToken.slot ||
            poolToken.generation != owner.poolToken.generation ||
            !engine.actionDeferredRecords.InspectPair(engine.timelineDeferred,
                poolToken, recordToken, &pair) ||
            pair.recordToken.generation != recordToken.generation ||
            (state != harken::ActionDeferredRecordState::Claimed &&
             state != harken::ActionDeferredRecordState::CancelRequested) ||
            (!owner.poolReleased &&
             (pair.poolToken.generation != poolToken.generation ||
              pair.poolState != harken::DeferredIntentEntryState::Claimed)) ||
            record.firing != owner.firing ||
            record.stepIndex != owner.stepIndex ||
            record.targetPackLease.leaseToken !=
                owner.targetLease.leaseToken)
            return fault();
    }
    if (!owner.firingCountDischarged) {
        harken::ActionFiringSnapshot firing{};
        harken::ActionFiringStepResult step{};
        if (!engine.actionFirings.Capture(owner.firing, &firing) ||
            !engine.actionFirings.CaptureStep(owner.firing, owner.stepIndex,
                &step) ||
            step.state != harken::ActionStepState::Cancelled ||
            firing.ownedDeferredCount == 0)
            return fault();
    }
    // Check scratch reuse before releasing the remaining exact pair.
    owner.active = false;
    harken::Engine::NativeBackingReturnPlan resetPlan;
    const bool canReset = PrepareImmediateActionPlayScratchReset(engine, &scratch, &resetPlan);
    owner.active = true;
    if (!canReset) return fault();

    if (!engine.OriginalDeferredPackFinalizationReady(owner.recordToken)) return fault();
    if (!owner.poolReleased) {
        const auto before = engine.timelineDeferred.Count();
        const bool released = engine.timelineDeferred.Release(owner.poolToken);
        if (engine.publishedDeferredSettlementHookForTest != nullptr)
            engine.publishedDeferredSettlementHookForTest(engine, 1, released,
                before, engine.timelineDeferred.Count(),
                engine.publishedDeferredSettlementContextForTest);
        if (!released) return fault();
        owner.poolReleased = true;
    }
    if (!owner.recordFinalized) {
        const auto before = engine.actionDeferredRecords.LiveCount();
        const bool finalized =
            engine.actionDeferredRecords.FinalizeClaim(owner.recordToken);
        if (engine.publishedDeferredSettlementHookForTest != nullptr)
            engine.publishedDeferredSettlementHookForTest(engine, 2, finalized,
                before, engine.actionDeferredRecords.LiveCount(),
                engine.publishedDeferredSettlementContextForTest);
        if (!finalized)
            return fault();
        engine.ForgetFinalizedOriginalDeferredPack(owner.recordToken);
        owner.recordFinalized = true;
    }
    if (!owner.firingCountDischarged) {
        const auto before = engine.actionFirings.OwnedDeferredCount(owner.firing);
        if (before == 0) return fault();
        const bool completed = engine.actionFirings.ReleaseDeferred(owner.firing);
        const auto after = engine.actionFirings.OwnedDeferredCount(owner.firing);
        if (engine.publishedDeferredSettlementHookForTest != nullptr)
            engine.publishedDeferredSettlementHookForTest(engine, 3, completed,
                before, after,
                engine.publishedDeferredSettlementContextForTest);
        if (after != before - 1u) return fault();
        owner.firingCountDischarged = true;
        if (!completed) return fault();
    }
    owner.active = false;
    if (!ResetImmediateActionPlayScratch(engine, &scratch)) {
        owner.active = true;
        return fault();
    }
    return true;
}

void ServicePublishedDeferredOwnerAfterGroups(harken::Engine& engine,
    harken::EngineActionPlayScratch& scratch) noexcept {
    auto& owner = scratch.storage.deferredContainerOwner;
    const auto fault = [&]() noexcept {
        owner.fault = true;
        engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
    };
    if (!owner.unpublishedGroupsRetired ||
        !owner.unpublishedDecisionTransferred ||
        owner.attemptGeneration != scratch.storage.generation ||
        scratch.row == nullptr) {
        fault();
        return;
    }
    auto& row = *scratch.row;
    const auto slot = engine.actionPlayStorage.IndexOf(scratch.storage);
    if (row.publishedDeferredStoppingSlot != slot ||
        row.publishedDeferredStoppingGeneration != scratch.storage.generation ||
        row.identity != owner.service ||
        row.partition.slot != owner.partition.slot ||
        row.partition.generation != owner.partition.generation ||
        row.invocationGeneration != owner.invocationGeneration ||
        row.frontierEntry.Valid() ||
        !engine.playablePartitions.Owns(row.partition, row.identity)) {
        fault();
        return;
    }
    if (!owner.publishedTreeTransferred) {
        if (!scratch.playableTreeExecutor.Committed() ||
            !scratch.playableTreeExecutor.ReleasePublishedOwnership()) {
            fault();
            return;
        }
        owner.publishedTreeTransferred = true;
    }
    if (!owner.publishedLedgerTransferred) {
        if (!scratch.storage.ownerLedger.CanTransfer(scratch.storage.generation) ||
            !scratch.storage.ownerLedger.Transfer(scratch.storage.generation) ||
            !scratch.storage.ownerLedger.Empty()) {
            fault();
            return;
        }
        owner.publishedLedgerTransferred = true;
    }
    if (!row.partitionRetiring)
        ReleaseAdmissionOccupancyAndRetire(
            engine, row, engine.mixer.BlocksRendered());
    if (!row.partitionRetiring ||
        !engine.playablePartitions.CanRelease(
            row.partition, row.identity, engine.mixer.BlocksRendered())) return;
    const auto reset = ResetPlayableStartRow(engine, row, &scratch);
    if (reset == PlayableStartResetResult::Deferred) return;
    if (reset != PlayableStartResetResult::Released ||
        engine.playablePartitions.Owns(owner.partition, owner.service) ||
        owner.lease != harken::EngineActionPlayStorage::DeferredContainerOwner::
            LeaseDisposition::Released ||
        engine.packComposition.ValidateLease(owner.targetLease) == VN_OK) {
        fault();
        return;
    }
    scratch.row = nullptr;
    owner.resourcesReleased = true;
    owner.leaseReleased = true;
    (void)FinishPublishedDeferredCancelledOwner(engine, scratch);
}

bool RemovePublishedDeferredFrontierEntry(
    harken::Engine& engine, harken::EngineActionPlayScratch& scratch,
    const harken::FrontierActivationReceipt& receipt,
    std::array<harken::TimelineTransactionProgramRef, 3>* removedPrograms) noexcept {
    const auto& owner = scratch.storage.deferredContainerOwner;
    const auto& row = *scratch.row;
    if (!owner.unpublishedGroupsRetired ||
        !owner.unpublishedRetirement.Valid() ||
        !(owner.unpublishedRetirement.entry == owner.stoppingEntry) ||
        !(owner.unpublishedRetirement.member == owner.stoppingMember) ||
        !(owner.unpublishedRetirement.primary == owner.stoppingPrimary) ||
        !(receipt.entry == owner.stoppingEntry) ||
        receipt.outcome != harken::FrontierReceiptOutcome::DefinitivelyNotApplied ||
        receipt.origin != harken::FrontierReceiptOrigin::LogicBeforeAudio ||
        receipt.reason != harken::FrontierReceiptReason::Cancelled ||
        receipt.audioSequence != 0 ||
        row.controlLifecycle != harken::PlayableControlLifecycle::Cancelling ||
        !owner.stoppingMember.Exact() || !owner.stoppingPrimary.Exact() ||
        removedPrograms == nullptr || scratch.initialFrontierSideCount != 1)
        return false;
    harken::ScheduleExactGroupSnapshot group{};
    if (engine.timelinePool.CaptureExactScheduleGroup(owner.stoppingMember, &group) ||
        engine.timelinePool.CaptureExactScheduleGroup(owner.stoppingPrimary, &group))
        return false;
    for (const auto& pending : engine.actionPlayScratch) {
        if (pending.continuationExecution &&
            pending.storage.phase != harken::EngineFrontierAttemptPhase::Free &&
            pending.continuationService.token == row.identity &&
            pending.continuationService.owner == row.ownerInstance &&
            pending.continuationService.epoch == row.ownerEpoch &&
            pending.continuationService.invocationGeneration == row.invocationGeneration &&
            pending.continuationPartition.slot == row.partition.slot &&
            pending.continuationPartition.generation == row.partition.generation)
            return false;
    }

    const auto& descriptor = engine.decisions.ResolveFrontierActivation(
        owner.stoppingEntry.coordinator)->Descriptor();
    if (!(descriptor.entry == owner.stoppingEntry) ||
        !(descriptor.primary == owner.stoppingPrimary) ||
        descriptor.expectedMemberCount != 1 ||
        descriptor.expectedEntryEventCount != 3 ||
        descriptor.order.executeFrame != owner.earliestFrame)
        return false;
    const auto& side = scratch.storage.initialFrontierSides[0];
    const auto* sideService = engine.ResolvePlayableService(side.service);
    if (sideService == nullptr || !side.decision.Valid() ||
        !(side.group == owner.stoppingMember) ||
        side.service.token != sideService->identity)
        return false;
    harken::TimelineTransactionProgramRef coordinatorProgram{};
    harken::TimelineTransactionProgramRef sideProgram{};
    if (!engine.decisions.CaptureFrontierControlProgram(
            owner.stoppingEntry.coordinator, &coordinatorProgram) ||
        !engine.decisions.CaptureFrontierControlProgram(side.decision, &sideProgram) ||
        coordinatorProgram.program == nullptr || sideProgram.program == nullptr ||
        coordinatorProgram.programGeneration != scratch.storage.generation ||
        sideProgram.programGeneration != scratch.storage.generation ||
        engine.timelinePlanner.HasProgramReference(coordinatorProgram) ||
        engine.timelinePlanner.HasProgramReference(sideProgram))
        return false;

    auto& related = engine.publishedFrontierProgramRefsScratch;
    if (related.size() < row.memberPrograms.size() + 1u)
        return false;
    std::size_t relatedCount = 0;
    const harken::ProgramView* candidate = nullptr;
    const auto inspect = [&](const harken::ProgramView& program) noexcept {
        if (program.runtimeProgram.program == nullptr ||
            program.runtimeProgram.programGeneration == 0) return true;
        if (relatedCount >= related.size() ||
            engine.timelinePlanner.HasProgramReference(program.runtimeProgram))
            return false;
        related[relatedCount++] = program.runtimeProgram;
        if (engine.timelinePool.HasProgramReference(program.runtimeProgram)) {
            if (candidate != nullptr &&
                (candidate->runtimeProgram.program != program.runtimeProgram.program ||
                 candidate->runtimeProgram.programGeneration !=
                     program.runtimeProgram.programGeneration ||
                 candidate->ownerInstance != program.ownerInstance ||
                 candidate->ownerInstanceScheduleEpoch !=
                     program.ownerInstanceScheduleEpoch ||
                 candidate->transactionId != program.transactionId))
                return false;
            candidate = &program;
        }
        return true;
    };
    if (!inspect(row.schedule)) return false;
    for (std::uint32_t index = 0; index < row.memberPrograms.size(); ++index) {
        if (!row.memberPrograms[index].Valid()) continue;
        const auto* record = engine.FindMemberProgram(row, index);
        if (record == nullptr || !inspect(record->schedule)) return false;
    }
    if (candidate == nullptr || relatedCount == 0 ||
        engine.playableInstances.ValidateStamp(
            candidate->ownerInstance, candidate->ownerInstanceScheduleEpoch))
        return false;

    if (candidate->eventCount != 1 || candidate->events == nullptr ||
        candidate->transactionId != descriptor.order.logicCommitSequence ||
        harken::AnchoredFrame(candidate->entryAnchorFrame,
            candidate->events[0].frameOffsetFromEntry) != owner.earliestFrame ||
        candidate->occurrence.present || candidate->immediateEntry.Valid() ||
        sideService->ownerInstance == 0 || sideService->ownerEpoch == 0)
        return false;
    harken::UnpublishedFrontierEntryExpected expected{};
    expected.descriptor = descriptor;
    expected.member = owner.stoppingMember;
    expected.executeFrame = owner.earliestFrame;
    expected.events[0] = {coordinatorProgram, row.ownerInstance, row.ownerEpoch,
        row.ownerInstance, row.ownerEpoch,
        owner.stoppingPrimary, {}, row.identity.slot, row.identity.generation};
    expected.events[1] = {sideProgram, sideService->ownerInstance,
        sideService->ownerEpoch, sideService->ownerInstance,
        sideService->ownerEpoch, owner.stoppingMember, {},
        sideService->identity.slot, sideService->identity.generation};
    expected.events[2] = {candidate->runtimeProgram, candidate->ownerInstance,
        candidate->ownerInstanceScheduleEpoch, sideService->ownerInstance,
        sideService->ownerEpoch, owner.stoppingMember,
        candidate->armToken, sideService->identity.slot,
        sideService->identity.generation};
    const auto result = engine.timelinePool.CancelUnpublishedFrontierEntryExact(
        expected, engine.playableInstances);
    if (result != harken::CancelledFrontierStartResult::Removed)
        return false;
    *removedPrograms = {coordinatorProgram, sideProgram, candidate->runtimeProgram};
    return true;
}

void ServicePublishedDeferredOwner(harken::Engine& engine,
    harken::EngineActionPlayScratch& scratch) noexcept {
    auto& storage = scratch.storage;
    auto& owner = storage.deferredContainerOwner;
    if (storage.phase != harken::EngineFrontierAttemptPhase::PublishedStopping ||
        !owner.active || owner.fault || owner.attemptGeneration != storage.generation)
        return;
    if (owner.resourcesReleased && scratch.row == nullptr) {
        (void)FinishPublishedDeferredCancelledOwner(engine, scratch);
        return;
    }
    if (scratch.row == nullptr) return;
    if (owner.unpublishedDecisionTransferred) {
        ServicePublishedDeferredOwnerAfterGroups(engine, scratch);
        return;
    }
    auto& row = *scratch.row;
    const auto slot = engine.actionPlayStorage.IndexOf(storage);
    if (row.publishedDeferredStoppingSlot != slot ||
        row.publishedDeferredStoppingGeneration != storage.generation ||
        row.identity != owner.service ||
        row.partition.slot != owner.partition.slot ||
        row.partition.generation != owner.partition.generation ||
        row.invocationGeneration != owner.invocationGeneration ||
        !(row.frontierEntry == owner.stoppingEntry) ||
        !engine.playablePartitions.Owns(row.partition, row.identity)) {
        owner.fault = true;
        engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
        return;
    }
    auto* activation = engine.decisions.ResolveFrontierActivation(
        owner.stoppingEntry.coordinator);
    if (activation == nullptr ||
        !(activation->Descriptor().entry == owner.stoppingEntry) ||
        !(activation->Descriptor().primary == owner.stoppingPrimary)) {
        owner.fault = true;
        engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
        return;
    }
    if (row.controlLifecycle != harken::PlayableControlLifecycle::Cancelling &&
        row.pendingCancellationIntent == 0 &&
        harken::BeginPlayableCancellation(engine, PublicPlayableInstance(row), 0,
            harken::PlayableCancellationIntent::Stop) !=
            harken::PlayableControlStatus::Ok) return;
    if (!owner.unpublishedActivationReconciled) {
        const auto cancellation = activation->Cancel(owner.stoppingEntry,
            harken::AudioSliceInvalidateReason::Cancel);
        if (cancellation == harken::FrontierCancelDisposition::Stale) {
            owner.fault = true;
            engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
            return;
        }
    }
    harken::FrontierActivationReceipt receipt{};
    if (activation->Read(owner.stoppingEntry, engine.mixer.BlocksRendered(),
            &receipt) != harken::FrontierReceiptRead::Ready) return;
    if (receipt.outcome != harken::FrontierReceiptOutcome::DefinitivelyNotApplied ||
        receipt.origin != harken::FrontierReceiptOrigin::LogicBeforeAudio ||
        receipt.reason != harken::FrontierReceiptReason::Cancelled ||
        receipt.audioSequence != 0) return;
    if (!owner.unpublishedWitnessed) {
        auto& groups = engine.timelineGroupCaptureScratch;
        const auto count = engine.timelinePool.CaptureLiveScheduleGroups(groups.data(), groups.size());
        if (count > groups.size()) return;
        std::uint32_t memberCount = 0;
        std::uint32_t primaryCount = 0;
        harken::SchedulePageGroupView member{};
        for (std::size_t index = 0; index < count; ++index) {
            const auto& group = groups[index];
            if (group.frontier == nullptr ||
                !(group.frontier->entry == owner.stoppingEntry)) continue;
            if (group.frontier->role == harken::FrontierGroupRole::EntryMember) {
                ++memberCount;
                member = group;
            } else if (group.frontier->role == harken::FrontierGroupRole::Coordinator &&
                       group.identity == owner.stoppingPrimary) ++primaryCount;
            else return;
        }
        if (memberCount != 1 || primaryCount != 1 || member.memberCount == 0 ||
            member.members == nullptr || member.frontier == nullptr) return;
        owner.stoppingMember = member.identity;
        if (DropLiveScheduleGroupMemberArms(engine, engine.mixer.BlocksRendered(),
                true, &row, false, harken::AudioSliceInvalidateReason::Cancel, true) !=
            QueueCancellationLeaseStatus::Clear) return;
        for (std::uint16_t index = 0; index < member.memberCount; ++index)
            RequestPlayableArmCancellation(engine, member.members[index]);
        const auto result = engine.timelinePool.BeginUnpublishedFrontierRetirement(
            owner.stoppingMember, owner.stoppingPrimary, owner.stoppingEntry,
            receipt, &owner.unpublishedRetirement);
        if (result == harken::ScheduleUnpublishedRetirementResult::Pending ||
            result == harken::ScheduleUnpublishedRetirementResult::Ready)
            owner.unpublishedWitnessed = owner.unpublishedRetirement.Valid();
        return;
    }
    harken::ScheduleExactGroupSnapshot primary{};
    if (!owner.unpublishedGroupsRetired &&
        !engine.timelinePool.CaptureExactScheduleGroup(owner.stoppingPrimary, &primary)) {
        owner.fault = true;
        engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
        return;
    }
    if (!owner.unpublishedBindingsReleased) {
        if (primary.unpublishedRetirementStage == 1) {
            const auto result = engine.timelinePool.BeginUnpublishedFrontierRetirement(
                owner.stoppingMember, owner.stoppingPrimary, owner.stoppingEntry,
                receipt, &owner.unpublishedRetirement);
            if (result == harken::ScheduleUnpublishedRetirementResult::Fault ||
                result == harken::ScheduleUnpublishedRetirementResult::Stale) {
                owner.fault = true;
                engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
            }
            return;
        }
        if (primary.unpublishedRetirementStage != 2 ||
            !ReleaseInitialFrontierBindings(engine, owner.stoppingEntry,
                engine.mixer.BlocksRendered(), nullptr, &owner.unpublishedRetirement) ||
            !row.frontierArmPin.Release(engine.mixer.BlocksRendered())) return;
        owner.unpublishedBindingsReleased = true;
        return;
    }
    if (!owner.unpublishedActivationReconciled) {
        harken::FrontierActivationReceipt reconciled{};
        if (!engine.decisions.ReconcileFrontierActivation(
                owner.stoppingEntry.coordinator, owner.stoppingEntry,
                engine.mixer.BlocksRendered(), &reconciled)) return;
        if (!(reconciled.entry == owner.stoppingEntry) ||
            reconciled.outcome != receipt.outcome ||
            reconciled.reason != receipt.reason) {
            owner.fault = true;
            engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
            return;
        }
        owner.unpublishedActivationReconciled = true;
        return;
    }
    if (!owner.unpublishedGroupsRetired) {
        if (DropLiveScheduleGroupMemberArms(engine, engine.mixer.BlocksRendered(),
                true, &row, true, harken::AudioSliceInvalidateReason::Cancel) !=
            QueueCancellationLeaseStatus::Clear) return;
        const auto result = engine.timelinePool.FinishUnpublishedFrontierRetirement(
            owner.unpublishedRetirement);
        if (result == harken::ScheduleUnpublishedRetirementResult::Pending) return;
        if (result != harken::ScheduleUnpublishedRetirementResult::Ready) {
            owner.fault = true;
            engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
            return;
        }
        owner.unpublishedGroupsRetired = true;
        return;
    }
    if (!owner.unpublishedDecisionTransferred) {
        if (!owner.unpublishedFrontierEventRemoved) {
            std::array<harken::TimelineTransactionProgramRef, 3> removedPrograms{};
            if (!RemovePublishedDeferredFrontierEntry(
                    engine, scratch, receipt, &removedPrograms)) return;
            owner.unpublishedFrontierEventRemoved = true;
            bool postcheck = !engine.timelinePool.HasFrontierEntryEvent(owner.stoppingEntry);
            for (const auto program : removedPrograms)
                postcheck = postcheck &&
                    !engine.timelinePool.HasProgramReference(program) &&
                    !engine.timelinePlanner.HasProgramReference(program);
#if defined(HARKEN_TEST_PACK_RESOURCE_OBSERVATION)
            if (engine.forcePublishedDeferredEntryPostcheckFailureOnceForTest) {
                engine.forcePublishedDeferredEntryPostcheckFailureOnceForTest = false;
                postcheck = false;
            }
#endif
            if (!postcheck) {
                owner.fault = true;
                engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
                return;
            }
        }
        harken::ArmGroupSnapshot group{};
        if (row.frontierCoordinatorGroup.Valid() &&
            (!engine.armGroups.Capture(row.frontierCoordinatorGroup, &group) ||
             (group.state != harken::ArmGroupState::Retiring &&
              !engine.armGroups.BeginRetire(row.frontierCoordinatorGroup)))) return;
        if (!TransferDecisionRetirement(engine, owner.stoppingEntry.coordinator,
                false, row.frontierCoordinatorGroup)) return;
        owner.unpublishedDecisionTransferred = true;
        row.frontierEntry = {};
        row.frontierCoordinatorGroup = {};
        owner.stoppingBlockerHeld = false;
    }
}

void ServiceCancelledFrontierAttempts(harken::Engine& engine) noexcept {
    for (auto& scratch : engine.actionPlayScratch) {
        if (scratch.storage.phase == harken::EngineFrontierAttemptPhase::PendingVariableChildrenCancelPending) {
            const auto service = scratch.pendingVariableReplacementService.token;
            if (service.Valid() && (service.slot < engine.acceptedPendingVariableGroups.size()))
                (void)engine.CancelPendingVariableGroupChildren(engine.acceptedPendingVariableGroups[service.slot]);
            continue;
        }
        if (scratch.storage.phase == harken::EngineFrontierAttemptPhase::PublishedStopping) {
            ServicePublishedDeferredOwner(engine, scratch);
            continue;
        }
        if (!scratch.queueFutureExecution &&
            scratch.storage.phase == harken::EngineFrontierAttemptPhase::CancelPending) {
            (void)ReleaseImmediateActionPlay(engine, &scratch);
            ServiceDeferredContainerRetryAfterRollback(engine, scratch);
        }
    }
}

bool PreparePlayableExecution(
    harken::Engine& engine, harken::EngineActionPlayScratch* scratch,
    harken::PlayableKind kind, const harken::MonitorRequestContext& playbackRequest,
    const harken::MonitorEmitterOrigin& emitterOrigin) noexcept {
    if (scratch == nullptr ||
        !engine.playableInstances.PrepareAcquire(
            kind, 0, &scratch->instance, playbackRequest, emitterOrigin)) {
        return false;
    }
    if (!scratch->playableTreeExecutor.AdoptPreparedInstance(
            engine.playableInstances, &scratch->instance)) {
        (void)engine.playableInstances.CancelPrepared(&scratch->instance);
        return false;
    }
    scratch->authorityOwnerContext.engine = &engine;
    scratch->authorityOwnerContext.pack = scratch->packLeaseOwned;
    scratch->authorityOwnerContext.packLease = scratch->packLease;
    scratch->authorityOwnerContext.worldGeneration =
        scratch->packLeaseOwned
            ? scratch->packLease.compositeGeneration
            : engine.variables.CurrentWorldGeneration();
    scratch->authorityOwnerRegistered =
        scratch->playableTreeExecutor.AdoptPreparedOwnerToken(
            &scratch->authorityOwnerContext, ValidatePreparedAuthorityOwner,
            CommitPreparedAuthorityOwner, CancelPreparedAuthorityOwner);
    if (!scratch->authorityOwnerRegistered) {
        (void)scratch->playableTreeExecutor.Cancel(engine.playableInstances);
        return false;
    }
    return true;
}

// Shared path transaction used by Direct and Action adapters. The adapters
// resolve their read-only view and selected ordinals; this helper owns the
// instance/row topology reservation so both paths publish identical parent
// edges through PlayableTreeExecutor.
bool PrepareSharedPlayablePath(
    harken::Engine& engine, harken::PlayableTreeExecutor& executor,
    harken::PlayableInstanceHandle rootInstance,
    std::uint64_t rootScheduleEpoch,
    const std::array<harken::PlayableRefV1,
                     harken::kSelectionPathNodeCapacity>& containers,
    const std::array<const harken::ContainerProgramViewV3*,
                     harken::kSelectionPathNodeCapacity>& programs,
    const std::array<harken::PlayableKind,
                     harken::kSelectionPathNodeCapacity>& childKinds,
    const std::array<std::uint32_t,
                     harken::kSelectionPathNodeCapacity>& loopLimits,
    std::uint32_t containerCount,
    const std::array<harken::MonitorContentIdentity,
                     harken::kSelectionPathNodeCapacity>& childIdentities) noexcept {
    if (rootInstance == 0 || rootScheduleEpoch == 0 ||
        containerCount > containers.size()) {
        return false;
    }
    auto parent = rootInstance;
    auto parentEpoch = rootScheduleEpoch;
    for (std::uint32_t index = 0; index < containerCount; ++index) {
        const auto* program = programs[index];
        if (program == nullptr || containers[index].stableId == VnObjectId{} ||
            containers[index].expectedProgramSemanticFingerprint == 0) {
            return false;
        }
        // Child refs are entry-local selection results. Some legacy authored
        // paths intentionally omit optional revision/route identity fields;
        // the root resolver and authority owner still gate the transaction,
        // while child selection remains validated by its source program.
        if (!executor.PrepareContainer(
                engine.playableInstances, engine.containerPlayback, parent,
                parentEpoch, containers[index].stableId,
                containers[index].expectedProgramSemanticFingerprint,
                static_cast<std::uint8_t>(program->mode),
                loopLimits[index])) {
            return false;
        }
        if (!executor.PrepareInstance(engine.playableInstances,
                                      childKinds[index], parent)) {
            return false;
        }
        parent = executor.PreparedInstanceHandle(
            executor.InstanceReservationCount() - 1u);
        ObservePreparedContent(engine, executor, parent, childIdentities[index]);
        parentEpoch = executor.PreparedInstanceEpoch(
            executor.InstanceReservationCount() - 1u);
    }
    return true;
}

harken::SelectionMemoryStatusV1 PrepareSharedSelectionPlay(
    harken::Engine& engine, const harken::SelectionMemoryKeyV1& key,
    const harken::ContainerProgramViewV3* program,
    std::uint64_t worldSemanticFingerprint, VnObjectId rootStableId,
    std::uint64_t callerSeed, std::uint64_t acceptedPostOrdinal,
    std::uint32_t pathCount, const harken::SelectionPathNodeV1* path,
    std::uint32_t occurrenceOrdinal, std::uint64_t ticket,
    std::uint32_t eventIndex, std::uint64_t executeFrame,
    harken::PreparedSelectionPlayV1* prepared,
    std::uint32_t* selectedChildOrdinal,
    std::uint32_t loopIteration,
    const harken::EngineSelectionPreparation& preparation,
    std::uint32_t operationIndex) noexcept {
    if (program == nullptr ||
        selectedChildOrdinal == nullptr ||
        pathCount > harken::kSelectionPathNodeCapacity ||
        (pathCount != 0 && path == nullptr)) {
        return harken::SelectionMemoryStatusV1::InvalidInput;
    }
    harken::SelectionPlayRequestV1 selection{};
    selection.key = key;
    selection.program = program;
    selection.worldSemanticFingerprint = worldSemanticFingerprint;
    selection.rootStableId = rootStableId;
    selection.callerSeed = callerSeed;
    selection.acceptedPostOrdinal = acceptedPostOrdinal;
    selection.pathCount = pathCount;
    selection.path = path;
    selection.occurrenceOrdinal = occurrenceOrdinal;
    selection.loopIteration = loopIteration;
    selection.ticket = ticket;
    selection.eventIndex = eventIndex;
    selection.operationIndex = operationIndex;
    selection.executeFrame = executeFrame;
    if (engine.selectionInputHookForTest != nullptr)
        engine.selectionInputHookForTest(engine, selection, engine.selectionInputContextForTest);
    return preparation.Prepare(engine.selectionMemory,
        selection, prepared, selectedChildOrdinal);
}

harken::SelectionAppendResultV1 AppendSharedSelectionPlay(
    harken::Engine& engine, const harken::SelectionMemoryKeyV1& key,
    const harken::ContainerProgramViewV3* program,
    std::uint64_t worldSemanticFingerprint, VnObjectId rootStableId,
    std::uint64_t callerSeed, std::uint64_t acceptedPostOrdinal,
    std::uint32_t pathCount, const harken::SelectionPathNodeV1* path,
    std::uint32_t occurrenceOrdinal, std::uint64_t ticket,
    std::uint32_t eventIndex, std::uint64_t executeFrame) noexcept {
    if (program == nullptr || pathCount > harken::kSelectionPathNodeCapacity ||
        (pathCount != 0 && path == nullptr)) {
        return {};
    }
    harken::SelectionPlayRequestV1 selection{};
    selection.key = key;
    selection.program = program;
    selection.worldSemanticFingerprint = worldSemanticFingerprint;
    selection.rootStableId = rootStableId;
    selection.callerSeed = callerSeed;
    selection.acceptedPostOrdinal = acceptedPostOrdinal;
    selection.pathCount = pathCount;
    selection.path = path;
    selection.occurrenceOrdinal = occurrenceOrdinal;
    selection.ticket = ticket;
    selection.eventIndex = eventIndex;
    selection.executeFrame = executeFrame;
    if (engine.selectionInputHookForTest != nullptr)
        engine.selectionInputHookForTest(engine, selection, engine.selectionInputContextForTest);
    return engine.selectionMemory.AppendPlay(selection);
}

bool ValidatePlayableExecution(
    const harken::EngineActionPlayScratch* scratch) noexcept {
    return scratch != nullptr && scratch->playableTreeExecutor.Validate();
}

bool CommitPlayableExecution(
    harken::Engine& engine, harken::EngineActionPlayScratch* scratch) noexcept {
    return scratch != nullptr &&
           scratch->playableTreeExecutor.Commit(engine.playableInstances);
}

bool CancelPlayableExecution(
    harken::Engine& engine, harken::EngineActionPlayScratch* scratch) noexcept {
    return scratch != nullptr &&
           scratch->playableTreeExecutor.Cancel(engine.playableInstances);
}

} // namespace harken_api
