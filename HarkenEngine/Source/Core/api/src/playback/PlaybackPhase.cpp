#include "PlaybackPhase.h"

#include <harken/Harken.h>
#if HARKEN_ENGINE_DEV
#include <harken/HarkenDevelopment.h>
#endif

#include "../CallbackByteSource.h"
#include "../Engine.h"
#include "../HarkenApiInternal.h"
#include "../PlayableRuntime.h"
#include "../action/ActionStop.h"
#include "../container/FrontierPath.h"
#include "../container/OrdinarySuccessor.h"
#include "../container/QueueContinuation.h"
#include "../container/QueuePlayback.h"
#include "../container/QueueSuccessorPlan.h"
#include "../container/RandomSequencePlayback.h"
#include "../container/TraversalPlan.h"
#include "../container/VariableControlInitial.h"
#include "../container/VariableControlPlayback.h"
#include "../playback/ChildHandoff.h"
#include "../schedule/MaterializedSchedule.h"
#include "../schedule/SchedulePublication.h"
#include "CompletionRecords.h"
#include "FrontierOwnership.h"
#include "PlaybackCancellation.h"
#include "PlaybackCompletion.h"
#include "PlaybackRetirement.h"
#include "PlaybackVisit.h"
#include "PreparationContracts.h"
#include "ServicePreparation.h"
#include "SharedStart.h"
#include "VoiceInstallPlan.h"

#include "harken/core/PlayablePropertyCut.h"
#include "harken/media/ExternalMediaRoot.h"

#include <algorithm>
#include <cstddef>

