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

#include "DeferredExecution.h"
#include "../container/OrdinarySuccessor.h"
#include "../container/SelectionControl.h"
#include "../playback/PlaybackControl.h"

namespace harken_api {}
using namespace harken_api;

namespace harken {
bool MakeSelectionMemoryResetKey(WorldGeneration world,
                                 const ContainerProgramViewV3& container,
                                 MemoryScopeV1 memoryScope,
                                 std::uint64_t emitter,
                                 SelectionMemoryKeyV1* out) noexcept {
    if (out == nullptr) return false;
    SelectionMemoryKeyV1 key{};
    key.world = world;
    key.containerStableId = container.containerStableId;
    key.programSemanticFingerprint = container.programSemanticFingerprint;
    key.memoryScope = memoryScope;
    if (memoryScope == MemoryScopeV1::Emitter) {
        if (emitter == 0) return false;
        key.emitterSlot = static_cast<std::uint32_t>(emitter);
        key.emitterGeneration = static_cast<std::uint32_t>(emitter >> 32);
    } else if (memoryScope == MemoryScopeV1::Global) {
        key.emitterSlot = UINT32_MAX;
        key.emitterGeneration = 0;
    } else {
        return false;
    }
    *out = key;
    return true;
}

QueueResetTargetV1 MakeQueueResetTarget(
    WorldGeneration world, const ContainerProgramViewV3& container,
    std::uint64_t emitter) noexcept {
    QueueResetTargetV1 target{};
    target.world = world;
    target.containerStableId = container.containerStableId;
    target.programSemanticFingerprint = container.programSemanticFingerprint;
    target.emitterSlot = static_cast<std::uint32_t>(emitter);
    target.emitterGeneration = static_cast<std::uint32_t>(emitter >> 32);
    return target;
}

QueueCheckpointKey MakeQueueCheckpointResetKey(
    Engine& engine, const QueueResetTargetV1& target) noexcept {
    QueueCheckpointKey checkpoint{};
    checkpoint.world = target.world;
    checkpoint.containerStableId = target.containerStableId;
    checkpoint.programSemanticFingerprint = target.programSemanticFingerprint;
    checkpoint.resetEpoch = engine.transportEpochOwner.Current();
    checkpoint.emitterSlot = target.emitterSlot;
    checkpoint.emitterGeneration = target.emitterGeneration;
    return checkpoint;
}

SelectionMemoryStatusV1 ApplySelectionMemoryReset(
    Engine& engine, const SelectionMemoryKeyV1& key,
    LogicCommitSequence sequence, std::uint32_t eventIndex,
    std::uint64_t executeFrame, bool* outIdempotent,
    const MonitorControlCause& cause,
    std::uint32_t stepIndex) noexcept {
    PreparedSelectionResetV1 prepared{};
    auto status = engine.selectionMemory.PrepareReset(key, sequence, eventIndex, &prepared, executeFrame);
    bool pending = false;
    if (status == SelectionMemoryStatusV1::Capacity) {
        for (auto& row : engine.playableServices) {
            if (row.onsetSelection == nullptr || row.onsetSelection->Empty() ||
                !row.onsetSelection->CertifyMaterialized(row.startFrame, &row.parentChildOrdinal, 1, &row.startFrame))
                continue;
            const auto input = row.onsetSelection->CommitInput();
            const auto member = engine.selectionMemory.ReadPendingBatchMember(*input.batch, 0);
            const auto& owner = member.delta.key;
            if (!SameSelectionOwner(owner, key)) continue;
            status = engine.selectionMemory.PreparePendingReset(key, sequence, eventIndex, &prepared, executeFrame);
            pending = status == SelectionMemoryStatusV1::Ok;
            break;
        }
    }
    if (status != SelectionMemoryStatusV1::Ok) return status;
    if (pending) {
        status = engine.selectionMemory.CanAcceptPreparedPendingReset(prepared, sequence, outIdempotent);
        if (status != SelectionMemoryStatusV1::Ok) {
            (void)engine.selectionMemory.CancelPreparedReset(&prepared);
            return status;
        }
    } else if (outIdempotent != nullptr) *outIdempotent = prepared.Idempotent();
#if HARKEN_ENGINE_DEV
    engine.actionFirings.ObserveStepExecution(cause.actionFiring, stepIndex);
#endif
    return pending ? engine.selectionMemory.AcceptPreparedPendingReset(&prepared, sequence)
        : engine.selectionMemory.CommitPreparedReset(&prepared, sequence);
}

QueueResetStatusV1 ApplyQueueReset(Engine& engine,
                                   const QueueResetTargetV1& target,
                                   LogicCommitSequence sequence,
                                   bool* outIdempotent,
                                   const MonitorControlCause& cause,
                                   std::uint32_t stepIndex,
                                   bool* generationExhausted) noexcept {
    if (generationExhausted != nullptr) *generationExhausted = false;
    PreparedQueueResetSetV1 preparedQueue;
    const std::uint64_t completed = engine.mixer.BlocksRendered();
    if (engine.config.blockFrames == 0 ||
        completed > UINT64_MAX / engine.config.blockFrames) {
        if (generationExhausted != nullptr) *generationExhausted = engine.config.blockFrames != 0;
        return QueueResetStatusV1::RuntimeRecreateRequired;
    }
    const std::uint64_t admittedFrame = completed * engine.config.blockFrames;
    const QueueResetStatusV1 queueStatus =
        engine.queueInstances.PrepareReset(target, &preparedQueue, admittedFrame, 0, generationExhausted);
    if (queueStatus != QueueResetStatusV1::Ok) return queueStatus;
    const QueueCheckpointKey checkpoint =
        MakeQueueCheckpointResetKey(engine, target);
    PreparedQueueCheckpointResetV1 preparedCheckpoint;
    const QueueResetStatusV1 checkpointStatus =
        engine.queueCheckpoints.PrepareReset(checkpoint, &preparedCheckpoint);
    if (checkpointStatus != QueueResetStatusV1::Ok) {
        (void)engine.queueInstances.CancelPreparedReset(&preparedQueue);
        return checkpointStatus;
    }
    if (outIdempotent != nullptr) {
        *outIdempotent = preparedQueue.MatchedCount() == 0 &&
                         preparedCheckpoint.Idempotent();
    }
#if HARKEN_ENGINE_DEV
    engine.actionFirings.ObserveStepExecution(cause.actionFiring, stepIndex);
#endif
    const QueueResetStatusV1 committedQueue =
        engine.queueInstances.CommitPreparedReset(&preparedQueue, sequence, UINT64_MAX, cause, generationExhausted);
    const QueueResetStatusV1 committedCheckpoint =
        engine.queueCheckpoints.CommitPreparedReset(&preparedCheckpoint,
                                                    sequence);
    if (committedQueue != QueueResetStatusV1::Ok ||
        committedCheckpoint != QueueResetStatusV1::Ok) {
engine.RequireRecreation(generationExhausted != nullptr && *generationExhausted
    ? VN_RUNTIME_FAULT_GENERATION_EXHAUSTED : VN_RUNTIME_FAULT_INTERNAL_STATE);
        return QueueResetStatusV1::RuntimeRecreateRequired;
    }
    return QueueResetStatusV1::Ok;
}

} // namespace harken
