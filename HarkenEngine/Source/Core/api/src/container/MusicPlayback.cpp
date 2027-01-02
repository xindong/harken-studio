#include "MusicPlayback.h"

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
#include "../action/ActionAdmissionPlan.h"
#include "../action/ActionSelection.h"
#include "../action/ActionStop.h"
#include "../action/EntryOwnership.h"
#include "../action/ImmediatePlan.h"
#include "../container/RandomSequencePlayback.h"
#include "../control/VoiceControl.h"
#include "../playback/ChildHandoff.h"
#include "../playback/FrontierOwnership.h"
#include "../playback/InitialFrontier.h"
#include "../playback/PlaybackPreparation.h"
#include "../playback/PlaybackRetirement.h"
#include "../playback/PreparationContracts.h"
#include "../playback/ServicePreparation.h"
#include "../playback/SharedStart.h"
#include "../playback/VoiceInstallPlan.h"
#include "../playback/VoicePublication.h"
#include "../schedule/MaterializeSchedule.h"
#include "../schedule/MaterializedSchedule.h"
#include "../schedule/NativeTransition.h"
#include "../schedule/SchedulePublication.h"
#include "CompositeQueueChild.h"
#include "ContainerEntry.h"
#include "ContainerExecution.h"
#include "ContainerSelection.h"
#include "ContainerTraversal.h"
#include "FrontierPath.h"
#include "MusicTransition.h"
#include "OrdinarySuccessor.h"
#include "TrackPlayback.h"
#include "NestedVariablePreparation.h"
#include "OrdinarySoundTree.h"
#include "PreparationContext.h"
#include "QueueContinuation.h"
#include "QueuePlayback.h"
#include "SingleLeafPreparation.h"
#include "TraversalPlan.h"
#include "VariableControlPlayback.h"
#include "VariableSelection.h"

#include "harken/core/LogicAllocCheckpoint.h"
#include "harken/core/PlayablePropertyCut.h"
#include "harken/core/VariableControlGrid.h"
#include "harken/media/ExternalMediaRoot.h"
#include "harken/media/PackLogicImage.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <memory>
#include <new>
#include <tuple>
#include <type_traits>
#include <utility>

