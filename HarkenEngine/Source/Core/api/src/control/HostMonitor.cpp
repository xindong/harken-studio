#include "HostMonitor.h"

#include <harken/Harken.h>
#if HARKEN_ENGINE_DEV
#include <harken/HarkenDevelopment.h>
#endif

#include "../Engine.h"
#include "../HarkenApiInternal.h"
#include "../MonitorSeam.h"

#if HARKEN_ENGINE_DEV
namespace harken_api::HostMonitor {

VnResult MonitorBeginHostSession(VnMonitorHostSessionV1* outSession) {
    harken::monitor::IdentityMutationScope identityMutation;
    if (outSession == nullptr || outSession->structSize != sizeof(*outSession) ||
        outSession->reserved0 != 0) return VN_INVALID_ARG;
    const auto gate = harken::monitor::GateControlEntry();
    if (gate != VN_OK) return gate;
    if (harken::detail::CanonicalSetMutationBlocked()) return VN_IN_USE;
    auto& registry = harken::detail::EngineForCurrentOperation()->monitorEmitters;
    *outSession = {};
    outSession->structSize = sizeof(*outSession);
    outSession->emitterCapacity = registry.Capacity();
    outSession->engineInstance = registry.EngineInstance();
    outSession->sdkSession = registry.BeginSession();
    return outSession->sdkSession != 0 ? VN_OK : VN_MONITOR_SEQUENCE_EXHAUSTED;
}

VnResult MonitorEndHostSession(uint64_t engineInstance, uint64_t sdkSession) {
    harken::monitor::IdentityMutationScope identityMutation;
    const auto gate = harken::monitor::GateControlEntry();
    if (gate != VN_OK) return gate;
    if (harken::detail::CanonicalSetMutationBlocked()) return VN_IN_USE;
    auto& registry = harken::detail::EngineForCurrentOperation()->monitorEmitters;
    return engineInstance == registry.EngineInstance() && registry.EndSession(engineInstance, sdkSession)
        ? VN_OK : VN_MONITOR_STALE_SESSION;
}

VnResult MonitorRegisterHost(const VnMonitorHostRegistrationV1* desc) {
    harken::monitor::IdentityMutationScope identityMutation;
    if (desc == nullptr || desc->structSize != sizeof(*desc) || desc->reserved0 != 0 ||
        desc->localSequence == 0 || desc->registrationRevision == 0 ||
        (desc->ownershipKind != VN_MONITOR_HOST_UNITY_EMITTER &&
         desc->ownershipKind != VN_MONITOR_HOST_UNITY_SPATIAL_SOURCE &&
         desc->ownershipKind != VN_MONITOR_HOST_STUDIO_DEFAULT_EMITTER)) return VN_INVALID_ARG;
    const auto gate = harken::monitor::GateControlEntry();
    if (gate != VN_OK) return gate;
    if (harken::detail::CanonicalSetMutationBlocked()) return VN_IN_USE;
    auto& engine = *harken::detail::EngineForCurrentOperation();
    auto& registry = engine.monitorEmitters;
    if (desc->engineInstance != registry.EngineInstance() || desc->sdkSession == 0 ||
        desc->sdkSession != registry.Session()) return VN_MONITOR_STALE_SESSION;
    if (!engine.emitters.IsPublicLive(desc->emitter)) return VN_STALE_HANDLE;
    return registry.Register(desc->engineInstance, desc->sdkSession, desc->emitter, desc->localSequence,
        static_cast<harken::MonitorHostOwnership>(desc->ownershipKind), desc->registrationRevision)
        ? VN_OK : VN_INVALID_ARG;
}

VnResult MonitorRegisterHostV2(const VnMonitorHostRegistrationV2* desc) {
    harken::monitor::IdentityMutationScope identityMutation;
    if (desc == nullptr || desc->structSize != sizeof(*desc) || desc->reserved0 != 0 ||
        desc->localSequence == 0 || desc->registrationRevision == 0 ||
        (desc->ownershipKind != VN_MONITOR_HOST_UNITY_EMITTER &&
         desc->ownershipKind != VN_MONITOR_HOST_UNITY_SPATIAL_SOURCE &&
         desc->ownershipKind != VN_MONITOR_HOST_STUDIO_DEFAULT_EMITTER)) return VN_INVALID_ARG;
    harken::MonitorHostDescription description{};
    if (!harken::MonitorHostDescription::Capture(*desc, description)) return VN_INVALID_ARG;
    const auto gate = harken::monitor::GateControlEntry();
    if (gate != VN_OK) return gate;
    if (harken::detail::CanonicalSetMutationBlocked()) return VN_IN_USE;
    auto& engine = *harken::detail::EngineForCurrentOperation();
    auto& registry = engine.monitorEmitters;
    if (desc->engineInstance != registry.EngineInstance() || desc->sdkSession == 0 ||
        desc->sdkSession != registry.Session()) return VN_MONITOR_STALE_SESSION;
    if (!engine.emitters.IsPublicLive(desc->emitter)) return VN_STALE_HANDLE;
    return registry.Register(desc->engineInstance, desc->sdkSession, desc->emitter, desc->localSequence,
        static_cast<harken::MonitorHostOwnership>(desc->ownershipKind), desc->registrationRevision, &description)
        ? VN_OK : VN_INVALID_ARG;
}

} // namespace harken_api::HostMonitor
#endif
