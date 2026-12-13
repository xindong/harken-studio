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
#include "MusicPlayback.h"
#include "QueueContinuation.h"
#include "QueuePlayback.h"
#include "QueueResources.h"
#include "QueueSettlement.h"
#include "VariableControlPlayback.h"
#include "../playback/PlaybackCancellation.h"
#include "../playback/PlaybackCompletion.h"
#include "../playback/PlaybackOperations.h"
#include "../playback/PlaybackPreparation.h"
#include "../playback/PlaybackRetirement.h"
#include "../playback/PlaybackTypes.h"
#include "../playback/SharedStart.h"
#include "../playback/StartPublication.h"

namespace harken_api {

RowStep ReconcileQueueArrival(PlaybackVisit& visit) noexcept {
    auto& engine = visit.engine;
    auto& row = visit.row;
    auto& observedAudioSequence = visit.observedAudioSequence;
    auto& blockFrames = visit.blockFrames;
    auto& startedRootSound = visit.startedRootSound;

    if (!startedRootSound && row.queueMode && row.queueInstance.Valid() &&
        row.queueWorldUsesCurrentAuthority && !row.queueAbortRequested &&
        (row.controlLifecycle ==
             harken::PlayableControlLifecycle::Preparing ||
         row.controlLifecycle ==
             harken::PlayableControlLifecycle::Active) &&
        engine.variables.CurrentPlayableWorld().generation !=
            row.Invocation().worldGeneration) {
        const std::uint64_t failureFrame =
            observedAudioSequence > UINT64_MAX / blockFrames
                ? UINT64_MAX
                : observedAudioSequence * blockFrames;
        if (!FailQueueForWorldReplacement(engine, row,
                                          failureFrame)) {
            ReleaseAdmissionOccupancyAndRetire(
                engine, row, observedAudioSequence);
            return RowStep::Next;
        }
    }
    if (!startedRootSound && row.queueCleanupStarted && row.HasFeatureArrays()) {
        if (row.QueueFiling().queueDecision.Valid() &&
            ReclaimCompletedQueueDecisionGroup(engine, row, row.QueueFiling().queueArmGroup, observedAudioSequence) &&
            TransferDecisionRetirement(engine, row.QueueFiling().queueDecision, false, row.QueueFiling().queueArmGroup)) {
            row.QueueFiling().queueDecision = {};
            row.QueueFiling().queueArmGroup = {};
        }
    }
    if (!startedRootSound) {
        (void)TransferActiveQueueArrival(engine, row);
    }
    if (!startedRootSound && row.queueArrivalDecision.Valid()) {
        if (!row.queueArrivalCleanupStarted) {
            harken::ArmGroupSnapshot arrivalGroup{};
            if (!row.HasFeatureArrays() || !CaptureRetiringGroupTombstones(visit,
                    row.QueuePayload().queueArrivalArmGroup,
                    row.QueuePayload().queueArrivalTransitionGroupArmCount, &arrivalGroup)) {
                row.controlLifecycle = harken::PlayableControlLifecycle::
                    FailingSourceActive;
                row.controlReason =
                    harken::PlayableControlReason::StartRefused;
                row.phase =
                    harken::EnginePlayableStartPhase::Cancelling;
                return RowStep::Next;
            }
            const std::uint64_t retireSequence =
                arrivalGroup.memberCount == 0
                    ? observedAudioSequence
                    : arrivalGroup.maxTombstoneSequence;
            const bool groupComplete =
                arrivalGroup.state ==
                    harken::ArmGroupState::Retiring &&
                arrivalGroup.tombstonedCount ==
                    arrivalGroup.memberCount;
            bool transitionRetired = groupComplete;
            if (groupComplete &&
                row.QueuePayload().queueArrivalTransition.Valid()) {
                harken::TransitionInstanceSnapshot transition{};
                transitionRetired =
                    engine.transitionInstances.Capture(
                        row.QueuePayload().queueArrivalTransition, &transition);
                if (transitionRetired &&
                    transition.state == harken::
                        TransitionAudibleGateState::Replaceable) {
                    transitionRetired =
                        engine.transitionInstances.InvalidateReady(
                            row.QueuePayload().queueArrivalTransition);
                }
                transitionRetired = transitionRetired &&
                    engine.transitionInstances.BeginRetire(
                        row.QueuePayload().queueArrivalTransition, retireSequence);
            }
            if (groupComplete && transitionRetired &&
                (row.queueArrivalDecisionCancelled || row.QueuePayload().queueArrivalCurrentRelease.Valid() ||
                 engine.decisions.Retire(
                     row.queueArrivalDecision,
                     retireSequence))) {
                    if (row.QueuePayload().queueAbortedSuccessorOccurrence.generation !=
                        0) {
                        if (engine.timelineOccurrences.StageOf(
                                row.QueuePayload().queueAbortedSuccessorOccurrence) ==
                            harken::OccurrenceStage::Preparing) {
                            (void)engine.timelineOccurrences.Advance(
                                row.QueuePayload().queueAbortedSuccessorOccurrence,
                                harken::OccurrenceStage::Active);
                        }
                        if (engine.timelineOccurrences.StageOf(
                                row.QueuePayload().queueAbortedSuccessorOccurrence) ==
                            harken::OccurrenceStage::Active) {
                            (void)engine.timelineOccurrences.Advance(
                                row.QueuePayload().queueAbortedSuccessorOccurrence,
                                harken::OccurrenceStage::LogicalDone);
                        }
                        if (engine.timelineOccurrences.StageOf(
                                row.QueuePayload().queueAbortedSuccessorOccurrence) ==
                            harken::OccurrenceStage::LogicalDone) {
                            (void)engine.timelineOccurrences.Advance(
                                row.QueuePayload().queueAbortedSuccessorOccurrence,
                                harken::OccurrenceStage::
                                    AwaitingEventFence);
                        }
                    }
                    row.queueArrivalCleanupStarted = true;
            }
        }
        if (!ReconcileRetiringQueueArrival(engine, row, observedAudioSequence)) return RowStep::Next;
    }
    if (!startedRootSound &&
        ((row.HasFeatureArrays() && row.QueuePayload().queueAbortedSuccessorOccurrence.generation != 0 &&
          !row.queueArrivalDecision.Valid()) ||
         (row.queueAbortRequested && row.HasFeatureArrays() && row.QueueFiling().queueArmGroup.Valid()))) {
        for (std::uint32_t index = 0;
             index < (row.HasFeatureArrays() ? row.QueueFiling().queueTransitionGroupArmCount : 0u); ++index) {
            const harken::TimelineArmToken token =
                row.QueueFiling().queueTransitionGroupArms[index];
            harken::TimelineArmObservation arm{};
            if (!engine.timelineArms.Observe(token, &arm) ||
                arm.state != harken::ArmState::Tombstoned) {
                continue;
            }
            if (token.slot == row.QueueFiling().queueSuccessorArm.slot &&
                token.generation == row.QueueFiling().queueSuccessorArm.generation) {
                row.queueSuccessorArmTombstoned = true;
            }
            if (row.QueueFiling().queueArmGroup.Valid()) {
                (void)engine.armGroups.Tombstone(
                    row.QueueFiling().queueArmGroup, token,
                    std::max<std::uint64_t>(
                        1u, arm.tombstoneAudioSequence));
            }
        }
        harken::ArmGroupSnapshot abortedGroup{};
        const bool groupComplete = row.HasFeatureArrays() && row.QueueFiling().queueArmGroup.Valid() &&
            engine.armGroups.Capture(
                row.QueueFiling().queueArmGroup, &abortedGroup) &&
            abortedGroup.state == harken::ArmGroupState::Retiring &&
            abortedGroup.tombstonedCount ==
                abortedGroup.memberCount;
        const bool canonicalCurrent = row.QueuePayload().canonicalInitialQueueDecision.Valid() &&
            SameCanonicalDecision(abortedGroup.parent, row.QueuePayload().canonicalInitialQueueDecision);
        const bool conflictingCanonical = row.HasFeatureArrays() && row.QueuePayload().canonicalInitialQueueDecision.Valid() && !canonicalCurrent &&
            (SameCanonicalDecision(row.QueueFiling().queueDecision, row.QueuePayload().canonicalInitialQueueDecision) ||
             (row.QueueFiling().queueTransition.slot == row.CanonicalInitialQueueRequest().transitionGate.slot &&
              row.QueueFiling().queueTransition.generation == row.CanonicalInitialQueueRequest().transitionGate.generation));
        bool transitionRetired = groupComplete && !conflictingCanonical;
        // Canonical retirement validates ownership and reuses an actual
        // Retired sequence in TransferCanonicalQueueRetirement below.
        if (groupComplete && !canonicalCurrent && !conflictingCanonical && row.QueueFiling().queueTransition.Valid()) {
            harken::TransitionInstanceSnapshot transition{};
            transitionRetired = engine.transitionInstances.Capture(
                row.QueueFiling().queueTransition, &transition);
            if (transitionRetired &&
                transition.state == harken::
                    TransitionAudibleGateState::Replaceable) {
                transitionRetired =
                    engine.transitionInstances.InvalidateReady(
                        row.QueueFiling().queueTransition);
            }
            transitionRetired = transitionRetired &&
                engine.transitionInstances.BeginRetire(
                    row.QueueFiling().queueTransition,
                    abortedGroup.maxTombstoneSequence);
        }
        bool transitionReclaimed = transitionRetired && !conflictingCanonical &&
            (!canonicalCurrent || SameCanonicalDecision(row.QueueFiling().queueDecision, row.QueuePayload().canonicalInitialQueueDecision));
        // Canonical Group, Transition and Bank leave through their sole record.
        if (transitionRetired && !canonicalCurrent && !conflictingCanonical && row.QueueFiling().queueTransition.Valid()) {
            transitionReclaimed = engine.transitionInstances.Reclaim(
                row.QueueFiling().queueTransition, observedAudioSequence);
            if (!transitionReclaimed) {
                harken::TransitionInstanceSnapshot transition{};
                transitionReclaimed =
                    !engine.transitionInstances.Capture(
                        row.QueueFiling().queueTransition, &transition);
            }
        }
        if (groupComplete && transitionReclaimed &&
            ReclaimCompletedQueueDecisionGroup(engine, row,
                row.QueueFiling().queueArmGroup, observedAudioSequence)) {
            row.QueueFiling().queueArmGroup = {};
            row.QueuePayload().queueSourceArm = {};
            row.QueueFiling().queueSourceControlArmCount = 0;
            row.ClearQueueSourcePrograms();
            row.QueueFiling().queueTransitionGroupArmCount = 0;
            row.QueueFiling().queueTransitionGroupArms.Clear();
            row.QueueFiling().queueTransition = {};
            row.QueueFiling().queueTransitionEndFrame = 0;
            if (row.QueueFiling().queueDecision.Valid() &&
                row.QueuePayload().queueCurrentOccurrence.generation == 0 &&
                !harken::IsBoundKnownCompletionPredicate(
                    row.QueuePayload().queueCurrentCompletion)) {
                if (TransferDecisionRetirement(engine, row.QueueFiling().queueDecision, !row.QueueFiling().queueDecisionCommitted))
                    row.QueueFiling().queueDecision = {};
            }
        }
        if (row.queueSuccessorArmTombstoned &&
            (!row.HasFeatureArrays() || !row.QueueFiling().queueArmGroup.Valid())) {
                if (engine.timelineOccurrences.StageOf(
                        row.QueuePayload().queueAbortedSuccessorOccurrence) ==
                    harken::OccurrenceStage::Preparing) {
                    (void)engine.timelineOccurrences.Advance(
                        row.QueuePayload().queueAbortedSuccessorOccurrence,
                        harken::OccurrenceStage::Active);
                }
                if (engine.timelineOccurrences.StageOf(
                        row.QueuePayload().queueAbortedSuccessorOccurrence) ==
                    harken::OccurrenceStage::Active) {
                    (void)engine.timelineOccurrences.Advance(
                        row.QueuePayload().queueAbortedSuccessorOccurrence,
                        harken::OccurrenceStage::LogicalDone);
                }
                if (engine.timelineOccurrences.StageOf(
                        row.QueuePayload().queueAbortedSuccessorOccurrence) ==
                    harken::OccurrenceStage::LogicalDone) {
                    (void)engine.timelineOccurrences.Advance(
                        row.QueuePayload().queueAbortedSuccessorOccurrence,
                        harken::OccurrenceStage::AwaitingEventFence);
                }
        }
    }
    if (!startedRootSound && row.HasFeatureArrays() && row.QueuePayload().queueAbortedSuccessorOccurrence.generation != 0 &&
        !row.queueArrivalDecision.Valid() &&
        (!row.HasFeatureArrays() || !row.QueueFiling().queueArmGroup.Valid()) &&
        ClearQueueSuccessorInstallationAfterNativeEnd(engine, row, observedAudioSequence) &&
        TryReleaseOccurrenceAfterFence(
            engine, row.QueuePayload().queueAbortedSuccessorOccurrence,
            observedAudioSequence)) {
        if (row.HasFeatureArrays()) row.QueueFiling().queueSuccessorArm = {};
        row.QueuePayload().queueSuccessorRenderHandle = 0;
        row.queueSuccessorArmTombstoned = false;
    }
    if (!startedRootSound && row.HasFeatureArrays() && row.QueuePayload().queueRetiringOccurrence.generation != 0 &&
        (row.QueuePayload().queueRetiringOwner.kind ==
             harken::CompletionOwnerKind::None ||
         engine.timelineOccurrences.CompletionOwnerReleaseFencePassed(
             row.QueuePayload().queueRetiringOccurrence,
             observedAudioSequence)) &&
        TryReleaseOccurrenceAfterFence(
            engine, row.QueuePayload().queueRetiringOccurrence,
            observedAudioSequence)) {
        row.QueuePayload().queueRetiringOwner = {};
    }
    return RowStep::Proceed;
}

RowStep ServiceQueueContinuation(PlaybackVisit& visit) noexcept {
    auto& engine = visit.engine;
    auto& row = visit.row;
    auto& observedAudioSequence = visit.observedAudioSequence;
    auto& blockFrames = visit.blockFrames;
    auto& startedRootSound = visit.startedRootSound;

    if (!startedRootSound && row.queueContinuationPrepared && !row.queueAbortRequested &&
        row.phase != harken::EnginePlayableStartPhase::Cancelling) {
        harken::DecisionCommittedSnapshot committedHandoff{};
        harken::QueueInstanceSnapshot pendingQueue{};
        if (row.QueueFiling().queueDecisionCommitted &&
            engine.decisions.CaptureCommitted(row.QueueFiling().queueDecision, &committedHandoff) &&
            (committedHandoff.audioState == harken::AudioGroupState::DeadlineInvalidated ||
             committedHandoff.audioState == harken::AudioGroupState::PostStartDeadlineInvalidated) &&
            engine.queueInstances.Capture(row.queueInstance, &pendingQueue) &&
            pendingQueue.pendingVersion == row.QueueFiling().queueConditional.version &&
            pendingQueue.pendingActivation != harken::ConditionalQueueActivation::Activated) {
            if (FailQueueForInvalidation(engine, row,
                    committedHandoff.lastAudioSequence * blockFrames,
                    harken::QueueFailureReason::Deadline,
                    harken::ConditionalQueueActivation::InvalidatedDeadline,
                    harken::PlayableControlReason::Deadline))
                row.phase = harken::EnginePlayableStartPhase::Cancelling;
            return RowStep::Next;
        }
        visit.requireRollingPublication(row.queueDeferredNeedsFullPreparation
            ? row.QueueFiling().queueTransitionEndFrame : row.QueuePayload().queueCompletionFrame);
        harken::ArmGroupSnapshot pendingHandoff{};
        const bool needsHandoffAck = row.QueueFiling().queueDecisionCommitted &&
            engine.armGroups.Capture(row.QueueFiling().queueArmGroup, &pendingHandoff) &&
            pendingHandoff.state == harken::ArmGroupState::AwaitingAcks;
        if (!row.QueueFiling().queueDecisionCommitted || needsHandoffAck) {
            std::array<harken::TimelineArmObservation,
                       2u * harken::kMaxKnownScheduleLeaves>
                handoffArms{};
            const std::uint32_t handoffCount =
                row.QueueFiling().queueTransitionGroupArmCount;
            harken::ArmGroupSnapshot group{};
            if (handoffCount > handoffArms.size() ||
                handoffCount > row.QueueFiling().queueTransitionGroupArms.size() ||
                !engine.armGroups.Capture(row.QueueFiling().queueArmGroup, &group) ||
                group.parent.slot != row.QueueFiling().queueDecision.slot ||
                group.parent.generation != row.QueueFiling().queueDecision.generation ||
                group.memberCount != handoffCount) {
                row.controlLifecycle = harken::PlayableControlLifecycle::FailingSourceActive;
                row.controlReason = harken::PlayableControlReason::StartRefused;
                row.phase = harken::EnginePlayableStartPhase::Cancelling;
                return RowStep::Next;
            }
            const auto handoffArm = [&](std::uint32_t index) {
                return row.QueueFiling().queueTransitionGroupArms[index];
            };
            bool allHandoffArmsObserved = true;
            for (std::uint32_t index = 0;
                 index < handoffCount; ++index) {
                const harken::TimelineArmToken token =
                    handoffArm(index);
                allHandoffArmsObserved =
                    engine.timelineArms.Observe(
                        token, &handoffArms[index]) &&
                    allHandoffArmsObserved;
            }
            if (!allHandoffArmsObserved) {
                if (FailQueueForInvalidation(engine, row,
                        observedAudioSequence * blockFrames,
                        harken::QueueFailureReason::TargetPreparationFailed,
                        harken::ConditionalQueueActivation::InvalidatedIdentity,
                        harken::PlayableControlReason::StartRefused))
                    row.phase = harken::EnginePlayableStartPhase::Cancelling;
                return RowStep::Next;
            }
            bool publicationExpired = false;
            std::uint64_t firstHandoffFrame = UINT64_MAX;
            for (std::uint32_t index = 0; index < handoffCount; ++index) {
                const auto* nativeArm = engine.timelineArms.RowAt(handoffArm(index).slot);
                if (nativeArm == nullptr) continue;
                firstHandoffFrame = std::min(firstHandoffFrame, nativeArm->startFrame);
                publicationExpired = publicationExpired ||
                    !IsActionTimelineArmPublicationFresh(row.Invocation().actionFiring,
                        nativeArm->startFrame, blockFrames, observedAudioSequence);
            }
            if (!row.QueueFiling().queueDecisionCommitted && publicationExpired) {
                if (FailQueueForInvalidation(engine, row, firstHandoffFrame,
                        harken::QueueFailureReason::Deadline,
                        harken::ConditionalQueueActivation::InvalidatedDeadline,
                        harken::PlayableControlReason::Deadline))
                    row.phase = harken::EnginePlayableStartPhase::Cancelling;
                return RowStep::Next;
            }
            if (group.state == harken::ArmGroupState::AwaitingAcks) {
                for (std::uint32_t index = 0;
                     index < handoffCount; ++index) {
                    if (handoffArms[index].state !=
                        harken::ArmState::Armed ||
                        handoffArms[index].armedCompletionSequence == 0 ||
                        handoffArms[index].armedCompletionSequence > observedAudioSequence ||
                        handoffArms[index].parentGroup.decision.slot != row.QueueFiling().queueDecision.slot ||
                        handoffArms[index].parentGroup.decision.generation != row.QueueFiling().queueDecision.generation ||
                        handoffArms[index].memberIndex != index) {
                        continue;
                    }
                    const harken::TimelineArmToken token =
                        handoffArm(index);
                    (void)engine.armGroups.Acknowledge(
                        row.QueueFiling().queueArmGroup, token,
                        handoffArms[index].
                            armedCompletionSequence);
                }
                (void)engine.armGroups.Capture(row.QueueFiling().queueArmGroup, &group);
            }
            if (group.state == harken::ArmGroupState::Ready) {
                bool allPublished = true;
                for (std::uint32_t index = 0;
                     index < handoffCount; ++index) {
                    if (handoffArms[index].state ==
                        harken::ArmState::Armed) {
                        const harken::TimelineArmToken token =
                            handoffArm(index);
                        allPublished =
                            engine.timelineArms.Publish(token) &&
                            allPublished;
                    }
                }
                if (!allPublished) {
                    row.controlLifecycle = harken::
                        PlayableControlLifecycle::FailingSourceActive;
                    row.controlReason =
                        harken::PlayableControlReason::StartRefused;
                    row.phase =
                        harken::EnginePlayableStartPhase::Cancelling;
                    return RowStep::Next;
                }
                if (!row.QueueFiling().queueDecisionCommitted) {
                    harken::DecisionParticipantRef participant{};
                    participant.kind = harken::DecisionParticipantKind::QueueInstance;
                    participant.slot = row.queueInstance.slot;
                    participant.generation = row.queueInstance.generation;
                    harken::DecisionCommitPayload payload{};
                    payload.participants = &participant;
                    payload.participantCount = 1;
                    payload.pages = row.QueuePayload().queuePreparedPages;
                    payload.armGroup = row.QueueFiling().queueArmGroup;
                    if (!engine.decisions.Commit(row.QueueFiling().queueDecision, payload)) {
                        row.controlLifecycle = harken::PlayableControlLifecycle::FailingSourceActive;
                        row.controlReason = harken::PlayableControlReason::StartRefused;
                        row.phase = harken::EnginePlayableStartPhase::Cancelling;
                        return RowStep::Next;
                    }
                    row.QueueFiling().queueDecisionCommitted = true;
                    row.queueDeferredNeedsFullPreparation = false;
                }
            }
        }
    }
    if (!startedRootSound && row.HasFeatureArrays() && row.QueueFiling().queueDecisionCommitted &&
        row.QueueFiling().queueSuccessorProgramBank != nullptr &&
        row.QueueFiling().queueSuccessorProgramBank->continuationLane.Active() &&
        !row.QueueFiling().queueSuccessorProgramBank->continuationLane.Published() && !row.queueAbortRequested &&
        row.phase != harken::EnginePlayableStartPhase::Cancelling) {
        if (!row.QueueFiling().queueSuccessorProgramBank->continuationLane.Publish()) {
            row.controlLifecycle = harken::PlayableControlLifecycle::FailingSourceActive;
            row.controlReason = harken::PlayableControlReason::StartRefused;
            row.phase = harken::EnginePlayableStartPhase::Cancelling;
        }
    }
    if (!startedRootSound && row.queueContinuationPrepared && !row.queueAbortRequested &&
        row.phase != harken::EnginePlayableStartPhase::Cancelling) {
        harken::PlayableWorldViewV1 lookaheadWorld{};
        const harken::ContainerProgramViewV3* lookaheadProgram = nullptr;
        if (ResolveQueueProgram(engine, row, &lookaheadWorld, &lookaheadProgram) == QueueProgramResolveStatus::Ok)
            PrepareQueueLookahead(engine, row, lookaheadWorld, *lookaheadProgram);
    }
    return RowStep::Proceed;
}

RowStep PromoteCommittedQueueDecision(PlaybackVisit& visit) noexcept {
    auto& engine = visit.engine;
    auto& row = visit.row;
    auto& observedAudioSequence = visit.observedAudioSequence;
    auto& repeatedService = visit.repeatedService;
    auto& queueSettlementPasses = visit.queueSettlementPasses;
    auto& currentService = visit.currentService;
    auto& startedRootSound = visit.startedRootSound;
    auto& storageBases = visit.storageBases;

    if (!startedRootSound && row.HasFeatureArrays() && row.QueueFiling().queueDecisionCommitted &&
        row.queueContinuationPrepared && !row.queueAbortRequested &&
        row.phase != harken::EnginePlayableStartPhase::Cancelling) {
        harken::QueueInstanceSnapshot queue{};
        if (engine.queueInstances.Capture(row.queueInstance, &queue) &&
            queue.pendingActivation ==
                harken::ConditionalQueueActivation::Activated &&
            !row.queueArrivalDecision.Valid() &&
            row.QueuePayload().queueRetiringOccurrence.generation == 0) {
            if (row.QueueFiling().queueSuccessorProgramBank != nullptr && row.QueueFiling().queueSuccessorProgramBank->chain.recorded) {
                harken::DecisionCommittedSnapshot arrived{};
                if (row.QueueFiling().queueSuccessorProgramBank->chain.retiringPredecessor.generation != 0 ||
                    queue.pendingVersion != row.QueueFiling().queueConditional.version ||
                    !engine.decisions.CaptureCommitted(row.QueueFiling().queueDecision, &arrived) ||
                    arrived.audioState != harken::AudioGroupState::Admitted ||
                    arrived.consumedSlices != arrived.sliceCount || arrived.lastAudioSequence == 0 ||
                    arrived.lastAudioSequence > observedAudioSequence) return RowStep::Next;
            }
            const bool sameProgramKey = row.QueueFiling().queueSameProgramKey;
            std::uint64_t logicalArrivalSequence = 0;
            if (!sameProgramKey && row.QueueFiling().queueSuccessorHasZeroWorkCompletion &&
                row.QueueFiling().queueSuccessorScheduleLeafCount == 0 && !row.QueueFiling().queueSuccessorArm.Valid()) {
                harken::DecisionCommittedSnapshot arrived{};
                if (!engine.decisions.CaptureCommitted(row.QueueFiling().queueDecision, &arrived) ||
                    arrived.audioState != harken::AudioGroupState::Admitted ||
                    arrived.consumedSlices != arrived.sliceCount || arrived.lastAudioSequence == 0 ||
                    arrived.lastAudioSequence > observedAudioSequence ||
                    !engine.decisions.HasExclusiveParticipant(row.QueueFiling().queueDecision,
                        {harken::DecisionParticipantKind::QueueInstance,
                            row.queueInstance.slot, row.queueInstance.generation})) return RowStep::Next;
                logicalArrivalSequence = arrived.lastAudioSequence;
            }
            const bool composite =
                row.QueuePayload().queueCurrentCompositeOwner.Valid();
            const harken::CompletionOwnerRef owner = composite
                ? harken::CompletionOwnerRef::Composite(
                      row.QueuePayload().queueCurrentCompositeOwner, 1)
                : row.QueuePayload().queueCurrentCompletion.owner;
            bool ownerReleased = false;
            const bool logicalOnlyCurrent =
                QueueCurrentCompletionIsLogical(row);
            const bool retiredSignalCurrent =
                !harken::IsBoundKnownCompletionPredicate(
                    row.QueuePayload().queueCurrentCompletion) &&
                owner.kind == harken::CompletionOwnerKind::None;
            if (sameProgramKey || logicalOnlyCurrent ||
                retiredSignalCurrent) {
                ownerReleased = true;
            } else if (composite) {
                const std::size_t memberBase =
                    row.QueuePayload().queueCurrentScheduleBase;
                const std::size_t endpointBase = storageBases.endpoint;
                const std::size_t pairedBase = storageBases.paired;
                if (!row.queueCompositeMirrorsCleared) {
                    bool mirrorsCleared =
                        memberBase + row.QueuePayload().queueCurrentScheduleLeafCount <=
                            engine.PlayableMemberCount() &&
                        endpointBase + row.QueuePayload().queueCurrentScheduleLeafCount <=
                            engine.PlayableEndpointCount() &&
                        pairedBase + row.QueuePayload().queueCurrentScheduleLeafCount <=
                            engine.PlayablePairedCount();
                    for (std::uint32_t index = 0;
                         index < row.QueuePayload().queueCurrentScheduleLeafCount &&
                         mirrorsCleared; ++index) {
                        std::size_t memberSlot = memberBase + index;
                        if (row.parentService.Valid() &&
                            !engine.ResolvePlayableMemberSlot(memberBase + index, &memberSlot)) {
                            mirrorsCleared = false;
                            break;
                        }
                        const std::size_t endpointSlot =
                            endpointBase + index;
                        const std::size_t pairedSlot = pairedBase + index;
                        const auto& completion = engine.ReadPlayableMember(memberSlot).nativeCompletion;
                        const harken::VoiceLedger::RenderOwner renderOwner =
                            engine.ledger.OwnerForRender(
                                engine.ReadPlayableMember(
                                    memberSlot).render);
                        mirrorsCleared =
                            !renderOwner.live ||
                            engine.ledger.ClearCompletionMutationExact(
                                renderOwner.ledgerSlot,
                                {engine.ReadPlayableMember(memberSlot).occurrence,
                                 completion.owner});
                    }
                    if (!mirrorsCleared) {
                        row.controlLifecycle = harken::
                            PlayableControlLifecycle::FailingSourceActive;
                row.controlReason = harken::
                            PlayableControlReason::StartRefused;
                        row.phase = harken::
                            EnginePlayableStartPhase::Cancelling;
                        return RowStep::Next;
                    }
                    row.queueCompositeMirrorsCleared = true;
                }
                ownerReleased =
                    engine.compositeCompletionOwners.Release(
                        row.QueuePayload().queueCurrentCompositeOwner,
                        engine.timelineOccurrences,
                        observedAudioSequence);
                if (!ownerReleased) return RowStep::Next;
                for (std::uint32_t index = 0;
                     index < row.QueuePayload().queueCurrentScheduleLeafCount; ++index) {
                    auto& member = engine.MutableLogicalPlayableMember(memberBase + index);
                    auto& occurrence = member.occurrence;
                    (void)TryReleaseOccurrenceAfterFence(
                        engine, occurrence, observedAudioSequence);
                    if (occurrence.generation == 0) {
                        member.nativeCompletion = {};
                    }
                }
            } else {
                const harken::VoiceLedger::RenderOwner renderOwner =
                    engine.ledger.OwnerForRender(row.renderHandle);
                ownerReleased =
                    (!renderOwner.live ||
                     engine.ledger.ClearCompletionMutationExact(
                         renderOwner.ledgerSlot,
                         {row.QueuePayload().queueCurrentOccurrence, owner})) &&
                    engine.timelineOccurrences.ClearCompletionOwnerExact(
                        row.QueuePayload().queueCurrentOccurrence, owner);
            }
            const bool settled = ownerReleased && engine.queueInstances.SettleActivated(
                row.queueInstance, row.QueueFiling().queueConditional, observedAudioSequence);
            if (!settled) {
                row.controlLifecycle = harken::PlayableControlLifecycle::
                    FailingSourceActive;
                row.controlReason =
                    harken::PlayableControlReason::StartRefused;
                row.phase =
                    harken::EnginePlayableStartPhase::Cancelling;
                return RowStep::Next;
            }
            if (!ActivateVariableControlNestedQueueSuccessor(
                    engine, row)) {
                row.controlLifecycle = harken::PlayableControlLifecycle::
                    FailingSourceActive;
                row.controlReason =
                    harken::PlayableControlReason::StartRefused;
                row.phase = harken::EnginePlayableStartPhase::Cancelling;
                return RowStep::Next;
            }
            if (!sameProgramKey) {
                if (row.QueueFiling().queueSuccessorScheduleLeafCount > 1) {
                    for (std::uint32_t index = 0; index < row.QueueFiling().queueSuccessorScheduleLeafCount; ++index) {
                        auto* member = engine.FindQueueProgramMember(row.QueueFiling().queueSuccessorProgramBank,
                            row.QueueFiling().queueSuccessorPrograms.first + index);
                        if (member == nullptr) {
                            engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
                            break;
                        }
#if HARKEN_ENGINE_DEV
                        auto& selection = member->monitorSelection;
                        PublishMonitorSelection(engine, selection, member->arm,
                            member->render, selection.observation.Cause());
#endif
                    }
                } else {
#if HARKEN_ENGINE_DEV
                    PublishMonitorSelection(engine, row.QueueFiling().queueMonitorSelection, row.QueueFiling().queueSuccessorArm,
                        row.QueuePayload().queueSuccessorRenderHandle, row.QueueFiling().queueMonitorSelection.observation.Cause());
#endif
                }
            }
            if (!sameProgramKey) {
            if (engine.timelineOccurrences.StageOf(
                    row.QueuePayload().queueCurrentOccurrence) ==
                harken::OccurrenceStage::Preparing) {
                (void)engine.timelineOccurrences.Advance(
                    row.QueuePayload().queueCurrentOccurrence,
                    harken::OccurrenceStage::Active);
            }
            (void)engine.timelineOccurrences.Advance(
                row.QueuePayload().queueCurrentOccurrence,
                harken::OccurrenceStage::LogicalDone);
            (void)engine.timelineOccurrences.Advance(
                row.QueuePayload().queueCurrentOccurrence,
                harken::OccurrenceStage::AwaitingEventFence);
            if (!composite && row.QueueFiling().queueSuccessorProgramBank != nullptr &&
                row.QueueFiling().queueSuccessorProgramBank->chain.recorded) {
                // Completed receipts can advance several Sounds in one callback.
                // Each arriving bank retains its predecessor until the original fence passes.
                auto& arrival = row.QueueFiling().queueSuccessorProgramBank->chain;
                arrival.retiringPredecessor = row.QueuePayload().queueCurrentOccurrence;
                arrival.retiringPredecessorOwner = owner;
            } else {
                row.QueuePayload().queueRetiringOccurrence = row.QueuePayload().queueCurrentOccurrence;
                row.QueuePayload().queueRetiringOwner = composite ? harken::CompletionOwnerRef{} : owner;
            }
            }
            row.QueuePayload().queueCurrentOccurrence = sameProgramKey
                ? row.QueuePayload().queueCurrentOccurrence
                : row.QueueFiling().queueSuccessorOccurrence;
            row.QueueFiling().queueSuccessorOccurrence = {};
            const bool successorComposite =
                !sameProgramKey &&
                row.QueueFiling().queueSuccessorCompositeOwner.Valid();
            row.QueuePayload().queueCurrentCompletion = successorComposite
                ? harken::KnownCompletionPredicateV1{}
                : sameProgramKey
                      ? row.QueuePayload().queueCurrentCompletion
                      : row.QueueFiling().queueSuccessorCompletion;
            row.QueuePayload().queueCurrentCompositeOwner = sameProgramKey
                ? harken::CompositeCompletionOwnerToken{}
                : row.QueueFiling().queueSuccessorCompositeOwner;
            row.QueueFiling().queueSuccessorCompositeOwner = {};
            row.queueCompositeMirrorsCleared = false;
            row.QueuePayload().queueCurrentScheduleBase = 0;
            row.QueuePayload().queueCurrentScheduleLeafCount = 0;
            if (!row.parentService.Valid() && !sameProgramKey) {
                row.scheduleStorageBase = 0;
                row.scheduleLeafCount = 0;
            }
            const bool successorSignalOnlyNoOverlap = row.QueueFiling().queueSuccessorSignalOnlyNoOverlap;
            row.QueueFiling().queueSuccessorCompletion = {};
            row.QueueFiling().queueSuccessorSignalOnlyNoOverlap = false;
            row.QueuePayload().queueSuccessorOwner = {};
            if (!sameProgramKey) {
                row.terminalObserved = false;
                row.QueuePayload().queueCurrentProgramPlane =
                    row.QueueFiling().queueSuccessorProgramPlane;
            }
            if (!sameProgramKey &&
                (row.QueueFiling().queueSuccessorScheduleLeafCount > 1 ||
                 (row.parentService.Valid() && row.QueueFiling().queueSuccessorScheduleLeafCount != 0))) {
                const std::size_t currentMemberBase =
                    storageBases.member;
                const std::size_t currentEndpointBase =
                    storageBases.endpoint;
                const std::size_t currentPairedBase =
                    storageBases.paired;
                const std::size_t successorBase =
                    row.QueueFiling().queueSuccessorScheduleBase;
                const auto programs = row.QueueFiling().queueSuccessorPrograms.Resolve(row.QueueFiling().queueSuccessorProgramBank);
                const harken::ProgramView successorAggregateSchedule =
                    row.QueueFiling().queueSuccessorProgramPlane == 0
                        ? row.schedule
                        : row.QueueFiling().queueSuccessorSchedule;
                const auto* successorAggregate = successorAggregateSchedule.runtimeProgram.program;
                if (programs.size() != row.QueueFiling().queueSuccessorScheduleLeafCount ||
                    successorAggregate == nullptr || successorAggregateSchedule.events == nullptr ||
                    currentEndpointBase + programs.size() > engine.PlayableEndpointCount() ||
                    currentPairedBase + programs.size() > engine.PlayablePairedCount() ||
                    successorBase + programs.size() > engine.PlayableEndpointCount()) {
                    row.controlLifecycle = harken::
                        PlayableControlLifecycle::FailingSourceActive;
                    row.controlReason =
                        harken::PlayableControlReason::StartRefused;
                    row.phase =
                        harken::EnginePlayableStartPhase::Cancelling;
                    return RowStep::Next;
                }
                std::uint32_t eventOffset = 0;
                for (std::uint32_t index = 0;
                     index < row.QueueFiling().queueSuccessorScheduleLeafCount;
                     ++index) {
                    std::size_t currentMember = currentMemberBase + index;
                    if (row.parentService.Valid() &&
                        !engine.ResolvePlayableMemberSlot(currentMember, &currentMember)) {
                        engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
                        break;
                    }
                    const auto programIndex = row.QueueFiling().queueSuccessorPrograms.first + index;
                    if (!row.parentService.Valid()) {
                        if (!engine.BindPlayableMember(row, index,
                                row.QueueFiling().queueSuccessorProgramBank->members[programIndex])) {
                            engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
                            break;
                        }
                        eventOffset += static_cast<std::uint32_t>(programs[index].eventCount);
                        continue;
                    }
                    auto* retained = engine.FindQueueProgramMember(row.QueueFiling().queueSuccessorProgramBank, programIndex);
                    if (retained == nullptr || !retained->primaryOwned ||
                        engine.FindPlayableMember(currentMember) != retained) {
                        engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
                        break;
                    }
                    eventOffset += static_cast<std::uint32_t>(programs[index].eventCount);
                }
                if (eventOffset != successorAggregate->payloadCount ||
                    eventOffset != successorAggregateSchedule.eventCount) {
                    row.controlLifecycle = harken::
                        PlayableControlLifecycle::FailingSourceActive;
                row.controlReason =
                        harken::PlayableControlReason::StartRefused;
                    row.phase =
                        harken::EnginePlayableStartPhase::Cancelling;
                    return RowStep::Next;
                }
                row.QueuePayload().queueCurrentScheduleBase =
                    static_cast<std::uint32_t>(currentMemberBase);
                row.QueuePayload().queueCurrentScheduleLeafCount =
                    row.QueueFiling().queueSuccessorScheduleLeafCount;
                row.scheduleStorageBase =
                    static_cast<std::uint32_t>(currentMemberBase);
                row.scheduleLeafCount =
                    row.QueueFiling().queueSuccessorScheduleLeafCount;
                row.QueuePayload().queueArrivalScheduleBase =
                    static_cast<std::uint32_t>(currentMemberBase);
                row.QueuePayload().queueArrivalScheduleLeafCount =
                    row.QueueFiling().queueSuccessorScheduleLeafCount;
                row.runtimeProgram = *successorAggregate;
                row.schedule = successorAggregateSchedule;
                row.schedule.armToken = {};
                std::size_t firstMember = currentMemberBase;
                if (row.parentService.Valid() &&
                    !engine.ResolvePlayableMemberSlot(firstMember, &firstMember)) {
                    engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
                    return RowStep::Next;
                }
                row.arm =
                    engine.ReadPlayableMember(firstMember).arm;
                row.renderHandle =
                    engine.ReadPlayableMember(
                        firstMember).render;
                row.capturedVoice = {};
                row.usesCapturedVoice = false;
                row.leaf =
                    engine.ReadPlayableMember(firstMember).leaf;
                row.startFrame = engine.ReadPlayableMember(firstMember).startFrame;
                row.activeLeafInstance = engine.ReadPlayableMember(firstMember).completion.leafInstance;
            } else if (!sameProgramKey &&
                       row.QueueFiling().queueSuccessorArm.Valid()) {
                const auto* successor = ResolveQueueSuccessorProgram(row.QueueFiling(), 0);
                if (successor == nullptr) {
                    engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
                    return RowStep::Next;
                }
                const auto memberIndex = row.QueueFiling().queueSuccessorPrograms.first;
                auto* retained = engine.FindQueueProgramMember(row.QueueFiling().queueSuccessorProgramBank, memberIndex);
                // A parented Queue's initial bank may not have a primary
                // member binding. Rebind its native references on promotion;
                // standalone Queue programs keep their original bank contract.
                const bool rebound = retained != nullptr && (row.parentService.Valid()
                    ? retained->primaryOwned
                        ? engine.FindLogicalPlayableMember(storageBases.member) == retained
                        : BindSinglePlayableProgram(engine, row,
                            *row.QueueFiling().queueSuccessorProgramBank, memberIndex)
                    : engine.BindPlayableMember(row, 0,
                        row.QueueFiling().queueSuccessorProgramBank->members[memberIndex]));
                if (!rebound) {
                    engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
                    return RowStep::Next;
                }
                row.capturedVoice = {};
                row.usesCapturedVoice = false;
                row.arm = row.QueueFiling().queueSuccessorArm;
                row.renderHandle = row.QueuePayload().queueSuccessorRenderHandle;
                row.leaf = row.QueueSuccessorLeaf();
                row.schedule = *successor;
                row.runtimeProgram = *successor->runtimeProgram.program;
                row.startFrame = successor->entryAnchorFrame;
                row.activeLeafInstance = retained->completion.leafInstance;
            } else if (!sameProgramKey) {
                row.arm = {};
                row.renderHandle = 0;
                row.capturedVoice = {};
                row.usesCapturedVoice = false;
                row.leaf = {};
                row.startFrame = row.QueueFiling().queueSuccessorZeroWorkCompletionFrame;
                const auto* bank = row.QueueFiling().queueSuccessorProgramBank;
                if (bank != nullptr && bank->logicalChild != 0)
                    row.activeLeafInstance = bank->logicalChild;
                else if (!row.parentService.Valid() || !row.QueueFiling().queueSuccessorHasZeroWorkCompletion)
                    row.activeLeafInstance = 0;
            }
            if (!sameProgramKey && !row.parentService.Valid()) {
                const auto retainedCount = row.QueueFiling().queueSuccessorScheduleLeafCount > 1u
                    ? row.QueueFiling().queueSuccessorScheduleLeafCount : row.QueueFiling().queueSuccessorArm.Valid() ? 1u : 0u;
                for (std::uint32_t index = retainedCount; index < row.members.size(); ++index) {
                    if (!engine.ReleasePlayableMember(row, index)) {
                        engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
                        break;
                    }
                }
            }
            if (!sameProgramKey) {
                row.QueuePayload().queueCurrentProgramBank = row.QueueFiling().queueSuccessorProgramBank;
                row.QueuePayload().queueCurrentPrograms = row.QueueFiling().queueSuccessorPrograms;
                row.QueueFiling().queueSuccessorProgramBank = nullptr;
                row.QueueFiling().queueSuccessorPrograms = {};
                row.QueuePayload().queueCurrentTailFrames =
                    row.QueuePayload().queueSuccessorTailFrames;
            }
            row.hasZeroWorkCompletion =
                !sameProgramKey &&
                row.QueueFiling().queueSuccessorHasZeroWorkCompletion;
            row.zeroWorkCompletionFrame = row.hasZeroWorkCompletion
                ? row.QueueFiling().queueSuccessorZeroWorkCompletionFrame
                : 0;
            if (logicalArrivalSequence != 0 &&
                row.controlLifecycle == harken::PlayableControlLifecycle::Preparing) {
                row.controlLifecycle = harken::PlayableControlLifecycle::Active;
                row.phase = harken::EnginePlayableStartPhase::Started;
                if (row.lastAppliedBlockSequence == 0)
                    row.lastAppliedBlockSequence = logicalArrivalSequence;
            }
            row.QueueFiling().queueSuccessorHasZeroWorkCompletion = false;
            row.QueueFiling().queueSuccessorZeroWorkCompletionFrame = 0;
            row.QueuePayload().queueSuccessorTailFrames = 0;
            if (successorComposite) {
                harken::CompositeCompletionOwnerInfo info{};
                if (!engine.compositeCompletionOwners.Capture(
                        row.QueuePayload().queueCurrentCompositeOwner, &info)) {
                    row.controlLifecycle = harken::
                        PlayableControlLifecycle::FailingSourceActive;
                row.controlReason = harken::
                        PlayableControlReason::StartRefused;
                    row.phase = harken::
                        EnginePlayableStartPhase::Cancelling;
                    return RowStep::Next;
                }
                row.QueuePayload().queueCompletionFrame =
                    info.absoluteLogicalCompleteFrame;
            } else if (harken::IsBoundKnownCompletionPredicate(
                           row.QueuePayload().queueCurrentCompletion)) {
                harken::TimelineArmObservation started{};
                (void)ObservePlayableSourceLifecycle(engine, row, &started);
                ReanchorQueueCurrentCompletionFromStart(row, started);
            } else if (row.hasZeroWorkCompletion) {
                row.QueuePayload().queueCompletionFrame = row.zeroWorkCompletionFrame;
            }
            if (row.hasZeroWorkCompletion) {
                row.QueuePayload().queueCompletionFrame = std::max(
                    row.QueuePayload().queueCompletionFrame,
                    row.zeroWorkCompletionFrame);
            }
            row.queueArrivalDecision = row.QueueFiling().queueDecision;
            row.QueuePayload().queueArrivalArmGroup = row.QueueFiling().queueArmGroup;
            row.QueuePayload().queueArrivalArm = sameProgramKey
                ? harken::TimelineArmToken{}
                : row.arm;
            row.QueuePayload().queueArrivalSourceArm = row.QueuePayload().queueSourceArm;
            row.QueuePayload().queueArrivalSourceControlArmCount =
                row.QueueFiling().queueSourceControlArmCount;
            row.QueuePayload().queueArrivalTransitionGroupArmCount =
                row.QueueFiling().queueTransitionGroupArmCount;
            row.QueuePayload().queueArrivalTransition = row.QueueFiling().queueTransition;
            row.QueuePayload().queueArrivalScheduleLeafCount = sameProgramKey
                ? 0u
                : row.QueueFiling().queueSuccessorScheduleLeafCount > 1
                      ? row.QueueFiling().queueSuccessorScheduleLeafCount
                      : row.QueueFiling().queueSuccessorArm.Valid() ? 1u : 0u;
            row.queueArrivalUsesSuccessorStorage = false;
            row.QueueFiling().queueDecision = row.queueSuccessorDecision;
            row.queueSuccessorDecision = {};
            row.QueuePayload().queueTicket = row.QueuePayload().queueSuccessorTicket;
            row.QueuePayload().queueSuccessorTicket = 0;
            row.QueueFiling().queueConditional = {};
            row.QueueFiling().queueArmGroup = {};
            row.QueuePayload().queuePreparedPages = {};
            row.QueuePayload().queueSourceArm = {};
            row.QueueFiling().queueSourceControlArmCount = 0;
            row.ClearQueueSourcePrograms();
            row.QueueFiling().queueTransitionGroupArmCount = 0;
            row.QueueFiling().queueTransitionGroupArms.Clear();
            row.QueueFiling().queueTransition = {};
            row.QueueFiling().queueTransitionEndFrame = 0;
            row.QueueFiling().queueSameProgramKey = false;
            row.QueueFiling().queueSuccessorArm = {};
            row.QueuePayload().queueSuccessorRenderHandle = 0;
            row.QueueFiling().queueSuccessorScheduleBase = 0;
            row.QueueFiling().queueSuccessorScheduleLeafCount = 0;
            row.QueueFiling().queueDecisionCommitted = false;
            row.queueContinuationPrepared = false;
            row.pendingFutureCount = 0;
            harken::ArmGroupSnapshot arrivalGroup{};
            if (!CaptureRetiringGroupTombstones(visit,
                    row.QueuePayload().queueArrivalArmGroup,
                    row.QueuePayload().queueArrivalTransitionGroupArmCount,
                    &arrivalGroup)) {
                row.controlLifecycle = harken::PlayableControlLifecycle::
                    FailingSourceActive;
                row.controlReason =
                    harken::PlayableControlReason::StartRefused;
                row.phase =
                    harken::EnginePlayableStartPhase::Cancelling;
                return RowStep::Next;
            }
            if (successorSignalOnlyNoOverlap) {
                row.QueuePayload().queueCompletionFrame = 0;
                row.queueSignalOnlyNoOverlap = true;
                row.queueDeferredNeedsFullPreparation = false;
            } else if (row.QueuePayload().queueCurrentProgramBank != nullptr &&
                       row.QueuePayload().queueCurrentProgramBank->chain.following != nullptr) {
                auto* following = row.QueuePayload().queueCurrentProgramBank->chain.following;
                row.QueuePayload().queueCurrentProgramBank->chain.following = nullptr;
                RestoreQueueChainFuture(engine, row, *following);
            } else if (row.QueueFiling().queueDecision.Valid()) {
                harken::PlayableWorldViewV1 queueWorld{};
                const harken::ContainerProgramViewV3* queueProgram =
                    nullptr;
                const QueueProgramResolveStatus resolved =
                    ResolveQueueProgram(engine, row, &queueWorld,
                                        &queueProgram);
                if (resolved != QueueProgramResolveStatus::Ok) {
                    (void)engine.queueInstances.
                        FailContainerBeforeConditional(
                            row.queueInstance,
                            resolved == QueueProgramResolveStatus::
                                            WorldReplaced
                                ? harken::QueueFailureReason::
                                      WorldReplaced
                                : harken::QueueFailureReason::
                                      TargetPreparationFailed,
                            row.QueuePayload().queueCompletionFrame);
                    row.controlLifecycle = harken::
                        PlayableControlLifecycle::FailingSourceActive;
                row.controlReason = harken::
                        PlayableControlReason::StartRefused;
                } else {
                    harken::TimelineArmObservation currentSource{};
                    const auto* currentChild = FindQueueChild(*queueProgram, row.QueueNextState().currentChildOrdinal);
                    const bool sourceCompleted = currentChild != nullptr &&
                        currentChild->playable.kind == harken::PlayableKindV1::Sound &&
                        row.QueuePayload().queueCurrentScheduleLeafCount <= 1u &&
                        ObservePlayableSourceLifecycle(engine, row, &currentSource) &&
                        currentSource.logicalCompletionSequence != 0 &&
                        !SharedScheduleSourceCompletionPending(engine, row, currentSource.logicalCompletionSequence);
                    if (sourceCompleted) row.queueDeferredNeedsFullPreparation = true;
                    const QueueContinuationPrepareStatus prepared = sourceCompleted
                        ? QueueContinuationPrepareStatus::Deferred
                        : PrepareQueueContinuation(engine, queueWorld, *queueProgram, row);
                    if (prepared ==
                        QueueContinuationPrepareStatus::Failed) {
                        (void)engine.queueInstances.
                            FailContainerBeforeConditional(
                                row.queueInstance,
                                harken::QueueFailureReason::
                                    TargetPreparationFailed,
                                row.QueuePayload().queueCompletionFrame);
                        row.controlLifecycle = harken::
                            PlayableControlLifecycle::
                                FailingSourceActive;
                row.controlReason = harken::
                            PlayableControlReason::StartRefused;
                    } else if (
                        prepared ==
                        QueueContinuationPrepareStatus::Deferred) {
                        row.queueSignalOnlyNoOverlap = true;
                    } else if (
                        prepared ==
                        QueueContinuationPrepareStatus::NaturalEnd) {
                        row.queueNaturalEnd = true;
                        row.queueNestedParentPending =
                            row.queueParentInstance.Valid();
                    }
                }
            } else {
                row.queueNaturalEnd = true;
            }
            // Current may report its natural completion before the final
            // same-program conditional is settled. Forward that exact
            // retained child receipt once the Queue knows it has ended.
            if (sameProgramKey && row.queueNaturalEnd && row.parentService.Valid()) {
                harken::ContainerPlaybackRow playback{};
                if (engine.containerPlayback.Capture(row.ownerInstance, &playback) &&
                    playback.activeChild == 0 && playback.lastConsumedChild != 0 &&
                    playback.lastConsumedOutcomeOrdinal != 0 &&
                    !CompleteVariableControlNestedQueueChild(engine, row,
                        playback.lastConsumedOutcomeOrdinal)) {
                    engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
                }
            }
            if (row.QueuePayload().queueCurrentProgramBank != nullptr && row.QueuePayload().queueCurrentProgramBank->chain.recorded &&
                ++queueSettlementPasses <= engine.queueProgramBanks.size()) {
                repeatedService = currentService;
                return RowStep::Next;
            }
        }
    }
    return RowStep::Proceed;
}

} // namespace harken_api
