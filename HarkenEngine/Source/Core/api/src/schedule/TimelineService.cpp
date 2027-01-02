#include <harken/Harken.h>
#if HARKEN_ENGINE_DEV
#include <harken/HarkenDevelopment.h>
#endif

#include "../CallbackByteSource.h"
#include "../Engine.h"
#include "../HarkenApiInternal.h"
#include "../MonitorSeam.h"
#include "../PlayableRuntime.h"
#include "../TopologySlotPlan.h"
#include "../action/ActionAdmissionPlan.h"
#include "../action/ActionPublication.h"
#include "../action/ActionQueueReset.h"
#include "../action/ActionStop.h"
#include "../action/DeferredAction.h"
#include "../action/DeferredExecution.h"
#include "../action/PendingActions.h"
#include "../container/FrontierPath.h"
#include "../container/MusicPlanService.h"
#include "../container/QueuePlayback.h"
#include "../container/QueueResources.h"
#include "../playback/CompletionRecords.h"
#include "../playback/PlaybackCancellation.h"
#include "../playback/PlaybackRetirement.h"
#include "../playback/PreparationContracts.h"
#include "../playback/StartPublication.h"
#include "../playback/VoiceInstallPlan.h"
#include "SchedulePublication.h"
#include "TimelineWorker.h"

#include "harken/core/LogicAllocCheckpoint.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cstddef>
#include <memory>
#include <tuple>

using namespace harken_api;

