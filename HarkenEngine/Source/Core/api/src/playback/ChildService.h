#pragma once

#include "../Engine.h"
#include "../HarkenApiInternal.h"
#include "PlaybackVisit.h"

namespace harken_api {

RowStep ServiceActiveFrontier(PlaybackVisit& visit) noexcept;

} // namespace harken_api