namespace harken_api {

bool ConsumeNaturalScheduleAggregateChild(
    harken::Engine& engine, harken::EnginePlayableServiceRow& parent,
    harken::PlayableInstanceHandle child) noexcept {
    const auto parentView = engine.playableInstances.Classify(parent.ownerInstance);
    const auto childView = engine.playableInstances.Classify(child);
    if (!parentView.live || parent.scheduleAggregate == nullptr ||
        !parent.scheduleAggregate->committed) return false;
    if (parentView.scheduleEpoch != parent.ownerEpoch)
        return parent.phase == harken::EnginePlayableStartPhase::Cancelling;
    if (!childView.live || childView.parent != parent.ownerInstance ||
        childView.lifecycle < harken::PlayableLifecycle::LogicalComplete ||
        childView.terminalOutcome.kind != harken::PlayableTerminalKind::NaturalCompletion)
        return false;
    auto* member = FindDirectScheduleAggregateChild(parent, child, childView.scheduleEpoch);
    auto* service = member == nullptr ? nullptr : engine.ResolvePlayableService(member->service);
    if (service == nullptr || engine.ResolvePlayableService(service->parentService) != &parent)
        return false;
    if (!RecordScheduleAggregateOutcome(*member, childView.terminalOutcome,
            harken::PlayableControlReason::Natural)) return false;
    engine.SetPlayableServiceNeedsWork(parent, true);
    parent.scheduleAggregate->completionOrdinal = std::max(
        parent.scheduleAggregate->completionOrdinal, childView.terminalOutcome.naturalCompletionOrdinal);
    return true;
}

bool ServiceScheduleChildRecord(
    harken::Engine& engine, harken::EnginePlayableServiceRow& row,
    harken::EngineScheduleAggregateChild& child) noexcept {
    auto* source = engine.ResolvePlayableService(child.service);
    const auto view = engine.playableInstances.Classify(child.service.owner);
    if (source != nullptr) {
        if (engine.ResolvePlayableService(source->parentService) != &row) {
            engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
            return false;
        }
        row.lastAppliedBlockSequence = std::max(row.lastAppliedBlockSequence,
            source->lastAppliedBlockSequence);
        if (!child.logicalComplete && view.live && view.scheduleEpoch == child.service.epoch &&
            view.parent == row.ownerInstance &&
            view.lifecycle >= harken::PlayableLifecycle::LogicalComplete &&
            view.terminalOutcome.kind == harken::PlayableTerminalKind::NaturalCompletion) {
            if (!RecordScheduleAggregateOutcome(child, view.terminalOutcome,
                    harken::PlayableControlReason::Natural)) {
                engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
                return false;
            }
        }
        if (!child.logicalComplete && source->controlReason != harken::PlayableControlReason::None &&
            source->controlReason != harken::PlayableControlReason::Natural) {
            child.reason = source->controlReason;
            if (!CaptureScheduleSourceFailureOwner(engine, *source, child)) {
                engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
                return false;
            }
        }
    } else if (!child.resourcesReleased) {
        // A missing lookup alone is not a release receipt. A slot generation
        // advances only after its original native partition has been released.
        if (!child.service.Valid() || child.service.token.slot >= engine.playableServices.size() ||
            engine.playableServices[child.service.token.slot].identity.generation <=
                child.service.token.generation || view.live || !child.logicalComplete) {
            engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
            return false;
        }
        child.resourcesReleased = true;
    }
    if (!child.naturalClipDeadline.Empty()) {
        auto& deadline = child.naturalClipDeadline;
        const auto* key = engine.timelineOccurrences.KeyOf(deadline.occurrence);
        if (key == nullptr || key->arrangingInstance != row.ownerInstance ||
            deadline.occurrenceEpoch == 0 || deadline.arrangingEpoch != row.ownerEpoch ||
            engine.timelineOccurrences.ScheduleEpochOf(deadline.occurrence) != deadline.occurrenceEpoch) {
            engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
            return false;
        }
        if (child.logicalComplete) {
            if (engine.timelineOccurrences.StageOf(deadline.occurrence) == harken::OccurrenceStage::Active &&
                !engine.timelineOccurrences.Advance(deadline.occurrence, harken::OccurrenceStage::LogicalDone)) {
                engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
                return false;
            }
            // This identity has no Source completion binding. Keep it until
            // the original child subtree and its native storage are gone.
            if (child.resourcesReleased) {
                if (engine.timelineOccurrences.StageOf(deadline.occurrence) == harken::OccurrenceStage::LogicalDone &&
                    !engine.timelineOccurrences.Advance(deadline.occurrence, harken::OccurrenceStage::AwaitingEventFence)) {
                    engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
                    return false;
                }
                if (engine.timelineOccurrences.StageOf(deadline.occurrence) != harken::OccurrenceStage::AwaitingEventFence) {
                    engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
                    return false;
                }
                if (engine.timelineOccurrences.ReleaseAfterFence(deadline.occurrence, engine.mixer.BlocksRendered()))
                    deadline = {};
            }
        }
    }
    ServiceSourceExits(engine, child);
    if (child.logicalComplete && child.resourcesReleased && !child.queueCompletionOwner.Valid() &&
        child.queueCompletionLeaf.generation != 0)
        (void)TryReleaseOccurrenceAfterFence(engine, child.queueCompletionLeaf, engine.mixer.BlocksRendered());
    if (child.logicalComplete && child.resourcesReleased && child.sourceExits.empty() &&
        child.queueRetiringOccurrence.generation != 0)
        (void)TryReleaseOccurrenceAfterFence(engine, child.queueRetiringOccurrence, engine.mixer.BlocksRendered());
    return true;
}

bool IsNativeScheduleContainerWrapper(harken::Engine& engine,
    const harken::EnginePlayableServiceRow& row) noexcept {
    if (IsOrdinaryContainerStart(row)) return true;
    if (!row.ordinaryLifecycleOwned || !row.queueMode || !row.queueInstance.Valid() ||
        row.variableControlInstance.Valid() || !row.InvocationValid()) return false;
    harken::QueueInstanceSnapshot queue{};
    harken::ContainerPlaybackRow playback{};
    return engine.queueInstances.Capture(row.queueInstance, &queue) &&
        queue.rootInstance == row.ownerInstance && queue.world == row.Invocation().worldGeneration &&
        engine.containerPlayback.Capture(row.ownerInstance, &playback) &&
        playback.expectedScheduleEpoch == row.ownerEpoch &&
        (playback.mode == static_cast<std::uint8_t>(harken::ContainerModeV1::SequenceQueue) ||
         playback.mode == static_cast<std::uint8_t>(harken::ContainerModeV1::RandomQueue));
}

bool IsNaturalDrainingQueueScheduleWrapper(harken::Engine& engine,
    const harken::EnginePlayableServiceRow& row,
    const harken::EngineScheduleAggregateChild& child) noexcept {
    if (!row.ordinaryLifecycleOwned || !row.queueMode || row.queueInstance.Valid() ||
        row.variableControlInstance.Valid() || !row.InvocationValid() ||
        !row.queueNaturalEnd || !row.queueFinalSourceTombstoned || !row.queueCleanupStarted ||
        row.phase != harken::EnginePlayableStartPhase::Started ||
        row.controlReason != harken::PlayableControlReason::Natural ||
        (row.controlLifecycle != harken::PlayableControlLifecycle::LogicalComplete &&
         row.controlLifecycle != harken::PlayableControlLifecycle::AudibleRetiring) ||
        row.frontierChildService.Valid() || row.frontierEntry.Valid() ||
        row.frontierAcceptedSignal.Valid() || !row.QueuePayload().stagedSignals.empty() ||
        row.queueContinuationPrepared || row.pendingFutureCount != 0 ||
        !child.lifecycleOwned || !child.service.Valid() || !child.logicalComplete ||
        child.reason != harken::PlayableControlReason::Natural ||
        child.outcome.kind != harken::PlayableTerminalKind::NaturalCompletion ||
        child.outcome.naturalCompletionOrdinal == 0 ||
        engine.ResolvePlayableService(PlayableServiceReference(row)) != &row) return false;
    const auto owner = engine.playableInstances.Classify(row.ownerInstance);
    harken::ContainerPlaybackRow playback{};
    return owner.live && owner.kind == harken::PlayableKind::Container &&
        owner.scheduleEpoch == row.ownerEpoch && owner.lifecycle >= harken::PlayableLifecycle::LogicalComplete &&
        owner.terminalOutcome.kind == harken::PlayableTerminalKind::NaturalCompletion &&
        owner.terminalOutcome.naturalCompletionOrdinal == child.outcome.naturalCompletionOrdinal &&
        engine.containerPlayback.Capture(row.ownerInstance, &playback) &&
        playback.expectedScheduleEpoch == row.ownerEpoch &&
        (playback.mode == static_cast<std::uint8_t>(harken::ContainerModeV1::SequenceQueue) ||
         playback.mode == static_cast<std::uint8_t>(harken::ContainerModeV1::RandomQueue)) &&
        playback.phase == harken::ContainerPlaybackPhase::LogicalComplete &&
        playback.activeChild == 0 && playback.activeChildEpoch == 0 &&
        playback.lastConsumedChild == child.service.owner &&
        playback.lastConsumedChildEpoch == child.service.epoch &&
        playback.lastConsumedOutcomeOrdinal == child.outcome.naturalCompletionOrdinal;
}

bool ServiceScheduleTerminalChild(
    harken::Engine& engine, harken::EnginePlayableServiceRow& row,
    std::uint64_t observedAudioSequence, std::uint64_t* blockingFrame,
    std::uint64_t* requiredPublicationFrame) noexcept {
    if (row.scheduleTerminalChild == nullptr ||
        (!row.scheduleTerminalChild->lifecycleOwned && !row.scheduleTerminalChild->pendingEntry)) return false;
    auto& child = *row.scheduleTerminalChild;
    (void)ReleaseUnusedNativeEntrySeed(row, observedAudioSequence);
    // Native Queue ownership can end before its final child's storage fence.
    // Keep cancellation on the same child-record and retirement owners after cleanup.
    harken::ContainerPlaybackRow cancelledPlayback{};
    const bool cancellingReleasedQueue = row.ordinaryLifecycleOwned && row.queueMode &&
        row.phase == harken::EnginePlayableStartPhase::Cancelling && row.queueCleanupStarted &&
        !row.queueInstance.Valid() && !row.variableControlInstance.Valid() &&
        engine.ResolvePlayableService(PlayableServiceReference(row)) == &row &&
        engine.containerPlayback.Capture(row.ownerInstance, &cancelledPlayback) &&
        cancelledPlayback.expectedScheduleEpoch == row.ownerEpoch &&
        (cancelledPlayback.mode == static_cast<std::uint8_t>(harken::ContainerModeV1::SequenceQueue) ||
         cancelledPlayback.mode == static_cast<std::uint8_t>(harken::ContainerModeV1::RandomQueue));
    if (row.scheduleAggregate != nullptr ||
        (!cancellingReleasedQueue && !IsNativeScheduleContainerWrapper(engine, row) &&
         !IsNaturalDrainingQueueScheduleWrapper(engine, row, child)) ||
        engine.playableInstances.Classify(row.ownerInstance).kind != harken::PlayableKind::Container ||
        !ServicePendingScheduleChild(engine, row, child, blockingFrame)) {
        engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
        return true;
    }
    if (child.pendingEntry) {
        if (requiredPublicationFrame != nullptr)
            *requiredPublicationFrame = std::max(*requiredPublicationFrame,
                RollingPlayablePublicationFrame(engine, observedAudioSequence, UINT64_MAX));
        return true;
    }
    if (!ServiceScheduleChildRecord(engine, row, child)) {
        engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
        return true;
    }
    const bool failed = child.reason != harken::PlayableControlReason::None &&
        child.reason != harken::PlayableControlReason::Natural;
    if (row.phase != harken::EnginePlayableStartPhase::Cancelling &&
        (failed || (child.logicalComplete && child.outcome.kind != harken::PlayableTerminalKind::NaturalCompletion))) {
        row.sourceCohortFailureOwner = child.sourceCohortFailureOwner;
        row.controlReason = child.reason == harken::PlayableControlReason::None ||
            child.reason == harken::PlayableControlReason::Natural ||
            child.reason == harken::PlayableControlReason::StopRequested
            ? harken::PlayableControlReason::StartRefused : child.reason;
        row.controlLifecycle = harken::PlayableControlLifecycle::FailingSourceActive;
        (void)harken::StopPlayable(engine, row.rootInstance, 0);
        return true;
    }
    return false;
}

static void PrepareNestedQueueSignals(harken::Engine& engine, harken::EnginePlayableServiceRow& parent,
    harken::EnginePlayableServiceRow& child, std::uint64_t observed, std::uint64_t* publication) noexcept {
    if (child.pendingImmediateEntry || child.pendingCancellationIntent ||
        child.controlReason != harken::PlayableControlReason::None ||
        engine.ResolvePlayableService(child.parentService) != &parent) return;
    if (child.variableControlInstance.Valid() && child.scheduleVariableChildren) {
        for (const auto& record : *child.scheduleVariableChildren) {
            if (record.logicalComplete || record.resourcesReleased || !record.lifecycleOwned) continue;
            auto* member = engine.ResolvePlayableService(record.service);
            if (member) PrepareNestedQueueSignals(engine, child, *member, observed, publication);
        }
    }
    if (child.queueMode && child.HasFeatureArrays() && child.queueContinuationPrepared &&
        !child.QueuePayload().preparedTerminalRender && !child.scheduleTerminalChild) {
        harken::PlayableWorldViewV1 world{};
        const harken::ContainerProgramViewV3* program = nullptr;
        if (ResolveQueueProgram(engine, child, &world, &program) == QueueProgramResolveStatus::Ok && program)
            PrepareQueueLookahead(engine, child, world, *program);
    }
    if (child.queueMode && child.HasFeatureArrays() && child.scheduleTerminalChild &&
        !child.queueNaturalEnd && !child.QueuePayload().nativeTransitionPending)
        (void)ServiceNativeQueueMusicTransition(engine, child, observed, nullptr, publication);
}

static bool ServiceQueueSignalLookahead(harken::Engine& engine, harken::EnginePlayableServiceRow& row,
    const harken::PlayableWorldViewV1& world, const harken::ContainerProgramViewV3& program,
    std::uint64_t observed, std::uint64_t* publication) noexcept {
    // A signal is already published. Extend only its selected tail, while the
    // next natural boundary lies in this control read window.
    const auto& signals = row.QueuePayload().stagedSignals;
    auto* target = LastQueueSignalChild(row);
    if (!target) return false;
    while (program.transitionProgramIndex == UINT32_MAX) {
        auto* source = engine.ResolvePlayableService(target->service);
        if (source) PrepareNestedQueueSignals(engine, row, *source, observed, publication);
        if (!(signals.empty() ? row.QueueFiling().queueSuccessorSignalOnlyNoOverlap : signals.back().hasSuccessor)) break;
        std::uint64_t end = 0;
        if (!source || target->logicalComplete || target->resourcesReleased ||
            engine.ResolvePlayableService(source->parentService) != &row ||
            !ResolveQueueSignalSourceEnd(engine, row, *source, end)) break;
        auto current = signals.empty() ? row.QueueNextState() : signals.back().next;
        harken::EffectiveQueueState reset{}, next{};
        const harken::ContainerChildProgramViewV2* selected = nullptr;
        harken::QueueSequenceStepStatus step{};
        if (!ResolveSharedQueueFrontier(engine, program, row.QueueRandomSeed(),
                program.mode == harken::ContainerModeV1::RandomQueue, &current, &reset, &next, &selected, &step) ||
            step != harken::QueueSequenceStepStatus::Successor ||
            StartSignalOnlyNoOverlapSuccessor(engine, world, program, row, nullptr, end, next.currentChildOrdinal) !=
                QueueContinuationPrepareStatus::Prepared) break;
        target = LastQueueSignalChild(row);
        if (!target) break;
    }
    const auto& last = signals.empty() ? row.frontierAcceptedSignal : signals.back().accepted;
    if (publication) *publication = std::max(*publication,
        RollingPlayablePublicationFrame(engine, observed, last.order.executeFrame));
    return true;
}

bool ServiceNativeQueueMusicTransition(harken::Engine& engine, harken::EnginePlayableServiceRow& row,
    std::uint64_t observed, std::uint64_t* blocking, std::uint64_t* publication) noexcept {
    if (!row.queueMode || row.variableControlInstance.Valid() || !row.HasFeatureArrays() ||
        row.scheduleTerminalChild == nullptr || !row.queueInstance.Valid()) return false;
    auto& payload = row.QueuePayload();
    auto& filing = row.QueueFiling();
    bool cancelling = row.phase == harken::EnginePlayableStartPhase::Cancelling || row.queueAbortRequested;
    // Withdrawn future Pages may retain readers until their original frame.
    // Their reclamation must not delay the replacement's audible publication.
    const bool followingRetired = RetireNativeQueueFollowing(engine, row, observed, cancelling);
    if (!followingRetired && cancelling) return true;
    if (!payload.nativeTransitionPending) {
        auto* source = engine.ResolvePlayableService(row.scheduleTerminalChild->service);
        if (cancelling || row.queueNaturalEnd || source == nullptr) return false;
        if (blocking && source->queueMode && source->QueuePayload().nativeTransitionPending &&
            !source->QueuePayload().nativeTransitionApplied)
            *blocking = std::min(*blocking, QueueEarliestContinuationFrame(engine));
        harken::PlayableWorldViewV1 world{};
        const harken::ContainerProgramViewV3* program = nullptr;
        if (row.frontierAcceptedSignal.Valid() || !payload.stagedSignals.empty()) {
            if (ResolveQueueProgram(engine, row, &world, &program) != QueueProgramResolveStatus::Ok || !program) return false;
            return ServiceQueueSignalLookahead(engine, row, world, *program, observed, publication);
        }
        PrepareNestedQueueSignals(engine, row, *source, observed, publication);
        std::uint64_t boundary = 0;
        std::uint32_t ordinal = 0;
        if (ResolveQueueProgram(engine, row, &world, &program) != QueueProgramResolveStatus::Ok || !program) return false;
        if (!PrepareNativeQueueMusicTransition(engine, row, *program, world, *source, boundary, ordinal)) {
            if (!boundary) return false;
            if (StartSignalOnlyNoOverlapSuccessor(engine, world, *program, row, nullptr, boundary, ordinal) !=
                QueueContinuationPrepareStatus::Prepared) return false;
            return ServiceQueueSignalLookahead(engine, row, world, *program, observed, publication);
        }
    }
    if (!cancelling) ServiceNativeQueueFollowing(engine, row, observed, blocking, publication);
    if (publication != nullptr) *publication = std::max(*publication,
        RollingPlayablePublicationFrame(engine, observed, filing.queueTransitionEndFrame));
    const auto fail = [&]() noexcept { engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE); return true; };
    harken::QueueInstanceSnapshot queue{};
    if (!engine.queueInstances.Capture(row.queueInstance, &queue)) return fail();
    // Once audio has crossed an unpublished transition, it cannot activate
    // that page. The completion observer must first deliver the outgoing
    // child's natural outcome. Abort only in the publication pass.
    if (publication != nullptr && !cancelling && !payload.nativeTransitionApplied &&
        queue.pendingActivation == harken::ConditionalQueueActivation::Waiting &&
        engine.config.blockFrames && observed > filing.queueTransitionEndFrame / engine.config.blockFrames &&
        engine.timelinePool.PublishCutoffFrame() <= filing.queueTransitionEndFrame) {
        if (FailQueueForInvalidation(engine, row, filing.queueTransitionEndFrame,
                harken::QueueFailureReason::Deadline, harken::ConditionalQueueActivation::InvalidatedDeadline,
                harken::PlayableControlReason::Deadline)) {
            if (row.InvocationValid() && row.Invocation().actionTerminalReason == harken::ActionTerminalReason::None) {
                row.Invocation().actionTerminalResult = VN_BACKPRESSURE;
                row.Invocation().actionTerminalReason = harken::ActionTerminalReason::Deadline;
            }
            (void)harken::StopPlayable(engine, row.rootInstance, 0);
            cancelling = true;
        }
    }
    if (!payload.nativeTransitionApplied && queue.pendingActivation != harken::ConditionalQueueActivation::Waiting &&
        queue.pendingActivation != harken::ConditionalQueueActivation::Activated && !cancelling) {
        row.controlReason = harken::PlayableControlReason::StartRefused;
        row.controlLifecycle = harken::PlayableControlLifecycle::FailingSourceActive;
        (void)harken::StopPlayable(engine, row.rootInstance, 0);
        cancelling = row.phase == harken::EnginePlayableStartPhase::Cancelling || row.queueAbortRequested;
        if (!cancelling) return true;
    }
    // Audio may have completed the handoff before a synchronous Stop arrived.
    if (!cancelling && !payload.nativeTransitionApplied && queue.pendingActivation == harken::ConditionalQueueActivation::Activated) {
        harken::DecisionCommittedSnapshot decision{};
        if (queue.pendingVersion != filing.queueConditional.version ||
            !engine.decisions.CaptureCommitted(filing.queueDecision, &decision) ||
            decision.consumedSlices != decision.sliceCount || decision.lastAudioSequence == 0 ||
            decision.lastAudioSequence > observed) return true;
        auto* target = PendingNativeQueueTarget(engine, row, row.QueueNextState().version);
        if (target == nullptr) return fail();
        if (!engine.queueInstances.SettleActivated(row.queueInstance, filing.queueConditional, observed)) return true;
        harken::ContainerPlaybackRow playback{};
        if (!engine.containerPlayback.Capture(row.ownerInstance, &playback) ||
            (playback.phase == harken::ContainerPlaybackPhase::WaitingForChild &&
             !engine.containerPlayback.BeginWaitingForNextFrontier(row.ownerInstance)) ||
            !harken::PlayableTreeExecutor::ServiceActiveChild(engine.playableInstances, engine.containerPlayback,
                row.ownerInstance, target->service.owner)) return fail();
        row.scheduleTerminalChild->queueRetiringOccurrence = payload.queueCurrentOccurrence;
        payload.queueCurrentCompositeOwner = {};
        std::swap(*row.scheduleTerminalChild, *target);
        const auto& currentChild = *row.scheduleTerminalChild;
        payload.queueCurrentCompositeOwner = currentChild.queueCompletionOwner;
        if (currentChild.queueCompletionOwner.Valid()) {
            payload.queueCompletionFrame = currentChild.queueLeafCompletion.absoluteLogicalCompleteFrame;
            auto* currentService = engine.ResolvePlayableService(currentChild.service);
            const auto* member = currentService == nullptr ? nullptr : engine.FindPlayableMember(*currentService, 0);
            if (member == nullptr || member->render != currentChild.queueCompletionRender) return fail();
            payload.queueCurrentTailFrames = member->postSourceTailFrames;
        }
        payload.queueCurrentOccurrence = filing.queueSuccessorOccurrence;
        filing.queueSuccessorOccurrence = {};
        filing.queueConditional = {};
        payload.nativeTransitionApplied = true;
        row.frontierChildService = row.scheduleTerminalChild->service;
        row.activeLeafInstance = row.frontierChildService.owner;
        row.startFrame = filing.queueTransitionEndFrame;
        row.queueNaturalEnd = !filing.queueSuccessorSignalOnlyNoOverlap;
        row.queueSignalOnlyNoOverlap = !row.queueNaturalEnd;
        row.queueDeferredNeedsFullPreparation = false;
        row.queueFinalSourceTombstoned = false;
        row.terminalObserved = false;
        row.pendingFutureCount = 1;
        if (!cancelling) {
            row.phase = harken::EnginePlayableStartPhase::Started;
            row.controlLifecycle = harken::PlayableControlLifecycle::Active;
        }
    }
    if (cancelling && !payload.nativeTransitionApplied && filing.queueConditional.Valid()) {
        if (filing.queueDecisionCommitted) {
            const auto invalidated = engine.decisions.Invalidate(filing.queueDecision);
            if (invalidated == harken::DecisionInvalidationDisposition::NotEligible) {
                harken::DecisionCommittedSnapshot completed{};
                if (!engine.decisions.CaptureCommitted(filing.queueDecision, &completed) ||
                    completed.consumedSlices != completed.sliceCount || completed.lastAudioSequence > observed) return true;
            }
        }
        else if (!engine.decisions.IsCancelled(filing.queueDecision)) {
            // An unpublished Decision can still own published Future slices.
            // Detach their invalidated bindings before cancelling the reservation.
            if (!ReleaseServiceFutureBindings(engine, filing.queueDecision, observed, filing.queueTransition)) return true;
            if (!engine.decisions.Cancel(filing.queueDecision)) return fail();
        }
        if (!engine.queueInstances.RetireConditionalForAbort(row.queueInstance, filing.queueConditional, filing.queueDecision))
            return true;
        filing.queueConditional = {};
        if (filing.queueSuccessorOccurrence.generation != 0) {
            harken::EngineScheduleAggregateChild* target = nullptr;
            if (row.scheduleVariableChildren) for (auto& child : *row.scheduleVariableChildren) {
                if (child.queueSelectionVersion != row.QueueNextState().version ||
                    child.queueRetiringOccurrence.generation != 0) continue;
                if (target) return fail();
                target = &child;
            }
            if (!target) return fail();
            target->queueRetiringOccurrence = filing.queueSuccessorOccurrence;
            filing.queueSuccessorOccurrence = {};
        }
    }
    if (!cancelling && !filing.queueDecisionCommitted) {
        bool ready = true;
        for (std::uint32_t i = 0; i < filing.queueTransitionGroupArmCount; ++i) {
            harken::TimelineArmObservation arm{};
            if (!engine.timelineArms.Observe(filing.queueTransitionGroupArms[i], &arm) ||
                arm.state != harken::ArmState::Armed || arm.armedCompletionSequence == 0) { ready = false; break; }
            if (!engine.armGroups.Acknowledge(filing.queueArmGroup, filing.queueTransitionGroupArms[i],
                    arm.armedCompletionSequence)) return fail();
        }
        if (!ready) {
            harken::TransitionInstanceSnapshot transition{};
            if (blocking != nullptr && engine.transitionInstances.Capture(filing.queueTransition, &transition))
                *blocking = std::min(*blocking, transition.audibleFrame);
            return true;
        }
        for (std::uint32_t i = 0; i < filing.queueTransitionGroupArmCount; ++i)
            if (!engine.timelineArms.Publish(filing.queueTransitionGroupArms[i])) return fail();
        harken::DecisionParticipantRef participant{harken::DecisionParticipantKind::QueueInstance,
            row.queueInstance.slot, row.queueInstance.generation};
        harken::DecisionCommitPayload commit{};
        commit.participants = &participant;
        commit.participantCount = 1;
        commit.pages = payload.queuePreparedPages;
        commit.armGroup = filing.queueArmGroup;
        if (!engine.decisions.Commit(filing.queueDecision, commit)) return fail();
        filing.queueDecisionCommitted = true;
    }
    if (publication && !cancelling && filing.queueDecisionCommitted &&
        filing.queueTransitionEndFrame < HandoffPreparationLimit(engine, row.startFrame)) {
        auto* source = engine.ResolvePlayableService(row.scheduleTerminalChild->service);
        if (source && !HasPendingNativeScheduleChildren(*source) && !ResolveTransparentMusicSource(engine, *source, false)) {
            // Keep the active page writable until an adjacent selection has
            // filed its own boundary. Longer arrivals can still prebuffer.
            auto* parent = engine.ResolvePlayableService(row.parentService);
            while (parent && !parent->queueMode)
                parent = engine.ResolvePlayableService(parent->parentService);
            bool needsExit = (parent && parent->queueMode && !parent->queueNaturalEnd) ||
                filing.queueSuccessorSignalOnlyNoOverlap;
            if (needsExit) {
                const auto* next = PendingNativeQueueTarget(engine, row, filing.queueConditional.version);
                auto* target = next ? engine.ResolvePlayableService(next->service) : nullptr;
                std::uint64_t end = 0;
                if (target && ResolvePreparedChildEnd(engine, *target, end, 0, true) &&
                    end / engine.config.blockFrames > filing.queueTransitionEndFrame / engine.config.blockFrames)
                    needsExit = false;
            }
            if (!needsExit) *publication = std::max(*publication, filing.queueTransitionEndFrame);
        }
    }
    bool arrivalTransferred = false;
    if (payload.nativeTransitionApplied || cancelling) {
        if (!payload.nativeTransitionApplied &&
            !ReleaseServiceFutureBindings(engine, filing.queueDecision, observed, filing.queueTransition))
            return false;
        if (payload.nativeTransitionApplied) {
            // The arrival ledger retains delayed Start admissions and their
            // original bindings while the Queue prepares its next boundary.
            harken::DecisionCommittedSnapshot decision{};
            harken::ArmGroupSnapshot group{};
            const auto root = row.Invocation().variableControlOuterRootInstance != 0
                ? row.Invocation().variableControlOuterRootInstance : row.rootInstance;
            const auto owner = engine.playableInstances.Classify(root);
            if (!owner.live || filing.queueDecision.slot >= engine.decisionRetirements.size() ||
                !engine.decisions.CaptureCommitted(filing.queueDecision, &decision) ||
                decision.consumedSlices != decision.sliceCount || decision.lastAudioSequence > observed ||
                !engine.armGroups.Capture(filing.queueArmGroup, &group) ||
                !SameCanonicalDecision(group.parent, filing.queueDecision) || group.ackedCount != group.memberCount)
                return fail();
            auto& retirement = engine.decisionRetirements[filing.queueDecision.slot];
            if (retirement.decision.Valid() ||
                (group.state != harken::ArmGroupState::Retiring && !engine.armGroups.BeginRetire(filing.queueArmGroup)))
                return fail();
            retirement.decision = filing.queueDecision;
            retirement.group = filing.queueArmGroup;
            retirement.transition = filing.queueTransition;
            retirement.rootInstance = root;
            retirement.rootScheduleEpoch = owner.scheduleEpoch;
            retirement.phase = harken::EngineDecisionOwnershipPhase::ActiveArrival;
            arrivalTransferred = true;
        }
        harken::ArmGroupSnapshot arms{};
        if (!arrivalTransferred && engine.armGroups.Capture(filing.queueArmGroup, &arms)) {
            // Unapplied cancellation already detached every Future binding above.
            const auto retirementSequence = arms.memberCount == 0 ? observed : arms.maxTombstoneSequence;
            if (arms.tombstonedCount != arms.memberCount || retirementSequence == 0)
                return !payload.nativeTransitionApplied && !cancelling;
            harken::TransitionInstanceSnapshot transition{};
            if ((arms.state != harken::ArmGroupState::Retiring &&
                 !engine.armGroups.BeginRetire(filing.queueArmGroup)) ||
                !engine.transitionInstances.Capture(filing.queueTransition, &transition)) return fail();
            if (transition.state == harken::TransitionAudibleGateState::Replaceable &&
                !engine.transitionInstances.InvalidateReady(filing.queueTransition)) return fail();
            if (!engine.transitionInstances.BeginRetire(filing.queueTransition, retirementSequence) ||
                (filing.queueDecisionCommitted &&
                 !engine.decisions.Retire(filing.queueDecision, retirementSequence))) return fail();
        }
    }
    if (arrivalTransferred || ((payload.nativeTransitionApplied || cancelling) &&
        ReclaimCompletedDecisionGroup(engine, filing.queueArmGroup, observed) &&
        TransferDecisionRetirement(engine, filing.queueDecision, !filing.queueDecisionCommitted,
            filing.queueArmGroup, filing.queueTransition))) {
        filing.queueArmGroup = {};
        filing.queueDecision = {};
        filing.queueTransition = {};
        filing.queueDecisionCommitted = false;
        filing.queueTransitionGroupArmCount = 0;
        filing.queueTransitionEndFrame = 0;
        payload.nativeTransitionPending = false;
        payload.nativeTransitionApplied = false;
        payload.queuePreparedPages = {};
        if (!cancelling && PromoteNativeQueueFollowing(engine, row)) return true;
        return false;
    }
    return !payload.nativeTransitionApplied && !cancelling;
}

