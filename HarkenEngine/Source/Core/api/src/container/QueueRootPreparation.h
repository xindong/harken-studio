#pragma once

#include "../Engine.h"
#include "../HarkenApiInternal.h"
#include "../action/ActionSelection.h"
#include "../action/ImmediatePlan.h"
#include "../playback/ChildHandoff.h"
#include "../playback/FrontierOwnership.h"
#include "../playback/PreparationContracts.h"
#include "../playback/ServicePreparation.h"
#include "../playback/VoiceInstallPlan.h"
#include "../schedule/MaterializedSchedule.h"
#include "TraversalPlan.h"

namespace harken_api {

// Missing metadata does not prevent the bound voice from proving its duration.
inline bool CanResolveQueueSoundTiming(const harken::ContainerChildProgramViewV2* child) noexcept {
    return child != nullptr && child->playable.kind == harken::PlayableKindV1::Sound &&
        (child->timingHint.kind == harken::ChildTimingHintKindV2::InlineSound ||
         child->timingHint.kind == harken::ChildTimingHintKindV2::Unknown);
}

struct QueueRootPreparationContext {
    harken::Engine* engine;
    VnResult& result;
    VnEmitterHandle emitter;
    VnActionFiringHandle rootHandle;
    std::uint64_t admittedImmediateFrame;
    bool signalOnlyNoOverlap = false;
    bool directRoot = false;
    QueueActionInitialization action{};
};

template <typename Release>
bool PrepareContainerQueueRoot(
    QueueRootPreparationContext& context, const Release& release,
    harken::EngineActionPlayScratch* scratch,
    const harken::ContainerProgramViewV3& program,
    const harken::EffectiveQueueState& initial,
    const harken::EffectiveQueueState& resetInitial,
    bool hasContinuation,
    std::uint32_t currentChildOrdinal,
    const harken::PlayableRefV1& selectedPlayable,
    harken::PlayableInstanceHandle ownerInstance = 0,
    std::uint64_t ownerEpoch = 0) noexcept {
    if (scratch == nullptr || scratch->row == nullptr) {
        context.result = VN_CAPABILITY_UNAVAILABLE;
        return false;
    }
    const auto& preparedRoot = scratch->storage.schedulePreparedRoot != nullptr
        ? *scratch->storage.schedulePreparedRoot : scratch->instance;
    const bool compositeChild =
        selectedPlayable.kind == harken::PlayableKindV1::Track ||
        selectedPlayable.kind == harken::PlayableKindV1::Segment;
    const bool logicalCompositeChild =
        compositeChild &&
        scratch->row->scheduleLeafCount == 0 &&
        scratch->row->hasZeroWorkCompletion;
    if ((!compositeChild && scratch->voiceStartCount != 1) ||
        (compositeChild &&
         (scratch->voiceStartCount != 0 ||
          (scratch->row->scheduleLeafCount == 0 &&
           !logicalCompositeChild))) ||
        !preparedRoot.Valid() ||
        context.engine == nullptr ||
        (selectedPlayable.kind != harken::PlayableKindV1::Sound &&
         !compositeChild)) {
        context.result = VN_CAPABILITY_UNAVAILABLE;
        return false;
    }
    harken::Engine& engine = *context.engine;
    harken::EnginePlayableServiceRow& row = *scratch->row;
    if (context.signalOnlyNoOverlap && hasContinuation && program.transitionProgramIndex != UINT32_MAX) {
        context.result = VN_CAPABILITY_UNAVAILABLE;
        return false;
    }
    // Use the resolved Sound, including one reached through static wrappers.
    // With a single voice there is no slot in which to arm a successor.
    const bool signalOnlyNoOverlap = context.directRoot && hasContinuation &&
        program.transitionProgramIndex == UINT32_MAX &&
        selectedPlayable.kind == harken::PlayableKindV1::Sound &&
        (!context.signalOnlyNoOverlap || CanResolveQueueSoundTiming(FindQueueChild(program, currentChildOrdinal)))
        ? engine.voices.RenderCapacity() == 1 : context.signalOnlyNoOverlap;
    if (row.pendingImmediateEntry)
        engine.SetPlayableServiceCohortRoot(row, context.rootHandle);
    // A terminal direct child has no successor timing cohort. A retained
    // frontier child still owns its independently prepared timing resources.
    SetQueueTimingPending(engine, row, row.pendingImmediateEntry &&
        (hasContinuation || scratch->frontierInitialChild.Valid()));
    if (row.queueTimingPending)
        row.queueInitialCohortEntryFrame = context.admittedImmediateFrame;
    if (ownerInstance == 0) {
        ownerInstance = preparedRoot.Handle();
        ownerEpoch = preparedRoot.ScheduleEpoch();
    }
    if (ownerEpoch == 0 || (scratch->initialForestPublication &&
            (ownerInstance != row.ownerInstance || ownerEpoch != row.ownerEpoch))) {
        context.result = VN_CAPABILITY_UNAVAILABLE;
        return false;
    }
    const bool packQueue = scratch->packLeaseOwned || scratch->packLeaseBorrowed;
    const std::uint64_t queueWorldGeneration =
        packQueue ? scratch->packLease.compositeGeneration
                  : row.Invocation().worldGeneration;
    if (!PrepareImmediateActionQueueInstance(
            engine, scratch, row, program, initial, resetInitial,
            hasContinuation, currentChildOrdinal, selectedPlayable,
            ownerInstance, ownerEpoch,
            queueWorldGeneration, context.emitter, signalOnlyNoOverlap, context.directRoot, context.action)) {
        context.result = VN_NO_VOICE;
        return false;
    }

    if (!ReserveInitialSourceAdmission(engine, *scratch, row, context.admittedImmediateFrame)) {
        context.result = VN_BACKPRESSURE;
        return false;
    }

    // The initial Action schedule must carry the current occurrence so the
    // render sink can advance its completion proof and activate the queued
    // successor when the first voice retires.
    if (hasContinuation && scratch->queueCurrentOccurrencePrepared) {
        row.schedule.occurrence.present = true;
        row.schedule.occurrence.token = scratch->queueCurrentOccurrence;
        row.schedule.occurrence.occurrenceScheduleEpoch =
            engine.timelineOccurrences.ScheduleEpochOf(
                scratch->queueCurrentOccurrence);
        row.schedule.occurrence.arrangingInstanceScheduleEpoch = ownerEpoch;
        const auto* occurrenceKey = engine.timelineOccurrences.KeyOf(
            scratch->queueCurrentOccurrence);
        if (row.schedule.occurrence.occurrenceScheduleEpoch == 0 ||
            occurrenceKey == nullptr ||
            occurrenceKey->arrangingInstance != ownerInstance) {
            context.result = VN_NO_VOICE;
            (void)release(scratch);
            return false;
        }
    }

    if (!hasContinuation) return true;
    if (signalOnlyNoOverlap) {
        row.queueTimingPending = false;
        if (scratch->voiceStartCount != 0)
            row.QueuePayload().queueCurrentTailFrames = scratch->voiceStarts[0].postSourceTailFrames;
        return true;
    }

    if (compositeChild) {
        return true;
    }

    harken::PCMView media{};
    if (packQueue) {
        if (engine.packs.LookupExactClosure(
                scratch->packLease.resourceClosureToken, row.leaf.stableId,
                engine.registry, &media) != VN_OK) {
            context.result = VN_BAD_PACK;
            (void)release(scratch);
            return false;
        }
    } else {
        media = engine.registry.Lookup(row.leaf.stableId);
    }
    const std::uint32_t renderGeneration =
        static_cast<std::uint32_t>(
            scratch->voiceStarts[0].renderHandle >> 32);
    harken::PlayableProgramKey completionProgram{};
    completionProgram.kind = harken::PlayableKindV1::Sound;
    completionProgram.stableId = row.leaf.stableId;
    completionProgram.world = queueWorldGeneration;
    completionProgram.runtimeSemanticFingerprint =
        row.leaf.expectedProgramSemanticFingerprint;
    const auto* currentVoice = engine.ResolvePlayableServiceVoice(row);
    if (currentVoice == nullptr) {
        context.result = VN_DEVICE_ERROR;
        (void)release(scratch);
        return false;
    }
    auto facts = CompletionFactsForVoice(engine, currentVoice->Input(), media);
    facts.occurrence = scratch->queueCurrentOccurrence;
    facts.renderGeneration = renderGeneration;
    facts.absoluteLogicalStartFrame = row.startFrame;
    facts.progressBaselineCompletedThroughBlockSequence =
        engine.mixer.BlocksRendered();
    facts.playbackFactsRevision =
        engine.timelineOccurrences.ScheduleEpochOf(
            scratch->queueCurrentOccurrence);
    facts.program = completionProgram;
    harken::KnownCompletionPredicateV1 completion{};
    const auto predictability = harken::MaterializeKnownCompletion(facts, &completion);
    if (predictability == harken::CompletionPredictability::SignalOnly) {
        if (program.transitionProgramIndex != UINT32_MAX) {
            context.result = VN_CAPABILITY_UNAVAILABLE;
            (void)release(scratch);
            return false;
        }
        row.queueSignalOnlyNoOverlap = true;
        row.queueTimingPending = false;
        row.QueuePayload().queueCurrentTailFrames = scratch->voiceStarts[0].postSourceTailFrames;
        scratch->queueHasContinuation = false;
        return true;
    }
    harken::DecisionReserveRequest decision{};
    decision.world = queueWorldGeneration;
    decision.transport = engine.timelinePool.Epoch();
    decision.expectedContinuationGeneration = ownerEpoch;
    decision.sliceCount = 1;
    if (predictability != harken::CompletionPredictability::KnownFinite ||
        !engine.PrepareOriginalQueueDecisionReservation(decision, &scratch->queueDecision) ||
        !engine.timelineOccurrences.BindCompletionProgress(
            scratch->queueCurrentOccurrence, renderGeneration,
            completion.playbackFactsRevision,
            completion.progressBaselineCompletedThroughBlockSequence)) {
        context.result = VN_NO_VOICE;
        (void)release(scratch);
        return false;
    }
    row.QueueFiling().queueDecision = scratch->queueDecision.Token();
    scratch->voiceStarts[0].completionPredictability =
        harken::CompletionPredictability::KnownFinite;
    scratch->voiceStarts[0].completionPredicate = completion;
    scratch->voiceStarts[0].progressOccurrence =
        scratch->queueCurrentOccurrence;
    scratch->voiceStarts[0].completionProgressBound = true;
    auto* originalProgress = engine.timelineOccurrences.CompletionProgressOf(
        scratch->queueCurrentOccurrence);
    if (!engine.voices.BindCompletionProgress(
            scratch->voiceStarts[0].renderHandle,
            originalProgress,
            scratch->queueCurrentOccurrence,
            completion.playbackFactsRevision, completion.totalLogicalOutputFrames)) {
        context.result = VN_NO_VOICE;
        (void)release(scratch);
        return false;
    }
    auto& originalBinding = scratch->voiceStarts[0].voicePreparation;
    originalBinding.completionProgress = originalProgress;
    originalBinding.completionOccurrence = scratch->queueCurrentOccurrence;
    originalBinding.completionRenderGeneration = renderGeneration;
    originalBinding.playbackFactsRevision = completion.playbackFactsRevision;

    scratch->queueCurrentOwner = harken::CompletionOwnerRef::Single(
        scratch->queueDecision.Token(),
        completion.playbackFactsRevision);
    const bool originalSingleCompletion = engine.OriginalSinglePreparationForArm(scratch->voiceStarts[0].arm) != nullptr;
    if (!(originalSingleCompletion
            ? engine.PinOriginalSingleCompletionOwner(scratch->queueCurrentOccurrence, scratch->queueCurrentOwner)
            : engine.timelineOccurrences.TryPinCompletionOwner(scratch->queueCurrentOccurrence, scratch->queueCurrentOwner))) {
        context.result = VN_NO_VOICE;
        (void)release(scratch);
        return false;
    }
    scratch->queueCompletionOwnerPinned = true;
    harken::KnownCompletionPredicateV1 bound{};
    if (!BindKnownCompletionPredicate(
            completion, completionProgram,
            scratch->queueCurrentOwner, &bound) ||
        !engine.ledger.BindPreparedSingleCompletionMutation(
            &scratch->voiceStarts[0].ledgerPreparation,
            {scratch->queueCurrentOccurrence, scratch->queueCurrentOwner})) {
        context.result = VN_NO_VOICE;
        (void)release(scratch);
        return false;
    }
    scratch->queueCompletionMutationCount = 1;
    if (originalSingleCompletion && !engine.ProveOriginalSingleCompletionPreparation(scratch->voiceStarts[0])) {
        context.result = VN_NO_VOICE;
        (void)release(scratch);
        return false;
    }
    row.QueuePayload().queueCurrentCompletion = bound;
    row.QueuePayload().queueCompletionFrame = row.hasZeroWorkCompletion
        ? std::max(bound.absoluteLogicalCompleteFrame,
                   row.zeroWorkCompletionFrame)
        : bound.absoluteLogicalCompleteFrame;
    row.QueuePayload().queueCurrentTailFrames =
        scratch->voiceStarts[0].postSourceTailFrames;
    return true;
}

bool PrepareImmediateActionQueueRoot(
    ImmediateActionPlan& plan,
    std::uint32_t plannedStepIndex,
    harken::EngineActionPlayScratch* scratch,
    const harken::ContainerProgramViewV3& program,
    const harken::EffectiveQueueState& initial,
    const harken::EffectiveQueueState& resetInitial,
    bool hasContinuation,
    std::uint32_t currentChildOrdinal,
    const harken::PlayableRefV1& selectedPlayable,
    harken::PlayableInstanceHandle ownerInstance = 0,
    std::uint64_t ownerEpoch = 0) noexcept;

bool PrepareInitialQueueEntryDecision(
    ImmediateActionPlan& plan, harken::EngineActionPlayScratch& scratch,
    harken::EnginePlayableServiceRow& row, std::uint16_t sliceCount) noexcept;

} // namespace harken_api
