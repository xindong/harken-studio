#pragma once

#include "TimelineTypes.h"

#include <cstdint>
#include <optional>
#include <vector>

namespace harken::studio {

struct TimelineSpan
{
    int64_t start = 0;
    int64_t end = 0;

    bool operator==(const TimelineSpan&) const = default;
};

// Spans and lengths are nanoseconds from Entry, whatever unit the timeline stores.
struct TimelineSemanticsResult
{
    TimelineValidation validation;
    TimelineSpan content;
    TimelineSpan nominal;
    int64_t pickup = 0;
    int64_t tail = 0;

    bool known() const { return validation.ok(); }
    explicit operator bool() const { return known(); }

    static TimelineSemanticsResult unknown(TimelineError error,
                                           const QString& message);
};

namespace TimelineSemantics {

TimelineSpan clipSpan(const Clip& clip, const SegmentTimeSpec& time);
int64_t exitPoint(const TimelineBounds& bounds, const std::optional<TimelineSpan>& content,
                  const SegmentTimeSpec& time);
TimelineSemanticsResult contentBounds(const ClipLedger& clips,
                                      const SegmentTimeSpec& time = {});
std::vector<TimelineSpan> overlapRegions(const std::vector<TimelineSpan>& clips);
TimelineSemanticsResult segmentNominalSpan(const ProjectItem& segment,
                                        const TimelineItemResolver& resolve);
TimelineSemanticsResult nominalSpanOf(const ProjectItem& item,
                                     const TimelineItemResolver& resolve);
QString formatConciseNumber(double value);
QString formatBeats(int64_t nanoseconds, const SegmentTimeSpec& clock);
TimelineValidation validateProjectTimelineIdentities(
    const std::vector<const ProjectItem*>& roots);

int64_t ticksPerBeat(const SegmentTimeSpec& clock);

}
}
