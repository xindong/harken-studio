#pragma once

#include "../Engine.h"
#include "../HarkenApiInternal.h"
#include "../PlayableRuntime.h"
#include "../playback/ChildHandoff.h"

namespace harken_api {

VnRuntimeFaultCategory RuntimeFaultForTransportReset(const harken::Engine& engine) noexcept;

} // namespace harken_api
