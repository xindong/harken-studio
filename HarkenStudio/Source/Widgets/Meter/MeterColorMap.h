#pragma once

#include "MeterScale.h"
#include "Core/ThemeSnapshot.h"

#include <QList>

#include <algorithm>
#include <array>
#include <cmath>

namespace harken::studio {

class MeterColorMap
{
public:
    static QList<QRgb> colorTable(const MeterStyle::Spectrogram::Colors& colors)
    {
        const std::array<QColor, 5> stops = {
            colors.gradientLow, colors.gradientLowerMiddle, colors.gradientMiddle,
            colors.gradientUpperMiddle, colors.gradientHigh
        };
        const std::array<float, 5> stopDb = {-78.0f, -60.0f, -36.0f, -12.0f, 0.0f};
        QList<QRgb> table;
        table.reserve(256);
        int stop = 0;
        for (int i = 0; i < 256; ++i) {
            const float db = std::clamp(
                MeterScale::positionToDb(i / 255.0f, MeterScale::kSpectrogramMaxDb),
                stopDb.front(), stopDb.back());
            while (stop < int(stops.size()) - 2 && db > stopDb[stop + 1])
                ++stop;
            const float fraction = (db - stopDb[stop]) / (stopDb[stop + 1] - stopDb[stop]);
            const QColor& from = stops[stop];
            const QColor& to = stops[stop + 1];
            table.append(QColor::fromRgbF(
                std::lerp(from.redF(), to.redF(), fraction),
                std::lerp(from.greenF(), to.greenF(), fraction),
                std::lerp(from.blueF(), to.blueF(), fraction),
                std::lerp(from.alphaF(), to.alphaF(), fraction)).rgba());
        }
        return table;
    }
};

}