bool ReconcileRetiringQueueArrival(harken::Engine& engine,
    harken::EnginePlayableServiceRow& row, std::uint64_t observedAudioSequence) noexcept {
    if (row.queueArrivalDecision.Valid() && row.queueArrivalCleanupStarted &&
        (!row.HasFeatureArrays() || ReclaimCompletedQueueDecisionGroup(
            engine, row, row.QueuePayload().queueArrivalArmGroup, observedAudioSequence)) &&
        TransferDecisionRetirement(engine, row.queueArrivalDecision,
            row.queueArrivalDecisionCancelled,
            row.HasFeatureArrays() ? row.QueuePayload().queueArrivalArmGroup : harken::ArmGroupToken{},
            row.HasFeatureArrays() ? row.QueuePayload().queueArrivalTransition : harken::TransitionInstanceToken{},
            nullptr, nullptr, row.HasFeatureArrays()
                ? row.QueuePayload().queueArrivalCurrentRelease : harken::VoiceReleaseObserver{})) {
        if (row.HasFeatureArrays() && row.QueuePayload().queueAbortedSuccessorOccurrence.generation != 0) {
            // Both an open cancellation and an invalidated committed
            // decision retain this exact aborted occurrence until here.
            const auto occurrence = row.QueuePayload().queueAbortedSuccessorOccurrence;
            if (engine.timelineOccurrences.StageOf(occurrence) !=
                    harken::OccurrenceStage::AwaitingEventFence ||
                !engine.timelineOccurrences.ReleaseAfterFence(occurrence, observedAudioSequence)) return false;
            row.QueuePayload().queueAbortedSuccessorOccurrence = {};
        }
        ClearQueueArrivalReferences(row);
    }
    return true;
}

bool IsStartedSingleSound(const harken::EnginePlayableServiceRow& row) noexcept {
    return row.phase == harken::EnginePlayableStartPhase::Started &&
        row.controlLifecycle == harken::PlayableControlLifecycle::Active &&
        row.controlReason == harken::PlayableControlReason::None &&
        row.root.kind == harken::PlayableKindV1::Sound &&
        row.leaf.kind == harken::PlayableKindV1::Sound &&
        row.rootInstance != 0 && row.ownerInstance == row.rootInstance &&
        row.scheduleLeafCount <= 1u && !row.queueMode &&
        !row.queueArrivalDecision.Valid() &&
        !row.variableControlInstance.Valid() &&
        !row.frontierChildService.Valid() &&
        !row.pendingImmediateEntry && !row.pendingImmediateRetry &&
        !row.hasZeroWorkCompletion && !row.terminalObserved;
}

bool IsStartedRootSound(const harken::EnginePlayableServiceRow& row) noexcept {
    return !row.parentService.Valid() && !row.ordinaryLifecycleOwned && IsStartedSingleSound(row);
}

bool WaitingForQueueChildPromotion(harken::Engine& engine,
    const harken::EnginePlayableServiceRow& row) noexcept {
    if (!row.ordinaryLifecycleOwned || row.queueMode || row.phase == harken::EnginePlayableStartPhase::Cancelling ||
        row.controlLifecycle > harken::PlayableControlLifecycle::Active) return false;
    auto* child = &row;
    for (std::uint32_t depth = 0; depth < engine.playableServices.size(); ++depth) {
        const auto* parent = engine.ResolvePlayableService(child->parentService);
        if (parent == nullptr || parent->invocation != row.invocation ||
            parent->invocationGeneration != row.invocationGeneration) return false;
        if (parent->queueMode) {
            harken::ContainerPlaybackRow playback{};
            return parent->variableControlNestedQueueSuccessorInstance == child->ownerInstance &&
                parent->variableControlNestedQueueSuccessorEpoch == child->ownerEpoch &&
                engine.containerPlayback.Capture(parent->ownerInstance, &playback) &&
                playback.expectedScheduleEpoch == parent->ownerEpoch &&
                (playback.activeChild != child->ownerInstance || playback.activeChildEpoch != child->ownerEpoch);
        }
        child = parent;
    }
    return false;
}

bool ServiceStartedSingleSound(harken::Engine& engine,
    harken::EnginePlayableServiceRow& row,
    const harken::EnginePlayableMemberRecord* resolvedMember) noexcept {
    if (!IsStartedSingleSound(row) || !row.selectionCommitted || row.lastAppliedBlockSequence == 0)
        return false;
    std::size_t member = 0;
    const bool plainMember = row.scheduleLeafCount == 0 ||
        (resolvedMember != nullptr ? resolvedMember->dynamic == 0 :
         (engine.ResolvePlayableMemberSlot(row.scheduleStorageBase, &member) &&
         member < engine.PlayableMemberCount() &&
         engine.ReadPlayableMember(member).dynamic == 0));
    harken::TimelineArmObservation source{};
    if (!plainMember || !ObservePlayableSourceLifecycle(engine, row, &source, resolvedMember) ||
        source.state != harken::ArmState::Started || source.startedBlockSequence == 0 ||
        source.logicalCompletionSequence != 0) return false;
    row.childLiveCount = 1;
    row.childAudibleRetiringCount = 0;
    row.pendingFutureCount = 0;
    return true;
}

bool ServiceStartedRootSound(harken::Engine& engine,
    harken::EnginePlayableServiceRow& row) noexcept {
    return IsStartedRootSound(row) && ServiceStartedSingleSound(engine, row);
}

bool HasNoPendingStartedSoundWork(const harken::EnginePlayableServiceRow& row) noexcept {
    return row.scheduleCohortSource == nullptr &&
        (row.scheduleAggregate == nullptr || row.scheduleAggregate->sourceCohorts.empty()) &&
        !row.privateImmediateEntry.Valid() && !row.pendingDirectStartBinding &&
        row.privateVariableControlRollbackGeneration == 0 &&
        row.publishedDeferredStoppingGeneration == 0 &&
        row.privateOrdinaryDeferredRollbackGeneration == 0 &&
        row.pendingCancellationIntent == 0 && !row.variableControlDeferredCancellation &&
        !row.partitionRetiring && !row.zeroWorkMarker && !row.queueTimingPending &&
        !row.frontierEntry.Valid();
}

bool ServiceStartedRootSoundWithoutPendingWork(harken::Engine& engine,
    harken::EnginePlayableServiceRow& row) noexcept {
    return HasNoPendingStartedSoundWork(row) && ServiceStartedRootSound(engine, row);
}

bool PrepareImmediateActionCompositeQueueChildPlay(
    ImmediateActionPlan& plan, std::uint32_t plannedStepIndex,
    harken::EngineActionPlayScratch* scratch,
    const harken::PlayableRefV1& root,
    const harken::ContainerProgramViewV3& program,
    const harken::ContainerChildProgramViewV2& selected,
    const MaterializedScheduleSet& materialized,
    const harken::EffectiveQueueState& initial,
    const harken::EffectiveQueueState& resetInitial,
    const harken::EffectiveQueueState& next,
    const harken::RandomQueueSeedContext& randomSeed,
    bool randomQueue, bool hasContinuation,
    bool reusePreparedTree = false,
    harken::PlayableInstanceHandle queueOwner = 0,
    std::uint64_t queueOwnerEpoch = 0,
    bool ownQueueLifecycle = true) noexcept;

template <typename WorldView>
bool PrepareImmediateActionNestedVariableControlPlay(
    ImmediateActionPlan& plan, std::uint32_t plannedStepIndex,
    harken::EngineActionPlayScratch* scratch,
    const harken::PlayableRefV1& outerRoot,
    const harken::PlayableRefV1& nestedRoot,
    const harken::ContainerProgramViewV3& program,
    const WorldView& world,
    const harken::SelectionPathNodeV1* path,
    std::uint32_t pathCount) noexcept;

harken::EngineActionPlayScratch* MusicQueuePositionOwner(harken::Engine& engine,
    harken::EngineActionPlayScratch& scratch) noexcept {
    return scratch.storage.selectionProducer.Valid() ? ResolveSelectionProducer(engine, scratch) : &scratch;
}

