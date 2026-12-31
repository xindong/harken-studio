#include <harken/Harken.h>
#if HARKEN_ENGINE_DEV
#include <harken/HarkenDevelopment.h>
#endif

#include "../CallbackByteSource.h"
#include "../Engine.h"
#include "../HarkenApiInternal.h"
#include "../PrivateVcPageCohortFaultForTest.h"
#include "../container/MusicPlanService.h"
#include "../container/TraversalPlan.h"
#include "../playback/ChildHandoff.h"
#include "../playback/PlaybackControl.h"
#include "../playback/PreparationContracts.h"
#include "../playback/StreamPreparation.h"
#include "../schedule/MaterializedSchedule.h"
#include "../schedule/TimelineWorker.h"
#include "ActionAdmissionPlan.h"
#include "ActionPublication.h"
#include "ActionQueueReset.h"
#include "ActionReservation.h"
#include "../container/MusicActionHistory.h"
#include "ActionSelection.h"
#include "DeferredClaims.h"
#include "DeferredExecution.h"
#include "EntryOwnership.h"
#include "ImmediatePlan.h"

#include "harken/core/LogicAllocCheckpoint.h"
#include "harken/core/MonitorLifecycleSink.h"
#include "harken/core/PackComposition.h"
#include "harken/core/PlayablePropertyCut.h"
#include "harken/media/PackLogicImage.h"
#include "harken/media/DeferredStreamBatch.h"

#include <algorithm>
#include <bit>
#include <cstddef>

using namespace harken_api;

namespace harken {
VnResult MaterializeClaimedQueueReset(Engine& engine, const DeferredIntentClaim& claim,
    ActionDeferredRecordToken recordToken, const ActionDeferredRecord& record,
    const ActionFiringSnapshot& firing, const ContainerProgramViewV3& container,
    bool* outIdempotent) noexcept;

TimelineDeferredMaterializeStatus MaterializeActionDeferredReset(
    Engine& engine, const DeferredIntentClaim& claim,
    ActionDeferredRecordToken recordToken,
    const ActionDeferredRecord& record,
    const ActionFiringSnapshot& firing,
    std::uint64_t currentQuantum) noexcept;
TimelineDeferredMaterializeStatus MaterializeActionDeferredPostAction(
    Engine& engine, const DeferredIntentClaim& claim,
    ActionDeferredRecordToken recordToken,
    const ActionDeferredRecord& record,
    const ActionFiringSnapshot& firing,
    std::uint64_t currentQuantum, std::uint64_t* newPageStartBlocker) noexcept;

ActionTerminalReason ActionDeferredTerminalReason(VnResult result) noexcept {
    switch (result) {
    case VN_UNKNOWN_ID:
    case VN_STALE_HANDLE:
        return ActionTerminalReason::TargetGone;
    case VN_NO_VARIABLE:
    case VN_VARIABLE_TRANSACTION_EXHAUSTED:
    case VN_NO_VOICE:
    case VN_NO_STREAM:
    case VN_OUT_OF_MEMORY:
    case VN_BACKPRESSURE:
        return ActionTerminalReason::Capacity;
    case VN_CAPABILITY_UNAVAILABLE:
        return ActionTerminalReason::CapabilityUnavailable;
    case VN_RUNTIME_RECREATE_REQUIRED:
        return ActionTerminalReason::GenerationExhausted;
    default:
        return ActionTerminalReason::RuntimeError;
    }
}

const ContainerProgramViewV3* FindDeferredContainer(
    const Engine& engine, VnObjectId containerStableId) noexcept {
    if (engine.packComposition.Authority() == PackAuthorityMode::Pack) {
        return engine.packComposition.FindContainer(containerStableId);
    }
    const auto& variables = engine.variables;
    std::uint32_t first = 0;
    std::uint32_t last = variables.ContainerProgramCount();
    while (first < last) {
        const std::uint32_t middle = first + (last - first) / 2u;
        const auto& candidate = variables.ContainerProgramAt(middle);
        if (candidate.containerStableId < containerStableId) {
            first = middle + 1u;
        } else {
            last = middle;
        }
    }
    if (first == variables.ContainerProgramCount()) {
        return nullptr;
    }
    const auto& candidate = variables.ContainerProgramAt(first);
    return candidate.containerStableId == containerStableId ? &candidate
                                                             : nullptr;
}

bool ActionDeferredOwnerCurrent(const Engine& engine,
                                const ActionDeferredRecord& record) noexcept {
    if (record.owner.kind == ActionFiringOwnerKind::Pack) {
        return engine.packComposition.ValidateLease(record.owner.pack) == VN_OK &&
               engine.packs.ValidateResourceClosure(
                   record.owner.pack.resourceClosureToken) == VN_OK;
    }
    return record.owner.kind == ActionFiringOwnerKind::DirectWorld &&
           record.owner.worldGeneration ==
               engine.variables.CurrentWorldGeneration();
}

ActionFiringStepResult DeferredActionResult(
    const ActionDeferredRecord& record, ActionStepState state,
    VnResult result, ActionTerminalReason reason) noexcept {
    ActionFiringStepResult step{};
    step.state = state;
    step.result = result;
    step.terminalReason = reason;
    step.opcode = static_cast<std::uint32_t>(record.step.opcode);
    step.ownerActionId = record.ownerActionStableId;
    step.targetStableId = record.step.target.stableId;
    step.authoredEventIndex = record.stepIndex;
    step.executionOrdinal = record.executionOrdinal;
    step.depth = record.depth;
    step.targetKind = static_cast<std::uint32_t>(record.step.target.kind);
    return step;
}

bool FinalizeActionDeferredClaimKeepLease(
    Engine& engine, DeferredIntentToken poolToken,
    ActionDeferredRecordToken recordToken,
    const ActionDeferredRecord& record) noexcept {
    if (!engine.OriginalDeferredPackFinalizationReady(recordToken)) return false;
    bool ok = engine.timelineDeferred.Release(poolToken);
    if (!ok) { engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE); return false; }
    ok = engine.actionDeferredRecords.FinalizeClaim(recordToken);
    if (!ok) { engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE); return false; }
    engine.ForgetFinalizedOriginalDeferredPack(recordToken);
    ok = engine.actionFirings.ReleaseDeferred(record.firing);
    if (!ok) {
engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
    }
    return ok;
}

bool FinalizeActionDeferredClaim(
    Engine& engine, DeferredIntentToken poolToken,
    ActionDeferredRecordToken recordToken,
    const ActionDeferredRecord& record) noexcept {
    bool ok = true;
    if (record.targetPackLease.leaseToken != 0) {
        ok = engine.ReleaseOriginalDeferredPack(recordToken, record.targetPackLease) == VN_OK;
    }
    return ok && FinalizeActionDeferredClaimKeepLease(engine, poolToken, recordToken,
                                                      record);
}

TimelineDeferredMaterializeStatus FinalizeOrRetainActionDeferredClaim(
    Engine& engine, DeferredIntentToken poolToken,
    ActionDeferredRecordToken recordToken, const ActionDeferredRecord& record) noexcept {
    if (FinalizeActionDeferredClaim(engine, poolToken, recordToken, record))
        return TimelineDeferredMaterializeStatus::Consumed;
    return engine.OriginalDeferredClaimRetained(recordToken, poolToken, record.targetPackLease)
        ? TimelineDeferredMaterializeStatus::RetainedOwned
        : TimelineDeferredMaterializeStatus::NotOwned;
}

bool ReleaseActionDeferredTargetLease(
    Engine& engine, ActionDeferredRecordToken token,
    const ActionDeferredRecord& record) noexcept {
    return record.targetPackLease.leaseToken == 0 ||
           engine.ReleaseOriginalDeferredPack(token, record.targetPackLease) == VN_OK;
}

bool RetryActionDeferredClaim(
    Engine& engine, DeferredIntentToken poolToken,
    ActionDeferredRecordToken recordToken,
    std::uint64_t retryQuantum, bool waitingForOpen) noexcept {
    return engine.timelineDeferred.Retry(poolToken, retryQuantum, waitingForOpen) ==
               DeferredIntentRefusal::None &&
           engine.actionDeferredRecords.RetryClaim(recordToken);
}

bool TransitionActionDeferredStep(
    Engine& engine, const ActionDeferredRecord& record,
    const ActionFiringStepResult& result) noexcept {
    if (engine.actionFirings.TransitionStep(
            record.firing, record.stepIndex,
            ActionStepState::AwaitingMaterialization, result)) {
        if (record.TracksPendingStops() && result.state == ActionStepState::Active) {
            const auto root = result.producedPlayableInstance;
            engine.actionDeferredRecords.BindPendingStops(record.firing, record.stepIndex,
                root, engine.playableInstances.Classify(root).scheduleEpoch);
        }
        if (record.playInputs && result.state != ActionStepState::Active) {
            // A refused or cancelled root never gets a completion callback.
            // Release only that root's reservation on the later Stop.
            for (const auto& stop : record.playInputs->stops) {
                if (!stop.separatelyScheduled && stop.playOrdinal == record.executionOrdinal &&
                    !engine.actionFirings.SettleDeferredStopLeaf(record.firing,
                        stop.step.authoredEventIndex, false, VN_OK, ActionTerminalReason::None)) return false;
            }
        }
        return true;
    }
    ActionFiringStepResult current{};
    if (!engine.actionFirings.CaptureStep(record.firing, record.stepIndex,
                                          &current)) {
        return false;
    }
    return current.state == ActionStepState::Succeeded ||
           current.state == ActionStepState::NoOp ||
           current.state == ActionStepState::Suppressed ||
           current.state == ActionStepState::Failed ||
           current.state == ActionStepState::Cancelled;
}

static bool FinishStoppedPlay(Engine& engine, const ActionDeferredRecord& member) noexcept {
    engine.actionFirings.ObserveStepExecution(member.firing, member.stepIndex);
    const auto result = DeferredActionResult(member, ActionStepState::Succeeded,
                                             VN_OK, ActionTerminalReason::None);
    return TransitionActionDeferredStep(engine, member, result);
}

// Only direct Sound identities are known before actual selection. A
// composite opens its selected leaves in the original reservation below.
static VnResult PrepareSoundGroupSources(Engine& engine, ImmediateActionPlan& plan,
                                        const ActionDeferredRecord& record) noexcept try {
    bool waiting = false;
    for (std::uint32_t i = 0; i < plan.playCount; ++i) {
        const auto& step = *engine.actionStepPlanScratch[i].step;
        if (step.target.kind != ActionTargetKindV1::Sound) continue;
        PCMRegistry::PackReference reference;
        const auto found = engine.packs.LookupExactClosureReference(record.owner.pack.resourceClosureToken,
            step.target.stableId, engine.registry, &reference);
        if (found != VN_OK) return found;
        const auto range = reference.Range();
        if (!range) continue;
        StreamManager::StreamFacts facts{};
        std::shared_ptr<const PackMediaRange> prepared;
        const auto rc = detail::ResolveScheduledStream(engine, record.owner.pack, range, &facts, &prepared);
        if (rc == VN_BACKPRESSURE) waiting = true;
        else if (rc != VN_OK) return rc;
        else if (prepared) plan.additionalHotLeases.push_back(std::move(prepared));
    }
    return waiting ? VN_BACKPRESSURE : VN_OK;
} catch (const std::bad_alloc&) {
    detail::RecordCurrentLogicAllocFailure(detail::LogicAllocSite::EngineStorage);
    return VN_OUT_OF_MEMORY;
}

