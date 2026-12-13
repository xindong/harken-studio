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

#include "VoiceControl.h"
#include "../playback/PlaybackCancellation.h"
#include "../playback/PlaybackTemplates.h"
#include "../playback/PlaybackTypes.h"

namespace harken_api {
using harken::detail::BusEffectivelyAudible;

// Voice gain and output gain are separate linear stages. Either overflowing,
// or their dB-sum overflowing, is an illegal volume target.
bool VolumeStagesConvertible(double voiceDb, double outputDb) noexcept {
    return harken::TryVolumeGainFromDb(harken::NarrowResolvedValue(voiceDb)) &&
           harken::TryVolumeGainFromDb(harken::NarrowResolvedValue(outputDb)) &&
           harken::TryVolumeGainFromDb(harken::NarrowResolvedValue(
               harken::AddFiniteContributions(voiceDb, outputDb)));
}

bool VoiceOutputTargetConvertible(const harken::Engine& engine,
                                 VnVoiceHandle render, float outputDb) noexcept {
    // A dirty reduction can precede its wire command. Both the last published
    // volume and the current logical target must be safe with the new output.
    return VolumeStagesConvertible(
               engine.params.LastCommitted(render, harken::kTargetVoiceVolume), outputDb) &&
           VolumeStagesConvertible(
               engine.params.ResolvedValue(render, harken::kTargetVoiceVolume), outputDb);
}

bool TryVoiceVolumeBindingContribution(harken::Engine& engine,
                                     VnEmitterHandle emitter,
                                     VnBindingId bindingId,
                                     float* contribution,
                                     const harken::VariableReadCutReader* reader) {
    *contribution = 0.0f;
    const harken::BindingTable::Definition* def =
        engine.bindings.Find(bindingId);
    if (def == nullptr || def->scopeKind != harken::kTargetScopeVoice ||
        def->targetId != harken::kTargetVoiceVolume) {
        return true;
    }
    float input = 0.0f;
    if (reader != nullptr && def->sourceKind == harken::BindingSourceKind::Variable) {
        const auto status = reader->Read(def->variableId, &input);
        if (status == harken::VariableReadCutValueStatus::Failed) return false;
        if (status == harken::VariableReadCutValueStatus::Value) *contribution = def->Evaluate(input);
        return true;
    }
    if (!engine.params.ScopedVariableValue(
            &engine.emitters, emitter, def->variableId, &input)) {
        return true;
    }
    *contribution = def->Evaluate(input);
    return true;
}

// The resampler's supported playback-rate span. The lower bound mirrors
// the API-level ceiling symmetrically in cents (+/-7200), so binding
// curves cannot drive the advance rate to extremes the render path was
// never designed for.
constexpr double kMinWireRatio = 1.0 / 64.0;

constexpr double kMaxWireRatio = 64.0;

double ClampWireRatio(double ratio) {
    if (!(ratio >= kMinWireRatio)) {
        return kMinWireRatio;
    }
    if (ratio > kMaxWireRatio) {
        return kMaxWireRatio;
    }
    return ratio;
}

// Converts resolved cents to the wire ratio, clamped into the supported
// span. exp2 of a finite cents value can still overflow to infinity; the
// negated comparisons also route a NaN onto a bound, so any finite cents
// input yields a defined, in-range wire value.
double WireRatioFromCents(double cents) {
    return ClampWireRatio(harken::CentsToRatio(cents));
}

std::uint32_t ToneSectionOfTarget(std::uint32_t targetId) {
    switch (targetId) {
    case harken::kTargetVoiceLowpassCutoff:
    case harken::kTargetVoiceLowpassQ:
        return 0;
    case harken::kTargetVoiceHighpassCutoff:
    case harken::kTargetVoiceHighpassQ:
        return 1;
    case harken::kTargetVoiceLowShelfGainDb:
    case harken::kTargetVoiceLowShelfFreqHz:
    case harken::kTargetVoiceLowShelfQ:
        return 2;
    case harken::kTargetVoiceHighShelfGainDb:
    case harken::kTargetVoiceHighShelfFreqHz:
    case harken::kTargetVoiceHighShelfQ:
        return 3;
    default:
        return 4;
    }
}

std::uint32_t ToneSectionRampMs(const harken::Engine& engine,
                                VnVoiceHandle handle,
                                std::uint32_t section) {
    std::uint32_t result = 0;
    const auto fold = [&](std::uint32_t targetId) {
        result = std::max(result,
                          engine.params.PendingRampMs(handle, targetId));
    };
    switch (section) {
    case 0:
        fold(harken::kTargetVoiceLowpassCutoff);
        fold(harken::kTargetVoiceLowpassQ);
        break;
    case 1:
        fold(harken::kTargetVoiceHighpassCutoff);
        fold(harken::kTargetVoiceHighpassQ);
        break;
    case 2:
        fold(harken::kTargetVoiceLowShelfGainDb);
        fold(harken::kTargetVoiceLowShelfFreqHz);
        fold(harken::kTargetVoiceLowShelfQ);
        break;
    case 3:
        fold(harken::kTargetVoiceHighShelfGainDb);
        fold(harken::kTargetVoiceHighShelfFreqHz);
        fold(harken::kTargetVoiceHighShelfQ);
        break;
    default:
        break;
    }
    return result;
}

bool PrepareFilterSection(float sampleRate, std::uint32_t filterKind,
                          float cutoffHz, float q, bool requestedEnable,
                          PreparedFilterSection& out) {
    out = {};
    const bool lowpass = filterKind == harken::kFilterKindLowpass;
    // Lowpass at or above Nyquist and highpass at or below zero bypass exactly.
    out.enabled = requestedEnable &&
                  (lowpass ? cutoffHz < 0.5f * sampleRate : cutoffHz > 0.0f);
    if (!out.enabled) {
        return true;
    }
    const float maxCutoff = 0.499f * sampleRate;
    if (!(cutoffHz >= 1.0f)) {
        cutoffHz = 1.0f;
    } else if (cutoffHz > maxCutoff) {
        cutoffHz = maxCutoff;
    }
    out.cutoffHz = cutoffHz;
    out.coeffs = lowpass ? harken::MakeLowpass(sampleRate, cutoffHz, q)
                        : harken::MakeHighpass(sampleRate, cutoffHz, q);
    return harken::IsBiquadStable(out.coeffs);
}

// Translates one resolved combine-domain value into its wire command. The
// audio thread receives only final values: dB for the gain stage, a
// playback ratio for the resampler, or filter metadata with prepared
// coefficients for the tone stage — never curves, never combine slots.
// Returns false to DROP the commit: a non-finite resolved value, a Volume
// that cannot convert to a finite non-negative linear gain, or an unstable
// prepared section is poisoned math that will not heal by retrying, so it
// is consumed here instead of wiring garbage to the audio thread or
// live-locking the flush. Finite overflows such as 800 dB take the same
// drop as +inf; they must not Stage and rely on the audio thread to refuse.
// (The lowpass "fully open" sentinel is float max — finite, unaffected by
// this gate.)
bool MakeParamCommand(const harken::Engine& engine,
                      const harken::ParamCommit& commit,
                      harken::CommandRecord* out) {
    if (!std::isfinite(commit.resolved)) {
        return false;
    }
    if (commit.targetId == harken::kTargetVoiceVolume &&
        !harken::VoiceVolumeTargetConvertible(engine, commit.handle, commit.resolved)) {
        return false;
    }
    const std::uint32_t toneSection = ToneSectionOfTarget(commit.targetId);
    const std::uint32_t toneRampMs =
        toneSection < 4
            ? ToneSectionRampMs(engine, commit.handle, toneSection)
            : commit.rampMs;
    harken::CommandRecord command{};
    switch (commit.targetId) {
    case harken::kTargetVoiceVolume:
        // Voice-volume commits carry the tick's aggregated ramp: max over
        // the changed bindings' transitionMs and a same-tick API-direct
        // rampMs.
        // Raw curve-copy bindings have no transition, so a graph without
        // definitions still snaps — bit-identical to the prior engine.
        command.opcode = harken::kOpcodeSetVoiceVolume;
        command.payload.setVoiceVolume.handle = commit.handle;
        command.payload.setVoiceVolume.volumeDb = commit.resolved;
        command.payload.setVoiceVolume.rampMs = commit.rampMs;
        break;
    case harken::kTargetVoicePitch:
        command.opcode = harken::kOpcodeSetVoicePitch;
        command.payload.setVoicePitch.handle = commit.handle;
        command.payload.setVoicePitch.ratio =
            WireRatioFromCents(static_cast<double>(commit.resolved));
        command.payload.setVoicePitch.rampMs = commit.rampMs;
        break;
    case harken::kTargetVoiceLowpassCutoff:
    case harken::kTargetVoiceLowpassQ:
    case harken::kTargetVoiceHighpassCutoff:
    case harken::kTargetVoiceHighpassQ: {
        const bool lowpass =
            commit.targetId == harken::kTargetVoiceLowpassCutoff ||
            commit.targetId == harken::kTargetVoiceLowpassQ;
        const std::uint32_t filterKind =
            lowpass ? harken::kFilterKindLowpass : harken::kFilterKindHighpass;
        const float resolvedCutoff = engine.params.ResolvedValue(
            commit.handle, lowpass ? harken::kTargetVoiceLowpassCutoff
                                   : harken::kTargetVoiceHighpassCutoff);
        const float q = engine.params.ResolvedValue(
            commit.handle, lowpass ? harken::kTargetVoiceLowpassQ
                                   : harken::kTargetVoiceHighpassQ);
        PreparedFilterSection prepared;
        if (!PrepareFilterSection(
                static_cast<float>(engine.config.mixRate.SampleRate()),
                filterKind, resolvedCutoff, q, true, prepared)) {
            return false;
        }
        command.opcode = harken::kOpcodeSetVoiceFilter;
        command.payload.setVoiceFilter.handle = commit.handle;
        command.payload.setVoiceFilter.filterKind = filterKind;
        command.payload.setVoiceFilter.cutoffHz = prepared.cutoffHz;
        command.payload.setVoiceFilter.q = q;
        command.payload.setVoiceFilter.enable = prepared.enabled ? 1u : 0u;
        command.payload.setVoiceFilter.coeffs =
            harken::PrepareBiquadCoeffs(prepared.coeffs);
        command.payload.setVoiceFilter.tailFrames = prepared.enabled
            ? harken::EstimateBiquadTailFrames(prepared.coeffs) : 0;
        const std::uint64_t transitionFrames =
            static_cast<std::uint64_t>(toneRampMs) *
            engine.config.mixRate.SampleRate() / 1000u;
        command.payload.setVoiceFilter.transitionFrames =
            transitionFrames >
                    (std::numeric_limits<std::uint32_t>::max)()
                ? (std::numeric_limits<std::uint32_t>::max)()
                : static_cast<std::uint32_t>(transitionFrames);
        break;
    }
    case harken::kTargetVoicePan: {
        const harken::ResolvedPanGains pan =
            harken::ResolvePanGains(engine.config.mixChannelLayout,
                                   commit.resolved);
        command.opcode = harken::kOpcodeSetVoicePan;
        command.payload.setVoicePan.handle = commit.handle;
        command.payload.setVoicePan.pan = pan.pan;
        command.payload.setVoicePan.pan2d = commit.pan2d;
        command.payload.setVoicePan.gain0 = pan.gain0;
        command.payload.setVoicePan.gain1 = pan.gain1;
        command.payload.setVoicePan.channel0 = pan.channel0;
        command.payload.setVoicePan.channel1 = pan.channel1;
        break;
    }
    case harken::kTargetVoiceWidth:
        // Already clamped to [0, 1] by the combine reduction.
        command.opcode = harken::kOpcodeSetVoiceSpatialScalar;
        command.payload.setVoiceSpatialScalar.handle = commit.handle;
        command.payload.setVoiceSpatialScalar.value = commit.resolved;
        command.payload.setVoiceSpatialScalar.kind =
            harken::kSpatialScalarKindWidth;
        break;
    case harken::kTargetVoiceLowShelfGainDb:
    case harken::kTargetVoiceLowShelfFreqHz:
    case harken::kTargetVoiceLowShelfQ:
    case harken::kTargetVoiceHighShelfGainDb:
    case harken::kTargetVoiceHighShelfFreqHz:
    case harken::kTargetVoiceHighShelfQ: {
        const bool lowShelf =
            commit.targetId == harken::kTargetVoiceLowShelfGainDb ||
            commit.targetId == harken::kTargetVoiceLowShelfFreqHz ||
            commit.targetId == harken::kTargetVoiceLowShelfQ;
        const std::uint32_t gainTarget =
            lowShelf ? harken::kTargetVoiceLowShelfGainDb
                     : harken::kTargetVoiceHighShelfGainDb;
        const std::uint32_t frequencyTarget =
            lowShelf ? harken::kTargetVoiceLowShelfFreqHz
                     : harken::kTargetVoiceHighShelfFreqHz;
        const std::uint32_t qTarget =
            lowShelf ? harken::kTargetVoiceLowShelfQ
                     : harken::kTargetVoiceHighShelfQ;
        const float gainDb =
            engine.params.ResolvedValue(commit.handle, gainTarget);
        const float maxFrequency =
            0.499f *
            static_cast<float>(engine.config.mixRate.SampleRate());
        const float frequencyHz = std::clamp(
            engine.params.ResolvedValue(commit.handle, frequencyTarget),
            1.0f, maxFrequency);
        const float q =
            engine.params.ResolvedValue(commit.handle, qTarget);
        const bool enable = gainDb != 0.0f;
        command.opcode = harken::kOpcodeSetVoiceShelf;
        command.payload.setVoiceShelf.handle = commit.handle;
        command.payload.setVoiceShelf.frequencyHz = frequencyHz;
        command.payload.setVoiceShelf.q = q;
        command.payload.setVoiceShelf.gainDb = gainDb;
        command.payload.setVoiceShelf.shelfKind =
            lowShelf ? harken::kShelfKindLow : harken::kShelfKindHigh;
        command.payload.setVoiceShelf.enable = enable ? 1u : 0u;
        if (!enable) {
            command.payload.setVoiceShelf.coeffs =
                harken::PrepareBiquadCoeffs(harken::BiquadCoeffs{});
            command.payload.setVoiceShelf.tailFrames = 0;
        } else {
            const harken::BiquadCoeffs coeffs =
                lowShelf
                    ? harken::MakeLowShelf(
                          static_cast<float>(
                              engine.config.mixRate.SampleRate()),
                          frequencyHz, q, gainDb)
                    : harken::MakeHighShelf(
                          static_cast<float>(
                              engine.config.mixRate.SampleRate()),
                          frequencyHz, q, gainDb);
            if (!harken::IsBiquadStable(coeffs)) {
                return false;
            }
            command.payload.setVoiceShelf.coeffs =
                harken::PrepareBiquadCoeffs(coeffs);
            command.payload.setVoiceShelf.tailFrames =
                harken::EstimateBiquadTailFrames(coeffs);
        }
        const std::uint64_t transitionFrames =
            static_cast<std::uint64_t>(toneRampMs) *
            engine.config.mixRate.SampleRate() / 1000u;
        command.payload.setVoiceShelf.transitionFrames =
            transitionFrames >
                    (std::numeric_limits<std::uint32_t>::max)()
                ? (std::numeric_limits<std::uint32_t>::max)()
                : static_cast<std::uint32_t>(transitionFrames);
        break;
    }
    default:
        return false; // unknown target: nothing meaningful to wire
    }
    *out = command;
    return true;
}

bool MakeEffectParamCommand(
    const harken::Engine& engine, harken::EffectParamTargetStore::Scope scope,
    std::uint64_t objectId, std::uint32_t slot, std::uint32_t paramIndex,
    float value, std::uint32_t effectType, harken::CommandRecord* out,
    const float* fullParamsOverride,
    std::uint32_t fullParamCount) {
    if (out == nullptr) {
        return false;
    }
    harken::BiquadCoeffs coeffs;
    harken::CompressorPreparedParameters compressorPrepared{};
    std::uint32_t tailFrames = 0;
    std::uint32_t transitionFrames = 0;
    float commandValue = value;
    if (effectType == VN_EFFECT_THREE_BAND_TONE) {
        float params[harken::kToneParamCount] = {};
        for (std::uint32_t i = 0; i < harken::kToneParamCount; ++i) {
            params[i] =
                fullParamsOverride != nullptr && i < fullParamCount
                    ? fullParamsOverride[i]
                    : engine.effectParamTargets.LastCommitted(
                          scope, objectId, slot, i);
        }
        const bool validIndex = paramIndex < harken::kToneParamCount;
        if (validIndex) {
            params[paramIndex] = value;
        }
        const bool prepared =
            validIndex && harken::PrepareToneSection(
                              paramIndex, params,
                              engine.config.mixRate.SampleRate(),
                              &coeffs, &tailFrames);
        if (!prepared || !harken::IsBiquadStable(coeffs)) {
            return false;
        }
    } else if (effectType == VN_EFFECT_GAIN) {
        coeffs.b0 =
            value == 0.0f ? 1.0f : std::pow(10.0f, value / 20.0f);
    } else if (effectType == VN_EFFECT_LIMITER) {
        float prepared = 0.0f;
        if (!harken::PrepareLimiterParam(paramIndex, value,
                                        engine.config.mixRate.SampleRate(),
                                        &prepared)) {
            return false;
        }
        // The existing effect-parameter command has five prepared float
        // lanes. Limiter uses b0 for its one precomputed scalar so the
        // audio-side apply never evaluates pow/exp.
        coeffs.b0 = prepared;
    } else if (effectType == VN_EFFECT_COMPRESSOR) {
        harken::CompressorParameters params{};
        const auto paramValue = [&](std::uint32_t index) {
            return fullParamsOverride != nullptr && index < fullParamCount
                       ? fullParamsOverride[index]
                       : engine.effectParamTargets.LastCommitted(
                             scope, objectId, slot, index);
        };
        params.thresholdDb =
            paramValue(harken::kCompressorParamThresholdDb);
        params.ratio = paramValue(harken::kCompressorParamRatio);
        params.attackMs = paramValue(harken::kCompressorParamAttackMs);
        params.releaseMs = paramValue(harken::kCompressorParamReleaseMs);
        params.kneeDb = paramValue(harken::kCompressorParamKneeDb);
        params.makeupDb = paramValue(harken::kCompressorParamMakeupDb);
        switch (paramIndex) {
        case harken::kCompressorParamThresholdDb:
            params.thresholdDb = value;
            break;
        case harken::kCompressorParamRatio:
            params.ratio = value;
            break;
        case harken::kCompressorParamAttackMs:
            params.attackMs = value;
            break;
        case harken::kCompressorParamReleaseMs:
            params.releaseMs = value;
            break;
        case harken::kCompressorParamKneeDb:
            params.kneeDb = value;
            break;
        case harken::kCompressorParamMakeupDb:
            params.makeupDb = value;
            break;
        default:
            return false;
        }
        if (!harken::PrepareCompressorParameters(
                params, engine.config.mixRate.SampleRate(),
                &compressorPrepared)) {
            return false;
        }
        transitionFrames =
            harken::CompressorTransitionFrames(
                engine.config.mixRate.SampleRate());
    }
    const harken::EffectParamMeta* meta =
        harken::FindEffectParamMeta(effectType, paramIndex);
    // Delay time uses an internal tap fade even for ordinary setter commands.
    const bool movesDelayTap = effectType == VN_EFFECT_FEEDBACK_DELAY &&
                               paramIndex == harken::kDelayParamTimeMs;
    if ((meta != nullptr && meta->supportsTransition) || movesDelayTap) {
        transitionFrames =
            harken::CompressorTransitionFrames(
                engine.config.mixRate.SampleRate());
    }

    harken::CommandRecord command{};
    command.opcode =
        scope == harken::EffectParamTargetStore::Scope::Voice
            ? harken::kOpcodeSetVoiceEffectParam
            : harken::kOpcodeSetBusEffectParam;
    if (effectType == VN_EFFECT_COMPRESSOR) {
        command.flags = harken::kCommandFlagPreparedCompressor;
        auto& payload = command.payload.setCompressorEffectParam;
        payload.host =
            scope == harken::EffectParamTargetStore::Scope::Bus
                ? engine.buses
                      .RefAt(static_cast<std::uint32_t>(objectId))
                      .Packed()
                : objectId;
        payload.slot = slot;
        payload.effectType = effectType;
        payload.transitionFrames = transitionFrames;
        payload.thresholdDb = compressorPrepared.thresholdDb;
        payload.reciprocalRatio =
            compressorPrepared.reciprocalRatio;
        payload.attackCoeff = compressorPrepared.attackCoeff;
        payload.releaseCoeff = compressorPrepared.releaseCoeff;
        payload.kneeDb = compressorPrepared.kneeDb;
        payload.makeupLinear = compressorPrepared.makeupLinear;
        payload.lowerKneeLinear =
            compressorPrepared.lowerKneeLinear;
        payload.upperKneeLinear =
            compressorPrepared.upperKneeLinear;
        payload.hardKneeScale =
            compressorPrepared.hardKneeScale;
    } else if (scope ==
               harken::EffectParamTargetStore::Scope::Voice) {
        command.payload.setVoiceEffectParam.handle =
            static_cast<VnVoiceHandle>(objectId);
        command.payload.setVoiceEffectParam.slot = slot;
        command.payload.setVoiceEffectParam.paramIndex = paramIndex;
        command.payload.setVoiceEffectParam.value = commandValue;
        command.payload.setVoiceEffectParam.effectType = effectType;
        command.payload.setVoiceEffectParam.coeffs =
            harken::PrepareBiquadCoeffs(coeffs);
        command.payload.setVoiceEffectParam.tailFrames = tailFrames;
        command.payload.setVoiceEffectParam.transitionFrames =
            transitionFrames;
    } else {
        command.payload.setBusEffectParam.busIndex =
            static_cast<std::uint32_t>(objectId);
        command.payload.setBusEffectParam.slot = slot;
        command.payload.setBusEffectParam.paramIndex = paramIndex;
        command.payload.setBusEffectParam.value = commandValue;
        command.payload.setBusEffectParam.effectType = effectType;
        command.payload.setBusEffectParam.coeffs =
            harken::PrepareBiquadCoeffs(coeffs);
        command.payload.setBusEffectParam.tailFrames = tailFrames;
        command.payload.setBusEffectParam.transitionFrames =
            transitionFrames;
        command.payload.setBusEffectParam.busGeneration =
            engine.buses.GenerationAt(
                static_cast<std::uint32_t>(objectId));
    }
    *out = command;
    return true;
}

// --- command-queue admission ---
//
// Every producer OUTSIDE the property publication batch admits through
// these gates: from the moment a publication batch is deferred, its
// admission is reserved, so other traffic — direct setters, plays, sends,
// stops, effects, topology — admits only into capacity beyond the pending
// batch's structural worst case. Steady traffic and later dirty-set growth
// therefore cannot starve the batch; its delay bound is one tick. With
// nothing deferred both gates reduce to the plain capacity checks they
// replace.

std::uint32_t CommandQueueFreeSlots(void* ctx) {
    return static_cast<harken::Engine*>(ctx)->commands.FreeSlots();
}

// The capacity an active deferral reserves right now. The next gather may
// rebuild the pending batch with any structurally wired target, including a
// target dirtied after other producers had a chance to admit. Reserving only
// the old staged size cannot recover those already-consumed slots, so the
// one-tick bound requires the structural worst case from the moment of
// deferral. Live demand remains in the maximum for targets outside that
// structural census. Zero outside a deferral: ordinary dirty traffic
// (including chunked overflow) never gates producers.
std::uint32_t ReservedPublicationDemand(const harken::Engine& engine) {
    const std::uint32_t pending =
        engine.propertyPublisher.PendingReservation();
    if (pending == 0) {
        return 0;
    }
    const std::uint32_t structural =
        engine.propertyPublisher.WorstCaseCommits();
    // Voice and bus demand share the batch, so the live census sums both.
    const std::uint32_t live =
        engine.params.DirtyTargetCount() + engine.busTargets.DemandCount();
    const std::uint32_t reserved =
        structural > pending ? structural : pending;
    return live > reserved ? live : reserved;
}

// One command beyond the reservation (the direct setters' pre-checked
// immediate admission, unchanged in shape — only the reserved capacity is
// off limits). The seam's AdmitSingle covers the staged batch; the second
// check extends it with live growth (targets dirtied since the deferral) —
// the max lives here, the five seam methods' contracts are unchanged.
bool AdmitSingleCommand(harken::Engine& engine) {
    if (!engine.propertyPublisher.AdmitSingle(&CommandQueueFreeSlots,
                                              &engine)) {
        return false;
    }
    return engine.commands.FreeSlots() > ReservedPublicationDemand(engine);
}

// `count` commands beyond the reservation, for producers that push an
// atomic multi-command set of their own (deferred starts, emitter stops,
// park returns). Same arithmetic as AdmitSingle, generalized. A count of
// zero admits trivially without touching the queue: command-free work
// (cancelling pending starts, ending parked voices) needs no capacity and
// must neither refuse nor count backpressure under a reservation.
bool AdmitCommandBatch(const harken::Engine& engine, std::uint32_t count) {
    if (count == 0) {
        return true;
    }
    return engine.commands.HasRoom(count + ReservedPublicationDemand(engine));
}

// An indivisible batch has to fit one quantum's drain. The audio thread will not
// split one -- applying half a topology transaction is worse than deferring all
// of it -- so a batch larger than the per-quantum ceiling, or than the queue
// itself, can never be applied however long the caller waits.
//
// That is a mismatch between the operation's size and the engine's configured
// capacities, not a transient shortage, so it must not be reported as
// backpressure: that code's contract is "retry after the audio thread drains a
// block", which would send the caller round a loop that cannot terminate.
//
// The ceiling comes from the mixer, which is the drain that has to honour it,
// rather than from the config the mixer was seeded with. Reading the config
// here would make one rule answerable from two places: whenever they disagreed,
// admission would accept a batch the drain can never fit, and that batch would
// defer for ever -- precisely the outcome this refusal exists to prevent.
bool AtomicBatchFitsCapacities(const harken::Engine& engine,
                               std::uint32_t count) {
    return count <= engine.commands.Capacity() &&
           count <= engine.mixer.MaxCommandsPerQuantum();
}

bool ReserveVoiceCommandTransport(harken::Engine& engine, std::uint32_t count,
    harken::CommandQueue::BatchReservation* reservation,
    const harken::EnginePreparedTimelineVoiceStart* single) noexcept {
    if (count == 3u && single != nullptr && single->commandCount == count &&
        single->voicePreparation.streamRing == nullptr &&
        !single->armPreparation.parentGroup.Valid() &&
        !single->initialVariableReadUse.Valid() && engine.commands.HasInitialSourceRoom() &&
        engine.commands.ReserveInitialSource(reservation)) return true;
    return AdmitCommandBatch(engine, count) && engine.commands.ReserveBatch(count, reservation);
}

static_assert(sizeof(harken::CommandRecord::Payload::SetVoiceEffect) == 56);

static_assert(harken::kMaxEffectParamCount <=
    std::extent_v<decltype(harken::CommandRecord::Payload::SetVoiceEffect::initialParams)>);

static_assert([] {
    for (const auto& row : harken::kEffectRegistry)
        if (row.paramCount > std::extent_v<decltype(harken::CommandRecord::Payload::SetVoiceEffect::initialParams)>)
            return false;
    return true;
}(), "every registered effect must fit the initial-parameter transport");

bool ValidateTimelineEffectMirror(const harken::Engine& engine,
    const harken::CommandQueue::PreparedBatchProof& proof, std::uint32_t offset,
    const harken::CommandRecord& header) noexcept {
    const auto render = header.payload.play.handle;
    const auto row = static_cast<std::uint32_t>(render);
    if (render == 0 || row >= engine.effectSlotTypes.size() ||
        row >= engine.voiceEffectInstanceRefs.size() || row >= engine.effectSlotConfig.size()) return false;
    const auto validSlot = [&](std::uint32_t slot) { return slot < engine.config.fxSlotsPerVoice; };
    for (std::uint32_t index = 1; index < header.payload.play.batch.batchCommandCount; ++index) {
        harken::CommandRecord command{};
        if (!engine.commands.ReadPreparedAt(proof, offset + index, &command)) return false;
        switch (command.opcode) {
        case harken::kOpcodeSetVoiceEffect: {
            const auto& effect = command.payload.setVoiceEffect;
            const auto count = harken::EffectParamCount(effect.effectType);
            if (effect.handle != render || !validSlot(effect.slot) || effect.poolGeneration == 0 ||
                count == 0 || count > harken::kMaxEffectParamCount) return false;
            for (std::uint32_t param = 0; param < count; ++param)
                if (harken::ValidateEffectParam(effect.effectType, param, effect.initialParams[param],
                        engine.config.mixRate.SampleRate()) != VN_OK) return false;
            break;
        }
        case harken::kOpcodeSetVoiceEffectBypass: {
            const auto& effect = command.payload.setVoiceEffectBypass;
            if (effect.handle != render) break;
            if (!validSlot(effect.slot) || effect.bypass > 1 ||
                (effect.action != harken::kEffectActionBypass && effect.action != harken::kEffectActionReset))
                return false;
            break;
        }
        case harken::kOpcodeClearVoiceEffect: {
            const auto& effect = command.payload.clearVoiceEffect;
            if (effect.handle == render && !validSlot(effect.slot)) return false;
            break;
        }
        case harken::kOpcodeSetVoiceEffectParam: {
            if (command.flags == harken::kCommandFlagPreparedCompressor) {
                // Timeline has no effect-target binding initializer. Prepared DSP
                // coefficients cannot recover exact authored compressor values.
                if (command.payload.setCompressorEffectParam.host == render) return false;
                break;
            }
            const auto& effect = command.payload.setVoiceEffectParam;
            if (effect.handle != render) break;
            if (!validSlot(effect.slot) ||
                harken::ValidateEffectParam(effect.effectType, effect.paramIndex, effect.value,
                    engine.config.mixRate.SampleRate()) != VN_OK) return false;
            break;
        }
        default: break;
        }
    }
    return true;
}

void BuildTimelineEffectMirror(const harken::Engine& engine,
    const harken::CommandQueue::PreparedBatchProof& proof, std::uint32_t offset,
    const harken::CommandRecord& header,
    std::array<std::uint32_t, harken::kMaxFxSlotsPerVoice>& types,
    std::array<harken::EffectInstanceRef, harken::kMaxFxSlotsPerVoice>& refs,
    std::array<harken::Engine::VoiceEffectSlotConfig, harken::kMaxFxSlotsPerVoice>& config) noexcept {
    const auto render = header.payload.play.handle;
    // This non-owning accepted-config mirror changes only at final publication,
    // including empty InitialSource children and reused render slots.
    types.fill(harken::kEffectTypeNone);
    refs = {};
    config = {};
    for (std::uint32_t index = 1; index < header.payload.play.batch.batchCommandCount; ++index) {
        harken::CommandRecord command{};
        const bool read = engine.commands.ReadPreparedAt(proof, offset + index, &command);
        assert(read);
        (void)read;
        switch (command.opcode) {
        case harken::kOpcodeSetVoiceEffect: {
            const auto& effect = command.payload.setVoiceEffect;
            types[effect.slot] = effect.effectType;
            refs[effect.slot] = {effect.effectType, effect.poolIndex, effect.poolGeneration};
            std::copy_n(effect.initialParams, harken::kMaxEffectParamCount, config[effect.slot].params.begin());
            break;
        }
        case harken::kOpcodeSetVoiceEffectBypass: {
            const auto& effect = command.payload.setVoiceEffectBypass;
            if (effect.handle == render && effect.action == harken::kEffectActionBypass)
                config[effect.slot].bypass = effect.bypass != 0;
            break;
        }
        case harken::kOpcodeClearVoiceEffect: {
            const auto& effect = command.payload.clearVoiceEffect;
            if (effect.handle == render) {
                types[effect.slot] = harken::kEffectTypeNone;
                refs[effect.slot] = {};
                config[effect.slot].params.fill(0.0f);
            }
            break;
        }
        case harken::kOpcodeSetVoiceEffectParam: {
            if (command.flags == harken::kCommandFlagPreparedCompressor) break;
            const auto& effect = command.payload.setVoiceEffectParam;
            if (effect.handle == render && types[effect.slot] == effect.effectType &&
                effect.effectType != VN_EFFECT_COMPRESSOR)
                config[effect.slot].params[effect.paramIndex] = effect.value;
            break;
        }
        default: break;
        }
    }
}

void CancelVoiceEffectSeeds(void* context) noexcept {
    auto& engine = *static_cast<harken::Engine*>(context);
    for (auto& token : engine.preparedVoiceEffectSeeds)
        engine.effectParamTargets.CancelPreparedInstalledEffectSeed(&token);
    engine.preparedVoiceEffectSeeds.clear();
}

bool PrepareTimelineEffectSeeds(harken::Engine& engine,
    const harken::CommandQueue::PreparedBatchProof& proof, std::uint32_t offset,
    const harken::CommandRecord& header) {
    std::array<std::uint32_t, harken::kMaxFxSlotsPerVoice> types{};
    std::array<harken::EffectInstanceRef, harken::kMaxFxSlotsPerVoice> refs{};
    std::array<harken::Engine::VoiceEffectSlotConfig, harken::kMaxFxSlotsPerVoice> config{};
    BuildTimelineEffectMirror(engine, proof, offset, header, types, refs, config);
    const auto render = header.payload.play.handle;
    for (std::uint32_t slot = 0; slot < engine.config.fxSlotsPerVoice; ++slot) {
        if (types[slot] == harken::kEffectTypeNone) continue;
        engine.preparedVoiceEffectSeeds.emplace_back();
        if (!engine.effectParamTargets.PrepareInstalledEffectSeed(
                harken::EffectParamTargetStore::Scope::Voice, render,
                static_cast<std::uint32_t>(render >> 32), slot, types[slot],
                config[slot].params.data(), harken::EffectParamCount(types[slot]),
                &engine.preparedVoiceEffectSeeds.back())) return false;
    }
    return true;
}

void PublishTimelineEffectMirror(harken::Engine& engine,
    const harken::CommandQueue::PreparedBatchProof& proof, std::uint32_t offset,
    const harken::CommandRecord& header) noexcept {
    const auto render = header.payload.play.handle;
    const auto row = static_cast<std::uint32_t>(render);
    BuildTimelineEffectMirror(engine, proof, offset, header,
        engine.effectSlotTypes[row], engine.voiceEffectInstanceRefs[row], engine.effectSlotConfig[row]);
    for (std::uint32_t slot = 0; slot < engine.config.fxSlotsPerVoice; ++slot)
        if (engine.effectSlotTypes[row][slot] == harken::kEffectTypeNone)
            engine.effectParamTargets.ClearSlot(harken::EffectParamTargetStore::Scope::Voice,
                render, static_cast<std::uint32_t>(render >> 32), slot);
}

bool PrepareVoiceCommandBatch(harken::Engine& engine,
    harken::CommandQueue::BatchReservation* reservation,
    std::span<const harken::CommandRecord> commands,
    harken::CommandQueue::PreparedBatchDispositionReceipt* disposition,
    bool prepareActivity) noexcept {
    auto& proof = engine.preparedVoiceCommandBatchProof;
    if (proof.Valid()) return false;
    proof.Release();
    if (!engine.commands.ProvePreparedBatch(reservation, commands.data(),
            static_cast<std::uint32_t>(commands.size()), &proof, disposition)) {
        engine.commands.CancelReservedBatch(reservation);
        return false;
    }
    assert(engine.preparedVoiceEffectSeeds.empty());
    if (!engine.commands.SetPreparedBatchCancellationHandler(proof, &engine, CancelVoiceEffectSeeds)) {
        proof.Release();
        return false;
    }
    try {
        engine.preparedVoiceEffectSeeds.reserve(commands.size());
    for (std::uint32_t offset = 0; offset < commands.size();) {
        harken::CommandRecord command{};
        if (!engine.commands.ReadPreparedAt(proof, offset, &command)) {
            proof.Release();
            return false;
        }
        if (command.opcode == harken::kOpcodePlay &&
            command.payload.play.batch.batchKind == harken::PlayLedBatchKind::TimelineArm) {
            const auto count = command.payload.play.batch.batchCommandCount;
            if (count == 0 || count > commands.size() - offset ||
                !ValidateTimelineEffectMirror(engine, proof, offset, command) ||
                !PrepareTimelineEffectSeeds(engine, proof, offset, command) ||
                !engine.originalSourceSubmissions.BindPreparedChild(proof, offset, count)) {
                proof.Release();
                return false;
            }
            offset += count;
        } else if (command.opcode == harken::kOpcodePlay &&
            command.payload.play.batch.batchKind == harken::PlayLedBatchKind::TimelineControlArm) {
            auto found = std::find_if(engine.authoredStopResources.begin(), engine.authoredStopResources.end(),
                [&](const auto& resource) {
                    return resource.originalPlainSelected && resource.prepared && resource.arm.Valid() &&
                        command.payload.play.batch.armToken ==
                            ((static_cast<std::uint64_t>(resource.arm.generation) << 32) | resource.arm.slot) &&
                        command.payload.play.handle == resource.installation.renderHandle;
                });
            if (found != engine.authoredStopResources.end()) {
                harken::TimelineArmTable::PreparedCommitProof commit;
                harken::TimelineArmTable::OriginalControlHeaderRowOwner owner;
                if (!engine.timelineArms.ProvePendingAuthoredControlCommit(found->arm,
                        OriginalPlainControlInput(engine, *found), &commit) ||
                    !engine.timelineArms.IssueOriginalControlHeaderRowOwner(commit, &owner) ||
                    !engine.commands.IssueOriginalControlHeaderRange(proof, offset,
                        std::move(owner), &*found, &found->originalControlHeader,
                        &found->originalControlOrigin)) {
                    proof.Release();
                    return false;
                }
                if (found->nativeQueueReplacement.Valid()) found->nativeControlCommit = std::move(commit);
            }
            ++offset;
        } else ++offset;
    }
    } catch (...) { harken::detail::RecordCurrentLogicAllocFailure(harken::detail::LogicAllocSite::EngineStorage);
        proof.Release();
        return false;
    }
    if (prepareActivity && !harken::PrepareBusActivityWake(engine, *reservation, commands, proof)) {
        proof.Release();
        return false;
    }
    return true;
}

void PublishVoiceCommandBatch(harken::Engine& engine,
    harken::CommandQueue::BatchReservation* reservation,
    std::span<const harken::CommandRecord> commands) noexcept {
    auto& proof = engine.preparedVoiceCommandBatchProof;
    assert(engine.commands.PreparedBatchMatches(proof, reservation,
        static_cast<std::uint32_t>(commands.size())));
    for (auto& token : engine.preparedVoiceEffectSeeds)
        engine.effectParamTargets.CommitPreparedInstalledEffectSeed(&token);
    engine.preparedVoiceEffectSeeds.clear();
    for (std::uint32_t offset = 0; offset < commands.size();) {
        harken::CommandRecord command{};
        const bool read = engine.commands.ReadPreparedAt(proof, offset, &command);
        assert(read);
        (void)read;
        if (command.opcode == harken::kOpcodePlay &&
            command.payload.play.batch.batchKind == harken::PlayLedBatchKind::TimelineArm) {
            engine.originalSourceSubmissions.PublishPreparedChild(command);
            PublishTimelineEffectMirror(engine, proof, offset, command);
            offset += command.payload.play.batch.batchCommandCount;
        } else ++offset;
    }
    std::uint32_t timelineEnd = 0;
    for (std::uint32_t offset = 0; offset < commands.size(); ++offset) {
        harken::CommandRecord command{};
        const bool read = engine.commands.ReadPreparedAt(proof, offset, &command);
        assert(read);
        (void)read;
        if (command.opcode == harken::kOpcodePlay &&
            command.payload.play.batch.batchKind == harken::PlayLedBatchKind::TimelineArm)
            timelineEnd = offset + command.payload.play.batch.batchCommandCount;
        if (command.opcode != harken::kOpcodeSetVoiceEffect) continue;
        const auto& effect = command.payload.setVoiceEffect;
        const harken::EffectInstanceRef ref{
            effect.effectType, effect.poolIndex, effect.poolGeneration};
        if (offset >= timelineEnd) {
            const auto renderSlot = static_cast<std::uint32_t>(effect.handle);
            engine.effectSlotTypes[renderSlot][effect.slot] = effect.effectType;
            engine.voiceEffectInstanceRefs[renderSlot][effect.slot] = ref;
        }
        engine.effectBank.PublishInstalled(ref);
    }
    if (engine.voiceCommandBatchPublishHookForTest != nullptr)
        engine.voiceCommandBatchPublishHookForTest(engine,
            engine.voiceCommandBatchPublishHookContextForTest);
    (void)engine.commands.ConsumePreparedBatch(std::move(proof));
}

void PublishMonitorSelection(harken::Engine& engine,
    harken::EngineMonitorSelection& selection, harken::TimelineArmToken arm,
    VnVoiceHandle render, const harken::MonitorControlCause& cause) noexcept {
#if HARKEN_ENGINE_DEV
    const auto& saved = selection.arm;
    if (saved.slot != arm.slot || saved.generation != arm.generation ||
        saved.renderSlot != arm.renderSlot || saved.renderGeneration != arm.renderGeneration ||
        selection.observation.RenderActivation() != render) return;
    engine.ledger.PublishMonitorSelection(selection.observation, &cause);
#endif
}

void PublishMonitorMemberSelection(harken::Engine& engine, std::size_t physicalSlot,
    const harken::MonitorControlCause& cause) noexcept {
    auto* member = engine.FindPlayableMember(physicalSlot);
    if (member != nullptr)
        PublishMonitorSelection(engine, member->monitorSelection, member->arm, member->render, cause);
}

harken::MonitorControlCause MonitorInitialSelectionCause(
    const harken::EnginePlayableServiceRow& row, bool initial) noexcept {
    harken::MonitorControlCause cause{};
#if HARKEN_ENGINE_DEV
    cause.parentPlayable = row.ownerInstance;
    if (initial) {
        cause.request = row.Invocation().playbackRequest;
        cause.actionFiring = row.Invocation().actionFiring;
        cause.executionOrdinal = row.Invocation().actionExecutionOrdinal;
    }
#endif
    return cause;
}

void PublishMonitorInitialSelections(harken::Engine& engine,
    harken::EngineActionPlayScratch& scratch, bool initial) noexcept {
    if (scratch.row == nullptr) return;
    const auto cause = MonitorInitialSelectionCause(*scratch.row, initial);
    for (std::uint32_t index = 0; index < scratch.voiceStartCount; ++index) {
        auto& start = scratch.voiceStarts[index];
        PublishMonitorSelection(engine, start.monitorSelection, start.arm, start.renderHandle, cause);
    }
}

VnResult ResolveMutableBusProperties(const harken::Engine& engine,
                                     VnBusId busId, std::uint32_t& busIndex) noexcept {
    busIndex = engine.buses.FindIndex(busId);
    if (busIndex == harken::kInvalidBusIndex) return VN_UNKNOWN_ID;
    if (busIndex == 0 && harken::MasterHasAuthoredClaimV1(engine)) return VN_IN_USE;
    return VN_OK;
}

bool BusVolumeClaimed(const harken::Engine& engine,
                      std::uint32_t busIndex) {
    return engine.busTargets.ForeignClaim(busIndex,
                                          harken::kBusTargetBusVolume);
}

bool AnyBusVolumeClaimed(
    const harken::Engine& engine,
    const std::vector<std::uint32_t>& busIndices) {
    for (const std::uint32_t busIndex : busIndices) {
        if (BusVolumeClaimed(engine, busIndex)) {
            return true;
        }
    }
    return false;
}

// The publish-point interpose: the gain a bus-volume command carries. An
// effectively inaudible bus publishes the silence floor; the composed value
// still flows into the publication bookkeeping so unmute restores it exactly.
float WireBusVolumeDb(const harken::Engine& engine, std::uint32_t busIndex,
                      float resolvedDb) {
    return BusEffectivelyAudible(engine, busIndex) ? resolvedDb
                                                   : kBusMuteFloorDb;
}

// Translate the whole admitted set before any target is marked committed.
// Tone grouping writes only per-flush scratch; a refused batch is rebuilt.
bool PublishPropertyCommits(void* ctx, std::span<const harken::PropertyCommit> commits) {
    auto& engine = *static_cast<harken::Engine*>(ctx);
    try {
        std::vector<harken::CommandRecord> commands;
        std::vector<std::uint32_t> ramps;
        commands.reserve(commits.size());
        ramps.reserve(commits.size());
        for (const auto& commit : commits) {
            ramps.push_back(commit.rampMs);
            if (commit.scopeKind == harken::kTargetScopeBus) {
                const auto bus = static_cast<std::uint32_t>(commit.objectId);
                const bool output = commit.targetId == harken::kBusTargetBusOutputVolume;
                auto& command = commands.emplace_back();
                command.opcode = harken::kOpcodeSetBusVolume;
                command.payload.setBusVolume.busIndex = bus;
                command.payload.setBusVolume.busGeneration = engine.buses.GenerationAt(bus);
                command.payload.setBusVolume.volumeDb = output ? commit.resolved
                    : WireBusVolumeDb(engine, bus, commit.resolved);
                command.payload.setBusVolume.rampMs = commit.rampMs;
                command.payload.setBusVolume.outputOnly = output ? 1u : 0u;
                continue;
            }
            harken::ParamCommit resolved;
            resolved.handle = commit.objectId;
            resolved.targetId = commit.targetId;
            resolved.rampMs = commit.rampMs;
            resolved.resolved = commit.resolved;
            resolved.pan2d = commit.pan2d;
            if (commit.spatialMask == 0) {
                const auto section = ToneSectionOfTarget(resolved.targetId);
                if (section < 4) {
                    const auto slot = static_cast<std::uint32_t>(resolved.handle);
                    if (slot >= engine.toneSectionCommandsPublished.size()) return false;
                    const auto bit = static_cast<std::uint8_t>(1u << section);
                    const auto index = static_cast<std::size_t>(slot) * 4 + section;
                    if ((engine.toneSectionCommandsPublished[slot] & bit) != 0) {
                        ramps.back() = engine.toneSectionPublishedRampMs[index];
                        continue;
                    }
                    engine.toneSectionCommandsPublished[slot] |= bit;
                    ramps.back() = ToneSectionRampMs(engine, resolved.handle, section);
                    engine.toneSectionPublishedRampMs[index] = ramps.back();
                }
            }
            auto& command = commands.emplace_back();
            if (!MakeParamCommand(engine, resolved, &command)) return false;
            if ((commit.spatialMask & harken::kSpatialPropertyPan) != 0 &&
                (commit.spatialMask & harken::kSpatialPropertyWidth) != 0) {
                command.payload.setVoicePan.width = commit.spatialWidth;
                command.payload.setVoicePan.hasWidth = 1;
            }
        }
        harken::PreparedBusCommandBatch publication(engine);
        if (!publication.Prepare(commands)) return false;
        publication.Publish();
        for (std::size_t i = 0; i < commits.size(); ++i) {
            const auto& commit = commits[i];
            if (commit.scopeKind == harken::kTargetScopeBus) {
                engine.busTargets.MarkCommitted(static_cast<std::uint32_t>(commit.objectId),
                    commit.targetId, commit.resolved, commit.rampMs);
            } else if (commit.spatialMask != 0) {
                if ((commit.spatialMask & harken::kSpatialPropertyPan) != 0)
                    engine.params.MarkCommitted(commit.objectId, harken::kTargetVoicePan,
                        commit.resolved, 0, commit.pan2d);
                if ((commit.spatialMask & harken::kSpatialPropertyWidth) != 0)
                    engine.params.MarkCommitted(commit.objectId, harken::kTargetVoiceWidth, commit.spatialWidth);
            } else engine.params.MarkCommitted(commit.objectId, commit.targetId,
                commit.resolved, ramps[i], commit.pan2d);
        }
        return true;
    } catch (...) { harken::detail::RecordCurrentLogicAllocFailure(harken::detail::LogicAllocSite::EngineStorage); return false; }
}

harken::VariableCallObservation ObserveVariableCall(
    const harken::Engine& engine) {
    return harken::ObserveVariableCallAt(
        engine.variables.CurrentWorldGeneration(),
        engine.variables.CurrentTransportEpoch(), engine.config.blockFrames,
        engine.timelinePool.WindowStartFrame(),
        engine.timelinePool.PublishCutoffFrame());
}

void ObserveRejectedVariableWrite(const harken::MonitorRequestContext& request,
    VnVariableId variableId, float value, VnEmitterHandle emitter, VnResult result) noexcept {
#if HARKEN_ENGINE_DEV
    if (result == VN_OK) return;
    harken::MonitorVariableResultFacts facts{};
    facts.request = request;
    facts.variableId = variableId;
    facts.value = value;
    facts.result = result;
    facts.emitterScope = emitter != 0;
    if (const auto* engine = harken::detail::g_engine) {
        facts.projectId = engine->CurrentProjectId();
        facts.worldGeneration = engine->variables.CurrentWorldGeneration();
        facts.emitterOrigin = engine->monitorEmitters.CaptureOrigin(emitter);
    }
    harken::ObserveMonitorVariableResult(facts);
#endif
}

VnResult RejectVariableRequest(VnVariableId variableId, float value,
    VnEmitterHandle emitter, VnResult result) noexcept {
    const auto request = harken::detail::BeginMonitorRequest(
        harken::MonitorRequestOrigin::NativeAPI, emitter == 0
            ? harken::monitor::kOperationSetValue : harken::monitor::kOperationSetEmitterValue);
    ObserveRejectedVariableWrite(request, variableId, value, emitter, result);
    return result;
}

void FillVariableTicket(const harken::VariableAcceptResult& accepted,
                        VnVariableTicketV1* outTicket) {
    if (outTicket == nullptr || accepted.result != VN_OK) {
        return;
    }
    outTicket->sequence = accepted.ticket.sequence;
    outTicket->worldGeneration = accepted.observation.world;
    outTicket->transportGeneration = accepted.observation.transport;
}

bool VariableBatchDescUsable(const VnVariableBatchDescV1* desc) {
    return desc != nullptr &&
           desc->structSize == sizeof(VnVariableBatchDescV1) &&
           desc->reserved0 == 0 && desc->reserved1 == 0;
}

void ObserveRejectedVariableBatch(const harken::MonitorRequestContext& request,
    const VnVariableBatchDescV1* desc, VnEmitterHandle emitter, VnResult result) noexcept {
    if (result == VN_OK) return;
    const auto count = VariableBatchDescUsable(desc) ? desc->writeCount : 0;
    if (count > 0 && count <= VN_VARIABLE_BATCH_WRITE_CAPACITY && desc->writes) {
        for (std::uint32_t i = 0; i < count; ++i)
            ObserveRejectedVariableWrite(request, desc->writes[i].variableId,
                desc->writes[i].value, emitter, result);
    } else {
        ObserveRejectedVariableWrite(request, {}, 0.0f, emitter, result);
    }
}

void TraceVariableBatch(harken::TraceCallScribe& trace,
                        const VnVariableBatchDescV1* desc) {
    const std::uint32_t count =
        desc == nullptr ? 0u : desc->writeCount;
    const std::uint32_t present =
        desc != nullptr && desc->writes != nullptr ? 1u : 0u;
    trace.U32(desc == nullptr ? 0u : desc->structSize)
        .U32(count)
        .U32(desc == nullptr ? 0u : desc->reserved0)
        .U32(desc == nullptr ? 0u : desc->reserved1)
        .U32(present);
    const std::uint32_t journaled =
        present != 0 && count <= VN_VARIABLE_BATCH_WRITE_CAPACITY ? count
                                                                  : 0u;
    for (std::uint32_t i = 0; i < journaled; ++i) {
        trace.ObjectId(desc->writes[i].variableId)
            .F32(desc->writes[i].value)
            .U32(desc->writes[i].reserved0);
    }
}

void TraceVariableAccept(harken::TraceCallScribe& trace,
                         const harken::VariableAcceptResult& accepted) {
    trace.U64(accepted.observation.world)
        .U64(accepted.observation.transport)
        .U64(accepted.observation.publicationFrontierFrame)
        .U64(accepted.observation.requestedEffectiveFrame)
        .U64(accepted.ticket.sequence)
        .U32(static_cast<std::uint32_t>(harken::detail::NormalizeApiResult(accepted.result)))
        .U32(0);
}

// --- binding attachment resolution at play ---

// Resolve accepted identities and admission facts in one indexed traversal.
std::uint32_t MatchVoiceAttachments(
    harken::Engine& engine, VnSoundId playedId, VnSoundId leafId,
    harken::PendingStartRecord::PinnedBinding* out, std::uint32_t capacity,
    std::uint32_t& targetMask, bool& hasVariables) {
    targetMask = 0;
    hasVariables = false;
    std::uint32_t written = 0;
    std::uint32_t matched = 0;
    engine.bindings.ForEachVoiceAttachment(
        playedId, leafId,
        [&](const harken::BindingTable::Definition& def,
            VnObjectId objectId) {
            ++matched;
            if (def.targetId < harken::kBuiltinTargetCount) targetMask |= 1u << def.targetId;
            hasVariables |= def.sourceKind == harken::BindingSourceKind::Variable;
            if (written >= capacity) {
                return;
            }
            out[written].bindingId = def.id;
            out[written].attachmentObjectId = objectId;
            ++written;
        });
    return matched;
}

// Unique VOICE-scope targets a pinned identity set feeds — the admission
// headroom the start batch needs for its resolved initial values (one
// command per target per tick; a primed value equal to the authored base
// publishes nothing, so this is a conservative upper bound).
std::uint32_t UniquePinnedTargetCount(
    harken::Engine& engine,
    const harken::PendingStartRecord::PinnedBinding* pinned,
    std::uint32_t count) {
    std::uint32_t mask = 0;
    for (std::uint32_t i = 0; i < count; ++i) {
        const harken::BindingTable::Definition* def =
            engine.bindings.Find(pinned[i].bindingId);
        if (def != nullptr && def->scopeKind == harken::kTargetScopeVoice &&
            def->targetId < harken::kBuiltinTargetCount) {
            mask |= (1u << def->targetId);
        }
    }
    std::uint32_t targets = 0;
    while (mask != 0) {
        mask &= mask - 1;
        ++targets;
    }
    return targets;
}

class CommandQueueWriter {
public:
    explicit CommandQueueWriter(harken::Engine& engine) : engine_(engine) {}

