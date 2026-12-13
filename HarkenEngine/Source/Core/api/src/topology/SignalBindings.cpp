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

#include "../control/VoiceControl.h"
#include "../playback/PlaybackTypes.h"

namespace harken_api {}
using namespace harken_api;

namespace harken {

bool VoiceVolumeTargetConvertible(const Engine& engine, VnVoiceHandle render,
                                  float voiceDb) noexcept {
    if (!TryVolumeGainFromDb(voiceDb)) return false;
    // Retired withdrawal snapshots still carry their original generation.
    // Their eventual commands are stale; never pair them with a new occupant.
    if (!engine.voices.IsAlive(render)) return true;
    const auto slot = static_cast<std::uint32_t>(render);
    return slot < engine.voicePlayFacts.size() &&
        VolumeStagesConvertible(voiceDb, engine.voicePlayFacts[slot].outputBusVolumeDb);
}

bool MakeVariableParamCommand(const Engine& engine, const ParamCommit& commit,
                              CommandRecord* out) {
    return ::MakeParamCommand(engine, commit, out);
}

bool MakeVariableEffectParamCommand(
    const Engine& engine, EffectParamTargetStore::Scope scope,
    std::uint64_t objectId, std::uint32_t slot,
    std::uint32_t paramIndex, float value, std::uint32_t effectType,
    CommandRecord* out, std::uint32_t transitionMs,
    VariableToneBandValues* outToneBand) {
    constexpr auto kMaxTupleParams = std::max<std::uint32_t>(kToneParamCount, kCompressorParamCount);
    float fullParams[kMaxTupleParams]{};
    const std::uint32_t tupleCount = effectType == VN_EFFECT_THREE_BAND_TONE
        ? kToneParamCount : effectType == VN_EFFECT_COMPRESSOR ? kCompressorParamCount : 0u;
    for (std::uint32_t i = 0; i < tupleCount; ++i) {
        fullParams[i] = engine.effectParamTargets.Reduce(scope, objectId, slot, i);
    }
    if (!::MakeEffectParamCommand(engine, scope, objectId, slot, paramIndex,
                                  value, effectType, out, fullParams, tupleCount)) {
        return false;
    }
    if (outToneBand != nullptr) {
        *outToneBand = {};
        if (effectType == VN_EFFECT_THREE_BAND_TONE) {
            fullParams[paramIndex] = value;
            const auto gain = paramIndex <= kToneParamLowShelfFreqHz ? kToneParamLowShelfGainDb
                : paramIndex <= kToneParamPeakQ ? kToneParamPeakGainDb : kToneParamHighShelfGainDb;
            *outToneBand = {fullParams[gain], fullParams[gain + 1u],
                gain == kToneParamPeakGainDb ? fullParams[kToneParamPeakQ] : 1.0f, true};
        }
    }
    if (transitionMs == 0) {
        return true;
    }
    const std::uint64_t frames64 =
        static_cast<std::uint64_t>(transitionMs) *
        engine.config.mixRate.SampleRate() / 1000u;
    const std::uint32_t frames =
        frames64 > (std::numeric_limits<std::uint32_t>::max)()
            ? (std::numeric_limits<std::uint32_t>::max)()
            : static_cast<std::uint32_t>(frames64);
    if (effectType == VN_EFFECT_COMPRESSOR) {
        out->payload.setCompressorEffectParam.transitionFrames = frames;
    } else if (scope == EffectParamTargetStore::Scope::Voice) {
        out->payload.setVoiceEffectParam.transitionFrames = frames;
    } else {
        out->payload.setBusEffectParam.transitionFrames = frames;
    }
    return true;
}

void Engine::NoteBusSettingCommand(const CommandRecord& command) noexcept {
    if (command.opcode == kOpcodeSetBusFilter) {
        const auto& filter = command.payload.setBusFilter;
        if (filter.busIndex < buses.BusCount() &&
            (filter.busGeneration == 0 || filter.busGeneration == buses.GenerationAt(filter.busIndex))) {
            const auto section = (filter.outputOnly ? 2u : 0u) +
                (filter.filterKind == kFilterKindHighpass ? 1u : 0u);
            busFilterSettings.Set(filter.busIndex, section,
                {filter.cutoffHz, filter.q, filter.enable != 0, true});
        }
    } else if (command.opcode == kOpcodeSetBusVolume) {
        const auto& volume = command.payload.setBusVolume;
        if (!volume.outputOnly && volume.busIndex < busVolumePublished.size() &&
            (volume.busGeneration == 0 || volume.busGeneration == buses.GenerationAt(volume.busIndex)))
            busVolumePublished[volume.busIndex] = 1;
    } else if (command.opcode == kOpcodeSetBusTopologyPlan) {
        const auto plan = topologyPlans.View(command.payload.setBusTopologyPlan.planIndex);
        if (!plan.valid || plan.busVolumeApply == nullptr) return;
        const auto count = plan.slotCount != 0 ? plan.slotCount : plan.orderCount;
        for (std::uint32_t bus = 0; bus < count && bus < busVolumePublished.size(); ++bus) {
            if ((plan.busVolumeApply[bus] & kApplyBusVolume) != 0 &&
                (plan.alive == nullptr || plan.alive[bus] != 0) &&
                (plan.generations == nullptr || plan.generations[bus] == buses.GenerationAt(bus)))
                busVolumePublished[bus] = 1;
        }
    }
}

bool Engine::PublishBusSettingCommand(const CommandRecord& command) noexcept {
    PreparedBusCommandBatch prepared(*this);
    if (!prepared.Prepare({&command, 1})) return false;
    prepared.Publish();
    return true;
}

void Engine::CancelBusWorkState(BusTree::Bus& row) noexcept {
    for (auto& ref : row.fxSlotEffectRef) {
        if (ref.type != kEffectTypeNone) {
            const bool cancelled = effectBank.CancelPrepared(ref);
            assert(cancelled);
            (void)cancelled;
        }
    }
    row = {};
}

VnResult Engine::PrepareBusWorkState(std::uint32_t busIndex, BusTree::Bus& row) noexcept {
    if (busIndex >= buses.BusCount() || !buses.AliveAt(busIndex)) return VN_UNKNOWN_ID;
    // This function owns only its newly acquired references; callers provide
    // a fresh, unpublished row and may not pass the currently rendering row.
    for (const auto& ref : row.fxSlotEffectRef)
        if (ref.type != kEffectTypeNone) return VN_IN_USE;
    const auto fail = [&](VnResult result) {
        CancelBusWorkState(row);
        return result;
    };
    try {
        row.id = buses.IdAt(busIndex);
        row.busIndex = busIndex;
        row.generation = buses.GenerationAt(busIndex);
        row.parentIndex = buses.ParentOf(busIndex);
        row.faderAfterSlot = busFaderAfterSlots[busIndex];
        if (const auto* preview = buses.PreviewEffectState(buses.RefAt(busIndex))) {
            row.previewEffectOwner = preview->owner;
            row.previewEffectRevision = preview->revision;
        }
        row.outputLayout = busOutputLayout[busIndex];
        CopyBusDownmix(busIndex, row.downmixCoeffs);
        float gain = 1;
        if (!TryVolumeGainFromDb(::WireBusVolumeDb(*this, busIndex,
                busTargets.LastCommitted(busIndex, kBusTargetBusVolume)), &gain)) return fail(VN_INVALID_ARG);
        row.gain.Set(gain);
        row.gainStarted = busVolumePublished[busIndex] != 0;
        row.hasMixed = false;
        if (!TryVolumeGainFromDb(busTargets.LastCommitted(busIndex, kBusTargetBusOutputVolume), &gain))
            return fail(VN_INVALID_ARG);
        row.outputGain.Set(gain);
        std::array<BusTree::Bus::ToneSection*, 4> sections{
            &row.busLpf, &row.busHpf, &row.outputLpf, &row.outputHpf};
        for (std::uint32_t index = 0; index < sections.size(); ++index) {
            const auto setting = busFilterSettings.Get(busIndex, index);
            if (!setting.configured) continue;
            PreparedFilterSection prepared;
            if (!::PrepareFilterSection(static_cast<float>(config.mixRate.SampleRate()),
                    (index & 1u) ? kFilterKindHighpass : kFilterKindLowpass,
                    setting.cutoffHz, setting.q, setting.enabled, prepared)) return fail(VN_INVALID_ARG);
            auto& section = *sections[index];
            section.enabled = prepared.enabled;
            section.coeffs = RestoreBiquadCoeffs(PrepareBiquadCoeffs(prepared.coeffs));
            section.tailFrames = prepared.enabled ? EstimateBiquadTailFrames(prepared.coeffs) : 0;
            section.transition.targetCoeffs = section.coeffs;
            section.transition.targetTailFrames = section.tailFrames;
            if (prepared.enabled) section.glide.Snap(prepared.cutoffHz, setting.q, 0);
        }
        for (std::uint32_t slot = 0; slot < config.fxSlotsPerBus; ++slot) {
            row.fxBypassMix[slot] = row.fxBypassTarget[slot] = BusEffectBypass(busIndex, slot) ? 1.f : 0.f;
            const auto type = busEffects.Get(busIndex, slot).type;
            if (type == kEffectTypeNone) continue;
            const auto ref = effectBank.AcquirePrepared(type, busEffects.Get(busIndex, slot).identity);
            if (ref.type == kEffectTypeNone) return fail(VN_NO_EFFECT);
            row.fxSlotEffectRef[slot] = ref;
            void* state = effectBank.StateFor(ref.type, ref.poolIndex);
            if (type == VN_EFFECT_LIMITER) {
                // Live LimiterReset intentionally preserves parameter history.
                // A newly prepared cold owner must not inherit its pool user's
                // first-render flag or unfinished parameter transition.
                auto& limiter = *static_cast<LimiterState*>(state);
                const auto sampleRate = limiter.sampleRate;
                limiter = LimiterState{};
                limiter.sampleRate = sampleRate;
            }
            auto effect = BuildEffect(type, state);
            // Free Delay instances have a zero line and default state. Their
            // previous owner was reset on logic disposal, outside this start.
            if (effect.reset && type != VN_EFFECT_FEEDBACK_DELAY) effect.reset(state);
            if (effect.setParam)
                for (std::uint32_t param = 0; param < EffectParamCount(type); ++param)
                    effect.setParam(state, param, effectParamTargets.LastCommitted(
                        EffectParamTargetStore::Scope::Bus, busIndex, slot, param));
            row.fxSlots[slot] = effect;
        }
        return VN_OK;
    } catch (...) { harken::detail::RecordCurrentLogicAllocFailure(harken::detail::LogicAllocSite::EngineStorage); return fail(VN_DEVICE_ERROR); }
}

float VariableBusWireValue(const Engine& engine, std::uint32_t busIndex,
                           float resolvedDb, std::uint32_t targetId) {
    if (targetId == kBusTargetBusOutputVolume) return resolvedDb;
    return ::WireBusVolumeDb(engine, busIndex, resolvedDb);
}

} // namespace harken
