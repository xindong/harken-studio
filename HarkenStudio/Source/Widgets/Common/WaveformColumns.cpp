#include "WaveformColumns.h"

#include <QImage>
#include <QPaintEngine>
#include <QPainter>
#include <QRegion>
#include <QTransform>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <limits>
#include <vector>

namespace harken::studio {
namespace {

constexpr int kBandRows = 32; // Small enough for a band to stay in the processor cache.

QRect visibleDeviceRect(const QPainter& painter)
{
    const QPaintEngine* engine = painter.paintEngine();
    QRect visible(0, 0, engine->paintDevice()->width(), engine->paintDevice()->height());
    if (const QRegion clip = engine->systemClip(); !clip.isEmpty())
        visible &= clip.boundingRect();
    if (painter.hasClipping())
        visible &= painter.deviceTransform().mapRect(painter.clipBoundingRect()).toAlignedRect();
    return visible;
}

QRgb scaled(QRgb color, uint32_t coverage)
{
    return (((color & 0x00ff00ffu) * coverage >> 8) & 0x00ff00ffu)
        | (((color >> 8) & 0x00ff00ffu) * coverage & 0xff00ff00u);
}

}

void paintWaveformColumns(QPainter& painter, int left, std::span<const WaveformColumn> columns)
{
    const QRect visible = visibleDeviceRect(painter);
    const int skipped = std::max(0, visible.left() - left);
    const int count = std::min(int(columns.size()), visible.right() + 1 - left) - skipped;
    if (count <= 0)
        return;
    columns = columns.subspan(skipped, count);
    left += skipped;

    float top = std::numeric_limits<float>::max();
    float bottom = std::numeric_limits<float>::lowest();
    for (const auto& column : columns) {
        if (column.color == 0)
            continue;
        top = std::min(top, column.top - column.fade / 2);
        bottom = std::max(bottom, column.bottom + column.fade / 2);
    }
    if (top >= bottom)
        return;
    const int firstRow = std::max(visible.top(), int(std::floor(top)));
    const int lastRow = std::min(visible.bottom() + 1, int(std::ceil(bottom)));

    static QImage band;
    if (band.width() < count)
        band = QImage(count, kBandRows, QImage::Format_ARGB32_Premultiplied);
    const size_t rowBytes = size_t(count) * sizeof(QRgb);
    std::vector<int> edges;
    edges.reserve(size_t(count));

    painter.save();
    painter.setWorldTransform(painter.deviceTransform().inverted(), true);
    for (int row = firstRow; row < lastRow; row += kBandRows) {
        const int rows = std::min(kBandRows, lastRow - row);
        auto* pixels = reinterpret_cast<QRgb*>(band.bits());
        const qsizetype stride = band.bytesPerLine() / qsizetype(sizeof(QRgb));
        bool filled = false;
        edges.clear();
        for (int x = 0; x < count; ++x) {
            const auto& column = columns[x];
            const float half = column.fade / 2;
            pixels[x] = 0;
            if (column.color == 0 || column.bottom + half <= row || column.top - half >= row + rows)
                continue;
            if (column.top + half <= row && column.bottom - half >= row + rows) {
                pixels[x] = column.color;
                filled = true;
            } else {
                edges.push_back(x);
            }
        }
        if (!filled && edges.empty())
            continue;
        for (int i = 1; i < rows; ++i)
            std::memcpy(pixels + i * stride, pixels, rowBytes);
        for (int i = 0; i < rows; ++i) {
            QRgb* line = pixels + i * stride;
            const float y = float(row + i) + 0.5f;
            for (const int x : edges) {
                const auto& column = columns[x];
                const float inside = std::min(y - column.top, column.bottom - y) / column.fade + 0.5f;
                line[x] = scaled(column.color, uint32_t(std::clamp(inside, 0.0f, 1.0f) * 256.0f));
            }
        }
        painter.drawImage(QPoint(left, row), band, QRect(0, 0, count, rows));
    }
    painter.restore();
}

}