bool BuildMusicQueuePositionKey(harken::Engine& engine,
    const harken::ContainerProgramViewV3& program, const ContainerPreparationContext& context,
    std::span<const std::uint32_t> localPrefix, const harken::EngineScheduleAggregateChild* plannedChild,
    harken::EngineMusicQueuePosition& key) {
    auto* parent = engine.ResolvePlayableService(context.parentService);
    if (parent == nullptr) return false;
    key.container = program.containerStableId;
    key.fingerprint = program.programSemanticFingerprint;
    key.path.propertyRoot = context.propertyRoot.stableId == VnObjectId{} ? context.root : context.propertyRoot;
    key.path.ordinals.assign(context.prefixOrdinals.begin(), context.prefixOrdinals.end());
    key.path.ordinals.insert(key.path.ordinals.end(), localPrefix.begin(), localPrefix.end());
    key.path.trackIds.assign(context.prefixTrackIds.begin(), context.prefixTrackIds.end());
    key.path.trackIds.resize(key.path.ordinals.size());
    if (plannedChild != nullptr) {
        key.ancestry.push_back(plannedChild->loopIteration);
        key.ancestry.push_back(plannedChild->queueSelectionVersion);
        key.ancestry.push_back(plannedChild->variableControlSide.has_value()
            ? 1u + static_cast<std::uint32_t>(*plannedChild->variableControlSide) : 0u);
    }
    const auto* record = context.scheduleChild;
    auto* owner = parent;
    while (owner != nullptr && (owner->scheduleAggregate == nullptr || owner->scheduleAggregate->music == nullptr)) {
        key.ancestry.push_back(record == nullptr ? 0 : record->loopIteration);
        key.ancestry.push_back(record == nullptr ? 0 : record->queueSelectionVersion);
        key.ancestry.push_back(record != nullptr && record->variableControlSide.has_value()
            ? 1u + static_cast<std::uint32_t>(*record->variableControlSide) : 0u);
        const auto child = PlayableServiceReference(*owner);
        owner = engine.ResolvePlayableService(owner->parentService);
        record = nullptr;
        if (owner == nullptr) return false;
        const auto locate = [&](const auto& candidate) {
            if (harken::Engine::SameSelectionServiceReference(candidate.service, child)) record = &candidate;
            return true;
        };
        if (owner->scheduleAggregate != nullptr) owner->scheduleAggregate->VisitChildren(locate);
        if (owner->scheduleTerminalChild != nullptr) locate(*owner->scheduleTerminalChild);
        if (owner->scheduleVariableChildren != nullptr)
            for (const auto& candidate : *owner->scheduleVariableChildren) locate(candidate);
    }
    if (owner == nullptr) return false;
    return true;
}

bool SameMusicQueuePosition(const harken::EngineMusicQueuePosition& candidate,
    const harken::EngineMusicQueuePosition& key) noexcept {
    return candidate.container == key.container && candidate.fingerprint == key.fingerprint &&
        candidate.path.propertyRoot.stableId == key.path.propertyRoot.stableId &&
        candidate.path.ordinals == key.path.ordinals && candidate.path.trackIds == key.path.trackIds &&
        candidate.ancestry == key.ancestry;
}

QueueRootPlanStatus PrepareContainerMusicQueueRootPlan(harken::Engine& engine,
    const harken::ContainerProgramViewV3& program, const QueueRootPlanRequest& request,
    ContainerPreparationContext* context, harken::EngineActionPlayScratch* scratch,
    std::span<const std::uint32_t> localPrefix, QueueRootPlan* out,
    const harken::EngineScheduleAggregateChild* plannedChild) noexcept {
    auto orderedRequest = request;
    if (context != nullptr) orderedRequest.action = context->actionQueueInitialization;
    using Status = QueueRootPlanStatus;
    if (context == nullptr || scratch == nullptr)
        return PrepareSharedQueueRootPlan(engine, program, orderedRequest, out);
    auto* parent = engine.ResolvePlayableService(context->parentService);
    if (parent == nullptr || !HasMusicScheduleAncestor(engine, *parent))
        return PrepareSharedQueueRootPlan(engine, program, orderedRequest, out);
    auto* positionOwner = MusicQueuePositionOwner(engine, *scratch);
    if (positionOwner == nullptr) return Status::CapabilityUnavailable;
    try {
        harken::EngineMusicQueuePosition key;
        key.musicFromEntry = context->musicFromEntry;
        if (!BuildMusicQueuePositionKey(engine, program, *context, localPrefix, plannedChild, key))
            return Status::CapabilityUnavailable;
        auto* owner = parent;
        while (owner != nullptr && (owner->scheduleAggregate == nullptr || owner->scheduleAggregate->music == nullptr))
            owner = engine.ResolvePlayableService(owner->parentService);
        if (owner == nullptr) return Status::CapabilityUnavailable;
        const auto same = [&](const auto& candidate) { return SameMusicQueuePosition(candidate, key); };
        const auto restore = [&](const auto& image) {
            *out = {};
            out->checkpointKey = image.checkpoint;
            out->checkpointLoaded = image.checkpointLoaded;
            out->randomQueue = program.mode == harken::ContainerModeV1::RandomQueue;
            out->randomSeed = image.seed;
            if (!PrepareSharedQueueFrontierPlan(engine, program, image.seed, out->randomQueue,
                    image.initial, &out->frontier)) return false;
            out->frontier.resetInitial = image.resetInitial;
            return true;
        };
        const auto bindIncomingFade = [&](const auto& image) {
            context->musicFromEntry = image.musicFromEntry;
            if (image.incomingFade.active == 0 || image.exhausted ||
                image.sourceOffsetFrames >= image.incomingFade.durationFrames) return true;
            const auto remaining = image.incomingFade.durationFrames - image.sourceOffsetFrames;
            if (remaining > UINT64_MAX - context->startFrame ||
                (context->scheduleTargetFade != nullptr && (context->musicQueueIncomingFade == nullptr ||
                 context->scheduleTargetFade != &context->musicQueueIncomingFade->payload))) return false;
            context->musicQueueIncomingFade = std::make_shared<harken::EngineScheduleTargetFade>();
            auto& fade = *context->musicQueueIncomingFade;
            if (!BakeTransitionFadeCurve(program, image.incomingFade, &fade.curve)) return false;
            fade.payload.kind = harken::TimelineEventKind::Envelope;
            fade.payload.envelopeDirection = harken::TimelineEnvelopeDirection::FadeIn;
            fade.payload.envelopeStartFrame = context->startFrame;
            fade.payload.envelopeEndFrame = context->startFrame + remaining;
            fade.payload.envelopeElapsedFrames = image.sourceOffsetFrames;
            fade.payload.envelopeCurve = &fade.curve;
            context->scheduleTargetFade = &fade.payload;
            return true;
        };
        auto& positions = positionOwner->storage.musicQueuePositions;
        const auto cached = std::find_if(positions.begin(), positions.end(), same);
        if (cached != positions.end()) {
            if (!restore(*cached) || !bindIncomingFade(*cached)) return Status::CapabilityUnavailable;
            context->sourceOffsetFrames = cached->sourceOffsetFrames;
            context->musicQueueExhausted = cached->exhausted;
            return ApplyQueueInitializationReset(orderedRequest, out);
        }
        auto& baselines = owner->scheduleAggregate->music->queueBaselines;
        const auto baseline = std::find_if(baselines.begin(), baselines.end(), same);
        if (baseline == baselines.end()) {
            const auto status = PrepareSharedQueueRootPlan(engine, program, orderedRequest, out);
            if (status != Status::Ok) return status;
            key.initial = out->frontier.initial;
            key.resetInitial = out->frontier.resetInitial;
            key.seed = out->randomSeed;
            key.checkpoint = out->checkpointKey;
            key.checkpointLoaded = out->checkpointLoaded;
            baselines.push_back(key);
            // Crop reconstructs history before this Action's later Reset.
            if (!restore(key)) return Status::CapabilityUnavailable;
        } else if (!restore(*baseline)) return Status::CapabilityUnavailable;
        auto crop = context->sourceOffsetFrames;
        const bool pack = scratch->packLeaseOwned || scratch->packLeaseBorrowed;
        const auto durationFor = [&](const auto& world, std::uint64_t& duration,
                                     harken::PlayableProgramKey& source, bool measure) {
            const auto* selected = out->frontier.selected;
            if (selected == nullptr) return false;
            if (selected->playable.kind == harken::PlayableKindV1::Segment) {
                const auto segment = FindSegmentSchedule(world, selected->playable);
                if (segment != nullptr && UsesMusicTimeline(world, *segment) &&
                    (segment->bounds.nominalEnd > segment->bounds.nominalStart ||
                     ReadSegmentPlayCount(world, selected->playable.stableId) != 1)) {
                    source = {};
                    return !measure || ResolveMusicSegmentDuration(world, *segment,
                        engine.config.mixRate.SampleRate(), key.musicFromEntry, duration);
                }
            }
            auto materialized = std::make_unique<MaterializedScheduleSet>();
            if (selected->playable.kind == harken::PlayableKindV1::Sound) {
                materialized->leafCount = 1;
                auto& leaf = materialized->leaves[0];
                leaf.leaf = selected->playable;
                leaf.selectedOrdinals[0] = selected->stableChildOrdinal;
                leaf.selectionCount = 1;
            } else if (selected->playable.kind == harken::PlayableKindV1::Track ||
                       selected->playable.kind == harken::PlayableKindV1::Segment) {
                const auto status = [&] {
                    if constexpr (std::is_same_v<std::decay_t<decltype(world)>, harken::PackPlaybackView>)
                        return MaterializeContainerChildSchedule(world, program, selected->stableChildOrdinal,
                            engine.config.mixRate.SampleRate(), engine.config.maxKnownScheduleLeaves,
                            harken::kSelectionPathNodeCapacity, materialized.get());
                    else return MaterializeContainerChildSchedule(world, program, selected->stableChildOrdinal,
                        engine.config.mixRate.SampleRate(), materialized.get());
                }();
                if (status != ScheduleMaterializeStatus::Ok && status != ScheduleMaterializeStatus::ZeroWork) return false;
            } else return false;
            source = {};
            const bool singleSource = (!measure || selected->playable.kind == harken::PlayableKindV1::Sound) &&
                CanContinueSameProgramQueueSource(*materialized);
            duration = materialized->hasZeroWorkCompletion ? materialized->zeroWorkCompletionOffsetFrames : 0;
            for (std::uint32_t index = 0; index < materialized->leafCount; ++index) {
                const auto& leaf = materialized->leaves[index];
                auto ordinals = key.path.ordinals;
                auto tracks = key.path.trackIds;
                ordinals.insert(ordinals.end(), leaf.selectedOrdinals.begin(), leaf.selectedOrdinals.begin() + leaf.selectionCount);
                tracks.insert(tracks.end(), leaf.pathTrackIds.begin(), leaf.pathTrackIds.begin() + leaf.selectionCount);
                if (engine.playablePropertyCutScratch.Resolve(world, key.path.propertyRoot, ordinals.data(),
                        static_cast<std::uint32_t>(ordinals.size()), tracks.data()) != harken::ResolvedPlayablePropertyCutStatusV1::Ok)
                    return false;
                if (singleSource) {
                    const auto& resolved = engine.playablePropertyCutScratch.View().leaf;
                    source.kind = harken::PlayableKindV1::Sound;
                    source.stableId = resolved.stableId;
                    source.world = request.worldGeneration;
                    source.runtimeSemanticFingerprint = resolved.expectedProgramSemanticFingerprint;
                }
                if (!measure) continue;
                harken::CapturedTimelineVoiceInstall captured;
                if (CaptureTimelineVoiceInstallFromCut(engine, engine.playablePropertyCutScratch.View(),
                        pack ? &scratch->packLease : nullptr, false, {}, &captured) != harken::PlayableStartStatus::Accepted) return false;
                const auto facts = CompletionFactsForVoice(engine, captured.Input(),
                    pack ? harken::PCMView{} : engine.registry.Lookup(captured.Facts().soundId));
                std::uint64_t length = 0;
                if (facts.loopCount == 0) length = UINT64_MAX;
                else if (harken::ResolveFixedSourceDuration(facts, &length) != harken::CompletionPredictability::KnownFinite)
                    return false;
                length = std::min(length, leaf.endOffsetFrames - leaf.startOffsetFrames);
                if (length > UINT64_MAX - leaf.startOffsetFrames) duration = UINT64_MAX;
                else duration = std::max(duration, leaf.startOffsetFrames + length);
            }
            return true;
        };
        harken::PlayableProgramKey source{};
        std::uint64_t duration = 0;
        bool measured = false;
        while (crop != 0) {
            if (!measured && !(pack ? durationFor(scratch->packPlaybackView, duration, source, true)
                                   : durationFor(context->world, duration, source, true)))
                return Status::CapabilityUnavailable;
            measured = true;
            if (crop < duration) break;
            if (out->frontier.status != harken::QueueSequenceStepStatus::Successor) {
                crop -= duration;
                key.exhausted = true;
                break;
            }
            const auto* currentChild = out->frontier.selected;
            const auto* nextChild = FindQueueChild(program, out->frontier.next.currentChildOrdinal);
            const harken::TransitionRuleViewV1* rule = nullptr;
            if (program.transitionProgramIndex != UINT32_MAX) {
                if (nextChild == nullptr) return Status::CapabilityUnavailable;
                if (pack) {
                    const auto* transition = scratch->packPlaybackView.ResolveTransition(program.containerStableId);
                    if (transition != nullptr) rule = harken::ResolveTransitionRuleV1(*transition,
                        currentChild->playable, nextChild->playable);
                } else rule = ResolveBasicTransitionRule(context->world,
                    program, currentChild->playable, nextChild->playable);
                if (rule == nullptr || rule->sourceExit != harken::TransitionSourceExitV1::NaturalEnd ||
                    (rule->sourceFade.active != 0 && rule->sourceFade.durationFrames > duration))
                    return Status::CapabilityUnavailable;
            }
            if (duration == 0 && program.queueCycle != harken::QueueCycleV1::Once)
                return Status::CapabilityUnavailable;
            const auto reset = out->frontier.resetInitial;
            const auto current = out->frontier.initial;
            const auto next = out->frontier.next;
            if (!PrepareSharedQueueFrontierPlan(engine, program, out->randomSeed, out->randomQueue, next, &out->frontier))
                return Status::CapabilityUnavailable;
            out->frontier.resetInitial = reset;
            harken::PlayableProgramKey target{};
            std::uint64_t ignored = 0;
            if (!(pack ? durationFor(scratch->packPlaybackView, ignored, target, false)
                       : durationFor(context->world, ignored, target, false))) return Status::CapabilityUnavailable;
            // Consecutive aliases keep the original Source, including its duration and properties.
            if (source.stableId != VnObjectId{} && target.stableId != VnObjectId{} &&
                harken::SamePlayableProgramKey(source, target) && !harken::QueueSuccessorRestartsCycle(current, next))
                continue;
            crop -= duration;
            key.musicFromEntry = rule != nullptr &&
                rule->targetEntry == harken::TransitionTargetEntryV1::FromEntryMarker;
            key.incomingFade = rule != nullptr ? rule->targetFade : harken::TransitionFadeV1{};
            measured = false;
        }
        key.initial = out->frontier.initial;
        key.resetInitial = out->frontier.resetInitial;
        key.seed = out->randomSeed;
        key.checkpoint = out->checkpointKey;
        key.checkpointLoaded = out->checkpointLoaded;
        key.sourceOffsetFrames = crop;
        context->musicQueueExhausted = key.exhausted;
        if (!bindIncomingFade(key)) return Status::CapabilityUnavailable;
        positions.push_back(std::move(key));
        context->sourceOffsetFrames = crop;
        return ApplyQueueInitializationReset(orderedRequest, out);
    } catch (const std::bad_alloc&) { harken::detail::RecordCurrentLogicAllocFailure(harken::detail::LogicAllocSite::EngineStorage);
        context->result = VN_BACKPRESSURE;
        return Status::Capacity;
    }
}

