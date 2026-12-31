#include "BlueprintPainting.h"

#include "Core/HarkenStyle.h"
#include "Core/ThemeAssetCatalog.h"
#include "Core/ThemeManager.h"
#include "Core/AssetPipeline/WaveformCache.h"
#include "../Common/WaveformRenderer.h"

#include <QConicalGradient>
#include <QPainter>
#include <QStyleOptionGraphicsItem>
#include <QtMath>

#include <algorithm>
#include <cmath>

namespace harken::studio::Blueprint {

namespace {

void drawSmoothPixmap(QPainter& painter, const QRectF& rect, const QPixmap& pixmap)
{
    const bool smooth = painter.testRenderHint(QPainter::SmoothPixmapTransform);
    painter.setRenderHint(QPainter::SmoothPixmapTransform, true);
    painter.drawPixmap(rect, pixmap, QRectF(pixmap.rect()));
    painter.setRenderHint(QPainter::SmoothPixmapTransform, smooth);
}

}

void paintPort(QPainter& painter, const ThemeSnapshot& theme, const PortLook& look)
{
    const auto& blueprint = theme.domains.blueprint;
    painter.save();
    const qreal unit = look.radius / 4.0;
    painter.scale(unit, unit);
    painter.setRenderHint(QPainter::Antialiasing, true);
    painter.rotate(look.angle);
    painter.translate(-2.0, 0.0);
    if (look.chain) {
        painter.setPen(Qt::NoPen);
        painter.setBrush(blueprint.nodePortBackground);
        painter.drawRect(QRectF(-4.0, -4.0, 8.0, 8.0));
        painter.rotate(-look.angle);
        painter.setPen(QPen(blueprint.nodePortForeground, 1.25, Qt::SolidLine, Qt::SquareCap));
        if (*look.chain == Qt::PartiallyChecked) {
            painter.setBrush(Qt::NoBrush);
            painter.drawEllipse(QPointF(0.0, 0.0), 2.0, 2.0);
        } else {
            painter.drawLine(QPointF(-2.0, 0.0), QPointF(2.0, 0.0));
            if (*look.chain == Qt::Unchecked)
                painter.drawLine(QPointF(0.0, -2.0), QPointF(0.0, 2.0));
        }
        painter.restore();
        return;
    }
    const QColor outline = look.state == PortState::Ok ? theme.ui.colors.success
        : look.state == PortState::Bad ? theme.ui.colors.error : blueprint.nodePortBackground;
    QPainterPath socket;
    socket.moveTo(3.25, -3.25);
    socket.lineTo(-3.25, -3.25);
    socket.lineTo(-3.25, 3.25);
    socket.lineTo(3.25, 3.25);
    painter.setBrush(Qt::NoBrush);
    painter.setPen(QPen(outline, look.hovered || look.state != PortState::None ? 2.0 : 1.5,
        Qt::SolidLine, Qt::SquareCap, Qt::MiterJoin));
    painter.drawPath(socket);
    if (look.wire) painter.fillRect(QRectF(-1.5, -1.5, 5.5, 3.0), *look.wire);
    if (look.state != PortState::None) {
        painter.setBrush(Qt::NoBrush);
        painter.setPen(QPen(outline, 1.5, Qt::SolidLine, Qt::SquareCap, Qt::MiterJoin));
        painter.drawRect(QRectF(-6.5, -6.5, 13.0, 13.0));
    }
    painter.restore();
}

void paintIcon(QPainter& painter, const QString& logicalId, const QRectF& rect, const QColor& tint)
{
    const auto icon = ThemeManager::instance()
        .resolveIcon(logicalId, ThemeAssetVariant{QSize(), 1.0, 0, tint}).icon;
    const QPixmap pixmap = icon.pixmap(rect.size().toSize(),
        QStyleOptionGraphicsItem::levelOfDetailFromTransform(painter.worldTransform())
            * painter.device()->devicePixelRatioF());
    if (!pixmap.isNull()) drawSmoothPixmap(painter, rect, pixmap);
}

void paintAuditionIcon(QPainter& painter, const ThemeSnapshot& theme, const QRectF& rect,
                       bool locked, bool hovered)
{
    const auto& colors = theme.ui.colors;
    HarkenStyle::paintFlatIconButtonBackground(painter, rect, theme,
        locked ? colors.toolLockAudition : QColor(), hovered);
    const auto size = rect.size().toSize();
    const auto dpr = QStyleOptionGraphicsItem::levelOfDetailFromTransform(painter.worldTransform())
        * painter.device()->devicePixelRatioF();
    const auto icon = ThemeManager::instance().resolveIcon(QString::fromLatin1(ThemeAssetIds::AuditionTarget),
        ThemeAssetVariant{size, dpr, 0, locked ? colors.activatedText : colors.textPrimary}).icon;
    drawSmoothPixmap(painter, rect, icon.pixmap(size, dpr));
}

void paintNodeShadow(QPainter& painter, const ThemeSnapshot& theme, const QRectF& node)
{
    const auto& metrics = theme.ui.metrics;
    const QColor shadow = theme.domains.blueprint.shadow;
    painter.setPen(Qt::NoPen);
    for (int i = 3; i >= 1; --i) {
        QColor layer = shadow;
        layer.setAlpha(shadow.alpha() / (i + 1));
        const qreal pad = i * metrics.spacingCompact;
        painter.setBrush(layer);
        painter.drawRect(QRectF(node.left() + metrics.spacingCompact - pad, node.top() + metrics.spacingXSmall - pad,
                                node.width() + pad * 2.0, node.height() + pad * 2.0));
    }
}

void paintDropTarget(QPainter& painter, const ThemeSnapshot& theme, const QRectF& area, bool invalid)
{
    const auto& colors = theme.ui.colors;
    const auto& metrics = theme.ui.metrics;
    const QColor accent = invalid ? colors.error : colors.activated;
    QColor veil = theme.domains.nodeGraphNode.bodyNormal;
    veil.setAlphaF(veil.alphaF() * 230 / 255.0);
    painter.fillRect(area, veil);
    QColor tint = colors.dropTargetOverlay;
    if (invalid) {
        tint = accent;
        tint.setAlphaF(tint.alphaF() * 20 / 255.0);
    }
    painter.setBrush(tint);
    painter.setPen(QPen(accent, metrics.borderWidth, Qt::DashLine, Qt::SquareCap, Qt::MiterJoin));
    const qreal inset = metrics.spacingCompact;
    painter.drawRect(area.adjusted(inset, inset, -inset, -inset));
}

qreal shadowMargin(const ThemeMetrics& metrics)
{
    return metrics.spacingCompact * 4.0 + metrics.spacingXSmall;
}

qreal selectionHalo(const ThemeMetrics& metrics, qreal overviewBorderWidth)
{
    return std::max(metrics.accentBorderWidth * 2.0,
                    std::min(overviewBorderWidth * 3.0, shadowMargin(metrics) * 2.0));
}

void paintSelectionRing(QPainter& painter, const ThemeSnapshot& theme, const QRectF& node,
                        qreal borderWidth, qreal halo, const QPainterPath& lines)
{
    const auto& blueprint = theme.domains.blueprint;
    const qreal edge = borderWidth * 0.5;
    const auto band = [&](qreal inner, qreal outer) {
        QPainterPath path;
        path.addRect(node.adjusted(-outer, -outer, outer, outer));
        path.addRect(node.adjusted(-inner, -inner, inner, inner));
        return path.subtracted(lines);
    };
    const qreal perimeter = 2.0 * (node.width() + node.height());
    const auto pointAt = [&](qreal distance) {
        if (distance < node.height()) return QPointF(node.left(), node.bottom() - distance);
        distance -= node.height();
        if (distance < node.width()) return QPointF(node.left() + distance, node.top());
        distance -= node.width();
        if (distance < node.height()) return QPointF(node.right(), node.top() + distance);
        distance -= node.height();
        return QPointF(node.right() - distance, node.bottom());
    };
    const auto positionOf = [&](const QPointF& point) {
        const qreal angle = std::atan2(node.center().y() - point.y(), point.x() - node.center().x());
        return std::fmod(qRadiansToDegrees(angle) + 360.0, 360.0) / 360.0;
    };
    const auto ring = [&](qreal opacity) {
        const auto colorAt = [&](qreal distance) {
            const qreal reach = std::min(distance, perimeter - distance) / (perimeter * 0.4);
            const auto smooth = [](qreal from, qreal to, qreal value) {
                const qreal t = std::clamp((value - from) / (to - from), 0.0, 1.0);
                return t * t * (3.0 - 2.0 * t);
            };
            const qreal strength = 1.0 - smooth(0.65, 1.0, reach);
            const qreal mix = smooth(0.0, 0.8, reach);
            const QColor& first = blueprint.nodeSelectedFirst;
            const QColor& second = blueprint.nodeSelectedSecond;
            return QColor::fromRgbF(first.redF() + (second.redF() - first.redF()) * mix,
                first.greenF() + (second.greenF() - first.greenF()) * mix,
                first.blueF() + (second.blueF() - first.blueF()) * mix,
                (first.alphaF() + (second.alphaF() - first.alphaF()) * mix) * opacity * strength);
        };
        QConicalGradient gradient(node.center(), 0.0);
        const qreal wrap = node.height() * 1.5 + node.width();
        gradient.setColorAt(0.0, colorAt(wrap));
        gradient.setColorAt(1.0, colorAt(wrap));
        const qreal corners[] = {0.0, node.height(), node.height() + node.width(),
                                 node.height() * 2.0 + node.width()};
        for (const qreal corner : corners)
            gradient.setColorAt(positionOf(pointAt(corner)), colorAt(corner));
        constexpr int samples = 120;
        for (int index = 0; index < samples; ++index) {
            const qreal distance = perimeter * index / samples;
            gradient.setColorAt(positionOf(pointAt(distance)), colorAt(distance));
        }
        return gradient;
    };
    painter.fillPath(band(edge, edge + halo), ring(0.12));
    painter.fillPath(band(edge, edge + halo * 0.5), ring(0.2));
    painter.fillPath(band(-edge, edge), ring(1.0));
}

void paintWaveform(QPainter& painter, const ThemeSnapshot& theme, const QRectF& rect,
                   const WaveformPeakData* peaks, const std::optional<SourceWaveformView>& view,
                   qreal opacity)
{
    const int radius = theme.ui.metrics.radiusCompact;
    painter.setPen(Qt::NoPen);
    painter.setBrush(theme.ui.colors.inputBackground);
    painter.drawRoundedRect(rect, radius, radius);
    if (!peaks || !peaks->isValid()) return;

    const double start = view ? double(view->startFrame()) : 0.0;
    const double end = view ? double(view->endFrame()) : double(peaks->totalFrames);
    WaveformRenderOptions options;
    options.sourceView = view;
    painter.save();
    painter.setOpacity(painter.opacity() * opacity);
    WaveformRenderer::render(painter, rect, *peaks, start, end - start, theme.domains.waveform, options);
    painter.restore();
}

qreal lineWidth(const ThemeMetrics& metrics, qreal zoom, bool selected, bool playing)
{
    const auto& line = metrics.connection;
    const qreal width = line.lineWidth + ((selected ? 1 : 0) + (playing ? 1 : 0)) * metrics.borderWidth;
    const qreal onScreen = line.lineWidth * (selected || playing ? 0.6 : 0.4);
    return std::max(width, std::min(line.maximumOverviewWidth, onScreen / zoom));
}

QPainterPath pulledLine(const QPointF& from, const QPointF& to, const QPointF& along)
{
    const qreal reach = std::abs(QPointF::dotProduct(to - from, along));
    const QPointF tangent = along * std::max<qreal>(30.0, reach * 0.3);
    QPainterPath path(from);
    path.cubicTo(from + tangent, to - tangent, to);
    return path;
}

}