static bool DeferredCapacityRefused(VnResult result) noexcept {
    return result == VN_BACKPRESSURE || result == VN_NO_VOICE ||
           result == VN_NO_ACTION || result == VN_NO_VARIABLE ||
           result == VN_VARIABLE_TRANSACTION_EXHAUSTED;
}

static bool DeferredCapacityDeadlineReached(const Engine& engine, std::uint64_t frame) noexcept {
    if (frame == 0) return false;
    const auto rendered = engine.mixer.BlocksRendered();
    const auto block = engine.config.blockFrames;
    const auto target = frame / block;
    if (rendered > target) return true;

    // A retry holds publication from the target page onward. Leave time to arm
    // starts already committed to the current or next page.
    const auto floor = target * block;
    const auto through = rendered >= UINT64_MAX / block - 2u
        ? UINT64_MAX : (rendered + 2u) * block;
    return engine.timelinePool.LastCommittedPageEnd(floor, through) > floor;
}

static void BlockNewPageStart(const EnginePlayableServiceRow* row,
                              std::uint64_t* newPageStartBlocker) noexcept {
    if (newPageStartBlocker == nullptr || row == nullptr ||
        row->phase != EnginePlayableStartPhase::AwaitingArmAck ||
        row->pendingImmediateEntry || row->immediateLane.Valid() ||
        row->zeroWorkMarker || row->queueTimingPending ||
        row->variableControlIndependentFrontier ||
        row->parentService.Valid() || !row->arm.Valid()) return;
    *newPageStartBlocker = std::min(*newPageStartBlocker,
                                    row->startFrame);
}

