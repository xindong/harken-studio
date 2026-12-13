#include "BindingCommands.h"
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

#include "BindingDescriptors.h"
#include "DiagnosticsSupport.h"
#include "../playback/PlaybackTemplates.h"

namespace harken_api {}
using namespace harken_api;

namespace harken_api::BindingCommands {

VnResult RegisterBinding(VnBindingId bindingId, const VnBindingDesc* desc) {
    if (harken::detail::CanonicalSetMutationBlocked()) { return VN_IN_USE; }
    harken::Engine* engine = harken::detail::g_engine;
    if (engine == nullptr) {
        return VN_NOT_INITIALIZED;
    }
    if (engine->callbackFatalSticky) {
        return VN_NOT_INITIALIZED;
    }
    TraceStateful(engine, harken::kTraceCallRegisterBinding)
        .ObjectId(bindingId)
        .BindingDesc(desc);
    harken::UnpackedBindingCurve curve;
    if (!UnpackBindingDesc(desc, &curve)) {
        return VN_INVALID_ARG;
    }
    return harken::RegisterBinding(*engine, bindingId, desc->variableId,
                                  desc->targetScopeKind, desc->targetId,
                                  curve.points, curve.handles, curve.pointCount,
                                  desc->transitionMs);
}

VnResult UnregisterBinding(VnBindingId bindingId) {
    if (harken::detail::CanonicalSetMutationBlocked()) { return VN_IN_USE; }
    harken::Engine* engine = harken::detail::g_engine;
    if (engine == nullptr) {
        return VN_NOT_INITIALIZED;
    }
    if (engine->callbackFatalSticky) {
        return VN_NOT_INITIALIZED;
    }
    TraceStateful(engine, harken::kTraceCallUnregisterBinding).ObjectId(bindingId);
    return harken::UnregisterBinding(*engine, bindingId);
}

VnResult ReplaceBinding(VnBindingId bindingId, const VnBindingDesc* desc) {
    if (harken::detail::CanonicalSetMutationBlocked()) { return VN_IN_USE; }
    harken::Engine* engine = harken::detail::g_engine;
    if (engine == nullptr) {
        return VN_NOT_INITIALIZED;
    }
    if (engine->callbackFatalSticky) {
        return VN_NOT_INITIALIZED;
    }
    TraceStateful(engine, harken::kTraceCallReplaceBinding)
        .ObjectId(bindingId)
        .BindingDesc(desc);
    // A replace verb books every outcome — descriptor refusals included —
    // through the shared hot-reload bottleneck, like its six siblings.
    harken::UnpackedBindingCurve curve;
    if (!UnpackBindingDesc(desc, &curve)) {
        return NoteHotReload(*engine, VN_INVALID_ARG,
                             harken::kHotReloadClassBinding, bindingId);
    }
    return NoteHotReload(
        *engine,
        harken::ReplaceBinding(*engine, bindingId, desc->variableId,
                              desc->targetScopeKind, desc->targetId,
                              curve.points, curve.handles, curve.pointCount,
                              desc->transitionMs),
        harken::kHotReloadClassBinding, bindingId);
}

VnResult AttachBinding(VnBindingId bindingId,
                          const VnBindingAttachDesc* desc) {
    if (harken::detail::CanonicalSetMutationBlocked()) { return VN_IN_USE; }
    harken::Engine* engine = harken::detail::g_engine;
    if (engine == nullptr) {
        return VN_NOT_INITIALIZED;
    }
    if (engine->callbackFatalSticky) {
        return VN_NOT_INITIALIZED;
    }
    TraceStateful(engine, harken::kTraceCallAttachBinding)
        .ObjectId(bindingId)
        .BindingAttachDesc(desc);
    if (desc == nullptr || desc->structSize != sizeof(VnBindingAttachDesc)) {
        return VN_INVALID_ARG;
    }
    return harken::AttachBinding(*engine, bindingId, desc->scopeKind,
                                desc->objectId);
}

VnResult DetachBinding(VnBindingId bindingId,
                          const VnBindingAttachDesc* desc) {
    if (harken::detail::CanonicalSetMutationBlocked()) { return VN_IN_USE; }
    harken::Engine* engine = harken::detail::g_engine;
    if (engine == nullptr) {
        return VN_NOT_INITIALIZED;
    }
    if (engine->callbackFatalSticky) {
        return VN_NOT_INITIALIZED;
    }
    TraceStateful(engine, harken::kTraceCallDetachBinding)
        .ObjectId(bindingId)
        .BindingAttachDesc(desc);
    if (desc == nullptr || desc->structSize != sizeof(VnBindingAttachDesc)) {
        return VN_INVALID_ARG;
    }
    return harken::DetachBinding(*engine, bindingId, desc->scopeKind,
                                desc->objectId);
}

VnResult ApplyVoiceBinding(VnVoiceHandle handle, VnBindingId bindingId) {
    if (harken::detail::CanonicalSetMutationBlocked()) { return VN_IN_USE; }
    harken::Engine* engine = harken::detail::g_engine;
    if (engine == nullptr) {
        return VN_NOT_INITIALIZED;
    }
    if (engine->callbackFatalSticky) {
        return VN_NOT_INITIALIZED;
    }
    TraceStateful(engine, harken::kTraceCallApplyVoiceBinding)
        .U64(handle)
        .ObjectId(bindingId);
    return harken::ApplyVoiceBinding(*engine, handle, bindingId);
}

VnResult ClearVoiceBinding(VnVoiceHandle handle, VnBindingId bindingId) {
    if (harken::detail::CanonicalSetMutationBlocked()) { return VN_IN_USE; }
    harken::Engine* engine = harken::detail::g_engine;
    if (engine == nullptr) {
        return VN_NOT_INITIALIZED;
    }
    if (engine->callbackFatalSticky) {
        return VN_NOT_INITIALIZED;
    }
    TraceStateful(engine, harken::kTraceCallClearVoiceBinding)
        .U64(handle)
        .ObjectId(bindingId);
    return harken::ClearVoiceBinding(*engine, handle, bindingId);
}

} // namespace harken_api::BindingCommands
