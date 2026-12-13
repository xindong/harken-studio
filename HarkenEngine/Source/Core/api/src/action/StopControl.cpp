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

#include "ActionStop.h"
#include "DeferredClaims.h"
#include "StopControl.h"
#include "../playback/PlaybackControl.h"
#include "../playback/PlaybackTypes.h"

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

VnResult StopEmitterPlayablesCore(harken::Engine& engine, VnEmitterHandle emitter,
                                std::uint32_t fadeMs, std::uint32_t directCommandCount,
                                const harken::MonitorControlCause& cause, CapturedGroupStop& group) {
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
        const auto status = harken::BeginPlayableCancellation(
            engine, row.rootInstance, fadeMs, harken::PlayableCancellationIntent::Stop,
            true, &scratch.commandCount, true, &scratch.treeCancellationRequired, false, true);
        if (status == harken::PlayableControlStatus::Backpressure) return VN_BACKPRESSURE;
        if (status != harken::PlayableControlStatus::Ok ||
            commandCount > UINT32_MAX - scratch.commandCount) return VN_DEVICE_ERROR;
        commandCount += scratch.commandCount;
        cancellationCount += scratch.treeCancellationRequired ? 1u : 0u;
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
        if (scratch.treeCancellationRequired &&
            harken::BeginPlayableCancellation(engine, scratch.row->rootInstance, fadeMs,
                harken::PlayableCancellationIntent::Stop, false, nullptr, true, nullptr, false, false, cause, nullptr,
                group.slot == UINT32_MAX ? nullptr : &group.targets) !=
                harken::PlayableControlStatus::Ok) {
            engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
        }
    }
    return engine.runtimeRecreateRequired ? VN_RUNTIME_RECREATE_REQUIRED : VN_OK;
}

VnResult StopAllPlayablesCore(harken::Engine &engine, std::uint32_t fadeMs,
                              std::uint32_t directCommandCount, const harken::MonitorControlCause& cause,
                              CapturedGroupStop& group) {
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
        const auto status = harken::BeginPlayableCancellation(
            engine, row.rootInstance, fadeMs, harken::PlayableCancellationIntent::Stop, true,
            &scratch.commandCount, true, &scratch.treeCancellationRequired, false, true);
        if (status == harken::PlayableControlStatus::Backpressure)
            return VN_BACKPRESSURE;
        if (status != harken::PlayableControlStatus::Ok ||
            commandCount > UINT32_MAX - scratch.commandCount)
            return VN_DEVICE_ERROR;
        commandCount += scratch.commandCount;
        cancellationCount += scratch.treeCancellationRequired ? 1u : 0u;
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
        if (scratch.treeCancellationRequired &&
            harken::BeginPlayableCancellation(engine, scratch.row->rootInstance, fadeMs,
                                             harken::PlayableCancellationIntent::Stop, false,
                                             nullptr, true, nullptr, false, false, cause, nullptr,
                                             group.slot == UINT32_MAX ? nullptr : &group.targets) != harken::PlayableControlStatus::Ok)
            invariantFailed = true;
    }
    for (std::uint32_t slot = 0; slot < engine.actionFirings.Capacity(); ++slot) {
        const auto firing = engine.actionFirings.ActiveRootAt(slot);
        if (firing == 0)
            continue;
        if (!engine.actionFirings.MarkTreeStopping(firing,
                                                   harken::ActionTerminalReason::StopRequested, cause) ||
            !harken::CancelActionDeferredTree(engine, firing))
            invariantFailed = true;
    }
    if (invariantFailed) {
        engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
        return VN_RUNTIME_RECREATE_REQUIRED;
    }
    return VN_OK;
}

} // namespace harken_api