namespace harken_api {

// Simultaneous fixed starts can share a firing with other, independently
// timed starts. Each boundary owns a separate set of installed arms.
static void ServiceFixedSoundStart(PlaybackVisit& visit) noexcept {
    using namespace harken;
    auto& engine = visit.engine;
    auto& row = visit.row;
    const auto group = row.fixedSoundStart;
    const auto sequence = visit.observedAudioSequence;
    if (group->waitingSequence == sequence && group->failure == PlayableControlReason::None) {
        visit.blockPublication();
        return;
    }
    const auto frame = row.startFrame;
    const auto page = frame / visit.blockFrames;
    const auto reserve = std::max<std::uint64_t>(engine.timelinePool.PublishLeadQuanta(),
                                                   engine.controlUpdateQuanta + 1u);
    const bool writable = page > sequence && frame >= engine.timelinePool.PublishCutoffFrame();
    bool waiting = false;
    for (std::size_t i = 0; i < group->members.size() && group->failure == PlayableControlReason::None; ++i) {
        const auto* member = engine.ResolvePlayableService(group->members[i]);
        TimelineArmObservation arm{};
        if (!member || member->fixedSoundStart != group || member->startFrame != frame ||
            member->phase != EnginePlayableStartPhase::AwaitingArmAck || member->pendingCancellationIntent ||
            !Engine::SameOriginalSingleArm(member->arm, group->arms[i]) ||
            !engine.timelineArms.Observe(member->arm, &arm) ||
            (arm.state != ArmState::PendingApply && arm.state != ArmState::Armed)) {
            group->failure = PlayableControlReason::StartRefused;
            break;
        }
        waiting |= !IsTimelyTimelineArmAck(arm.state, arm.armedCompletionSequence, sequence, page);
        if (member->pendingFixedSoundPrebuffer) {
            EngineTimelineVoiceInstallIdentity installed{};
            const auto ready = engine.CaptureTimelineVoiceInstallIdentity(member->renderHandle, &installed) &&
                Engine::SameOriginalSingleArm(installed.startArm, member->arm) && installed.streamed
                ? engine.CapturedTimelineStreamStartStatus(installed) : VariableReadCutStatus::Failed;
            waiting |= ready == VariableReadCutStatus::Waiting;
            if (ready == VariableReadCutStatus::Failed) group->failure = PlayableControlReason::StartRefused;
        }
    }
    if (group->failure == PlayableControlReason::None) {
        if (!writable) {
            group->failure = PlayableControlReason::Deadline;
        } else if (!waiting) {
            const auto result = engine.timelineArms.PublishFixedBatch(group->arms.data(), group->arms.size(), frame);
            waiting = result == ArmPublishStatus::DeferredReservation;
            if (result == ArmPublishStatus::Invalid) group->failure = PlayableControlReason::StartRefused;
        }
        if (waiting && group->failure == PlayableControlReason::None) {
            if (page - sequence >= reserve) {
                group->waitingSequence = sequence;
                visit.blockPublication();
                return;
            }
            group->failure = PlayableControlReason::Deadline;
        }
    }
    for (const auto& reference : group->members) {
        auto* member = engine.ResolvePlayableService(reference);
        if (!member || member->fixedSoundStart != group ||
            member->phase != EnginePlayableStartPhase::AwaitingArmAck) continue;
        if (group->failure == PlayableControlReason::None) {
            member->phase = EnginePlayableStartPhase::Filed;
        } else {
            if (!AbortTimelineArm(engine, member->arm)) {
                visit.blockPublication();
                continue;
            }
            member->phase = EnginePlayableStartPhase::Cancelling;
            member->controlLifecycle = PlayableControlLifecycle::FailingSourceActive;
            member->controlReason = group->failure;
            member->pendingFutureCount = 0;
        }
        member->pendingFixedSoundPrebuffer = false;
        member->fixedSoundStart.reset();
    }
    if (group->failure == PlayableControlReason::None) visit.requirePublication(frame);
}

// A short first member may finish in the block that starts it. Prepare the
// next member while the original arm is pending, once its end fits the window.
static void PrepareKnownQueueBeforeStart(PlaybackVisit& visit, bool canRebase) noexcept {
    auto& row = visit.row;
    auto& engine = visit.engine;
    if (!row.queueDeferredNeedsFullPreparation || row.queueContinuationPrepared ||
        row.queueNaturalEnd || !row.queueSignalOnlyNoOverlap || !row.HasFeatureArrays() ||
        row.variableControlInstance.Valid() ||
        (row.controlLifecycle != harken::PlayableControlLifecycle::Preparing &&
         row.controlLifecycle != harken::PlayableControlLifecycle::Active)) return;
    auto& payload = row.QueuePayload();
    auto& completion = payload.queueCurrentCompletion;
    if (!harken::IsBoundKnownCompletionPredicate(completion) ||
        visit.observedAudioSequence > UINT64_MAX / visit.blockFrames) return;
    const auto now = visit.observedAudioSequence * visit.blockFrames;
    if (now > completion.absoluteLogicalStartFrame) {
        // Only an unpublished direct start can move the whole interval.
        if (!canRebase) return;
        const auto delay = now - completion.absoluteLogicalStartFrame;
        if (completion.absoluteLogicalCompleteFrame > UINT64_MAX - delay) return;
        completion.absoluteLogicalStartFrame = row.startFrame = now;
        completion.absoluteLogicalCompleteFrame += delay;
        payload.queueCompletionFrame = completion.absoluteLogicalCompleteFrame;
    }
    if (payload.queueCompletionFrame >= engine.timelinePool.WindowEndFrame()) return;
    harken::PlayableWorldViewV1 world{};
    const harken::ContainerProgramViewV3* program = nullptr;
    if (ResolveQueueProgram(engine, row, &world, &program) != QueueProgramResolveStatus::Ok ||
        !program || program->transitionProgramIndex != UINT32_MAX) return;
    const auto prepared = PrepareQueueContinuation(engine, world, *program, row);
    if (prepared == QueueContinuationPrepareStatus::Prepared || prepared == QueueContinuationPrepareStatus::NaturalEnd) {
        row.queueNaturalEnd = prepared == QueueContinuationPrepareStatus::NaturalEnd;
        row.queueSignalOnlyNoOverlap = false;
        row.queueDeferredNeedsFullPreparation = false;
    }
}

RowStep ServicePlaybackPhase(PlaybackVisit& visit) noexcept {
    auto& engine = visit.engine;
    auto& row = visit.row;
    auto& observedAudioSequence = visit.observedAudioSequence;
    auto& requiredPublicationFrame = visit.requiredPublicationFrame;
    auto& blockFrames = visit.blockFrames;
    auto& aggregateParent = visit.aggregateParent;
    auto& ownedScheduleChild = visit.ownedScheduleChild;

    switch (row.phase) {
        case harken::EnginePlayableStartPhase::Free:
        case harken::EnginePlayableStartPhase::PendingImmediateEntry:
            return RowStep::Next;
        case harken::EnginePlayableStartPhase::AwaitingArmAck: {
            if (row.fixedSoundStart) {
                ServiceFixedSoundStart(visit);
                return RowStep::Next;
            }
            harken::TimelineArmObservation arm{};
            if ((row.parentService.Valid() || row.queueMode) &&
                ObservePlayableSourceLifecycle(engine, row, &arm)) {
                if (arm.startedBlockSequence != 0 && arm.startedBlockSequence <= observedAudioSequence) {
                    row.phase = harken::EnginePlayableStartPhase::Filed;
                    return RowStep::Next;
                }
            }
            if (!engine.timelineArms.Observe(row.arm, &arm)) {
                row.controlLifecycle =
                    harken::PlayableControlLifecycle::FailingSourceActive;
                row.controlReason =
                    harken::PlayableControlReason::StartRefused;
                row.phase = harken::EnginePlayableStartPhase::Cancelling;
                row.terminalObserved = true;
                row.pendingFutureCount = 0;
                ReleaseAdmissionOccupancyAndRetire(
                    engine, row, observedAudioSequence);
                return RowStep::Next;
            }
            const bool directQueue = row.queueMode && !row.parentService.Valid() &&
                row.InvocationValid() && !row.Invocation().actionFiring;
            // An installed Direct arm still needs its timeline page filed.
            if (arm.finalSourcePublished &&
                ((!directQueue && row.queueMode && !row.variableControlInstance.Valid()) ||
                 (arm.startedBlockSequence != 0 && arm.startedBlockSequence <= observedAudioSequence))) {
                row.phase = harken::EnginePlayableStartPhase::Filed;
                return RowStep::Next;
            }
            // The original group owner alone acknowledges and publishes its arms.
            const bool nativeInitialGroup = IsNativeInitialQueueMember(engine, row, row.arm, arm);
            if ((row.parentService.Valid() || nativeInitialGroup) && arm.parentGroup.Valid()) {
                harken::DecisionCommittedSnapshot decision{};
                harken::ArmGroupMemberSnapshot member{};
                const bool groupPublished =
                    engine.decisions.CaptureCommitted(arm.parentGroup.decision, &decision) &&
                    engine.armGroups.CaptureMember(decision.armGroup, arm.memberIndex, &member) &&
                    member.token.slot == row.arm.slot &&
                    member.token.generation == row.arm.generation &&
                    member.token.renderSlot == row.arm.renderSlot &&
                    member.token.renderGeneration == row.arm.renderGeneration;
                if (groupPublished &&
                    (arm.state == harken::ArmState::Published ||
                     arm.state == harken::ArmState::AudioClaimed ||
                     arm.state == harken::ArmState::Started)) {
                    row.phase = harken::EnginePlayableStartPhase::Filed;
                } else if (arm.state == harken::ArmState::CancelRequested ||
                           arm.state == harken::ArmState::Tombstoned) {
                    row.phase = harken::EnginePlayableStartPhase::Cancelling;
                    row.pendingFutureCount = 0;
                } else {
                    if (!QueueSignalArmMayPublishPending(engine, row.arm, observedAudioSequence))
                        visit.blockPublication();
                }
                return RowStep::Next;
            }
            // Installation acknowledges the voice, not the first readable sample.
            // A fixed Sound must either start on its authored page or retire its arm.
            if (row.pendingFixedSoundPrebuffer && !arm.finalSourcePublished &&
                (arm.state == harken::ArmState::PendingApply || arm.state == harken::ArmState::Armed)) {
                harken::EngineTimelineVoiceInstallIdentity installed{};
                const auto media = engine.CaptureTimelineVoiceInstallIdentity(row.renderHandle, &installed) &&
                    harken::Engine::SameOriginalSingleArm(installed.startArm, row.arm) && installed.streamed
                    ? engine.CapturedTimelineStreamStartStatus(installed) : harken::VariableReadCutStatus::Failed;
                if (media != harken::VariableReadCutStatus::Applied) {
                    const bool waiting = media == harken::VariableReadCutStatus::Waiting;
                    const auto page = row.startFrame / blockFrames;
                    const auto reserve = std::max<std::uint64_t>(engine.timelinePool.PublishLeadQuanta(),
                                                                  engine.controlUpdateQuanta + 1u);
                    if ((waiting && page > observedAudioSequence && page - observedAudioSequence >= reserve &&
                         row.startFrame >= engine.timelinePool.PublishCutoffFrame()) ||
                        !AbortTimelineArm(engine, row.arm)) {
                        visit.blockPublication();
                        return RowStep::Next;
                    }
                    row.phase = harken::EnginePlayableStartPhase::Cancelling;
                    row.controlLifecycle = harken::PlayableControlLifecycle::FailingSourceActive;
                    row.controlReason = waiting ? harken::PlayableControlReason::Deadline
                                                : harken::PlayableControlReason::StartRefused;
                    row.pendingFutureCount = 0;
                    return RowStep::Next;
                }
                row.pendingFixedSoundPrebuffer = false;
            }
            if (directQueue && !arm.parentGroup.Valid() && !arm.startedBlockSequence)
                PrepareKnownQueueBeforeStart(visit, true);
            const std::uint64_t startQuantum = row.startFrame / blockFrames;
            const bool action = row.InvocationValid() && row.Invocation().actionFiring != 0;
            // An installed ordinary arm can still be far in the future. Keep
            // intervening pages writable for independent Actions. The planner
            // adds one block to the request, so ask for the containing page.
            if (action && IsOrdinaryContainerStart(row))
                visit.requireRollingPublication(startQuantum * blockFrames);
            else if (action && !arm.armedCompletionSequence)
                visit.requireRollingPublication(row.startFrame);
            else
                visit.requirePublication(row.startFrame);
            if (row.queueMode) visit.requireRollingPublication(row.HasFeatureArrays() ? row.QueuePayload().queueCompletionFrame : 0u);
            const auto* originalArm = engine.timelineArms.Resolve(row.arm);
            auto* sourceParent = engine.ResolvePlayableService(row.parentService);
            const bool ordinaryParent = sourceParent && IsOrdinaryContainerStart(*sourceParent);
            // A successor of a direct Sound loop also publishes on install.
            // Its first selection still waits for normal admission.
            const auto* directChild = (ordinaryParent || DefersOrdinarySelection(sourceParent))
                ? FindDirectScheduleAggregateChild(*sourceParent, row.ownerInstance, row.ownerEpoch) : nullptr;
            const bool ordinaryHandoff = directChild && (ordinaryParent || directChild->loopIteration != 0);
            // A nested Source may acknowledge through another service row.
            // Its original arm still proves publication before the cutoff.
            const bool publishedOnTime = arm.finalSourcePublished && arm.armedCompletionSequence != 0 &&
                arm.armedCompletionSequence <= std::min(observedAudioSequence, startQuantum);
            const bool nestedStart = ordinaryParent && publishedOnTime &&
                (observedAudioSequence <= startQuantum || arm.startedBlockSequence != 0);
            if (originalArm != nullptr && originalArm->finalSourcePublicationIssued &&
                !arm.parentGroup.Valid() && (ordinaryHandoff || HasMusicScheduleAncestor(engine, row) ||
                    nestedStart || directQueue)) {
                // The original Source command publishes this fixed arm during
                // installation, before the audio consumer reaches its page.
                row.phase = harken::EnginePlayableStartPhase::Filed;
                return RowStep::Next;
            }
            const bool deadlineReached = observedAudioSequence >= startQuantum;
            const bool timely = IsTimelyTimelineArmAck(
                arm.state, arm.armedCompletionSequence, observedAudioSequence, startQuantum) || publishedOnTime;
            const bool publicationFresh =
                row.startFrame >=
                    engine.timelinePool.PublishCutoffFrame() &&
                IsActionTimelineArmPublicationFresh(
                    row.Invocation().actionFiring, row.startFrame, blockFrames,
                    observedAudioSequence);
            if (timely && publicationFresh) {
                bool variableControlReady = true;
                if (row.variableControlInstance.Valid()) {
                    const bool discreteMember =
                        row.variableControlDiscreteMemberCount != 0;
                    const harken::ArmGroupToken groupToken =
                        discreteMember
                            ? row.variableControlDiscreteArmGroup
                            : row.variableControlContinuousArmGroup;
                    variableControlReady =
                        engine.armGroups.Acknowledge(
                            groupToken,
                            row.arm,
                            arm.armedCompletionSequence);
                    harken::ArmGroupSnapshot group{};
                    variableControlReady =
                        variableControlReady &&
                        engine.armGroups.Capture(
                            groupToken, &group) &&
                        group.state == harken::ArmGroupState::Ready;
                }
                if (variableControlReady &&
                    (arm.finalSourcePublished || engine.timelineArms.Publish(row.arm))) {
                    if (row.variableControlInstance.Valid()) {
                        const bool discreteMember =
                            row.variableControlDiscreteMemberCount != 0;
                        harken::DecisionParticipantRef participant{};
                        participant.kind =
                            harken::DecisionParticipantKind::Variable;
                        participant.slot =
                            row.variableControlInstance.slot;
                        participant.generation =
                            row.variableControlInstance.generation;
                        harken::DecisionCommitPayload payload{};
                        payload.participants = &participant;
                        payload.participantCount = 1;
                        payload.pages = discreteMember
                            ? row.variableControlDiscretePages
                            : row.variableControlContinuousPages;
                        payload.armGroup = discreteMember
                            ? row.variableControlDiscreteArmGroup
                            : row.variableControlContinuousArmGroup;
                        if (!engine.decisions.Commit(
                                discreteMember
                                    ? row.variableControlDiscreteDecision
                                    : row.variableControlContinuousDecision,
                                payload)) {
                            (void)AbortTimelineArm(engine, row.arm);
                            row.phase = harken::
                                EnginePlayableStartPhase::Cancelling;
                            row.controlLifecycle = harken::
                                PlayableControlLifecycle::
                                    FailingSourceActive;
                row.controlReason = harken::
                                PlayableControlReason::StartRefused;
                            row.pendingFutureCount = 0;
                            return RowStep::Next;
                        }
                        if (discreteMember) {
                            row.variableControlDiscreteDecisionCommitted =
                                true;
                        } else {
                            row.variableControlContinuousDecisionCommitted =
                                true;
                        }
                    }
                    row.phase = harken::EnginePlayableStartPhase::Filed;
                    // The parent may already have visited this entry before its
                    // source acknowledged. File it now, without waiting for another tick.
                    if (requiredPublicationFrame && ownedScheduleChild && IsOrdinaryContainerStart(row) &&
                        row.startFrame < HandoffPreparationLimit(engine, aggregateParent->startFrame))
                        *requiredPublicationFrame = std::max(*requiredPublicationFrame, row.startFrame);
                    PrepareKnownOrdinarySoundHandoff(engine, row);
                } else {
                    (void)AbortTimelineArm(engine, row.arm);
                    row.phase =
                        harken::EnginePlayableStartPhase::Cancelling;
                    row.controlLifecycle =
                        harken::PlayableControlLifecycle::FailingSourceActive;
                row.controlReason =
                        harken::PlayableControlReason::StartRefused;
                    row.pendingFutureCount = 0;
                }
                return RowStep::Next;
            } else if ((arm.state == harken::ArmState::PendingApply ||
                        arm.state == harken::ArmState::Armed || arm.finalSourcePublished) &&
                       (deadlineReached || !publicationFresh)) {
                if (row.queueMode) {
                    (void)FailQueueForInvalidation(
                        engine, row, row.startFrame,
                        harken::QueueFailureReason::Deadline,
                        harken::ConditionalQueueActivation::
                            InvalidatedDeadline,
                        harken::PlayableControlReason::Deadline);
                }
                (void)AbortTimelineArm(engine, row.arm);
                row.phase =
                    harken::EnginePlayableStartPhase::Cancelling;
                row.controlLifecycle =
                    harken::PlayableControlLifecycle::FailingSourceActive;
                row.controlReason =
                    harken::PlayableControlReason::Deadline;
                row.pendingFutureCount = 0;
                // Keep the arm identity until audio retires its gated voice.
                return RowStep::Next;
            } else if (arm.state == harken::ArmState::CancelRequested) {
                row.phase =
                    harken::EnginePlayableStartPhase::Cancelling;
                row.pendingFutureCount = 0;
                return RowStep::Next;
            } else {
                visit.blockPublication();
                return RowStep::Next;
            }
        }
        case harken::EnginePlayableStartPhase::Filed:
        case harken::EnginePlayableStartPhase::Started:
        case harken::EnginePlayableStartPhase::Cancelling: {
            harken::TimelineArmObservation arm{};
            if (!ObservePlayableSourceLifecycle(engine, row, &arm) &&
                !RestoreDeferredQueueSourceObservation(engine, row, &arm)) {
                const std::uint64_t currentFrame =
                    observedAudioSequence > UINT64_MAX / blockFrames
                        ? UINT64_MAX
                        : observedAudioSequence * blockFrames;
                if (row.hasZeroWorkCompletion &&
                    row.controlLifecycle ==
                        harken::PlayableControlLifecycle::Active &&
                    currentFrame < row.zeroWorkCompletionFrame) {
                    if (row.queueMode) {
                        row.pendingFutureCount = std::max<std::uint32_t>(
                            1u, row.pendingFutureCount);
                        return RowStep::Next;
                    }
                    row.startFrame = row.zeroWorkCompletionFrame;
                    row.zeroWorkMarker = true;
                    row.hasZeroWorkCompletion = false;
                    row.pendingFutureCount = 1;
                    return RowStep::Next;
                }
                if (row.queueMode && row.hasZeroWorkCompletion &&
                    row.controlLifecycle ==
                        harken::PlayableControlLifecycle::Active &&
                    !row.queueNaturalEnd &&
                    (row.queueContinuationPrepared ||
                     row.QueueFiling().queueDecision.Valid())) {
                    row.pendingFutureCount = std::max<std::uint32_t>(
                        1u, row.pendingFutureCount);
                    return RowStep::Next;
                }
                if (row.hasZeroWorkCompletion &&
                    row.controlLifecycle ==
                        harken::PlayableControlLifecycle::Active) {
                    row.startFrame = row.zeroWorkCompletionFrame;
                    row.zeroWorkMarker = true;
                    row.hasZeroWorkCompletion = false;
                    row.pendingFutureCount = 1;
                    return RowStep::Next;
                }
                if (row.controlLifecycle == harken::PlayableControlLifecycle::Active &&
                    IsOrdinaryContainerStart(row) && row.activeLeafInstance != 0) {
                    harken::OrdinaryContainerNavigation navigation{};
                    harken::ContainerPlaybackRow playback{};
                    if (CaptureOrdinaryContainerNavigation(engine.playableInstances, engine.containerPlayback, row, navigation) &&
                        engine.containerPlayback.Capture(navigation.nodes[navigation.count - 1u].instance, &playback) &&
                        playback.activeChild == 0 && playback.lastConsumedChild != 0 &&
                        playback.lastConsumedOutcomeOrdinal != 0 && ContinueContainerLoopIfNeeded(engine, row)) return RowStep::Next;
                }
                if (!row.terminalObserved) {
                    row.terminalObserved = true;
                    if (row.controlLifecycle ==
                        harken::PlayableControlLifecycle::Preparing) {
                        row.controlLifecycle =
                            harken::PlayableControlLifecycle::
                                FailingSourceActive;
                row.controlReason =
                            harken::PlayableControlReason::StartRefused;
                    }
                }
                if (!row.queueMode &&
                    row.controlReason ==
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
                const bool stopCancelling =
                    row.controlReason ==
                        harken::PlayableControlReason::StopRequested &&
                    (row.controlLifecycle ==
                         harken::PlayableControlLifecycle::Cancelling ||
                     row.controlLifecycle ==
                         harken::PlayableControlLifecycle::AudibleRetiring);
                const bool queueTerminal =
                    stopCancelling ||
                    row.controlReason ==
                        harken::PlayableControlReason::Natural ||
                    row.controlLifecycle ==
                        harken::PlayableControlLifecycle::LogicalComplete ||
                    row.controlLifecycle ==
                        harken::PlayableControlLifecycle::AudibleRetiring ||
                    row.controlLifecycle ==
                        harken::PlayableControlLifecycle::
                            FailingAudibleRetiring ||
                    row.controlLifecycle ==
                        harken::PlayableControlLifecycle::
                            FailingSourceActive;
                if (row.queueMode &&
                    (row.queueInstance.Valid() ||
                     row.queueArrivalDecision.Valid() ||
                     (row.HasFeatureArrays() && row.QueuePayload().queueRetiringOccurrence.generation != 0)) &&
                    !queueTerminal) {
                    row.childLiveCount = 0;
                    row.childAudibleRetiringCount = 0;
                    row.pendingFutureCount = 0;
                    return RowStep::Next;
                }
                ReleaseAdmissionOccupancyAndRetire(
                    engine, row, observedAudioSequence);
                return RowStep::Next;
            }
            const std::uint64_t currentFrame =
                observedAudioSequence > UINT64_MAX / blockFrames
                    ? UINT64_MAX
                    : observedAudioSequence * blockFrames;
            if (row.queueMode && row.phase == harken::EnginePlayableStartPhase::Filed &&
                !row.queueAbortRequested && !arm.startedBlockSequence && currentFrame <= row.startFrame &&
                arm.state != harken::ArmState::CancelRequested && arm.state != harken::ArmState::Tombstoned)
                PrepareKnownQueueBeforeStart(visit, false);
            if (SharedScheduleSourceCompletionPending(engine, row, arm.logicalCompletionSequence)) return RowStep::Next;
            const bool waitingForZeroWorkCompletion =
                row.hasZeroWorkCompletion &&
                (row.controlLifecycle ==
                     harken::PlayableControlLifecycle::Preparing ||
                 row.controlLifecycle ==
                     harken::PlayableControlLifecycle::Active) &&
                currentFrame < row.zeroWorkCompletionFrame;
            if (waitingForZeroWorkCompletion) {
                if (row.queueMode &&
                    row.queueDeferredNeedsFullPreparation &&
                    !row.queueContinuationPrepared) {
                    visit.requireRollingPublication(row.zeroWorkCompletionFrame);
                } else {
                    visit.requirePublication(row.zeroWorkCompletionFrame);
                }
                if (arm.state == harken::ArmState::Tombstoned) {
                    if (row.queueMode &&
                        row.queueDeferredNeedsFullPreparation &&
                        !row.queueNaturalEnd) {
                        row.queueSignalOnlyNoOverlap = true;
                        if (!row.QueueDeferredSource().member.service.Valid() &&
                            !row.QueueDeferredSource().service.Valid()) {
                            row.QueueDeferredSource() = {
                                row.parentService.Valid()
                                    ? engine.ReadPlayableMemberReference(
                                          row.scheduleStorageBase)
                                    : harken::EnginePlayableMemberReference{},
                                row.arm, arm,
                                row.parentService.Valid()
                                    ? harken::EnginePlayableServiceReference{}
                                    : PlayableServiceReference(row)};
                        }
                        if (engine.timelineOccurrences.StageOf(
                                row.QueuePayload().queueCurrentOccurrence) ==
                            harken::OccurrenceStage::Preparing) {
                            (void)engine.timelineOccurrences.Advance(
                                row.QueuePayload().queueCurrentOccurrence,
                                harken::OccurrenceStage::Active);
                        }
                        if (engine.timelineOccurrences.StageOf(
                                row.QueuePayload().queueCurrentOccurrence) ==
                            harken::OccurrenceStage::Active) {
                            (void)engine.timelineOccurrences.Advance(
                                row.QueuePayload().queueCurrentOccurrence,
                                harken::OccurrenceStage::LogicalDone);
                        }
                        if (engine.timelineOccurrences.StageOf(
                                row.QueuePayload().queueCurrentOccurrence) ==
                            harken::OccurrenceStage::LogicalDone) {
                            (void)engine.timelineOccurrences.Advance(
                                row.QueuePayload().queueCurrentOccurrence,
                                harken::OccurrenceStage::AwaitingEventFence);
                        }
                        if (row.QueuePayload().queueCompletionFrame <
                            engine.timelinePool.WindowEndFrame()) {
                            harken::PlayableWorldViewV1 queueWorld{};
                            const harken::ContainerProgramViewV3*
                                queueProgram = nullptr;
                            const auto resolved = ResolveQueueProgram(
                                engine, row, &queueWorld, &queueProgram);
                            const harken::RetiredQueueSourceProof retired{
                                row.arm, row.renderHandle,
                                arm.logicalCompletionSequence,
                                arm.tombstoneAudioSequence};
                            const auto status =
                                resolved == QueueProgramResolveStatus::Ok &&
                                        queueProgram != nullptr
                                    ? PrepareQueueContinuation(
                                          engine, queueWorld,
                                          *queueProgram, row, retired)
                                    : QueueContinuationPrepareStatus::Failed;
                            if (status ==
                                QueueContinuationPrepareStatus::Prepared) {
                                row.QueueDeferredSource() = {};
                                row.queueSignalOnlyNoOverlap = false;
                                return RowStep::Next;
                            }
                            if (status == QueueContinuationPrepareStatus::
                                              NaturalEnd) {
                                row.QueueDeferredSource() = {};
                                row.queueNaturalEnd = true;
                                row.queueNestedParentPending =
                                    row.queueParentInstance.Valid();
                                row.queueSignalOnlyNoOverlap = false;
                                row.queueDeferredNeedsFullPreparation =
                                    false;
                                return RowStep::Next;
                            }
                            if (status ==
                                QueueContinuationPrepareStatus::Failed) {
                                row.controlLifecycle = harken::
                                    PlayableControlLifecycle::
                                        FailingSourceActive;
                row.controlReason = harken::
                                    PlayableControlReason::StartRefused;
                                row.phase = harken::
                                    EnginePlayableStartPhase::Cancelling;
                                return RowStep::Next;
                            }
                        }
                        row.pendingFutureCount = std::max<std::uint32_t>(
                            1u, row.pendingFutureCount);
                        return RowStep::Next;
                    }
                    row.startFrame = row.zeroWorkCompletionFrame;
                    row.zeroWorkMarker = true;
                    row.hasZeroWorkCompletion = false;
                    row.pendingFutureCount = 1;
                    return RowStep::Next;
                }
            }
            if (arm.startedBlockSequence != 0) {
                if (row.queueMode && row.queueDeferredNeedsFullPreparation &&
                    !row.queueContinuationPrepared) {
                    // SourceWait can move the actual onset after the initial binding.
                    // Reanchor before preparing the next conditional Queue entry.
                    ReanchorQueueCurrentCompletionFromStart(row, arm);
                }
                if (row.queueMode &&
                    row.HasFeatureArrays() && row.QueuePayload().queueCurrentOccurrence.generation != 0 &&
                    engine.timelineOccurrences.StageOf(
                        row.QueuePayload().queueCurrentOccurrence) ==
                        harken::OccurrenceStage::Preparing) {
                    (void)engine.timelineOccurrences.Advance(
                        row.QueuePayload().queueCurrentOccurrence,
                        harken::OccurrenceStage::Active);
                }
                if (row.lastAppliedBlockSequence == 0) {
                    row.lastAppliedBlockSequence = arm.startedBlockSequence;
                    ReanchorOrdinarySoundSuccessor(engine, row, arm);
                }
                if (!CommitPlayableSelections(engine, row, &arm)) {
                    return RowStep::Next;
                }
                if (row.phase != harken::EnginePlayableStartPhase::Cancelling)
                    row.phase = harken::EnginePlayableStartPhase::Started;
                if (row.controlLifecycle ==
                    harken::PlayableControlLifecycle::Preparing) {
                    row.controlLifecycle =
                        harken::PlayableControlLifecycle::Active;
                }
            }
            if (row.queueMode && !row.parentService.Valid() && !row.variableControlInstance.Valid() &&
                row.QueuePayload().queueCurrentProgramBank != nullptr && row.QueuePayload().queueCurrentProgramBank->chain.recorded) {
                // A completed chain may reach this first active Source in the same service pass.
                // Transfer its real arrival now so controls observe the settled prefix.
                (void)TransferActiveQueueArrival(engine, row);
            }
            if (row.queueMode && !row.variableControlInstance.Valid() &&
                row.queueDeferredNeedsFullPreparation &&
                !row.queueContinuationPrepared && !row.queueNaturalEnd &&
                row.phase == harken::EnginePlayableStartPhase::Started &&
                row.controlLifecycle == harken::PlayableControlLifecycle::Active &&
                arm.state == harken::ArmState::Started && arm.logicalCompletionSequence == 0 &&
                row.HasFeatureArrays() && harken::IsBoundKnownCompletionPredicate(row.QueuePayload().queueCurrentCompletion) &&
                row.QueuePayload().queueCompletionFrame < engine.timelinePool.WindowEndFrame()) {
                harken::PlayableWorldViewV1 queueWorld{};
                const harken::ContainerProgramViewV3* queueProgram = nullptr;
                if (ResolveQueueProgram(engine, row, &queueWorld, &queueProgram) ==
                        QueueProgramResolveStatus::Ok && queueProgram != nullptr) {
                    const auto prepared = PrepareQueueContinuation(engine, queueWorld, *queueProgram, row);
                    if (prepared == QueueContinuationPrepareStatus::Prepared) {
                        row.queueSignalOnlyNoOverlap = false;
                        return RowStep::Next;
                    }
                    if (prepared == QueueContinuationPrepareStatus::Failed) {
                        if (FailQueueForInvalidation(engine, row, row.QueuePayload().queueCompletionFrame,
                                harken::QueueFailureReason::TargetPreparationFailed,
                                harken::ConditionalQueueActivation::InvalidatedIdentity,
                                harken::PlayableControlReason::StartRefused))
                            row.phase = harken::EnginePlayableStartPhase::Cancelling;
                        return RowStep::Next;
                    }
                    if (prepared == QueueContinuationPrepareStatus::NaturalEnd) {
                        row.queueNaturalEnd = true;
                        row.queueSignalOnlyNoOverlap = false;
                        row.queueDeferredNeedsFullPreparation = false;
                    }
                }
            }
            if (arm.logicalCompletionSequence != 0 &&
                !waitingForZeroWorkCompletion) {
                if (row.queueMode && (row.variableControlInstance.Valid() || row.parentService.Valid()) &&
                    row.controlLifecycle ==
                        harken::PlayableControlLifecycle::Active &&
                    !CompleteVariableControlNestedQueueChild(
                        engine, row, arm.logicalCompletionSequence)) {
                    return RowStep::Next;
                }
                if (!row.queueMode &&
                    row.controlLifecycle ==
                        harken::PlayableControlLifecycle::Active &&
                    !ConsumeCurrentContainerChildCompletion(
                        engine, row, arm.logicalCompletionSequence)) {
                    return RowStep::Next;
                }
                if (row.controlLifecycle ==
                        harken::PlayableControlLifecycle::Active &&
                    ContinueContainerLoopIfNeeded(engine, row)) {
                    return RowStep::Next;
                }
                if (row.controlLifecycle ==
                        harken::PlayableControlLifecycle::Active &&
                    (!row.queueMode || (row.queueNaturalEnd &&
                                       !row.queueNestedParentPending))) {
                    (void)engine.playableInstances.AdvanceLifecycle(
                        row.rootInstance,
                        harken::PlayableLifecycle::LogicalComplete);
                    row.controlLifecycle =
                        harken::PlayableControlLifecycle::LogicalComplete;
                    if (row.controlReason ==
                        harken::PlayableControlReason::None) {
                        row.controlReason =
                            harken::PlayableControlReason::Natural;
                    }
                } else if (row.controlLifecycle ==
                               harken::PlayableControlLifecycle::
                                   LogicalComplete &&
                           (arm.state == harken::ArmState::Started ||
                            arm.state == harken::ArmState::Tombstoned)) {
                    (void)engine.playableInstances.AdvanceLifecycle(
                        row.rootInstance,
                        harken::PlayableLifecycle::AudibleRetiring);
                    row.controlLifecycle =
                        harken::PlayableControlLifecycle::AudibleRetiring;
                }
            }
            if (!waitingForZeroWorkCompletion && row.queueMode && row.queueSignalOnlyNoOverlap &&
                row.queueDeferredNeedsFullPreparation && arm.state == harken::ArmState::Started &&
                arm.logicalCompletionSequence && arm.logicalCompletionSequence <= observedAudioSequence) {
                harken::TimelineArmObservation released{};
                if (RestoreDeferredQueueSourceObservation(engine, row, &released) &&
                    released.logicalCompletionSequence == arm.logicalCompletionSequence)
                    arm = released;
            }
            if (arm.state == harken::ArmState::Tombstoned &&
                !waitingForZeroWorkCompletion) {
                if (row.controlLifecycle ==
                        harken::PlayableControlLifecycle::Active &&
                    ContinueContainerLoopIfNeeded(engine, row)) {
                    return RowStep::Next;
                }
                row.terminalObserved = true;
                if (!RecordQueueArrivalTombstone(visit, row.arm, arm)) {
                engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
                }
                if (row.queueNestedParentPending &&
                    row.controlLifecycle == harken::PlayableControlLifecycle::Active) {
                    row.queueFinalSourceTombstoned = true;
                    return RowStep::Next;
                }
                if (row.variableControlInstance.Valid()) {
                    const bool discreteMember =
                        row.variableControlDiscreteMemberCount != 0;
                    const bool sideCommitted = discreteMember
                        ? row.variableControlDiscreteDecisionCommitted
                        : row.variableControlContinuousDecisionCommitted;
                    bool& cleanupStarted = discreteMember
                        ? row.variableControlDiscreteCleanupStarted
                        : row.variableControlContinuousCleanupStarted;
                    const harken::ArmGroupToken group = discreteMember
                        ? row.variableControlDiscreteArmGroup
                        : row.variableControlContinuousArmGroup;
                    const harken::DecisionToken decision = discreteMember
                        ? row.variableControlDiscreteDecision
                        : row.variableControlContinuousDecision;
                    if (sideCommitted && !cleanupStarted) {
                    const bool began = engine.armGroups.BeginRetire(
                        group);
                    const bool tombstoned = began &&
                        engine.armGroups.Tombstone(
                            group, row.arm,
                            arm.tombstoneAudioSequence);
                    const bool retired = tombstoned &&
                        engine.decisions.Retire(
                            decision,
                            arm.tombstoneAudioSequence);
                    if (!retired) {
                    engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
                    } else {
                        cleanupStarted = true;
                    }
                    }
                }
                if (row.queueMode && row.queueSignalOnlyNoOverlap &&
                    !row.queueNaturalEnd &&
                    row.phase != harken::EnginePlayableStartPhase::Cancelling) {
                    if (row.HasFeatureArrays() && row.QueuePayload().queueCurrentOccurrence.generation != 0) {
                        if (engine.timelineOccurrences.StageOf(
                                row.QueuePayload().queueCurrentOccurrence) ==
                            harken::OccurrenceStage::Preparing) {
                            (void)engine.timelineOccurrences.Advance(
                                row.QueuePayload().queueCurrentOccurrence,
                                harken::OccurrenceStage::Active);
                        }
                        if (engine.timelineOccurrences.StageOf(
                                row.QueuePayload().queueCurrentOccurrence) ==
                            harken::OccurrenceStage::Active) {
                            (void)engine.timelineOccurrences.Advance(
                                row.QueuePayload().queueCurrentOccurrence,
                                harken::OccurrenceStage::LogicalDone);
                        }
                        if (engine.timelineOccurrences.StageOf(
                                row.QueuePayload().queueCurrentOccurrence) ==
                            harken::OccurrenceStage::LogicalDone) {
                            (void)engine.timelineOccurrences.Advance(
                                row.QueuePayload().queueCurrentOccurrence,
                                harken::OccurrenceStage::
                                    AwaitingEventFence);
                        }
                        row.QueuePayload().queueRetiringOccurrence =
                            row.QueuePayload().queueCurrentOccurrence;
                        row.QueuePayload().queueRetiringOwner = {};
                        row.QueuePayload().queueCurrentOccurrence = {};
                    }
                    const harken::TimelineArmToken completedArm = row.arm;
                    (void)engine.timelinePlanner.CompleteRollingAbort(
                        completedArm);
                    harken::PlayableWorldViewV1 queueWorld{};
                    const harken::ContainerProgramViewV3* queueProgram =
                        nullptr;
                    const QueueProgramResolveStatus resolved =
                        ResolveQueueProgram(engine, row, &queueWorld,
                                            &queueProgram);
                    if (resolved == QueueProgramResolveStatus::Ok) {
                        harken::EffectiveQueueState current{};
                        harken::EffectiveQueueState next{};
                        bool resetNext = false;
                        const bool peeked =
                            engine.queueInstances.ResolveNextSelection(
                                row.queueInstance, &current, &next,
                                &resetNext);
                        const harken::QueueSequenceStepStatus step =
                            !peeked
                                ? harken::QueueSequenceStepStatus::Invalid
                                : resetNext
                                      ? harken::QueueSequenceStepStatus::
                                            Successor
                                      : ResolveQueueStep(
                                            engine, *queueProgram,
                                            row.QueueRandomSeed(),
                                            current, &next);
                        if (step == harken::QueueSequenceStepStatus::
                                NaturalEnd) {
                            row.QueueDeferredSource() = {};
                            row.queueNaturalEnd = true;
                            row.queueNestedParentPending =
                                row.queueParentInstance.Valid();
                            row.queueSignalOnlyNoOverlap = false;
                            row.queueDeferredNeedsFullPreparation = false;
                            row.pendingFutureCount = 0;
                            (void)StageFinalQueueOccurrence(visit);
                            return RowStep::Next;
                        }
                        if (step == harken::QueueSequenceStepStatus::
                                Successor) {
                            const bool packQueue =
                                !row.queueWorldUsesCurrentAuthority &&
                                row.Invocation().packLease.leaseToken != 0;
                            const auto authority = packQueue
                                ? harken::PlayableExecutionAuthority::Pack(
                                      row.Invocation().packPlaybackView)
                                : row.queueWorldUsesCurrentAuthority
                                      ? harken::PlayableExecutionAuthority::
                                            Current(queueWorld)
                                      : harken::PlayableExecutionAuthority::
                                            Frozen(row.QueueWorld());
                            const harken::ContainerChildProgramViewV2*
                                successor = nullptr;
                            if (ResolveSharedContainerChild(
                                    authority, *queueProgram,
                                    next.currentChildOrdinal,
                                    &successor) &&
                                successor != nullptr &&
                                (successor->playable.kind ==
                                     harken::PlayableKindV1::Track ||
                                 successor->playable.kind ==
                                     harken::PlayableKindV1::Segment)) {
                                row.queueDeferredNeedsFullPreparation =
                                    true;
                            }
                        }
                        const std::uint64_t earliest =
                            QueueEarliestContinuationFrame(engine);
                        const std::uint64_t block =
                            engine.config.blockFrames == 0
                                ? 1u
                                : engine.config.blockFrames;
                        CatchUpTimelineWindow(
                            engine,
                            earliest > UINT64_MAX - block
                                ? UINT64_MAX
                                : earliest + block,
                            &row);
                        harken::RetiredQueueSourceProof retiredSource{};
                        retiredSource.sourceArm = completedArm;
                        retiredSource.sourceRenderHandle =
                            completedArm.Valid()
                                ? (static_cast<std::uint64_t>(
                                       completedArm.renderGeneration)
                                   << 32) |
                                      completedArm.renderSlot
                                : 0;
                        retiredSource.logicalCompletionSequence =
                            arm.logicalCompletionSequence;
                        retiredSource.tombstoneAudioSequence =
                            arm.tombstoneAudioSequence;
                        const auto* currentChild = FindQueueChild(*queueProgram, current.currentChildOrdinal);
                        const auto* nextChild = FindQueueChild(*queueProgram, next.currentChildOrdinal);
                        std::size_t sourceSlot = 0;
                        const bool hasKnownSource = IsCurrentQueueSound(row, queueWorld, *queueProgram, currentChild) &&
                            row.QueuePayload().queueCurrentScheduleLeafCount <= 1u &&
                            harken::IsBoundKnownCompletionPredicate(row.QueuePayload().queueCurrentCompletion) &&
                            engine.ResolvePlayableMemberSlot(row.scheduleStorageBase, &sourceSlot) &&
                            HasPlayableMemberSource(engine, sourceSlot) &&
                            engine.ReadPlayableMember(sourceSlot).render == row.renderHandle &&
                            harken::Engine::SameOriginalSingleArm(engine.ReadPlayableMember(sourceSlot).arm, row.arm);
                        if (hasKnownSource &&
                            !CaptureRetiredQueueSourceProof(engine, row, &retiredSource)) return RowStep::Next;
                        // Rebuild the writable suffix after a known Direct
                        // boundary, just as for a wrapped Sound. The signal
                        // path can publish only one successor at a time.
                        const bool resumeKnownSound = hasKnownSource && !IsStandaloneDirectQueue(row, *queueProgram) &&
                            !row.parentService.Valid() &&
                            !row.variableControlInstance.Valid() && nextChild != nullptr &&
                            nextChild->playable.kind == harken::PlayableKindV1::Sound;
                        const bool lateDirect = hasKnownSource &&
                            NeedsDirectQueueSignal(engine, row, queueWorld, *queueProgram, current, next, earliest);
                        const bool signalPath =
                            lateDirect || resumeKnownSound || !row.queueDeferredNeedsFullPreparation;
                        const auto resumeStatus =
                            !signalPath
                                ? PrepareQueueContinuation(
                                      engine, queueWorld, *queueProgram,
                                      row, retiredSource)
                                : StartSignalOnlyNoOverlapSuccessor(
                                      engine, queueWorld, *queueProgram,
                                      row);
                        if (resumeStatus == QueueContinuationPrepareStatus::Deferred &&
                            !row.QueueDeferredSource().member.service.Valid() && !row.QueueDeferredSource().service.Valid()) {
                            // Retain the original observation before the arm slot becomes reusable.
                            row.QueueDeferredSource() = {
                                row.parentService.Valid() ? engine.ReadPlayableMemberReference(row.scheduleStorageBase)
                                    : harken::EnginePlayableMemberReference{},
                                completedArm, arm, PlayableServiceReference(row)};
                            harken::TimelineArmObservation validated{};
                            if (!RestoreDeferredQueueSourceObservation(engine, row, &validated)) {
                                engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
                                return RowStep::Next;
                            }
                        } else if (resumeStatus != QueueContinuationPrepareStatus::Deferred) {
                            row.QueueDeferredSource() = {};
                        }
                        if (resumeStatus == QueueContinuationPrepareStatus::NaturalEnd) {
                            if (!ClearQueueCompletionOwner(engine, row.renderHandle,
                                    row.QueuePayload().queueCurrentCompletion)) {
                                engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
                                return RowStep::Next;
                            }
                            row.QueuePayload().queueCurrentCompletion = {};
                            row.queueNaturalEnd = true;
                            row.queueNestedParentPending = false;
                            row.queueSignalOnlyNoOverlap = false;
                            row.queueDeferredNeedsFullPreparation = false;
                            row.pendingFutureCount = 0;
                            (void)StageFinalQueueOccurrence(visit);
                            return RowStep::Next;
                        }
                        if (resumeStatus == QueueContinuationPrepareStatus::Deferred) return RowStep::Next;
                        bool resumed = resumeStatus == QueueContinuationPrepareStatus::Prepared;
                        if (resumed &&
                            !ActivateVariableControlNestedQueueSuccessor(
                                engine, row)) {
                            if (signalPath) {
                                BeginQueueSuccessorAbort(engine, row);
                            }
                            resumed = false;
                        }
                        if (resumed) {
                            if (!signalPath && !row.frontierChildService.Valid()) row.queueSignalOnlyNoOverlap = false;
                            if (lateDirect) PrepareKnownQueueBeforeStart(visit, true);
                            if (hasKnownSource && row.queueContinuationPrepared && IsStandaloneDirectQueue(row, *queueProgram))
                                PrepareQueueLookahead(engine, row, queueWorld, *queueProgram);
                            if (signalPath || row.frontierChildService.Valid()) visit.requirePublication(row.startFrame);
                            return RowStep::Next;
                        }
                    }
                    row.QueueDeferredSource() = {};
                    (void)engine.queueInstances.
                        FailContainerBeforeConditional(
                            row.queueInstance,
                            resolved == QueueProgramResolveStatus::
                                            WorldReplaced
                                ? harken::QueueFailureReason::
                                      WorldReplaced
                                : harken::QueueFailureReason::
                                      TargetPreparationFailed,
                            observedAudioSequence * blockFrames);
                    (void)engine.playableInstances.AdvanceLifecycle(
                        row.rootInstance,
                        harken::PlayableLifecycle::LogicalComplete);
                    (void)engine.playableInstances.AdvanceLifecycle(
                        row.rootInstance,
                        harken::PlayableLifecycle::AudibleRetiring);
                    row.controlLifecycle = harken::
                        PlayableControlLifecycle::
                            FailingAudibleRetiring;
                row.controlReason =
                        harken::PlayableControlReason::StartRefused;
                    row.queueSignalOnlyNoOverlap = false;
                    row.queueDeferredNeedsFullPreparation = false;
                    row.queueNaturalEnd = true;
                    row.queueFinalSourceTombstoned = true;
                    row.pendingFutureCount = 0;
                    return RowStep::Next;
                } else if (row.queueMode && row.queueNaturalEnd &&
                    !row.queueFinalSourceTombstoned) {
                    (void)StageFinalQueueOccurrence(visit);
                } else if (row.queueMode &&
                           !row.queueNaturalEnd &&
                           !row.QueueFiling().queueDecisionCommitted &&
                           !row.queueCleanupStarted) {
                    const harken::CompletionOwnerRef owner =
                        row.QueuePayload().queueCurrentCompletion.owner;
                    const harken::VoiceLedger::RenderOwner renderOwner =
                        engine.ledger.OwnerForRender(row.renderHandle);
                    if (renderOwner.live) {
                        (void)engine.ledger.ClearCompletionMutationExact(
                            renderOwner.ledgerSlot,
                            {row.QueuePayload().queueCurrentOccurrence, owner});
                    }
                    (void)engine.timelineOccurrences.
                        ClearCompletionOwnerExact(
                            row.QueuePayload().queueCurrentOccurrence, owner);
                    if (engine.timelineOccurrences.StageOf(
                            row.QueuePayload().queueCurrentOccurrence) ==
                        harken::OccurrenceStage::Preparing) {
                        (void)engine.timelineOccurrences.Advance(
                            row.QueuePayload().queueCurrentOccurrence,
                            harken::OccurrenceStage::Active);
                    }
                    if (engine.timelineOccurrences.StageOf(
                            row.QueuePayload().queueCurrentOccurrence) ==
                        harken::OccurrenceStage::Active) {
                        (void)engine.timelineOccurrences.Advance(
                            row.QueuePayload().queueCurrentOccurrence,
                            harken::OccurrenceStage::LogicalDone);
                    }
                    if (engine.timelineOccurrences.StageOf(
                            row.QueuePayload().queueCurrentOccurrence) ==
                        harken::OccurrenceStage::LogicalDone) {
                        (void)engine.timelineOccurrences.Advance(
                            row.QueuePayload().queueCurrentOccurrence,
                            harken::OccurrenceStage::
                                AwaitingEventFence);
                    }
                    row.QueuePayload().queueRetiringOccurrence =
                        row.QueuePayload().queueCurrentOccurrence;
                    row.QueuePayload().queueRetiringOwner = owner;
                    row.QueuePayload().queueCurrentOccurrence = {};
                    row.QueuePayload().queueCurrentCompletion = {};
                    if (row.queueResumePosition) {
                        harken::EffectiveQueueState effective{};
                        harken::QueueCheckpointImage checkpoint{};
                        if (!engine.queueInstances.ResolveEffective(
                                row.queueInstance, &effective)) {
                        engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
                        } else {
                            checkpoint.effective = effective;
                            checkpoint.randomSeed =
                                row.QueueRandomSeed();
                            checkpoint.randomSeedValid =
                                row.queueRandomSeedValid;
                            checkpoint.replayCurrent = true;
                            if (!engine.StoreOriginalQueueCheckpoint(
                                    row.queueInstance, row.QueueCheckpointKey(),
                                    checkpoint)) {
                            engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
                            }
                        }
                    }
                    (void)engine.decisions.Cancel(row.QueueFiling().queueDecision);
                    if (!row.QueueFiling().queueArmGroup.Valid()) {
                        if (TransferDecisionRetirement(engine, row.QueueFiling().queueDecision, true)) {
                            row.QueueFiling().queueDecision = {};
                        } else {
                        engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
                        }
                    }
                    row.queueFinalSourceTombstoned = true;
                }
                const bool enteredWithNaturalRetirement =
                    row.controlLifecycle ==
                    harken::PlayableControlLifecycle::AudibleRetiring;
                if (row.controlLifecycle ==
                    harken::PlayableControlLifecycle::FailingSourceActive) {
                    (void)engine.playableInstances.AdvanceLifecycle(
                        row.rootInstance,
                        harken::PlayableLifecycle::LogicalComplete);
                    (void)engine.playableInstances.AdvanceLifecycle(
                        row.rootInstance,
                        harken::PlayableLifecycle::AudibleRetiring);
                    row.controlLifecycle =
                        harken::PlayableControlLifecycle::
                            FailingAudibleRetiring;
                } else if (row.controlLifecycle ==
                               harken::PlayableControlLifecycle::Active &&
                           (!row.queueMode || row.queueNaturalEnd)) {
                    (void)engine.playableInstances.AdvanceLifecycle(
                        row.rootInstance,
                        harken::PlayableLifecycle::LogicalComplete);
                    row.controlLifecycle =
                        harken::PlayableControlLifecycle::LogicalComplete;
                    if (row.controlReason ==
                        harken::PlayableControlReason::None) {
                        row.controlReason =
                            harken::PlayableControlReason::Natural;
                    }
                }
                (void)engine.timelinePlanner.CompleteRollingAbort(row.arm);
                const bool stopTerminal =
                    row.controlReason ==
                        harken::PlayableControlReason::StopRequested ||
                    row.controlLifecycle ==
                        harken::PlayableControlLifecycle::Cancelling;
                const bool failureTerminal =
                    row.controlLifecycle ==
                        harken::PlayableControlLifecycle::FailingSourceActive ||
                    row.controlLifecycle == harken::
                        PlayableControlLifecycle::FailingAudibleRetiring;
                const bool naturalRetirementComplete =
                    enteredWithNaturalRetirement;
                if (stopTerminal || failureTerminal ||
                    naturalRetirementComplete) {
                    ReleaseAdmissionOccupancyAndRetire(
                        engine, row, observedAudioSequence);
                    return RowStep::Next;
                }
            }
            const bool audible = arm.state == harken::ArmState::Started;
            const bool logicallyComplete =
                arm.logicalCompletionSequence != 0;
            row.childLiveCount =
                audible && !logicallyComplete ? 1u : 0u;
            row.childAudibleRetiringCount =
                audible && logicallyComplete ? 1u : 0u;
            row.pendingFutureCount =
                waitingForZeroWorkCompletion
                    ? 1u
                    : row.controlLifecycle ==
                        harken::PlayableControlLifecycle::Preparing &&
                        arm.startedBlockSequence == 0 &&
                        arm.state != harken::ArmState::Tombstoned
                          ? 1u
                          : 0u;
            return RowStep::Next;
        }
    }
    return RowStep::Proceed;
}

} // namespace harken_api
