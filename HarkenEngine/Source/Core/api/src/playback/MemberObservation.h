#pragma once

#include "../Engine.h"
#include "../HarkenApiInternal.h"
#include "../PlayableRuntime.h"
#include "../playback/ChildHandoff.h"
#include "PlaybackTypes.h"

namespace harken_api {

RowStep ObservePlaybackMembers(PlaybackVisit& visit) noexcept;

} // namespace harken_api