void RecordDirectTraversalFailure(ContainerPreparationContext& context,
    const ContainerTraversalStep& traversal) noexcept {
    if (context.directFailure == nullptr) return;
    *context.directFailure = traversal.status == ContainerTraversalStatus::UnknownProgram ||
            traversal.status == ContainerTraversalStatus::ChildResolutionFailed
        ? harken::PlayableStartStatus::UnknownPlayable
        : traversal.status == ContainerTraversalStatus::SelectionFailed &&
            traversal.selectionStatus == harken::SelectionMemoryStatusV1::Capacity
        ? harken::PlayableStartStatus::Capacity
        : traversal.status == ContainerTraversalStatus::UnsupportedMode
        ? harken::PlayableStartStatus::CapabilityUnavailable : harken::PlayableStartStatus::InvalidInput;
}

bool AdmitDirectQueueFrontier(ContainerPreparationContext& context,
    harken::EngineActionPlayScratch& scratch, const SharedInitialFrontier& frontier) noexcept {
    if (!context.directRoot || frontier.dynamicSchedule) return true;
    context.directQueueSignalOnlyNoOverlap = frontier.signalOnlyNoOverlap;
    auto& engine = *context.engine;
    auto frame = context.admittedImmediateFrame;
    if (!frontier.signalOnlyNoOverlap && frontier.schedule.leafCount <= 1u &&
        frontier.queue.frontier.status == harken::QueueSequenceStepStatus::Successor) {
        const auto block = static_cast<std::uint64_t>(engine.config.blockFrames);
        const auto period = static_cast<std::uint64_t>(engine.config.mixRate.SampleRate() / 50u);
        const auto lead = std::max<std::uint64_t>(std::max(1u, engine.timelinePool.PublishLeadQuanta()),
            (period + block - 1u) / block + 1u) + 2u;
        const auto observed = engine.mixer.BlocksRendered();
        if (observed > UINT64_MAX - lead || observed + lead > UINT64_MAX / block) {
            context.result = VN_BACKPRESSURE;
            return false;
        }
        frame = std::max(frame, (observed + lead) * block);
    }
    context.startFrame = frame;
    context.originalReadFrame = frame;
    scratch.storage.initialSelection.executeFrame = frame;
    return true;
}

bool CheckDirectVariableControlInputs(ContainerPreparationContext& context,
    const SharedVariableControlDecisionPlan& decision) noexcept {
    if (!context.directRoot) return true;
    auto& engine = *context.engine;
    if (context.world.generation != engine.variables.CurrentWorldGeneration()) {
        context.result = VN_CAPABILITY_UNAVAILABLE;
        return false;
    }
    if (engine.variables.HasPendingBankWrite(context.emitter,
            decision.uniqueVariableIds.data(), decision.uniqueVariableCount)) {
        context.result = VN_BACKPRESSURE;
        return false;
    }
    return true;
}

bool BeginInitialQueueEntryDomain(ContainerPreparationContext& context,
    harken::EngineActionPlayScratch& scratch) noexcept {
    if (!scratch.initialForestPublication) return true;
    if (context.engine == nullptr) return false;
    if (scratch.initialExternalAdmission.Valid())
        return context.initialAdmissionMemberCursor != nullptr &&
            SameCanonicalDecision(scratch.initialExternalAdmission.decision, context.initialAdmissionGroup.decision) &&
            !scratch.initialNativeForestOwner.Valid() && !scratch.queueSignalEntryOwner.Valid();
    auto& engine = *context.engine;
    const auto contextOwner = context.initialNativeForestOwner.Valid()
        ? context.initialNativeForestOwner : context.queueSignalEntryOwner;
    const auto scratchOwner = scratch.initialNativeForestOwner.Valid()
        ? scratch.initialNativeForestOwner : scratch.queueSignalEntryOwner;
    auto* root = ResolveInitialNativeQueueForest(engine, scratch);
    if (root == nullptr || !contextOwner.Valid() || contextOwner.slot != scratchOwner.slot ||
        contextOwner.generation != scratchOwner.generation) return false;
    if (IsInitialQueueRootForest(engine, *root) ||
        (&scratch == root && !root->nativeEntryForestRoot)) return true;
    scratch.nativeEntryDomain = true;
    context.initialAdmissionGroup = {};
    context.initialAdmissionMemberCursor = nullptr;
    context.initialForestReadCutOwner = &scratch.storage;
    context.originalReadFrame = context.startFrame;
    scratch.initialReadCutOwner = {engine.actionPlayStorage.IndexOf(scratch.storage), scratch.storage.generation};
    return true;
}

template <typename World>
bool PlanMusicOrdinaryWindow(ContainerPreparationContext&, harken::EngineActionPlayScratch&,
    const harken::PlayableExecutionAuthority&, const World&, const harken::PlayableRefV1&,
    const harken::EngineScheduleChildPropertyContext&, std::uint64_t&, std::uint64_t, std::uint64_t,
    std::unique_ptr<harken::EngineScheduleAggregateState>&, std::uint32_t = 0, bool = false, bool* = nullptr) noexcept;

// A wholly skipped, non-cadenced controller needs no published native instance.
// Partial or unbounded children retain their actual VC consumer and crop.
template <typename World>
bool ConsumeCompletedMusicVariableCrop(ContainerPreparationContext& context,
    harken::EngineActionPlayScratch& producer, const World& world,
    const harken::ContainerProgramViewV3& program, const harken::EngineScheduleAggregateChild& child,
    std::uint64_t& crop, bool& consumed) {
    consumed = false;
    if (crop == 0 || (program.discreteRowCount != 0 && program.discreteTiming != 0) ||
        (program.continuousRowCount != 0 && program.continuousAxisCount != 0 && program.continuousTiming != 0) ||
        ReadPlayableLoopCount(world, program.containerStableId) != 1) return true;
    auto& engine = *context.engine;
    SharedVariableControlDecisionPlan decision{};
    if (CollectSharedVariableControlInputs(program, &decision) != harken::GridEvaluationStatus::Ok) return false;
    if (context.initialForestReadCutOwner == nullptr) context.initialForestReadCutOwner = &producer.storage;
    ScopedActionVariableReadCut initialVariables{engine.variables};
    if (!BorrowInitialForestReadCut(context, initialVariables)) { context.result = VN_BACKPRESSURE; return false; }
    const auto reader = engine.variables.ReadCutReader(initialVariables.ref);
    std::array<float, 64> values{};
    for (std::uint32_t index = 0; index < decision.variableCount; ++index)
        if (reader.Read(decision.variableIds[index], &values[index]) != harken::VariableReadCutValueStatus::Value) {
            context.result = VN_BACKPRESSURE;
            return false;
        }
    if (PrepareSharedVariableControlDecision(engine, world, program, values.data(), decision.variableCount, &decision) !=
        harken::GridEvaluationStatus::Ok) return false;
    if (!decision.discreteMatched && decision.weightCount == 0) return true;
    std::uint64_t duration = 0;
    const bool pack = producer.packLeaseOwned || producer.packLeaseBorrowed;
    const auto firstOperation = producer.storage.musicSelection.count;
    const auto restoreSelections = [&]() noexcept {
        auto& choices = producer.storage.musicSelection;
        for (auto index = choices.prepared.size(); index-- > firstOperation;)
            if (choices.prepared[index].Valid() && engine.selectionMemory.CancelPreparedPlay(&choices.prepared[index]) !=
                    harken::SelectionMemoryStatusV1::Ok) { engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE); return false; }
        choices.count = firstOperation;
        choices.prepared.resize(firstOperation);
        choices.ordinals.resize(firstOperation);
        choices.frames.resize(firstOperation);
        return true;
    };
    bool preparationFailed = false;
    const auto measure = [&](std::uint32_t ordinal) {
        const auto* selected = FindQueueChild(program, ordinal);
        if (selected == nullptr) return false;
        if (selected->playable.kind == harken::PlayableKindV1::Container) {
            const auto authority = pack ? harken::PlayableExecutionAuthority::Pack(producer.packPlaybackView)
                : context.WorldAuthority();
            if (!IsOrdinarySoundTree(authority, world, selected->playable, 0, true)) return false;
            auto prefix = child.properties;
            prefix.ordinals.push_back(ordinal);
            prefix.trackIds.push_back({});
            prefix.typedPrefix.push_back(MakeContainerSelectionPathNode(program.containerStableId, ordinal));
            auto localCrop = crop;
            auto probe = context;
            bool unknown = false;
            std::unique_ptr<harken::EngineScheduleAggregateState> plan;
            if (!PlanMusicOrdinaryWindow(probe, producer, authority, world, selected->playable, prefix,
                    localCrop, 1, UINT64_MAX, plan, 0, false, &unknown)) {
                if (!unknown) { context.result = probe.result; preparationFailed = true; }
                return false;
            }
            context.initialForestReadCutOwner = probe.initialForestReadCutOwner;
            if (plan == nullptr || !plan->children.empty() || plan->ordinary == nullptr || !plan->ordinary->exhausted)
                return false;
            duration = std::max(duration, crop - localCrop);
            return true;
        }
        if (selected->playable.kind == harken::PlayableKindV1::Segment) {
            const auto segment = FindSegmentSchedule(world, selected->playable);
            const auto count = ReadSegmentPlayCount(world, selected->playable.stableId);
            if (segment != nullptr && UsesMusicTimeline(world, *segment) &&
                (segment->bounds.nominalEnd > segment->bounds.nominalStart || count != 1)) {
                if (count == 0) return false;
                std::uint64_t length = 0;
                if (!ResolveMusicSegmentDuration(world, *segment, engine.config.mixRate.SampleRate(),
                        context.musicFromEntry, length)) return false;
                duration = std::max(duration, length);
                return true;
            }
        }
        // Static schedules preserve their authored silence and actual leaf paths.
        // Dynamic choices remain with their native consumer.
        auto materialized = std::make_unique<MaterializedScheduleSet>();
        const auto status = [&] {
            if constexpr (std::is_same_v<World, harken::PackPlaybackView>)
                return MaterializeContainerChildSchedule(world, program, ordinal,
                    engine.config.mixRate.SampleRate(), engine.config.maxKnownScheduleLeaves,
                    harken::kSelectionPathNodeCapacity, materialized.get());
            else return MaterializeContainerChildSchedule(world, program, ordinal,
                engine.config.mixRate.SampleRate(), materialized.get());
        }();
        if (status != ScheduleMaterializeStatus::Ok && status != ScheduleMaterializeStatus::ZeroWork) return false;
        if (materialized->hasZeroWorkCompletion)
            duration = std::max(duration, materialized->zeroWorkCompletionOffsetFrames);
        for (std::uint32_t index = 0; index < materialized->leafCount; ++index) {
            const auto& leaf = materialized->leaves[index];
            auto ordinals = child.properties.ordinals;
            auto tracks = child.properties.trackIds;
            ordinals.insert(ordinals.end(), leaf.selectedOrdinals.begin(), leaf.selectedOrdinals.begin() + leaf.selectionCount);
            tracks.insert(tracks.end(), leaf.pathTrackIds.begin(), leaf.pathTrackIds.begin() + leaf.selectionCount);
            if (engine.playablePropertyCutScratch.Resolve(world, child.properties.propertyRoot, ordinals.data(),
                    static_cast<std::uint32_t>(ordinals.size()), tracks.data()) != harken::ResolvedPlayablePropertyCutStatusV1::Ok)
                return false;
            harken::CapturedTimelineVoiceInstall captured;
            if (CaptureTimelineVoiceInstallFromCut(engine, engine.playablePropertyCutScratch.View(),
                    pack ? &producer.packLease : nullptr, false, {}, &captured) != harken::PlayableStartStatus::Accepted) return false;
            auto facts = CompletionFactsForVoice(engine, captured.Input(),
                pack ? harken::PCMView{} : engine.registry.Lookup(captured.Facts().soundId));
            if (!facts.pitchFixed) {
                float cents = 0.0f;
                bool changed = false;
                if (!engine.params.TryResolveInitialPitch(captured.Facts().pitchRatio, captured.Input().bindings,
                        reader, &cents, &changed)) return false;
                facts.pitchFixed = true;
                const auto ratio = changed ? WireRatioFromCents(cents) : captured.Facts().pitchRatio;
                facts.resolvedSourceRatio = ratio * (static_cast<double>(facts.sourceRate) / facts.mixRate);
            }
            std::uint64_t length = UINT64_MAX;
            if (facts.loopCount != 0 && harken::ResolveFixedSourceDuration(facts, &length) !=
                    harken::CompletionPredictability::KnownFinite) return false;
            if (length != UINT64_MAX)
                length = length > leaf.sourceOutputOffsetFrames ? length - leaf.sourceOutputOffsetFrames : 0;
            length = std::min(length, leaf.endOffsetFrames - leaf.startOffsetFrames);
            if (length == UINT64_MAX || length > UINT64_MAX - leaf.startOffsetFrames) return false;
            duration = std::max(duration, leaf.startOffsetFrames + length);
        }
        return true;
    };
    if (decision.discreteMatched && !measure(decision.discrete.childStableOrdinal))
        return restoreSelections() && !preparationFailed;
    for (std::uint32_t index = 0; index < decision.weightCount; ++index)
        if (!measure(decision.weights[index].childStableOrdinal)) return restoreSelections() && !preparationFailed;
    if (crop >= duration) {
        crop -= duration;
        consumed = true;
    } else if (!restoreSelections()) return false;
    return true;
}