    bool Push(const harken::CommandRecord& command) {
        return engine_.commands.TryPush(command);
    }

private:
    harken::Engine& engine_;
};

bool AppendTimelineBindingCommands(
    harken::Engine& engine, VnVoiceHandle render, std::uint32_t* commandIndex,
    const harken::VariableReadCutReader* reader, std::uint32_t initialTargetMask) {
    if (commandIndex == nullptr) {
        return false;
    }
    struct Writer {
        harken::Engine& engine;
        std::uint32_t count;
        bool Push(const harken::CommandRecord& command) {
            assert(count < engine.playLedBatchScratch.size());
            engine.playLedBatchScratch[count++] = command;
            return true;
        }
    } writer{engine, *commandIndex};
    if (!PushPrimedInitialValuesWith(engine, render, writer, reader, false, initialTargetMask)) {
        return false;
    }
    *commandIndex = writer.count;
    return true;
}

bool StageRegisteredPendingVariableGroupInitializers(harken::Engine& engine,
    harken::EngineActionPlayScratch& producer, harken::EngineImmediateEntryAttempt& attempt,
    const harken::PrivateImmediateLanePlacementProof& placement,
    const harken::VariableReadCutReader& reader) noexcept {
    if (!engine.params.BeginVariableProjection()) return false;
    struct Restore {
        harken::ParamSystem& params;
        ~Restore() { params.RestoreVariableProjection(); }
    } restore{engine.params};
    for (std::uint32_t index = 0; index < producer.voiceStartCount; ++index) {
        const auto render = producer.voiceStarts[index].renderHandle;
        struct Writer {
            std::array<harken::CommandRecord, harken::kBuiltinTargetCount + 4u> commands{};
            std::uint32_t count = 0;
            bool Push(const harken::CommandRecord& command) noexcept {
                if (count == commands.size()) return false;
                commands[count++] = command;
                return true;
            }
        } writer;
        if (!PushPrimedInitialValuesWith(engine, render, writer, &reader, true) ||
            !engine.variables.StageOriginalPendingVariableGroupInitializer(
                engine, producer, attempt, placement, index, {writer.commands.data(), writer.count})) return false;
    }
    return true;
}

template <typename Placement>
bool FinalizePendingTimelineVariableInitializerWith(harken::Engine& engine, VnVoiceHandle render,
    const Placement& placement) noexcept {
    const auto use = engine.voices.TimelineVariableSourceRead(static_cast<std::uint32_t>(render),
        static_cast<std::uint32_t>(render >> 32));
    if (!use.Valid()) return true;
    harken::VariableReadCutRef cut{};
    if (!engine.variables.BeginPendingTimelineReadUsePlacement(use, engine.immediateActionLane,
            placement, &cut)) {
        return false;
    }
    if (engine.variables.PendingTimelineReadUseFrozen(use)) return true;
    if (!engine.params.BeginVariableProjection()) return false;
    struct Writer {
        std::array<harken::CommandRecord, harken::kBuiltinTargetCount + 4u> commands{};
        std::uint32_t count = 0;
        bool valid = true;
        bool Push(const harken::CommandRecord& command) noexcept {
            if (count == commands.size()) { valid = false; return false; }
            commands[count++] = command;
            return true;
        }
    } writer;
    const auto reader = engine.variables.ReadCutReader(cut);
    const bool built = PushPrimedInitialValuesWith(engine, render, writer, &reader, true) && writer.valid;
    engine.params.RestoreVariableProjection();
    return built && engine.variables.FreezePendingTimelineReadUse(use,
        {writer.commands.data(), writer.count});
}

bool FinalizePendingTimelineVariableInitializer(harken::Engine& engine, VnVoiceHandle render,
    const harken::PrivateReservedPlainLayoutCommitProof& placement) noexcept {
    return FinalizePendingTimelineVariableInitializerWith(engine, render, placement);
}

bool FinalizePendingTimelineVariableInitializer(harken::Engine& engine, VnVoiceHandle render,
    const harken::PrivateImmediateLanePlacementProof& placement) noexcept {
    return FinalizePendingTimelineVariableInitializerWith(engine, render, placement);
}

bool PushPrimedInitialValues(harken::Engine& engine, VnVoiceHandle render) {
    CommandQueueWriter writer(engine);
    return PushPrimedInitialValuesWith(engine, render, writer);
}

bool PushPrimedInitialValues(harken::Engine& engine, VnVoiceHandle render,
                             AdmittedCommandWriter& writer) {
    return PushPrimedInitialValuesWith(engine, render, writer);
}

// The tone-family targets a recipe preset writes, one entry per physical
// section member (sections 0..3 in ToneSectionOfTarget order).
constexpr std::uint32_t kTonePresetTargets[] = {
    harken::kTargetVoiceLowpassCutoff,   harken::kTargetVoiceLowpassQ,
    harken::kTargetVoiceHighpassCutoff,  harken::kTargetVoiceHighpassQ,
    harken::kTargetVoiceLowShelfGainDb,  harken::kTargetVoiceLowShelfFreqHz,
    harken::kTargetVoiceLowShelfQ,       harken::kTargetVoiceHighShelfGainDb,
    harken::kTargetVoiceHighShelfFreqHz, harken::kTargetVoiceHighShelfQ,
};

constexpr std::uint32_t kTonePresetTargetCount =
    static_cast<std::uint32_t>(sizeof(kTonePresetTargets) /
                               sizeof(kTonePresetTargets[0]));

// Installs an authored tone preset on a started voice and publishes the
// touched physical sections into the already-admitted start batch — the
// consumer of the "+4 tone" command reservation every start path admits.
// The voice's first rendered block carries the authored tone (same-batch
// rule, section 5.7); sections whose authored values resolve equal to the
// defaults publish nothing. Shared by the direct play, the deferred
// start, and the audibility return.
template <typename Writer>
void ApplyTonePresetAndPrimeWith(harken::Engine& engine, VnVoiceHandle render,
                                 const harken::VoiceTonePreset& preset,
                                 Writer& writer) {
    engine.params.ApplyTonePreset(render, preset);
    harken::ParamSystem::PrimedValue primed[kTonePresetTargetCount];
    const std::uint32_t count = engine.params.PrimeTargets(
        render, kTonePresetTargets, kTonePresetTargetCount, primed,
        kTonePresetTargetCount);
    (void)PushPrimedParamCommandsWith(engine, render, primed, count, writer);
}

void ApplyTonePresetAndPrime(harken::Engine& engine, VnVoiceHandle render,
                             const harken::VoiceTonePreset& preset) {
    CommandQueueWriter writer(engine);
    ApplyTonePresetAndPrimeWith(engine, render, preset, writer);
}

void ApplyTonePresetAndPrime(harken::Engine& engine, VnVoiceHandle render,
                             const harken::VoiceTonePreset& preset,
                             AdmittedCommandWriter& writer) {
    ApplyTonePresetAndPrimeWith(engine, render, preset, writer);
}

// Books one structurally-unreachable instance-bind failure at a
// voice-birth site: acceptance reserved the capacity and refused
// over-ceiling sets, so a refusal here marks a bookkeeping bug — counted
// and logged, never silent.
void NoteOnsetBindFailure(harken::Engine& engine) {
    ++engine.bindingInstanceOnsetFailCount;
    ++engine.bindingInstanceRefusedCount;
    harken::LogRecord record{};
    record.level = VN_LOG_ERROR;
    record.code = harken::kLogCodeBindingPoolExhausted;
    record.arg0 = harken::kBindingPoolVoiceInstances;
    record.arg1 = engine.params.BindingCapacity();
    engine.logicLogRing.Push(record);
}

// Instantiates a pinned identity set on a new voice (reading each
// definition's CURRENT revision — a Replace between acceptance and onset
// is live) and publishes the resolved initial targets into the admitted
// start batch. A definition a pin references cannot have unregistered
// (the pinned set counts as a reference). `reservedTargets` is the
// worst-case demand acceptance reserved for this set: it releases here
// and the binds grow back into exactly that room (single-threaded, so
// the swap is airtight and a capacity refusal is structurally
// unreachable); any refusal that still fires is booked loudly.
template <typename Writer>
bool InstantiatePinnedAndPrimeWith(
    harken::Engine& engine, VnVoiceHandle render,
    const harken::PendingStartRecord::PinnedBinding* pinned,
    std::uint32_t count, std::uint32_t reservedTargets,
    std::span<harken::ParamSystem::PreparedBindingToken> preparations, Writer& writer,
    const harken::VariableReadCutReader* reader = nullptr,
    std::uint32_t initialTargetMask = 0) {
    if (preparations.size() < count) return false;
    if (reservedTargets > 0) {
        engine.propertyPublisher.ShrinkWorstCase(reservedTargets);
    }
    for (std::uint32_t i = 0; i < count; ++i) {
        const harken::BindingTable::Definition* def =
            engine.bindings.Find(pinned[i].bindingId);
        if (def == nullptr ||
            def->scopeKind != harken::kTargetScopeVoice) {
            continue;
        }
        if (engine.params.BindVoiceInstance(
                engine.bindings.ViewOf(*def), render,
                pinned[i].attachmentObjectId, /*viaApply=*/false, &preparations[i], true) !=
            harken::ParamSystem::InstanceBindResult::Ok) {
            NoteOnsetBindFailure(engine);
            return false;
        }
    }
    return PushPrimedInitialValuesWith(engine, render, writer, reader, false, initialTargetMask);
}

bool InstantiatePinnedAndPrime(
    harken::Engine& engine, VnVoiceHandle render,
    const harken::PendingStartRecord::PinnedBinding* pinned,
    std::uint32_t count, std::uint32_t reservedTargets,
    std::span<harken::ParamSystem::PreparedBindingToken> preparations) {
    CommandQueueWriter writer(engine);
    return InstantiatePinnedAndPrimeWith(engine, render, pinned, count,
                                         reservedTargets, preparations, writer);
}

bool InstantiatePinnedAndPrime(
    harken::Engine& engine, VnVoiceHandle render,
    const harken::PendingStartRecord::PinnedBinding* pinned,
    std::uint32_t count, std::uint32_t reservedTargets,
    std::span<harken::ParamSystem::PreparedBindingToken> preparations,
    AdmittedCommandWriter& writer,
    const harken::VariableReadCutReader* reader,
    std::uint32_t initialTargetMask) {
    return InstantiatePinnedAndPrimeWith(engine, render, pinned, count,
                                         reservedTargets, preparations, writer, reader, initialTargetMask);
}

const harken::PackLogicImage::VoiceRecipe* FindPlayVoiceRecipe(
    const harken::Engine& engine, VnSoundId playedId, VnSoundId leafId) {
    const harken::PackLogicImage::VoiceRecipe* recipe =
        engine.logicPacks.FindVoiceRecipe(playedId);
    if (recipe == nullptr && leafId != playedId) {
        recipe = engine.logicPacks.FindVoiceRecipe(leafId);
    }
    return recipe;
}

std::uint32_t UniqueRecipeTargetCount(const harken::Engine& engine,
                                      const VnBindingId* ids, std::uint32_t idCount) {
    std::uint32_t count = 0;
    for (std::uint32_t i = 0; i < idCount; ++i) {
        const auto* definition = engine.bindings.Find(ids[i]);
        if (definition == nullptr) continue;
        bool seen = false;
        for (std::uint32_t j = 0; j < i; ++j) {
            const auto* prior = engine.bindings.Find(ids[j]);
            seen = seen || (prior != nullptr && prior->targetId == definition->targetId);
        }
        count += !seen;
    }
    return count;
}

std::uint32_t UniqueRecipeTargetCount(const harken::Engine& engine,
    const harken::PackLogicImage::VoiceRecipe* recipe) {
    return recipe == nullptr ? 0u : UniqueRecipeTargetCount(engine, recipe->Bindings().data(),
        static_cast<std::uint32_t>(recipe->Bindings().size()));
}

void RecycleRecipeEffects(
    harken::Engine& engine,
    std::array<harken::PendingStartRecord::StagedEffect,
               harken::kMaxFxSlotsPerVoice>& effects) {
    for (harken::PendingStartRecord::StagedEffect& staged : effects) {
        if (staged.set && staged.ownsInstance) {
            engine.effectBank.Recycle(
                harken::EffectInstanceRef{
                    staged.type, staged.poolIndex, staged.poolGeneration});
            staged = harken::PendingStartRecord::StagedEffect{};
        }
    }
}

VnResult StageVoiceRecipe(
    harken::Engine& engine, const harken::PackLogicImage::VoiceRecipe* recipe,
    std::array<harken::PendingStartRecord::StagedEffect,
               harken::kMaxFxSlotsPerVoice>* outEffects,
    std::array<bool, harken::kMaxFxSlotsPerVoice>* outBypass,
    bool prepared) {
    if (recipe == nullptr) {
        return VN_OK;
    }
    std::uint32_t seedDemand = 0;
    for (const harken::PackVoiceRecipeInstall& install : recipe->installs) {
        seedDemand += install.paramCount;
    }
    if (!engine.effectParamTargets.CanSeedFreshEffects(seedDemand)) {
        return VN_DEVICE_ERROR;
    }
    engine.effectBank.DrainRetire();
    for (std::size_t i = 0; i < recipe->installs.size(); ++i) {
        const std::uint32_t type = recipe->installs[i].effectType;
        bool counted = false;
        for (std::size_t j = 0; j < i; ++j) {
            counted = counted || recipe->installs[j].effectType == type;
        }
        if (counted) {
            continue;
        }
        std::uint32_t demand = 0;
        for (const harken::PackVoiceRecipeInstall& install :
             recipe->installs) {
            demand += install.effectType == type ? 1u : 0u;
        }
        if (!engine.effectBank.EnsureAvailable(type, demand)) {
            return VN_NO_EFFECT;
        }
    }
    for (const harken::PackVoiceRecipeInstall& install : recipe->installs) {
        const harken::EffectObjectIdentity identity{install.effectId, engine.CurrentProjectId()};
        const harken::EffectInstanceRef ref = prepared
            ? engine.effectBank.AcquirePrepared(install.effectType, identity)
            : engine.effectBank.Acquire(install.effectType, identity);
        if (ref.type == harken::kEffectTypeNone) {
            RecycleRecipeEffects(engine, *outEffects);
            return VN_NO_EFFECT;
        }
        void* state = engine.effectBank.StateFor(ref.type, ref.poolIndex);
        harken::InsertEffect built = harken::BuildEffect(ref.type, state);
        if (built.reset != nullptr) {
            built.reset(state);
        }
        if (built.setParam == nullptr) {
            engine.effectBank.Recycle(ref);
            RecycleRecipeEffects(engine, *outEffects);
            return VN_INVALID_ARG;
        }
        for (std::uint32_t p = 0; p < install.paramCount; ++p) {
            built.setParam(state, p, install.params[p]);
        }
        harken::PendingStartRecord::StagedEffect& staged =
            (*outEffects)[install.slot];
        staged.set = true;
        staged.ownsInstance = true;
        staged.type = install.effectType;
        staged.poolIndex = ref.poolIndex;
        staged.poolGeneration = ref.generation;
        staged.identity = engine.effectBank.ObjectIdentity(ref);
        for (std::uint32_t p = 0; p < install.paramCount; ++p) {
            staged.params[p] = install.params[p];
        }
        (*outBypass)[install.slot] = install.bypass != 0;
    }
    return VN_OK;
}

void CaptureVoiceRecipeConfig(
    const harken::PackLogicImage::VoiceRecipe* recipe,
    VnObjectId projectId,
    std::array<harken::PendingStartRecord::StagedEffect,
               harken::kMaxFxSlotsPerVoice>* outEffects,
    std::array<bool, harken::kMaxFxSlotsPerVoice>* outBypass) {
    if (recipe == nullptr) {
        return;
    }
    for (const harken::PackVoiceRecipeInstall& install : recipe->installs) {
        harken::PendingStartRecord::StagedEffect& staged =
            (*outEffects)[install.slot];
        staged.set = true;
        staged.ownsInstance = false;
        staged.type = install.effectType;
        staged.identity = {install.effectId, projectId};
        for (std::uint32_t p = 0; p < install.paramCount; ++p) {
            staged.params[p] = install.params[p];
        }
        (*outBypass)[install.slot] = install.bypass != 0;
    }
}

void CancelPreparedRecipeEffectSeeds(
    harken::Engine& engine,
    std::array<harken::EffectParamTargetStore::PreparedSeedToken,
               harken::kMaxFxSlotsPerVoice>& tokens) noexcept {
    for (auto& token : tokens) {
        engine.effectParamTargets.CancelPreparedInstalledEffectSeed(
            &token);
    }
}

bool PrepareRecipeEffectSeeds(
    harken::Engine& engine,
    const std::array<harken::PendingStartRecord::StagedEffect,
                     harken::kMaxFxSlotsPerVoice>& effects,
    VnVoiceHandle renderHandle,
    std::array<harken::EffectParamTargetStore::PreparedSeedToken,
               harken::kMaxFxSlotsPerVoice>* outTokens) {
    for (std::uint32_t slot = 0; slot < effects.size(); ++slot) {
        const harken::PendingStartRecord::StagedEffect& staged =
            effects[slot];
        if (!staged.set) {
            continue;
        }
        if (!engine.effectParamTargets.PrepareInstalledEffectSeed(
                harken::EffectParamTargetStore::Scope::Voice,
                static_cast<std::uint64_t>(renderHandle), slot,
                staged.type, staged.params.data(),
                harken::EffectParamCount(staged.type),
                &(*outTokens)[slot])) {
            CancelPreparedRecipeEffectSeeds(engine, *outTokens);
            return false;
        }
    }
    return true;
}

bool RecipeTonePreset(
    const harken::PackLogicImage::VoiceRecipe* recipe,
    harken::VoiceTonePreset* out) {
    if (recipe == nullptr || recipe->tone.present == 0) {
        return false;
    }
    harken::VoiceTonePreset tone;
    tone.lowpassEnabled =
        (recipe->tone.sectionEnableMask &
         HK_PACK_VOICE_TONE_LOWPASS) != 0;
    tone.highpassEnabled =
        (recipe->tone.sectionEnableMask &
         HK_PACK_VOICE_TONE_HIGHPASS) != 0;
    tone.lowShelfEnabled =
        (recipe->tone.sectionEnableMask &
         HK_PACK_VOICE_TONE_LOW_SHELF) != 0;
    tone.highShelfEnabled =
        (recipe->tone.sectionEnableMask &
         HK_PACK_VOICE_TONE_HIGH_SHELF) != 0;
    tone.lowpassFrequencyHz = recipe->tone.lowpassFrequencyHz;
    tone.lowpassQ = recipe->tone.lowpassQ;
    tone.highpassFrequencyHz = recipe->tone.highpassFrequencyHz;
    tone.highpassQ = recipe->tone.highpassQ;
    tone.lowShelfFrequencyHz = recipe->tone.lowShelfFrequencyHz;
    tone.lowShelfQ = recipe->tone.lowShelfQ;
    tone.lowShelfGainDb = recipe->tone.lowShelfGainDb;
    tone.highShelfFrequencyHz = recipe->tone.highShelfFrequencyHz;
    tone.highShelfQ = recipe->tone.highShelfQ;
    tone.highShelfGainDb = recipe->tone.highShelfGainDb;
    *out = tone;
    return true;
}

void AdoptVoiceRecipe(
    harken::Engine& engine, harken::PendingStartRecord& rec,
    const harken::PackLogicImage::VoiceRecipe* recipe,
    const std::shared_ptr<const std::vector<VnBindingId>>& bindingStorage,
    const std::array<harken::PendingStartRecord::StagedEffect,
                     harken::kMaxFxSlotsPerVoice>& effects,
    const std::array<bool, harken::kMaxFxSlotsPerVoice>& bypass) {
    if (recipe == nullptr) {
        return;
    }
    rec.effects = effects;
    rec.effectBypass = bypass;
    rec.hasTonePreset = RecipeTonePreset(recipe, &rec.tonePreset);
    if (recipe->spatial.attenuationId != VnObjectId{}) {
        rec.hasDistanceScale = true;
        rec.distanceScale = recipe->spatial.distanceScale;
        // DirectWorld / Vn_RegisterAttenuation profiles stay at generation 0
        // and remain a valid bind. Pack Activate profiles carry a non-zero
        // generation that pending starts must snapshot. Missing profiles
        // leave hasAttenuation false so DirectPark does not bind unknown ids.
        if (engine.spatial.HasProfile(recipe->spatial.attenuationId)) {
            rec.hasAttenuation = true;
            rec.attenuationId = recipe->spatial.attenuationId;
            rec.attenuationGeneration =
                engine.spatial.CurrentProfileGeneration(
                    recipe->spatial.attenuationId);
        }
    }
    rec.recipeBindingCount =
        static_cast<std::uint32_t>(recipe->Bindings().size());
    rec.recipeBindingStorage = bindingStorage;
    rec.recipeBindingIds = bindingStorage ? std::span<const VnBindingId>(*bindingStorage) : std::span<const VnBindingId>{};
}

template <typename Writer>
bool PrimeRecipeBindingsWith(
    harken::Engine& engine, VnVoiceHandle publicHandle,
    VnVoiceHandle renderHandle, const VnBindingId* ids,
    std::uint32_t count, Writer& writer,
    const harken::VariableReadCutReader* reader = nullptr) {
    if (count == 0) return true;
    // Storage follows the finite DSP target domain, independent of the number of contributors.
    constexpr auto targetCount = harken::kMaxFxSlotsPerVoice * harken::kMaxEffectParamCount;
    std::array<std::uint32_t, targetCount> handled{};
    std::array<double, targetCount> contributions{};
    std::array<float, targetCount> resolvedValues{};
    std::uint32_t handledCount = 0;
    const VnEmitterHandle emitter = engine.params.EmitterHandleOf(renderHandle);
    for (std::uint32_t i = 0; i < count; ++i) {
        const auto* definition = engine.bindings.Find(ids[i]);
        if (definition == nullptr) continue;
        const auto locator = harken::UnpackEffectParamLocator(definition->targetId);
        const auto* meta = harken::FindEffectParamMeta(locator.effectType, locator.paramIndex);
        if (meta == nullptr) continue;
        if (locator.slot >= harken::kMaxFxSlotsPerVoice || locator.paramIndex >= harken::kMaxEffectParamCount)
            return false;
        std::uint32_t target = 0;
        while (target < handledCount && handled[target] != definition->targetId) ++target;
        if (target == handledCount) {
            if (handledCount == targetCount) return false;
            handled[handledCount] = definition->targetId;
            contributions[handledCount++] = meta->neutral;
        }
        float input = 0.0f;
        bool hasInput = false;
        if (reader != nullptr) {
            const auto status = reader->Read(definition->variableId, &input);
            if (status == harken::VariableReadCutValueStatus::Failed) return false;
            hasInput = status == harken::VariableReadCutValueStatus::Value;
        } else {
            hasInput = engine.params.ScopedVariableValue(&engine.emitters, emitter, definition->variableId, &input);
        }
        if (!hasInput) continue;
        const auto value = definition->Evaluate(input);
        contributions[target] = meta->combine == harken::EffectParamCombine::Multiply
            ? static_cast<float>(contributions[target]) * value
            : harken::AddFiniteContributions(contributions[target], value);
    }
    if (!engine.bindings.ActivateReservedVoiceEffectInstances(publicHandle, renderHandle, emitter)) return false;
    for (std::uint32_t i = 0; i < handledCount; ++i) {
        const auto locator = harken::UnpackEffectParamLocator(handled[i]);
        if (!engine.effectParamTargets.PrimeContribution(harken::EffectParamTargetStore::Scope::Voice,
                renderHandle, locator.slot, locator.paramIndex, locator.effectType, contributions[i], &resolvedValues[i]))
            return false;
    }

    // All members are reduced before preparing a physical DSP tuple.
    for (std::uint32_t i = 0; i < handledCount; ++i) {
        const auto locator = harken::UnpackEffectParamLocator(handled[i]);
        std::array<float, harken::kMaxEffectParamCount> fullParams{};
        const auto paramCount = harken::EffectParamCount(locator.effectType);
        for (std::uint32_t param = 0; param < paramCount; ++param)
            fullParams[param] = engine.effectParamTargets.LastCommitted(
                harken::EffectParamTargetStore::Scope::Voice, renderHandle, locator.slot, param);
        harken::CommandRecord command{};
        const bool made = MakeEffectParamCommand(
            engine, harken::EffectParamTargetStore::Scope::Voice,
            static_cast<std::uint64_t>(renderHandle), locator.slot,
            locator.paramIndex, resolvedValues[i], locator.effectType, &command,
            fullParams.data(), paramCount);
        if (!made || !writer.Push(command)) {
            return false;
        }
    }
    return true;
}

bool PrimeRecipeBindings(
    harken::Engine& engine, VnVoiceHandle publicHandle,
    VnVoiceHandle renderHandle, const VnBindingId* ids,
    std::uint32_t count) {
    CommandQueueWriter writer(engine);
    return PrimeRecipeBindingsWith(engine, publicHandle, renderHandle, ids,
                                   count, writer);
}

bool PrimeRecipeBindings(
    harken::Engine& engine, VnVoiceHandle publicHandle,
    VnVoiceHandle renderHandle, const VnBindingId* ids,
    std::uint32_t count, AdmittedCommandWriter& writer,
    const harken::VariableReadCutReader* reader) {
    return PrimeRecipeBindingsWith(engine, publicHandle, renderHandle, ids,
                                   count, writer, reader);
}

} // namespace harken_api
