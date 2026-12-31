#include "WaveformRenderer.h"
#include "WaveformColumns.h"
#include "Core/AssetPipeline/WaveformDetail.h"
#include "Core/FontManager.h"

#include <QTransform>
#include <algorithm>
#include <array>
#include <cmath>
#include <optional>
#include <vector>

namespace harken::studio {
namespace {

constexpr qreal kDbScaleCanvasOpacity = 0.25;
constexpr double kLineWidth = 1.0;
constexpr double kCurveWidth = 1.25;
constexpr double kCurveSpacing = 4.0; // Pixels between samples from which the line is a smooth curve.
constexpr double kDotSpacing = 5.0;   // Sample dots grow from here until they are kDotRadius wide.
constexpr double kDotRadius = 2.0;

struct Extent
{
    double top;
    double bottom;
};

// Quiet to peak, at every zoom.
class LevelColors
{
public:
    LevelColors(const WaveformStyle& style, const QColor& accent)
    {
        const auto& mode = style.staticMode;
        for (int i = 0; i < int(colors_.size()); ++i) {
            const auto blend = [&](int quiet, int peak) { return quiet + i * (peak - quiet) / 255; };
            QColor color = accent;
            if (accent.isValid())
                color.setAlphaF(accent.alphaF() * blend(mode.accentQuietAlpha, mode.accentPeakAlpha) / 255.0);
            else
                color.setRgb(blend(mode.quiet.red(), mode.peak.red()), blend(mode.quiet.green(), mode.peak.green()),
                             blend(mode.quiet.blue(), mode.peak.blue()), blend(mode.quiet.alpha(), mode.peak.alpha()));
            colors_[size_t(i)] = qPremultiply(color.rgba());
        }
    }

