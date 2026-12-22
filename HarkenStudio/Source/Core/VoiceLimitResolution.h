#pragma once

#include "ProjectPlatform.h"
#include "VoiceLimit.h"

#include <QUuid>

#include <vector>

namespace harken::studio {

struct ProjectItem;

struct VoiceLimitPool {
    QUuid owner;
    VoiceLimit limit;

    bool operator==(const VoiceLimitPool&) const = default;
};

namespace VoiceLimitResolution {

// Pools that a voice passing through the item counts toward, innermost first.
// The project-wide Global Max Voice Instances applies on top and is not listed.
std::vector<VoiceLimitPool> pools(const ProjectItem& item, PlatformScope platform);

// The part of pools() contributed by the objects above the item.
std::vector<VoiceLimitPool> parentPools(const ProjectItem& item, PlatformScope platform);

}

}
