#include "BusProperties.h"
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

#include "../control/DiagnosticsSupport.h"
#include "../control/VoiceControl.h"
#include "../playback/PlaybackTypes.h"
#include "TopologyPublication.h"

namespace harken_api {}
using namespace harken_api;
using harken::detail::BusEffectivelyAudible;

namespace harken_api::BusProperties {

VnResult SetBusFaderPoint(VnBusId busId, uint32_t faderAfterSlot) {
    if (harken::detail::CanonicalSetMutationBlocked()) { return VN_IN_USE; }
    harken::Engine* engine = harken::detail::g_engine;
    if (engine == nullptr) {
        return VN_NOT_INITIALIZED;
    }
    if (engine->callbackFatalSticky) {
        return VN_NOT_INITIALIZED;
    }
    TraceStateful(engine, harken::kTraceCallSetBusFaderPoint)
        .ObjectId(busId)
        .U32(faderAfterSlot);
    // The split may sit at any boundary from all-post-fader (0) to all-pre-fader
    // (fxSlotsPerBus, the default), inclusive.
    if (faderAfterSlot > engine->config.fxSlotsPerBus) {
        return VN_INVALID_ARG;
    }
    std::uint32_t busIndex = harken::kInvalidBusIndex;
    const VnResult mutableBus = ResolveMutableBusProperties(*engine, busId, busIndex);
    if (mutableBus != VN_OK) return mutableBus;
    // Ordinary per-bus audio-thread state, like a send level: its own command,
    // applied at the block boundary; republishes no topology plan.
    harken::CommandRecord command{};
    command.opcode = harken::kOpcodeSetBusFaderPoint;
    command.payload.setBusFaderPoint.busIndex = busIndex;
    command.payload.setBusFaderPoint.faderAfterSlot = faderAfterSlot;
    command.payload.setBusFaderPoint.busGeneration =
        engine->buses.GenerationAt(busIndex);
    if (!AdmitSingleCommand(*engine)) {
        engine->commands.NoteBackpressure();
        return VN_BACKPRESSURE;
    }
    if (!engine->PublishBusSettingCommand(command)) return VN_BACKPRESSURE;
    engine->busFaderAfterSlots[busIndex] = faderAfterSlot;
    return VN_OK;
}

VnResult SetBusOutputVolume(VnBusId busId, float volumeDb, uint32_t rampMs) {
    if (harken::detail::CanonicalSetMutationBlocked()) { return VN_IN_USE; }
    harken::Engine* engine = harken::detail::g_engine;
    if (engine == nullptr || engine->callbackFatalSticky) return VN_NOT_INITIALIZED;
    TraceStateful(engine, harken::kTraceCallSetBusOutputVolume)
        .ObjectId(busId).F32(volumeDb).U32(rampMs);
    if (!std::isfinite(volumeDb)) return VN_INVALID_ARG;
    const std::uint32_t index = engine->buses.FindIndex(busId);
    if (index == harken::kInvalidBusIndex) return VN_UNKNOWN_ID;
    // Preview occupying Master still allows mixdown Output Volume overlay.
    // Output Volume is PLAN-09 independent mixdown trim, not topology ownership.
    // Mute/Volume/Solo/Effect/Layout/Downmix keep ResolveMutableBusProperties.
    const float prospective = engine->busTargets.ReduceWithSlot(
        index, harken::kBusTargetBusOutputVolume,
        harken::BusTargetStore::kSlotApiDirectIndex, volumeDb);
    if (!harken::TryVolumeGainFromDb(prospective)) return VN_INVALID_ARG;
    if (engine->busTargets.ForeignClaim(
            index, harken::kBusTargetBusOutputVolume)) {
        engine->commands.NoteBackpressure();
        return VN_BACKPRESSURE;
    }
    if (!AdmitSingleCommand(*engine)) {
        engine->commands.NoteBackpressure();
        return VN_BACKPRESSURE;
    }
    const float resolved = prospective;
    harken::CommandRecord command{};
    command.opcode = harken::kOpcodeSetBusVolume;
    command.payload.setBusVolume.busIndex = index;
    command.payload.setBusVolume.busGeneration = engine->buses.GenerationAt(index);
    command.payload.setBusVolume.volumeDb = resolved;
    command.payload.setBusVolume.rampMs = rampMs;
    command.payload.setBusVolume.outputOnly = 1;
    if (!engine->busTargets.PrepareSettings(index, harken::kBusTargetBusOutputVolume))
        return VN_BACKPRESSURE;
    if (!engine->PublishBusSettingCommand(command)) return VN_BACKPRESSURE;
    engine->busTargets.SetSlot(index, harken::kBusTargetBusOutputVolume,
        harken::BusTargetStore::kSlotApiDirectIndex, volumeDb);
    engine->busTargets.NoteApiDirect(
        index, harken::kBusTargetBusOutputVolume, volumeDb, rampMs, resolved);
    return VN_OK;
}

VnResult SetBusVolume(VnBusId busId, float volumeDb, uint32_t rampMs) {
    if (harken::detail::CanonicalSetMutationBlocked()) { return VN_IN_USE; }
    harken::Engine* engine = harken::detail::g_engine;
    if (engine == nullptr) {
        return VN_NOT_INITIALIZED;
    }
    if (engine->callbackFatalSticky) {
        return VN_NOT_INITIALIZED;
    }
    TraceStateful(engine, harken::kTraceCallSetBusVolume)
        .ObjectId(busId)
        .F32(volumeDb)
        .U32(rampMs);
    // A non-finite dB value would poison the linear conversion when the
    // command applies; refuse it up front like the voice-side gain.
    if (!std::isfinite(volumeDb)) {
        return VN_INVALID_ARG;
    }
    std::uint32_t busIndex = harken::kInvalidBusIndex;
    const VnResult mutableBus = ResolveMutableBusProperties(*engine, busId, busIndex);
    if (mutableBus != VN_OK) return mutableBus;
    const float prospective = engine->busTargets.ReduceWithSlot(
        busIndex, harken::kBusTargetBusVolume,
        harken::BusTargetStore::kSlotApiDirectIndex, volumeDb);
    if (!harken::TryVolumeGainFromDb(prospective)) {
        return VN_INVALID_ARG;
    }
    // A bus target claimed by a prepared Variable bank cut refuses ordinary
    // writes until the slice applies (or the claim releases).
    if (engine->busTargets.ForeignClaim(busIndex,
                                        harken::kBusTargetBusVolume)) {
        engine->commands.NoteBackpressure();
        return VN_BACKPRESSURE;
    }
    // Queue admission BEFORE any combine-slot write, so a refused call has
    // zero side effects — the direct setters' pre-checked immediate
    // admission, unchanged in latency (section 10.3).
    if (!AdmitSingleCommand(*engine)) {
        engine->commands.NoteBackpressure();
        return VN_BACKPRESSURE;
    }
    // Combine (section 8): this call retargets the API-direct slot and
    // commits the REDUCED value — neutral base + authored + API-direct +
    // Variable + MeterProbe. With no other slots active the reduction IS
    // the caller's value, so the no-binding path pushes exactly the
    // pre-M6 command. Its own rampMs governs API-direct changes as
    // always, and is additionally stamped for the tick's section-9.2
    // aggregation should binding contributions on this target also
    // change before the flush.
    const float resolved = prospective;
    harken::CommandRecord command{};
    command.opcode = harken::kOpcodeSetBusVolume;
    command.payload.setBusVolume.volumeDb =
        WireBusVolumeDb(*engine, busIndex, resolved);
    command.payload.setBusVolume.busIndex = busIndex;
    command.payload.setBusVolume.rampMs = rampMs;
    command.payload.setBusVolume.busGeneration =
        engine->buses.GenerationAt(busIndex);
    if (!engine->busTargets.PrepareSettings(busIndex, harken::kBusTargetBusVolume))
        return VN_BACKPRESSURE;
    if (!engine->PublishBusSettingCommand(command)) return VN_BACKPRESSURE;
    engine->busTargets.SetSlot(busIndex, harken::kBusTargetBusVolume,
        harken::BusTargetStore::kSlotApiDirectIndex, volumeDb);
    engine->busTargets.NoteApiDirect(busIndex, harken::kBusTargetBusVolume,
                                     volumeDb, rampMs, resolved);
    return VN_OK;
}

bool FillBusFilterCommand(const harken::Engine& engine, std::uint32_t busIndex,
                          uint32_t filterKind, float cutoffHz, float q,
                          uint32_t enable01, uint32_t rampMs,
                          uint32_t outputOnly, harken::CommandRecord* out) {
    if (out == nullptr) {
        return false;
    }
    PreparedFilterSection prepared;
    if (!PrepareFilterSection(
            static_cast<float>(engine.config.mixRate.SampleRate()), filterKind,
            cutoffHz, q, enable01 != 0, prepared)) {
        return false;
    }
    const std::uint64_t transitionFrames =
        static_cast<std::uint64_t>(rampMs) *
        engine.config.mixRate.SampleRate() / 1000u;
    harken::CommandRecord command{};
    command.opcode = harken::kOpcodeSetBusFilter;
    command.payload.setBusFilter.busIndex = busIndex;
    command.payload.setBusFilter.busGeneration =
        engine.buses.GenerationAt(busIndex);
    command.payload.setBusFilter.filterKind = filterKind;
    command.payload.setBusFilter.enable = prepared.enabled ? 1u : 0u;
    command.payload.setBusFilter.cutoffHz = prepared.cutoffHz;
    command.payload.setBusFilter.q = q;
    command.payload.setBusFilter.outputOnly = outputOnly;
    command.payload.setBusFilter.coeffs = harken::PrepareBiquadCoeffs(prepared.coeffs);
    command.payload.setBusFilter.tailFrames = prepared.enabled
        ? harken::EstimateBiquadTailFrames(prepared.coeffs) : 0;
    command.payload.setBusFilter.transitionFrames =
        transitionFrames > (std::numeric_limits<std::uint32_t>::max)()
            ? (std::numeric_limits<std::uint32_t>::max)()
            : static_cast<std::uint32_t>(transitionFrames);
    *out = command;
    return true;
}

VnResult SetBusFilter(VnBusId busId, uint32_t filterKind, float cutoffHz,
                         float q, uint32_t enable01, uint32_t rampMs) {
    if (harken::detail::CanonicalSetMutationBlocked()) { return VN_IN_USE; }
    harken::Engine* engine = harken::detail::g_engine;
    if (engine == nullptr) {
        return VN_NOT_INITIALIZED;
    }
    if (engine->callbackFatalSticky) {
        return VN_NOT_INITIALIZED;
    }
    TraceStateful(engine, harken::kTraceCallSetBusFilter)
        .ObjectId(busId)
        .U32(filterKind)
        .F32(cutoffHz)
        .F32(q)
        .U32(enable01)
        .U32(rampMs);
    if (filterKind != harken::kFilterKindLowpass &&
        filterKind != harken::kFilterKindHighpass) {
        return VN_INVALID_ARG;
    }
    if (enable01 > 1u) {
        return VN_INVALID_ARG;
    }
    if (!std::isfinite(cutoffHz) || !std::isfinite(q)) {
        return VN_INVALID_ARG;
    }
    if (enable01 == 1u && !(q > 0.0f)) {
        return VN_INVALID_ARG;
    }
    std::uint32_t busIndex = harken::kInvalidBusIndex;
    const VnResult mutableBus =
        ResolveMutableBusProperties(*engine, busId, busIndex);
    if (mutableBus != VN_OK) {
        return mutableBus;
    }
    harken::CommandRecord command{};
    if (!FillBusFilterCommand(*engine, busIndex, filterKind, cutoffHz, q,
                              enable01, rampMs, 0, &command)) {
        return VN_INVALID_ARG;
    }
    if (!AdmitSingleCommand(*engine)) {
        engine->commands.NoteBackpressure();
        return VN_BACKPRESSURE;
    }
    if (!engine->PublishBusSettingCommand(command)) return VN_BACKPRESSURE;
    return VN_OK;
}

VnResult SetBusOutputFilter(VnBusId busId, uint32_t filterKind,
                               float cutoffHz, float q, uint32_t enable01,
                               uint32_t rampMs) {
    if (harken::detail::CanonicalSetMutationBlocked()) { return VN_IN_USE; }
    harken::Engine* engine = harken::detail::g_engine;
    if (engine == nullptr || engine->callbackFatalSticky) {
        return VN_NOT_INITIALIZED;
    }
    TraceStateful(engine, harken::kTraceCallSetBusOutputFilter)
        .ObjectId(busId)
        .U32(filterKind)
        .F32(cutoffHz)
        .F32(q)
        .U32(enable01)
        .U32(rampMs);
    if (filterKind != harken::kFilterKindLowpass &&
        filterKind != harken::kFilterKindHighpass) {
        return VN_INVALID_ARG;
    }
    if (enable01 > 1u) {
        return VN_INVALID_ARG;
    }
    if (!std::isfinite(cutoffHz) || !std::isfinite(q)) {
        return VN_INVALID_ARG;
    }
    if (enable01 == 1u && !(q > 0.0f)) {
        return VN_INVALID_ARG;
    }
    const std::uint32_t index = engine->buses.FindIndex(busId);
    if (index == harken::kInvalidBusIndex) {
        return VN_UNKNOWN_ID;
    }
    harken::CommandRecord command{};
    if (!FillBusFilterCommand(*engine, index, filterKind, cutoffHz, q,
                              enable01, rampMs, 1, &command)) {
        return VN_INVALID_ARG;
    }
    if (!AdmitSingleCommand(*engine)) {
        engine->commands.NoteBackpressure();
        return VN_BACKPRESSURE;
    }
    if (!engine->PublishBusSettingCommand(command)) return VN_BACKPRESSURE;
    return VN_OK;
}

VnResult SetBusMute(VnBusId busId, uint32_t mute01, uint32_t fadeMs) {
    if (harken::detail::CanonicalSetMutationBlocked()) { return VN_IN_USE; }
    harken::Engine* engine = harken::detail::g_engine;
    if (engine == nullptr) {
        return VN_NOT_INITIALIZED;
    }
    if (engine->callbackFatalSticky) {
        return VN_NOT_INITIALIZED;
    }
    TraceStateful(engine, harken::kTraceCallSetBusMute)
        .ObjectId(busId)
        .U32(mute01)
        .U32(fadeMs);
    if (mute01 > 1u) {
        return VN_INVALID_ARG;
    }
    std::uint32_t busIndex = harken::kInvalidBusIndex;
    const VnResult mutableBus = ResolveMutableBusProperties(*engine, busId, busIndex);
    if (mutableBus != VN_OK) return mutableBus;
    if (engine->busMuted[busIndex] == static_cast<std::uint8_t>(mute01)) {
        return VN_OK; // state already held: benign no-op, nothing publishes
    }
    // The flip publishes a gain only when effective audibility changes (a
    // bus already silenced by solo scope just records the flag). Computed
    // against the prospective mute value BEFORE any mutation, so a refused
    // admission leaves the flag untouched.
    const bool audibleBefore = BusEffectivelyAudible(*engine, busIndex);
    const bool audibleAfter =
        mute01 == 0 &&
        (engine->busSoloActiveCount == 0 ||
         BusOnSoloPathWith(*engine, busIndex, harken::kInvalidBusIndex, 0));
    if (audibleBefore != audibleAfter) {
        if (BusVolumeClaimed(*engine, busIndex)) {
            engine->commands.NoteBackpressure();
            return VN_BACKPRESSURE;
        }
        if (!AdmitSingleCommand(*engine)) {
            engine->commands.NoteBackpressure();
            return VN_BACKPRESSURE;
        }
    }
    if (audibleBefore != audibleAfter) {
    harken::CommandRecord command{};
    command.opcode = harken::kOpcodeSetBusVolume;
    command.payload.setBusVolume.busIndex = busIndex;
    command.payload.setBusVolume.volumeDb =
        audibleAfter
            ? engine->busTargets.Reduce(busIndex, harken::kBusTargetBusVolume)
            : kBusMuteFloorDb;
    command.payload.setBusVolume.rampMs = fadeMs;
    command.payload.setBusVolume.busGeneration =
        engine->buses.GenerationAt(busIndex);
    if (!engine->PublishBusSettingCommand(command)) return VN_BACKPRESSURE;
    }
    engine->busMuted[busIndex] = static_cast<std::uint8_t>(mute01);

#if HARKEN_ENGINE_DEV
    {
        harken::MonitorBusFacts facts{};
        facts.mute01 = mute01;
        facts.solo01 = engine->busSoloed[busIndex];
        facts.routeBusId = engine->buses.IdAt(engine->buses.ParentOf(busIndex));
        harken::ObserveMonitorBus(busIndex + 1u, engine->buses.GenerationAt(busIndex), busId,
                          facts);
    }
#endif
    return VN_OK;
}

VnResult SetBusSolo(VnBusId busId, uint32_t solo01, uint32_t fadeMs) {
    return harken::detail::InvokeApi([&]() -> VnResult {
    try {
    if (harken::detail::CanonicalSetMutationBlocked()) { return VN_IN_USE; }
    harken::Engine* engine = harken::detail::g_engine;
    if (engine == nullptr) {
        return VN_NOT_INITIALIZED;
    }
    if (engine->callbackFatalSticky) {
        return VN_NOT_INITIALIZED;
    }
    TraceStateful(engine, harken::kTraceCallSetBusSolo)
        .ObjectId(busId)
        .U32(solo01)
        .U32(fadeMs);
    if (solo01 > 1u) {
        return VN_INVALID_ARG;
    }
    std::uint32_t busIndex = harken::kInvalidBusIndex;
    const VnResult mutableBus = ResolveMutableBusProperties(*engine, busId, busIndex);
    if (mutableBus != VN_OK) return mutableBus;
    if (engine->busSoloed[busIndex] == static_cast<std::uint8_t>(solo01)) {
        return VN_OK; // state already held: benign no-op, nothing publishes
    }
    // Collect every bus whose effective audibility the flip changes, all
    // against the prospective solo state — nothing mutates before the whole
    // batch is admitted, so a refusal has zero side effects. Logic-side
    // scratch heap, like the topology sort.
    const std::uint8_t newValue = static_cast<std::uint8_t>(solo01);
    const std::uint32_t newActive = solo01 != 0
                                        ? engine->busSoloActiveCount + 1
                                        : engine->busSoloActiveCount - 1;
    const std::uint32_t count = engine->buses.BusCount();
    std::vector<std::uint32_t> flipped;
    flipped.reserve(count);
    for (std::uint32_t i = 0; i < count; ++i) {
        const bool before = BusEffectivelyAudible(*engine, i);
        const bool after = BusEffectivelyAudibleWith(*engine, i, busIndex,
                                                     newValue, newActive);
        if (before != after) {
            flipped.push_back(i);
        }
    }
    if (AnyBusVolumeClaimed(*engine, flipped)) {
        engine->commands.NoteBackpressure();
        return VN_BACKPRESSURE;
    }
    if (!flipped.empty() &&
        !AdmitCommandBatch(*engine,
                           static_cast<std::uint32_t>(flipped.size()))) {
        engine->commands.NoteBackpressure();
        return VN_BACKPRESSURE;
    }
    std::vector<harken::CommandRecord> commands;
    commands.reserve(flipped.size());
    for (const std::uint32_t i : flipped) {
        auto& command = commands.emplace_back();
        command.opcode = harken::kOpcodeSetBusVolume;
        command.payload.setBusVolume.busIndex = i;
        command.payload.setBusVolume.volumeDb =
            BusEffectivelyAudibleWith(*engine, i, busIndex, newValue, newActive)
                ? engine->busTargets.Reduce(i, harken::kBusTargetBusVolume)
                : kBusMuteFloorDb;
        command.payload.setBusVolume.rampMs = fadeMs;
        command.payload.setBusVolume.busGeneration =
            engine->buses.GenerationAt(i);
    }
    harken::PreparedBusCommandBatch publication(*engine);
    if (!publication.Prepare(commands)) return VN_BACKPRESSURE;
    publication.Publish();
    engine->busSoloed[busIndex] = newValue;
    engine->busSoloActiveCount = newActive;

#if HARKEN_ENGINE_DEV
    {
        harken::MonitorBusFacts facts{};
        facts.mute01 = engine->busMuted[busIndex];
        facts.solo01 = solo01;
        facts.routeBusId = engine->buses.IdAt(engine->buses.ParentOf(busIndex));
        harken::ObserveMonitorBus(busIndex + 1u, engine->buses.GenerationAt(busIndex), busId,
                          facts);
    }
#endif
    return VN_OK;

    } catch (const std::bad_alloc& failure) {
        harken::detail::RecordLogicAllocFailure(failure, harken::detail::LogicAllocSite::ApiEntry);
        return VN_BACKPRESSURE;
    } catch (...) { harken::detail::RecordCurrentLogicAllocFailure(harken::detail::LogicAllocSite::ApiEntry);
        return VN_DEVICE_ERROR;
    }    });
}

} // namespace harken_api::BusProperties