TimelineDeferredMaterializeStatus MaterializeActionDeferredPlayOrStop(
    Engine& engine, const DeferredIntentClaim& claim,
    ActionDeferredRecordToken recordToken,
    const ActionDeferredRecord& record,
    const ActionFiringSnapshot& firing,
    std::uint64_t currentQuantum,
    std::uint64_t* newPageStartBlocker) noexcept {
    auto trees = engine.UseDeferredTrees(record.firing, record.step.opcode == ActionOpcodeV1::Play ? record.firing : 0,
        record.step.opcode == ActionOpcodeV1::Stop);
    auto playableUse = engine.actionFirings.UsePlayableBacking(record.firing);
    ImmediateActionPlan plan{};
    plan.playbackRequest = firing.playbackRequest;
    plan.emitterOrigin = firing.emitterOrigin;
    plan.engine = &engine;
    plan.targetPackLease = record.targetPackLease;
    plan.emitter = record.emitter;
    plan.callerSeed = record.callerSeed;
    plan.rootActionStableId = record.rootActionStableId;
    plan.rootActionProgramSemanticFingerprint =
        record.rootActionProgramSemanticFingerprint;
    if (record.playInputs) plan.startPosition = record.playInputs->startPosition;
    plan.materializationSequence = firing.acceptedLogicSequence;
    plan.firingCount = 1;
    plan.stepCount = 1;
    plan.playCount = record.step.opcode == ActionOpcodeV1::Play ? 1u : 0u;
    plan.stopCount = record.step.opcode == ActionOpcodeV1::Stop ? 1u : 0u;
    plan.materializingDeferred = true;
    if (record.soundGroup || (record.step.opcode == ActionOpcodeV1::Play && !record.intendedBoundaryFrame))
        plan.rootHandle = record.firing;
    plan.deferredRecordToken = recordToken;
    if (record.soundGroup) {
        plan.materializingSoundGroup = true;
        plan.stepCount = plan.playCount = static_cast<std::uint32_t>(record.soundGroup->size());
        if (plan.stepCount < 2 || plan.stepCount > engine.actionStepPlanScratch.size())
            return TimelineDeferredMaterializeStatus::NotOwned;
    }
    if (!record.soundGroup && record.step.opcode == ActionOpcodeV1::Play &&
        record.step.target.kind == ActionTargetKindV1::Container &&
        record.targetPackLease.leaseToken != 0) {
        plan.deferredContainerOwnerRequested = true;
        plan.deferredPoolToken = claim.token;
        plan.deferredFiring = record.firing;
        plan.deferredStepIndex = record.stepIndex;
    }

    auto& firingScratch = engine.actionFiringPlanScratch[0];
    firingScratch.handle = record.firing;
    firingScratch.owner = record.owner;
    firingScratch.parentIndex = UINT32_MAX;
    const auto memberCount = plan.stepCount;
    const auto rendered = engine.mixer.BlocksRendered();
    const auto earliest = record.TracksPendingStops() ? ActionImmediateStartFrame(engine) : 0;
    const auto target = record.intendedBoundaryFrame / engine.config.blockFrames;
    const auto installLead = std::max<std::uint64_t>(
        engine.timelinePool.PublishLeadQuanta(), 2 * std::max<std::uint64_t>(1, engine.controlUpdateQuanta));
    // At the last opportunity to install a fixed group, reserve only the
    // siblings which can sound. Keep the selected members on the original
    // claim until the Stop is rendered or its owner withdraws it.
    const bool lastGroupPass = record.soundGroup && record.intendedBoundaryFrame &&
        (rendered >= target || target - rendered <= installLead);
    // A Stop after a missed fixed onset must not turn a deadline failure
    // into success, even if several blocks elapsed during this service pass.
    const auto cutoff = !record.intendedBoundaryFrame ? earliest
        : lastGroupPass ? record.intendedBoundaryFrame : std::min(record.intendedBoundaryFrame, earliest);
    bool selectionChanged = false;
    bool pruneStoppedSources = false;
    bool awaitingStop = false;
    bool retainedMembers = false;
    plan.stepCount = 0;
    for (std::uint32_t i = 0; i < memberCount; ++i) {
        const auto& step = record.soundGroup ? (*record.soundGroup)[i].step : record.step;
        const auto ordinal = record.soundGroup ? (*record.soundGroup)[i].executionOrdinal : record.executionOrdinal;
        // A fixed Stop can outlive the open. Retire only its own Play
        // before considering any further reads or publishing a late onset.
        if (record.TracksPendingStops() && record.playInputs) {
            ActionFiringStepResult play{};
            if (!engine.actionFirings.CaptureStep(record.firing, step.authoredEventIndex, &play))
                return TimelineDeferredMaterializeStatus::NotOwned;
            // A previously stopped or installed sibling must not be selected
            // again while other members wait for their Stop to be rendered.
            if (play.state != ActionStepState::AwaitingMaterialization) {
                // A withdrawal may have settled the member between service passes.
                pruneStoppedSources |= play.state == ActionStepState::Succeeded && !play.producedPlayableInstance;
                --plan.playCount;
                continue;
            }
            const auto stop = engine.actionDeferredRecords.StopBeforeOnset(engine.timelineDeferred,
                record.firing, step.authoredEventIndex, cutoff, rendered, engine.config.blockFrames);
            if (stop == PendingStopState::AwaitingRender) {
                if (lastGroupPass) {
                    retainedMembers = selectionChanged = true;
                    --plan.playCount;
                    continue;
                }
                awaitingStop = true;
            }
            if (stop == PendingStopState::Applied) {
                auto member = record;
                member.step = step;
                member.stepIndex = step.authoredEventIndex;
                member.executionOrdinal = ordinal;
                if (!FinishStoppedPlay(engine, member))
                    return TimelineDeferredMaterializeStatus::NotOwned;
                selectionChanged = true;
                --plan.playCount;
                continue;
            }
        }
        // An in-window Play waiting only for media already passed its draw.
        if (!record.pendingMediaEntry && step.playSkipBasisPoints != 0 &&
            SkipActionPlay(plan, ordinal, step.playSkipBasisPoints)) {
            auto member = record;
            member.step = step;
            member.stepIndex = step.authoredEventIndex;
            member.executionOrdinal = ordinal;
            const auto result = DeferredActionResult(member, ActionStepState::Suppressed,
                                                     VN_OK, ActionTerminalReason::None);
            if (!TransitionActionDeferredStep(engine, member, result))
                return TimelineDeferredMaterializeStatus::NotOwned;
            --plan.playCount;
            continue;
        }
        auto& row = engine.actionStepPlanScratch[plan.stepCount++];
        row = {};
        row.step = &step;
        row.firingIndex = 0;
        row.executionOrdinal = ordinal;
        row.depth = record.depth;
        row.deferredFrame = record.intendedBoundaryFrame;
        row.capturedFadeStartFrame = record.firstRowFrame;
    }
    const auto retainMissedMembers = [&]() noexcept {
        return engine.actionDeferredRecords.RetryFixedPlayPair(
            &engine.timelineDeferred, claim.token, recordToken, rendered, false, false, true)
            ? TimelineDeferredMaterializeStatus::Retry : TimelineDeferredMaterializeStatus::NotOwned;
    };
    if (!plan.stepCount && retainedMembers) return retainMissedMembers();
    if (!plan.stepCount)
        return FinalizeOrRetainActionDeferredClaim(engine, claim.token, recordToken, record);
    if (selectionChanged && record.playInputs->prebuffer) record.playInputs->prebuffer->Reselect();
    if (selectionChanged || pruneStoppedSources) {
        if (auto* worker = detail::ActionTimelineWorker::CurrentService())
            worker->PruneUnselectedOpens(recordToken, record.owner.pack, plan.playCount);
    }
    plan.deferredPlayInputs = record.playInputs.get();
    if (record.playInputs) {
        for (const auto& stop : record.playInputs->stops) {
            if (stop.separatelyScheduled) continue;
            bool survives = false;
            for (std::uint32_t i = 0; i < plan.playCount; ++i)
                survives |= engine.actionStepPlanScratch[i].executionOrdinal == stop.playOrdinal;
            if (!survives) continue;
            bool added = false;
            for (std::uint32_t i = plan.playCount; i < plan.stepCount; ++i)
                added |= engine.actionStepPlanScratch[i].executionOrdinal == stop.executionOrdinal;
            if (added) continue;
            if (plan.stepCount >= engine.actionStepPlanScratch.size())
                return TimelineDeferredMaterializeStatus::NotOwned;
            auto& row = engine.actionStepPlanScratch[plan.stepCount++];
            row = {};
            row.step = &stop.step;
            row.firingIndex = 0;
            row.executionOrdinal = stop.executionOrdinal;
            row.depth = record.depth;
            row.fadeFrames = stop.fadeFrames;
            row.deferredFrame = stop.deferredFrame;
            row.quantizeBaseFrame = stop.quantizeBaseFrame;
            ++plan.stopCount;
        }
    }
    auto& planned = engine.actionStepPlanScratch[0];
    const auto forEachStep = [&](auto&& visit) noexcept {
        if (!record.soundGroup) {
            visit(record, 0u);
            return;
        }
        ActionDeferredRecord member = record;
        for (std::uint32_t i = 0; i < plan.playCount; ++i) {
            const auto& source = engine.actionStepPlanScratch[i];
            member.step = *source.step;
            member.stepIndex = member.step.authoredEventIndex;
            member.executionOrdinal = source.executionOrdinal;
            visit(member, i);
        }
    };
    plan.deferredStopRoot = record.rootPlayable;
    plan.deferredStopScheduleEpoch = record.rootScheduleEpoch;
    plan.deferredStopRootCaptured =
        record.step.opcode == ActionOpcodeV1::Stop;
    const auto settleStopLeaf = [&](bool stopped, VnResult result,
                                    ActionTerminalReason reason) noexcept {
        if (!engine.actionFirings.SettleDeferredStopLeaf(
                record.firing, record.stepIndex, stopped, result, reason)) {
engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
        }
    };
    const auto finalize = [&]() noexcept {
        if (retainedMembers) return retainMissedMembers();
        return FinalizeOrRetainActionDeferredClaim(engine, claim.token, recordToken, record);
    };
    const auto keepLease = [&]() noexcept {
        return FinalizeActionDeferredClaimKeepLease(
                   engine, claim.token, recordToken, record)
                   ? TimelineDeferredMaterializeStatus::Consumed
                   : TimelineDeferredMaterializeStatus::NotOwned;
    };
    const auto retry = [&](bool beforeMediaProbe = false) noexcept {
        const std::uint64_t stamp =
            record.step.opcode == ActionOpcodeV1::Play &&
                    record.intendedBoundaryFrame != 0
                ? engine.mixer.BlocksRendered()
                : currentQuantum;
        const std::uint64_t next = stamp == UINT64_MAX
                                       ? UINT64_MAX
                                       : stamp + 1u;
        // A transient timeline or ordering rejection does not cancel an
        // outstanding read. Only a new media probe can change its status.
        const bool waitingForOpen =
            awaitingStop || (beforeMediaProbe && claim.intent.mediaWait == DeferredMediaWait::Opening) ||
            detail::ActionTimelineWorker::WaitingForOpen(recordToken) ||
            (record.intendedBoundaryFrame && record.playInputs && record.playInputs->prebuffer &&
             record.playInputs->prebuffer->Waiting());
        const bool retried =
            record.step.opcode == ActionOpcodeV1::Play &&
                    record.intendedBoundaryFrame != 0
                ? engine.actionDeferredRecords.RetryFixedPlayPair(
                      &engine.timelineDeferred, claim.token, recordToken, next, false, waitingForOpen)
                : RetryActionDeferredClaim(engine, claim.token, recordToken,
                                           next, waitingForOpen);
        return retried
                   ? TimelineDeferredMaterializeStatus::Retry
                   : TimelineDeferredMaterializeStatus::NotOwned;
    };
    const auto failPlay = [&](VnResult result,
                              ActionTerminalReason reason) noexcept {
        forEachStep([&](const auto& member, std::uint32_t) {
            const auto step = DeferredActionResult(member, ActionStepState::Failed, result, reason);
            if (!TransitionActionDeferredStep(engine, member, step))
                engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
        });
    };
    const auto blocksCommittedPage = [&]() noexcept {
        if (!record.intendedBoundaryFrame) return false;
        const auto block = engine.config.blockFrames;
        const auto current = engine.mixer.BlocksRendered();
        const auto floor = target * block;
        const auto pageEnd = [&](std::uint64_t count) noexcept {
            return current >= UINT64_MAX / block - count ? UINT64_MAX : (current + count) * block;
        };
        // A retry holds every page from the target onwards. After another
        // render quantum the current and next pages can no longer be armed.
        const auto& pool = engine.timelinePool;
        if (pool.LastCommittedPageEnd(floor, pageEnd(2)) > floor) return true;
        // A fixed music binding cannot return its slot in the middle of
        // a page. Do not withhold a committed start for an impossible retry.
        return plan.result == VN_NO_VOICE &&
            pool.LastCommittedPageEnd(floor, pageEnd(pool.PublishLeadQuanta())) > floor &&
            MusicHoldsAllVoicesThrough(engine, floor);
    };
    auto* prebuffer = record.playInputs ? record.playInputs->prebuffer.get() : nullptr;
    // Readiness can change a media wait into a voice retry. The original
    // installation deadline still applies to the same private streams.
    const bool installingStream = claim.intent.mediaWait == DeferredMediaWait::Opening ||
        (claim.intent.notBeforeQuantum && prebuffer && prebuffer->HasStreams());
    const auto delayedPlayExpired = [&]() noexcept {
        if (record.step.opcode != ActionOpcodeV1::Play || !record.intendedBoundaryFrame) return false;
        const auto target = record.intendedBoundaryFrame / engine.config.blockFrames;
        const auto rendered = engine.mixer.BlocksRendered();
        if (rendered > target || claim.intent.mediaWait == DeferredMediaWait::Missed) return true;
        const auto reserve = std::max<std::uint64_t>(engine.timelinePool.PublishLeadQuanta(),
                                                     engine.controlUpdateQuanta + 1u);
        return installingStream && target - rendered < reserve;
    };
    const auto failOwnedContainer = [&](EngineActionPlayScratch* owned,
                                        VnResult result, ActionTerminalReason reason) noexcept {
        if (owned == nullptr ||
            !owned->storage.deferredContainerOwner.active) {
            engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
            return TimelineDeferredMaterializeStatus::NotOwned;
        }
        failPlay(result, reason);
        owned->storage.deferredContainerOwner.allowFinalization = true;
        (void)ReleaseImmediateActionPlay(engine, owned, &plan);
        if (owned->storage.deferredContainerOwner.active) {
            if (newPageStartBlocker != nullptr &&
                !owned->storage.deferredContainerOwner.resourcesReleased)
                *newPageStartBlocker = 0;
            return TimelineDeferredMaterializeStatus::RetainedOwned;
        }
        return TimelineDeferredMaterializeStatus::Consumed;
    };
    const auto retryOwnedContainer = [&](EngineActionPlayScratch* owned) noexcept {
        if (owned == nullptr ||
            !owned->storage.deferredContainerOwner.active) return retry();
        auto& owner = owned->storage.deferredContainerOwner;
        using Lease = EngineActionPlayStorage::DeferredContainerOwner::LeaseDisposition;
        if (!owner.resourcesReleased ||
            owned->storage.variableControlRollbackStage !=
                EngineActionPlayStorage::VariableControlRollbackStage::ParentReleased) {
            owner.retryRequested = true;
            if (newPageStartBlocker != nullptr) *newPageStartBlocker = 0;
            return TimelineDeferredMaterializeStatus::RetainedOwned;
        }
        if (owner.lease != Lease::RecordOwns || owned->row != nullptr ||
            !owned->storage.ownerLedger.Empty() ||
            owned->playableTreeExecutor.OwnerTokenCount() != 0) {
            owner.fault = true;
            engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
            if (newPageStartBlocker != nullptr) *newPageStartBlocker = 0;
            return TimelineDeferredMaterializeStatus::RetainedOwned;
        }
        if (!ReleaseImmediateActionPlayableLease(engine, owned, false)) {
            if (engine.runtimeRecreateRequired ||
                !engine.HasObservedOriginalPreparingStorageWait(owned->storage)) {
                owner.fault = true;
                engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
            }
            if (newPageStartBlocker != nullptr) *newPageStartBlocker = 0;
            return TimelineDeferredMaterializeStatus::RetainedOwned;
        }
        owner.active = false;
        if (!ResetImmediateActionPlayScratch(engine, owned)) {
            owner.active = true;
            owner.fault = true;
            engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
            if (newPageStartBlocker != nullptr) *newPageStartBlocker = 0;
            return TimelineDeferredMaterializeStatus::RetainedOwned;
        }
        const auto result = retry();
        if (result == TimelineDeferredMaterializeStatus::Retry) return result;
        failPlay(VN_RUNTIME_RECREATE_REQUIRED,
                 ActionTerminalReason::GenerationExhausted);
        return finalize();
    };
    if (record.pendingPlayFiring) {
        ActionFiringStepResult play{};
        if (engine.actionFirings.CaptureStep(record.pendingPlayFiring, record.pendingPlayStepIndex, &play) &&
            play.state == ActionStepState::AwaitingMaterialization) return retry();
        engine.actionFirings.ObserveStepExecution(record.firing, record.stepIndex);
        settleStopLeaf(record.stoppedBeforeOnset, VN_OK, ActionTerminalReason::None);
        if (record.stoppedBeforeOnset &&
            !engine.actionFirings.CompleteAuthoredStop(record.firing, record.executionOrdinal))
            engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
        return finalize();
    }
    if (record.step.opcode == ActionOpcodeV1::Stop &&
        plan.deferredStopRoot == 0) {
        engine.actionFirings.ObserveStepExecution(record.firing, record.stepIndex);
        return finalize();
    }
    if (record.step.opcode == ActionOpcodeV1::Stop) {
        const auto begin = (record.firstRowFrame + engine.config.blockFrames - 1u) / engine.config.blockFrames;
        if (claim.intent.leadFrames != 0 && begin > rendered) {
            return RetryActionDeferredClaim(engine, claim.token, recordToken, begin)
                       ? TimelineDeferredMaterializeStatus::Retry
                       : TimelineDeferredMaterializeStatus::NotOwned;
        }
        // Playback which outlives a late Stop would never end.
        planned.deferredFrame = std::max(planned.deferredFrame, engine.timelinePool.PublishCutoffFrame());
    } else if (record.intendedBoundaryFrame != 0 &&
        (engine.timelinePool.PublishCutoffFrame() >
             record.intendedBoundaryFrame || delayedPlayExpired())) {
        if (awaitingStop) return retainMissedMembers();
        failPlay(VN_BACKPRESSURE, ActionTerminalReason::Deadline);
        return finalize();
    }
    if (record.step.opcode == ActionOpcodeV1::Stop &&
        !ResolveImmediateActionStopFadeFrames(
            record.step.fade, engine.config.mixRate.SampleRate(),
            &planned.fadeFrames)) {
        settleStopLeaf(false, VN_CAPABILITY_UNAVAILABLE,
                       ActionTerminalReason::CapabilityUnavailable);
        return finalize();
    }

    if (record.step.opcode == ActionOpcodeV1::Play) {
        bool prerequisiteHeld = false;
        ActionDeferredPairState fault{};
        if (!engine.actionDeferredRecords.InspectClaimedPlayPrerequisites(
                &engine.timelineDeferred, claim.token, recordToken, &prerequisiteHeld, &fault)) {
            engine.lastDeferredPairFault = fault;
            engine.hasDeferredPairFault = true;
            return TimelineDeferredMaterializeStatus::NotOwned;
        }
        if (prerequisiteHeld) return retry(true);
        // Leave the last slot for an earlier music decision while another
        // host interval still leaves this entry its full installation lead.
        // A retired slot has no playback owner. Let the stream batch watch
        // for detachment instead of deferring past the last viable host pull.
        if (record.pendingMediaEntry && target > rendered && engine.musicSession) {
            const auto interval = std::max<std::uint64_t>(1, engine.controlUpdateQuanta);
            const auto lead = std::max<std::uint64_t>(engine.timelinePool.PublishLeadQuanta(), interval + 1);
            const bool needsStream = prebuffer && !prebuffer->HasStreams();
            if (target - rendered >= lead + interval &&
                (EarlierMusicNeedsCapacity(engine, record.intendedBoundaryFrame, plan.playCount, needsStream) ||
                 (needsStream && engine.config.maxStreams &&
                  engine.streams.FreeOrRetiringSlotCount() <= engine.pendingStreamReservations))) return retry(true);
        }
        const std::uint64_t targetFrame =
            record.intendedBoundaryFrame != 0
                ? record.intendedBoundaryFrame
                : ActionImmediateStartFrame(engine);
        plan.pageWindowAdmitted = EnsurePlayableTimelineWindowAtFrame(
            engine, targetFrame, &plan.admittedImmediateFrame, true);
        if (record.intendedBoundaryFrame != 0 &&
            (engine.timelinePool.PublishCutoffFrame() >
                 record.intendedBoundaryFrame || delayedPlayExpired())) {
            if (awaitingStop) return retainMissedMembers();
            failPlay(VN_BACKPRESSURE, ActionTerminalReason::Deadline);
            return finalize();
        }
        if (!plan.pageWindowAdmitted) return retry(true);
    }

    std::shared_ptr<EngineFixedSoundStart> fixed;
    if (record.soundGroup) {
        const auto sources = PrepareSoundGroupSources(engine, plan, record);
        if (sources == VN_BACKPRESSURE) return retry();
        if (sources != VN_OK) {
            failPlay(sources, ActionDeferredTerminalReason(sources));
            return finalize();
        }
        if (record.intendedBoundaryFrame != 0 &&
            std::all_of(record.soundGroup->begin(), record.soundGroup->end(), [](const auto& member) {
                return member.step.target.kind == ActionTargetKindV1::Sound;
            })) {
            try {
                fixed = std::make_shared<EngineFixedSoundStart>();
                fixed->members.reserve(plan.playCount);
                fixed->arms.reserve(plan.playCount);
            } catch (const std::bad_alloc&) {
                detail::RecordCurrentLogicAllocFailure(detail::LogicAllocSite::EngineStorage);
                failPlay(VN_OUT_OF_MEMORY, ActionDeferredTerminalReason(VN_OUT_OF_MEMORY));
                return finalize();
            }
        }
    }
    if (prebuffer && prebuffer->HasReadiness()) {
        const auto ready = prebuffer->Readiness();
        if (ready == VN_BACKPRESSURE) return retry();
        if (ready != VN_OK) {
            failPlay(ready, ActionDeferredTerminalReason(ready));
            return finalize();
        }
    }
    const bool reserved = [&]() noexcept {
        DeferredStreamBatch::Scope scope(prebuffer);
        if (!ReserveImmediateActionPlays(&plan, plan.playCount + plan.stopCount)) return false;
        const auto ready = prebuffer ? prebuffer->Readiness() : VN_OK;
        if (ready != VN_OK || awaitingStop) {
            ReleaseImmediateActionPlays(&plan, plan.playCount + plan.stopCount);
            plan.result = ready == VN_OK ? VN_BACKPRESSURE : ready;
            return false;
        }
        if (prebuffer) prebuffer->TransferToVoices();
        return true;
    }();
    auto* container = plan.deferredContainerOwnerRequested
        ? FindImmediateActionPlay(plan, 0) : nullptr;
    const bool ownsContainer = container && container->storage.deferredContainerOwner.active;
    if (!reserved) {
        if (record.step.opcode == ActionOpcodeV1::Stop) {
            if (DeferredCapacityRefused(plan.result)) return retry();
            settleStopLeaf(false, plan.result,
                           ActionDeferredTerminalReason(plan.result));
            return finalize();
        }
        const bool retryable = !plan.queueProgramCapacityRefused && DeferredCapacityRefused(plan.result);
        if (retryable && !blocksCommittedPage()) return retryOwnedContainer(container);
        const VnResult result = retryable ? VN_BACKPRESSURE : plan.result;
        const auto reason = retryable ? ActionTerminalReason::Deadline : ActionDeferredTerminalReason(result);
        if (ownsContainer) return failOwnedContainer(container, result, reason);
        failPlay(result, reason);
        return finalize();
    }

    // Opening a source can overlap a host burst. Recheck after reservation,
    // while the new voices and their commands can still roll back together.
    if (installingStream &&
        claim.intent.soundTiming == DeferredSoundTiming::Fixed && !ownsContainer &&
        delayedPlayExpired()) {
        ReleaseImmediateActionPlays(&plan, plan.playCount + plan.stopCount);
        failPlay(VN_BACKPRESSURE, ActionTerminalReason::Deadline);
        return finalize();
    }
    if (record.soundGroup) {
        forEachStep([&](const auto& member, std::uint32_t) {
            engine.actionFirings.ObserveStepExecution(member.firing, member.stepIndex);
        });
        CommitImmediateActionPlays(&plan, plan.playCount + plan.stopCount, firing.acceptedLogicSequence);
        CommitImmediateActionCommandHead(&plan, 0, firing.acceptedLogicSequence);
        if (!plan.playCommitSucceeded || !plan.commandHeadCommitSucceeded) {
            failPlay(VN_RUNTIME_RECREATE_REQUIRED, ActionTerminalReason::GenerationExhausted);
            return finalize();
        }
        forEachStep([&](const auto& member, std::uint32_t index) {
            auto* attempt = FindImmediateActionPlay(plan, index);
            if (!attempt || !attempt->row || !attempt->row->rootInstance ||
                attempt->row->phase == EnginePlayableStartPhase::Free) {
                engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
                return;
            }
            auto& row = *attempt->row;
            if (fixed && !row.zeroWorkMarker) {
                fixed->members.push_back({row.identity, row.ownerInstance, row.ownerEpoch, row.invocationGeneration});
                fixed->arms.push_back(row.arm);
                row.pendingFixedSoundPrebuffer = row.usesCapturedVoice && row.capturedVoice.Facts().streamed;
                row.fixedSoundStart = fixed;
            }
            BlockNewPageStart(attempt->row, newPageStartBlocker);
            auto result = DeferredActionResult(member, ActionStepState::Active, VN_OK, ActionTerminalReason::None);
            result.producedPlayableInstance = PublicPlayableInstance(*attempt->row);
            result.producedServiceSlot = attempt->row->identity.slot;
            if (!TransitionActionDeferredStep(engine, member, result) || !TransferFrontierAttempt(engine, *attempt))
                engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
        });
        return finalize();
    }
    if (record.step.opcode == ActionOpcodeV1::Play &&
        record.targetPackLease.leaseToken != 0) {
        const VnResult retagged = engine.RetagOriginalDeferredPack(
            recordToken, record.targetPackLease);
        if (retagged == VN_BACKPRESSURE) {
            ReleaseImmediateActionPlays(&plan, plan.playCount + plan.stopCount);
            return retryOwnedContainer(FindImmediateActionPlay(plan, 0));
        }
        if (retagged != VN_OK) {
            if (ownsContainer) return failOwnedContainer(container, retagged, ActionDeferredTerminalReason(retagged));
            ReleaseImmediateActionPlays(&plan, plan.playCount + plan.stopCount);
            failPlay(retagged, ActionDeferredTerminalReason(retagged));
            return finalize();
        }
        auto* attempt = FindImmediateActionPlay(plan, 0);
        if (attempt == nullptr) {
engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
            return finalize();
        }
        auto& scratch = *attempt;
        if (scratch.row != nullptr) {
            scratch.row->Invocation().packLease = record.targetPackLease;
            scratch.row->Invocation().packPlaybackView = scratch.packPlaybackView;
        }
        auto& retained = scratch.storage.ordinaryDeferredRollback;
        const std::size_t attemptSlot = engine.actionPlayScratch.IndexOf(scratch);
        if (record.step.target.kind == ActionTargetKindV1::Sound) {
        if (scratch.row == nullptr ||
            attemptSlot >= engine.actionPlayScratch.size() ||
            scratch.row->queueMode ||
            scratch.row->variableControlInstance.Valid() ||
            scratch.row->schedule.eventCount != 1 ||
            scratch.row->runtimeProgram.payloadCount != 1 ||
            scratch.row->runtimeProgram.payloads == nullptr ||
            scratch.row->runtimeProgram.payloads[0].kind !=
                TimelineEventKind::Start ||
            retained.active ||
            scratch.row->privateOrdinaryDeferredRollbackGeneration != 0) {
            engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
            return TimelineDeferredMaterializeStatus::NotOwned;
        }
        retained.poolToken = claim.token;
        retained.recordToken = recordToken;
        retained.firing = record.firing;
        retained.targetLease = record.targetPackLease;
        retained.service = scratch.row->identity;
        retained.partition = scratch.row->partition;
        retained.invocationGeneration = scratch.row->invocationGeneration;
        retained.startFrame = scratch.row->startFrame;
        retained.recordOwnsLease = true;
        retained.active = true;
        scratch.row->privateOrdinaryDeferredRollbackSlot =
            static_cast<std::uint32_t>(attemptSlot);
        scratch.row->privateOrdinaryDeferredRollbackGeneration =
            scratch.storage.generation;
        engine.actionFirings.ObserveStepExecution(record.firing, record.stepIndex);
        CommitImmediateActionPlays(&plan, plan.playCount + plan.stopCount, firing.acceptedLogicSequence);
        CommitImmediateActionCommandHead(&plan, 0, firing.acceptedLogicSequence);
        const bool startLive =
            plan.playCommitSucceeded && scratch.row != nullptr &&
            scratch.row->rootInstance != 0 &&
            scratch.row->phase != EnginePlayableStartPhase::Free;
        if (startLive) {
            scratch.row->privateOrdinaryDeferredRollbackSlot = UINT32_MAX;
            scratch.row->privateOrdinaryDeferredRollbackGeneration = 0;
            retained.active = false;
            scratch.row->pendingFixedSoundPrebuffer =
                claim.intent.soundTiming == DeferredSoundTiming::Fixed && record.step.target.kind == ActionTargetKindV1::Sound &&
                detail::ActionTimelineWorker::CurrentService() &&
                scratch.row->usesCapturedVoice && scratch.row->capturedVoice.Facts().streamed;
            BlockNewPageStart(scratch.row, newPageStartBlocker);
            ActionFiringStepResult result = DeferredActionResult(
                record, ActionStepState::Active, VN_OK,
                ActionTerminalReason::None);
            result.producedPlayableInstance = PublicPlayableInstance(*scratch.row);
            result.producedServiceSlot = scratch.row->identity.slot;
            (void)TransitionActionDeferredStep(engine, record, result);
            if (!TransferFrontierAttempt(engine, scratch))
engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
            return keepLease();
        }
        failPlay(VN_RUNTIME_RECREATE_REQUIRED,
                 ActionTerminalReason::GenerationExhausted);
        retained.allowFinalization = true;
        if (retained.active)
            (void)ReleaseImmediateActionPlay(engine, &scratch, &plan);
        if (retained.active && !retained.rowReleased &&
            newPageStartBlocker != nullptr)
            *newPageStartBlocker = std::min(*newPageStartBlocker,
                                            retained.startFrame);
        return retained.active
            ? TimelineDeferredMaterializeStatus::RetainedOwned
            : TimelineDeferredMaterializeStatus::Consumed;
        }
    }

    engine.actionFirings.ObserveStepExecution(record.firing, record.stepIndex);
    CommitImmediateActionPlays(&plan, plan.playCount + plan.stopCount, firing.acceptedLogicSequence);
    CommitImmediateActionCommandHead(&plan, 0, firing.acceptedLogicSequence);
    if (!plan.playCommitSucceeded) {
        if (record.step.opcode == ActionOpcodeV1::Stop) {
            settleStopLeaf(false, VN_RUNTIME_RECREATE_REQUIRED,
                           ActionTerminalReason::GenerationExhausted);
        } else {
            failPlay(VN_RUNTIME_RECREATE_REQUIRED,
                     ActionTerminalReason::GenerationExhausted);
        }
        if (ownsContainer) {
            auto* owned = FindImmediateActionPlay(plan, 0);
            if (owned == nullptr ||
                !owned->storage.deferredContainerOwner.active) {
                engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
                return TimelineDeferredMaterializeStatus::NotOwned;
            }
            owned->storage.deferredContainerOwner.allowFinalization = true;
            (void)ReleaseImmediateActionPlay(engine, owned, &plan);
            if (newPageStartBlocker != nullptr &&
                owned->storage.deferredContainerOwner.active &&
                !owned->storage.deferredContainerOwner.resourcesReleased)
                *newPageStartBlocker = std::min(*newPageStartBlocker,
                    owned->storage.deferredContainerOwner.earliestFrame);
            return owned->storage.deferredContainerOwner.active
                ? TimelineDeferredMaterializeStatus::RetainedOwned
                : TimelineDeferredMaterializeStatus::Consumed;
        }
        return finalize();
    }
    if (record.step.opcode == ActionOpcodeV1::Stop) {
        settleStopLeaf(plan.stopCaptureCount != 0, VN_OK,
                       ActionTerminalReason::None);
        return finalize();
    }
    auto* attempt = FindImmediateActionPlay(plan, 0);
    if (attempt == nullptr || attempt->row == nullptr ||
        attempt->row->rootInstance == 0 ||
        attempt->row->phase == EnginePlayableStartPhase::Free) {
engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
        failPlay(VN_RUNTIME_RECREATE_REQUIRED,
                 ActionTerminalReason::GenerationExhausted);
        return finalize();
    }
    auto& scratch = *attempt;
    BlockNewPageStart(scratch.row, newPageStartBlocker);
    ActionFiringStepResult result = DeferredActionResult(
        record, ActionStepState::Active, VN_OK, ActionTerminalReason::None);
    result.producedPlayableInstance = PublicPlayableInstance(*scratch.row);
    result.producedServiceSlot = scratch.row->identity.slot;
    (void)TransitionActionDeferredStep(engine, record, result);
    if (!TransferFrontierAttempt(engine, scratch)) {
        if (scratch.storage.deferredContainerOwner.active) {
            auto& owner = scratch.storage.deferredContainerOwner;
            auto* row = scratch.row;
            const bool exact = row != nullptr && scratch.variableControlCommitted &&
                !row->queueMode && row->variableControlIndependentFrontier &&
                row->frontierEntry.Valid() && owner.attemptGeneration == scratch.storage.generation &&
                owner.service == row->identity &&
                owner.partition.slot == row->partition.slot &&
                owner.partition.generation == row->partition.generation &&
                owner.invocationGeneration == row->invocationGeneration &&
                engine.playablePartitions.Owns(row->partition, row->identity) &&
                engine.playablePartitions.Published(row->partition, row->identity) &&
                scratch.queueFutureAttemptCount == 0;
            if (exact) {
                const auto* activation = engine.decisions.ResolveFrontierActivation(
                    row->frontierEntry.coordinator);
                if (activation != nullptr &&
                    activation->Descriptor().entry == row->frontierEntry) {
                    owner.stoppingEntry = row->frontierEntry;
                    owner.stoppingPrimary = activation->Descriptor().primary;
                    owner.stoppingBlockerFrame = 0;
                    owner.stoppingBlockerHeld = true;
                    scratch.storage.phase = harken::EngineFrontierAttemptPhase::PublishedStopping;
                    row->publishedDeferredStoppingSlot = engine.actionPlayStorage.IndexOf(scratch.storage);
                    row->publishedDeferredStoppingGeneration = scratch.storage.generation;
                    if (newPageStartBlocker != nullptr) *newPageStartBlocker = 0;
                } else engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
            } else engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
            owner.rollbackRequested = true;
            owner.allowFinalization = true;
            return TimelineDeferredMaterializeStatus::RetainedOwned;
        }
        engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
    } else if (scratch.storage.deferredContainerOwner.active) {
        auto& owner = scratch.storage.deferredContainerOwner;
        if (owner.lease != harken::EngineActionPlayStorage::
                DeferredContainerOwner::LeaseDisposition::RowOwns) {
            owner.fault = true;
            engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
            return TimelineDeferredMaterializeStatus::RetainedOwned;
        }
        owner.active = false;
    }
    return keepLease();
}

