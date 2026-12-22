#pragma once

#include "TimelineTypes.h"

#include <cstdint>
#include <vector>

namespace harken::studio {

struct TimelineSpan
{
    int64_t start = 0;
    int64_t end = 0;

    bool operator==(const TimelineSpan&) const = default;
};

struct TimelineSemanticsResult
{
    TimelineValidation validation;
    SegmentTimeSpec time;
    TimelineSpan content;
    TimelineSpan nominal;
    int64_t pickup = 0;
    int64_t tail = 0;

    bool known() const { return validation.ok(); }
    explicit operator bool() const { return known(); }

    static TimelineSemanticsResult unknown(TimelineError error,
                                           const QString& message);
};

using TimelineNaturalDurationResolver =
    std::function<std::optional<int64_t>(const ProjectItem&)>;

namespace TimelineSemantics {

TimelineSemanticsResult contentBounds(const ClipLedger& clips,
                                      const SegmentTimeSpec& time = {});
std::vector<TimelineSpan> overlapRegions(const ClipLedger& clips);
TimelineSemanticsResult trackNominalSpan(const ProjectItem& track,
                                        const TimelineItemResolver& resolve,
                                        const SegmentTimeSpec& time = {});
TimelineSemanticsResult segmentNominalSpan(const ProjectItem& segment,
                                        const TimelineItemResolver& resolve);
TimelineSemanticsResult nominalSpanOf(const ProjectItem& item,
                                     const TimelineItemResolver& resolve,
                                     const TimelineNaturalDurationResolver& naturalDuration = {});
QString formatConciseNumber(double value);
QString formatReadableCoordinate(int64_t coordinate, const SegmentTimeSpec& time);
QString formatNominalSummary(const TimelineSemanticsResult& semantics);
TimelineValidation validateProjectTimelineIdentities(
    const std::vector<const ProjectItem*>& roots);

int64_t coordinateUnitFor(const SegmentTimeSpec& spec);
int64_t snapGridFor(const SegmentTimeSpec& spec);

}
}
