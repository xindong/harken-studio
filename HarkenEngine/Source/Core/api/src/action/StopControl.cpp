#include "StopControl.h"

#include <harken/Harken.h>
#if HARKEN_ENGINE_DEV
#include <harken/HarkenDevelopment.h>
#endif

#include "../CallbackByteSource.h"
#include "../Engine.h"
#include "../HarkenApiInternal.h"
#include "../PlayableRuntime.h"
#include "../control/VoiceStopPlan.h"
#include "../playback/PlaybackControl.h"
#include "../playback/VoiceInstallPlan.h"
#include "ActionStop.h"
#include "DeferredClaims.h"

#include "harken/abi/TimelineStopContract.h"
#include "harken/core/PackComposition.h"

namespace harken_api {

const harken::PackComposition::PublishedOwner* FindPublishedOwner(
    const harken::PackComposition::PublishedView& published,
    std::uint64_t packStableId) {
    for (const harken::PackComposition::PublishedOwner& owner : published.owners) {
        if (owner.packStableId == packStableId) {
            return &owner;
        }
    }
    return nullptr;
}

VnResult AccumulatePlayableStop(harken::Engine& engine, harken::EngineActionStopScratch& scratch,
    std::uint32_t fadeMs, bool aggregate, std::uint32_t& commands, std::uint32_t& cancellations) {
    const auto status = harken::BeginPlayableCancellation(
        engine, scratch.row->rootInstance, fadeMs, harken::PlayableCancellationIntent::Stop,
        true, &scratch.commandCount, true, &scratch.treeCancellationRequired, false, aggregate,
        {}, nullptr, nullptr, scratch.row);
    if (status == harken::PlayableControlStatus::Backpressure) return VN_BACKPRESSURE;
    if (status != harken::PlayableControlStatus::Ok || commands > UINT32_MAX - scratch.commandCount)
        return VN_DEVICE_ERROR;
    commands += scratch.commandCount;
    cancellations += scratch.treeCancellationRequired ? 1u : 0u;
    return VN_OK;
}

bool CommitPlayableStop(harken::Engine& engine, const harken::EngineActionStopScratch& scratch,
    std::uint32_t fadeMs, const harken::MonitorControlCause& cause, CapturedGroupStop* group) {
    if (!scratch.treeCancellationRequired) return true;
    auto* targets = group && group->slot != UINT32_MAX ? &group->targets : nullptr;
    return harken::BeginPlayableCancellation(
        engine, scratch.row->rootInstance, fadeMs, harken::PlayableCancellationIntent::Stop,
        false, nullptr, true, nullptr, false, false, cause, nullptr, targets, scratch.row) ==
        harken::PlayableControlStatus::Ok;
}

VnResult StopEmitterPlayablesCore(harken::Engine& engine, VnEmitterHandle emitter,
                                std::uint32_t fadeMs, std::uint32_t directCommandCount,
                                const harken::MonitorControlCause& cause, CapturedGroupStop& group) {
    const auto playableFadeMs = harken::PlayableStopFadeMs(fadeMs);
    std::uint32_t scratchCount = 0;
    std::uint32_t cancellationCount = 0;
    std::uint32_t commandCount = directCommandCount;
    for (auto& row : engine.playableServices) {
        if (row.phase == harken::EnginePlayableStartPhase::Free ||
            row.parentService.Valid() || row.partitionRetiring ||
            row.Invocation().invocationEmitter != emitter) continue;
        if (scratchCount >= engine.actionStopScratch.size()) return VN_DEVICE_ERROR;
        auto& scratch = engine.actionStopScratch[scratchCount++];
        scratch = {};
        scratch.row = &row;
        const auto result = AccumulatePlayableStop(engine, scratch, playableFadeMs, true, commandCount, cancellationCount);
        if (result != VN_OK) return result;
    }
    const auto prepared = group.Prepare(engine, emitter, directCommandCount, commandCount, fadeMs);
    if (prepared != VN_OK) return prepared;
    // Check the combined DirectVoice and playable demand before changing either.
    if (!AtomicBatchFitsCapacities(engine, commandCount)) return VN_NO_VOICE;
    if (!engine.playableInstances.CanBumpScheduleEpochs(cancellationCount) ||
        !AdmitCommandBatch(engine, commandCount)) {
        engine.commands.NoteBackpressure();
        return VN_BACKPRESSURE;
    }
    // Preserve retirement observers and independent, not-yet-started Action steps.
    for (std::uint32_t index = 0; index < scratchCount; ++index) {
        auto& scratch = engine.actionStopScratch[index];
        if (!CommitPlayableStop(engine, scratch, playableFadeMs, cause, &group)) {
            engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
        }
    }
    return engine.runtimeRecreateRequired ? VN_RUNTIME_RECREATE_REQUIRED : VN_OK;
}

VnResult StopAllPlayablesCore(harken::Engine &engine, std::uint32_t fadeMs,
                              std::uint32_t directCommandCount, const harken::MonitorControlCause& cause,
                              CapturedGroupStop& group) {
    const auto playableFadeMs = harken::PlayableStopFadeMs(fadeMs);
    std::uint32_t scratchCount = 0;
    std::uint32_t cancellationCount = 0;
    std::uint32_t commandCount = directCommandCount;
    for (auto &row : engine.playableServices) {
        if (row.phase == harken::EnginePlayableStartPhase::Free)
            continue;
        const bool cancellation = !row.parentService.Valid() && !row.partitionRetiring;
        harken::PlayableRetirementObserver observer{};
        if (!row.parentService.Valid()) observer = row.Invocation().pendingStopRetirement;
        if (observer.actionFiring == 0) {
            engine.playableInstances.CaptureRetirementObserver(row.rootInstance, &observer);
        }
        if (!cancellation && observer.actionFiring == 0) continue;
        if (scratchCount >= engine.actionStopScratch.size())
            return VN_DEVICE_ERROR;
        auto &scratch = engine.actionStopScratch[scratchCount++];
        scratch = {};
        scratch.row = &row;
        scratch.retirementObserver = observer;
        scratch.treeObserver = scratch.retirementObserver.actionFiring != 0;
        if (!cancellation) continue;
        const auto result = AccumulatePlayableStop(engine, scratch, playableFadeMs, true, commandCount, cancellationCount);
        if (result != VN_OK) return result;
    }
    const auto prepared = group.Prepare(engine, 0, directCommandCount, commandCount, fadeMs);
    if (prepared != VN_OK) return prepared;
    if (!engine.playableInstances.CanBumpScheduleEpochs(cancellationCount) ||
        !AdmitCommandBatch(engine, commandCount)) {
        engine.commands.NoteBackpressure();
        return VN_BACKPRESSURE;
    }
    bool invariantFailed = false;
    for (auto &operation : engine.authoredStopRoots) {
        if (operation.committed && operation.operation) {
            CancelAuthoredStopOperation(engine, operation);
        }
    }
    for (std::uint32_t index = 0; index < scratchCount; ++index) {
        auto &scratch = engine.actionStopScratch[index];
        if (!scratch.treeObserver)
            continue;
        auto &pending = scratch.row->Invocation().pendingStopRetirement;
        if (!scratch.row->parentService.Valid() &&
            pending.actionFiring == scratch.retirementObserver.actionFiring &&
            pending.actionExecutionOrdinal == scratch.retirementObserver.actionExecutionOrdinal) {
            pending = {};
        } else if (!engine.playableInstances.DetachRetirementObserver(scratch.row->rootInstance,
                                                                      scratch.retirementObserver)) {
            invariantFailed = true;
        }
    }
    for (auto &operation : engine.authoredStopRoots) {
        if (operation.committed && operation.operation && operation.cancellation.Valid()) {
            engine.playableInstances.CancelDelayedCancellation(&operation.cancellation);
        }
    }
    for (std::uint32_t index = 0; index < scratchCount; ++index) {
        auto &scratch = engine.actionStopScratch[index];
        if (!CommitPlayableStop(engine, scratch, playableFadeMs, cause, &group))
            invariantFailed = true;
    }
    if (!harken::StopAllActionTrees(engine, cause)) invariantFailed = true;
    if (invariantFailed) {
        engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
        return VN_RUNTIME_RECREATE_REQUIRED;
    }
    return VN_OK;
}

} // namespace harken_api
