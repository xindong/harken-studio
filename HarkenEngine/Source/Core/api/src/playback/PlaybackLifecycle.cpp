#include "PlaybackLifecycle.h"

#include <harken/Harken.h>
#if HARKEN_ENGINE_DEV
#include <harken/HarkenDevelopment.h>
#endif

#include "../CallbackByteSource.h"
#include "../Engine.h"
#include "../HarkenApiInternal.h"
#include "../PlayableRuntime.h"
#include "../action/ActionSelection.h"
#include "../action/ActionStop.h"
#include "../action/EntryOwnership.h"
#include "../action/ImmediatePlan.h"
#include "../action/PendingActions.h"
#include "../container/FrontierPath.h"
#include "../container/MusicPlayback.h"
#include "../container/OrdinarySuccessor.h"
#include "../container/PendingSelectionProof.h"
#include "../container/QueueContinuation.h"
#include "../container/QueuePlayback.h"
#include "../container/QueueResources.h"
#include "../container/RandomSequencePlayback.h"
#include "../container/TrackPlayback.h"
#include "../container/VariableControlPlayback.h"
#include "../playback/ChildHandoff.h"
#include "../schedule/MaterializedSchedule.h"
#include "../schedule/SchedulePublication.h"
#include "CompletionRecords.h"
#include "FrontierOwnership.h"
#include "PlaybackCancellation.h"
#include "PlaybackCompletion.h"
#include "PlaybackControl.h"
#include "PlaybackPreparation.h"
#include "PlaybackRetirement.h"
#include "PlaybackVisit.h"
#include "PreparationContracts.h"
#include "ServicePreparation.h"
#include "SharedStart.h"
#include "StartPublication.h"
#include "VoiceInstallPlan.h"

#include "harken/core/PlayablePropertyCut.h"

#include <algorithm>
#include <cstddef>