// Plan only the cropped prefix and the current publication window. Every real
// choice remains in the original pending producer, including inaudible choices.
template <typename World>
bool PlanMusicOrdinaryWindow(ContainerPreparationContext& context, harken::EngineActionPlayScratch& producer,
    const harken::PlayableExecutionAuthority& authority, const World& world,
    const harken::PlayableRefV1& root, const harken::EngineScheduleChildPropertyContext& prefix,
    std::uint64_t& crop, std::uint64_t horizon, std::uint64_t limit,
    std::unique_ptr<harken::EngineScheduleAggregateState>& result,
    std::uint32_t previousSelections, bool oneSelection,
    bool* durationUnknown) noexcept {
    auto& engine = *context.engine;
    auto& operations = producer.storage.musicSelection;
    const auto& selection = producer.storage.initialSelection;
    const harken::ContainerProgramViewV3* program = nullptr;
    if (prefix.typedPrefix.size() >= harken::kSelectionPathNodeCapacity ||
        !ResolveSharedContainerProgram(authority, world, root, &program) || program == nullptr ||
        (program->mode != harken::ContainerModeV1::Random && program->mode != harken::ContainerModeV1::Sequence)) {
        context.result = VN_CAPABILITY_UNAVAILABLE;
        return false;
    }
    try {
        auto plan = std::make_unique<harken::EngineScheduleAggregateState>();
        plan->ordinary = std::make_unique<harken::EngineOrdinaryScheduleState>();
        auto& cursor = *plan->ordinary;
        const bool directInitial = context.directRoot && oneSelection && previousSelections == 0 &&
            selection.preparation.mode == harken::EngineSelectionPreparationMode::Legacy;
        ScheduleContainerPreparationOperations direct{context, engine};
        direct.activeScratch = &producer;
        using DirectOwner = harken::EngineActionPlayScratch::PreparedDirectSelectionOwnerContext;
        const auto cancelUnaccepted = [&](DirectOwner* owner) noexcept {
            if (!CancelPreparedDirectSelectionOwner(owner))
                engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
        };
        std::unique_ptr<DirectOwner, decltype(cancelUnaccepted)> unaccepted(nullptr, cancelUnaccepted);
        cursor.prefix = prefix;
        cursor.callerSeed = selection.identity.callerSeed;
        cursor.acceptedPostOrdinal = selection.identity.acceptedPostOrdinal;
        cursor.loopLimit = ReadPlayableLoopCount(world, program->containerStableId);
        cursor.plannedSelections = previousSelections;
        cursor.mode = static_cast<std::uint8_t>(program->mode);
        cursor.inheritedEndOffsetFrames = limit;
        while (cursor.nextOffsetFrames < horizon && cursor.nextOffsetFrames < limit &&
            (cursor.loopLimit == 0 || cursor.plannedSelections < cursor.loopLimit)) {
            if (!directInitial && !operations.PrepareNext()) { context.result = VN_BACKPRESSURE; return false; }
            ContainerTraversalRequest request{};
            request.worldGeneration = selection.identity.world;
            request.worldSemanticFingerprint = selection.identity.worldSemanticFingerprint;
            request.rootStableId = selection.identity.rootStableId;
            request.emitter = context.emitter;
            request.callerSeed = selection.identity.callerSeed;
            request.acceptedPostOrdinal = selection.identity.acceptedPostOrdinal;
            request.pathCount = static_cast<std::uint32_t>(prefix.typedPrefix.size());
            request.path = prefix.typedPrefix.data();
            request.occurrenceOrdinal = prefix.typedPrefix.empty() ? 0 : prefix.typedPrefix.back().childOrdinal;
            request.ticket = selection.identity.ticket;
            request.eventIndex = selection.identity.eventBegin;
            request.operationIndex = operations.count;
            if (selection.identity.perOperationFrames && cursor.nextOffsetFrames > UINT64_MAX - context.startFrame)
                return false;
            request.executeFrame = selection.identity.perOperationFrames
                ? context.startFrame + cursor.nextOffsetFrames : selection.executeFrame;

            request.loopIteration = cursor.plannedSelections;
            request.ownership = ContainerTraversalOwnership::PreparedToken;
            request.prepared = directInitial ? nullptr : &operations.prepared[operations.count];
            request.preparation = selection.preparation;
            if (directInitial) {
                if (!direct.DecorateTraversal(request)) return false;
                unaccepted.reset(&producer.directSelectionOwnerContexts[producer.directSelectionOwnerCount]);
            } else {
                operations.frames[operations.count] = request.executeFrame;
                request.materializedOrdinal = &operations.ordinals[operations.count];
            }
            auto step = ClassifySharedContainerTraversalStep(engine, authority, world, root);
            if (step.status != ContainerTraversalStatus::Ok || step.mode != ContainerTraversalMode::Selection) {
                context.result = VN_CAPABILITY_UNAVAILABLE;
                return false;
            }
            step = PrepareSharedContainerSelectionStep(engine, authority, world, step, request);
            if (step.status == ContainerTraversalStatus::SelectionFailed &&
                step.selectionStatus == harken::SelectionMemoryStatusV1::SequenceComplete) {
                operations.prepared.resize(operations.count);
                operations.ordinals.resize(operations.count);
                operations.frames.resize(operations.count);
                cursor.exhausted = true;
                break;
            }
            if (step.status != ContainerTraversalStatus::Ok) {
                context.result = step.selectionStatus == harken::SelectionMemoryStatusV1::Capacity
                    ? VN_BACKPRESSURE : VN_CAPABILITY_UNAVAILABLE;
                return false;
            }
            if (!directInitial) ++operations.count;
            if (cursor.plannedSelections == UINT32_MAX) { context.result = VN_CAPABILITY_UNAVAILABLE; return false; }
            harken::EngineScheduleAggregateChild child;
            child.content = step.canonicalChild;
            child.stableLeafOrdinal = step.selectedChildOrdinal;
            child.loopIteration = cursor.plannedSelections++;
            child.properties = prefix;
            child.properties.ordinals.push_back(step.selectedChildOrdinal);
            child.properties.trackIds.push_back({});
            child.properties.typedPrefix.push_back(step.pathNode);
            child.startOffsetFrames = cursor.nextOffsetFrames;
            child.endOffsetFrames = limit;
            std::uint64_t remaining = UINT64_MAX;
            if (child.content.kind == harken::PlayableKindV1::Sound) {
                const auto cut = engine.playablePropertyCutScratch.Resolve(world, prefix.propertyRoot,
                    child.properties.ordinals.data(), static_cast<std::uint32_t>(child.properties.ordinals.size()),
                    child.properties.trackIds.data());
                harken::CapturedTimelineVoiceInstall captured;
                const bool pack = producer.packLeaseOwned || producer.packLeaseBorrowed;
                if (cut != harken::ResolvedPlayablePropertyCutStatusV1::Ok ||
                    CaptureTimelineVoiceInstallFromCut(engine, engine.playablePropertyCutScratch.View(),
                        pack ? &producer.packLease : nullptr, false, {}, &captured) != harken::PlayableStartStatus::Accepted) {
                    context.result = VN_CAPABILITY_UNAVAILABLE;
                    return false;
                }
                auto facts = CompletionFactsForVoice(engine, captured.Input(),
                    pack ? harken::PCMView{} : engine.registry.Lookup(captured.Facts().soundId));
                const bool dynamicPitch = !facts.pitchFixed;
                if (dynamicPitch) {
                    if (context.initialForestReadCutOwner == nullptr)
                        context.initialForestReadCutOwner = &producer.storage;
                    ScopedActionVariableReadCut initialVariables{engine.variables};
                    float cents = 0.0f;
                    bool changed = false;
                    if (!BorrowInitialForestReadCut(context, initialVariables) ||
                        !engine.params.TryResolveInitialPitch(captured.Facts().pitchRatio, captured.Input().bindings,
                            engine.variables.ReadCutReader(initialVariables.ref), &cents, &changed)) {
                        context.result = VN_BACKPRESSURE;
                        return false;
                    }
                    // Only the skipped prefix uses these immutable initial inputs.
                    // The audible Source retains its dynamic completion contract.
                    facts.pitchFixed = true;
                    const double initialRatio = changed ? WireRatioFromCents(cents) : captured.Facts().pitchRatio;
                    facts.resolvedSourceRatio = initialRatio * (static_cast<double>(facts.sourceRate) / facts.mixRate);
                }
                std::uint64_t duration = UINT64_MAX;
                if (facts.loopCount != 0 && harken::ResolveFixedSourceDuration(facts, &duration) !=
                        harken::CompletionPredictability::KnownFinite) {
                    if (durationUnknown != nullptr) *durationUnknown = true;
                    context.result = VN_CAPABILITY_UNAVAILABLE;
                    return false;
                }
                if (duration != UINT64_MAX && crop >= duration) { crop -= duration; continue; }
                child.sourceOffsetFrames = crop;
                remaining = duration == UINT64_MAX ? UINT64_MAX : duration - crop;
                crop = 0;
                cursor.awaitingChildEnd = dynamicPitch;
            } else {
                const harken::ContainerProgramViewV3* nestedProgram = nullptr;
                if (child.content.kind != harken::PlayableKindV1::Container ||
                    !ResolveSharedContainerProgram(authority, world, child.content, &nestedProgram) || nestedProgram == nullptr) {
                    context.result = VN_CAPABILITY_UNAVAILABLE;
                    return false;
                }
                const bool ordinary = nestedProgram->mode == harken::ContainerModeV1::Random ||
                    nestedProgram->mode == harken::ContainerModeV1::Sequence;
                if (!ordinary) {
                    // Known Sound prefixes have already consumed their own crop.
                    // The native child resolves the remaining local offset itself.
                    if (nestedProgram->mode != harken::ContainerModeV1::SequenceQueue &&
                        nestedProgram->mode != harken::ContainerModeV1::RandomQueue &&
                        nestedProgram->mode != harken::ContainerModeV1::VariableControl) {
                        context.result = VN_CAPABILITY_UNAVAILABLE;
                        return false;
                    }
                    if (crop != 0 && nestedProgram->mode == harken::ContainerModeV1::VariableControl) {
                        bool consumed = false;
                        if (!ConsumeCompletedMusicVariableCrop(context, producer, world, *nestedProgram, child, crop, consumed))
                            return false;
                        if (consumed) continue;
                    }
                    if (crop != 0 && nestedProgram->mode != harken::ContainerModeV1::VariableControl) {
                        auto queueContext = context;
                        queueContext.root = child.content;
                        queueContext.propertyRoot = child.properties.propertyRoot;
                        queueContext.prefixOrdinals = child.properties.ordinals;
                        queueContext.prefixTrackIds = child.properties.trackIds;
                        queueContext.typedPrefix = child.properties.typedPrefix;
                        queueContext.sourceOffsetFrames = crop;
                        const bool pack = producer.packLeaseOwned || producer.packLeaseBorrowed;
                        const QueueRootPlanRequest input{
                            pack ? producer.packLease.compositeGeneration : context.world.generation,
                            pack ? producer.packPlaybackView.WorldSemanticFingerprint() : context.world.identity.runtimeSemanticFingerprint,
                            child.content.stableId, context.emitter, context.callerSeed,
                            selection.identity.ticket};
                        QueueRootPlan queue{};
                        const auto status = PrepareContainerMusicQueueRootPlan(engine, *nestedProgram, input,
                            &queueContext, &producer, {}, &queue, &child);
                        if (status != QueueRootPlanStatus::Ok) {
                            context.result = status == QueueRootPlanStatus::Capacity ? VN_BACKPRESSURE : VN_CAPABILITY_UNAVAILABLE;
                            return false;
                        }
                        crop = queueContext.sourceOffsetFrames;
                        if (queueContext.musicQueueExhausted) continue;
                    }
                    child.sourceOffsetFrames = crop;
                    crop = 0;
                    cursor.awaitingChildEnd = true;
                } else {
                if (cursor.nextOffsetFrames > UINT64_MAX - context.startFrame) return false;
                auto nestedContext = context;
                nestedContext.startFrame += cursor.nextOffsetFrames;
                if (!PlanMusicOrdinaryWindow(nestedContext, producer, authority, world, child.content, child.properties,
                    crop, horizon - cursor.nextOffsetFrames, limit - cursor.nextOffsetFrames, child.preparedOrdinary,
                    0, false, durationUnknown)) return false;
                context.initialForestReadCutOwner = nestedContext.initialForestReadCutOwner;
                const auto& nested = *child.preparedOrdinary->ordinary;
                if (child.preparedOrdinary->children.empty() && nested.exhausted) continue;
                if (nested.exhausted) remaining = nested.nextOffsetFrames;
                else cursor.awaitingChildEnd = true;
                }
            }
            plan->children.push_back(std::move(child));
            if (cursor.awaitingChildEnd) break;
            cursor.nextOffsetFrames = remaining > limit - cursor.nextOffsetFrames
                ? limit : cursor.nextOffsetFrames + remaining;
            if (oneSelection) break;
        }
        cursor.tail = plan->children.empty() ? nullptr : &plan->children.back();
        cursor.exhausted = cursor.exhausted || (!cursor.awaitingChildEnd &&
            ((cursor.loopLimit != 0 && cursor.plannedSelections == cursor.loopLimit) ||
             cursor.nextOffsetFrames >= limit || cursor.nextOffsetFrames == UINT64_MAX));
        if (plan->children.empty()) {
            plan->hasZeroWorkCompletion = true;
            plan->zeroWorkCompletionOffsetFrames = 0;
        }
        if (unaccepted != nullptr && unaccepted->delta) {
            if (!direct.AcceptSelection(producer)) {
                --producer.directSelectionOwnerCount;
                return false;
            }
            (void)unaccepted.release();
        }
        result = std::move(plan);
        return true;
    } catch (const std::bad_alloc&) { harken::detail::RecordCurrentLogicAllocFailure(harken::detail::LogicAllocSite::EngineStorage); context.result = VN_BACKPRESSURE; return false; }
}