TimelineDeferredMaterializeStatus MaterializeActionDeferredClaim(
    Engine& engine, const DeferredIntentClaim& claim,
    std::uint64_t currentQuantum,
    std::uint64_t* newPageStartBlocker) noexcept {
    ActionDeferredRecordToken recordToken{};
    ActionDeferredRecord record{};
    if (!engine.actionDeferredRecords.Claim(claim, &recordToken, &record)) {
        return TimelineDeferredMaterializeStatus::NotOwned;
    }
    ActionFiringSnapshot firing{};
    const bool captured = engine.actionFirings.Capture(record.firing, &firing);
    const bool ownerCurrent = ActionDeferredOwnerCurrent(engine, record);
    const bool emitterCurrent =
        record.emitter == 0 || engine.emitters.IsLive(record.emitter);
    const bool cancelled =
        !captured || firing.cancellationEpoch != record.ownerCancellationEpoch ||
        firing.state != ActionFiringState::Active || !ownerCurrent ||
        !emitterCurrent;
    if (cancelled) {
        if (!captured) {
engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
        } else if (firing.state == ActionFiringState::Active &&
                   (!ownerCurrent || !emitterCurrent)) {
            const ActionTerminalReason reason =
                !ownerCurrent &&
                        record.owner.kind == ActionFiringOwnerKind::DirectWorld
                    ? ActionTerminalReason::WorldReplaced
                    : ActionTerminalReason::TargetGone;
            if (!engine.actionFirings.MarkTreeStopping(record.firing, reason)) {
engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
            }
        } else if (firing.state == ActionFiringState::Active) {
engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
        }
        return FinalizeOrRetainActionDeferredClaim(engine, claim.token, recordToken, record);
    }
    harken::detail::ActionTimelineWorker::DeferredScope deferredScope(recordToken);
    if (record.step.opcode == ActionOpcodeV1::Reset) {
        return MaterializeActionDeferredReset(
            engine, claim, recordToken, record, firing, currentQuantum);
    }
    if (record.step.opcode == ActionOpcodeV1::Play ||
        record.step.opcode == ActionOpcodeV1::Stop) {
        return MaterializeActionDeferredPlayOrStop(
            engine, claim, recordToken, record, firing, currentQuantum,
            newPageStartBlocker);
    }
    if (record.step.opcode == ActionOpcodeV1::PostAction) {
        return MaterializeActionDeferredPostAction(
            engine, claim, recordToken, record, firing, currentQuantum, newPageStartBlocker);
    }
    if (record.step.opcode != ActionOpcodeV1::SetVariable) {
        const ActionFiringStepResult result = DeferredActionResult(
            record, ActionStepState::Failed, VN_CAPABILITY_UNAVAILABLE,
            ActionTerminalReason::CapabilityUnavailable);
        (void)engine.actionFirings.TransitionStep(
            record.firing, record.stepIndex,
            ActionStepState::AwaitingMaterialization, result);
        return FinalizeOrRetainActionDeferredClaim(engine, claim.token, recordToken, record);
    }
    if (record.intendedBoundaryFrame != 0 &&
        engine.timelinePool.PublishCutoffFrame() >
            record.intendedBoundaryFrame) {
        const ActionFiringStepResult result = DeferredActionResult(
            record, ActionStepState::Failed, VN_BACKPRESSURE,
            ActionTerminalReason::Deadline);
        (void)engine.actionFirings.TransitionStep(
            record.firing, record.stepIndex,
            ActionStepState::AwaitingMaterialization, result);
        return FinalizeOrRetainActionDeferredClaim(engine, claim.token, recordToken, record);
    }
    VariableCallObservation observation = ObserveVariableCallAt(
        engine.variables.CurrentWorldGeneration(),
        engine.variables.CurrentTransportEpoch(), engine.config.blockFrames,
        record.intendedBoundaryFrame, record.intendedBoundaryFrame);
    observation.requestedEffectiveFrame = record.intendedBoundaryFrame;
    PreparedVariableWriteToken prepared{};
    VariableAcceptResult accepted{};
    accepted.result = VN_STALE_HANDLE;
    if (const auto* backing = engine.actionFirings.VariableResultBackingFor(record.firing)) {
        auto outcomes = backing->outcomes.Use();
        auto queries = backing->queries.Use();
        auto expired = backing->expired.Use();
        accepted = record.step.scope == ActionScopeV1::Global
            ? engine.variables.PrepareGlobalWrite(
                  record.step.target.stableId,
                  std::bit_cast<float>(record.step.valueBits), observation,
                  record.executionOrdinal, &prepared,
                  VariableWriterIdentityV1::Action)
            : engine.variables.PrepareEmitterWrite(
                  record.emitter, record.step.target.stableId,
                  std::bit_cast<float>(record.step.valueBits), observation,
                  record.executionOrdinal, engine.emitters, &prepared,
                  VariableWriterIdentityV1::Action);
    }
    bool missedDeadline = false;
    if (accepted.result == VN_OUT_OF_MEMORY || accepted.result == VN_BACKPRESSURE ||
        accepted.result == VN_NO_VARIABLE ||
        accepted.result == VN_VARIABLE_TRANSACTION_EXHAUSTED) {
        if (!DeferredCapacityDeadlineReached(engine, record.intendedBoundaryFrame)) {
            const auto next = currentQuantum == UINT64_MAX ? UINT64_MAX : currentQuantum + 1u;
            return RetryActionDeferredClaim(engine, claim.token, recordToken, next)
                       ? TimelineDeferredMaterializeStatus::Retry
                       : TimelineDeferredMaterializeStatus::NotOwned;
        }
        // Preserve allocation failure as the cause when the retry window closes.
        missedDeadline = accepted.result != VN_OUT_OF_MEMORY;
        if (missedDeadline) accepted.result = VN_BACKPRESSURE;
    }
    if (accepted.result != VN_OK) {
        const ActionFiringStepResult result = DeferredActionResult(
            record, ActionStepState::Failed, accepted.result,
            missedDeadline ? ActionTerminalReason::Deadline : ActionDeferredTerminalReason(accepted.result));
#if HARKEN_ENGINE_DEV
        MonitorVariableResultFacts facts{};
        facts.request = firing.playbackRequest;
        facts.emitterOrigin = firing.emitterOrigin;
        facts.projectId = firing.owner.projectId;
        facts.variableId = record.step.target.stableId;
        facts.worldGeneration = observation.world;
        facts.actionFiring = record.firing;
        facts.executionOrdinal = record.executionOrdinal;
        facts.result = accepted.result;
        facts.value = std::bit_cast<float>(record.step.valueBits);
        facts.emitterScope = record.step.scope == ActionScopeV1::Emitter;
        ObserveMonitorVariableResult(facts);
#endif
        (void)engine.actionFirings.TransitionStep(
            record.firing, record.stepIndex,
            ActionStepState::AwaitingMaterialization, result);
        return FinalizeOrRetainActionDeferredClaim(engine, claim.token, recordToken, record);
    }
    const LogicCommitSequence sequence = firing.acceptedLogicSequence;
    if (sequence == 0) {
        engine.variables.CancelPreparedWrite(&prepared);
        const ActionFiringStepResult result = DeferredActionResult(
            record, ActionStepState::Failed, VN_RUNTIME_RECREATE_REQUIRED,
            ActionTerminalReason::GenerationExhausted);
        (void)engine.actionFirings.TransitionStep(
            record.firing, record.stepIndex,
            ActionStepState::AwaitingMaterialization, result);
        return FinalizeOrRetainActionDeferredClaim(engine, claim.token, recordToken, record);
    }
    engine.variables.BindPreparedMonitorRequest(prepared, firing.playbackRequest,
        firing.emitterOrigin, record.firing, firing.owner.projectId);
    engine.actionFirings.ObserveStepExecution(record.firing, record.stepIndex);
    engine.variables.CommitPreparedWrite(&prepared, sequence);
    const ActionFiringStepResult result = DeferredActionResult(
        record, ActionStepState::Succeeded, VN_OK,
        ActionTerminalReason::None);
    (void)engine.actionFirings.TransitionStep(
        record.firing, record.stepIndex,
        ActionStepState::AwaitingMaterialization, result);
    return FinalizeOrRetainActionDeferredClaim(engine, claim.token, recordToken, record);
}

