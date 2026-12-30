#pragma once

#include "Core/FontManager.h"
#include "Core/ThemeSnapshot.h"

#include <QRect>
#include <QString>
#include <QVector>

#include <cstdint>

class QFontMetrics;
class QPainter;

namespace harken::studio {

struct NanosecondPosition
{
    int64_t nanoseconds = 0;
    double fraction = 0.0;

    NanosecondPosition shifted(double offset) const;
    double distanceTo(int64_t coordinate) const;
    int64_t rounded() const;
};

struct TimeAxisTick
{
    double value = 0.0;
    int pixel = 0;
    bool major = false;
    QString label;
    bool beat = false;
    int64_t coordinate = 0;
};

struct TimeAxisTicks
{
    double majorStep = 0.0;
    double minorStep = 0.0;
    QVector<TimeAxisTick> ticks;
};

enum class TimeAxisLabelFormat { Seconds, MinutesSecondsMilliseconds };
enum class TimeAxisLabelAlignment { Center, AfterTick };
enum class TimeAxisTickEdge { Bottom, Top };

struct TimeAxisMarker
{
    int x = 0;
    int top = 0;
    int bottom = 0;
    QRect handle;
    bool start = true;
    bool emphasized = false;
    bool hovered = false;
    bool outlined = false;
};

TimeAxisTicks buildTimeAxisTicks(double start, double span, int width,
    double minimumStep, int maximumDecimals, const QFontMetrics& metrics);
TimeAxisTicks buildNanosecondTimeAxisTicks(NanosecondPosition start, double span,
    int width, const QFontMetrics& metrics, int64_t minimumStep = 1,
    TimeAxisLabelFormat format = TimeAxisLabelFormat::Seconds);
QString formatTimeNanoseconds(int64_t nanoseconds, int minimumDecimals = 0, int maximumDecimals = 9);
QString formatTimeMinutesSecondsMilliseconds(int64_t nanoseconds,
    int minimumDecimals = 3, int maximumDecimals = 3);
QColor timeAxisTickColor(const QColor& tick, bool major, bool beat = false);
void drawTimeAxisRuler(QPainter& painter, const QColor& gridColor, const QColor& textColor,
    const ThemeMetrics::TimeAxis& geometry,
    const QRect& bounds, int tickBottom, const TimeAxisTicks& ticks, FontRole role = FontRole::Caption,
    TimeAxisLabelAlignment alignment = TimeAxisLabelAlignment::Center,
    TimeAxisTickEdge edge = TimeAxisTickEdge::Bottom);
void drawTimeAxisGrid(QPainter& painter, const QColor& majorColor,
    const QRect& bounds, const TimeAxisTicks& ticks, const QColor& minorColor = {},
    const QColor& beatColor = {});
void drawTimeAxisMarker(QPainter& painter, const QColor& color, const QColor& grooveColor,
    const QColor& hoverOverlay, const TimeAxisMarker& marker);
QRect timeAxisHandleRect(int x, int top, bool start, const ThemeMetrics::TimeAxis& geometry);
QRectF fadeHandleRect(double x, double edge, Qt::Corner corner, const ThemeMetrics::TimeAxis& geometry);
void drawFadeHandle(QPainter& painter, const QColor& color, const QRectF& bounds, Qt::Corner corner,
    const QColor& hoverOverlay = {});

}
