#include "SpatialControl.h"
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

#include "../action/DeferredExecution.h"
#include "../action/StopControl.h"
#include "Audibility.h"
#include "DiagnosticsSupport.h"
#include "VoiceAdmission.h"
#include "VoiceControl.h"
#include "../playback/PlaybackTemplates.h"
#include "../playback/PlaybackTypes.h"

namespace harken_api {}
using namespace harken_api;

namespace harken_api::SpatialControl {

VnResult SetVoicePosition(VnVoiceHandle handle, VnVec3 position) {
    if (harken::detail::CanonicalSetMutationBlocked()) { return VN_IN_USE; }
    harken::Engine* engine = harken::detail::g_engine;
    if (engine == nullptr) {
        return VN_NOT_INITIALIZED;
    }
    if (engine->callbackFatalSticky) {
        return VN_NOT_INITIALIZED;
    }
    TraceStateful(engine, harken::kTraceCallSetVoicePosition)
        .U64(handle)
        .Vec3(position);
    // Precedence: an attached voice derives its position from the emitter, so
    // that refusal (VN_EMITTER_ATTACHED — one owner per fact) outranks argument
    // validation; a caller learns the voice is emitter-owned whatever it
    // passed. Below the gate a bad value is still reported before a stale
    // handle (value-before-handle), matching the other voice setters. Pending
    // checks the staged emitter; live checks the mirror's emitter.
    const harken::VoiceLedger::Resolved resolved =
        engine->ledger.Classify(handle);
    if (resolved.kind == harken::VoiceLedger::HandleKind::Pending) {
        harken::PendingStartRecord& rec =
            engine->pendingStarts[resolved.ledgerSlot];
        if (engine->emitters.Context(rec.emitterHandle).spatialEmitter != 0) {
            return VN_EMITTER_ATTACHED;
        }
        if (!std::isfinite(position.x) || !std::isfinite(position.y) ||
            !std::isfinite(position.z)) {
            return VN_INVALID_ARG;
        }
        // A pending-start voice stages the position; applied at deferred start.
        rec.hasPosition = true;
        rec.setPosX = position.x;
        rec.setPosY = position.y;
        rec.setPosZ = position.z;
        rec.source.posX = position.x;
        rec.source.posY = position.y;
        rec.source.posZ = position.z;
        return VN_OK;
    }
    if (resolved.kind == harken::VoiceLedger::HandleKind::Parked) {
        // Attachment refusal outranks value/handle, as for a live voice; then a
        // bad value is refused. The captured position feeds both the return and
        // the parked audibility metric (distance attenuation), so moving a parked
        // voice can change whether it returns.
        harken::ParkRecord& rec = engine->parkRecords[resolved.ledgerSlot];
        if (rec.spatial.emitterHandle != 0 &&
            engine->emitters.IsLive(rec.spatial.emitterHandle)) {
            return VN_EMITTER_ATTACHED;
        }
        if (!std::isfinite(position.x) || !std::isfinite(position.y) ||
            !std::isfinite(position.z)) {
            return VN_INVALID_ARG;
        }
        rec.spatial.posX = position.x;
        rec.spatial.posY = position.y;
        rec.spatial.posZ = position.z;
        return VN_OK;
    }
    const VnVoiceHandle render =
        (resolved.kind == harken::VoiceLedger::HandleKind::Live)
            ? resolved.renderHandle
            : 0;
    const VnResult live = engine->voices.CheckLive(render);
    if (live == VN_OK) {
        const VnEmitterHandle attached =
            engine->spatial.AttachedEmitter(render);
        if (attached != 0 && engine->emitters.IsLive(attached)) {
            return VN_EMITTER_ATTACHED;
        }
    }
    if (!std::isfinite(position.x) || !std::isfinite(position.y) ||
        !std::isfinite(position.z)) {
        return VN_INVALID_ARG;
    }
    if (live != VN_OK) {
        return live;
    }
    // Position is stored, not combined: it is not a curve target, so it
    // bypasses the combine model and travels as a plain value. The
    // logic-side mirror updates only after queue admission so a refused
    // call has zero side effects; acoustic consequences (for spatialized
    // voices) evaluate from the mirror at the next Vn_Update.
    harken::CommandRecord command{};
    command.opcode = harken::kOpcodeSetVoicePosition;
    command.payload.setVoicePosition.handle = render;
    command.payload.setVoicePosition.x = position.x;
    command.payload.setVoicePosition.y = position.y;
    command.payload.setVoicePosition.z = position.z;
    if (!AdmitSingleCommand(*engine)) {
        engine->commands.NoteBackpressure();
        return VN_BACKPRESSURE;
    }
    (void)engine->commands.TryPush(command); // space verified above
    engine->spatial.SetVoicePosition(render, position.x, position.y,
                                     position.z);
    return VN_OK;
}

VnResult SetVoiceDistanceScale(VnVoiceHandle handle, float scale) {
    if (harken::detail::CanonicalSetMutationBlocked()) { return VN_IN_USE; }
    harken::Engine* engine = harken::detail::g_engine;
    if (engine == nullptr) {
        return VN_NOT_INITIALIZED;
    }
    if (engine->callbackFatalSticky) {
        return VN_NOT_INITIALIZED;
    }
    TraceStateful(engine, harken::kTraceCallSetVoiceDistanceScale)
        .U64(handle)
        .F32(scale);
    if (!std::isfinite(scale) || scale < 0.01f || scale > 100.0f) {
        return VN_INVALID_ARG;
    }

    const harken::VoiceLedger::Resolved resolved =
        engine->ledger.Classify(handle);
    if (resolved.kind == harken::VoiceLedger::HandleKind::Pending) {
        harken::PendingStartRecord& rec =
            engine->pendingStarts[resolved.ledgerSlot];
        rec.hasDistanceScale = true;
        rec.distanceScale = scale;
        return VN_OK;
    }
    if (resolved.kind == harken::VoiceLedger::HandleKind::Parked) {
        engine->parkRecords[resolved.ledgerSlot].spatial.distanceScale = scale;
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
    if (!AdmitSingleCommand(*engine)) {
        engine->commands.NoteBackpressure();
        return VN_BACKPRESSURE;
    }
    engine->spatial.SetVoiceDistanceScale(render, scale);
    return VN_OK;
}

VnResult SetVoiceSpatializationMix(VnVoiceHandle handle, float mix) {
    if (harken::detail::CanonicalSetMutationBlocked()) { return VN_IN_USE; }
    harken::Engine* engine = harken::detail::g_engine;
    if (engine == nullptr) {
        return VN_NOT_INITIALIZED;
    }
    if (engine->callbackFatalSticky) {
        return VN_NOT_INITIALIZED;
    }
    TraceStateful(engine, harken::kTraceCallSetVoiceSpatializationMix)
        .U64(handle)
        .F32(mix);
    if (!std::isfinite(mix) || mix < 0.0f || mix > 1.0f) {
        return VN_INVALID_ARG;
    }

    const harken::VoiceLedger::Resolved resolved =
        engine->ledger.Classify(handle);
    if (resolved.kind == harken::VoiceLedger::HandleKind::Pending) {
        harken::PendingStartRecord& rec =
            engine->pendingStarts[resolved.ledgerSlot];
        rec.hasSpatializationMix = true;
        rec.spatializationMix = mix;
        return VN_OK;
    }
    if (resolved.kind == harken::VoiceLedger::HandleKind::Parked) {
        engine->parkRecords[resolved.ledgerSlot].spatial.spatializationMix =
            mix;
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
    if (!AdmitSingleCommand(*engine)) {
        engine->commands.NoteBackpressure();
        return VN_BACKPRESSURE;
    }
    harken::CommandRecord command{};
    command.opcode = harken::kOpcodeSetVoiceSpatialScalar;
    command.payload.setVoiceSpatialScalar.handle = render;
    command.payload.setVoiceSpatialScalar.value = mix;
    command.payload.setVoiceSpatialScalar.kind =
        harken::kSpatialScalarKindSpatializationMix;
    (void)engine->commands.TryPush(command);
    engine->spatial.SetVoiceSpatializationMix(render, mix);
    return VN_OK;
}

VnResult SetVoicePan(VnVoiceHandle handle, float pan) {
    if (harken::detail::CanonicalSetMutationBlocked()) { return VN_IN_USE; }
    harken::Engine* engine = harken::detail::g_engine;
    if (engine == nullptr) {
        return VN_NOT_INITIALIZED;
    }
    if (engine->callbackFatalSticky) {
        return VN_NOT_INITIALIZED;
    }
    TraceStateful(engine, harken::kTraceCallSetVoicePan).U64(handle).F32(pan);
    if (!std::isfinite(pan) || pan < -1.0f || pan > 1.0f) {
        return VN_INVALID_ARG;
    }
    const harken::VoiceLedger::Resolved resolved =
        engine->ledger.Classify(handle);
    if (resolved.kind == harken::VoiceLedger::HandleKind::Pending) {
        harken::PendingStartRecord& rec =
            engine->pendingStarts[resolved.ledgerSlot];
        rec.hasPan = true;
        rec.pan = pan;
        return VN_OK;
    }
    if (resolved.kind == harken::VoiceLedger::HandleKind::Parked) {
        SetParkedApiDirect(engine->parkRecords[resolved.ledgerSlot],
                           harken::kTargetVoicePan, pan);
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
    if (engine->params.ForeignClaim(render, harken::kTargetVoicePan)) {
        engine->commands.NoteBackpressure();
        return VN_BACKPRESSURE;
    }
    if (!AdmitSingleCommand(*engine)) {
        engine->commands.NoteBackpressure();
        return VN_BACKPRESSURE;
    }
    const float resolvedPan =
        engine->params.SetApiDirect(render, harken::kTargetVoicePan, pan);
    const harken::ResolvedPanGains gains =
        harken::ResolvePanGains(engine->config.mixChannelLayout, resolvedPan);
    harken::CommandRecord command{};
    command.opcode = harken::kOpcodeSetVoicePan;
    command.payload.setVoicePan.handle = render;
    command.payload.setVoicePan.pan = gains.pan;
    command.payload.setVoicePan.pan2d = engine->params.ReduceWithSlot(
        render, harken::kTargetVoicePan, harken::kSlotAttenuation, 0.0f);
    command.payload.setVoicePan.gain0 = gains.gain0;
    command.payload.setVoicePan.gain1 = gains.gain1;
    command.payload.setVoicePan.channel0 = gains.channel0;
    command.payload.setVoicePan.channel1 = gains.channel1;
    (void)engine->commands.TryPush(command);
    return VN_OK;
}

VnResult SetVoiceWidth(VnVoiceHandle handle, float width) {
    if (harken::detail::CanonicalSetMutationBlocked()) { return VN_IN_USE; }
    harken::Engine* engine = harken::detail::g_engine;
    if (engine == nullptr) {
        return VN_NOT_INITIALIZED;
    }
    if (engine->callbackFatalSticky) {
        return VN_NOT_INITIALIZED;
    }
    TraceStateful(engine, harken::kTraceCallSetVoiceWidth).U64(handle).F32(width);
    if (!std::isfinite(width) || width < 0.0f || width > 1.0f) {
        return VN_INVALID_ARG;
    }
    const harken::VoiceLedger::Resolved resolved =
        engine->ledger.Classify(handle);
    if (resolved.kind == harken::VoiceLedger::HandleKind::Pending) {
        harken::PendingStartRecord& rec =
            engine->pendingStarts[resolved.ledgerSlot];
        rec.hasWidth = true;
        rec.width = width;
        return VN_OK;
    }
    if (resolved.kind == harken::VoiceLedger::HandleKind::Parked) {
        SetParkedApiDirect(engine->parkRecords[resolved.ledgerSlot],
                           harken::kTargetVoiceWidth, width);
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
    if (engine->params.ForeignClaim(render, harken::kTargetVoiceWidth)) {
        engine->commands.NoteBackpressure();
        return VN_BACKPRESSURE;
    }
    if (!AdmitSingleCommand(*engine)) {
        engine->commands.NoteBackpressure();
        return VN_BACKPRESSURE;
    }
    const float resolvedWidth =
        engine->params.SetApiDirect(render, harken::kTargetVoiceWidth, width);
    harken::CommandRecord command{};
    command.opcode = harken::kOpcodeSetVoiceSpatialScalar;
    command.payload.setVoiceSpatialScalar.handle = render;
    command.payload.setVoiceSpatialScalar.value = resolvedWidth;
    command.payload.setVoiceSpatialScalar.kind = harken::kSpatialScalarKindWidth;
    (void)engine->commands.TryPush(command);
    return VN_OK;
}

/* Spatial surface: listener pose, attenuation profiles, and per-voice
 * emitter facts are logic-side state consumed by the per-tick spatial
 * evaluation in Vn_Update — none of these calls touch the command queue
 * directly; their acoustic consequences travel as resolved parameter
 * commits at the next update. */

VnResult SetListener(VnVec3 pos, VnVec3 forward, VnVec3 up) {
    if (harken::detail::CanonicalSetMutationBlocked()) { return VN_IN_USE; }
    harken::Engine* engine = harken::detail::g_engine;
    if (engine == nullptr) {
        return VN_NOT_INITIALIZED;
    }
    if (engine->callbackFatalSticky) {
        return VN_NOT_INITIALIZED;
    }
    TraceStateful(engine, harken::kTraceCallSetListener)
        .Vec3(pos)
        .Vec3(forward)
        .Vec3(up);
    if (!std::isfinite(pos.x) || !std::isfinite(pos.y) ||
        !std::isfinite(pos.z) || !std::isfinite(forward.x) ||
        !std::isfinite(forward.y) || !std::isfinite(forward.z) ||
        !std::isfinite(up.x) || !std::isfinite(up.y) ||
        !std::isfinite(up.z)) {
        return VN_INVALID_ARG;
    }
    return engine->spatial.SetListener(pos, forward, up);
}

VnResult SetListenerDistanceReference(VnEmitterHandle handle) {
    if (harken::detail::CanonicalSetMutationBlocked()) { return VN_IN_USE; }
    harken::Engine* engine = harken::detail::g_engine;
    if (engine == nullptr || engine->callbackFatalSticky) {
        return VN_NOT_INITIALIZED;
    }
    TraceStateful(engine, harken::kTraceCallSetListenerDistanceReference)
        .U64(engine->trace != nullptr && harken::tracing::Active(engine->trace.get())
                  ? harken::tracing::RecordedEmitterHandle(engine->trace.get(), handle)
                  : handle);
    return engine->spatial.SetListenerDistanceReference(handle, engine->emitters);
}

VnResult RegisterAttenuation(VnAttenuationId id,
                                const VnAttenuationDesc* desc) {
    if (harken::detail::CanonicalSetMutationBlocked()) { return VN_IN_USE; }
    harken::Engine* engine = harken::detail::g_engine;
    if (engine == nullptr) {
        return VN_NOT_INITIALIZED;
    }
    if (engine->callbackFatalSticky) {
        return VN_NOT_INITIALIZED;
    }
    TraceStateful(engine, harken::kTraceCallRegisterAttenuation)
        .ObjectId(id)
        .AttenuationDesc(desc);
    return engine->spatial.RegisterProfile(id, desc);
}

VnResult BindVoiceAttenuation(VnVoiceHandle handle,
                                 VnAttenuationId attenuationId) {
    if (harken::detail::CanonicalSetMutationBlocked()) { return VN_IN_USE; }
    harken::Engine* engine = harken::detail::g_engine;
    if (engine == nullptr) {
        return VN_NOT_INITIALIZED;
    }
    if (engine->callbackFatalSticky) {
        return VN_NOT_INITIALIZED;
    }
    TraceStateful(engine, harken::kTraceCallBindVoiceAttenuation)
        .U64(handle)
        .ObjectId(attenuationId);
    // A pending-start voice stages the bind (validated now against the same
    // VN_UNKNOWN_ID contract); applied at deferred start.
    const harken::VoiceLedger::Resolved resolved =
        engine->ledger.Classify(handle);
    if (!engine->spatial.HasProfile(attenuationId)) {
        return VN_UNKNOWN_ID;
    }
    const std::uint64_t generation =
        engine->spatial.CurrentProfileGeneration(attenuationId);
    if (resolved.kind == harken::VoiceLedger::HandleKind::Pending) {
        harken::PendingStartRecord& rec =
            engine->pendingStarts[resolved.ledgerSlot];
        rec.hasAttenuation = true;
        rec.attenuationId = attenuationId;
        rec.attenuationGeneration = generation;
        return VN_OK;
    }
    if (resolved.kind == harken::VoiceLedger::HandleKind::Parked) {
        engine->parkRecords[resolved.ledgerSlot].spatial.attenuationId =
            attenuationId;
        engine->parkRecords[resolved.ledgerSlot].spatial.attenuationGeneration =
            generation;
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
    return engine->spatial.BindVoice(render, attenuationId, generation);
}

VnResult SetVoiceOrientation(VnVoiceHandle handle, VnVec3 forward) {
    if (harken::detail::CanonicalSetMutationBlocked()) { return VN_IN_USE; }
    harken::Engine* engine = harken::detail::g_engine;
    if (engine == nullptr) {
        return VN_NOT_INITIALIZED;
    }
    if (engine->callbackFatalSticky) {
        return VN_NOT_INITIALIZED;
    }
    TraceStateful(engine, harken::kTraceCallSetVoiceOrientation)
        .U64(handle)
        .Vec3(forward);
    // Precedence mirrors Vn_SetVoicePosition: the emitter-attachment refusal
    // (VN_EMITTER_ATTACHED — one owner per fact) outranks argument validation,
    // and below it a bad value is reported before a stale handle
    // (value-before-handle). A vector with no usable direction — zero length,
    // or components so large that even the double-domain length overflows —
    // defines no cone axis and is an invalid argument, not a representable
    // orientation. Pending checks the staged emitter; live the mirror's.
    const harken::VoiceLedger::Resolved resolved =
        engine->ledger.Classify(handle);
    if (resolved.kind == harken::VoiceLedger::HandleKind::Pending) {
        harken::PendingStartRecord& rec =
            engine->pendingStarts[resolved.ledgerSlot];
        if (engine->emitters.Context(rec.emitterHandle).spatialEmitter != 0) {
            return VN_EMITTER_ATTACHED;
        }
        if (!std::isfinite(forward.x) || !std::isfinite(forward.y) ||
            !std::isfinite(forward.z)) {
            return VN_INVALID_ARG;
        }
        const double lengthSq =
            static_cast<double>(forward.x) * forward.x +
            static_cast<double>(forward.y) * forward.y +
            static_cast<double>(forward.z) * forward.z;
        if (!std::isfinite(lengthSq) || !(lengthSq > 0.0)) {
            return VN_INVALID_ARG;
        }
        // A pending-start voice stages the orientation; applied at start.
        const double length = std::sqrt(lengthSq);
        rec.source.fwdX = static_cast<float>(forward.x / length);
        rec.source.fwdY = static_cast<float>(forward.y / length);
        rec.source.fwdZ = static_cast<float>(forward.z / length);
        return VN_OK;
    }
    if (resolved.kind == harken::VoiceLedger::HandleKind::Parked) {
        // Same precedence as live: attachment refusal, then value. Stored raw;
        // the return's SetVoiceOrientation normalizes it (as the direct-park
        // capture does).
        harken::ParkRecord& rec = engine->parkRecords[resolved.ledgerSlot];
        if (rec.spatial.emitterHandle != 0 &&
            engine->emitters.IsLive(rec.spatial.emitterHandle)) {
            return VN_EMITTER_ATTACHED;
        }
        if (!std::isfinite(forward.x) || !std::isfinite(forward.y) ||
            !std::isfinite(forward.z)) {
            return VN_INVALID_ARG;
        }
        const double lengthSq = static_cast<double>(forward.x) * forward.x +
                                static_cast<double>(forward.y) * forward.y +
                                static_cast<double>(forward.z) * forward.z;
        if (!std::isfinite(lengthSq) || !(lengthSq > 0.0)) {
            return VN_INVALID_ARG;
        }
        rec.spatial.fwdX = forward.x;
        rec.spatial.fwdY = forward.y;
        rec.spatial.fwdZ = forward.z;
        return VN_OK;
    }
    const VnVoiceHandle render =
        (resolved.kind == harken::VoiceLedger::HandleKind::Live)
            ? resolved.renderHandle
            : 0;
    const VnResult live = engine->voices.CheckLive(render);
    if (live == VN_OK) {
        const VnEmitterHandle attached =
            engine->spatial.AttachedEmitter(render);
        if (attached != 0 && engine->emitters.IsLive(attached)) {
            return VN_EMITTER_ATTACHED;
        }
    }
    if (!std::isfinite(forward.x) || !std::isfinite(forward.y) ||
        !std::isfinite(forward.z)) {
        return VN_INVALID_ARG;
    }
    const double lengthSq =
        static_cast<double>(forward.x) * forward.x +
        static_cast<double>(forward.y) * forward.y +
        static_cast<double>(forward.z) * forward.z;
    if (!std::isfinite(lengthSq) || !(lengthSq > 0.0)) {
        return VN_INVALID_ARG;
    }
    if (live != VN_OK) {
        return live;
    }
    return engine->spatial.SetVoiceOrientation(render, forward);
}

/* Emitter surface: logic-side game objects that many voices follow. Creating,
 * destroying, and moving an emitter, and its local Variable overrides, are all
 * logic-side state consumed by the per-tick spatial fan-out and binding
 * evaluation in Vn_Update; none of these calls touch the audio thread. */

static VnResult CreateEmitterObserved(VnEmitterHandle* outHandle, uint32_t flags,
                                      bool extended) {
    harken::monitor::IdentityMutationScope identityMutation;
    if (outHandle == nullptr) return VN_INVALID_ARG;
    *outHandle = 0;
    try {
    if (harken::detail::CanonicalSetMutationBlocked()) { return VN_IN_USE; }
    harken::Engine* engine = harken::detail::g_engine;
    if (engine == nullptr) {
        return VN_NOT_INITIALIZED;
    }
    if (engine->callbackFatalSticky) {
        return VN_NOT_INITIALIZED;
    }
    harken::TraceCallScribe trace =
        TraceStateful(engine, extended ? harken::kTraceCallCreateEmitterEx
                                      : harken::kTraceCallCreateEmitter);
    if (extended) trace.U32(flags);
    if (outHandle == nullptr) {
        return VN_INVALID_ARG;
    }
    VnEmitterHandle handle = 0;
    const auto result = engine->emitters.PrepareCreate(handle);
    if (result != VN_OK) {
        if (result == VN_NO_EMITTER) ++engine->noEmitterCount;
        trace.U64(0);
        return result;
    }
    if (!engine->monitorEmitters.PrepareSlot(handle) || !engine->variables.NoteEmitterCreated(handle)) {
        trace.U64(0);
        return VN_OUT_OF_MEMORY;
    }
    engine->emitters.PublishCreate(handle, (flags & VN_EMITTER_CREATE_STATE_ONLY) != 0);
    engine->monitorEmitters.NoteCreated(handle);
    *outHandle = handle;
    if (engine->trace != nullptr && harken::tracing::Active(engine->trace.get())) {
        harken::tracing::RememberEmitterHandle(engine->trace.get(), handle);
        trace.U64(harken::tracing::RecordedEmitterHandle(engine->trace.get(), handle));
    }
    return VN_OK;

    } catch (...) { harken::detail::RecordCurrentLogicAllocFailure(harken::detail::LogicAllocSite::EngineStorage);
        return VN_DEVICE_ERROR;
    }}

VnResult CreateEmitter(VnEmitterHandle* outHandle) {
    return CreateEmitterObserved(outHandle, 0, false);
}

VnResult CreateEmitterEx(const VnEmitterCreateDescV1* desc,
                          VnEmitterHandle* outHandle) {
    if (outHandle == nullptr) return VN_INVALID_ARG;
    *outHandle = 0;
    if (desc == nullptr || desc->structSize != sizeof(VnEmitterCreateDescV1) ||
        (desc->flags & ~VN_EMITTER_CREATE_STATE_ONLY) != 0 ||
        desc->reserved0 != 0) return VN_INVALID_ARG;
    return CreateEmitterObserved(outHandle, desc->flags, true);
}

VnResult DestroyEmitter(VnEmitterHandle handle) {
    harken::monitor::IdentityMutationScope identityMutation;
    if (harken::detail::CanonicalSetMutationBlocked()) { return VN_IN_USE; }
    harken::Engine* engine = harken::detail::g_engine;
    if (engine == nullptr) {
        return VN_NOT_INITIALIZED;
    }
    if (engine->callbackFatalSticky) {
        return VN_NOT_INITIALIZED;
    }
    harken::VariableOperationScope variableOperation(engine);
    TraceStateful(engine, harken::kTraceCallDestroyEmitter).U64(engine->trace != nullptr && harken::tracing::Active(engine->trace.get())
                  ? harken::tracing::RecordedEmitterHandle(engine->trace.get(), handle)
                  : handle);
    // Detach is lazy: attached voices keep playing — the spatializer freezes
    // each at its last emitter-derived pose on the next update and Variable
    // reads fall back to global — because the handle no longer resolves live.
    if (!engine->emitters.IsPublicLive(handle)) {
        return VN_STALE_HANDLE;
    }
    if (!harken::CancelActionDeferred(
            *engine, harken::ActionDeferredCancelMatch::Emitter, handle,
            harken::ActionTerminalReason::TargetGone)) {
        engine->RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
        return VN_RUNTIME_RECREATE_REQUIRED;
    }
    if (!engine->CancelInitialSelectionBatchesForEmitter(handle) || !engine->emitters.Destroy(handle)) {
        engine->RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
        return VN_RUNTIME_RECREATE_REQUIRED;
    }
    engine->spatial.NoteEmitterDestroyed(handle);
    (void)engine->actionCooldowns.RemoveEmitter(handle);
    engine->queueCheckpoints.RetireEmitter(static_cast<std::uint32_t>(handle), static_cast<std::uint32_t>(handle >> 32));
    engine->selectionMemory.RetireEmitter(
        static_cast<std::uint32_t>(handle),
        static_cast<std::uint32_t>(handle >> 32));
    engine->variables.NoteEmitterDestroyed(*engine, handle);
    // The fallback-to-global flip is a latent input change for every
    // binding on the attached voices: mark their targets pending-input so
    // an active deferral's reservation covers the demand the next
    // evaluation realizes.
    engine->params.NoteEmitterDetached(handle);
    engine->monitorEmitters.NoteDestroyed(handle);
    return VN_OK;
}

VnResult SetEmitterPosition(VnEmitterHandle handle, VnVec3 position) {
    if (harken::detail::CanonicalSetMutationBlocked()) { return VN_IN_USE; }
    harken::Engine* engine = harken::detail::g_engine;
    if (engine == nullptr) {
        return VN_NOT_INITIALIZED;
    }
    if (engine->callbackFatalSticky) {
        return VN_NOT_INITIALIZED;
    }
    TraceStateful(engine, harken::kTraceCallSetEmitterPosition)
        .U64(engine->trace != nullptr && harken::tracing::Active(engine->trace.get())
                  ? harken::tracing::RecordedEmitterHandle(engine->trace.get(), handle)
                  : handle)
        .Vec3(position);
    if (!std::isfinite(position.x) || !std::isfinite(position.y) ||
        !std::isfinite(position.z)) {
        return VN_INVALID_ARG;
    }
    if (!engine->emitters.IsPublicLive(handle)) return VN_STALE_HANDLE;
    if (engine->emitters.Context(handle).spatialEmitter == 0)
        return VN_CAPABILITY_UNAVAILABLE;
    return engine->emitters.SetPosition(handle, position.x, position.y,
                                        position.z)
               ? VN_OK
               : VN_STALE_HANDLE;
}

VnResult SetEmitterDistanceScale(VnEmitterHandle handle, float scale) {
    if (harken::detail::CanonicalSetMutationBlocked()) { return VN_IN_USE; }
    harken::Engine* engine = harken::detail::g_engine;
    if (engine == nullptr || engine->callbackFatalSticky) {
        return VN_NOT_INITIALIZED;
    }
    TraceStateful(engine, harken::kTraceCallSetEmitterDistanceScale)
        .U64(engine->trace != nullptr && harken::tracing::Active(engine->trace.get())
                  ? harken::tracing::RecordedEmitterHandle(engine->trace.get(), handle)
                  : handle)
        .F32(scale);
    if (!std::isfinite(scale) || !(scale > 0.0f)) {
        return VN_INVALID_ARG;
    }
    if (!engine->emitters.IsPublicLive(handle)) return VN_STALE_HANDLE;
    if (engine->emitters.Context(handle).spatialEmitter == 0)
        return VN_CAPABILITY_UNAVAILABLE;
    return engine->emitters.SetDistanceScale(handle, scale) ? VN_OK : VN_STALE_HANDLE;
}

VnResult SetEmitterOrientation(VnEmitterHandle handle, VnVec3 forward) {
    if (harken::detail::CanonicalSetMutationBlocked()) { return VN_IN_USE; }
    harken::Engine* engine = harken::detail::g_engine;
    if (engine == nullptr) {
        return VN_NOT_INITIALIZED;
    }
    if (engine->callbackFatalSticky) {
        return VN_NOT_INITIALIZED;
    }
    TraceStateful(engine, harken::kTraceCallSetEmitterOrientation)
        .U64(engine->trace != nullptr && harken::tracing::Active(engine->trace.get())
                  ? harken::tracing::RecordedEmitterHandle(engine->trace.get(), handle)
                  : handle)
        .Vec3(forward);
    if (!std::isfinite(forward.x) || !std::isfinite(forward.y) ||
        !std::isfinite(forward.z)) {
        return VN_INVALID_ARG;
    }
    // Normalize on the logic side (double domain: finite components near
    // FLT_MAX overflow float products) so the stored axis is unit length and
    // the per-tick fan-out never renormalizes.
    const double lengthSq = static_cast<double>(forward.x) * forward.x +
                            static_cast<double>(forward.y) * forward.y +
                            static_cast<double>(forward.z) * forward.z;
    if (!std::isfinite(lengthSq) || !(lengthSq > 0.0)) {
        return VN_INVALID_ARG;
    }
    const double len = std::sqrt(lengthSq);
    const float fx = static_cast<float>(forward.x / len);
    const float fy = static_cast<float>(forward.y / len);
    const float fz = static_cast<float>(forward.z / len);
    if (!engine->emitters.IsPublicLive(handle)) return VN_STALE_HANDLE;
    if (engine->emitters.Context(handle).spatialEmitter == 0)
        return VN_CAPABILITY_UNAVAILABLE;
    return engine->emitters.SetOrientation(handle, fx, fy, fz)
               ? VN_OK
               : VN_STALE_HANDLE;
}

static VnResult StopEmitterObserved(VnEmitterHandle handle, uint32_t fadeMs,
                                  const harken::MonitorControlCause& cause) {
    try {
    if (harken::detail::CanonicalSetMutationBlocked()) { return VN_IN_USE; }
    harken::Engine* engine = harken::detail::g_engine;
    if (engine == nullptr) {
        return VN_NOT_INITIALIZED;
    }
    if (engine->callbackFatalSticky) {
        return VN_NOT_INITIALIZED;
    }
    harken::VariableOperationScope variableOperation(engine);
    TraceStateful(engine, harken::kTraceCallStopEmitter)
        .U64(engine->trace != nullptr && harken::tracing::Active(engine->trace.get())
                  ? harken::tracing::RecordedEmitterHandle(engine->trace.get(), handle)
                  : handle)
        .U32(fadeMs);
    if (!engine->emitters.IsPublicLive(handle)) {
        return VN_STALE_HANDLE;
    }
    if (StopTargetSetTouchesGuardedVoice(
            *engine,
            [&](VnVoiceHandle render) {
                return engine->params.EmitterHandleOf(render) == handle;
            },
            [&](std::uint32_t, const harken::PendingStartRecord& rec) {
                return rec.emitterHandle == handle;
            },
            [&](std::uint32_t, const harken::ParkRecord& rec) {
                return rec.stateEmitter == handle;
            })) {
        engine->commands.NoteBackpressure();
        return VN_BACKPRESSURE;
    }
    // Count the live attached voices first so the whole set of stops is
    // admitted atomically: a command queue that cannot hold them all refuses
    // with zero stops issued (retry after a pump), matching the all-or-nothing
    // shape of the other multi-command paths.
    std::uint32_t attachedLive = 0;
    engine->ledger.ForEachLive([&](VnVoiceHandle render, std::uint32_t,
                                   std::uint64_t, bool) {
        if (engine->params.EmitterHandleOf(render) == handle) {
            ++attachedLive;
        }
    });
    CapturedGroupStop group;
    const VnResult playables = StopEmitterPlayablesCore(*engine, handle, fadeMs, attachedLive, cause, group);
    if (playables != VN_OK) return playables;
    std::uint32_t stopBatchCount = 0;
    if (!group.Publish(*engine, cause)) engine->ledger.ForEachLive([&](VnVoiceHandle render, std::uint32_t,
                                   std::uint64_t, bool) {
        if (engine->params.EmitterHandleOf(render) != handle) {
            return;
        }
        harken::CommandRecord stop{};
        stop.opcode = harken::kOpcodeStop;
        stop.payload.stop.handle = render;
        stop.payload.stop.fadeMs = fadeMs;
        engine->ledger.MarkTerminating(render, cause);
        engine->playLedBatchScratch[stopBatchCount++] = stop;
    });
    if (stopBatchCount != 0) {
        harken::CommandRecord& first = engine->playLedBatchScratch[0];
        first.payload.stop.batch = {};
        first.payload.stop.batch.batchVersion = harken::kPlayLedBatchVersion;
        first.payload.stop.batch.batchKind =
            harken::PlayLedBatchKind::EmitterStop;
        first.payload.stop.batch.batchCommandCount = stopBatchCount;
        const bool published = engine->commands.TryPushBatch(
            engine->playLedBatchScratch.data(), stopBatchCount);
        assert(published);
    }
    if (engine->runtimeRecreateRequired) return VN_RUNTIME_RECREATE_REQUIRED;
    // Pending-start voices attached to this emitter never claimed a slot:
    // cancel them (their deferred start is abandoned and staged effects are
    // released), just as Vn_Stop cancels a pending voice.
    for (auto& rec : engine->pendingStarts) {
        const auto slot = engine->pendingStarts.IndexOf(rec);
        if (rec.active && rec.emitterHandle == handle) {
            CancelPendingStart(*engine, slot, fadeMs, cause);
        }
    }
    // Parked voices attached to this emitter hold no render slot: end them
    // directly (command-free), so a parked voice is reached by the same stop.
    for (auto& rec : engine->parkRecords) {
        const auto slot = engine->parkRecords.IndexOf(rec);
        if (rec.active && rec.stateEmitter == handle) {
            EndParkedVoice(*engine, slot, engine->ledger.PublicHandleForSlot(slot),
                           fadeMs, cause);
        }
    }
    return VN_OK;

    } catch (...) { harken::detail::RecordCurrentLogicAllocFailure(harken::detail::LogicAllocSite::EngineStorage);
        return VN_DEVICE_ERROR;
    }}

VnResult ReplaceAttenuation(VnAttenuationId id,
                               const VnAttenuationDesc* desc) {
    if (harken::detail::CanonicalSetMutationBlocked()) { return VN_IN_USE; }
    harken::Engine* engine = harken::detail::g_engine;
    if (engine == nullptr) {
        return VN_NOT_INITIALIZED;
    }
    if (engine->callbackFatalSticky) {
        return VN_NOT_INITIALIZED;
    }
    TraceStateful(engine, harken::kTraceCallReplaceAttenuation)
        .ObjectId(id)
        .AttenuationDesc(desc);
    // Logic-side curves swap in place; bound voices re-evaluate against the
    // new profile at the next Vn_Update through the spatial pass — the
    // parameter system's ordinary dirty path. No generation exists to sweep.
    return NoteHotReload(*engine, engine->spatial.ReplaceProfile(id, desc),
                         harken::kHotReloadClassAttenuation, id);
}

VnResult StopEmitter(VnEmitterHandle handle, uint32_t fadeMs) {
    const auto request = harken::detail::BeginMonitorRequest(
        harken::MonitorRequestOrigin::NativeAPI, harken::monitor::kOperationStopEmitter);
    const auto cause = harken::MakeMonitorControlCause(request, 0, 0, UINT32_MAX);
    harken::monitor::RequestObservation observation(request);
    observation.TargetHandle(harken::monitor::kTargetEmitter, handle);
    observation.Submitted();
    const auto result = harken::detail::NormalizeApiResult(StopEmitterObserved(handle, fadeMs, cause));
    harken::monitor::ObserveOperation(harken::monitor::kOperationStopEmitter, result,
        harken::monitor::kEntityNone, {}, handle, fadeMs);
    if (result == VN_OK) observation.TargetValidated();
    return observation.Returned(result);
}

} // namespace harken_api::SpatialControl