TimelineDeferredMaterializeStatus MaterializeActionDeferredReset(
    Engine& engine, const DeferredIntentClaim& claim,
    ActionDeferredRecordToken recordToken,
    const ActionDeferredRecord& record,
    const ActionFiringSnapshot& firing,
    std::uint64_t currentQuantum) noexcept {
    const ContainerProgramViewV3* container = nullptr;
    if (record.targetPackLease.leaseToken != 0) {
        if (engine.packComposition.ValidateLease(record.targetPackLease) != VN_OK ||
            engine.packs.ValidateResourceClosure(
                record.targetPackLease.resourceClosureToken) != VN_OK) {
            const ActionFiringStepResult result = DeferredActionResult(
                record, ActionStepState::Failed, VN_CONTENT_NOT_LOADED,
                ActionTerminalReason::TargetGone);
            (void)TransitionActionDeferredStep(engine, record, result);
            return FinalizeOrRetainActionDeferredClaim(engine, claim.token, recordToken, record);
        }
        container = engine.packComposition.FindContainerAtLease(
            record.targetPackLease, record.step.target.stableId);
    } else if (engine.packComposition.Authority() == PackAuthorityMode::Pack) {
        container = nullptr;
    } else {
        container = FindDeferredContainer(engine, record.step.target.stableId);
    }
    const auto finish = [&](ActionStepState state, VnResult result,
                            ActionTerminalReason reason) noexcept {
        const ActionFiringStepResult step =
            DeferredActionResult(record, state, result, reason);
        (void)TransitionActionDeferredStep(engine, record, step);
        return FinalizeOrRetainActionDeferredClaim(engine, claim.token, recordToken, record);
    };
    if (container && container->programSemanticFingerprint != record.step.target.expectedProgramSemanticFingerprint)
        return finish(ActionStepState::Failed, VN_BAD_CURRENT_WORLD, ActionTerminalReason::TargetGone);
    if (record.intendedBoundaryFrame != 0 &&
        engine.timelinePool.PublishCutoffFrame() >
            record.intendedBoundaryFrame) {
        return finish(ActionStepState::Failed, VN_BACKPRESSURE,
                      ActionTerminalReason::Deadline);
    }
    const LogicCommitSequence sequence = firing.acceptedLogicSequence;
    if (sequence == 0) {
        return finish(ActionStepState::Failed, VN_RUNTIME_RECREATE_REQUIRED,
                      ActionTerminalReason::GenerationExhausted);
    }
    const auto retry = [&]() noexcept {
        const std::uint64_t next = currentQuantum == UINT64_MAX
                                       ? UINT64_MAX
                                       : currentQuantum + 1u;
        return RetryActionDeferredClaim(engine, claim.token, recordToken, next)
                   ? TimelineDeferredMaterializeStatus::Retry
                   : TimelineDeferredMaterializeStatus::NotOwned;
    };
    const auto retryCapacity = [&]() noexcept {
        if (DeferredCapacityDeadlineReached(engine, record.intendedBoundaryFrame))
            return finish(ActionStepState::Failed, VN_BACKPRESSURE, ActionTerminalReason::Deadline);
        return retry();
    };
    if (!container) {
        const auto status = ScheduleDeferredMusicReset(engine, record, sequence);
        if (status == VN_BACKPRESSURE) return retryCapacity();
        if (status != VN_OK)
            return finish(ActionStepState::Failed, status, ActionTerminalReason::TargetGone);
        engine.actionFirings.ObserveStepExecution(record.firing, record.stepIndex);
        return finish(ActionStepState::Succeeded, VN_OK, ActionTerminalReason::None);
    }
    if (container->mode == ContainerModeV1::VariableControl) {
        engine.actionFirings.ObserveStepExecution(record.firing, record.stepIndex);
        return finish(ActionStepState::NoOp, VN_OK, ActionTerminalReason::None);
    }
    const WorldGeneration world = record.targetPackLease.leaseToken != 0
                                      ? record.targetPackLease.compositeGeneration
                                      : engine.variables.CurrentWorldGeneration();
    if (container->mode == ContainerModeV1::Random ||
        container->mode == ContainerModeV1::Sequence) {
        SelectionMemoryKeyV1 key{};
        const MemoryScopeV1 memoryScope =
            record.step.scope == ActionScopeV1::Global ? MemoryScopeV1::Global
                                                       : MemoryScopeV1::Emitter;
        if (!MakeSelectionMemoryResetKey(world, *container, memoryScope,
                                         record.emitter, &key)) {
            return finish(ActionStepState::Failed, VN_INVALID_ARG,
                          ActionTerminalReason::RuntimeError);
        }
        std::uint32_t selectionEvent = 0;
        if (!EngineActionPlayStorage::InitialSelectionContext::EventBegin(record.executionOrdinal, &selectionEvent))
            return finish(ActionStepState::Failed, VN_BACKPRESSURE, ActionTerminalReason::RuntimeError);
        bool idempotent = false;
        const SelectionMemoryStatusV1 status = ApplySelectionMemoryReset(
            engine, key, sequence, selectionEvent,
            record.intendedBoundaryFrame, &idempotent,
            harken::MakeMonitorControlCause(firing.playbackRequest, record.firing, 0, record.executionOrdinal), record.stepIndex);
        if (status == SelectionMemoryStatusV1::Capacity) return retryCapacity();
        if (status != SelectionMemoryStatusV1::Ok) {
            return finish(ActionStepState::Failed, VN_DEVICE_ERROR,
                          ActionTerminalReason::RuntimeError);
        }
        return finish(idempotent ? ActionStepState::NoOp
                                : ActionStepState::Succeeded,
                      VN_OK, ActionTerminalReason::None);
    }
    if (container->mode == ContainerModeV1::RandomQueue ||
        container->mode == ContainerModeV1::SequenceQueue) {
        if (record.step.scope != ActionScopeV1::Emitter) {
            return finish(ActionStepState::Failed, VN_BAD_CURRENT_WORLD,
                          ActionTerminalReason::CapabilityUnavailable);
        }
        bool prerequisiteHeld = false;
        ActionDeferredPairState fault{};
        if (!engine.actionDeferredRecords.InspectClaimedResetPrerequisites(
                &engine.timelineDeferred, claim.token, recordToken, &prerequisiteHeld, &fault)) {
            engine.lastDeferredPairFault = fault;
            engine.hasDeferredPairFault = true;
            return TimelineDeferredMaterializeStatus::NotOwned;
        }
        if (prerequisiteHeld) return retry();
        bool idempotent = false;
        const auto status = MaterializeClaimedQueueReset(engine, claim, recordToken,
            record, firing, *container, &idempotent);
        if (status == VN_BACKPRESSURE) return retryCapacity();
        if (status != VN_OK)
            return finish(ActionStepState::Failed, status, ActionDeferredTerminalReason(status));
        return finish(idempotent ? ActionStepState::NoOp
                                : ActionStepState::Succeeded,
                      VN_OK, ActionTerminalReason::None);
    }
    return finish(ActionStepState::Failed, VN_CAPABILITY_UNAVAILABLE,
                  ActionTerminalReason::CapabilityUnavailable);
}

