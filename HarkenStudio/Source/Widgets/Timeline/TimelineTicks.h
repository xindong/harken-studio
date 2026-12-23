#pragma once

#include "Core/ThemeSnapshot.h"
#include "Core/Timeline/TimelineTypes.h"
#include "Widgets/Common/TimeAxis.h"

#include <QString>
#include <QVector>

#include <cstdint>

class QFontMetrics;

namespace harken::studio {

struct TimelineTick
{
    int64_t coordinate = 0;
    int pixel = 0;
    bool major = false;
    bool labeled = false;
    QString label;
    bool beat = false;
};

struct TimelineTickSet
{
    QVector<TimelineTick> ticks;
    int64_t majorStep = 0;
    int64_t minorStep = 0;
};

struct TimelineAxis
{
    TimeAxisTicks ticks;
    int64_t grid = 1;
};

struct TimelineAxes
{
    TimelineAxis seconds;
    TimelineAxis measures;
};

int64_t timelineCoordinateUnit(const SegmentTimeSpec& spec);
int64_t timelineSnapGrid(const SegmentTimeSpec& spec);
QString formatTimelineBar(int64_t coordinate, const SegmentTimeSpec& spec);
QString formatTimelineBeat(int64_t coordinate, const SegmentTimeSpec& spec);

TimelineTickSet buildTimelineTicks(const SegmentTimeSpec& spec,
                                   int64_t viewOrigin,
                                   int viewOffset,
                                   double pixelsPerUnit,
                                   int width,
                                   const ThemeMetrics::Timeline& metrics,
                                   int pixelOrigin = 0);

TimelineAxes buildTimelineAxes(const SegmentTimeSpec& spec, const NanosecondPosition& start,
                               double span, int width, const QFontMetrics& font,
                               const ThemeMetrics::Timeline& metrics);

}