namespace harken {

void TimelineServiceCoordinator::InvalidatePublication() noexcept {
    ++publicationRevision_;
    pass_ = {};
    if (engine_.callbackDispatchDepth != 0) needsService_ = true;
    if (auto* worker = detail::TimelineWorkerFor(engine_)) worker->InvalidateOffer();
}

void TimelineServiceCoordinator::ResetPublication() noexcept {
    InvalidatePublication();
    requestedThrough_ = 0;
    needsService_ = true;
    if (auto* worker = detail::TimelineWorkerFor(engine_)) worker->ResetPublication();
}

void TimelineServiceCoordinator::RequestPublication(std::uint64_t through) noexcept {
    requestedThrough_ = std::max(requestedThrough_, through);
}

void TimelineServiceCoordinator::PublishRequestedPages(std::uint64_t through) noexcept {
    RequestPublication(through);
    if (requestedThrough_ == 0 || needsService_) return;
    if (requestedThrough_ <= engine_.timelinePool.PublishCutoffFrame()) {
        requestedThrough_ = 0;
        return;
    }
    if (!pass_.epoch) {
        // A standalone variable flush has no playback pass to extend. It can
        // only proceed independently while there are no playback owners.
        if (engine_.playableInstances.LiveCount() || engine_.actionDeferredRecords.LiveCount() ||
            engine_.activeImmediateEntryAttemptCount || engine_.authoredStopRootPrefixCount ||
            engine_.timelineProgramSets[0] || engine_.timelineProgramSets[1] ||
            engine_.runtimeTransportResetActive || engine_.timelineStartScratch.retryCleanup.active) return;
        pass_ = {engine_.timelinePool.Epoch(), engine_.timelinePool.WindowStartFrame(),
                 engine_.mixer.BlocksRendered()};
    }
    PublishPrefix();
}

bool TimelineServiceCoordinator::PublicationCurrent() const noexcept {
    const auto& pool = engine_.timelinePool;
    return !needsService_ && pool.Valid() &&
        pass_.epoch == pool.Epoch() && pass_.window == pool.WindowStartFrame();
}

void TimelineServiceCoordinator::PublishOffer(std::uint64_t through) noexcept {
    if (!PublicationCurrent()) return;
    engine_.timelinePlanner.PublishThrough(through);
    if (engine_.timelinePool.PublishCutoffFrame() >= requestedThrough_) requestedThrough_ = 0;
}

void TimelineServiceCoordinator::PublishPrefix() noexcept {
    if (!PublicationCurrent()) return;
    const auto& pool = engine_.timelinePool;
    auto desired = pass_.desired;
    if (!engine_.runtimeRecreateRequired && requestedThrough_ > std::max(desired, pool.PublishCutoffFrame())) {
        const auto request = std::min(requestedThrough_, pool.WindowEndFrame());
        // The normal service pass already checks installation and group readiness.
        // Only the extra pages need the independent fixed-read guard.
        const auto extension = MusicPublicationCutoff(engine_, pass_.observed, request);
        desired = std::max(desired, engine_.variables.LimitPlaybackPublication(extension));
    }
    auto blocker = pass_.blocker;
    Engine::PlayableServiceWorkIdentity pendingAggregate{};
    RuntimeDueTime<RuntimeFrameClock> pendingPass{};
    if (engine_.scheduleAggregateDue.Peek(&pendingAggregate, &pendingPass))
        blocker = std::min(blocker, pendingPass.value);
    if (!engine_.runtimeTransportResetActive && engine_.timelinePlanner.HasDeferredMaintenance())
        blocker = std::min(blocker, engine_.timelinePlanner.DeferredBlockerBefore(desired));
    desired = LimitMusicStartPublication(engine_, desired);
    if (blocker != UINT64_MAX)
        desired = std::min(desired, blocker - blocker % pool.QuantumFrames());
    auto* worker = detail::TimelineWorkerFor(engine_);
    const auto block = pool.QuantumFrames();
    const auto frame = pass_.observed > UINT64_MAX / block ? UINT64_MAX : pass_.observed * block;
    PublishOffer(worker ? worker->Offer(desired, frame) : desired);
}

void TimelineServiceCoordinator::Service() {
    InvalidatePublication();
    needsService_ = true;
    const auto revision = publicationRevision_;
    // Background retries are independent of the API request that pumps them.
    harken::detail::LogicAllocCallScope backgroundAllocation;
    const auto exitObservation = engine_.mixer.BlocksRendered();
    auto* worker = harken::detail::TimelineWorkerFor(engine_);
    harken::detail::ActionTimelineWorker::ServiceScope serviceScope(worker);
    if (worker) worker->BeginPass(exitObservation);
    ObserveMusicAudio(engine_);
    ServiceDueMusicSourceExits(engine_, exitObservation);
    ObservePlayablePlayback(engine_, exitObservation);
    if (!ServiceRetainedImmediateRetryCleanup(engine_)) return;
    const std::uint64_t observedAudioSequence = engine_.mixer.BlocksRendered();
    const std::uint64_t blockFrames = engine_.config.blockFrames;
    const std::uint64_t observedAudioFrame =
        observedAudioSequence > UINT64_MAX / blockFrames
            ? UINT64_MAX
            : observedAudioSequence * blockFrames;
    engine_.serviceFrameClock =
        std::max(engine_.serviceFrameClock, observedAudioFrame);
    (void)DrainCancelledActionDeferredClaims(engine_);

    const std::uint64_t consumerFrontier =
        engine_.timelinePool.ConsumerFrontier().load(std::memory_order_acquire);
    std::uint32_t reclaimed = 0;
    while (engine_.timelinePool.WindowStartQuantum() < consumerFrontier &&
           reclaimed < engine_.timelinePool.PageCount()) {
        if (!engine_.timelinePlanner.ReclaimConsumedQuantum(observedAudioSequence)) {
            break;
        }
        ++reclaimed;
    }
    if (!engine_.timelinePool.Valid()) {
        engine_.RequireRecreation(engine_.timelinePool.TerminalGenerationExhausted()
            ? VN_RUNTIME_FAULT_GENERATION_EXHAUSTED : VN_RUNTIME_FAULT_INTERNAL_STATE);
        return;
    }

    const auto epoch = engine_.timelinePool.Epoch();
    const auto window = engine_.timelinePool.WindowStartFrame();
    std::uint64_t blockingFrame = UINT64_MAX;
    std::uint64_t requiredPublicationFrame = 0;
    if (engine_.authoredStopRootPrefixCount != 0)
        ServiceAuthoredStops(engine_, observedAudioSequence, &blockingFrame, &requiredPublicationFrame);
    if (engine_.decisions.ConstructedRowCount() != 0) ServiceDecisionRetirements(engine_, observedAudioSequence);
    ServiceQueueProgramBanks(engine_);
    engine_.ServiceRetiredMemberPrograms();
    engine_.ServiceOriginalPlayableLifetimes();
    engine_.ServicePendingVariableLeafSources();
    engine_.ServicePublishedPendingVariableGroups();
    ServiceCancelledFrontierAttempts(engine_);
    for (const auto& attempt : engine_.actionPlayStorage) {
        const auto& owner = attempt.ordinaryDeferredRollback;
        if (owner.active && !owner.rowReleased)
            blockingFrame = std::min(blockingFrame, owner.startFrame);
        const auto& container = attempt.deferredContainerOwner;
        if (container.active && !container.resourcesReleased)
            blockingFrame = std::min(blockingFrame,
                attempt.phase == harken::EngineFrontierAttemptPhase::PublishedStopping &&
                container.stoppingBlockerHeld
                    ? container.stoppingBlockerFrame : container.earliestFrame);
    }
    if (engine_.activeImmediateEntryAttemptCount != 0 || engine_.timelinePool.HasImmediateLaneGroups())
        ServiceImmediateLaneReceipts(engine_, observedAudioSequence);
    if (
#if defined(HARKEN_TEST_CORE_INJECTION)
        !engine_.deferPendingImmediateEntriesForTest &&
#endif
        engine_.playableServiceWork.Any(harken::RuntimeActivitySet::Ready))
        ServicePendingImmediateEntries(engine_, &requiredPublicationFrame, &blockingFrame);
    if (engine_.timelineStartScratch.retryCleanup.active) return;
    if (engine_.actionDeferredRecords.LiveCount() != 0) ServicePendingImmediateStopIntents(engine_);
    if (engine_.authoredStopRootPrefixCount != 0 || engine_.originalQueueReplacementBatch != nullptr ||
        engine_.originalQueueReplacementAbandonCount != 0 || engine_.originalQueueReplacementCount != 0)
        ServiceNativeQueueReplacements(engine_, observedAudioSequence);
    ServicePlayableStarts(engine_, observedAudioSequence, &blockingFrame,
                          &requiredPublicationFrame);
    const auto requestedStart = requiredPublicationFrame;
    if (engine_.actionDeferredRecords.LiveCount() &&
        engine_.controlUpdateQuanta > engine_.timelinePool.PublishLeadQuanta())
        requiredPublicationFrame = std::max(requiredPublicationFrame,
            RollingPlayablePublicationFrame(engine_, observedAudioSequence, UINT64_MAX));
    engine_.ServiceOriginalQueueSourcePreparations();
    engine_.ServiceOriginalSingleSourcePreparations();
    engine_.ServiceOriginalSingleCurrentEndings();
    harken::ReclaimRetiredSelectionMemory(engine_);
    if (ObserveActiveArrivalsBeforeArmReclaim(engine_))
        (void)engine_.timelineArms.ReclaimTombstoned(observedAudioSequence);
    const auto publicationCutoff = [&]() noexcept {
        std::uint64_t desiredCutoff =
            engine_.timelinePool.WindowStartFrame() +
            static_cast<std::uint64_t>(
                engine_.timelinePool.PublishLeadQuanta()) *
                engine_.timelinePool.QuantumFrames();
#if defined(_WIN32) && defined(HARKEN_WINDOWS_GAME_LOW_LATENCY)
        // A pending relative Sound has no fixed start until the audio thread
        // acknowledges its arm. Keep empty pages writable through that wait.
        if ((engine_.gameOutputStartup.Opening() || engine_.device.UsesGameOutput()) && requiredPublicationFrame == 0 &&
            blockingFrame == UINT64_MAX && !engine_.runtimeTransportResetActive &&
            engine_.timelinePool.LiveTransactionCount() == 0 &&
            engine_.timelineDeferred.Count() == 0 && engine_.timelineDeferred.PreparedCount() == 0 &&
            OnlyWaitingRelativeSounds(engine_)) {
            desiredCutoff = std::min(desiredCutoff, engine_.timelinePool.WindowStartFrame() + std::uint64_t{2} * engine_.timelinePool.QuantumFrames());
        }
#endif
        if (requiredPublicationFrame != 0) {
            const std::uint64_t quantumFrames =
                engine_.timelinePool.QuantumFrames();
            const std::uint64_t requiredCutoff =
                requiredPublicationFrame > UINT64_MAX - quantumFrames
                    ? UINT64_MAX
                    : requiredPublicationFrame + quantumFrames;
            desiredCutoff = std::max(desiredCutoff, requiredCutoff);
        }
        if (worker) desiredCutoff = worker->RequestedCutoff(desiredCutoff);
        const std::uint64_t windowEnd = engine_.timelinePool.WindowEndFrame();
        if (desiredCutoff > windowEnd) {
            desiredCutoff = windowEnd;
        }
        return MusicPublicationCutoff(engine_, observedAudioSequence, desiredCutoff);
    };
    const auto publish = [&](std::uint64_t desiredCutoff) {
        if (revision != publicationRevision_ || engine_.callbackDispatchDepth != 0) return;
        pass_ = {epoch, window, observedAudioSequence, blockingFrame, desiredCutoff};
        needsService_ = false;
        PublishPrefix();
#if defined(HARKEN_TEST_CORE_INJECTION)
        if (engine_.immediateEntryAfterPublishHookForTest != nullptr)
            engine_.immediateEntryAfterPublishHookForTest(
                engine_, engine_.immediateEntryAfterPublishContextForTest);
#endif
    };
    const std::uint64_t budgetQuantumStamp =
        engine_.timelinePool.WindowStartQuantum();
    if (budgetQuantumStamp_ != budgetQuantumStamp) {
        budgetQuantumStamp_ = budgetQuantumStamp;
        materializationsUsed_ = 0;
        budgetPacedForStamp_ = false;
    }
    if (fixedPlayQuotaQuantum_ != observedAudioSequence) {
        fixedPlayQuotaQuantum_ = observedAudioSequence;
        fixedPlayBeforeDeadlineUsed_ = false;
        expiredActionsUsed_ = 0;
    }

    // With no retained programs or deferred claims, the current owners already
    // supplied all blockers. Publish on the same clock as the general route.
    if (engine_.timelineProgramSets[0] == nullptr && engine_.timelineProgramSets[1] == nullptr &&
        !engine_.timelinePlanner.HasDeferredMaintenance() && engine_.actionDeferredRecords.LiveCount() == 0 &&
        !engine_.runtimeTransportResetActive
#if defined(HARKEN_TEST_CORE_INJECTION)
        && !engine_.forceRetainedPagePublicationPressureForTest
#endif
    ) {
        publish(std::min(engine_.timelinePool.WindowEndFrame(),
                         std::max(publicationCutoff(), observedAudioFrame)));
        return;
    }
    const harken::EngineTimelineProgramSet* currentSet = nullptr;
    for (const std::unique_ptr<harken::EngineTimelineProgramSet>& set :
         engine_.timelineProgramSets) {
        if (set == nullptr) {
            continue;
        }
        if (!engine_.timelinePrograms.IsCurrent(set->generation)) {
            for (harken::EngineTimelineOccurrence& occurrence :
                 set->occurrences) {
                if (engine_.runtimeTransportResetActive) {
                    if (occurrence.phase ==
                            harken::EngineTimelineOccurrencePhase::Unprepared) {
                        occurrence.phase =
                            harken::EngineTimelineOccurrencePhase::Terminal;
                        RetireTimelineOccurrence(engine_, occurrence);
                    } else if (occurrence.phase !=
                                   harken::EngineTimelineOccurrencePhase::
                                       Terminal &&
                               occurrence.phase !=
                                   harken::EngineTimelineOccurrencePhase::
                                       Stopping &&
                               occurrence.phase !=
                                   harken::EngineTimelineOccurrencePhase::
                                       Cancelling) {
                        harken::ArmState state = harken::ArmState::Free;
                        const bool started =
                            engine_.timelineArms.State(
                                occurrence.arm, &state) &&
                            state == harken::ArmState::Started;
                        if (started) {
                            (void)engine_.timelinePlanner.
                                AbortRollingOccurrence(occurrence.arm);
                            (void)TryQueueTimelineDeclickStop(
                                engine_, occurrence);
                        } else {
                            (void)engine_.timelinePlanner.
                                AbortRollingOccurrence(occurrence.arm);
                            (void)AbortTimelineArm(
                                engine_, occurrence.arm);
                            occurrence.phase = harken::
                                EngineTimelineOccurrencePhase::Cancelling;
                        }
                    }
                } else if (occurrence.phase ==
                        harken::EngineTimelineOccurrencePhase::AwaitingArmAck ||
                    occurrence.phase ==
                        harken::EngineTimelineOccurrencePhase::ReadyToFile ||
                    occurrence.phase == harken::EngineTimelineOccurrencePhase::
                                            AwaitingReserveRetry) {
                    (void)engine_.timelinePlanner.AbortRollingOccurrence(
                        occurrence.arm);
                    (void)AbortTimelineArm(engine_, occurrence.arm);
                    occurrence.phase =
                        harken::EngineTimelineOccurrencePhase::Cancelling;
                } else if (occurrence.phase ==
                           harken::EngineTimelineOccurrencePhase::Unprepared) {
                    occurrence.phase =
                        harken::EngineTimelineOccurrencePhase::Terminal;
                    RetireTimelineOccurrence(engine_, occurrence);
                }
            }
        }
        if (engine_.timelinePrograms.IsCurrent(set->generation)) {
            currentSet = set.get();
        }
        for (harken::EngineTimelineOccurrence& occurrence : set->occurrences) {
            const std::uint64_t startFrame = harken::AnchoredFrame(
                occurrence.schedule.entryAnchorFrame,
                occurrence.schedule.events[0].frameOffsetFromEntry);
            auto blockPublication = [&]() {
                blockingFrame = std::min(blockingFrame, startFrame);
            };
            switch (occurrence.phase) {
                case harken::EngineTimelineOccurrencePhase::Unprepared: {
                    const std::uint64_t prepareLimit =
                        observedAudioFrame >
                                UINT64_MAX -
                                    engine_.config.scheduleHorizonFrames
                            ? UINT64_MAX
                            : observedAudioFrame +
                                  engine_.config.scheduleHorizonFrames;
                    if (startFrame > prepareLimit) {
                        continue;
                    }
                    if (occurrence.arm.Valid()) {
                        occurrence.phase =
                            harken::EngineTimelineOccurrencePhase::Cancelling;
                        (void)AbortTimelineArm(engine_, occurrence.arm);
                        continue;
                    }
                    const TimelineVoiceInstallResult voice = [&] {
                        const auto preparedLedgerBacking = set->ledgerBacking.Use();
                        const auto preparedMonitorBacking = set->monitorBacking.Use();
                        return InstallTimelineVoiceStart(engine_, occurrence.voice.Input(),
                                                  set->generation, startFrame,
                                                  occurrence.ownerInstance, 0,
                                                  &occurrence.occurrenceToken,
                                                  harken::ValidPlayableProgramKey(
                                                      occurrence.completionProgram)
                                                      ? &occurrence.completionProgram
                                                      : nullptr);
                    }();
                    ++occurrence.prepareCount;
                    if (voice.status == VN_BACKPRESSURE) {
                        blockPublication();
                        continue;
                    }
                    if (voice.status != VN_OK) {
                        occurrence.phase =
                            harken::EngineTimelineOccurrencePhase::Terminal;
                        RetireTimelineOccurrence(engine_, occurrence);
                        continue;
                    }
                    occurrence.arm = voice.armToken;
                    occurrence.completionPredictability =
                        voice.completionPredictability;
                    occurrence.completionPredicate =
                        voice.completionPredicate;
                    occurrence.schedule.armToken = voice.armToken;
#if defined(HARKEN_TEST_CORE_INJECTION)
                    const AfterFreshPrepareHook afterFreshPrepare =
                        afterFreshPrepareHook_.load(std::memory_order_acquire);
                    if (afterFreshPrepare != nullptr) {
                        afterFreshPrepare(afterFreshPrepareHookContext_.load(
                            std::memory_order_acquire));
                    }
#endif
                    harken::ArmState state = harken::ArmState::Free;
                    std::uint64_t armedCompletionSequence = 0;
                    const bool armReadable = engine_.timelineArms.AckSnapshot(
                        occurrence.arm, &state, &armedCompletionSequence);
                    const std::uint64_t startQuantum = startFrame / blockFrames;
                    const bool deadlineReached =
                        observedAudioSequence >= startQuantum;
                    const bool timelyAck = IsTimelyTimelineArmAck(
                        state, armedCompletionSequence, observedAudioSequence,
                        startQuantum);
                    if (!armReadable) {
                        occurrence.phase =
                            harken::EngineTimelineOccurrencePhase::Terminal;
                        RetireTimelineOccurrence(engine_, occurrence);
                        continue;
                    }
                    if (timelyAck) {
                        occurrence.phase =
                            harken::EngineTimelineOccurrencePhase::ReadyToFile;
                    } else if (deadlineReached) {
                        (void)AbortTimelineArm(engine_, occurrence.arm);
                        occurrence.phase =
                            harken::EngineTimelineOccurrencePhase::Cancelling;
                        continue;
                    } else {
                        occurrence.phase = harken::
                            EngineTimelineOccurrencePhase::AwaitingArmAck;
                        blockPublication();
                        continue;
                    }
                    [[fallthrough]];
                }
                case harken::EngineTimelineOccurrencePhase::AwaitingArmAck: {
                    harken::ArmState state = harken::ArmState::Free;
                    std::uint64_t armedCompletionSequence = 0;
                    if (!engine_.timelineArms.AckSnapshot(
                            occurrence.arm, &state,
                            &armedCompletionSequence)) {
                        occurrence.phase =
                            harken::EngineTimelineOccurrencePhase::Terminal;
                        RetireTimelineOccurrence(engine_, occurrence);
                        continue;
                    }
                    const std::uint64_t startQuantum = startFrame / blockFrames;
                    const bool deadlineReached =
                        observedAudioSequence >= startQuantum;
                    const bool timelyAck = IsTimelyTimelineArmAck(
                        state, armedCompletionSequence, observedAudioSequence,
                        startQuantum);
                    if (timelyAck) {
                        occurrence.phase =
                            harken::EngineTimelineOccurrencePhase::ReadyToFile;
                    } else if ((state == harken::ArmState::PendingApply ||
                                state == harken::ArmState::Armed) &&
                               deadlineReached) {
                        (void)AbortTimelineArm(engine_, occurrence.arm);
                        occurrence.phase =
                            harken::EngineTimelineOccurrencePhase::Cancelling;
                        continue;
                    } else if (state == harken::ArmState::CancelRequested) {
                        occurrence.phase =
                            harken::EngineTimelineOccurrencePhase::Cancelling;
                        continue;
                    } else {
                        blockPublication();
                        continue;
                    }
                    [[fallthrough]];
                }
                case harken::EngineTimelineOccurrencePhase::ReadyToFile:
                case harken::EngineTimelineOccurrencePhase::AwaitingReserveRetry: {
                    if (occurrence.phase == harken::EngineTimelineOccurrencePhase::
                                                AwaitingReserveRetry &&
                        observedAudioSequence >=
                            startFrame / blockFrames) {
                        (void)engine_.timelinePlanner.AbortRollingOccurrence(
                            occurrence.arm);
                        (void)AbortTimelineArm(engine_, occurrence.arm);
                        occurrence.phase =
                            harken::EngineTimelineOccurrencePhase::Cancelling;
                        continue;
                    }
                    harken::PostInput input{};
                    input.currentFrame = observedAudioFrame;
                    input.transportEpoch = engine_.timelinePool.Epoch();
                    input.logicCommitSequence =
                        occurrence.schedule.events[0].logicCommitSequence;
                    harken::PostResult posted{};
#if defined(HARKEN_TEST_CORE_INJECTION)
                    if (occurrence.forceReserveRetryForTest) {
                        occurrence.forceReserveRetryForTest = false;
                        posted.status = harken::PostStatus::Refused;
                        posted.refusal = harken::ReserveRefusal::PoolFull;
                    } else
#endif
                    {
                        posted = engine_.timelinePlanner.PostPlay(occurrence.schedule, input);
                    }
                    const bool reserved =
                        posted.status == harken::PostStatus::Reserved ||
                        posted.status == harken::PostStatus::Rescheduled ||
                        posted.status == harken::PostStatus::Deferred;
                    if (reserved &&
                        engine_.timelineArms.Publish(occurrence.arm)) {
                        occurrence.phase =
                            harken::EngineTimelineOccurrencePhase::Filed;
                        continue;
                    }
                    if (posted.status == harken::PostStatus::Refused &&
                        harken::IsTransientReserveRefusal(posted.refusal) &&
                        observedAudioSequence < startFrame / blockFrames) {
                        occurrence.phase = harken::EngineTimelineOccurrencePhase::
                            AwaitingReserveRetry;
                        blockPublication();
                        continue;
                    }
                    (void)engine_.timelinePlanner.AbortRollingOccurrence(
                        occurrence.arm);
                    (void)AbortTimelineArm(engine_, occurrence.arm);
                    occurrence.phase =
                        harken::EngineTimelineOccurrencePhase::Cancelling;
                    continue;
                }
                case harken::EngineTimelineOccurrencePhase::Filed:
                case harken::EngineTimelineOccurrencePhase::Started: {
                    harken::ArmState state = harken::ArmState::Free;
                    if (!engine_.timelineArms.State(occurrence.arm, &state)) {
                        occurrence.phase =
                            harken::EngineTimelineOccurrencePhase::Terminal;
                        RetireTimelineOccurrence(engine_, occurrence);
                        continue;
                    }
                    if (state == harken::ArmState::Started) {
                        occurrence.phase =
                            harken::EngineTimelineOccurrencePhase::Started;
                        const bool ownerInvalid =
                            !engine_.playableInstances.ValidateStamp(
                                occurrence.ownerInstance,
                                occurrence.schedule
                                    .ownerInstanceScheduleEpoch);
                        if (ownerInvalid) {
                            (void)TryQueueTimelineDeclickStop(engine_, occurrence);
                        }
                    } else if (state == harken::ArmState::Tombstoned) {
                        occurrence.phase =
                            harken::EngineTimelineOccurrencePhase::Terminal;
                        RetireTimelineOccurrence(engine_, occurrence);
                    }
                    continue;
                }
                case harken::EngineTimelineOccurrencePhase::Stopping:
                case harken::EngineTimelineOccurrencePhase::Cancelling: {
                    harken::ArmState state = harken::ArmState::Free;
                    if (!engine_.timelineArms.State(occurrence.arm, &state) ||
                        state == harken::ArmState::Tombstoned) {
                        (void)engine_.timelinePlanner.CompleteRollingAbort(
                            occurrence.arm);
                        occurrence.phase =
                            harken::EngineTimelineOccurrencePhase::Terminal;
                        RetireTimelineOccurrence(engine_, occurrence);
                    }
                    continue;
                }
                case harken::EngineTimelineOccurrencePhase::Terminal:
                    continue;
            }
        }
    }

    const auto windowEnd = engine_.timelinePool.WindowEndFrame();
    auto desiredCutoff = publicationCutoff();
    const std::uint64_t deferredPublicationBlocker =
        engine_.runtimeTransportResetActive
            ? UINT64_MAX
            : engine_.timelinePlanner.DeferredBlockerBefore(desiredCutoff);
    const std::uint64_t materializationCutoff =
        deferredPublicationBlocker == UINT64_MAX
            ? desiredCutoff
            : std::min(
                  desiredCutoff,
                  deferredPublicationBlocker -
                      deferredPublicationBlocker %
                          engine_.timelinePool.QuantumFrames());
    desiredCutoff = std::min(windowEnd, std::max(desiredCutoff, observedAudioFrame));
    if (currentSet != nullptr) {
        for (const harken::EngineTimelineOccurrence& occurrence :
             currentSet->occurrences) {
            const harken::EngineTimelineOccurrencePhase phase =
                occurrence.phase;
            if (phase != harken::EngineTimelineOccurrencePhase::Unprepared &&
                phase != harken::EngineTimelineOccurrencePhase::AwaitingArmAck &&
                phase != harken::EngineTimelineOccurrencePhase::ReadyToFile &&
                phase != harken::EngineTimelineOccurrencePhase::
                             AwaitingReserveRetry) {
                continue;
            }
            const std::uint64_t startFrame = harken::AnchoredFrame(
                occurrence.schedule.entryAnchorFrame,
                occurrence.schedule.events[0].frameOffsetFromEntry);
            blockingFrame = std::min(blockingFrame, startFrame);
        }
    }
    const std::uint32_t ordinaryBudget =
#if defined(HARKEN_TEST_CORE_INJECTION)
        deferredMaterializationBudgetForTests_ != 0
            ? deferredMaterializationBudgetForTests_ :
#endif
        engine_.config.maxDeferredMaterializationsPerQuantum;
    const std::uint32_t materializationBudget =
        materializationsUsed_ >= ordinaryBudget
            ? 0
            : ordinaryBudget - materializationsUsed_;
    const auto recordPairFault = [&](
        const harken::DeferredIntentClaim* claim,
        const harken::ActionDeferredPairState* knownState) noexcept {
        harken::ActionDeferredPairState state{};
        if (knownState != nullptr) {
            state = *knownState;
        } else if (engine_.hasDeferredPairFault) {
            state = engine_.lastDeferredPairFault;
        } else if (claim != nullptr && claim->intent.payload <= UINT32_MAX) {
            (void)engine_.actionDeferredRecords.InspectPair(
                engine_.timelineDeferred, claim->token,
                {static_cast<std::uint32_t>(claim->intent.payload), 0},
                &state);
        }
        engine_.lastDeferredPairFault = state;
        engine_.lastDeferredPairFaultLeaseResult =
            state.targetPackLease.leaseToken == 0
                ? VN_OK
                : engine_.packComposition.ValidateLease(
                      state.targetPackLease);
        engine_.hasDeferredPairFault = true;
        engine_.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
    };
    const auto refreshOpeningPlays = [&] {
        // A pending open still needs one pass to install the voice and another
        // to observe its audio acknowledgement. Keep the publication lead, too.
        const auto interval = std::max<std::uint64_t>(1, engine_.controlUpdateQuanta);
        const std::uint64_t lead = engine_.timelinePool.PublishLeadQuanta();
        const auto required = std::max(lead, 2 * interval);
        const auto installation = std::max(lead, interval + 1);
        const bool canResume = worker && worker->CanResumePreparation();
        return engine_.actionDeferredRecords.RefreshOpeningPlays(
            engine_.timelineDeferred, engine_.mixer.BlocksRendered(), engine_.config.blockFrames,
            required, installation, requestedStart, worker, [](const void* context, ActionDeferredRecordToken token) {
                auto* owner = static_cast<const detail::ActionTimelineWorker*>(context);
                if (!owner) return false;
                if (owner->OpenCompleted(token)) return true;
                // Subscribe only for a pending read. Check again to close the
                // gap between the first observation and the subscription.
                auto* active = detail::ActionTimelineWorker::CurrentService();
                if (active != owner || !active->CanResumePreparation()) return false;
                active->WatchPreparation();
                return active->OpenCompleted(token);
            }, canResume);
    };
    if (!engine_.runtimeTransportResetActive && engine_.actionDeferredRecords.LiveCount() != 0) {
        refreshOpeningPlays();
        // The publication window can be pinned by the very action that needs
        // retrying. Pace expiry by rendered blocks, independently of that window.
        constexpr std::uint32_t expiredBudget = 32;
        bool tryBeforeDeadline = !fixedPlayBeforeDeadlineUsed_;
        while (tryBeforeDeadline || expiredActionsUsed_ < expiredBudget) {
            const auto mode = tryBeforeDeadline ? harken::FixedPlayClaimMode::BeforeDeadline
                                                : harken::FixedPlayClaimMode::Expired;
            tryBeforeDeadline = false;
            harken::DeferredIntentClaim claim{};
            harken::ActionDeferredPairState faultState{};
            const harken::FixedPlayClaimStatus claimStatus =
                engine_.actionDeferredRecords.ClaimFixedPlayPair(
                    &engine_.timelineDeferred, mode, observedAudioSequence,
                    engine_.config.blockFrames,
                    engine_.timelinePool.WindowEndFrame(),
                    engine_.timelinePool.PublishCutoffFrame(), &claim,
                    &faultState);
            if (claimStatus == harken::FixedPlayClaimStatus::ProtocolViolation) {
                recordPairFault(nullptr, &faultState);
                return;
            }
            if (claimStatus == harken::FixedPlayClaimStatus::None) {
                if (mode == harken::FixedPlayClaimMode::BeforeDeadline) continue;
                break;
            }
            if (mode == harken::FixedPlayClaimMode::BeforeDeadline)
                fixedPlayBeforeDeadlineUsed_ = true;
            else
                ++expiredActionsUsed_;
            const harken::TimelineDeferredMaterializeStatus result =
                MaterializeActionDeferredClaim(
                    engine_, claim, observedAudioSequence, &blockingFrame);
            if (result == harken::TimelineDeferredMaterializeStatus::NotOwned ||
                (mode == harken::FixedPlayClaimMode::Expired &&
                 result == harken::TimelineDeferredMaterializeStatus::Retry)) {
                recordPairFault(&claim, nullptr);
                return;
            }
            if (result == harken::TimelineDeferredMaterializeStatus::RetainedOwned)
                continue;
        }
    }
    bool checkedCompletions = false;
    std::uint32_t dueMaterializations = 0;
    if (!engine_.runtimeTransportResetActive && engine_.timelineDeferred.Count() != 0) {
        engine_.timelinePlanner.DropStaleDeferred();
        while (materializationsUsed_ < ordinaryBudget) {
            harken::DeferredIntentClaim claim{};
            std::uint32_t passDueCount = 0;
            const std::uint32_t claimed = engine_.timelinePlanner.ClaimDeferredDue(
                engine_.timelinePool.WindowEndFrame(),
                &claim, 1, nullptr,
                &passDueCount, budgetQuantumStamp);
            dueMaterializations =
                std::max(dueMaterializations, passDueCount);
            if (claimed == 0) {
                // A read can finish during the first reservation. Give it
                // one chance to re-enter normal ordering before publication,
                // using only the remaining materialization budget.
                if (!checkedCompletions) {
                    checkedCompletions = true;
                    if (refreshOpeningPlays()) continue;
                }
                break;
            }
            ++materializationsUsed_;
            const harken::TimelineDeferredMaterializeStatus result =
                claim.intent.ownerDomain ==
                        harken::DeferredIntentOwnerDomain::Action
                    ? MaterializeActionDeferredClaim(
                          engine_, claim, budgetQuantumStamp,
                          &blockingFrame)
                    : engine_.timelinePlanner.MaterializeDeferredClaim(
                          claim, engine_.timelinePool.Epoch(), materializationCutoff);
            if (result == harken::TimelineDeferredMaterializeStatus::Retry) {
                if (claim.intent.ownerDomain ==
                    harken::DeferredIntentOwnerDomain::Playable) {
                    const std::uint64_t retryQuantum =
                        budgetQuantumStamp == UINT64_MAX
                            ? UINT64_MAX
                            : budgetQuantumStamp + 1u;
                    (void)engine_.timelineDeferred.Retry(claim.token,
                                                         retryQuantum);
                }
            } else if (result ==
                       harken::TimelineDeferredMaterializeStatus::NotOwned) {
                if (claim.intent.ownerDomain ==
                    harken::DeferredIntentOwnerDomain::Action) {
                    recordPairFault(&claim, nullptr);
                    return;
                }
                (void)engine_.timelineDeferred.Release(claim.token);
            } else if (result ==
                       harken::TimelineDeferredMaterializeStatus::RetainedOwned) {
                continue;
            }
        }
        if (materializationBudget == 0) {
            (void)engine_.timelinePlanner.ClaimDeferredDue(
                engine_.timelinePool.WindowEndFrame(),
                nullptr, 0, nullptr,
                &dueMaterializations, budgetQuantumStamp);
        }
        engine_.timelinePlanner.DropStaleDeferred();
        materializationHighWater_ =
            std::max(materializationHighWater_, materializationsUsed_);
        if (!budgetPacedForStamp_ &&
            dueMaterializations > materializationBudget &&
            materializationsUsed_ >= ordinaryBudget) {
            ++materializationsPacedByBudget_;
            budgetPacedForStamp_ = true;
        }
    }
#if defined(HARKEN_TEST_CORE_INJECTION)
    if (engine_.forceRetainedPagePublicationPressureForTest) {
        for (const auto& attempt : engine_.actionPlayStorage) {
            const auto& owner = attempt.ordinaryDeferredRollback;
            if (!owner.active || owner.rowReleased) continue;
            const auto target = owner.startFrame > UINT64_MAX - blockFrames
                ? UINT64_MAX : owner.startFrame + blockFrames;
            desiredCutoff = std::min(windowEnd, std::max(desiredCutoff, target));
        }
    }
#endif
    if (!engine_.runtimeTransportResetActive && !checkedCompletions) refreshOpeningPlays();
    desiredCutoff = IncludeCommittedMusicStart(engine_, desiredCutoff);
    for (const std::unique_ptr<harken::EngineTimelineProgramSet>& set :
         engine_.timelineProgramSets) {
        if (set == nullptr) {
            continue;
        }
        for (harken::EngineTimelineOccurrence& occurrence : set->occurrences) {
            if (occurrence.phase !=
                    harken::EngineTimelineOccurrencePhase::Started ||
                !engine_.timelinePlanner.RollingAbortPending(occurrence.arm)) {
                continue;
            }
            (void)TryQueueTimelineDeclickStop(engine_, occurrence);
        }
    }
    publish(desiredCutoff);

    std::array<bool, 2> reclaimableSets{};
    bool hasSupersededSet = false;
    bool allSupersededSetsReclaimable = true;
    for (std::size_t slot = 0; slot < engine_.timelineProgramSets.size(); ++slot) {
        const std::unique_ptr<harken::EngineTimelineProgramSet>& set =
            engine_.timelineProgramSets[slot];
        if (set == nullptr ||
            engine_.timelinePrograms.IsCurrent(set->generation)) {
            continue;
        }
        hasSupersededSet = true;
        bool allTerminal = true;
        for (const harken::EngineTimelineOccurrence& occurrence :
             set->occurrences) {
            allTerminal =
                allTerminal &&
                occurrence.phase ==
                    harken::EngineTimelineOccurrencePhase::Terminal;
        }
        reclaimableSets[slot] =
            allTerminal &&
            !engine_.timelinePool.HasLiveProgramGeneration(set->generation) &&
            !engine_.timelinePlanner.HasLiveProgramGeneration(set->generation) &&
            !engine_.timelineArms.HasLiveGeneration(set->generation) &&
            !engine_.immediateActionLane.HasProgramReference(set->generation) &&
            observedAudioSequence > set->supersededAtAudioSequence;
        allSupersededSetsReclaimable =
            allSupersededSetsReclaimable && reclaimableSets[slot];
    }
    if (hasSupersededSet && allSupersededSetsReclaimable) {
        for (std::size_t slot = 0; slot < reclaimableSets.size(); ++slot) {
            if (reclaimableSets[slot]) {
                engine_.timelineProgramSets[slot].reset();
            }
        }
        (void)engine_.timelinePrograms.ReclaimSuperseded(
            observedAudioSequence);
    }
}

} // namespace harken
