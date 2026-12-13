#pragma once

#include "../Engine.h"
#include "../HarkenApiInternal.h"
#include "../PlayableRuntime.h"
#include "../playback/ChildHandoff.h"
#include "PlaybackTypes.h"

namespace harken_api {

bool CaptureRetiringGroupTombstones(PlaybackVisit& visit,
        harken::ArmGroupToken group,
        std::uint32_t memberCount,
        harken::ArmGroupSnapshot* out) noexcept;

bool RecordQueueArrivalTombstone(PlaybackVisit& visit, harken::TimelineArmToken arm,
                       const harken::TimelineArmObservation& observation) noexcept;

bool StageFinalQueueOccurrence(PlaybackVisit& visit) noexcept;

} // namespace harken_api
