#pragma once

#include "ProjectPlatform.h"
#include "ProjectTypes.h"
#include "Timeline/TimelineTypes.h"
#include "TransitionSemantics.h"

#include <QString>

#include <cstdint>
#include <optional>

namespace harken::studio {

namespace LegacyPack {

std::int64_t coordinateShift(const ProjectItem& timeline, const TimelineItemResolver& resolve);
std::uint32_t loopCount(const ProjectItem& item, std::uint32_t authored);
std::optional<QString> quantizeLimitation(const ProjectItem& reference, QuantizeTiming timing,
                                          PlatformScope scope, const TimelineItemResolver& resolve);
std::optional<QString> limitation(const ProjectItem& item, PlatformScope scope,
                                  const TimelineItemResolver& resolve);

}
}