namespace harken_api {

RowStep ReconcilePlaybackLifecycle(PlaybackVisit& visit) noexcept {
    auto& engine = visit.engine;
    auto& row = visit.row;
    auto& observedAudioSequence = visit.observedAudioSequence;
    auto& blockingFrame = visit.blockingFrame;
    auto& requiredPublicationFrame = visit.requiredPublicationFrame;
    auto& blockFrames = visit.blockFrames;
    auto& previousService = visit.previousService;
    auto& queueSettlementPasses = visit.queueSettlementPasses;
    auto& currentService = visit.currentService;
    auto& hasScheduleAggregateAncestor = visit.hasScheduleAggregateAncestor;
    auto& aggregateParent = visit.aggregateParent;
    auto& ownedScheduleChild = visit.ownedScheduleChild;

    if (!harken::Engine::SameSelectionServiceReference(previousService, currentService)) {
        previousService = currentService;
        queueSettlementPasses = 0;
    }
    // A published root Sound without queue storage or outstanding Source starts
    // cannot own any of the private, ancestor or queue work below.
    if (engine.activeImmediateEntryAttemptCount == 0 && !row.HasFeatureArrays() &&
        row.sourceStartLanes.empty() && ServiceStartedRootSoundWithoutPendingWork(engine, row)) {
        if (row.scheduleLeafCount == 0 && row.activeLeafInstance == 0 &&
            engine.playableMemberRecords.size() == 0) {
            engine.SetRootArmRetirementWatch(row, true);
            engine.SetPlayableServiceNeedsWork(row, false);
        }
        return RowStep::Next;
    }
    if (row.phase == harken::EnginePlayableStartPhase::Free) return RowStep::Next;
    // Dispatch only to owners with work on this row. Re-read the binding
    // after servicing source lanes, which may have changed it.
    if (auto* native = row.pendingDirectStartBinding
            ? FindPendingPrivateInitialNativeRoot(engine, row) : nullptr) {
        if (native->row != &row) return RowStep::Next;
        if (row.phase == harken::EnginePlayableStartPhase::Cancelling || row.pendingCancellationIntent != 0 ||
            native->storage.phase == harken::EngineFrontierAttemptPhase::CancelPending) {
            (void)ReleaseImmediateActionPlay(engine, native, nullptr);
        } else {
            if (HasSharedScheduleSourceSettlement(engine, row)) return RowStep::Next;
            const auto placement = PreparePrivateInitialNativePlacement(engine, *native);
            if (placement == DirectPendingStartResult::Waiting) return RowStep::Next;
            if (placement == DirectPendingStartResult::Refused ||
                !PublishPrivateInitialNativePlacement(engine, *native)) {
                row.controlReason = harken::PlayableControlReason::StartRefused;
                row.phase = harken::EnginePlayableStartPhase::Cancelling;
                (void)ReleaseImmediateActionPlay(engine, native, nullptr);
            } else {
                for (std::uint32_t cursor = 0; auto* child = engine.NextOccupiedPlayableService(&cursor);)
                    if (child->scheduleAggregate != nullptr &&
                        child->invocation == row.invocation && child->invocationGeneration == row.invocationGeneration)
                        (void)ServiceScheduleSourceCohorts(engine, *child, false, nullptr);
            }
        }
        return RowStep::Next;
    }
    if (!row.sourceStartLanes.empty()) ServiceSourceStartLanes(engine, row);
    if (auto* anchor = row.pendingDirectStartBinding
            ? FindPendingScheduleAnchorAttempt(engine, row) : nullptr) {
        if (row.phase == harken::EnginePlayableStartPhase::Cancelling || row.pendingCancellationIntent != 0 ||
            anchor->storage.phase == harken::EngineFrontierAttemptPhase::CancelPending) {
            if (anchor->storage.phase == harken::EngineFrontierAttemptPhase::CancelPending ||
                RetirePendingScheduleAnchorSources(engine, *anchor))
                (void)ReleaseImmediateActionPlay(engine, anchor, nullptr);
        } else {
            if (HasSharedScheduleSourceSettlement(engine, row)) return RowStep::Next;
            const auto binding = BindAcknowledgedDirectStart(engine, row);
            if (binding == DirectPendingStartResult::Refused && !engine.runtimeRecreateRequired) {
                row.controlReason = harken::PlayableControlReason::StartRefused;
                row.phase = harken::EnginePlayableStartPhase::Cancelling;
                if (RetirePendingScheduleAnchorSources(engine, *anchor))
                    (void)ReleaseImmediateActionPlay(engine, anchor, nullptr);
            }
        }
        return RowStep::Next;
    }
    bool privateCancellationOwned = false;
    if (auto* parent = engine.ResolvePlayableService(row.parentService);
        parent != nullptr && !engine.playablePartitions.Published(row.partition, row.identity)) {
        if (HasPendingScheduleAnchorAncestor(engine, row)) return RowStep::Next;
        for (const auto& attempt : engine.actionPlayScratch) {
            if (attempt.row == &row && attempt.pendingScheduleChild != nullptr &&
                MatchesPrivateScheduleSuccessorCancellation(engine, row, *parent, &attempt)) {
                privateCancellationOwned = true;
                break;
            }
        }
    }
    // The exact unpublished attempt owns rollback until its fences return.
    if (privateCancellationOwned) return RowStep::Next;
    if (MusicSourceExitRetryPending(engine, row, observedAudioSequence)) return RowStep::Next;
    if (row.HasFeatureArrays() && row.QueuePayload().queueRetiringChain != nullptr)
        (void)ServiceRetiringQueueChain(engine, row, observedAudioSequence);
    if (row.HasFeatureArrays() && row.QueuePayload().queueLookaheadRollbackOccurrence.generation != 0)
        (void)TryReleaseOccurrenceAfterFence(engine, row.QueuePayload().queueLookaheadRollbackOccurrence, observedAudioSequence);
    if (row.queueArrivalDecision.Valid() &&
        !ReconcileRetiringQueueArrival(engine, row, observedAudioSequence)) return RowStep::Next;
    // Stable roots have no pending work in the generic reconciliation prefix.
    if (!row.ordinaryLifecycleOwned && engine.activeImmediateEntryAttemptCount == 0 &&
        ServiceStartedRootSoundWithoutPendingWork(engine, row)) return RowStep::Next;
    // No private attempt or native-entry pins remain. Preserve exact parent
    // control before avoiding the generic container reconciliation prefix.
    if (row.parentService.Valid() && engine.activeImmediateEntryAttemptCount == 0 &&
        ServiceStartedScheduleSoundWithoutPendingWork(engine, row)) {
        if (CanSuspendStartedScheduleSound(engine, row))
            engine.SetPlayableServiceNeedsWork(row, false);
        return RowStep::Next;
    }
    if (row.privateImmediateEntry.Valid() && !row.privateImmediateEntry.commonPinsRetired) {
        (void)ServicePrivateImmediateEntryVoiceStops(engine, row);
        return RowStep::Next;
    }
    if (row.privateImmediateEntry.Valid() && !row.frontierEntry.Valid()) {
        row.privateImmediateEntry = {};
    }
    if (row.privateVariableControlRollbackGeneration != 0) return RowStep::Next;
    if (row.publishedDeferredStoppingGeneration != 0) return RowStep::Next;
    if (row.privateOrdinaryDeferredRollbackGeneration != 0) return RowStep::Next;
    const auto* privateAttempt = FindImmediateEntryAttempt(
        engine, row.PendingImmediateCohortRoot());
    // The original replacement owner retains these controllers until their old Sources and fences return.
    if (privateAttempt != nullptr &&
        PendingVariableGroupOwnsNestedService(engine, row, *privateAttempt)) return RowStep::Next;
    if (privateAttempt != nullptr &&
        privateAttempt->privateCleanupPhase !=
            harken::InitialQueuePrivateCleanupPhase::None &&
        privateAttempt->privateCleanupPhase !=
            harken::InitialQueuePrivateCleanupPhase::Finished) return RowStep::Next;
    // Unrelated pending roots do not require this source's generic reconciliation.
    if (engine.activeImmediateEntryAttemptCount != 0 &&
        privateAttempt == nullptr &&
        ServiceStartedRootSoundWithoutPendingWork(engine, row)) return RowStep::Next;
    if (row.pendingImmediateEntry &&
        row.phase == harken::EnginePlayableStartPhase::Cancelling) {
        const auto* attempt = FindImmediateEntryAttempt(
            engine, row.PendingImmediateCohortRoot());
        if (attempt != nullptr && attempt->producerSlot != UINT32_MAX)
            return RowStep::Next;
    }
    bool ancestorPending = false;
    bool ancestorCancelling = false;
    bool ancestorStopRequested = false;

    harken::MonitorControlCause ancestorCause{};
    auto ancestorReason = harken::PlayableControlReason::StopRequested;
    const auto captureAncestorCancellation = [&]() {
        ancestorPending = false;
        ancestorCancelling = false;
        ancestorStopRequested = false;
        hasScheduleAggregateAncestor = false;
        ancestorCause = {};
        ancestorReason = harken::PlayableControlReason::StopRequested;
        auto ancestor = row.parentService;
        for (std::size_t depth = 0; ancestor.Valid() && depth < engine.playableServices.size(); ++depth) {
            const auto* parent = engine.ResolvePlayableService(ancestor);
            if (parent == nullptr) {
                ancestorCancelling = true;
                break;
            }
            hasScheduleAggregateAncestor = hasScheduleAggregateAncestor || parent->scheduleAggregate != nullptr;
            ancestorPending = ancestorPending || parent->pendingCancellationIntent != 0;
            if (!ancestorCancelling &&
                (parent->phase == harken::EnginePlayableStartPhase::Cancelling ||
                 parent->controlLifecycle == harken::PlayableControlLifecycle::Cancelling)) {
                ancestorCancelling = true;
                ancestorReason = parent->controlReason;
                ancestorCause = parent->pendingControlCause;
#if HARKEN_ENGINE_DEV
                ancestorCause.parentPlayable = parent->rootInstance;
#endif
                ancestorStopRequested =
                    ancestorReason == harken::PlayableControlReason::StopRequested;
            }
            ancestor = parent->parentService;
        }
    };
    captureAncestorCancellation();
    const bool inheritedCancellation = ancestorCancelling && !ancestorPending;
    if (row.phase == harken::EnginePlayableStartPhase::PendingImmediateEntry) {
        const bool selectedStop = row.pendingCancellationIntent != 0 && privateAttempt != nullptr &&
            privateAttempt->plainSelected;
        // Forwarding queues have no source receipt. Independent controllers
        // must retire their own groups once the private producer has returned.
        const bool forwardingQueue = row.queueMode && row.ordinaryLifecycleOwned &&
            row.frontierChildService.Valid() && !row.arm.Valid() && row.renderHandle == 0;
        const bool releasedController = row.variableControlIndependentFrontier &&
            row.variableControlInstance.Valid() &&
            (privateAttempt == nullptr || privateAttempt->producerSlot == UINT32_MAX);
        if (!selectedStop && !(inheritedCancellation && ancestorStopRequested &&
                (forwardingQueue || releasedController))) return RowStep::Next;
    }
    if (row.queueMode && !ancestorPending && !ancestorCancelling)
        ServiceNativeQueueInitialArms(engine, row, observedAudioSequence);
    // A resolved ancestor Stop must reach the original cancellation owner.
    if (row.queueTimingPending &&
        row.phase != harken::EnginePlayableStartPhase::Cancelling &&
        row.pendingCancellationIntent == 0 &&
        !(inheritedCancellation && ancestorStopRequested)) {
        // Initial publication has frozen the full cohort, but audio may not
        // have consumed its first bucket yet. Prepare genuine following
        // sources now, retaining the timing gate and optional retry path.
        if (!engine.runtimeRecreateRequired && !ancestorPending && !ancestorCancelling &&
            row.phase == harken::EnginePlayableStartPhase::Filed && row.queueContinuationPrepared &&
            row.controlLifecycle != harken::PlayableControlLifecycle::Cancelling &&
            row.QueueFiling().queueSuccessorProgramBank != nullptr &&
            (row.QueueFiling().queueSuccessorProgramBank->published ||
             (row.parentService.Valid() && row.QueueFiling().queueSuccessorProgramBank->chain.original.Valid()))) {
            harken::PlayableWorldViewV1 lookaheadWorld{};
            const harken::ContainerProgramViewV3* lookaheadProgram = nullptr;
            if (ResolveQueueProgram(engine, row, &lookaheadWorld, &lookaheadProgram) == QueueProgramResolveStatus::Ok)
                PrepareQueueLookahead(engine, row, lookaheadWorld, *lookaheadProgram);
        }
        return RowStep::Next;
    }
    (void)ReconcileQueueFrontier(engine, row, observedAudioSequence, inheritedCancellation);
    if (!inheritedCancellation && row.variableControlInstance.Valid())
        ReconcileVariableFutureInvalidation(engine, row);
    if (row.variableControlDeferredCancellation &&
        !CompleteDeferredPlayableCancellation(engine, row, observedAudioSequence)) return RowStep::Next;
    if (row.pendingCancellationIntent != 0 &&
        !harken::ResumePendingPlayableCancellation(engine, row)) return RowStep::Next;
    captureAncestorCancellation();
    if (ancestorPending) return RowStep::Next;
    if (ancestorCancelling || row.phase == harken::EnginePlayableStartPhase::Cancelling)
        CancelUnheardPreparedLoopSound(engine, row);
    else {
        PrepareKnownOrdinarySoundHandoff(engine, row);
        if (requiredPublicationFrame && row.HasFeatureArrays() && row.PreparedLoopSound().bank) {
            if (const auto* member = engine.FindQueueProgramMember(row.PreparedLoopSound().bank, 0))
                *requiredPublicationFrame = std::max(*requiredPublicationFrame, member->startFrame);
        }
    }
    const bool ownsVariableSchedule = row.variableControlInstance.Valid() &&
        row.schedule.ownerInstance == row.ownerInstance;
    aggregateParent = engine.ResolvePlayableService(row.parentService);
    ownedScheduleChild = aggregateParent == nullptr ? nullptr
        : FindDirectScheduleAggregateChild(*aggregateParent, row.ownerInstance, row.ownerEpoch);
    const bool scheduleChild = row.scheduleAggregate != nullptr ||
        (aggregateParent != nullptr && aggregateParent->scheduleAggregate != nullptr) ||
        (ownedScheduleChild != nullptr && ownedScheduleChild->lifecycleOwned &&
         harken::Engine::SameSelectionServiceReference(ownedScheduleChild->service, PlayableServiceReference(row)));
    if (row.parentService.Valid() && !row.partitionRetiring &&
        (row.queueMode || IsOrdinaryContainerStart(row) || ownsVariableSchedule || scheduleChild)) {
        const bool beginCancellation =
            (ancestorCancelling || !engine.playableInstances.Classify(row.rootInstance).live) &&
            (row.controlLifecycle == harken::PlayableControlLifecycle::Preparing ||
             row.controlLifecycle == harken::PlayableControlLifecycle::Active);
        if (beginCancellation) {
            const auto reason = ancestorReason;
            const bool normalAncestorStop = ancestorCancelling && !ancestorPending && ancestorStopRequested;
            if (DropLiveScheduleGroupMemberArms(engine, observedAudioSequence, true, &row,
                    false, harken::AudioSliceInvalidateReason::Cancel, true) !=
                QueueCancellationLeaseStatus::Clear) return RowStep::Next;
            const bool originalLaneStop = normalAncestorStop &&
                row.immediateLane.Valid() && privateAttempt != nullptr && row.InvocationValid() &&
                privateAttempt->initialService == row.identity &&
                privateAttempt->initialInvocationGeneration == row.invocationGeneration &&
                row.BelongsToImmediateCohort(privateAttempt->root) &&
                privateAttempt->lane.slot == row.immediateLane.slot &&
                privateAttempt->lane.generation == row.immediateLane.generation &&
                privateAttempt->privateVcProducerCount == 0u &&
                !engine.immediateActionLane.HasRegisteredEntries(
                    row.immediateLane.slot, row.immediateLane.generation);
            if (originalLaneStop) {
                bool ownsLaneParticipants = true;
                for (std::uint32_t participantCursor = 0;
                     const auto* participant = engine.NextOccupiedPlayableService(&participantCursor);) {
                    if (participant->phase == harken::EnginePlayableStartPhase::Free ||
                        participant->immediateLane.slot != row.immediateLane.slot ||
                        participant->immediateLane.generation != row.immediateLane.generation ||
                        IsPlayableServiceDescendant(engine, *participant, row)) continue;
                    ownsLaneParticipants = false;
                    break;
                }
                // Stop the original cohort before its remaining buckets see invalidated members.
                if (ownsLaneParticipants &&
                    !engine.immediateActionLane.Cancel(row.immediateLane)) return RowStep::Next;
            }
            if (row.queueMode && !row.queueAbortRequested &&
                !normalAncestorStop &&
                !FailQueueForInvalidation(engine, row,
                    observedAudioSequence * blockFrames, harken::QueueFailureReason::TargetPreparationFailed,
                    harken::ConditionalQueueActivation::InvalidatedIdentity, reason)) return RowStep::Next;
            if (row.queueMode && normalAncestorStop) {
                // Preserve the exact continuation for the existing Stop retirement owner.
                row.queueAbortRequested = true;
                row.queueNaturalEnd = true;
                row.queueSignalOnlyNoOverlap = false;
                row.queueDeferredNeedsFullPreparation = false;
                row.pendingFutureCount = 0;
            }
            if (IsOrdinaryContainerStart(row) && row.scheduleLeafCount > 1) {
                for (std::uint32_t index = 0; index < row.scheduleLeafCount; ++index)
                    RequestPlayableArmCancellation(engine,
                        engine.ReadPlayableMember(row.scheduleStorageBase + index).arm);
            } else (void)AbortTimelineArm(engine, row.arm);
            row.pendingControlCause = ancestorCause;
            RecordPlayableControlTree(engine, row.rootInstance, ancestorCause);
            row.controlReason = reason;
            row.controlLifecycle = harken::PlayableControlLifecycle::Cancelling;
            row.phase = harken::EnginePlayableStartPhase::Cancelling;
            if (row.variableControlInstance.Valid()) WakePlayableServiceTree(engine, row);
        }
    }
    if (row.ordinaryStartTransaction.Valid() &&
        !row.ordinaryStartPageRemoved) {
        const bool filedAction = row.phase == harken::EnginePlayableStartPhase::Filed &&
            row.controlReason == harken::PlayableControlReason::None &&
            row.InvocationValid() && row.Invocation().actionFiring != 0;
        // Reissue the same request after an earlier source blocked publication.
        // A standalone Sound still needs its full request when that blocker clears.
        if (filedAction && observedAudioSequence <= row.startFrame / blockFrames &&
            row.startFrame >= engine.timelinePool.PublishCutoffFrame()) {
            if (IsOrdinaryContainerStart(row))
                visit.requireRollingPublication(row.startFrame - row.startFrame % blockFrames);
            else
                visit.requirePublication(row.startFrame);
        }
        const bool expiredUnstartedAction = filedAction &&
            observedAudioSequence > row.startFrame / blockFrames &&
            CaptureOrdinaryUnpublishedStartProof(engine, row);
        if (expiredUnstartedAction) {
            row.controlReason = harken::PlayableControlReason::Deadline;
            row.controlLifecycle = harken::PlayableControlLifecycle::FailingSourceActive;
            row.phase = harken::EnginePlayableStartPhase::Cancelling;
            row.pendingFutureCount = 0;
            (void)AbortTimelineArm(engine, row.arm);
        }
        if (row.phase == harken::EnginePlayableStartPhase::Cancelling &&
            !ServiceOrdinaryUnpublishedStartExit(engine, row))
            return RowStep::Next;
    }
    if (row.partitionRetiring) {
        // A parent can retain the first leaf long after a nested match has
        // switched. Release retired aliases before testing the storage fence.
        if (row.parentService.Valid() && row.controlReason == harken::PlayableControlReason::StopRequested &&
            !ReleaseAncestorVariableMembers(engine, row)) {
            engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
            return RowStep::Next;
        }
        if (PlayableMemberStorageHasReaders(engine, row)) {
            (void)engine.playablePartitions.DeferRetirement(
                row.partition, row.identity, observedAudioSequence);
            return RowStep::Next;
        }
        if (engine.playablePartitions.CanRelease(row.partition, row.identity, observedAudioSequence)) {
            const auto reset = ResetPlayableStartRow(engine, row);
            if (reset == PlayableStartResetResult::Fault)
                engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
        }
        return RowStep::Next;
    }
    if (row.pendingDirectStartBinding) {
        if (row.phase == harken::EnginePlayableStartPhase::Cancelling ||
            row.pendingCancellationIntent != 0) {
            if (!CancelSourceStartLaneMembers(engine, row, UINT64_MAX)) return RowStep::Next;
            row.pendingDirectStartBinding = false;
            row.pendingDirectEntryFrame = 0;
        } else {
            if (HasSharedScheduleSourceSettlement(engine, row)) return RowStep::Next;
            const auto binding = BindAcknowledgedDirectStart(engine, row);
            if (binding == DirectPendingStartResult::Waiting) return RowStep::Next;
            if (binding == DirectPendingStartResult::Refused) {
                if (!CancelSourceStartLaneMembers(engine, row, UINT64_MAX)) return RowStep::Next;
                row.pendingDirectStartBinding = false;
                row.pendingDirectEntryFrame = 0;
                row.controlLifecycle = harken::PlayableControlLifecycle::FailingSourceActive;
                row.controlReason = harken::PlayableControlReason::StartRefused;
                row.phase = harken::EnginePlayableStartPhase::Cancelling;
                row.pendingFutureCount = 0;
            }
        }
    }
    if (WaitingForQueueChildPromotion(engine, row)) return RowStep::Next;
    if (row.queueMode && !row.parentService.Valid() && !row.frontierChildService.Valid() && row.hasZeroWorkCompletion &&
        row.QueuePayload().queueCurrentScheduleLeafCount == 0 && !row.arm.Valid() &&
        row.controlLifecycle == harken::PlayableControlLifecycle::Active &&
        row.activeLeafInstance != 0 && row.activeLeafInstance != row.rootInstance &&
        observedAudioSequence * blockFrames >= row.zeroWorkCompletionFrame) {
        const auto child = row.activeLeafInstance;
        const auto view = engine.playableInstances.Classify(child);
        harken::ContainerPlaybackRow playback{};
        if (view.live &&
            (!PublishNaturalPlayableCompletion(engine, child, std::max<std::uint64_t>(1u, observedAudioSequence)) ||
             (engine.containerPlayback.Capture(view.parent, &playback) && playback.activeChild == child &&
              !ConsumeNaturalContainerChild(engine, view.parent, child)))) {
            engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
            return RowStep::Next;
        }
        if (view.live &&
            !RetirePlayableInstanceTree(engine, child, harken::PlayableTerminalKind::NaturalCompletion)) return RowStep::Next;
        if (view.live) RetireEmptyQueueBranch(engine, row, view.parent,
            std::max<std::uint64_t>(1u, observedAudioSequence));
        row.activeLeafInstance = 0;
    }
    const auto previousNativeCurrent = row.frontierChildService;
    if (row.queueMode &&
        ServiceNativeQueueMusicTransition(engine, row, observedAudioSequence, blockingFrame, requiredPublicationFrame)) return RowStep::Next;
    // An applied handoff exposes the next real Current now. Prepare its
    // next boundary in this visit before a short fade prelude passes cutoff.
    if (!harken::Engine::SameSelectionServiceReference(previousNativeCurrent, row.frontierChildService) &&
        ServiceNativeQueueMusicTransition(engine, row, observedAudioSequence, blockingFrame, requiredPublicationFrame)) return RowStep::Next;
    if (row.scheduleTerminalChild && ServiceScheduleTerminalChild(engine, row, observedAudioSequence,
            blockingFrame, requiredPublicationFrame)) return RowStep::Next;
    if (row.ordinaryChildHandoff && !ServiceOrdinaryNativePreparation(engine, row, blockingFrame)) {
        engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
        return RowStep::Next;
    }
    if (requiredPublicationFrame && row.ordinaryChildHandoff &&
        row.ordinaryChildHandoff->withdrawFrom == SIZE_MAX && !row.ordinaryChildHandoff->published.empty()) {
        const auto* next = engine.ResolvePlayableService(row.ordinaryChildHandoff->published.front());
        if (next && !WaitForHandoffSource(engine, *next, blockingFrame) &&
            next->startFrame < HandoffPreparationLimit(engine, row.startFrame))
            *requiredPublicationFrame = std::max(*requiredPublicationFrame, next->startFrame);
    }
    if ((row.scheduleVariableChildren || (row.variableControlInstance.Valid() &&
            row.phase == harken::EnginePlayableStartPhase::Cancelling)) &&
        ServiceScheduleVariableChildren(engine, row)) return RowStep::Next;
    if (row.scheduleAggregate &&
        ServiceScheduleAggregate(engine, row, observedAudioSequence, blockingFrame, requiredPublicationFrame)) return RowStep::Next;
    if (row.zeroWorkMarker) {
        const std::uint64_t currentFrame =
            observedAudioSequence > UINT64_MAX / blockFrames
                ? UINT64_MAX
                : observedAudioSequence * blockFrames;
        if (row.controlLifecycle ==
                harken::PlayableControlLifecycle::Preparing ||
            row.controlLifecycle ==
                harken::PlayableControlLifecycle::Active) {
            if (currentFrame < row.startFrame) {
                if (requiredPublicationFrame != nullptr) {
                    *requiredPublicationFrame = std::max(*requiredPublicationFrame,
                        (hasScheduleAggregateAncestor || (row.parentService.Valid() && IsOrdinaryContainerStart(row)))
                            ? RollingPlayablePublicationFrame(engine, observedAudioSequence, row.startFrame)
                            : row.startFrame);
                }
                return RowStep::Next;
            }
            if (IsOrdinaryContainerStart(row) &&
                row.activeLeafInstance != 0 &&
                row.activeLeafInstance != row.rootInstance) {
                if (!CommitPlayableSelections(engine, row)) return RowStep::Next;
                row.zeroWorkMarker = false;
                row.pendingFutureCount = 0;
                const bool consumed = ConsumeCurrentContainerChildCompletion(
                    engine, row, row.ticket);
                const bool continued = consumed &&
                    ContinueContainerLoopIfNeeded(engine, row);
                const auto root = engine.playableInstances.Classify(
                    row.rootInstance);
                if (!consumed ||
                    (!continued &&
                     (!root.live ||
                      root.lifecycle <
                          harken::PlayableLifecycle::LogicalComplete ||
                      root.terminalOutcome.kind !=
                          harken::PlayableTerminalKind::NaturalCompletion))) {
                    row.controlLifecycle = harken::
                        PlayableControlLifecycle::FailingSourceActive;
                row.controlReason =
                        harken::PlayableControlReason::StartRefused;
                    row.phase = harken::EnginePlayableStartPhase::Cancelling;
                } else if (!continued) {
                    row.controlLifecycle = harken::
                        PlayableControlLifecycle::LogicalComplete;
                    row.controlReason =
                        harken::PlayableControlReason::Natural;
                }
                return RowStep::Next;
            }
            row.phase = harken::EnginePlayableStartPhase::Started;
            row.lastAppliedBlockSequence = observedAudioSequence;
            row.controlLifecycle =
                harken::PlayableControlLifecycle::Active;
            row.pendingFutureCount = 0;
            if (!PublishNaturalPlayableCompletion(engine, row.rootInstance, row.ticket)) {
                engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
                return RowStep::Next;
            }
            const auto completed = engine.playableInstances.Classify(row.rootInstance);
            if (row.root.kind == harken::PlayableKindV1::Sound && completed.parent != 0 &&
                !ConsumeNaturalContainerChild(engine, completed.parent, row.rootInstance)) {
                engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
                return RowStep::Next;
            }
            row.controlLifecycle =
                harken::PlayableControlLifecycle::LogicalComplete;
            row.controlReason = harken::PlayableControlReason::Natural;
            return RowStep::Next;
        }
        ReleaseAdmissionOccupancyAndRetire(
            engine, row, observedAudioSequence);
        return RowStep::Next;
    }
    if (row.parentService.Valid()) {
        const bool ownsVariableSchedule = row.variableControlInstance.Valid() &&
            row.schedule.ownerInstance == row.ownerInstance;
        if (!row.queueMode && !IsOrdinaryContainerStart(row) && !ownsVariableSchedule && !scheduleChild) return RowStep::Next;
        const auto* parent = engine.ResolvePlayableService(row.parentService);
        if (parent != nullptr &&
            row.phase == harken::EnginePlayableStartPhase::AwaitingArmAck) {
            const bool initialGate = std::any_of(parent->variableControlInitialArms.Discrete().begin(),
                parent->variableControlInitialArms.Discrete().begin() +
                    parent->variableControlInitialDiscreteMemberCount,
                [&row](const auto& arm) {
                    return arm.Valid() && arm.slot == row.arm.slot && arm.generation == row.arm.generation;
                });
            if (initialGate) {
                if (!parent->variableControlDiscreteDecisionCommitted) return RowStep::Next;
                row.phase = harken::EnginePlayableStartPhase::Filed;
            }
        }
    }
    return RowStep::Proceed;
}

RowStep ReconcileSupersededBanks(PlaybackVisit& visit) noexcept {
    auto& engine = visit.engine;
    auto& row = visit.row;
    auto& observedAudioSequence = visit.observedAudioSequence;
    auto& blockFrames = visit.blockFrames;
    auto& startedRootSound = visit.startedRootSound;

    const auto waitForDeferredSupersede = [&engine](
        harken::ScheduleGroupSliceIdentity& identity,
        harken::BankVersionToken& bank, bool& deferred) {
        if (!deferred) return true;
        harken::DecisionCommittedSnapshot decision{};
        if (engine.decisions.CaptureCommitted(identity.decision,
                                               &decision) &&
            (decision.audioState ==
                 harken::AudioGroupState::PostStartInvalidated ||
             decision.audioState == harken::AudioGroupState::Retired)) {
            identity = {};
            deferred = false;
            return bank.Valid();
        }
        harken::SchedulePageGroupView group{};
        if (!engine.timelinePool.ResolveScheduleGroupSliceProducer(
                identity, &group) || group.lease == nullptr) {
            engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
            return false;
        }
        const harken::AudioSliceLeaseSnapshot lease =
            group.lease->Capture();
        if (lease.state == harken::AudioSliceState::SliceClaimed ||
            (lease.state == harken::AudioSliceState::SliceApplied &&
             lease.invalidateAfterSlice)) {
            return false;
        }
        if (lease.state != harken::AudioSliceState::SliceApplied ||
            (lease.pendingReasonBits &
             harken::AudioSliceReasonSupersede) == 0) {
            engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
            return false;
        }
        identity = {};
        deferred = false;
        return bank.Valid();
    };
    if (!startedRootSound && row.HasFeatureArrays()) {
        if ((row.variableControlDiscreteDeferredSupersede &&
             !waitForDeferredSupersede(
                row.VariableControlDiscreteDeferredSupersedeSlice(),
                row.VariablePayload().variableControlDiscreteDeferredSupersedeBank,
                row.variableControlDiscreteDeferredSupersede)) ||
            (row.variableControlDeferredSupersede &&
             !waitForDeferredSupersede(
                row.VariableControlDeferredSupersedeSlice(),
                row.VariablePayload().variableControlDeferredSupersedeBank,
                row.variableControlDeferredSupersede))) {
            return RowStep::Next;
        }
        if (row.VariablePayload().variableControlDiscreteDeferredSupersedeBank.Valid() &&
            !row.variableControlDiscreteRetargetPrepared) {
            row.variableControlDiscreteNextEvaluationFrame =
                observedAudioSequence > UINT64_MAX / blockFrames
                    ? UINT64_MAX
                    : observedAudioSequence * blockFrames;
            row.VariablePayload().variableControlDiscreteDeferredSupersedeBank = {};
        }
        if (row.VariablePayload().variableControlDeferredSupersedeBank.Valid() &&
            !row.variableControlRetargetPrepared) {
            row.VariablePayload().variableControlNextEvaluationFrame =
                observedAudioSequence > UINT64_MAX / blockFrames
                    ? UINT64_MAX
                    : observedAudioSequence * blockFrames;
            row.VariablePayload().variableControlDeferredSupersedeBank = {};
        }
    }
    return RowStep::Proceed;
}

RowStep SettleTerminalAndAbortedSources(PlaybackVisit& visit) noexcept {
    auto& engine = visit.engine;
    auto& row = visit.row;
    auto& observedAudioSequence = visit.observedAudioSequence;
    auto& startedRootSound = visit.startedRootSound;

    if (row.terminalObserved) {
        (void)StageFinalQueueOccurrence(visit);
        if (row.queueNestedParentPending &&
            row.controlLifecycle == harken::PlayableControlLifecycle::Active &&
            (!row.HasFeatureArrays() || !row.QueuePayload().queueCurrentCompositeOwner.Valid()) &&
            !row.queueArrivalDecision.Valid() &&
            (!row.HasFeatureArrays() || row.QueuePayload().queueRetiringOccurrence.generation == 0)) {
            (void)PromoteNestedQueueParent(engine, row);
            return RowStep::Next;
        }
        if (!row.queueMode) {
            if (row.controlReason ==
                    harken::PlayableControlReason::Natural &&
                row.controlLifecycle == harken::
                    PlayableControlLifecycle::LogicalComplete) {
                (void)engine.playableInstances.AdvanceLifecycle(
                    row.rootInstance,
                    harken::PlayableLifecycle::AudibleRetiring);
                row.controlLifecycle = harken::
                    PlayableControlLifecycle::AudibleRetiring;
                row.childLiveCount = 0;
                row.childAudibleRetiringCount = 0;
                row.pendingFutureCount = 0;
                return RowStep::Next;
            }
            ReleaseAdmissionOccupancyAndRetire(
                engine, row, observedAudioSequence);
            return RowStep::Next;
        }
    }
    if (!startedRootSound && row.queueAbortRequested &&
        row.HasFeatureArrays() && row.QueuePayload().queueCurrentCompositeOwner.Valid() &&
        !(row.scheduleTerminalChild != nullptr && row.scheduleTerminalChild->queueCompletionOwner.Valid() &&
          row.scheduleTerminalChild->queueCompletionOwner.slot == row.QueuePayload().queueCurrentCompositeOwner.slot &&
          row.scheduleTerminalChild->queueCompletionOwner.generation == row.QueuePayload().queueCurrentCompositeOwner.generation)) {
        const std::size_t memberBase = row.QueuePayload().queueCurrentScheduleBase;
        const std::uint32_t count = row.QueuePayload().queueCurrentScheduleLeafCount;
        if (count == 0 ||
            memberBase + count >
                engine.PlayableMemberCount()) {
            engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
            row.controlLifecycle = harken::PlayableControlLifecycle::
                FailingSourceActive;
                row.controlReason =
                harken::PlayableControlReason::StartRefused;
            row.phase = harken::EnginePlayableStartPhase::Cancelling;
            return RowStep::Next;
        }
        if (!row.queueCompositeMirrorsCleared) {
            bool cleared = true;
            for (std::uint32_t index = 0; index < count; ++index) {
                const auto* member = engine.FindLogicalPlayableMember(memberBase + index);
                if (member == nullptr) {
                    cleared = false;
                    break;
                }
                const auto& completion = member->nativeCompletion;
                const harken::VoiceLedger::RenderOwner renderOwner =
                    engine.ledger.OwnerForRender(member->render);
                cleared =
                    (!renderOwner.live ||
                     engine.ledger.ClearCompletionMutationExact(
                         renderOwner.ledgerSlot,
                         {member->occurrence, completion.owner})) &&
                    cleared;
            }
            if (!cleared) {
                engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
                row.controlLifecycle = harken::PlayableControlLifecycle::
                    FailingSourceActive;
                row.controlReason =
                    harken::PlayableControlReason::StartRefused;
                row.phase =
                    harken::EnginePlayableStartPhase::Cancelling;
                return RowStep::Next;
            }
            row.queueCompositeMirrorsCleared = true;
        }
        if (engine.compositeCompletionOwners.Release(
                row.QueuePayload().queueCurrentCompositeOwner,
                engine.timelineOccurrences, observedAudioSequence)) {
                for (std::uint32_t index = 0; index < count; ++index) {
                    auto& member = engine.MutableLogicalPlayableMember(memberBase + index);
                    auto& occurrence = member.occurrence;
                    (void)TryReleaseOccurrenceAfterFence(
                        engine, occurrence, observedAudioSequence);
                    if (occurrence.generation == 0) {
                        member.nativeCompletion = {};
                    }
            }
            row.QueuePayload().queueCurrentCompositeOwner = {};
        }
    }
    if (!startedRootSound && row.queueFinalSourceTombstoned &&
        (!row.queueNestedParentPending ||
         row.controlLifecycle != harken::PlayableControlLifecycle::Active) &&
        (!row.HasFeatureArrays() || !row.QueuePayload().canonicalInitialQueueDecision.Valid()) &&
        !row.queueArrivalDecision.Valid() &&
        (!row.HasFeatureArrays() || row.QueuePayload().queueRetiringOccurrence.generation == 0) &&
        (!row.HasFeatureArrays() || row.QueuePayload().queueAbortedSuccessorOccurrence.generation == 0) &&
        row.queueInstance.Valid() &&
        ClearQueueSuccessorInstallationAfterNativeEnd(engine, row, observedAudioSequence) &&
        engine.ReleaseOriginalQueue(row.queueInstance)) {
        row.queueInstance = {};
        if (row.queueParentInstance.Valid()) {
            if (engine.ReleaseOriginalQueue(row.queueParentInstance))
                row.queueParentInstance = {};
        }
        row.queueCleanupStarted = true;
    }
    return RowStep::Proceed;
}

} // namespace harken_api
