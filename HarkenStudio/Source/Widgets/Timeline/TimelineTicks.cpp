#include "TimelineTicks.h"

#include "Core/AuthoringPolicy.h"
#include "Core/Timeline/TimelineCoordinates.h"
#include "Core/Timeline/TimelineSemantics.h"
#include "Widgets/Common/TimeAxis.h"

#include <QFontMetrics>

#include <algorithm>
#include <cmath>
#include <limits>

namespace harken::studio {
namespace {

int64_t saturatingMul(int64_t left, int64_t right)
{
    if (left == 0 || right == 0)
        return 0;
    if (left > 0 && right > 0
        && left > std::numeric_limits<int64_t>::max() / right)
        return std::numeric_limits<int64_t>::max();
    if (left < 0 && right < 0
        && left < std::numeric_limits<int64_t>::max() / right)
        return std::numeric_limits<int64_t>::max();
    if (left > 0 && right < 0
        && right < std::numeric_limits<int64_t>::min() / left)
        return std::numeric_limits<int64_t>::min();
    if (left < 0 && right > 0
        && left < std::numeric_limits<int64_t>::min() / right)
        return std::numeric_limits<int64_t>::min();
    return left * right;
}

int64_t floorDiv(int64_t value, int64_t divisor)
{
    int64_t quotient = value / divisor;
    const int64_t remainder = value % divisor;
    if (remainder != 0 && ((remainder < 0) != (divisor < 0)))
        --quotient;
    return quotient;
}

int64_t coordinateAt(double pixel, int64_t origin, double zoom, int64_t unit, int pixelOrigin)
{
    return NanosecondPosition{origin}.shifted((pixel - pixelOrigin) * double(unit) / zoom).rounded();
}

TimelineTickSet buildMusicalTicks(const SegmentTimeSpec& spec,
                                  int64_t origin, int viewOffset, double zoom,
                                  int width, int64_t unit,
                                  const ThemeMetrics::Timeline& metrics, int pixelOrigin)
{
    constexpr int64_t minimumStep = TimelineCoordinates::kPpq / 4;
    const int64_t bar = saturatingMul(unit, spec.numerator);
    const double pixelsPerTick = zoom / double(unit);
    int64_t labelStep = unit >= minimumStep && double(unit) * pixelsPerTick >= metrics.minLabelSpacing
        ? unit : bar;
    while ((labelStep < minimumStep || double(labelStep) * pixelsPerTick < metrics.minLabelSpacing)
        && labelStep <= std::numeric_limits<int64_t>::max() / 2)
        labelStep *= 2;
    int64_t minorStep = bar;
    if (unit >= minimumStep && double(unit) * pixelsPerTick >= metrics.minTickSpacing) {
        minorStep = unit;
        while (minorStep / 2 >= minimumStep && minorStep % 2 == 0
            && double(minorStep / 2) * pixelsPerTick >= metrics.minTickSpacing)
            minorStep /= 2;
    } else {
        while ((minorStep < minimumStep || double(minorStep) * pixelsPerTick < metrics.minTickSpacing)
            && minorStep <= std::numeric_limits<int64_t>::max() / 2)
            minorStep *= 2;
    }
    TimelineTickSet set;
    set.majorStep = labelStep;
    set.minorStep = minorStep;
    const int64_t visibleStart = coordinateAt(viewOffset, origin, zoom, unit, pixelOrigin);
    const int64_t visibleEnd = coordinateAt(double(viewOffset) + width, origin, zoom, unit, pixelOrigin);
    int64_t coordinate = visibleStart - visibleStart % minorStep;
    if (coordinate > visibleStart && coordinate >= std::numeric_limits<int64_t>::min() + minorStep)
        coordinate -= minorStep;
    for (; coordinate <= visibleEnd;) {
        TimelineTick tick;
        tick.coordinate = coordinate;
        tick.major = coordinate % bar == 0;
        tick.beat = coordinate % unit == 0;
        tick.labeled = coordinate % labelStep == 0;
        if (tick.labeled)
            tick.label = formatTimelineBeat(coordinate, spec);
        set.ticks.append(tick);
        if (coordinate > std::numeric_limits<int64_t>::max() - minorStep) break;
        coordinate += minorStep;
    }
    return set;
}

int pixelAt(const NanosecondPosition& start, double span, int width, int64_t coordinate)
{
    return int(std::lround(start.distanceTo(coordinate) / span * std::max(1, width - 1)));
}

double nanosecondsPerTick(const SegmentTimeSpec& clock)
{
    return double(clock.microsecondsPerQuarter) * 1000.0 / TimelineCoordinates::kPpq;
}

TimelineAxis buildSecondsAxis(const SegmentTimeSpec& spec, const NanosecondPosition& start,
                              double span, int width, const QFontMetrics& font)
{
    const int64_t finest = spec.base == TimeBase::Musical ? int64_t(std::ceil(nanosecondsPerTick(spec))) : 1;
    TimelineAxis axis{buildNanosecondTimeAxisTicks(start, span, width, font, finest,
        TimeAxisLabelFormat::MinutesSecondsMilliseconds)};
    axis.grid = std::max<int64_t>(1, TimelineCoordinates::fromSeconds(axis.ticks.minorStep, {}).value);
    return axis;
}

TimelineAxis buildMeasuresAxis(const SegmentTimeSpec& spec, const NanosecondPosition& start,
                               double span, int width, const QFontMetrics& font,
                               ThemeMetrics::Timeline metrics)
{
    if (!spec.hasClock()) return {};
    const auto nearest = TimelineCoordinates::nanosecondsToTicks(start.nanoseconds, spec);
    if (!nearest) return {};
    const int64_t origin = nearest.value - (TimelineCoordinates::ticksToNanoseconds(nearest.value, spec).value
        > start.nanoseconds ? 1 : 0);
    const double pixelsPerTick = std::max(1, width - 1) * nanosecondsPerTick(spec) / span;
    const double pixelsPerUnit = pixelsPerTick * double(TimelineSemantics::ticksPerBeat(spec));
    const int extent = width + int(std::ceil(pixelsPerTick));
    metrics.minTickSpacing *= 2;
    auto set = buildTimelineTicks(spec, origin, 0, pixelsPerUnit, extent, metrics);
    const int labelGap = font.horizontalAdvance(QStringLiteral("  "));
    int labelSpacing = metrics.minLabelSpacing;
    for (const auto& tick : set.ticks)
        labelSpacing = std::max(labelSpacing, font.horizontalAdvance(tick.label) + labelGap);
    if (labelSpacing != metrics.minLabelSpacing) {
        metrics.minLabelSpacing = labelSpacing;
        set = buildTimelineTicks(spec, origin, 0, pixelsPerUnit, extent, metrics);
    }
    TimelineAxis axis;
    axis.ticks.majorStep = double(set.majorStep) / TimelineCoordinates::kPpq;
    axis.ticks.minorStep = double(set.minorStep) / TimelineCoordinates::kPpq;
    axis.grid = std::max<int64_t>(1, set.minorStep);
    for (const auto& tick : set.ticks) {
        const auto time = TimelineCoordinates::ticksToNanoseconds(tick.coordinate, spec);
        const int pixel = time ? pixelAt(start, span, width, time.value) : -1;
        if (pixel >= 0 && pixel < width)
            axis.ticks.ticks.append({double(tick.coordinate) / TimelineCoordinates::kPpq,
                pixel, tick.major, tick.label, tick.beat, time.value});
    }
    return axis;
}

}

QString formatTimelineBar(int64_t ticks, const SegmentTimeSpec& spec)
{
    const int64_t bar = saturatingMul(TimelineSemantics::ticksPerBeat(spec), spec.numerator);
    const int64_t index = floorDiv(ticks, bar);
    return index >= 0 ? QString::number(qulonglong(index) + 1) : QString::number(index);
}

QString formatTimelineBeat(int64_t ticks, const SegmentTimeSpec& spec)
{
    const int64_t unit = TimelineSemantics::ticksPerBeat(spec);
    const int beats = spec.numerator;
    const int64_t position = floorDiv(ticks, unit) % beats;
    const int64_t beat = position < 0 ? position + beats : position;
    const QString bar = formatTimelineBar(ticks, spec);
    return beat == 0 ? bar : QStringLiteral("%1.%2").arg(bar).arg(beat + 1);
}

TimelineTickSet buildTimelineTicks(const SegmentTimeSpec& spec,
                                   int64_t viewOrigin,
                                   int viewOffset,
                                   double pixelsPerUnit,
                                   int width,
                                   const ThemeMetrics::Timeline& metrics,
                                   int pixelOrigin)
{
    if (!spec.hasClock() || !TimelineCoordinates::validate(spec))
        return {};
    if (!std::isfinite(pixelsPerUnit) || pixelsPerUnit <= 0.0)
        return {};
    return buildMusicalTicks(spec, viewOrigin, viewOffset, pixelsPerUnit, std::max(1, width),
        std::max<int64_t>(1, TimelineSemantics::ticksPerBeat(spec)), metrics, pixelOrigin);
}

TimelineAxes buildTimelineAxes(const SegmentTimeSpec& spec, const NanosecondPosition& start,
                               double span, int width, const QFontMetrics& font,
                               const ThemeMetrics::Timeline& metrics)
{
    return {buildSecondsAxis(spec, start, span, width, font),
            buildMeasuresAxis(spec, start, span, width, font, metrics)};
}

}
