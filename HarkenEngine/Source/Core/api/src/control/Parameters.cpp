#include "Parameters.h"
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

#include "DiagnosticsSupport.h"
#include "VoiceControl.h"

namespace harken_api {}
using namespace harken_api;
using harken::detail::TraceQuery;

namespace harken_api::Parameters {

static VnResult SetValueObserved(VnVariableId variableId, float value,
    const harken::MonitorRequestContext& request) {
    try {
    if (harken::detail::CanonicalSetMutationBlocked()) { return VN_IN_USE; }
    harken::Engine* engine = harken::detail::g_engine;
    if (engine == nullptr) {
        return VN_NOT_INITIALIZED;
    }
    if (engine->callbackFatalSticky) {
        return VN_NOT_INITIALIZED;
    }
    if (engine->runtimeTransportResetActive) {
        return VN_BACKPRESSURE;
    }
    harken::VariableOperationScope variableOperation(engine);
    harken::TraceCallScribe trace =
        TraceStateful(engine, harken::kTraceCallSetValue);
    trace.ObjectId(variableId).F32(value);
    const harken::VariableCallObservation observation =
        ObserveVariableCall(*engine);
    const harken::VariableAcceptResult accepted =
        engine->variables.AcceptGlobal(
            variableId, value, observation, engine->params,
            engine->bindings, engine->busTargets);
    trace.U64(accepted.observation.world)
        .U64(accepted.observation.transport)
        .U64(accepted.observation.publicationFrontierFrame)
        .U64(accepted.observation.requestedEffectiveFrame)
        .U64(accepted.ticket.sequence)
        .U32(static_cast<std::uint32_t>(harken::detail::NormalizeApiResult(accepted.result)))
        .U32(0);
    if (accepted.result == VN_OK)
        engine->variables.BindMonitorRequest(accepted, request,
            engine->monitorEmitters.CaptureOrigin(0), engine->CurrentProjectId());
    return accepted.result;

    } catch (...) { harken::detail::RecordCurrentLogicAllocFailure(harken::detail::LogicAllocSite::EngineStorage);
        return VN_DEVICE_ERROR;
    }}

static VnResult SetValuesObserved(const VnVariableBatchDescV1* desc,
                      VnVariableTicketV1* outTicket,
                      const harken::MonitorRequestContext& request) {
    try {
    if (harken::detail::CanonicalSetMutationBlocked()) { return VN_IN_USE; }
    harken::Engine* engine = harken::detail::g_engine;
    if (engine == nullptr) {
        return VN_NOT_INITIALIZED;
    }
    if (engine->callbackFatalSticky) {
        return VN_NOT_INITIALIZED;
    }
    if (engine->runtimeTransportResetActive) {
        return VN_BACKPRESSURE;
    }
    harken::VariableOperationScope variableOperation(engine);
    harken::TraceCallScribe trace =
        TraceStateful(engine, harken::kTraceCallSetValues);
    TraceVariableBatch(trace, desc);
    if (!VariableBatchDescUsable(desc)) {
        harken::VariableAcceptResult refused{};
        refused.result = VN_INVALID_ARG;
        TraceVariableAccept(trace, refused);
        return VN_INVALID_ARG;
    }
    const harken::VariableCallObservation observation =
        ObserveVariableCall(*engine);
    const harken::VariableAcceptResult accepted =
        engine->variables.AcceptGlobalBatch(
            desc->writes, desc->writeCount, observation, engine->params,
            engine->bindings, engine->busTargets);
    TraceVariableAccept(trace, accepted);
    FillVariableTicket(accepted, outTicket);
    if (accepted.result == VN_OK)
        engine->variables.BindMonitorRequest(accepted, request,
            engine->monitorEmitters.CaptureOrigin(0), engine->CurrentProjectId());
    return accepted.result;

    } catch (...) { harken::detail::RecordCurrentLogicAllocFailure(harken::detail::LogicAllocSite::EngineStorage);
        return VN_DEVICE_ERROR;
    }}

static VnResult ResetValuesObserved(const VnVariableBatchDescV1* desc,
                        VnVariableTicketV1* outTicket,
                        const harken::MonitorRequestContext& request) {
    try {
    if (harken::detail::CanonicalSetMutationBlocked()) { return VN_IN_USE; }
    harken::Engine* engine = harken::detail::g_engine;
    if (engine == nullptr) {
        return VN_NOT_INITIALIZED;
    }
    if (engine->callbackFatalSticky) {
        return VN_NOT_INITIALIZED;
    }
    if (engine->runtimeTransportResetActive) {
        return VN_BACKPRESSURE;
    }
    harken::VariableOperationScope variableOperation(engine);
    harken::TraceCallScribe trace =
        TraceStateful(engine, harken::kTraceCallResetValues);
    TraceVariableBatch(trace, desc);
    if (!VariableBatchDescUsable(desc)) {
        harken::VariableAcceptResult refused{};
        refused.result = VN_INVALID_ARG;
        TraceVariableAccept(trace, refused);
        return VN_INVALID_ARG;
    }
    const harken::VariableCallObservation observation =
        ObserveVariableCall(*engine);
    const harken::VariableAcceptResult accepted =
        engine->variables.AcceptGlobalResetBatch(
            desc->writes, desc->writeCount, observation, engine->params,
            engine->bindings, engine->busTargets);
    TraceVariableAccept(trace, accepted);
    FillVariableTicket(accepted, outTicket);
    if (accepted.result == VN_OK)
        engine->variables.BindMonitorRequest(accepted, request,
            engine->monitorEmitters.CaptureOrigin(0), engine->CurrentProjectId());
    return accepted.result;

    } catch (...) { harken::detail::RecordCurrentLogicAllocFailure(harken::detail::LogicAllocSite::EngineStorage);
        return VN_DEVICE_ERROR;
    }}

VnResult QueryVariableTicket(const VnVariableTicketQueryDescV1* desc,
                                VnVariableTicketQueryResultV1* out) {
    harken::Engine* engine = harken::detail::g_engine;
    if (engine == nullptr) {
        return VN_NOT_INITIALIZED;
    }
    if (engine->callbackFatalSticky) {
        return VN_NOT_INITIALIZED;
    }
    harken::TraceCallScribe trace =
        TraceQuery(engine, harken::kTraceCallQueryVariableTicket);
    trace.U32(desc == nullptr ? 0u : desc->structSize)
        .U32(desc == nullptr ? 0u : desc->reserved0)
        .U64(desc == nullptr ? 0u : desc->ticket.sequence)
        .U64(desc == nullptr ? 0u : desc->ticket.worldGeneration)
        .U64(desc == nullptr ? 0u : desc->ticket.transportGeneration);
    if (desc == nullptr || out == nullptr ||
        desc->structSize != sizeof(VnVariableTicketQueryDescV1) ||
        out->structSize != sizeof(VnVariableTicketQueryResultV1) ||
        desc->reserved0 != 0) {
        trace.U32(static_cast<std::uint32_t>(VN_INVALID_ARG)).U32(0).U32(0).U32(0).U32(0);
        return VN_INVALID_ARG;
    }
    std::uint32_t status = VN_VARIABLE_TICKET_UNKNOWN;
    std::uint32_t outcome = VN_VARIABLE_OUTCOME_PENDING;
    engine->variables.QueryVariableTicket(desc->ticket, &status, &outcome);
    out->status = status;
    out->outcome =
        status == VN_VARIABLE_TICKET_FOUND ? outcome : 0u;
    out->reserved0 = 0;
    trace.U32(static_cast<std::uint32_t>(VN_OK))
        .U32(out->structSize)
        .U32(out->status)
        .U32(out->outcome)
        .U32(out->reserved0);
    return VN_OK;
}

VnResult QueryVariable(const VnVariableQueryDescV1* desc,
                          VnVariableQueryResultV1* out) {
    harken::Engine* engine = harken::detail::g_engine;
    if (engine == nullptr) {
        return VN_NOT_INITIALIZED;
    }
    if (engine->callbackFatalSticky) {
        return VN_NOT_INITIALIZED;
    }
    harken::TraceCallScribe trace =
        TraceQuery(engine, harken::kTraceCallQueryVariable);
    trace.U32(desc == nullptr ? 0u : desc->structSize)
        .U32(desc == nullptr ? 0u : desc->flags)
        .ObjectId(desc == nullptr ? VnObjectId{} : desc->variableId)
        .U64(desc == nullptr ? 0u :
             engine->trace != nullptr && harken::tracing::Active(engine->trace.get())
                 ? harken::tracing::RecordedEmitterHandle(engine->trace.get(), desc->emitter)
                 : desc->emitter)
        .U64(desc == nullptr ? 0u : desc->reserved0);
    if (desc == nullptr || out == nullptr ||
        desc->structSize != sizeof(VnVariableQueryDescV1) ||
        out->structSize != sizeof(VnVariableQueryResultV1) ||
        desc->flags != 0 || desc->reserved0 != 0) {
        trace.U32(static_cast<std::uint32_t>(VN_INVALID_ARG))
            .U32(0)
            .U32(0)
            .U32(0)
            .U32(0)
            .F32(0)
            .F32(0)
            .F32(0)
            .F32(0)
            .U32(0)
            .U32(0)
            .U64(0);
        return VN_INVALID_ARG;
    }
    VnResult result;
    if (desc->emitter != 0 && !engine->emitters.IsPublicLive(desc->emitter)) {
        *out = {};
        out->structSize = sizeof(VnVariableQueryResultV1);
        result = VN_STALE_HANDLE;
    } else {
        result = engine->variables.QueryVariable(
            desc->variableId, desc->emitter, engine->emitters, out);
    }
    trace.U32(static_cast<std::uint32_t>(harken::detail::NormalizeApiResult(result)))
        .U32(out->structSize)
        .U32(out->kind)
        .U32(out->scope)
        .U32(out->writers)
        .F32(out->rangeMin)
        .F32(out->rangeMax)
        .F32(out->defaultValue)
        .F32(out->currentValue)
        .U32(out->hasEmitterOverride)
        .U32(out->pendingCount)
        .U64(out->executionFingerprint);
    return result;
}

VnResult QueryAbiVersion(VnAbiVersionInfo* out) {
    if (out == nullptr || out->structSize != sizeof(VnAbiVersionInfo)) {
        return VN_INVALID_ARG;
    }
    out->major = VN_ABI_VERSION_MAJOR;
    out->minor = VN_ABI_VERSION_MINOR;
    return VN_OK;
}

VnResult QueryPackFormatVersion(VnPackFormatVersionInfo* out) {
    if (out == nullptr || out->structSize != sizeof(VnPackFormatVersionInfo)) {
        return VN_INVALID_ARG;
    }
    out->oldestReadable = HK_PACK_FORMAT_VERSION;
    out->newestReadable = HK_PACK_FORMAT_VERSION;
    return VN_OK;
}

VnResult QueryVariableCatalog(VnVariableCatalogInfoV1* out) {
    harken::Engine* engine = harken::detail::g_engine;
    if (engine == nullptr) {
        return VN_NOT_INITIALIZED;
    }
    if (engine->callbackFatalSticky) {
        return VN_NOT_INITIALIZED;
    }
    if (out == nullptr || out->structSize != sizeof(VnVariableCatalogInfoV1) ||
        out->reserved0 != 0) {
        return VN_INVALID_ARG;
    }
    out->executionCatalogFingerprint =
        engine->variables.ExecutionCatalogFingerprint();
    out->sdkCatalogFingerprint = engine->variables.ApiCatalogFingerprint();
    return VN_OK;
}

static VnResult SetEmitterValueObserved(VnEmitterHandle handle, VnVariableId variableId,
                            float value, const harken::MonitorRequestContext& request) {
    try {
    if (harken::detail::CanonicalSetMutationBlocked()) { return VN_IN_USE; }
    harken::Engine* engine = harken::detail::g_engine;
    if (engine == nullptr) {
        return VN_NOT_INITIALIZED;
    }
    if (engine->callbackFatalSticky) {
        return VN_NOT_INITIALIZED;
    }
    if (engine->runtimeTransportResetActive) {
        return VN_BACKPRESSURE;
    }
    harken::VariableOperationScope variableOperation(engine);
    harken::TraceCallScribe trace =
        TraceStateful(engine, harken::kTraceCallSetEmitterValue);
    trace.U64(engine->trace != nullptr && harken::tracing::Active(engine->trace.get())
                  ? harken::tracing::RecordedEmitterHandle(engine->trace.get(), handle)
                  : handle)
        .ObjectId(variableId)
        .F32(value)
        .U32(0);
    const harken::VariableCallObservation observation =
        ObserveVariableCall(*engine);
    const harken::VariableAcceptResult accepted = [&]() {
        if (!engine->emitters.IsPublicLive(handle)) {
            harken::VariableAcceptResult refused{};
            refused.result = VN_STALE_HANDLE;
            return refused;
        }
        return engine->variables.AcceptEmitter(handle, variableId, value, observation,
                                                engine->emitters, engine->params);
    }();
    trace.U64(accepted.observation.world)
        .U64(accepted.observation.transport)
        .U64(accepted.observation.publicationFrontierFrame)
        .U64(accepted.observation.requestedEffectiveFrame)
        .U64(accepted.ticket.sequence)
        .U32(static_cast<std::uint32_t>(harken::detail::NormalizeApiResult(accepted.result)))
        .U32(0);
    if (accepted.result == VN_OK)
        engine->variables.BindMonitorRequest(accepted, request,
            engine->monitorEmitters.CaptureOrigin(handle), engine->CurrentProjectId());
    return accepted.result;

    } catch (...) { harken::detail::RecordCurrentLogicAllocFailure(harken::detail::LogicAllocSite::EngineStorage);
        return VN_DEVICE_ERROR;
    }}

static VnResult SetEmitterValuesObserved(VnEmitterHandle emitter,
                             const VnVariableBatchDescV1* desc,
                             VnVariableTicketV1* outTicket,
                             const harken::MonitorRequestContext& request) {
    try {
    if (harken::detail::CanonicalSetMutationBlocked()) { return VN_IN_USE; }
    harken::Engine* engine = harken::detail::g_engine;
    if (engine == nullptr) {
        return VN_NOT_INITIALIZED;
    }
    if (engine->callbackFatalSticky) {
        return VN_NOT_INITIALIZED;
    }
    if (engine->runtimeTransportResetActive) {
        return VN_BACKPRESSURE;
    }
    harken::VariableOperationScope variableOperation(engine);
    harken::TraceCallScribe trace =
        TraceStateful(engine, harken::kTraceCallSetEmitterValues);
    trace.U64(engine->trace != nullptr && harken::tracing::Active(engine->trace.get())
                  ? harken::tracing::RecordedEmitterHandle(engine->trace.get(), emitter)
                  : emitter);
    TraceVariableBatch(trace, desc);
    if (!VariableBatchDescUsable(desc)) {
        harken::VariableAcceptResult refused{};
        refused.result = VN_INVALID_ARG;
        TraceVariableAccept(trace, refused);
        return VN_INVALID_ARG;
    }
    const harken::VariableCallObservation observation =
        ObserveVariableCall(*engine);
    const harken::VariableAcceptResult accepted = [&]() {
        if (!engine->emitters.IsPublicLive(emitter)) {
            harken::VariableAcceptResult refused{};
            refused.result = VN_STALE_HANDLE;
            return refused;
        }
        return engine->variables.AcceptEmitterBatch(
            emitter, desc->writes, desc->writeCount, observation,
            engine->emitters, engine->params);
    }();
    TraceVariableAccept(trace, accepted);
    FillVariableTicket(accepted, outTicket);
    if (accepted.result == VN_OK)
        engine->variables.BindMonitorRequest(accepted, request,
            engine->monitorEmitters.CaptureOrigin(emitter), engine->CurrentProjectId());
    return accepted.result;

    } catch (...) { harken::detail::RecordCurrentLogicAllocFailure(harken::detail::LogicAllocSite::EngineStorage);
        return VN_DEVICE_ERROR;
    }}

VnResult SetValue(VnVariableId variableId, float value) {
    const auto request = harken::detail::BeginMonitorRequest(
        harken::MonitorRequestOrigin::NativeAPI, harken::monitor::kOperationSetValue);
    const auto result = harken::detail::NormalizeApiResult(SetValueObserved(variableId, value, request));
    ObserveRejectedVariableWrite(request, variableId, value, 0, result);
    harken::monitor::ObserveOperation(harken::monitor::kOperationSetValue, result,
        harken::monitor::kEntityNone, variableId, 0, 0, 0, value);
    return result;
}

VnResult SetEmitterValue(VnEmitterHandle handle, VnVariableId variableId, float value) {
    const auto request = harken::detail::BeginMonitorRequest(
        harken::MonitorRequestOrigin::NativeAPI, harken::monitor::kOperationSetEmitterValue);
    const auto result = harken::detail::NormalizeApiResult(SetEmitterValueObserved(handle, variableId, value, request));
    ObserveRejectedVariableWrite(request, variableId, value, handle, result);
    harken::monitor::ObserveOperation(harken::monitor::kOperationSetEmitterValue, result,
        harken::monitor::kEntityNone, variableId, handle, 0, 0, value);
    return result;
}

VnResult SetValueByLabelId(VnVariableId variableId, VnObjectId labelId,
                   VnEmitterHandle emitter) {
    if (harken::detail::CanonicalSetMutationBlocked()) return RejectVariableRequest(variableId, 0.0f, emitter, VN_IN_USE);
    const auto* engine = harken::detail::g_engine;
    if (engine == nullptr || engine->callbackFatalSticky) return RejectVariableRequest(variableId, 0.0f, emitter, VN_NOT_INITIALIZED);
    if (engine->runtimeTransportResetActive) return RejectVariableRequest(variableId, 0.0f, emitter, VN_BACKPRESSURE);
    float value = 0.0f;
    const auto result = engine->variables.ResolveLabel(variableId, labelId, &value);
    if (result != VN_OK) return RejectVariableRequest(variableId, 0.0f, emitter, result);
    return emitter == 0 ? Vn_SetValue(variableId, value)
                        : Vn_SetEmitterValue(emitter, variableId, value);
}

VnResult SetValues(const VnVariableBatchDescV1* desc, VnVariableTicketV1* outTicket) {
    const auto request = harken::detail::BeginMonitorRequest(
        harken::MonitorRequestOrigin::NativeAPI, harken::monitor::kOperationSetValues);
    const auto result = harken::detail::NormalizeApiResult(SetValuesObserved(desc, outTicket, request));
    ObserveRejectedVariableBatch(request, desc, 0, result);
    if (harken::monitor::EventCatalogEnabled()) {
        const auto count = VariableBatchDescUsable(desc) ? desc->writeCount : 0;
        if (count > 0 && count <= VN_VARIABLE_BATCH_WRITE_CAPACITY && desc->writes) {
            for (std::uint32_t i = 0; i < count; ++i) {
                const auto& write = desc->writes[i];
                harken::monitor::ObserveOperation(harken::monitor::kOperationSetValues, result,
                    harken::monitor::kEntityNone, write.variableId, 0, i, count, write.value);
            }
        } else {
            harken::monitor::ObserveOperation(harken::monitor::kOperationSetValues, result,
                harken::monitor::kEntityNone, {}, 0, 0, count);
        }
    }
    return result;
}

VnResult ResetValues(const VnVariableBatchDescV1* desc, VnVariableTicketV1* outTicket) {
    const auto request = harken::detail::BeginMonitorRequest(
        harken::MonitorRequestOrigin::NativeAPI, harken::monitor::kOperationResetValues);
    const auto result = harken::detail::NormalizeApiResult(ResetValuesObserved(desc, outTicket, request));
    ObserveRejectedVariableBatch(request, desc, 0, result);
    return result;
}

VnResult SetEmitterValues(VnEmitterHandle emitter, const VnVariableBatchDescV1* desc,
                             VnVariableTicketV1* outTicket) {
    const auto request = harken::detail::BeginMonitorRequest(
        harken::MonitorRequestOrigin::NativeAPI, harken::monitor::kOperationSetEmitterValues);
    const auto result = harken::detail::NormalizeApiResult(SetEmitterValuesObserved(emitter, desc, outTicket, request));
    ObserveRejectedVariableBatch(request, desc, emitter, result);
    if (harken::monitor::EventCatalogEnabled()) {
        const auto count = VariableBatchDescUsable(desc) ? desc->writeCount : 0;
        if (count > 0 && count <= VN_VARIABLE_BATCH_WRITE_CAPACITY && desc->writes) {
            for (std::uint32_t i = 0; i < count; ++i) {
                const auto& write = desc->writes[i];
                harken::monitor::ObserveOperation(harken::monitor::kOperationSetEmitterValues, result,
                    harken::monitor::kEntityNone, write.variableId, emitter, i, count, write.value);
            }
        } else {
            harken::monitor::ObserveOperation(harken::monitor::kOperationSetEmitterValues, result,
                harken::monitor::kEntityNone, {}, emitter, 0, count);
        }
    }
    return result;
}

} // namespace harken_api::Parameters
