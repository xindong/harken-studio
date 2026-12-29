#pragma once

#include "Core/AssetPipeline/SourceWaveformView.h"
#include "Core/ThemeSnapshot.h"

#include <QColor>
#include <QPainterPath>
#include <QRectF>
#include <QString>

#include <cstdint>
#include <optional>

class QPainter;

namespace harken::studio {
struct WaveformPeakData;
}

namespace harken::studio::Blueprint {

inline constexpr qreal kUnrelatedOpacity = 0.35;

enum class PortState : uint8_t { None, Ok, Bad };

struct PortLook
{
    qreal radius = 0.0;
    qreal angle = 0.0; // 0 opens to the right
    PortState state = PortState::None;
    bool hovered = false;
    std::optional<QColor> wire;
    std::optional<Qt::CheckState> chain; // drawn instead of the socket
};

// Paints around the painter's origin.
void paintPort(QPainter& painter, const ThemeSnapshot& theme, const PortLook& look);

void paintIcon(QPainter& painter, const QString& logicalId, const QRectF& rect, const QColor& tint);
void paintAuditionIcon(QPainter& painter, const ThemeSnapshot& theme, const QRectF& rect,
                       bool locked, bool hovered);
void paintNodeShadow(QPainter& painter, const ThemeSnapshot& theme, const QRectF& node);
void paintDropTarget(QPainter& painter, const ThemeSnapshot& theme, const QRectF& area, bool invalid);

qreal shadowMargin(const ThemeMetrics& metrics);
qreal selectionHalo(const ThemeMetrics& metrics, qreal overviewBorderWidth = 0.0);
// `lines` stay visible through the ring.
void paintSelectionRing(QPainter& painter, const ThemeSnapshot& theme, const QRectF& node,
                        qreal borderWidth, qreal halo, const QPainterPath& lines = {});

void paintWaveform(QPainter& painter, const ThemeSnapshot& theme, const QRectF& rect,
                   const WaveformPeakData* peaks, const std::optional<SourceWaveformView>& view,
                   qreal opacity = 1.0);

// Lines stay recognisable when the canvas is zoomed far out.
qreal lineWidth(const ThemeMetrics& metrics, qreal zoom, bool selected, bool playing);
// The curve of a line that is being pulled out of a port; `along` is the way it leaves.
QPainterPath pulledLine(const QPointF& from, const QPointF& to, const QPointF& along);

}
