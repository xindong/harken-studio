#pragma once

#include <harken/Harken.h>
#if HARKEN_ENGINE_DEV
#include <harken/HarkenDevelopment.h>

namespace harken_api::HostMonitor {
VnResult MonitorBeginHostSession(VnMonitorHostSessionV1* outSession);
VnResult MonitorEndHostSession(uint64_t engineInstance, uint64_t sdkSession);
VnResult MonitorRegisterHost(const VnMonitorHostRegistrationV1* desc);
VnResult MonitorRegisterHostV2(const VnMonitorHostRegistrationV2* desc);
} // namespace harken_api::HostMonitor
#endif
