#ifndef HARKEN_MUSIC_PARTITION_HEADER_H
#define HARKEN_MUSIC_PARTITION_HEADER_H

#include "harken/core/CurrentWorld.h"

namespace harken::music {

// V22 replaces the legacy tables in this partition. Capacity fields in the
// shared header remain legal, as do legacy tables in other partitions.
inline bool ValidMusicPartitionHeader(const ContainerWorldInstallViewV1& world,
                                      const CurrentWorldV3PrefixValues* wire = nullptr) noexcept {
    return (world.identity.capabilityMask & kWorldCapabilityMusic) &&
        !world.trackScheduleCount && !world.segmentScheduleCount &&
        !world.containerCount && !world.transitionCount &&
        (!wire || (!wire->scheduleTrackRefCount && !wire->schedulePlacementCount && !wire->scheduleMarkerCount));
}

} // namespace harken::music

#endif
