#pragma once

#include "../Engine.h"
#include "../HarkenApiInternal.h"
#include "PlaybackVisit.h"

namespace harken_api {

RowStep ReconcilePlaybackLifecycle(PlaybackVisit& visit) noexcept;

RowStep ReconcileSupersededBanks(PlaybackVisit& visit) noexcept;

RowStep SettleTerminalAndAbortedSources(PlaybackVisit& visit) noexcept;

} // namespace harken_api