    QRgb at(double sample) const { return colors_[size_t(std::min(std::abs(sample), 1.0) * 255.0)]; }

private:
    std::array<QRgb, 256> colors_;
};

Extent widened(Extent extent, double width)
{
    const double missing = width - (extent.bottom - extent.top);
    return missing > 0.0 ? Extent{extent.top - missing / 2, extent.bottom + missing / 2} : extent;
}

// A line through the part of a curve that one column shows. The steeper it is, the longer its edges fade.
WaveformColumn lineColumn(Extent shown, Extent segment, double width)
{
    const double rise = shown.bottom - shown.top;
    const double middle = (shown.top + shown.bottom) / 2;
    const double reach = width / 2 * std::hypot(1.0, rise);
    const double fade = std::max(1.0, rise);
    const double margin = (width + 1.0 - fade) / 2;
    return {float(std::max(middle - reach, segment.top - margin)),
            float(std::min(middle + reach, segment.bottom + margin)), float(fade), 0};
}

}

AmplitudeScale WaveformRenderer::amplitudeScale(const WaveformStyle& style, double exponent)
{
    return {kAmplitudeFloorDb, style.amplitudeScale > 0.0
        ? -20.0 * std::log10(style.amplitudeScale) : kAmplitudeFloorDb, exponent};
}


void WaveformRenderer::render(QPainter& painter,
                               const QRectF& rect,
                               const WaveformPeakData& data,
                               double startFrame,
                               double frameCount,
                               const WaveformStyle& style,
                               const WaveformRenderOptions& options)
{
    if (!data.isValid() || rect.isEmpty() || frameCount <= 0.0) return;

    // Everything below is in device pixels, so high resolution screens and zoomed scenes get their own columns.
    const QTransform device = painter.deviceTransform();
    const QRectF target = device.mapRect(rect);
    const int left = qRound(target.left());
    const int columns = qRound(target.right()) - left;
    if (columns <= 0) return;
    const auto slice = WaveformDetail::instance().mixSlice(data, startFrame, frameCount, columns);
    if (slice.peaks.empty()) return;

    // The zero line is one pixel row, the same one the dB scale draws on.
    const double half = std::floor(rect.height() / 2.0);
    const double zero = device.map(QPointF(rect.left(), rect.top() + half + 0.5)).y();
    const double reach = half * device.m22();
    const double pixelRatio = painter.device()->devicePixelRatioF();
    const double framesPerColumn = frameCount / target.width();
    const AmplitudePositions position(amplitudeScale(style, options.amplitudeExponent));
    const LevelColors colors(style, options.accentColor);
    const auto yAt = [&](double sample, double gain) {
        return zero - std::copysign(position(std::abs(sample * gain)) * reach, sample);
    };
    const auto gainAt = [&](double frame) {
        return options.sourceView ? options.sourceView->gainAtFrame(frame) : 1.0;
    };
    // Position of a column's left side, counted in peaks of the slice.
    const auto peakAt = [&](int column) {
        return (startFrame + (left + column - target.left()) * framesPerColumn - double(slice.startFrame))
            / slice.framesPerPeak;
    };
    const double lastPeak = double(slice.peaks.size() - 1);
    // Where the frames of a peak lie around: on its frame for single samples, towards the half for longer ones.
    const double centre = 0.5 - 0.5 / slice.framesPerPeak;
    const auto nearestPeak = [&](int column) {
        return size_t(std::clamp(std::round((peakAt(column) + peakAt(column + 1)) / 2.0 - centre), 0.0, lastPeak));
    };
    std::vector<WaveformColumn> raster(static_cast<size_t>(columns));

    if (slice.framesPerPeak > 1 || !slice.complete || framesPerColumn >= 1.0) {
        std::optional<Extent> previous;
        for (int x = 0; x < columns; ++x) {
            const double from = peakAt(x);
            const double to = peakAt(x + 1);
            if (to <= 0.0 || from > lastPeak + 2 * centre)
                continue;
            // A peak belongs to the column that holds its centre, so it is never drawn twice.
            const auto first = size_t(std::max(0.0, std::ceil(from - centre)));
            const auto last = size_t(std::clamp(std::ceil(to - centre), 0.0, lastPeak + 1.0));
            WaveformPeak peak = slice.peaks[first < last ? first : nearestPeak(x)];
            for (size_t i = first + 1; i < last; ++i) {
                peak.low = std::min(peak.low, slice.peaks[i].low);
                peak.high = std::max(peak.high, slice.peaks[i].high);
            }
            const double gain = gainAt(double(slice.startFrame) + (from + to) / 2.0 * slice.framesPerPeak);
            const Extent extent{yAt(peak.high, gain), yAt(peak.low, gain)};
            Extent drawn = extent;
            // Steep passages cross rows between two columns. Reaching back to the last one keeps the line whole.
            if (previous)
                drawn = {std::min(drawn.top, previous->bottom), std::max(drawn.bottom, previous->top)};
            previous = extent;
            drawn = widened(drawn, kLineWidth * pixelRatio);
            raster[size_t(x)] = {float(drawn.top), float(drawn.bottom), 1.0f,
                                 colors.at(std::max(std::abs(peak.low), std::abs(peak.high)))};
        }
        paintWaveformColumns(painter, left, raster);
        return;
    }

    std::vector<double> heights;
    heights.reserve(slice.peaks.size());
    for (size_t i = 0; i < slice.peaks.size(); ++i)
        heights.push_back(yAt(slice.peaks[i].low, gainAt(double(slice.startFrame + i))));
    const auto between = [&](const auto& valueAt, double position) {
        const auto i = size_t(position);
        return std::lerp(double(valueAt(i)), double(valueAt(std::min(i + 1, heights.size() - 1))), position - double(i));
    };
    const auto heightAt = [&](size_t i) { return heights[i]; };
    const auto sampleAt = [&](size_t i) { return slice.peaks[i].low; };

    // Right after passing one sample per column the samples are still joined like in the overview.
    // From there the columns turn into a line that follows the curve.
    const double curve = std::clamp((1.0 / framesPerColumn - 1.0) / (kCurveSpacing - 1.0), 0.0, 1.0);
    const double width = std::lerp(kLineWidth, kCurveWidth, curve) * pixelRatio;
    size_t previous = nearestPeak(-1);
    for (int x = 0; x < columns; ++x) {
        const size_t nearest = nearestPeak(x);
        const auto [joinedTop, joinedBottom] = std::minmax({heights[previous], heights[nearest]});
        previous = nearest;
        const double from = std::max(0.0, peakAt(x));
        const double to = std::min(peakAt(x + 1), lastPeak);
        if (from > to)
            continue;
        const auto first = size_t(from);
        const auto last = std::min(size_t(to) + 1, heights.size() - 1);
        const auto [low, high] = std::minmax({between(heightAt, from), between(heightAt, to)});
        Extent shown{low, high};
        Extent segment{std::min(heights[first], heights[last]), std::max(heights[first], heights[last])};
        for (size_t i = first + 1; i < last; ++i) {
            shown = {std::min(shown.top, heights[i]), std::max(shown.bottom, heights[i])};
            segment = {std::min(segment.top, heights[i]), std::max(segment.bottom, heights[i])};
        }
        const Extent joined = widened({joinedTop, joinedBottom}, width);
        const WaveformColumn line = lineColumn(shown, segment, width);
        const double level = std::lerp(std::abs(double(sampleAt(nearest))),
                                       std::abs(between(sampleAt, (from + to) / 2.0)), curve);
        raster[size_t(x)] = {std::lerp(float(joined.top), line.top, float(curve)),
                             std::lerp(float(joined.bottom), line.bottom, float(curve)),
                             std::lerp(1.0f, line.fade, float(curve)), colors.at(level)};
    }
    paintWaveformColumns(painter, left, raster);

    const double spacing = 1.0 / framesPerColumn / pixelRatio;
    const double grown = std::clamp(spacing / kDotSpacing - 1.0, 0.0, 1.0);
    if (grown <= 0.0) return;
    painter.save();
    painter.setClipRect(rect, Qt::IntersectClip);
    painter.setWorldTransform(device.inverted(), true);
    painter.setRenderHint(QPainter::Antialiasing);
    painter.setPen(Qt::NoPen);
    const double radius = std::lerp(kCurveWidth / 2, kDotRadius, grown) * pixelRatio;
    for (size_t i = 0; i < heights.size(); ++i) {
        const double x = target.left() + (double(slice.startFrame + i) - startFrame) / framesPerColumn;
        QColor color = QColor::fromRgba(qUnpremultiply(colors.at(slice.peaks[i].low)));
        color.setAlphaF(color.alphaF() * grown);
        painter.setBrush(color);
        painter.drawEllipse(QPointF(x, heights[i]), radius, radius);
    }
    painter.restore();
}

void WaveformRenderer::drawDbScale(QPainter& painter, const QRect& rect,
                                   const WaveformStyle& style, double amplitudeExponent)
{
    painter.setFont(FontManager::instance().getFont(FontRole::Caption));
    const QFontMetrics metrics(painter.font(), painter.device());
    const int half = rect.height() / 2;
    const auto ticks = buildAmplitudeAxisTicks(rect, rect.y() + half, half, metrics,
        metrics.height() * 2.0, amplitudeScale(style, amplitudeExponent));
    QColor canvas = style.canvasBackground;
    canvas.setAlphaF(canvas.alphaF() * kDbScaleCanvasOpacity);
    for (const auto& tick : ticks) {
        for (const QColor& color : {canvas, style.dbScale.grid}) {
            painter.setPen(QPen(color, style.dbScale.gridWidth, Qt::DotLine));
            painter.drawLine(rect.x(), tick.y, rect.right(), tick.y);
        }
        painter.setPen(style.dbScale.label);
        const int top = std::clamp(tick.y - metrics.height() / 2,
            rect.top(), std::max(rect.top(), rect.bottom() - metrics.height() + 1));
        painter.drawText(QRect(rect.x() + style.dbScale.labelLeftInset, top,
            rect.width() - style.dbScale.labelLeftInset, metrics.height()),
            Qt::AlignLeft | Qt::AlignVCenter, tick.label);
    }
}

}
