
#pragma once

#include "Core/ThemeSnapshot.h"
#include "Core/AssetPipeline/SourceWaveformView.h"
#include "AmplitudeAxis.h"

#include <QPainter>
#include <QRectF>
#include <QColor>
#include <optional>

namespace harken::studio {

struct WaveformPeakData;

inline QColor trimmedRangeFill(QColor background)
{
    background.setAlphaF(background.alphaF() * 178 / 255.0);
    return background;
}

inline QColor selectedRangeFill(const WaveformStyle& style)
{
    QColor fill = style.trimHandle;
    fill.setAlphaF(fill.alphaF() * ThemeSoftTintAlpha / 255.0);
    return fill;
}

struct WaveformRenderOptions
{
    QColor accentColor;
    double amplitudeExponent = 1.0;
    std::optional<SourceWaveformView> sourceView;
};

class WaveformRenderer
{
public:
    // Spreads the frames over the rect. A view repaints on WaveformDetail::ready() to show closer detail.
    static void render(QPainter& painter,
                       const QRectF& rect,
                       const WaveformPeakData& data,
                       double startFrame,
                       double frameCount,
                       const WaveformStyle& style,
                       const WaveformRenderOptions& options = {});

    static void drawDbScale(QPainter& painter, const QRect& rect,
                            const WaveformStyle& style, double amplitudeExponent = 1.0);

    static AmplitudeScale amplitudeScale(const WaveformStyle& style,
                                         double exponent = 1.0);
};

}
