
#include "WaveformRenderer.h"
#include "Core/AssetPipeline/WaveformCache.h"
#include "Core/FontManager.h"

#include <QPainterPath>
#include <algorithm>
#include <cmath>

namespace harken::studio {
namespace {

constexpr qreal kDbScaleCanvasOpacity = 0.25;

}

AmplitudeScale WaveformRenderer::amplitudeScale(const WaveformStyle& style, double exponent)
{
    return {kAmplitudeFloorDb, style.amplitudeScale > 0.0
        ? -20.0 * std::log10(style.amplitudeScale) : kAmplitudeFloorDb, exponent};
}


void WaveformRenderer::render(QPainter& painter,
                               const QRect& rect,
                               const WaveformPeakData& data,
                               const WaveformStyle& style,
                               const WaveformRenderOptions& options)
{
    if (!data.isValid() || data.numChannels == 0) return;

    int w = rect.width();
    int h = rect.height();
    if (w <= 0 || h <= 0) return;

    int centerY = rect.y() + h / 2;
    const AmplitudeScale scale = amplitudeScale(style, options.amplitudeExponent);
    const auto offset = [&](double sample) {
        return std::copysign(scale.amplitudeToPosition(std::abs(sample)) * (h / 2), sample);
    };

    const bool mixDown = options.channelIndex < 0 && data.numChannels > 1;
    const uint32_t channel = std::min(static_cast<uint32_t>(std::max(0, options.channelIndex)), data.numChannels - 1);
    uint32_t numPeaks = data.numPeaks;
    uint32_t numCh = data.numChannels;
    const double dataFrames = std::round(data.durationSec * data.sampleRate);
    double startFrame = options.startFrame;
    double frameCount = options.frameCount;
    if (frameCount <= 0.0 && options.sourceView
        && options.sourceExtent == WaveformSourceExtent::Trimmed) {
        startFrame = double(options.sourceView->startFrame()) - options.dataFrameOrigin;
        frameCount = double(options.sourceView->endFrame() - options.sourceView->startFrame());
        if (frameCount <= 0.0)
            return;
    }
    if (options.sampleCurve && data.samplesPerPeak == 1 && dataFrames == numPeaks
        && frameCount > 0.0 && frameCount < w) {
        const int first = std::max(0, static_cast<int>(std::floor(startFrame)));
        const int last = std::min(static_cast<int>(numPeaks) - 1,
            static_cast<int>(std::ceil(startFrame + frameCount)));
        const QColor color = options.accentColor.isValid()
            ? options.accentColor : style.staticMode.peak;
        painter.save();
        painter.setClipRect(rect, Qt::IntersectClip);
        painter.setRenderHint(QPainter::Antialiasing);
        painter.setPen(QPen(color, 1.25));
        QPainterPath path;
        for (int frame = first; frame <= last; ++frame) {
            float sample = data.peaks[channel * numPeaks * 2 + frame * 2];
            if (mixDown) {
                for (uint32_t ch = 1; ch < numCh; ++ch)
                    sample += data.peaks[ch * numPeaks * 2 + frame * 2];
                sample /= numCh;
            }
            const double gain = options.sourceView
                ? options.sourceView->gainAtFrame(options.dataFrameOrigin + frame) : 1.0;
            const QPointF point(rect.left() + (frame - startFrame)
                                    / frameCount * std::max(1, w - 1),
                                centerY - offset(sample * gain));
            if (frame == first)
                path.moveTo(point);
            else
                path.lineTo(point);
            if (frameCount * 5 < w) {
                painter.setBrush(color);
                painter.drawEllipse(point, 2.0, 2.0);
            }
        }
        painter.setBrush(Qt::NoBrush);
        painter.drawPath(path);
        painter.restore();
        return;
    }
    const auto peakAtFrame = [&](double frame) {
        const double lastStart = double(numPeaks - 1) * data.samplesPerPeak;
        return frame < lastStart
            ? frame / std::max(1u, data.samplesPerPeak)
            : numPeaks - 1 + (frame - lastStart) / std::max(1.0, dataFrames - lastStart);
    };

    for (int x = 0; x < w; ++x) {
        const double peakStartF = frameCount > 0.0
            ? peakAtFrame(startFrame + double(x) / w * frameCount)
            : static_cast<float>(x) / w * numPeaks;
        const double peakEndF = frameCount > 0.0
            ? peakAtFrame(startFrame + double(x + 1) / w * frameCount)
            : static_cast<float>(x + 1) / w * numPeaks;
        int peakStart = std::max(0, static_cast<int>(peakStartF));
        int peakEnd = std::clamp(static_cast<int>(std::ceil(peakEndF)), 1, static_cast<int>(numPeaks));
        if (peakStart >= static_cast<int>(numPeaks)) peakStart = numPeaks - 1;
        if (peakEnd <= peakStart) peakEnd = peakStart + 1;

        float pixelMin, pixelMax;

        if (mixDown) {
            pixelMin =  1.0f;
            pixelMax = -1.0f;
            float inv = 1.0f / static_cast<float>(numCh);

            for (int p = peakStart; p < peakEnd && p < static_cast<int>(numPeaks); ++p) {
                float sumMin = 0.0f, sumMax = 0.0f;
                for (uint32_t ch = 0; ch < numCh; ++ch) {
                    uint32_t off = ch * numPeaks * 2 + p * 2;
                    sumMin += data.peaks[off];
                    sumMax += data.peaks[off + 1];
                }
                float monoMin = sumMin * inv;
                float monoMax = sumMax * inv;
                if (monoMin < pixelMin) pixelMin = monoMin;
                if (monoMax > pixelMax) pixelMax = monoMax;
            }
        } else {
            pixelMin =  1.0f;
            pixelMax = -1.0f;

            for (int p = peakStart; p < peakEnd && p < static_cast<int>(numPeaks); ++p) {
                uint32_t off = channel * numPeaks * 2 + p * 2;
                if (data.peaks[off] < pixelMin) pixelMin = data.peaks[off];
                if (data.peaks[off + 1] > pixelMax) pixelMax = data.peaks[off + 1];
            }
        }

        const double frame = frameCount > 0.0
            ? startFrame + double(x) / std::max(1, w - 1) * frameCount
            : double(x) / std::max(1, w - 1) * dataFrames;
        const double gain = options.sourceView
            ? options.sourceView->gainAtFrame(options.dataFrameOrigin + frame) : 1.0;
        int yMax = centerY - static_cast<int>(offset(pixelMax * gain));
        int yMin = centerY - static_cast<int>(offset(pixelMin * gain));
        int barH = std::max(1, yMin - yMax);

        QColor col;
        const float amp = std::clamp(std::max(std::abs(pixelMin), std::abs(pixelMax)), 0.0f, 1.0f);
        if (options.accentColor.isValid()) {
            const auto& sm = style.staticMode;
            const int a = sm.accentQuietAlpha
                + static_cast<int>(amp * (sm.accentPeakAlpha - sm.accentQuietAlpha));
            col = options.accentColor;
            col.setAlphaF(col.alphaF() * a / 255.0);
        } else {
            const QColor& quiet = style.staticMode.quiet;
            const QColor& peak = style.staticMode.peak;
            col = QColor(
                quiet.red() + static_cast<int>(amp * (peak.red() - quiet.red())),
                quiet.green() + static_cast<int>(amp * (peak.green() - quiet.green())),
                quiet.blue() + static_cast<int>(amp * (peak.blue() - quiet.blue())),
                quiet.alpha() + static_cast<int>(amp * (peak.alpha() - quiet.alpha())));
        }

        painter.fillRect(rect.x() + x, yMax, 1, barH, col);
    }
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
