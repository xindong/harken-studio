#include "InspectorSlotButton.h"

#include "Core/ThemeManager.h"

#include <QPainter>
#include <QPainterPath>

namespace harken::studio {

InspectorSlotButton::InspectorSlotButton(InspectorSlotKind kind, QWidget* parent)
    : QToolButton(parent)
    , kind_(kind)
{
    ThemeManager::instance().bindMetrics(this, [this](const ThemeMetrics& metrics) {
        setFixedSize(metrics.inspector.bindingSlotWidth, metrics.control.compactHeight);
    });
    setAutoRaise(true);
    setToolButtonStyle(Qt::ToolButtonIconOnly);
    setProperty("flatIconButton", true);
    setCursor(Qt::PointingHandCursor);
    setAccessibleName(kind == InspectorSlotKind::Binding
        ? tr("Variable binding") : tr("Attenuation binding"));
    connect(&ThemeManager::instance(), &ThemeManager::appearanceChanged,
            this, [this] { update(); });
}

void InspectorSlotButton::setBound(bool bound)
{
    if (bound_ == bound) return;
    bound_ = bound;
    update();
}

void InspectorSlotButton::paintEvent(QPaintEvent* event)
{
    QToolButton::paintEvent(event);
    const auto& colors = ThemeManager::instance().colors();
    const QColor color = isEnabled() ? colors.textPrimary : colors.disabled(colors.textPrimary);
    QPainter painter(this);
    painter.setRenderHint(QPainter::Antialiasing);
    const qreal scale = qMin(width() / 14.0, height() / 20.0);
    painter.translate((width() - 14 * scale) / 2.0, (height() - 20 * scale) / 2.0);
    painter.scale(scale, scale);
    painter.setPen(QPen(color, 1.2, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
    painter.setBrush(bound_ ? QBrush(color) : Qt::NoBrush);
    if (kind_ == InspectorSlotKind::Binding) {
        painter.drawLine(QPointF(7, 3.5), QPointF(7, 7.5));
        painter.drawLine(QPointF(7, 12.5), QPointF(7, 16.5));
        painter.drawRoundedRect(QRectF(4, 7.5, 6, 5), 0.5, 0.5);
    } else {
        QPainterPath contour(QPointF(4, 3.5));
        contour.cubicTo(4.5, 8.5, 6, 13.5, 10, 16.5);
        contour.lineTo(4, 16.5);
        contour.closeSubpath();
        painter.drawPath(contour);
    }
}

}