// A host can withdraw the observer after rendering its Stop but before
// the worker sees that block. Settle just the original pending Play now.
// The next claim still owns the media batch, sibling selection and leases.
static bool PreserveRenderedStop(Engine& engine, const ActionDeferredRecord& stop,
                                 std::uint64_t rendered) noexcept {
    if (rendered <= stop.intendedBoundaryFrame / engine.config.blockFrames) return true;
    ActionFiringStepResult step{};
    if (!engine.actionFirings.CaptureStep(stop.pendingPlayFiring, stop.pendingPlayStepIndex, &step) ||
        step.state != ActionStepState::AwaitingMaterialization) return true;
    auto& table = engine.actionDeferredRecords;
    for (std::uint32_t slot = 0; slot < table.Capacity(); ++slot) {
        ActionDeferredRecordToken token{};
        ActionDeferredRecord play{};
        ActionDeferredRecordState state{};
        if (!table.CaptureAt(slot, &token, &play, &state) || state != ActionDeferredRecordState::Held ||
            !play.TracksPendingStops() || play.firing != stop.pendingPlayFiring ||
            engine.OriginalDeferredHeldCancellationPending(token)) continue;
        if (play.soundGroup) {
            const auto member = std::find_if(play.soundGroup->begin(), play.soundGroup->end(),
                [&](const auto& row) { return row.step.authoredEventIndex == stop.pendingPlayStepIndex; });
            if (member == play.soundGroup->end()) continue;
            play.step = member->step;
            play.stepIndex = member->step.authoredEventIndex;
            play.executionOrdinal = member->executionOrdinal;
        } else if (play.stepIndex != stop.pendingPlayStepIndex) continue;
        if (play.intendedBoundaryFrame && stop.intendedBoundaryFrame > play.intendedBoundaryFrame) return true;
        const auto status = table.StopBeforeOnset(engine.timelineDeferred, play.firing, play.stepIndex,
            stop.intendedBoundaryFrame, rendered, engine.config.blockFrames);
        if (status != PendingStopState::Applied || !FinishStoppedPlay(engine, play)) return false;
        // Reselect once. Subsequent retries must keep waiting on the same
        // borrowed streams of the surviving group members.
        if (play.soundGroup && play.playInputs && play.playInputs->prebuffer)
            play.playInputs->prebuffer->Reselect();
        return true;
    }
    return true;
}

static bool CancelDeferredRange(Engine& engine, ActionDeferredCancelMatch match,
    std::uint64_t value, ActionTerminalReason reason, std::uint32_t first,
    std::uint32_t end, bool indexed) noexcept {
    bool ok = true;
    const auto rendered = engine.mixer.BlocksRendered();
    for (std::uint32_t i = first; i < end; ++i) {
        const auto* target = indexed ? &engine.deferredStopScratch[i] : nullptr;
        const auto slot = target ? target->token.slot : i;
        ActionDeferredRecordToken recordToken{};
        ActionDeferredRecord record{};
        ActionDeferredRecordState state = ActionDeferredRecordState::Free;
        if (!engine.actionDeferredRecords.CaptureAt(
                slot, &recordToken, &record, &state)) {
            continue;
        }
        if (target && target->token.generation != recordToken.generation) continue;
        const bool matches =
            match == ActionDeferredCancelMatch::All ||
            (match == ActionDeferredCancelMatch::Tree &&
             engine.actionFirings.BelongsToTree(value, record.firing)) ||
            (match == ActionDeferredCancelMatch::DirectWorld &&
             record.owner.kind == ActionFiringOwnerKind::DirectWorld &&
             record.owner.worldGeneration == value) ||
            (match == ActionDeferredCancelMatch::Emitter &&
             record.step.scope == ActionScopeV1::Emitter &&
             record.emitter == value);
        if (!matches) {
            continue;
        }
        const bool cancelExactEmitterStep =
            match == ActionDeferredCancelMatch::Emitter &&
            reason == ActionTerminalReason::TargetGone;
        if (cancelExactEmitterStep) {
            const ActionFiringStepResult result = DeferredActionResult(
                record, ActionStepState::Cancelled, VN_OK, reason);
            if (!TransitionActionDeferredStep(engine, record, result)) {
                ok = false;
                continue;
            }
        } else if (reason != ActionTerminalReason::None &&
            !engine.actionFirings.MarkTreeStopping(record.firing, reason)) {
            ok = false;
            continue;
        }
        if (state == ActionDeferredRecordState::CancelRequested) {
            continue;
        }
        if (match == ActionDeferredCancelMatch::Tree && state == ActionDeferredRecordState::Held &&
            record.pendingPlayFiring && !engine.actionFirings.BelongsToTree(value, record.pendingPlayFiring) &&
            !PreserveRenderedStop(engine, record, rendered)) ok = false;
        const ActionDeferredCancelOwnership ownership =
            engine.actionDeferredRecords.RequestCancel(recordToken);
        if (ownership == ActionDeferredCancelOwnership::Claimant) {
            continue;
        }
        if (ownership != ActionDeferredCancelOwnership::Canceller) {
            ok = false;
            continue;
        }
        DeferredIntentToken poolToken{};
        if (!engine.actionDeferredRecords.PoolToken(recordToken,
                                                    &poolToken) ||
            !engine.timelineDeferred.Cancel(poolToken)) {
            ok = false;
            continue;
        }
        engine.MarkOriginalDeferredHeldCancellation(recordToken);
        if (!ReleaseActionDeferredTargetLease(engine, recordToken, record) ||
            !engine.actionDeferredRecords.FinalizeHeld(recordToken)) {
            ok = false;
            continue;
        }
        engine.ForgetFinalizedOriginalDeferredPack(recordToken);
        if (!engine.actionFirings.ReleaseDeferred(record.firing)) ok = false;
    }
    return ok;
}

