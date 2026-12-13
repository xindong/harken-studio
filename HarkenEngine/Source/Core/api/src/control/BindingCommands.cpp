#include "BindingCommands.h"

#include <harken/Harken.h>
#if HARKEN_ENGINE_DEV
#include <harken/HarkenDevelopment.h>
#endif

#include "../Engine.h"
#include "../HarkenApiInternal.h"
#include "../resources/ReloadObservation.h"
#include "BindingDescriptors.h"
#include "DiagnosticsSupport.h"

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
