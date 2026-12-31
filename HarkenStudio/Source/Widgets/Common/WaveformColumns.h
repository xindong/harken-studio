#pragma once

#include <QRgb>

#include <span>

class QPainter;

namespace harken::studio {

// One device pixel column of a waveform. Each edge fades over `fade` rows centred on it.
struct WaveformColumn
{
    float top = 0.0f;
    float bottom = 0.0f;
    float fade = 1.0f;
    QRgb color = 0; // Premultiplied. Transparent columns are skipped.
};

// Works through rows instead of columns, so tall views cost little more than small ones.
void paintWaveformColumns(QPainter& painter, int left, std::span<const WaveformColumn> columns);

}
