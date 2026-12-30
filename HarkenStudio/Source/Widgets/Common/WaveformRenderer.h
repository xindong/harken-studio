
#pragma once

#include "Core/ThemeSnapshot.h"
#include "Core/AssetPipeline/SourceWaveformView.h"
#include "AmplitudeAxis.h"

#include <QPainter>
#include <QRect>
#include <QColor>
#include <cstdint>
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

enum class WaveformSourceExtent {
    FullFile,
    Trimmed
};

struct WaveformRenderOptions
{
    QColor accentColor;
    int channelIndex = -1;
    double startFrame = 0.0;
    double frameCount = 0.0;
    bool sampleCurve = false;
    double amplitudeExponent = 1.0;
    std::optional<SourceWaveformView> sourceView;
    double dataFrameOrigin = 0.0;
    WaveformSourceExtent sourceExtent = WaveformSourceExtent::FullFile;
};

class WaveformRenderer
{
public:
    static void render(QPainter& painter,
                       const QRect& rect,
                       const WaveformPeakData& data,
                       const WaveformStyle& style,
                       const WaveformRenderOptions& options = {});

    static void drawDbScale(QPainter& painter, const QRect& rect,
                            const WaveformStyle& style, double amplitudeExponent = 1.0);

    static AmplitudeScale amplitudeScale(const WaveformStyle& style,
                                         double exponent = 1.0);
};

}
