#include "HostMonitor.h"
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

namespace harken_api {}
using namespace harken_api;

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
