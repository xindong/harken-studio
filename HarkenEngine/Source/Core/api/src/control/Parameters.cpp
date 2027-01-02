#include "Parameters.h"
#include "ParameterTargets.h"
#include "harken/param/EffectParamLocator.h"

#include <harken/Harken.h>
#if HARKEN_ENGINE_DEV
#include <harken/HarkenDevelopment.h>
#endif

#include "../Engine.h"
#include "../HarkenApiInternal.h"
#include "../MonitorSeam.h"
#include "DiagnosticsSupport.h"
#include "VoiceControl.h"

#include "harken/core/LogicAllocCheckpoint.h"

#include <tuple>

using namespace harken_api;
using harken::detail::TraceQuery;

namespace harken {

BusSlotRef ParameterTargetView::FindBus(VnBusId id) const noexcept {
    const auto index = engine_.buses.FindIndex(id);
    return index == kInvalidBusIndex ? BusSlotRef{} : BusSlotRef{index, engine_.buses.GenerationAt(index)};
}

VnVoiceHandle ParameterTargetView::ProbeVoice(VnVoiceHandle instance, std::uint32_t generation) const noexcept {
    const auto render = engine_.ledger.ToRender(instance);
    return static_cast<std::uint32_t>(render >> 32) == generation ? render : 0;
}

VnResult ParameterTargetView::CheckProbeAttachment(std::uint32_t scope, VnObjectId stableId,
        VnVoiceHandle instance, std::uint32_t generation, std::uint32_t& busIndex) const noexcept {
    if (scope == VN_TARGET_SCOPE_VOICE || scope == VN_TARGET_SCOPE_VOICE_EFFECT_PARAM)
        return ProbeVoice(instance, generation) ? VN_OK : VN_STALE_HANDLE;
    if (scope != VN_TARGET_SCOPE_BUS && scope != VN_TARGET_SCOPE_BUS_EFFECT_PARAM) return VN_INVALID_ARG;
    const auto bus = FindBus(stableId);
    if (!bus.Valid()) return VN_UNKNOWN_ID;
    if (bus.generation != generation) return VN_STALE_HANDLE;
    if (scope == VN_TARGET_SCOPE_BUS_EFFECT_PARAM && engine_.buses.PreviewEffectOwned(bus)) return VN_IN_USE;
    busIndex = bus.index;
    return VN_OK;
}

bool ParameterTargetView::ResolveProbe(const BindingTable::Attachment& attachment,
        const BindingTable::Definition& definition, VariableTargetLocator& target,
        std::uint32_t& revision) const noexcept {
    const auto generation = attachment.targetGeneration;
    const bool voice = attachment.scopeKind == VN_TARGET_SCOPE_VOICE ||
                       attachment.scopeKind == VN_TARGET_SCOPE_VOICE_EFFECT_PARAM;
    const auto object = voice ? ProbeVoice(attachment.instanceHandle, generation) : attachment.busIndex;
    if (voice ? object == 0 : engine_.busTargets.ActiveGeneration(attachment.busIndex) != generation) return false;

    if (attachment.scopeKind == VN_TARGET_SCOPE_BUS) {
        target = {VariableTargetScope::Bus, object, generation, definition.targetId};
        revision = engine_.busTargets.TargetRevision(attachment.busIndex, generation, definition.targetId);
    } else if (attachment.scopeKind == VN_TARGET_SCOPE_VOICE) {
        target = {VariableTargetScope::Voice, object, generation, definition.targetId};
        revision = engine_.params.TargetRevision(object, definition.targetId);
    } else {
        const auto effect = UnpackEffectParamLocator(definition.targetId);
        const auto kind = voice ? EffectParamTargetStore::Scope::Voice : EffectParamTargetStore::Scope::Bus;
        if (!engine_.effectParamTargets.ExactTargetRevision(kind, object, generation,
                effect.slot, effect.paramIndex, effect.effectType, &revision)) return false;
        target = {voice ? VariableTargetScope::VoiceEffect : VariableTargetScope::BusEffect,
                  object, generation, 0, effect.slot, effect.paramIndex, effect.effectType};
    }
    return revision != 0;
}

bool ParameterTargetView::MatchesScope(VariableScopeKey scope, const VariableTargetLocator& target) const noexcept {
    if (scope.scope == VariableScopeV1::Global) return true;
    if (target.scope != VariableTargetScope::Voice && target.scope != VariableTargetScope::VoiceEffect) return false;
    const auto emitter = engine_.params.EmitterHandleOf(target.object);
    return scope.emitterSlot == static_cast<std::uint32_t>(emitter) &&
           scope.emitterGeneration == static_cast<std::uint32_t>(emitter >> 32);
}

bool ParameterTargetView::CaptureVoiceEffect(const VariableTargetLocator& target,
        VariableNativeEffectIdentity& native) const noexcept {
    const auto slot = static_cast<std::uint32_t>(target.object);
    if (target.scope != VariableTargetScope::VoiceEffect ||
        target.objectGeneration != static_cast<std::uint32_t>(target.object >> 32) ||
        !engine_.voices.IsAlive(target.object) || slot >= engine_.voiceMirror.Size() ||
        target.effectSlot >= engine_.voiceMirror.Effects(slot).refs.size()) return false;
    const auto& ref = engine_.voiceMirror.Effects(slot).refs[target.effectSlot];
    native = {ref.type, ref.poolIndex, ref.generation};
    return true;
}

VariableTimelineReadUseRef ParameterTargetView::TimelineRead(const TimelineArmToken& arm) const noexcept {
    return engine_.voices.TimelineVariableSourceRead(arm.renderSlot, arm.renderGeneration);
}

bool ParameterTargetView::MatchesOriginalVoice(const Engine::OriginalPendingVariableLeafSource& source,
        const TimelineArmToken& arm) const noexcept {
    return source.sourceIdentity == ((static_cast<std::uint64_t>(arm.renderGeneration) << 32) | arm.renderSlot) &&
           engine_.originalSourceSubmissions.IsOriginalInstalledSourceCurrent(source.source, source.sourceIdentity) &&
           engine_.voices.IsOriginalSourceBodyCurrent(source.body);
}

} // namespace harken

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