bool CancelActionDeferred(Engine& engine, ActionDeferredCancelMatch match,
                          std::uint64_t value, ActionTerminalReason reason) noexcept {
    if (!engine.actionDeferredRecords.LiveCount()) return true;
    return CancelDeferredRange(engine, match, value, reason, 0,
        engine.actionDeferredRecords.Capacity(), false);
}

bool StopAllActionTrees(Engine& engine, const MonitorControlCause& cause) noexcept {
    // Snapshot only identities, not leases or media. Preserve the original
    // root and slot order for rendered Stops that refer to a different tree.
    auto& targets = engine.deferredStopScratch;
    std::uint32_t count = 0;
    if (engine.actionDeferredRecords.LiveCount()) {
        for (std::uint32_t slot = 0; slot < engine.actionDeferredRecords.Capacity(); ++slot) {
            ActionDeferredRecordToken token{};
            ActionDeferredRecord record{};
            ActionDeferredRecordState state{};
            if (!engine.actionDeferredRecords.CaptureAt(slot, &token, &record, &state)) continue;
            ActionFiringSnapshot member{};
            if (!engine.actionFirings.Capture(record.firing, &member)) continue;
            if (count >= targets.size()) return false;
            targets[count++] = {member.root, token};
        }
        std::sort(targets.begin(), targets.begin() + count, [](const auto& a, const auto& b) {
            return a.root != b.root ? a.root < b.root : a.token.slot < b.token.slot;
        });
    }
    bool ok = true;
    for (std::uint32_t slot = 0; slot < engine.actionFirings.Capacity(); ++slot) {
        const auto firing = engine.actionFirings.ActiveRootAt(slot);
        if (!firing) continue;
        if (!engine.actionFirings.MarkTreeStopping(firing, ActionTerminalReason::StopRequested, cause)) {
            ok = false;
            continue;
        }
        if (!count) continue;
        const auto first = std::lower_bound(targets.begin(), targets.begin() + count, firing,
            [](const auto& target, ActionFiringHandle root) { return target.root < root; });
        auto end = first;
        while (end != targets.begin() + count && end->root == firing) ++end;
        if (first != end && !CancelDeferredRange(engine, ActionDeferredCancelMatch::Tree, firing,
                ActionTerminalReason::None, static_cast<std::uint32_t>(first - targets.begin()),
                static_cast<std::uint32_t>(end - targets.begin()), true)) ok = false;
    }
    return ok;
}

bool CancelActionDeferredTree(Engine& engine,
                              ActionFiringHandle root) noexcept {
    return CancelActionDeferred(engine, ActionDeferredCancelMatch::Tree, root,
                                ActionTerminalReason::None);
}

bool DrainCancelledActionDeferredClaims(Engine& engine) noexcept {
    if (engine.actionDeferredRecords.LiveCount() == 0) return true;
    bool ok = true;
    for (std::uint32_t slot = 0;
         slot < engine.actionDeferredRecords.Capacity(); ++slot) {
        ActionDeferredRecordToken recordToken{};
        ActionDeferredRecord record{};
        ActionDeferredRecordState state = ActionDeferredRecordState::Free;
        if (!engine.actionDeferredRecords.CaptureAt(
                slot, &recordToken, &record, &state) ||
            (state != ActionDeferredRecordState::CancelRequested &&
             !(state == ActionDeferredRecordState::Held &&
               engine.OriginalDeferredHeldCancellationPending(recordToken)) &&
             !(state == ActionDeferredRecordState::Claimed &&
               engine.OriginalDeferredClaimFinalizationPending(recordToken)))) {
            continue;
        }
        bool privatelyOwned = false;
        for (const auto& attempt : engine.actionPlayStorage) {
            const auto& owner = attempt.ordinaryDeferredRollback;
            if (!owner.active || owner.recordToken.slot != recordToken.slot)
                continue;
            if (owner.recordToken.generation != recordToken.generation ||
                owner.firing != record.firing) {
                engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
                ok = false;
            }
            privatelyOwned = true;
            break;
        }
        if (!privatelyOwned) {
            for (const auto& attempt : engine.actionPlayStorage) {
                const auto& owner = attempt.deferredContainerOwner;
                if (!owner.active || owner.recordToken.slot != recordToken.slot)
                    continue;
                if (owner.recordToken.generation != recordToken.generation ||
                    owner.firing != record.firing) {
                    engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
                    ok = false;
                }
                privatelyOwned = true;
                break;
            }
        }
        if (privatelyOwned) continue;
        if (state == ActionDeferredRecordState::Held) {
            if (!ReleaseActionDeferredTargetLease(engine, recordToken, record) ||
                !engine.actionDeferredRecords.FinalizeHeld(recordToken)) { ok = false; continue; }
            engine.ForgetFinalizedOriginalDeferredPack(recordToken);
            if (!engine.actionFirings.ReleaseDeferred(record.firing)) ok = false;
            continue;
        }
        DeferredIntentToken poolToken{};
        if (!engine.actionDeferredRecords.PoolToken(recordToken,
                                                    &poolToken) ||
            !ReleaseActionDeferredTargetLease(engine, recordToken, record) ||
            !engine.timelineDeferred.Release(poolToken) ||
            !engine.actionDeferredRecords.FinalizeClaim(recordToken)) {
            ok = false;
            continue;
        }
        engine.ForgetFinalizedOriginalDeferredPack(recordToken);
        if (!engine.actionFirings.ReleaseDeferred(record.firing)) ok = false;
    }
    return ok;
}

VnResult MaterializeClaimedQueueReset(Engine& engine, const DeferredIntentClaim& claim,
    ActionDeferredRecordToken recordToken, const ActionDeferredRecord& record,
    const ActionFiringSnapshot& firing, const ContainerProgramViewV3& container,
    bool* outIdempotent) noexcept {
    ImmediateActionPlan plan{};
    if (!engine.ActionPlanWorkspaceFits(1, 1) ||
        !engine.actionDeferredRecords.BorrowClaimedResetOrder(engine.timelineDeferred,
            claim.token, recordToken, engine.actionFirings, &plan.claimedResetOrder))
        return VN_RUNTIME_RECREATE_REQUIRED;
    plan.engine = &engine;
    plan.playbackRequest = firing.playbackRequest;
    plan.emitterOrigin = firing.emitterOrigin;
    plan.targetPackLease = record.targetPackLease;
    plan.emitter = record.emitter;
    plan.callerSeed = record.callerSeed;
    plan.rootActionStableId = record.rootActionStableId;
    plan.rootActionProgramSemanticFingerprint = record.rootActionProgramSemanticFingerprint;
    plan.materializationSequence = plan.claimedResetOrder.Sequence();
    plan.materializingDeferred = true;
    plan.deferredFiring = record.firing;
    plan.deferredStepIndex = record.stepIndex;
    plan.deferredPoolToken = claim.token;
    plan.deferredRecordToken = recordToken;
    plan.admittedImmediateFrame = record.intendedBoundaryFrame;
    plan.firingCount = plan.stepCount = plan.queueResetCount = 1;
    // No new firing or Play is created. The original dispatcher owns the step.
    plan.playCommitSucceeded = true;
    engine.actionFiringPlanScratch[0] = {};
    engine.actionFiringPlanScratch[0].handle = record.firing;
    auto& step = engine.actionStepPlanScratch[0];
    step = {};
    step.step = &record.step;
    step.container = &container;
    step.firingIndex = 0;
    step.executionOrdinal = record.executionOrdinal;
    step.depth = record.depth;
    step.deferredFrame = record.intendedBoundaryFrame;
    auto& bundle = engine.actionCommitBundle;
    if (!bundle.Reset()) return VN_BACKPRESSURE;
    const CommitParticipant replacement{&plan, ReserveImmediateActionQueueReplacements,
        ReleaseImmediateActionQueueReplacements, CommitImmediateActionQueueReplacements};
    const CommitParticipant reset{&plan, ReserveImmediateActionQueueResets,
        ReleaseImmediateActionQueueResets, CommitImmediateActionQueueResets};
    const CommitParticipant checkpoint{&plan, ReserveImmediateActionQueueCheckpointResets,
        ReleaseImmediateActionQueueCheckpointResets, CommitImmediateActionQueueCheckpointResets};
    const CommitParticipant head{&plan, ReserveImmediateActionCommandHead,
        ReleaseImmediateActionCommandHead, CommitImmediateActionCommandHead};
    if (!bundle.AddStep(replacement, 1) || !bundle.AddStep(reset, 1) ||
        !bundle.AddStep(checkpoint, 1) || !bundle.AddStep(head, 0) || !bundle.Reserve())
        return plan.result == VN_OK ? VN_BACKPRESSURE : plan.result;
    auto sequence = plan.claimedResetOrder.Sequence();
    if (sequence == 0 || !ActionDeferredOwnerCurrent(engine, record)) {
        bundle.Abandon();
        return VN_STALE_HANDLE;
    }
    if ((plan.nativeResetScope.Valid() || plan.continuationResetPrepared) &&
        !AcceptImmediateActionNativeQueueResets(plan, bundle, &sequence)) {
        bundle.Abandon();
        return engine.runtimeRecreateRequired ? VN_RUNTIME_RECREATE_REQUIRED : VN_BACKPRESSURE;
    }
    engine.actionFirings.ObserveStepExecution(record.firing, record.stepIndex);
    if (!bundle.CommitReserved(sequence)) {
        engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
        return VN_RUNTIME_RECREATE_REQUIRED;
    }
    FinishImmediateActionNativeQueueResets(plan);
    if (engine.runtimeRecreateRequired || !plan.commandHeadCommitSucceeded)
        return VN_RUNTIME_RECREATE_REQUIRED;
    if (outIdempotent != nullptr) *outIdempotent = plan.claimedResetNoOp;
    return VN_OK;
}

