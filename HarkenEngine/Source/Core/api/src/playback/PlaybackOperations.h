#pragma once

#include "../Engine.h"
#include "../HarkenApiInternal.h"

namespace harken_api {

VnRuntimeFaultCategory RuntimeFaultForTransportReset(const harken::Engine& engine) noexcept;

} // namespace harken_api
