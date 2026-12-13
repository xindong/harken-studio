#include "VoiceProperties.h"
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

#include "Audibility.h"
#include "DiagnosticsSupport.h"
#include "VoiceAdmission.h"
#include "VoiceControl.h"
#include "../playback/PlaybackTypes.h"

namespace harken_api {}
using namespace harken_api;

namespace harken_api::VoiceProperties {

/* Voice parameter setters share one shape: validate the value, verify the
 * handle is live, check queue admission BEFORE touching any combine slot
 * (a refused call has zero side effects), then write the API-direct slot,
 * reduce, and commit the resolved value in the same call. */

VnResult SetVoiceOutputVolume(VnVoiceHandle handle, float volumeDb,
                                uint32_t rampMs) {
    try {
    if (harken::detail::CanonicalSetMutationBlocked()) { return VN_IN_USE; }
    harken::Engine* engine = harken::detail::g_engine;
    if (engine == nullptr || engine->callbackFatalSticky) return VN_NOT_INITIALIZED;
    TraceStateful(engine, harken::kTraceCallSetVoiceOutputVolume)
        .U64(handle).F32(volumeDb).U32(rampMs);
    if (!harken::TryVolumeGainFromDb(volumeDb)) return VN_INVALID_ARG;
    const auto resolved = engine->ledger.Classify(handle);
    if (resolved.kind == harken::VoiceLedger::HandleKind::Pending) {
        auto& rec = engine->pendingStarts[resolved.ledgerSlot];
        float voiceDb = 0.0f;
        if (!TryPendingStartVoiceDb(*engine, rec, &voiceDb)) return VN_BACKPRESSURE;
        if (!VolumeStagesConvertible(voiceDb, volumeDb)) return VN_INVALID_ARG;
        rec.outputBusVolumeDb = volumeDb;
        return VN_OK;
    }
    if (resolved.kind == harken::VoiceLedger::HandleKind::Parked) {
        auto& rec = engine->parkRecords[resolved.ledgerSlot];
        if (!VolumeStagesConvertible(harken::AddFiniteContributions(rec.frozenNonSpatialDb, rec.instanceVolumeDb),
                                     volumeDb)) return VN_INVALID_ARG;
        rec.facts.outputBusVolumeDb = volumeDb;
        return VN_OK;
    }
    const VnVoiceHandle render =
        resolved.kind == harken::VoiceLedger::HandleKind::Live
            ? resolved.renderHandle : 0;
    const VnResult live = engine->voices.CheckLive(render);
    if (live != VN_OK) return live;
    if (!VoiceOutputTargetConvertible(*engine, render, volumeDb))
        return VN_INVALID_ARG;
    if (engine->params.ForeignClaim(render, harken::kTargetVoiceVolume)) {
        engine->commands.NoteBackpressure();
        return VN_BACKPRESSURE;
    }
    if (!AdmitSingleCommand(*engine)) {
        engine->commands.NoteBackpressure();
        return VN_BACKPRESSURE;
    }
    harken::CommandRecord command{};
    command.opcode = harken::kOpcodeSetVoiceVolume;
    command.payload.setVoiceVolume.handle = render;
    command.payload.setVoiceVolume.volumeDb = volumeDb;
    command.payload.setVoiceVolume.rampMs = rampMs;
    command.payload.setVoiceVolume.outputOnly = 1;
    (void)engine->commands.TryPush(command);
    engine->voicePlayFacts[static_cast<std::uint32_t>(render)].outputBusVolumeDb = volumeDb;
    return VN_OK;
    } catch (...) { harken::detail::RecordCurrentLogicAllocFailure(harken::detail::LogicAllocSite::ApiEntry);
        return VN_DEVICE_ERROR;
    }
}

VnResult SetVoiceVolume(VnVoiceHandle handle, float volumeDb,
                           uint32_t rampMs) {
    if (harken::detail::CanonicalSetMutationBlocked()) { return VN_IN_USE; }
    harken::Engine* engine = harken::detail::g_engine;
    if (engine == nullptr) {
        return VN_NOT_INITIALIZED;
    }
    if (engine->callbackFatalSticky) {
        return VN_NOT_INITIALIZED;
    }
    TraceStateful(engine, harken::kTraceCallSetVoiceVolume)
        .U64(handle)
        .F32(volumeDb)
        .U32(rampMs);
    if (!std::isfinite(volumeDb)) {
        return VN_INVALID_ARG;
    }
    // A pending-start voice stages the value; it is applied against the
    // combine model when the deferred start acquires a render slot.
    const harken::VoiceLedger::Resolved resolved =
        engine->ledger.Classify(handle);
    if (resolved.kind == harken::VoiceLedger::HandleKind::Pending) {
        if (!harken::TryVolumeGainFromDb(volumeDb)) {
            return VN_INVALID_ARG;
        }
        harken::PendingStartRecord& rec =
            engine->pendingStarts[resolved.ledgerSlot];
        float voiceDb = 0.0f;
        if (!TryPendingStartVoiceDb(*engine, rec, &voiceDb, nullptr, &volumeDb)) {
            return VN_BACKPRESSURE;
        }
        if (!VolumeStagesConvertible(voiceDb, rec.outputBusVolumeDb)) {
            return VN_INVALID_ARG;
        }
        rec.hasVolume = true;
        rec.volumeDb = volumeDb;
        return VN_OK;
    }
    if (resolved.kind == harken::VoiceLedger::HandleKind::Parked) {
        // A parked voice holds no render slot; mutate the captured replay state
        // the return will apply. Volume is part of the frozen non-spatial term
        // of the parked audibility metric, so shift that term by the change from
        // the currently captured volume — the metric (and thus return and
        // hysteresis) then tracks the new volume.
        if (!harken::TryVolumeGainFromDb(volumeDb)) {
            return VN_INVALID_ARG;
        }
        harken::ParkRecord& rec = engine->parkRecords[resolved.ledgerSlot];
        float previous = 0.0f;
        for (const harken::ParamSystem::ApiDirectState& a : rec.apiDirect) {
            if (a.targetId == harken::kTargetVoiceVolume) {
                previous = a.value;
                break;
            }
        }
        const double prospective = harken::AddFiniteContributions(rec.frozenNonSpatialDb,
            harken::AddFiniteContributions(volumeDb, -previous));
        if (!VolumeStagesConvertible(harken::AddFiniteContributions(prospective, rec.instanceVolumeDb),
                                     rec.facts.outputBusVolumeDb)) {
            return VN_INVALID_ARG;
        }
        SetParkedApiDirect(rec, harken::kTargetVoiceVolume, volumeDb);
        rec.frozenNonSpatialDb = prospective;
        return VN_OK;
    }
    const VnVoiceHandle render =
        (resolved.kind == harken::VoiceLedger::HandleKind::Live)
            ? resolved.renderHandle
            : 0;
    const VnResult live = engine->voices.CheckLive(render);
    if (live != VN_OK) {
        return live;
    }
    const float prospective = engine->params.ReduceWithSlot(
        render, harken::kTargetVoiceVolume, harken::kSlotApiDirect, volumeDb);
    if (!harken::VoiceVolumeTargetConvertible(*engine, render, prospective)) {
        return VN_INVALID_ARG;
    }
    // A target claimed by a prepared Variable bank cut cannot be overwritten
    // by an ordinary setter: the claim's snapshot is already frozen for the
    // audio slice, so the write refuses with zero side effects.
    if (engine->params.ForeignClaim(render, harken::kTargetVoiceVolume)) {
        engine->commands.NoteBackpressure();
        return VN_BACKPRESSURE;
    }
    if (!AdmitSingleCommand(*engine)) {
        engine->commands.NoteBackpressure();
        return VN_BACKPRESSURE;
    }
    // The rampMs is recorded for the tick's target-level aggregation
    // (section 9.2): if bindings on this target also change before the
    // flush, its single published command carries the max of their
    // transitions and this ramp.
    const float resolvedDb = engine->params.SetApiDirect(
        render, harken::kTargetVoiceVolume, volumeDb, rampMs);
    harken::CommandRecord command{};
    command.opcode = harken::kOpcodeSetVoiceVolume;
    command.payload.setVoiceVolume.handle = render;
    command.payload.setVoiceVolume.volumeDb = resolvedDb;
    command.payload.setVoiceVolume.rampMs = rampMs;
    (void)engine->commands.TryPush(command);
    return VN_OK;
}

bool VoiceFilterSectionStable(const harken::Engine& engine,
                              std::uint32_t filterKind, float cutoffHz,
                              float q) {
    PreparedFilterSection prepared;
    return PrepareFilterSection(
        static_cast<float>(engine.config.mixRate.SampleRate()), filterKind,
        cutoffHz, q, true, prepared);
}

VnResult SetVoiceFilter(VnVoiceHandle handle, uint32_t filterKind,
                           float cutoffHz, float q, uint32_t enable01,
                           uint32_t rampMs) {
    if (harken::detail::CanonicalSetMutationBlocked()) { return VN_IN_USE; }
    harken::Engine* engine = harken::detail::g_engine;
    if (engine == nullptr) {
        return VN_NOT_INITIALIZED;
    }
    if (engine->callbackFatalSticky) {
        return VN_NOT_INITIALIZED;
    }
    TraceStateful(engine, harken::kTraceCallSetVoiceFilter)
        .U64(handle)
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
    const bool lowpass = filterKind == harken::kFilterKindLowpass;
    const std::uint32_t cutoffTarget =
        lowpass ? harken::kTargetVoiceLowpassCutoff
                : harken::kTargetVoiceHighpassCutoff;
    const std::uint32_t qTarget =
        lowpass ? harken::kTargetVoiceLowpassQ : harken::kTargetVoiceHighpassQ;
    const float cutoffValue =
        enable01 == 0u
            ? (lowpass ? harken::kLowpassOpenHz : harken::kHighpassClosedHz)
            : cutoffHz;
    const harken::VoiceLedger::Resolved resolved =
        engine->ledger.Classify(handle);
    if (resolved.kind == harken::VoiceLedger::HandleKind::Pending) {
        if (!VoiceFilterSectionStable(*engine, filterKind, cutoffValue, q)) {
            return VN_INVALID_ARG;
        }
        harken::PendingStartRecord& rec =
            engine->pendingStarts[resolved.ledgerSlot];
        if (lowpass) {
            rec.hasLowpass = true;
            rec.lowpassCutoffHz = cutoffValue;
            rec.lowpassQ = q;
            rec.lowpassRampMs = rampMs;
        } else {
            rec.hasHighpass = true;
            rec.highpassCutoffHz = cutoffValue;
            rec.highpassQ = q;
            rec.highpassRampMs = rampMs;
        }
        return VN_OK;
    }
    if (resolved.kind == harken::VoiceLedger::HandleKind::Parked) {
        if (!VoiceFilterSectionStable(*engine, filterKind, cutoffValue, q)) {
            return VN_INVALID_ARG;
        }
        harken::ParkRecord& rec = engine->parkRecords[resolved.ledgerSlot];
        SetParkedApiDirect(rec, cutoffTarget, cutoffValue);
        SetParkedApiDirect(rec, qTarget, q);
        return VN_OK;
    }
    const VnVoiceHandle render =
        (resolved.kind == harken::VoiceLedger::HandleKind::Live)
            ? resolved.renderHandle
            : 0;
    const VnResult live = engine->voices.CheckLive(render);
    if (live != VN_OK) {
        return live;
    }
    const float prospectiveCutoff = engine->params.ReduceWithSlot(
        render, cutoffTarget, harken::kSlotApiDirect, cutoffValue);
    const float prospectiveQ = engine->params.ReduceWithSlot(
        render, qTarget, harken::kSlotApiDirect, q);
    if (!VoiceFilterSectionStable(*engine, filterKind, prospectiveCutoff,
                                  prospectiveQ)) {
        return VN_INVALID_ARG;
    }
    if (engine->params.ForeignClaim(render, cutoffTarget) ||
        engine->params.ForeignClaim(render, qTarget)) {
        engine->commands.NoteBackpressure();
        return VN_BACKPRESSURE;
    }
    if (!AdmitSingleCommand(*engine)) {
        engine->commands.NoteBackpressure();
        return VN_BACKPRESSURE;
    }
    engine->params.SetApiDirect(render, cutoffTarget, cutoffValue, rampMs);
    engine->params.SetApiDirect(render, qTarget, q, rampMs);
    harken::ParamCommit commit;
    commit.handle = render;
    commit.targetId = cutoffTarget;
    commit.resolved = engine->params.ResolvedValue(render, cutoffTarget);
    commit.rampMs = rampMs;
    harken::CommandRecord command{};
    if (!MakeParamCommand(*engine, commit, &command)) {
        return VN_INVALID_ARG;
    }
    (void)engine->commands.TryPush(command);
    return VN_OK;
}

VnResult SetVoicePitch(VnVoiceHandle handle, float ratio) {
    if (harken::detail::CanonicalSetMutationBlocked()) { return VN_IN_USE; }
    harken::Engine* engine = harken::detail::g_engine;
    if (engine == nullptr) {
        return VN_NOT_INITIALIZED;
    }
    if (engine->callbackFatalSticky) {
        return VN_NOT_INITIALIZED;
    }
    TraceStateful(engine, harken::kTraceCallSetVoicePitch)
        .U64(handle)
        .F32(ratio);
    // The ratio enters the combine model as cents (1200 * log2(ratio)), so
    // zero and negative values are structurally meaningless here — unlike
    // The raw-Voice descriptor, where zero means "field not filled in".
    if (!std::isfinite(ratio) || ratio <= 0.0f || ratio > 64.0f) {
        return VN_INVALID_ARG;
    }
    // A pending-start voice stages the ratio; applied at deferred start.
    const harken::VoiceLedger::Resolved resolved =
        engine->ledger.Classify(handle);
    if (resolved.kind == harken::VoiceLedger::HandleKind::Pending) {
        const VnResult guard = GuardCompletionMutation(*engine, handle);
        if (guard != VN_OK) {
            return guard;
        }
        harken::PendingStartRecord& rec =
            engine->pendingStarts[resolved.ledgerSlot];
        rec.hasPitch = true;
        rec.pitchRatio = static_cast<double>(ratio);
        return VN_OK;
    }
    if (resolved.kind == harken::VoiceLedger::HandleKind::Parked) {
        const VnResult guard = GuardCompletionMutation(*engine, handle);
        if (guard != VN_OK) {
            return guard;
        }
        // Adjust the captured resolved pitch by the API-direct DELTA in cents so
        // any binding contribution folded into it at park is preserved, then
        // wire-clamp for the virtual advance rate (as the render path clamps).
        harken::ParkRecord& rec = engine->parkRecords[resolved.ledgerSlot];
        const double newCents = harken::RatioToCents(static_cast<double>(ratio));
        double oldCents = 0.0;
        for (const harken::ParamSystem::ApiDirectState& a : rec.apiDirect) {
            if (a.targetId == harken::kTargetVoicePitch) {
                oldCents = static_cast<double>(a.value);
                break;
            }
        }
        const double resolvedPitchCents =
            rec.resolvedPitchCents + (newCents - oldCents);
        // The wire-clamped virtual rate is the non-instance cents plus
        // the live instance pitch term (kept current by the per-tick
        // parked re-evaluation).
        const double resolvedPitchRatio =
            WireRatioFromCents(resolvedPitchCents + rec.instancePitchCents);
        SetParkedApiDirect(rec, harken::kTargetVoicePitch,
                           static_cast<float>(newCents));
        rec.resolvedPitchCents = resolvedPitchCents;
        rec.resolvedPitchRatio = resolvedPitchRatio;
        return VN_OK;
    }
    const VnVoiceHandle render =
        (resolved.kind == harken::VoiceLedger::HandleKind::Live)
            ? resolved.renderHandle
            : 0;
    const VnResult live = engine->voices.CheckLive(render);
    if (live != VN_OK) {
        return live;
    }
    const VnResult guard = GuardCompletionMutation(*engine, handle);
    if (guard != VN_OK) {
        return guard;
    }
    if (engine->params.ForeignClaim(render, harken::kTargetVoicePitch)) {
        engine->commands.NoteBackpressure();
        return VN_BACKPRESSURE;
    }
    if (!AdmitSingleCommand(*engine)) {
        engine->commands.NoteBackpressure();
        return VN_BACKPRESSURE;
    }
    const float cents = static_cast<float>(
        harken::RatioToCents(static_cast<double>(ratio)));
    const float resolvedCents = engine->params.SetApiDirect(
        render, harken::kTargetVoicePitch, cents);
    // The setter validated ITS argument, but the reduction may add
    // binding contributions on top; the shared wire clamp keeps the final
    // ratio inside the supported span on this path too.
    harken::CommandRecord command{};
    command.opcode = harken::kOpcodeSetVoicePitch;
    command.payload.setVoicePitch.handle = render;
    command.payload.setVoicePitch.ratio =
        WireRatioFromCents(static_cast<double>(resolvedCents));
    command.payload.setVoicePitch.rampMs = 0;
    (void)engine->commands.TryPush(command);
    return VN_OK;
}

} // namespace harken_api::VoiceProperties
