#include <harken/Harken.h>
#if HARKEN_ENGINE_DEV
#include <harken/HarkenDevelopment.h>
#endif

#include "Engine.h"
#include "schedule/TimelineWorker.h"
#include "HarkenApiInternal.h"
#include "control/DiagnosticsSupport.h"
#include "control/HostMonitor.h"
#include "control/EngineSession.h"
#include "resources/MediaControl.h"
#include "control/VoiceCommands.h"
#include "control/VoiceEffects.h"
#include "topology/BusTopology.h"
#include "topology/BusEffects.h"
#include "topology/BusProperties.h"
#include "control/VoiceProperties.h"
#include "control/SpatialControl.h"
#include "control/Parameters.h"
#include "action/ActionControl.h"
#include "container/MusicPlanService.h"
#include "control/BindingCommands.h"

// Keep optional diagnostics in the same archive member as Vn_Init so that
// linking the SDK cannot select a weak fallback before the real implementation.
extern "C" {
#if HARKEN_ENGINE_DEV
#if defined(__APPLE__)
#define HARKEN_OPTIONAL_HOST_EXPORT __attribute__((used, visibility("default")))
#else
#define HARKEN_OPTIONAL_HOST_EXPORT
#endif

HARKEN_OPTIONAL_HOST_EXPORT VnResult Vn_MonitorBeginHostSession(VnMonitorHostSessionV1* outSession) {
    return harken::detail::InvokeApi([&]() -> VnResult {
        return harken_api::HostMonitor::MonitorBeginHostSession(outSession);
    });
}

HARKEN_OPTIONAL_HOST_EXPORT VnResult Vn_MonitorEndHostSession(uint64_t engineInstance, uint64_t sdkSession) {
    return harken::detail::InvokeApi([&]() -> VnResult {
        return harken_api::HostMonitor::MonitorEndHostSession(engineInstance, sdkSession);
    });
}

HARKEN_OPTIONAL_HOST_EXPORT VnResult Vn_MonitorRegisterHost(const VnMonitorHostRegistrationV1* desc) {
    return harken::detail::InvokeApi([&]() -> VnResult {
        return harken_api::HostMonitor::MonitorRegisterHost(desc);
    });
}

HARKEN_OPTIONAL_HOST_EXPORT VnResult Vn_MonitorRegisterHostV2(const VnMonitorHostRegistrationV2* desc) {
    return harken::detail::InvokeApi([&]() -> VnResult {
        return harken_api::HostMonitor::MonitorRegisterHostV2(desc);
    });
}

#undef HARKEN_OPTIONAL_HOST_EXPORT
#endif

VnResult Vn_BeginOutputPreparation(const VnConfig* config, uint64_t* outTicket) {
    return harken_api::EngineSession::BeginOutputPreparation(config, outTicket);
}

VnResult Vn_CancelOutputPreparation(uint64_t ticket) {
    return harken_api::EngineSession::CancelOutputPreparation(ticket);
}

VnResult Vn_Init(const VnConfig* config) {
    return harken_api::EngineSession::Init(config);
}

VnResult Vn_InitWithOutputPreparation(const VnConfig* config, uint64_t ticket) {
    return harken_api::EngineSession::InitWithOutputPreparation(config, ticket);
}

VnResult Vn_Suspend(void) {
    return harken::detail::InvokeApi([&]() -> VnResult {
        return harken_api::EngineSession::Suspend();
    });
}

VnResult Vn_Resume(void) {
    return harken::detail::InvokeApi([&]() -> VnResult {
        return harken_api::EngineSession::Resume();
    });
}

VnResult Vn_SetHostOutputMute(uint32_t mute01, uint32_t fadeMs) {
    return harken_api::EngineSession::SetHostOutputMute(mute01, fadeMs);
}

VnResult Vn_QueryHostOutputFormat(VnHostOutputFormatV1* outFormat) {
    return harken_api::EngineSession::QueryHostOutputFormat(outFormat);
}

VnResult Vn_RenderHostOutput(float* interleavedOut, uint32_t frameCount,
                             uint32_t channelCount) {
    return harken_api::EngineSession::RenderHostOutput(interleavedOut, frameCount, channelCount);
}

VnResult Vn_Term(void) {
    return harken::detail::InvokeApi([&]() -> VnResult {
        return harken_api::EngineSession::Term();
    });
}

VnResult Vn_GetRuntimeFaultInfo(VnRuntimeFaultInfoV1* outInfo) {
    return harken::detail::InvokeApi([&]() -> VnResult {
        return harken_api::EngineSession::GetRuntimeFaultInfo(outInfo);
    });
}

VnResult Vn_Update(void) {
    return harken::detail::InvokeApi([&]() -> VnResult {
        return harken_api::EngineSession::Update();
    });
}

VnResult Vn_RegisterPCM(VnSoundId soundId, const VnPCMDesc* desc) {
    return harken::detail::InvokeApi([&]() -> VnResult {
        return harken_api::MediaControl::RegisterPCM(soundId, desc);
    });
}

VnResult Vn_UnregisterPCM(VnSoundId soundId) {
    return harken::detail::InvokeApi([&]() -> VnResult {
        return harken_api::MediaControl::UnregisterPCM(soundId);
    });
}

VnResult Vn_LoadCurrentWorld(const VnCurrentWorldLoadDesc* desc,
                             VnCurrentWorldLoadReport* outReport) {
    return harken::detail::InvokeApi([&]() -> VnResult {
        return harken_api::MediaControl::LoadCurrentWorld(desc, outReport);
    });
}

VnResult Vn_UnloadPack(VnPackHandle handle) {
    return harken::detail::InvokeApi([&]() -> VnResult {
        return harken_api::MediaControl::UnloadPack(handle);
    });
}

VnResult Vn_UnloadPackEx(VnPackHandle handle, std::uint32_t flags) {
    return harken::detail::InvokeApi([&]() -> VnResult {
        return harken_api::MediaControl::UnloadPackEx(handle, flags);
    });
}

VnResult Vn_ActivateCanonicalPackSetV1(
    const VnCanonicalPackSetActivationDescV1* desc,
    VnCanonicalPackSetActivationReportV1* outReport) {
    return harken::detail::InvokeApi([&]() -> VnResult {
        return harken_api::MediaControl::ActivateCanonicalPackSetV1(desc, outReport);
    });
}

VnResult Vn_UnloadCanonicalPackSetV1(
    const VnCanonicalPackSetUnloadDescV1* desc) {
    return harken::detail::InvokeApi([&]() -> VnResult {
        return harken_api::MediaControl::UnloadCanonicalPackSetV1(desc);
    });
}

VnResult Vn_ActivateCanonicalPackSetV2(
    const VnCanonicalPackSetActivationDescV2* desc,
    VnCanonicalPackSetActivationReportV1* outReport) {
    return harken::detail::InvokeApi([&]() -> VnResult {
        return harken_api::MediaControl::ActivateCanonicalPackSetV2(desc, outReport);
    });
}

VnResult Vn_CommitVoiceStart(VnVoiceHandle handle) {
    return harken::detail::InvokeApi([&]() -> VnResult {
        return harken_api::VoiceCommands::CommitVoiceStart(handle);
    });
}

VnResult Vn_SetVoiceEffectBypass(VnVoiceHandle handle, uint32_t slot,
                                 uint32_t bypass01) {
    return harken::detail::InvokeApi([&]() -> VnResult {
        return harken_api::VoiceEffects::SetVoiceEffectBypass(handle, slot, bypass01);
    });
}

VnResult Vn_ResetVoiceEffect(VnVoiceHandle handle, uint32_t effectSlot,
                             VnEffectType expectedEffectType) {
    return harken::detail::InvokeApi([&]() -> VnResult {
        return harken_api::VoiceEffects::ResetVoiceEffect(handle, effectSlot, expectedEffectType);
    });
}

VnResult Vn_SetVoiceEffect(VnVoiceHandle handle, uint32_t slot,
                           VnEffectType type, const VnEffectDesc* desc) {
    return harken::detail::InvokeApi([&]() -> VnResult {
        return harken_api::VoiceEffects::SetVoiceEffect(handle, slot, type, desc);
    });
}

VnResult Vn_ClearVoiceEffect(VnVoiceHandle handle, uint32_t slot) {
    return harken::detail::InvokeApi([&]() -> VnResult {
        return harken_api::VoiceEffects::ClearVoiceEffect(handle, slot);
    });
}

VnResult Vn_SetVoiceEffectParam(VnVoiceHandle handle, uint32_t slot,
                                uint32_t paramIndex, float value) {
    return harken::detail::InvokeApi([&]() -> VnResult {
        return harken_api::VoiceEffects::SetVoiceEffectParam(handle, slot, paramIndex, value);
    });
}

VnResult Vn_ApplyBusTopology(const VnBusTopologyDesc* topology) {
    return harken_api::BusTopology::ApplyBusTopology(topology);
}

VnResult Vn_CreateBus(VnBusId busId, VnBusId parentId) {
    return harken::detail::InvokeApi([&]() -> VnResult {
        return harken_api::BusTopology::CreateBus(busId, parentId);
    });
}

VnResult Vn_ReparentBus(VnBusId busId, VnBusId newParentId) {
    return harken::detail::InvokeApi([&]() -> VnResult {
        return harken_api::BusTopology::ReparentBus(busId, newParentId);
    });
}

VnResult Vn_DestroyBus(VnBusId busId) {
    return harken::detail::InvokeApi([&]() -> VnResult {
        return harken_api::BusTopology::DestroyBus(busId);
    });
}

VnResult Vn_ConnectBusSend(VnBusId fromBus, VnBusId toBus, float levelDb) {
    return harken::detail::InvokeApi([&]() -> VnResult {
        return harken_api::BusTopology::ConnectBusSend(fromBus, toBus, levelDb);
    });
}

VnResult Vn_DisconnectBusSend(VnBusId fromBus, VnBusId toBus) {
    return harken::detail::InvokeApi([&]() -> VnResult {
        return harken_api::BusTopology::DisconnectBusSend(fromBus, toBus);
    });
}

VnResult Vn_SetBusSendLevel(VnBusId fromBus, VnBusId toBus, float levelDb,
                            uint32_t rampMs) {
    return harken::detail::InvokeApi([&]() -> VnResult {
        return harken_api::BusTopology::SetBusSendLevel(fromBus, toBus, levelDb, rampMs);
    });
}

VnResult Vn_SetVoiceSend(VnVoiceHandle handle, uint32_t sendSlot, VnBusId toBus,
                         float levelDb) {
    return harken::detail::InvokeApi([&]() -> VnResult {
        return harken_api::BusTopology::SetVoiceSend(handle, sendSlot, toBus, levelDb);
    });
}

VnResult Vn_ClearVoiceSend(VnVoiceHandle handle, uint32_t sendSlot) {
    return harken::detail::InvokeApi([&]() -> VnResult {
        return harken_api::BusTopology::ClearVoiceSend(handle, sendSlot);
    });
}

VnResult Vn_SetVoiceSendLevel(VnVoiceHandle handle, uint32_t sendSlot,
                              float levelDb, uint32_t rampMs) {
    return harken::detail::InvokeApi([&]() -> VnResult {
        return harken_api::BusTopology::SetVoiceSendLevel(handle, sendSlot, levelDb, rampMs);
    });
}

VnResult Vn_SetBusEffect(VnBusId busId, uint32_t slot, VnEffectType type,
                         const VnEffectDesc* desc) {
    return harken::detail::InvokeApi([&]() -> VnResult {
        return harken_api::BusEffects::SetBusEffect(busId, slot, type, desc);
    });
}

VnResult Vn_ClearBusEffect(VnBusId busId, uint32_t slot) {
    return harken::detail::InvokeApi([&]() -> VnResult {
        return harken_api::BusEffects::ClearBusEffect(busId, slot);
    });
}

VnResult Vn_SetBusEffectParam(VnBusId busId, uint32_t slot, uint32_t paramIndex,
                              float value) {
    return harken::detail::InvokeApi([&]() -> VnResult {
        return harken_api::BusEffects::SetBusEffectParam(busId, slot, paramIndex, value);
    });
}

VnResult Vn_SetBusEffectBypass(VnBusId busId, uint32_t slot,
                               uint32_t bypass01) {
    return harken::detail::InvokeApi([&]() -> VnResult {
        return harken_api::BusEffects::SetBusEffectBypass(busId, slot, bypass01);
    });
}

VnResult Vn_ResetBusEffect(VnBusId busId, uint32_t effectSlot,
                           VnEffectType expectedEffectType) {
    return harken::detail::InvokeApi([&]() -> VnResult {
        return harken_api::BusEffects::ResetBusEffect(busId, effectSlot, expectedEffectType);
    });
}

VnResult Vn_SetBusEffectDynamicRoute(
    VnBusId targetBusId, uint32_t effectSlot, uint32_t routeSlot,
    const VnEffectDynamicRouteDesc* desc) {
    return harken::detail::InvokeApi([&]() -> VnResult {
        return harken_api::BusEffects::SetBusEffectDynamicRoute(targetBusId, effectSlot, routeSlot, desc);
    });
}

VnResult Vn_ClearBusEffectDynamicRoute(
    VnBusId targetBusId, uint32_t effectSlot, uint32_t routeSlot,
    VnEffectType expectedEffectType) {
    return harken::detail::InvokeApi([&]() -> VnResult {
        return harken_api::BusEffects::ClearBusEffectDynamicRoute(targetBusId, effectSlot, routeSlot, expectedEffectType);
    });
}

VnResult Vn_SetBusFaderPoint(VnBusId busId, uint32_t faderAfterSlot) {
    return harken::detail::InvokeApi([&]() -> VnResult {
        return harken_api::BusProperties::SetBusFaderPoint(busId, faderAfterSlot);
    });
}

VnResult Vn_SetBusOutputVolume(VnBusId busId, float volumeDb, uint32_t rampMs) {
    return harken::detail::InvokeApi([&]() -> VnResult {
        return harken_api::BusProperties::SetBusOutputVolume(busId, volumeDb, rampMs);
    });
}

VnResult Vn_SetBusVolume(VnBusId busId, float volumeDb, uint32_t rampMs) {
    return harken::detail::InvokeApi([&]() -> VnResult {
        return harken_api::BusProperties::SetBusVolume(busId, volumeDb, rampMs);
    });
}

VnResult Vn_SetBusFilter(VnBusId busId, uint32_t filterKind, float cutoffHz,
                         float q, uint32_t enable01, uint32_t rampMs) {
    return harken::detail::InvokeApi([&]() -> VnResult {
        return harken_api::BusProperties::SetBusFilter(busId, filterKind, cutoffHz, q, enable01, rampMs);
    });
}

VnResult Vn_SetBusOutputFilter(VnBusId busId, uint32_t filterKind,
                               float cutoffHz, float q, uint32_t enable01,
                               uint32_t rampMs) {
    return harken::detail::InvokeApi([&]() -> VnResult {
        return harken_api::BusProperties::SetBusOutputFilter(busId, filterKind, cutoffHz, q, enable01, rampMs);
    });
}

VnResult Vn_SetBusMute(VnBusId busId, uint32_t mute01, uint32_t fadeMs) {
    return harken::detail::InvokeApi([&]() -> VnResult {
        return harken_api::BusProperties::SetBusMute(busId, mute01, fadeMs);
    });
}

VnResult Vn_SetBusSolo(VnBusId busId, uint32_t solo01, uint32_t fadeMs) {
    return harken_api::BusProperties::SetBusSolo(busId, solo01, fadeMs);
}

VnResult Vn_SetVoiceOutputVolume(VnVoiceHandle handle, float volumeDb,
                                uint32_t rampMs) {
    return harken::detail::InvokeApi([&]() -> VnResult {
        return harken_api::VoiceProperties::SetVoiceOutputVolume(handle, volumeDb, rampMs);
    });
}

VnResult Vn_SetVoiceVolume(VnVoiceHandle handle, float volumeDb,
                           uint32_t rampMs) {
    return harken::detail::InvokeApi([&]() -> VnResult {
        return harken_api::VoiceProperties::SetVoiceVolume(handle, volumeDb, rampMs);
    });
}

VnResult Vn_SetVoiceFilter(VnVoiceHandle handle, uint32_t filterKind,
                           float cutoffHz, float q, uint32_t enable01,
                           uint32_t rampMs) {
    return harken::detail::InvokeApi([&]() -> VnResult {
        return harken_api::VoiceProperties::SetVoiceFilter(handle, filterKind, cutoffHz, q, enable01, rampMs);
    });
}

VnResult Vn_SetVoicePitch(VnVoiceHandle handle, float ratio) {
    return harken::detail::InvokeApi([&]() -> VnResult {
        return harken_api::VoiceProperties::SetVoicePitch(handle, ratio);
    });
}

VnResult Vn_SetVoicePosition(VnVoiceHandle handle, VnVec3 position) {
    return harken::detail::InvokeApi([&]() -> VnResult {
        return harken_api::SpatialControl::SetVoicePosition(handle, position);
    });
}

VnResult Vn_SetVoiceDistanceScale(VnVoiceHandle handle, float scale) {
    return harken::detail::InvokeApi([&]() -> VnResult {
        return harken_api::SpatialControl::SetVoiceDistanceScale(handle, scale);
    });
}

VnResult Vn_SetVoiceSpatializationMix(VnVoiceHandle handle, float mix) {
    return harken::detail::InvokeApi([&]() -> VnResult {
        return harken_api::SpatialControl::SetVoiceSpatializationMix(handle, mix);
    });
}

VnResult Vn_SetVoicePan(VnVoiceHandle handle, float pan) {
    return harken::detail::InvokeApi([&]() -> VnResult {
        return harken_api::SpatialControl::SetVoicePan(handle, pan);
    });
}

VnResult Vn_SetVoiceWidth(VnVoiceHandle handle, float width) {
    return harken::detail::InvokeApi([&]() -> VnResult {
        return harken_api::SpatialControl::SetVoiceWidth(handle, width);
    });
}

VnResult Vn_QueryVariableTicket(const VnVariableTicketQueryDescV1* desc,
                                VnVariableTicketQueryResultV1* out) {
    return harken::detail::InvokeApi([&]() -> VnResult {
        return harken_api::Parameters::QueryVariableTicket(desc, out);
    });
}

VnResult Vn_QueryVariable(const VnVariableQueryDescV1* desc,
                          VnVariableQueryResultV1* out) {
    return harken::detail::InvokeApi([&]() -> VnResult {
        return harken_api::Parameters::QueryVariable(desc, out);
    });
}

VnResult Vn_QueryAbiVersion(VnAbiVersionInfo* out) {
    return harken_api::Parameters::QueryAbiVersion(out);
}

VnResult Vn_QueryPackFormatVersion(VnPackFormatVersionInfo* out) {
    return harken_api::Parameters::QueryPackFormatVersion(out);
}

VnResult Vn_QueryVariableCatalog(VnVariableCatalogInfoV1* out) {
    return harken::detail::InvokeApi([&]() -> VnResult {
        return harken_api::Parameters::QueryVariableCatalog(out);
    });
}

VnResult Vn_SetListener(VnVec3 pos, VnVec3 forward, VnVec3 up) {
    return harken::detail::InvokeApi([&]() -> VnResult {
        return harken_api::SpatialControl::SetListener(pos, forward, up);
    });
}

VnResult Vn_SetListenerDistanceReference(VnEmitterHandle handle) {
    return harken::detail::InvokeApi([&]() -> VnResult {
        return harken_api::SpatialControl::SetListenerDistanceReference(handle);
    });
}

VnResult Vn_RegisterAttenuation(VnAttenuationId id,
                                const VnAttenuationDesc* desc) {
    return harken::detail::InvokeApi([&]() -> VnResult {
        return harken_api::SpatialControl::RegisterAttenuation(id, desc);
    });
}

VnResult Vn_BindVoiceAttenuation(VnVoiceHandle handle,
                                 VnAttenuationId attenuationId) {
    return harken::detail::InvokeApi([&]() -> VnResult {
        return harken_api::SpatialControl::BindVoiceAttenuation(handle, attenuationId);
    });
}

VnResult Vn_SetVoiceOrientation(VnVoiceHandle handle, VnVec3 forward) {
    return harken::detail::InvokeApi([&]() -> VnResult {
        return harken_api::SpatialControl::SetVoiceOrientation(handle, forward);
    });
}

VnResult Vn_CreateEmitter(VnEmitterHandle* outHandle) {
    return harken::detail::InvokeApi([&]() -> VnResult {
        return harken_api::SpatialControl::CreateEmitter(outHandle);
    });
}

VnResult Vn_CreateEmitterEx(const VnEmitterCreateDescV1* desc,
                          VnEmitterHandle* outHandle) {
    return harken::detail::InvokeApi([&]() -> VnResult {
        return harken_api::SpatialControl::CreateEmitterEx(desc, outHandle);
    });
}

VnResult Vn_DestroyEmitter(VnEmitterHandle handle) {
    return harken::detail::InvokeApi([&]() -> VnResult {
        return harken_api::SpatialControl::DestroyEmitter(handle);
    });
}

VnResult Vn_SetEmitterPosition(VnEmitterHandle handle, VnVec3 position) {
    return harken::detail::InvokeApi([&]() -> VnResult {
        return harken_api::SpatialControl::SetEmitterPosition(handle, position);
    });
}

VnResult Vn_SetEmitterDistanceScale(VnEmitterHandle handle, float scale) {
    return harken::detail::InvokeApi([&]() -> VnResult {
        return harken_api::SpatialControl::SetEmitterDistanceScale(handle, scale);
    });
}

VnResult Vn_SetEmitterOrientation(VnEmitterHandle handle, VnVec3 forward) {
    return harken::detail::InvokeApi([&]() -> VnResult {
        return harken_api::SpatialControl::SetEmitterOrientation(handle, forward);
    });
}

VnResult Vn_QueryActionFiring(VnActionFiringHandle firing,
                              VnActionFiringInfo* outInfo) {
    return harken::detail::InvokeApi([&]() -> VnResult {
        return harken_api::ActionControl::QueryActionFiring(firing, outInfo);
    });
}

VnResult Vn_SeekActionFiring(const VnActionSeekDescV1* desc,
                             VnActionSeekTicket* outTicket) {
    return harken::detail::InvokeApi([&]() -> VnResult {
        return harken_api::ActionControl::SeekActionFiring(desc, outTicket);
    });
}

VnResult Vn_QueryActionSeek(VnActionSeekTicket ticket,
                            VnActionSeekInfoV1* outInfo) {
    return harken::detail::InvokeApi([&]() -> VnResult {
        return harken_api::ActionControl::QueryActionSeek(ticket, outInfo);
    });
}

VnResult Vn_ReleaseActionSeek(VnActionSeekTicket ticket) {
    return harken::detail::InvokeApi([&]() -> VnResult {
        return harken_api::ActionControl::ReleaseActionSeek(ticket);
    });
}

VnResult Vn_ControlMusicAction(const VnMusicActionControlV1* desc,
                               VnMusicActionStatusV1* outStatus) {
    return harken::detail::InvokeApi([&]() -> VnResult {
        auto* engine = harken::detail::EngineForCurrentOperation();
        constexpr auto call = harken::kTraceCallControlMusicAction;
        if (!desc || !outStatus || desc->structSize != sizeof(*desc) ||
            outStatus->structSize != sizeof(*outStatus) || !desc->firing ||
            desc->command > VN_MUSIC_ACTION_SEEK ||
            (desc->command != VN_MUSIC_ACTION_SEEK && desc->positionFrame) ||
            desc->positionFrame > INT64_MAX) {
            if (engine) harken::detail::TraceQuery(engine, call).MarkUnreplayable();
            return VN_INVALID_ARG;
        }
        *outStatus = {};
        outStatus->structSize = sizeof(*outStatus);
        if (!engine || engine->callbackFatalSticky) return VN_NOT_INITIALIZED;
        const bool query = desc->command == VN_MUSIC_ACTION_QUERY;
        auto trace = query ? harken::detail::TraceQuery(engine, call)
                           : harken_api::TraceStateful(engine, call);
        const auto blocks = trace.JournaledBlocksOr(engine->mixer.BlocksRendered());
        trace.U32(1).U64(desc->firing).U32(desc->command).U64(desc->positionFrame);
        const auto result = [&]() -> VnResult {
            if (engine->runtimeRecreateRequired) return VN_DEVICE_ERROR;
            if (harken::detail::CanonicalSetMutationBlocked()) return VN_IN_USE;
            VnMusicActionControlV2 command{sizeof(command), desc->command, desc->firing,
                static_cast<int64_t>(desc->positionFrame)};
            VnMusicActionStatusV2 status{sizeof(status)};
            const auto rc = harken_api::ControlMusicAction(*engine, command, status, blocks, false);
            if (rc == VN_OK) {
                *outStatus = {sizeof(*outStatus), status.state, status.firing, status.transportGeneration,
                    static_cast<uint64_t>(status.positionFrame), status.effectiveMixFrame,
                    status.rootCount, status.mixRate, status.result, 0};
            }
            return rc;
        }();
        // Generation zero is never issued by PostAction. Preserve the failed
        // call for diagnostics without creating a replay identity for it.
        if (result == VN_STALE_HANDLE && !(desc->firing >> harken::kActionFiringSlotBits))
            trace.MarkUnreplayable();
        trace.U32(static_cast<std::uint32_t>(harken::detail::NormalizeApiResult(result)));
        if (result == VN_OK) {
            // Acceptance and the observed transport outcome can differ.
            trace.U64(outStatus->firing).U32(outStatus->state)
                .U32(static_cast<std::uint32_t>(outStatus->result))
                .U64(outStatus->transportGeneration).U64(outStatus->positionFrame)
                .U64(outStatus->effectiveMixFrame).U32(outStatus->rootCount)
                .U32(outStatus->mixRate);
            if (!query) harken::detail::ArmTimelineWorker();
        }
        return result;
    });
}

VnResult Vn_ControlMusicActionV2(const VnMusicActionControlV2* desc,
                                 VnMusicActionStatusV2* outStatus) {
    return harken::detail::InvokeApi([&]() -> VnResult {
        if (!desc || !outStatus || desc->structSize != sizeof(*desc) ||
            outStatus->structSize != sizeof(*outStatus) || !desc->firing ||
            desc->command > VN_MUSIC_ACTION_SEEK ||
            (desc->command != VN_MUSIC_ACTION_SEEK && desc->positionFrame)) return VN_INVALID_ARG;
        *outStatus = {};
        outStatus->structSize = sizeof(*outStatus);
        auto* engine = harken::detail::EngineForCurrentOperation();
        if (!engine || engine->callbackFatalSticky) return VN_NOT_INITIALIZED;
        if (engine->runtimeRecreateRequired) return VN_DEVICE_ERROR;
        if (harken::detail::CanonicalSetMutationBlocked()) return VN_IN_USE;
        const bool query = desc->command == VN_MUSIC_ACTION_QUERY;
        auto trace = query ? harken::detail::TraceQuery(engine, harken::kTraceCallControlMusicAction)
                           : harken_api::TraceStateful(engine, harken::kTraceCallControlMusicAction);
        trace.MarkUnreplayable();
        const auto result = harken_api::ControlMusicAction(*engine, *desc, *outStatus,
            engine->mixer.BlocksRendered(), true);
        if (result == VN_OK && !query) harken::detail::ArmTimelineWorker();
        return result;
    });
}

VnResult Vn_QueryActionStep(VnActionFiringHandle firing,
                            uint32_t authoredEventIndex,
                            VnActionStepResult* outResult) {
    return harken::detail::InvokeApi([&]() -> VnResult {
        return harken_api::ActionControl::QueryActionStep(firing, authoredEventIndex, outResult);
    });
}

VnResult Vn_ReleaseActionFiring(VnActionFiringHandle firing) {
    return harken::detail::InvokeApi([&]() -> VnResult {
        return harken_api::ActionControl::ReleaseActionFiring(firing);
    });
}

VnResult Vn_ReplacePCM(VnSoundId soundId, const VnPCMDesc* desc) {
    return harken::detail::InvokeApi([&]() -> VnResult {
        return harken_api::MediaControl::ReplacePCM(soundId, desc);
    });
}

VnResult Vn_ReplacePack(VnPackHandle handle, const VnPackDesc* desc) {
    return harken::detail::InvokeApi([&]() -> VnResult {
        return harken_api::MediaControl::ReplacePack(handle, desc);
    });
}

VnResult Vn_ReplaceAttenuation(VnAttenuationId id,
                               const VnAttenuationDesc* desc) {
    return harken::detail::InvokeApi([&]() -> VnResult {
        return harken_api::SpatialControl::ReplaceAttenuation(id, desc);
    });
}

VnResult Vn_SetBusOutputLayout(VnBusId busId, uint32_t layout) {
    return harken::detail::InvokeApi([&]() -> VnResult {
        return harken_api::BusTopology::SetBusOutputLayout(busId, layout);
    });
}

VnResult Vn_SetBusDownmixMatrix(VnBusId busId, const VnDownmixMatrixDesc* desc) {
    return harken::detail::InvokeApi([&]() -> VnResult {
        return harken_api::BusTopology::SetBusDownmixMatrix(busId, desc);
    });
}

VnResult Vn_ResetBusDownmixMatrix(VnBusId busId) {
    return harken::detail::InvokeApi([&]() -> VnResult {
        return harken_api::BusTopology::ResetBusDownmixMatrix(busId);
    });
}

VnResult Vn_RegisterBinding(VnBindingId bindingId, const VnBindingDesc* desc) {
    return harken::detail::InvokeApi([&]() -> VnResult {
        return harken_api::BindingCommands::RegisterBinding(bindingId, desc);
    });
}

VnResult Vn_UnregisterBinding(VnBindingId bindingId) {
    return harken::detail::InvokeApi([&]() -> VnResult {
        return harken_api::BindingCommands::UnregisterBinding(bindingId);
    });
}

VnResult Vn_ReplaceBinding(VnBindingId bindingId, const VnBindingDesc* desc) {
    return harken::detail::InvokeApi([&]() -> VnResult {
        return harken_api::BindingCommands::ReplaceBinding(bindingId, desc);
    });
}

VnResult Vn_AttachBinding(VnBindingId bindingId,
                          const VnBindingAttachDesc* desc) {
    return harken::detail::InvokeApi([&]() -> VnResult {
        return harken_api::BindingCommands::AttachBinding(bindingId, desc);
    });
}

VnResult Vn_DetachBinding(VnBindingId bindingId,
                          const VnBindingAttachDesc* desc) {
    return harken::detail::InvokeApi([&]() -> VnResult {
        return harken_api::BindingCommands::DetachBinding(bindingId, desc);
    });
}

VnResult Vn_ApplyVoiceBinding(VnVoiceHandle handle, VnBindingId bindingId) {
    return harken::detail::InvokeApi([&]() -> VnResult {
        return harken_api::BindingCommands::ApplyVoiceBinding(handle, bindingId);
    });
}

VnResult Vn_ClearVoiceBinding(VnVoiceHandle handle, VnBindingId bindingId) {
    return harken::detail::InvokeApi([&]() -> VnResult {
        return harken_api::BindingCommands::ClearVoiceBinding(handle, bindingId);
    });
}

VnResult Vn_SetMediaSourceResolverV1(const VnMediaSourceResolverV1* resolver) {
    return harken::detail::InvokeApi([&]() -> VnResult {
        return harken_api::MediaControl::SetMediaSourceResolverV1(resolver);
    });
}

VnResult Vn_SetMediaRoot(const char* utf8MediaDirectory) {
    return harken::detail::InvokeApi([&]() -> VnResult {
        return harken_api::MediaControl::SetMediaRoot(utf8MediaDirectory);
    });
}

VnResult Vn_LoadPack(const VnPackDesc* desc, VnPackHandle* outHandle) {
    return harken::detail::InvokeApi([&]() -> VnResult {
        return harken_api::MediaControl::LoadPack(desc, outHandle);
    });
}

VnResult Vn_Stop(VnVoiceHandle handle, uint32_t fadeMs) {
    return harken::detail::InvokeApi([&]() -> VnResult {
        return harken_api::VoiceCommands::Stop(handle, fadeMs);
    });
}

VnResult Vn_StopActionFiring(VnActionFiringHandle firing, uint32_t fadeMs) {
    return harken::detail::InvokeApi([&]() -> VnResult {
        return harken_api::ActionControl::StopActionFiring(firing, fadeMs);
    });
}

VnResult Vn_StopAll(uint32_t fadeMs) {
    return harken::detail::InvokeApi([&]() -> VnResult {
        return harken_api::ActionControl::StopAll(fadeMs);
    });
}

VnResult Vn_StopEmitter(VnEmitterHandle handle, uint32_t fadeMs) {
    return harken::detail::InvokeApi([&]() -> VnResult {
        return harken_api::SpatialControl::StopEmitter(handle, fadeMs);
    });
}

VnResult Vn_SetValue(VnVariableId variableId, float value) {
    return harken::detail::InvokeApi([&]() -> VnResult {
        return harken_api::Parameters::SetValue(variableId, value);
    });
}

VnResult Vn_SetEmitterValue(VnEmitterHandle handle, VnVariableId variableId, float value) {
    return harken::detail::InvokeApi([&]() -> VnResult {
        return harken_api::Parameters::SetEmitterValue(handle, variableId, value);
    });
}

VnResult Vn_SetValueByLabelId(VnVariableId variableId, VnObjectId labelId,
                   VnEmitterHandle emitter) {
    return harken::detail::InvokeApi([&]() -> VnResult {
        return harken_api::Parameters::SetValueByLabelId(variableId, labelId, emitter);
    });
}

VnResult Vn_SetValues(const VnVariableBatchDescV1* desc, VnVariableTicketV1* outTicket) {
    return harken::detail::InvokeApi([&]() -> VnResult {
        return harken_api::Parameters::SetValues(desc, outTicket);
    });
}

VnResult Vn_ResetValues(const VnVariableBatchDescV1* desc, VnVariableTicketV1* outTicket) {
    return harken::detail::InvokeApi([&]() -> VnResult {
        return harken_api::Parameters::ResetValues(desc, outTicket);
    });
}

VnResult Vn_SetEmitterValues(VnEmitterHandle emitter, const VnVariableBatchDescV1* desc,
                             VnVariableTicketV1* outTicket) {
    return harken::detail::InvokeApi([&]() -> VnResult {
        return harken_api::Parameters::SetEmitterValues(emitter, desc, outTicket);
    });
}

VnResult Vn_PostAction(const VnPostActionDesc* desc, VnActionFiringHandle* outFiring) {
    return harken_api::ActionControl::PostAction(desc, outFiring);
}

VnResult Vn_PostActionAtPosition(const VnPostActionDesc* desc, int64_t positionFrame,
                                  VnActionFiringHandle* outFiring) {
    return harken_api::ActionControl::PostAction(desc, outFiring, &positionFrame);
}

VnResult Vn_PostNamedResidentActionV1(const VnNamedResidentPostV1* desc, uint64_t* outFiring) {
    return harken_api::ActionControl::PostNamedResidentActionV1(desc, outFiring);
}

} // extern "C"