bool PrepareScheduleContainerExecution(ContainerPreparationContext& context,
    harken::EngineActionPlayScratch& scratch) noexcept {
    if (context.engine == nullptr || (!context.directRoot && (context.parentInstance == 0 || context.parentEpoch == 0)) ||
        context.root.kind != harken::PlayableKindV1::Container ||
        !context.originalReadFrame.has_value() ||
        context.prefixOrdinals.size() != context.prefixTrackIds.size() ||
        context.typedPrefix.size() != context.prefixOrdinals.size()) {
        context.result = VN_INVALID_ARG;
        return false;
    }
    ScheduleContainerPreparationOperations operations{context, *context.engine};
    operations.activeScratch = &scratch;
    auto* parent = operations.Parent();
    if (!operations.HasPreparationAuthority(&scratch)) { context.result = VN_REVISION_CONFLICT; return false; }
    if (parent != nullptr && parent->Invocation().packLease.leaseToken != 0) {
        if (scratch.packLeaseOwned || (scratch.packLease.leaseToken != 0 &&
            !context.engine->SameOriginalPackLease(scratch.packLease, parent->Invocation().packLease))) {
            context.result = VN_REVISION_CONFLICT;
            return false;
        }
        scratch.packLeaseOwned = false;
        scratch.packLeaseBorrowed = true;
        scratch.packLease = parent->Invocation().packLease;
        scratch.packPlaybackView = parent->Invocation().packPlaybackView;
    }
    if (context.prepareMixedTerminal == nullptr) context.prepareMixedTerminal = PrepareContainerMixedScheduleTerminal;
    context.allowImmediateLane = false;
    context.initialVcUsesImmediateLane = false;
    context.multiVariableControlImmediateLane = false;
    context.multiVariableControlPendingSelection = false;
    if (scratch.storage.scheduleAggregatePlan != nullptr && scratch.storage.scheduleAggregatePlan->ordinary != nullptr) {
        const bool prepared = PrepareMixedScheduleExecution(context, scratch);
        if (!prepared) (void)operations.Release(&scratch);
        return prepared;
    }
    const bool pack = scratch.packLeaseOwned || scratch.packLeaseBorrowed;
    const auto authority = pack ? harken::PlayableExecutionAuthority::Pack(scratch.packPlaybackView) : context.WorldAuthority();
    const harken::ContainerProgramViewV3* directProgram = nullptr;
    const auto isDirectSoundLoop = [&]() noexcept {
        if (!context.directRoot || context.worldAuthority != harken::PlayableExecutionAuthorityKind::CurrentWorld)
            return false;
        return ResolveSharedContainerProgram(authority, context.world, context.root, &directProgram) &&
            directProgram != nullptr && (directProgram->mode == harken::ContainerModeV1::Random ||
                directProgram->mode == harken::ContainerModeV1::Sequence) &&
            ReadPlayableLoopCount(context.world, context.root.stableId) != 1 &&
            std::all_of(directProgram->children, directProgram->children + directProgram->childCount,
                [](const auto& child) { return child.playable.kind == harken::PlayableKindV1::Sound; });
    };
    const bool musicSelection = parent != nullptr && HasMusicScheduleAncestor(*context.engine, *parent) &&
        (pack ? IsOrdinarySoundTree(authority, scratch.packPlaybackView, context.root) ||
                    IsMixedOrdinaryNativeTree(authority, scratch.packPlaybackView, context.root)
              : IsOrdinarySoundTree(authority, context.world, context.root) ||
                    IsMixedOrdinaryNativeTree(authority, context.world, context.root));
    const bool directSoundLoop = !musicSelection && isDirectSoundLoop();
    if (musicSelection || directSoundLoop) {
        auto& engine = *context.engine;
        auto& selection = scratch.storage.initialSelection;
        const bool bound = operations.BindSelection(scratch, context.root,
            pack ? scratch.packPlaybackView.CompositeGeneration() : context.world.generation,
            pack ? scratch.packPlaybackView.WorldSemanticFingerprint() : context.world.identity.runtimeSemanticFingerprint);
        if (!bound || !operations.SealPrefix(scratch, nullptr, 0)) {
            context.result = VN_REVISION_CONFLICT;
            (void)operations.Release(&scratch);
            return false;
        }
        auto* producer = scratch.storage.selectionProducer.Valid() ? ResolveSelectionProducer(engine, scratch) : &scratch;
        if (producer == nullptr) return false;
        if (producer == &scratch) {
            selection.identity.eventCount = 1;
            selection.identity.operationIndexed = true;
            selection.identity.perOperationFrames = true;
            if (!directSoundLoop) {
                selection.preparation.mode = harken::EngineSelectionPreparationMode::PendingInitial;
                scratch.storage.musicSelection.enabled = true;
            }
        }
        const auto firstOperation = producer->storage.musicSelection.count;
        const auto block = static_cast<std::uint64_t>(engine.config.blockFrames);
        const auto earliest = QueueEarliestContinuationFrame(engine);
        bool prepared = block != 0 && context.startFrame <= UINT64_MAX - block && earliest <= UINT64_MAX - block;
        bool durationUnknown = false;
        try {
            harken::EngineScheduleChildPropertyContext prefix;
            prefix.propertyRoot = context.propertyRoot;
            prefix.ordinals.assign(context.prefixOrdinals.begin(), context.prefixOrdinals.end());
            prefix.trackIds.assign(context.prefixTrackIds.begin(), context.prefixTrackIds.end());
            prefix.typedPrefix.assign(context.typedPrefix.begin(), context.typedPrefix.end());
            auto crop = context.sourceOffsetFrames;
            const auto horizon = prepared ? std::max(context.startFrame + block, earliest + block) - context.startFrame : 0;
            const auto limit = context.endFrame == UINT64_MAX ? UINT64_MAX : context.endFrame > context.startFrame
                ? context.endFrame - context.startFrame : 0;
            prepared = prepared && (pack
                ? PlanMusicOrdinaryWindow(context, *producer, authority, scratch.packPlaybackView, context.root, prefix,
                    crop, horizon, limit, scratch.storage.scheduleAggregatePlan, 0, false, &durationUnknown)
                : PlanMusicOrdinaryWindow(context, *producer, authority, context.world, context.root, prefix,
                    crop, horizon, limit, scratch.storage.scheduleAggregatePlan, 0, directSoundLoop, &durationUnknown));
            if (prepared) {
                scratch.storage.scheduleAggregatePlan->ordinary->selectAtSoundOnset = directSoundLoop;
                context.sourceOffsetFrames = 0;
                prepared = PrepareMixedScheduleExecution(context, scratch);
            }
        } catch (const std::bad_alloc&) { harken::detail::RecordCurrentLogicAllocFailure(harken::detail::LogicAllocSite::EngineStorage); prepared = false; context.result = VN_BACKPRESSURE; }
        if (!prepared && durationUnknown) {
            auto& choices = producer->storage.musicSelection;
            for (auto index = static_cast<std::uint32_t>(choices.prepared.size()); index-- > firstOperation;)
                if (choices.prepared[index].Valid() && engine.selectionMemory.CancelPreparedPlay(&choices.prepared[index]) !=
                        harken::SelectionMemoryStatusV1::Ok) { engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE); return false; }
            choices.count = firstOperation;
            choices.prepared.resize(firstOperation);
            choices.ordinals.resize(firstOperation);
            choices.frames.resize(firstOperation);
            if (producer == &scratch) choices.Reset();
            scratch.storage.initialSelection = {};
            scratch.storage.scheduleAggregatePlan.reset();
            // Unknown duration retains the existing Source-outcome driven path.
            prepared = PrepareContainerExecution(context, operations, &scratch);
        }
        if (!prepared) (void)operations.Release(&scratch);
        return prepared;
    }
    const bool prepared = PrepareContainerExecution(context, operations, &scratch);
    if (!prepared) (void)operations.Release(&scratch);
    return prepared;
}

bool PrepareImmediateActionSingleLeafPlay(
    ImmediateActionPlan& plan, std::uint32_t plannedStepIndex,
    harken::EngineActionPlayScratch* scratch,
    const harken::PlayableRefV1& root,
    const std::uint32_t* selectedOrdinals,
    std::uint32_t selectionCount,
    harken::PlayableKind instanceKind,
    bool enablePendingImmediate,
    bool retainOriginalQueueCurrentSource) noexcept {
    if (scratch == nullptr || plan.engine == nullptr || plannedStepIndex >= plan.stepCount) return false;
    if (plan.engine->actionStepPlanScratch[plannedStepIndex].step->opcode != harken::ActionOpcodeV1::Play) {
        plan.result = VN_CAPABILITY_UNAVAILABLE;
        return false;
    }
    auto context = MakeActionContainerPreparationContext(plan, plannedStepIndex);
    ActionContainerPreparationOperations operations{plan, plannedStepIndex, context};
    if (plan.startPosition && instanceKind == harken::PlayableKind::Sound)
        context.soundStartFrame = static_cast<std::uint64_t>(*plan.startPosition);
    return PrepareContainerSingleLeaf(context, operations, scratch, root, selectedOrdinals, selectionCount, instanceKind, enablePendingImmediate, retainOriginalQueueCurrentSource);
}

bool PrepareImmediateActionCompositeQueueChildPlay(
    ImmediateActionPlan& plan, std::uint32_t plannedStepIndex,
    harken::EngineActionPlayScratch* scratch,
    const harken::PlayableRefV1& root,
    const harken::ContainerProgramViewV3& program,
    const harken::ContainerChildProgramViewV2& selected,
    const MaterializedScheduleSet& materialized,
    const harken::EffectiveQueueState& initial,
    const harken::EffectiveQueueState& resetInitial,
    const harken::EffectiveQueueState& next,
    const harken::RandomQueueSeedContext& randomSeed,
    bool randomQueue, bool hasContinuation,
    bool reusePreparedTree,
    harken::PlayableInstanceHandle queueOwner,
    std::uint64_t queueOwnerEpoch,
    bool ownQueueLifecycle) noexcept {
    const bool markerOnly = materialized.leafCount == 0 && materialized.hasZeroWorkCompletion;
    if (scratch == nullptr || plan.engine == nullptr || plannedStepIndex >= plan.stepCount ||
        (materialized.leafCount == 0 && !markerOnly) ||
        materialized.leafCount > harken::kMaxKnownScheduleLeaves) {
        plan.result = VN_CAPABILITY_UNAVAILABLE;
        return false;
    }
    auto context = MakeActionContainerPreparationContext(plan, plannedStepIndex);
    ActionContainerPreparationOperations operations{plan, plannedStepIndex, context};
    return PrepareContainerCompositeQueueChild(context, operations, scratch, root, program, selected, materialized, initial, resetInitial, next, randomSeed, randomQueue, hasContinuation, reusePreparedTree, queueOwner, queueOwnerEpoch, ownQueueLifecycle);
}

template <typename WorldView>
bool PrepareImmediateActionNestedVariableControlPlay(
    ImmediateActionPlan& plan, std::uint32_t plannedStepIndex,
    harken::EngineActionPlayScratch* scratch,
    const harken::PlayableRefV1& outerRoot,
    const harken::PlayableRefV1& nestedRoot,
    const harken::ContainerProgramViewV3& program,
    const WorldView& world,
    const harken::SelectionPathNodeV1* path,
    std::uint32_t pathCount) noexcept {
    if (scratch == nullptr || plan.engine == nullptr || path == nullptr ||
        pathCount == 0 || plannedStepIndex >= plan.stepCount ||
        nestedRoot.kind != harken::PlayableKindV1::Container ||
        program.mode != harken::ContainerModeV1::VariableControl) {
        plan.result = VN_CAPABILITY_UNAVAILABLE;
        return false;
    }
    auto context = MakeActionContainerPreparationContext(plan, plannedStepIndex);
    ActionContainerPreparationOperations operations{plan, plannedStepIndex, context};
    return PrepareContainerNestedVariableControl(context, operations, scratch, outerRoot, nestedRoot, program, world, path, pathCount);
}

