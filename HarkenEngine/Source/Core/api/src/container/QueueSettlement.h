#pragma once

#include "../Engine.h"
#include "../HarkenApiInternal.h"
#include "../playback/PlaybackVisit.h"

namespace harken_api {

RowStep ReconcileQueueArrival(PlaybackVisit& visit) noexcept;

RowStep ServiceQueueContinuation(PlaybackVisit& visit) noexcept;

RowStep PromoteCommittedQueueDecision(PlaybackVisit& visit) noexcept;

} // namespace harken_api