TimelineDeferredMaterializeStatus MaterializeActionDeferredPostAction(
    Engine& engine, const DeferredIntentClaim& claim,
    ActionDeferredRecordToken recordToken,
    const ActionDeferredRecord& record,
    const ActionFiringSnapshot& firing,
    std::uint64_t currentQuantum, std::uint64_t* newPageStartBlocker) noexcept {
    ImmediateActionPlan plan{};
    plan.playbackRequest = firing.playbackRequest;
    plan.emitterOrigin = firing.emitterOrigin;
    plan.engine = &engine;
    plan.prepareActivityAfterSources = true;
    const auto cleanup = [&]() noexcept -> VnResult {
        if (plan.originalActionFiringFactoryCommitted && !plan.originalActionFiringCommitSucceeded) {
            engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
            return VN_RUNTIME_RECREATE_REQUIRED;
        }
        if (!AbandonPreparedActionCooldowns(plan)) {
            engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
            return VN_RUNTIME_RECREATE_REQUIRED;
        }
        return ReleaseImmediateActionPlanOwnerLeases(plan);
    };
    const auto settle = [&](ActionStepState state, VnResult result,
                            ActionTerminalReason reason, ActionFiringHandle child = 0) noexcept {
        ActionFiringStepResult step =
            DeferredActionResult(record, state, result, reason);
        step.childFiring = child;
        (void)TransitionActionDeferredStep(engine, record, step);
        if (child != 0 && engine.OriginalDeferredPostActionTransferred(recordToken, child))
            return FinalizeActionDeferredClaimKeepLease(engine, claim.token, recordToken, record)
                ? TimelineDeferredMaterializeStatus::Consumed : TimelineDeferredMaterializeStatus::NotOwned;
        return FinalizeOrRetainActionDeferredClaim(engine, claim.token, recordToken, record);
    };
    const auto finish = [&](ActionStepState state, VnResult result,
                            ActionTerminalReason reason, ActionFiringHandle child = 0) noexcept {
        const auto released = cleanup();
        if (released != VN_OK)
            return settle(ActionStepState::Failed, released, ActionTerminalReason::GenerationExhausted);
        return settle(state, result, reason, child);
    };
    ActionProgramHandleV1 child{};
    if (record.targetPackLease.leaseToken != 0) {
        if (engine.packComposition.ValidateLease(record.targetPackLease) !=
                VN_OK ||
            engine.packs.ValidateResourceClosure(
                record.targetPackLease.resourceClosureToken) != VN_OK) {
            return finish(ActionStepState::Failed, VN_CONTENT_NOT_LOADED,
                          ActionTerminalReason::TargetGone);
        }
        child = engine.packComposition.FindActionAtLease(
            record.targetPackLease, record.step.target.stableId);
    } else {
        child = FindCanonicalActionProgram(engine, record.step.target.stableId);
    }
    if (child == nullptr ||
        child->programSemanticFingerprint !=
            record.step.target.expectedProgramSemanticFingerprint) {
        return finish(ActionStepState::Failed, VN_UNKNOWN_ID,
                      ActionTerminalReason::TargetGone);
    }
    if (record.intendedBoundaryFrame != 0 &&
        engine.timelinePool.PublishCutoffFrame() >
            record.intendedBoundaryFrame) {
        return finish(ActionStepState::Failed, VN_BACKPRESSURE,
                      ActionTerminalReason::Deadline);
    }
    plan.targetPackLease = record.targetPackLease;
    plan.emitter = record.emitter;
    plan.callerSeed = record.callerSeed;
    plan.rootActionStableId = record.rootActionStableId;
    plan.rootActionProgramSemanticFingerprint =
        record.rootActionProgramSemanticFingerprint;
    plan.materializationSequence = firing.acceptedLogicSequence;
    plan.materializingDeferred = true;
    plan.deferredParentFiring = record.firing;
    plan.deferredOwnerCancellationEpoch = record.ownerCancellationEpoch;
    if (engine.MatchesOriginalDeferredPackRecord(recordToken)) plan.originalDeferredPostRecord = recordToken;
    const ActionFiringOwnerStamp childOwner =
        record.targetPackLease.leaseToken != 0
            ? ActionFiringOwnerStamp::Pack(record.targetPackLease,
                  engine.packComposition.ProjectIdAtLease(record.targetPackLease))
            : ActionFiringOwnerStamp::DirectWorld(
                  engine.variables.CurrentWorldGeneration(), firing.owner.projectId);
    std::uint32_t childIndex = UINT32_MAX;
    if (!engine.ActionPlanWorkspaceFits(child->expandedStepOccurrenceCount, child->expandedFiringCount)) {
        engine.RequireRecreation(VN_RUNTIME_FAULT_CAPACITY);
        return finish(ActionStepState::Failed, VN_RUNTIME_RECREATE_REQUIRED,
                      ActionTerminalReason::GenerationExhausted);
    }
    const auto failedAttempt = [&]() noexcept {
        if (plan.deferredPackLeaseRefused || plan.queueProgramCapacityRefused ||
            !DeferredCapacityRefused(plan.result)) {
            return finish(ActionStepState::Failed,
                          plan.result == VN_OK ? VN_DEVICE_ERROR : plan.result,
                          ActionDeferredTerminalReason(plan.result));
        }
        if (DeferredCapacityDeadlineReached(engine, record.intendedBoundaryFrame))
            return finish(ActionStepState::Failed, VN_BACKPRESSURE, ActionTerminalReason::Deadline);
        const auto returned = cleanup();
        if (returned != VN_OK)
            return settle(ActionStepState::Failed, returned, ActionTerminalReason::GenerationExhausted);
        const auto next = currentQuantum == UINT64_MAX ? UINT64_MAX : currentQuantum + 1u;
        return RetryActionDeferredClaim(engine, claim.token, recordToken, next)
                   ? TimelineDeferredMaterializeStatus::Retry
                   : TimelineDeferredMaterializeStatus::NotOwned;
    };
    if (!ExpandImmediateAction(&plan, child, childOwner, false, UINT32_MAX, 1,
                               &childIndex, nullptr, record.intendedBoundaryFrame, record.executionOrdinal + 1u) ||
        childIndex != 0) {
        return failedAttempt();
    }
    // Only resolved, audible starts can make the atomic child impossible.
    // A delayed or quantized start can still be in the future after a hitch.
    const auto rendered = engine.mixer.BlocksRendered();
    for (std::uint32_t index = 0; index < plan.stepCount; ++index) {
        const auto& step = engine.actionStepPlanScratch[index];
        if (step.step != nullptr && step.step->opcode == ActionOpcodeV1::Play &&
            !step.suppressed && step.deferredFrame != 0 &&
            rendered > step.deferredFrame / engine.config.blockFrames) {
            return finish(ActionStepState::Failed, VN_BACKPRESSURE, ActionTerminalReason::Deadline);
        }
    }
    ActionCommitBundle& bundle = engine.actionCommitBundle;
    if (!bundle.Reset()) {
        return finish(ActionStepState::Failed, VN_BACKPRESSURE,
                      ActionTerminalReason::Capacity);
    }
    const CommitParticipant firingParticipant{
        &plan, ReserveImmediateActionFirings, ReleaseImmediateActionFirings,
        CommitImmediateActionFirings};
    const CommitParticipant deferredParticipant{
        &plan, ReserveImmediateActionDeferred, ReleaseImmediateActionDeferred,
        CommitImmediateActionDeferred};
    const CommitParticipant cooldownParticipant{
        &plan, ReserveImmediateActionCooldown, ReleaseImmediateActionCooldown,
        CommitImmediateActionCooldown};
    const CommitParticipant playParticipant{
        &plan, ReserveImmediateActionPlays, ReleaseImmediateActionPlays,
        CommitImmediateActionPlays};
    const CommitParticipant variableParticipant{
        &plan, ReserveImmediateActionVariables, ReleaseImmediateActionVariables,
        CommitImmediateActionVariables};
    const CommitParticipant commandHeadParticipant{
        &plan, ReserveImmediateActionCommandHead, ReleaseImmediateActionCommandHead,
        CommitImmediateActionCommandHead};
    const CommitParticipant selectionParticipant{
        &plan, ReserveImmediateActionSelectionResets,
        ReleaseImmediateActionSelectionResets,
        CommitImmediateActionSelectionResets};
    const CommitParticipant queueParticipant{
        &plan, ReserveImmediateActionQueueResets,
        ReleaseImmediateActionQueueResets, CommitImmediateActionQueueResets};
    const CommitParticipant queueReplacementParticipant{
        &plan, ReserveImmediateActionQueueReplacements,
        ReleaseImmediateActionQueueReplacements,
        CommitImmediateActionQueueReplacements};
    const CommitParticipant queueCheckpointParticipant{
        &plan, ReserveImmediateActionQueueCheckpointResets,
        ReleaseImmediateActionQueueCheckpointResets,
        CommitImmediateActionQueueCheckpointResets};
    plan.nativeMusicResetPlaysFirst = PreparePlaysBeforeNativeMusicReset(plan);
    if (!bundle.AddStep(firingParticipant, plan.firingCount) ||
        !bundle.AddStep(cooldownParticipant, plan.cooldownCount) ||
        !bundle.AddStep(selectionParticipant, plan.selectionResetCount + plan.musicResetCount) ||
        !bundle.AddStep(variableParticipant, plan.variableWriteCount) ||
        (plan.nativeMusicResetPlaysFirst && !bundle.AddStep(playParticipant, plan.playCount + plan.stopCount)) ||
        !bundle.AddStep(queueReplacementParticipant, plan.queueResetCount) ||
        !bundle.AddStep(queueParticipant, plan.queueResetCount) ||
        !bundle.AddStep(queueCheckpointParticipant, plan.queueResetCount) ||
        (!plan.nativeMusicResetPlaysFirst && !bundle.AddStep(playParticipant, plan.playCount + plan.stopCount)) ||
        !bundle.AddStep(deferredParticipant, plan.deferredCount) ||
        !bundle.AddStep(commandHeadParticipant, 0) ||
        !bundle.Reserve()) {
        return failedAttempt();
    }
    if (!SealImmediateActionVariableSources(plan)) {
        bundle.Abandon();
        return finish(ActionStepState::Failed, plan.result, ActionDeferredTerminalReason(plan.result));
    }
    if (plan.nativeResetScope.Valid() || plan.continuationResetPrepared) {
        harken::LogicCommitSequence accepted = 0;
        if (!AcceptImmediateActionNativeQueueResets(plan, bundle, &accepted)) {
            bundle.Abandon();
            return finish(ActionStepState::Failed, VN_BACKPRESSURE, ActionTerminalReason::Capacity);
        }
        engine.actionFirings.ObserveStepExecution(record.firing, record.stepIndex);
        if (!bundle.CommitReserved(accepted)) {
            return finish(ActionStepState::Failed, VN_RUNTIME_RECREATE_REQUIRED, ActionTerminalReason::GenerationExhausted);
        }
        FinishImmediateActionNativeQueueResets(plan);
    } else if (plan.materializationSequence != 0) {
        engine.actionFirings.ObserveStepExecution(record.firing, record.stepIndex);
        if (!bundle.CommitReserved(plan.materializationSequence)) {
            return finish(ActionStepState::Failed, VN_RUNTIME_RECREATE_REQUIRED,
                          ActionTerminalReason::GenerationExhausted);
        }
    } else if (!bundle.Commit(engine.logicCommits)) {
        return finish(ActionStepState::Failed, VN_RUNTIME_RECREATE_REQUIRED,
                      ActionTerminalReason::GenerationExhausted);
    }
    if (!plan.originalActionFiringCommitSucceeded) {
        engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
        return TimelineDeferredMaterializeStatus::NotOwned;
    }
    // Immediate descendants share this plan. Keep their earliest page open
    // until the next service pass can observe the new starts.
    for (std::uint32_t index = 0; index < plan.preparedPlayCount; ++index) {
        const auto* play = FindImmediateActionPlay(plan, index);
        if (play != nullptr) BlockNewPageStart(play->row, newPageStartBlocker);
    }
    TransferImmediateActionPlanOwnerLeases(plan);
    return finish(ActionStepState::Succeeded, VN_OK,
                  ActionTerminalReason::None, plan.rootHandle);
}

} // namespace harken
