#include "CurveRenderer.h"
#include "Widgets/Common/ChartBackground.h"

#include <QFont>
#include <QPainter>
#include <QPen>
#include <QtGlobal>

#include <algorithm>

namespace harken::studio {
namespace {

constexpr qreal kHandleLineOpacity = 110 / 255.0;

void drawKnob(QPainter& painter, const CurveStyle& style, const QColor& color, const QPointF& position,
              qreal radius, qreal borderWidth, bool filled, bool hovered)
{
    painter.setPen(QPen(color, borderWidth));
    painter.setBrush(filled ? color : style.colors.plotBackground);
    painter.drawEllipse(position, radius, radius);
    if (!hovered)
        return;
    painter.setPen(Qt::NoPen);
    painter.setBrush(style.colors.hoverOverlay);
    painter.drawEllipse(position, radius + borderWidth / 2, radius + borderWidth / 2);
}

void drawGrid(QPainter& painter, const CurveStyle& style, const CurveRenderData& data)
{
    painter.save();
    painter.setRenderHint(QPainter::Antialiasing, false);
    painter.setPen(QPen(style.colors.grid, style.metrics.gridLineWidth));
    for (const QLineF& line : data.gridLines)
        painter.drawLine(line);

    painter.setPen(QPen(style.colors.plotBorder, style.metrics.plotBorderWidth));
    painter.drawRect(data.graphRect);
    painter.restore();

    painter.save();
    painter.setFont(data.tickFont);
    painter.setPen(style.colors.axisText);
    for (const CurveRenderTextTick& tick : data.textTicks) {
        if (tick.placement == CurveRenderTextTick::Placement::Rect)
            painter.drawText(tick.rect, tick.alignment, tick.text);
        else
            painter.drawText(tick.point, tick.text);
    }
    painter.restore();
}

void drawCurve(QPainter& painter,
               const CurveStyle& style,
               const QColor& color,
               const CurveRenderData& data)
{
    painter.setBrush(Qt::NoBrush);
    if (data.discretePath) {
        QColor guide = color;
        guide.setAlphaF(guide.alphaF() * style.metrics.discreteGuideAlpha / 255.0);
        painter.setPen(QPen(guide,
                            style.metrics.discreteGuideLineWidth,
                            Qt::DashLine,
                            Qt::RoundCap,
                            Qt::RoundJoin));
        painter.drawPath(data.continuousPath);
        painter.setPen(QPen(color,
                            style.metrics.curveLineWidth,
                            Qt::SolidLine,
                            Qt::SquareCap,
                            Qt::MiterJoin));
        painter.drawPath(*data.discretePath);
    } else {
        painter.setPen(QPen(color,
                            style.metrics.curveLineWidth,
                            Qt::SolidLine,
                            Qt::RoundCap,
                            Qt::RoundJoin));
        painter.drawPath(data.continuousPath);
    }

    QColor handleLine = color;
    handleLine.setAlphaF(handleLine.alphaF() * kHandleLineOpacity);
    for (const CurveRenderHandle& handle : data.handles) {
        painter.setPen(QPen(handleLine, style.metrics.handleLineWidth));
        painter.drawLine(handle.anchor, handle.position);
        drawKnob(painter, style, color, handle.position, style.metrics.handleRadius,
                 style.metrics.handleBorderWidth, handle.active, handle.hovered);
    }

    for (const CurveRenderPoint& point : data.points)
        drawKnob(painter, style, point.color.isValid() ? point.color : color, point.position,
                 point.selected || point.hovered ? style.metrics.pointSelectedRadius : style.metrics.pointRadius,
                 style.metrics.pointBorderWidth, point.selected, point.hovered);
}

void drawAxisLabels(QPainter& painter,
                    const CurveStyle& style,
                    const CurveRenderData& data)
{
    painter.save();
    painter.setClipRect(data.graphRect);
    painter.setPen(style.colors.axisText);
    const auto draw = [&](const QRectF& rect, Qt::Alignment alignment, const QString& text) {
        painter.drawText(rect, alignment | Qt::AlignVCenter,
            painter.fontMetrics().elidedText(text, Qt::ElideRight, static_cast<int>(rect.width())));
    };
    draw(data.xAxisLabelRect, Qt::AlignRight, data.xAxisLabel);
    draw(data.yAxisLabelRect, Qt::AlignLeft, data.yAxisLabel);
    painter.restore();
}

void drawLasso(QPainter& painter, const CurveRenderLasso& lasso)
{
    if (!lasso.visible)
        return;

    paintThemeLasso(painter, lasso.rect, lasso.color);
}

void drawOverlays(QPainter& painter,
                  const CurveStyle& style,
                  const CurveRenderData& data)
{
    painter.setBrush(Qt::NoBrush);
    for (const CurveRenderOverlay& overlay : data.overlays) {
        QColor color = overlay.color;
        if (!overlay.selectable)
            color.setAlphaF(color.alphaF() * style.metrics.discreteGuideAlpha / 255.0);
        QColor guide = color;
        if (overlay.discretePath && overlay.selectable)
            guide.setAlphaF(guide.alphaF() * style.metrics.discreteGuideAlpha / 255.0);
        painter.setPen(QPen(guide,
                            style.metrics.discreteGuideLineWidth,
                            overlay.selectable && !overlay.discretePath ? Qt::SolidLine : Qt::DashLine,
                            Qt::RoundCap,
                            Qt::RoundJoin));
        painter.drawPath(overlay.path);
        if (overlay.discretePath) {
            painter.setPen(QPen(color, style.metrics.discreteGuideLineWidth,
                overlay.selectable ? Qt::SolidLine : Qt::DashLine, Qt::SquareCap, Qt::MiterJoin));
            painter.drawPath(*overlay.discretePath);
        }
    }
}

void drawPlayhead(QPainter& painter,
                  const CurveStyle& style,
                  const CurveRenderData& data)
{
    if (!data.playhead.visible)
        return;
    painter.save();
    painter.setRenderHint(QPainter::Antialiasing, false);
    painter.setPen(QPen(style.colors.playhead, style.metrics.crosshairLineWidth));
    painter.drawLine(QPointF(data.playhead.x, data.graphRect.top()),
                     QPointF(data.playhead.x, data.graphRect.bottom()));
    painter.restore();
}

}

void CurveRenderer::render(QPainter& painter,
                           const CurveStyle& style,
                           const CurveRenderData& data)
{
    renderBackground(painter, style, data);
    renderForeground(painter, style, data);
}

void CurveRenderer::renderBackground(QPainter& painter, const CurveStyle& style, const CurveRenderData& data)
{
    const QRect plot = data.graphRect.toRect();
    drawChartCanvas(painter, data.canvasRect.toRect(), plot,
        style.colors.plotBackground, style.colors.rulerBackground);
    painter.setRenderHint(QPainter::Antialiasing);
    if (data.frameVisible) {
        painter.setPen(QPen(style.colors.canvasBorder, 1.0));
        painter.setBrush(Qt::NoBrush);
        painter.drawRect(data.canvasRect.adjusted(0.5, 0.5, -0.5, -0.5));
    }

    drawGrid(painter, style, data);
}

void CurveRenderer::renderForeground(QPainter& painter, const CurveStyle& style,
                                    const CurveRenderData& data)
{
    painter.setRenderHint(QPainter::Antialiasing);
    painter.save();
    const qreal padding = data.clipToPlot ? 0.0
        : style.metrics.pointSelectedRadius + style.metrics.pointBorderWidth;
    painter.setClipRect(data.graphRect.adjusted(-padding, -padding, padding, padding));
    drawOverlays(painter, style, data);
    drawCurve(painter, style, data.curveColor, data);
    drawPlayhead(painter, style, data);
    drawLasso(painter, data.lasso);
    painter.restore();
    drawAxisLabels(painter, style, data);
    drawAxisCrosshair(painter, style, data.graphRect, data.crosshair);
}

QPointF CurveRenderer::handleWithin(const CurveStyle& style, const QRectF& bounds, const QPointF& position)
{
    const qreal reach = style.metrics.handleRadius + style.metrics.handleBorderWidth / 2;
    return {std::max(bounds.left() + reach, std::min(position.x(), bounds.right() - reach)),
            std::max(bounds.top() + reach, std::min(position.y(), bounds.bottom() - reach))};
}

}