PendingScheduleEntryStatus PrepareMusicOrdinarySuccessor(harken::Engine& engine,
    harken::EnginePlayableServiceRow& parent, std::uint64_t prepareThrough) noexcept {
    using Status = PendingScheduleEntryStatus;
    if (parent.scheduleAggregate == nullptr || parent.scheduleAggregate->ordinary == nullptr) return Status::Failed;
    auto& cursor = *parent.scheduleAggregate->ordinary;
    if (cursor.unpublished != nullptr) {
        for (const auto& attempt : engine.actionPlayScratch)
            if (attempt.pendingScheduleChild == cursor.unpublished) return Status::Waiting;
        if (cursor.unpublished->service.Valid() || cursor.unpublished->lifecycleOwned ||
            !cursor.unpublished->naturalClipDeadline.Empty() || !cursor.unpublished->sourceExits.empty()) return Status::Failed;
        const auto* abandoned = cursor.unpublished;
        const bool refused = abandoned->reason == harken::PlayableControlReason::StartRefused;
        std::erase_if(cursor.batches, [&](const auto& batch) {
            return batch->children.size() == 1u && &batch->children.front() == abandoned;
        });
        cursor.unpublished = nullptr;
        if (refused) return Status::Failed;
    }
    if (cursor.exhausted || cursor.awaitingChildEnd || cursor.nextOffsetFrames > UINT64_MAX - parent.startFrame)
        return Status::Failed;
    auto start = parent.startFrame + cursor.nextOffsetFrames;
    if (start >= prepareThrough) return Status::Waiting;
    const auto block = static_cast<std::uint64_t>(engine.config.blockFrames);
    const auto completed = engine.mixer.BlocksRendered();
    if (block == 0 || completed >= UINT64_MAX / block) return Status::Failed;
    if (start < std::max(engine.timelinePool.PublishCutoffFrame(), (completed + 1u) * block)) {
        // This ordinary loop is paced by Sound onsets. Rebase only an
        // unplanned selection, never an admitted child or a score deadline.
        if (!cursor.selectAtSoundOnset || parent.pendingCancellationIntent ||
            parent.controlReason != harken::PlayableControlReason::None) return Status::Failed;
        start = QueueEarliestContinuationFrame(engine);
        if (start == UINT64_MAX || start < parent.startFrame) return Status::Failed;
        cursor.nextOffsetFrames = std::min(cursor.inheritedEndOffsetFrames, start - parent.startFrame);
        if (cursor.nextOffsetFrames == cursor.inheritedEndOffsetFrames) {
            cursor.exhausted = true;
            return Status::Published;
        }
        if (start >= prepareThrough) return Status::Waiting;
    }
    if (cursor.selectAtSoundOnset) {
        // Consumer catch-up can span several blocks after a control stall.
        // Do not acquire a selection until its start can actually be filed.
        std::uint64_t admitted = 0;
        if (!EnsurePlayableTimelineWindowAtFrame(engine, start, &admitted, false)) return Status::Waiting;
    }
    const auto world = engine.variables.CurrentPlayableWorld();
    const bool pack = parent.Invocation().packLease.leaseToken != 0;
    if ((!pack && world.generation != parent.Invocation().worldGeneration) ||
        (pack && engine.packComposition.ValidateLease(parent.Invocation().packLease) != VN_OK)) return Status::Failed;
    harken::LogicCommitCoordinator::PreparedIssue issue;
    if (engine.logicCommits.PrepareIssue(&issue) != harken::LogicCommitCoordinator::IssueStatus::Issued) return Status::Waiting;
    harken::EngineFrontierAttemptToken token;
    auto* scratch = AcquireFrontierAttempt(engine, &token, true);
    if (scratch == nullptr) return Status::Waiting;
    scratch->directExecution = true;
    const auto fail = [&](Status status) noexcept {
        if (scratch->storage.phase != harken::EngineFrontierAttemptPhase::Free &&
            scratch->storage.phase != harken::EngineFrontierAttemptPhase::Published &&
            scratch->storage.phase != harken::EngineFrontierAttemptPhase::PublishedGroupReclaim)
            (void)ReleaseImmediateActionPlay(engine, scratch, nullptr);
        return engine.runtimeRecreateRequired ? Status::Failed : status;
    };
    if (pack) {
        scratch->packLeaseBorrowed = true;
        scratch->packLease = parent.Invocation().packLease;
        scratch->packPlaybackView = parent.Invocation().packPlaybackView;
    }
    harken::ActionFiringTable::PreparedChildIdentity noChild;
    VnResult failure = VN_OK;
    bool capacity = false;
    harken::EngineScheduleAggregateChild description;
    description.content = parent.root;
    try { description.properties = cursor.prefix; }
    catch (const std::bad_alloc&) { harken::detail::RecordCurrentLogicAllocFailure(harken::detail::LogicAllocSite::EngineStorage); return fail(Status::Waiting); }
    auto context = MakeScheduleContinuationPreparationContext(engine, world, issue, noChild,
        failure, capacity, parent, description, start);
    context.callerSeed = cursor.callerSeed;
    context.sourceOffsetFrames = 0;
    auto& selection = scratch->storage.initialSelection;
    selection.identity = {parent.Invocation().worldGeneration,
        pack ? parent.Invocation().packPlaybackView.WorldSemanticFingerprint() : world.identity.runtimeSemanticFingerprint,
        cursor.prefix.propertyRoot.stableId, cursor.callerSeed, cursor.acceptedPostOrdinal, issue.Sequence(),
        context.emitter == 0 ? UINT32_MAX : static_cast<std::uint32_t>(context.emitter),
        static_cast<std::uint32_t>(context.emitter >> 32), 0x80000000u, 1u, true, true};
    selection.attemptGeneration = scratch->storage.generation;
    selection.executeFrame = start;
    selection.preparation.mode = harken::EngineSelectionPreparationMode::PendingInitial;
    scratch->storage.musicSelection.enabled = true;
    if (!selection.SealPrefix(scratch->storage.generation, cursor.prefix.typedPrefix.data(),
        static_cast<std::uint32_t>(cursor.prefix.typedPrefix.size()))) return fail(Status::Failed);
    const auto authority = pack ? harken::PlayableExecutionAuthority::Pack(scratch->packPlaybackView)
        : harken::PlayableExecutionAuthority::Current(world);
    std::unique_ptr<harken::EngineScheduleAggregateState> plan;
    std::uint64_t crop = 0;
    const auto limit = cursor.inheritedEndOffsetFrames - cursor.nextOffsetFrames;
    const bool planned = pack
        ? PlanMusicOrdinaryWindow(context, *scratch, authority, scratch->packPlaybackView, parent.root, cursor.prefix,
            crop, prepareThrough - start, limit, plan, cursor.plannedSelections, true)
        : PlanMusicOrdinaryWindow(context, *scratch, authority, world, parent.root, cursor.prefix,
            crop, prepareThrough - start, limit, plan, cursor.plannedSelections, true);
    if (!planned || plan == nullptr || plan->ordinary == nullptr)
        return fail(failure == VN_BACKPRESSURE ? Status::Waiting : Status::Failed);
    const auto& candidate = *plan->ordinary;
    if (plan->children.empty()) {
        if (!candidate.exhausted || !IssueInitialSelectionBatch(engine, *scratch)) return fail(Status::Failed);
        auto input = scratch->storage.initialSelectionBatch.CommitInput();
        if (engine.selectionMemory.CanCommitPendingBatches(&input, 1) != harken::SelectionMemoryStatusV1::Ok)
            return fail(Status::Waiting);
        const auto consumed = engine.logicCommits.ConsumePreparedIssue(std::move(issue));
        (void)consumed;
        if (engine.selectionMemory.CommitPendingBatches(&input, 1) != harken::SelectionMemoryStatusV1::Ok ||
            !scratch->storage.initialSelectionBatch.ReturnAfterCommit()) {
            engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
            return Status::Failed;
        }
        cursor.plannedSelections = candidate.plannedSelections;
        cursor.exhausted = true;
        return fail(Status::Published);
    }
    if (plan->children.size() != 1u || candidate.nextOffsetFrames > limit) return fail(Status::Failed);
    try {
        auto batch = std::make_unique<harken::EngineMusicScheduleBatch>();
        batch->children = std::move(plan->children);
        auto& record = batch->children.front();
        record.startOffsetFrames += cursor.nextOffsetFrames;
        if (record.endOffsetFrames != UINT64_MAX) record.endOffsetFrames += cursor.nextOffsetFrames;
        record.pendingEntry = true;
        cursor.batches.push_back(std::move(batch));
        cursor.unpublished = &record;
        cursor.candidateNextOffsetFrames = cursor.nextOffsetFrames + candidate.nextOffsetFrames;
        cursor.candidatePlannedSelections = candidate.plannedSelections;
        cursor.candidateAwaitingChildEnd = candidate.awaitingChildEnd;
        cursor.candidateExhausted = candidate.exhausted;
    } catch (const std::bad_alloc&) { harken::detail::RecordCurrentLogicAllocFailure(harken::detail::LogicAllocSite::EngineStorage); return fail(Status::Waiting); }
    const auto status = PreparePendingScheduleVariableEntry(engine, parent, *cursor.unpublished, &issue, scratch);
    // The entry owns its rollback once preparation has attached the child.
    if (scratch->storage.phase == harken::EngineFrontierAttemptPhase::CancelPending &&
        scratch->pendingScheduleChild == cursor.unpublished) return status;
    if (status != Status::Published && cursor.unpublished != nullptr) return fail(status);
    return status;
}

PendingScheduleEntryStatus RefreshOrdinarySoundSelections(harken::Engine& engine,
    harken::EnginePlayableServiceRow& parent) noexcept {
    using Status = PendingScheduleEntryStatus;
    auto& aggregate = *parent.scheduleAggregate;
    auto& cursor = *aggregate.ordinary;
    auto status = Status::Published;
    aggregate.VisitChildren([&](auto& child) noexcept {
        if (child.logicalComplete || child.resourcesReleased) return true;
        auto* sound = engine.ResolvePlayableService(child.service);
        if (sound == nullptr) return true;
        if (cursor.replacementIteration == UINT32_MAX) {
            if (child.replacedBeforeOnset || sound->onsetSelection == nullptr || sound->onsetSelection->Empty() ||
                sound->onsetSelection->CertifyMaterialized(sound->startFrame,
                    &sound->parentChildOrdinal, 1, &sound->startFrame)) return true;
            cursor.replacementIteration = child.loopIteration;
            cursor.replacementOffset = child.startOffsetFrames;
        }
        if (child.loopIteration < cursor.replacementIteration) return true;
        if (!child.replacedBeforeOnset) {
            harken::TimelineArmObservation observed{};
            const bool cancelled = engine.timelineArms.RequestCancel(sound->arm);
            if (!ObservePlayableSourceLifecycle(engine, *sound, &observed)) {
                status = Status::Waiting;
                return false;
            }
            if (observed.startedBlockSequence != 0 || observed.state == harken::ArmState::AudioClaimed) {
                cursor.replacementIteration = UINT32_MAX;
                return true;
            }
            if (!cancelled) {
                status = Status::Waiting;
                return false;
            }
            if (sound->onsetSelection == nullptr || !sound->onsetSelection->Cancel()) {
                status = Status::Failed;
                return false;
            }
            child.replacedBeforeOnset = true;
        }
        if (sound->phase != harken::EnginePlayableStartPhase::Cancelling) {
            const auto stopped = harken::StopPlayable(engine, sound->rootInstance, 0);
            if (stopped != harken::PlayableControlStatus::Ok) {
                status = stopped == harken::PlayableControlStatus::Backpressure ? Status::Waiting : Status::Failed;
                return false;
            }
        }
        return true;
    });
    if (status != Status::Published || cursor.replacementIteration == UINT32_MAX) return status;
    const auto block = static_cast<std::uint64_t>(engine.config.blockFrames);
    const auto rendered = engine.mixer.BlocksRendered();
    if (block == 0 || rendered >= UINT64_MAX / block ||
        cursor.replacementOffset > UINT64_MAX - parent.startFrame) return Status::Failed;
    const auto earliest = std::max(engine.timelinePool.PublishCutoffFrame(), (rendered + 1u) * block);
    const auto requested = parent.startFrame + cursor.replacementOffset;
    // A late Stop can invalidate the chosen asset after its publication window closed.
    const auto start = requested >= earliest ? requested : std::max(earliest, QueueEarliestContinuationFrame(engine));
    cursor.plannedSelections = cursor.replacementIteration;
    cursor.nextOffsetFrames = start - parent.startFrame;
    cursor.exhausted = cursor.nextOffsetFrames >= cursor.inheritedEndOffsetFrames;
    cursor.awaitingChildEnd = false;
    cursor.tail = nullptr;
    cursor.replacementIteration = UINT32_MAX;
    return Status::Published;
}

bool FillMusicOrdinaryFrontiers(harken::Engine& engine, harken::EnginePlayableServiceRow& row,
    std::uint64_t prepareThrough, std::uint64_t* blockingFrame, std::size_t depth) noexcept {
    if (depth >= harken::kSelectionPathNodeCapacity || row.scheduleAggregate == nullptr ||
        row.scheduleAggregate->ordinary == nullptr) return false;
    if (row.scheduleAggregate->failureReason != harken::PlayableControlReason::None) return true;
    auto& cursor = *row.scheduleAggregate->ordinary;
    if (row.phase == harken::EnginePlayableStartPhase::Cancelling) return true;
    if (cursor.selectAtSoundOnset) {
        const auto status = RefreshOrdinarySoundSelections(engine, row);
        if (status != PendingScheduleEntryStatus::Published) return status == PendingScheduleEntryStatus::Waiting;
    }
    while (!cursor.exhausted) {
        bool signalSuccessor = cursor.awaitingChildEnd && cursor.tail != nullptr &&
            cursor.tail->content.kind == harken::PlayableKindV1::Sound;
        if (cursor.awaitingChildEnd && cursor.tail != nullptr && cursor.tail->content.kind == harken::PlayableKindV1::Container) {
            const bool pack = row.Invocation().packLease.leaseToken != 0;
            const auto world = engine.variables.CurrentPlayableWorld();
            if ((!pack && world.generation != row.Invocation().worldGeneration) ||
                (pack && engine.packComposition.ValidateLease(row.Invocation().packLease) != VN_OK)) return false;
            const auto authority = pack ? harken::PlayableExecutionAuthority::Pack(row.Invocation().packPlaybackView)
                : harken::PlayableExecutionAuthority::Current(world);
            const harken::ContainerProgramViewV3* program = nullptr;
            const bool resolved = pack
                ? ResolveSharedContainerProgram(authority, row.Invocation().packPlaybackView, cursor.tail->content, &program)
                : ResolveSharedContainerProgram(authority, world, cursor.tail->content, &program);
            if (!resolved || program == nullptr) return false;
            signalSuccessor = program->mode == harken::ContainerModeV1::SequenceQueue ||
                program->mode == harken::ContainerModeV1::RandomQueue || program->mode == harken::ContainerModeV1::VariableControl;
        }
        if (cursor.awaitingChildEnd) {
            if (cursor.tail == nullptr) return false;
            auto* child = engine.ResolvePlayableService(cursor.tail->service);
            if (signalSuccessor) {
                if (!ServiceScheduleChildRecord(engine, row, *cursor.tail)) return false;
                if (!cursor.tail->logicalComplete) return true;
                if (cursor.tail->outcome.kind != harken::PlayableTerminalKind::NaturalCompletion) return false;
                const auto earliest = QueueEarliestContinuationFrame(engine);
                if (earliest < row.startFrame) return false;
                cursor.nextOffsetFrames = std::min(cursor.inheritedEndOffsetFrames, earliest - row.startFrame);
            } else {
                if (child == nullptr || child->scheduleAggregate == nullptr || child->scheduleAggregate->ordinary == nullptr ||
                    !FillMusicOrdinaryFrontiers(engine, *child, prepareThrough, blockingFrame, depth + 1u)) return false;
                const auto& nested = *child->scheduleAggregate->ordinary;
                if (!nested.exhausted) return true;
                cursor.nextOffsetFrames = nested.nextOffsetFrames > cursor.inheritedEndOffsetFrames - cursor.tail->startOffsetFrames
                    ? cursor.inheritedEndOffsetFrames : cursor.tail->startOffsetFrames + nested.nextOffsetFrames;
            }
            cursor.awaitingChildEnd = false;
            cursor.exhausted = (cursor.loopLimit != 0 && cursor.plannedSelections == cursor.loopLimit) ||
                cursor.nextOffsetFrames >= cursor.inheritedEndOffsetFrames || cursor.nextOffsetFrames == UINT64_MAX;
            if (cursor.exhausted) return true;
        }
        if (cursor.nextOffsetFrames > UINT64_MAX - row.startFrame) return false;
        if (row.startFrame + cursor.nextOffsetFrames >= prepareThrough) return true;
        const auto status = PrepareMusicOrdinarySuccessor(engine, row, prepareThrough);
        if (status == PendingScheduleEntryStatus::Published) continue;
        if (signalSuccessor && status == PendingScheduleEntryStatus::Waiting) cursor.awaitingChildEnd = true;
        if (blockingFrame != nullptr)
            *blockingFrame = std::min(*blockingFrame, row.startFrame + cursor.nextOffsetFrames);
        return status == PendingScheduleEntryStatus::Waiting;
    }
    return true;
}

} // namespace harken_api
