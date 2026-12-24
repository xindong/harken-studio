#pragma once

#include "ProjectPlatform.h"
#include "ProjectTypes.h"
#include "Timeline/TimelineSemantics.h"
#include "TransitionSemantics.h"

#include <QString>

#include <cstdint>
#include <optional>

namespace harken::studio {

namespace LegacyPack {

// The current Pack stores a Segment in ticks whatever its time base, any other timeline in
// nanoseconds, and starts both at the earliest content instead of at Entry.
class Coordinates
{
public:
    Coordinates(const ProjectItem& timeline, const TimelineItemResolver& resolve);

    std::int64_t position(std::int64_t stored) const;
    TimelineSpan clip(const Clip& clip) const;

private:
    SegmentTimeSpec time_;
    std::int64_t shift_ = 0;
};

std::uint32_t loopCount(const ProjectItem& item, std::uint32_t authored);
std::optional<QString> quantizeLimitation(const ProjectItem& reference, QuantizeTiming timing,
                                          PlatformScope scope, const TimelineItemResolver& resolve);
std::optional<QString> limitation(const ProjectItem& item, PlatformScope scope,
                                  const TimelineItemResolver& resolve);

}
}
