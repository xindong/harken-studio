#include "PreviewModeToggle.h"

#include "Core/FontManager.h"
#include "Core/ThemeManager.h"

#include <QKeyEvent>
#include <QMouseEvent>
#include <QPainter>
#include <QPainterPath>

namespace harken::studio {

namespace {

struct CornerRadii
{
    qreal topLeft = 0;
    qreal topRight = 0;
    qreal bottomRight = 0;
    qreal bottomLeft = 0;
};

QPainterPath cornerPath(const QRectF& r, const CornerRadii& radii)
{
    QPainterPath path;
    path.moveTo(r.left() + radii.topLeft, r.top());
    path.lineTo(r.right() - radii.topRight, r.top());
    if (radii.topRight > 0)
        path.arcTo(QRectF(r.right() - 2 * radii.topRight, r.top(), 2 * radii.topRight, 2 * radii.topRight), 90, -90);
    path.lineTo(r.right(), r.bottom() - radii.bottomRight);
    if (radii.bottomRight > 0)
        path.arcTo(QRectF(r.right() - 2 * radii.bottomRight, r.bottom() - 2 * radii.bottomRight,
                          2 * radii.bottomRight, 2 * radii.bottomRight), 0, -90);
    path.lineTo(r.left() + radii.bottomLeft, r.bottom());
    if (radii.bottomLeft > 0)
        path.arcTo(QRectF(r.left(), r.bottom() - 2 * radii.bottomLeft, 2 * radii.bottomLeft, 2 * radii.bottomLeft), 270, -90);
    path.lineTo(r.left(), r.top() + radii.topLeft);
    if (radii.topLeft > 0)
        path.arcTo(QRectF(r.left(), r.top(), 2 * radii.topLeft, 2 * radii.topLeft), 180, -90);
    path.closeSubpath();
    return path;
}

}

PreviewModeToggle::PreviewModeToggle(QWidget* parent)
    : QWidget(parent)
    , rows_{{PreviewMediaMode::Original, tr("Original")}, {PreviewMediaMode::Converted, tr("Converted")}}
{
    setObjectName(QStringLiteral("previewModeToggle"));
    setAccessibleName(tr("Preview Media"));
    setToolTip(tr("Current playback source"));
    setCursor(Qt::PointingHandCursor);
    setFocusPolicy(Qt::TabFocus);
    setMouseTracking(true);
    setAttribute(Qt::WA_StyledBackground);
    setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Fixed);
    connect(&PreviewMediaModeService::instance(), &PreviewMediaModeService::modeChanged, this, &PreviewModeToggle::refresh);
    connect(&ThemeManager::instance(), &ThemeManager::appearanceChanged, this, [this] {
        updateGeometry();
        update();
    });
    refresh();
}

QFont PreviewModeToggle::labelFont() const
{
    constexpr qreal rowFill = 0.9;
    const auto& theme = ThemeManager::instance();
    QFont font = FontManager::instance().getFont(theme.snapshot(), FontRole::Caption, FontEmphasis::Strong);
    const qreal rowHeight = qreal(theme.widgetAppearance().visual(this, QStyle::State_Enabled).minimum.height()) / rows_.size();
    const qreal captionHeight = font.pointSizeF() * logicalDpiY() / 72.0;
    font.setPointSizeF(font.pointSizeF() * qMin(1.0, rowHeight * rowFill / captionHeight));
    return font;
}

QSize PreviewModeToggle::sizeHint() const
{
    const auto& theme = ThemeManager::instance();
    const auto visual = theme.widgetAppearance().visual(this, QStyle::State_Enabled);
    const QFontMetrics fontMetrics(labelFont());
    int textWidth = 0;
    for (const auto& row : rows_)
        textWidth = qMax(textWidth, fontMetrics.horizontalAdvance(row.label));
    return QSize(textWidth + 2 * theme.metrics().layout.controlGap, visual.minimum.height())
        .grownBy(visual.borders);
}

QRectF PreviewModeToggle::rowRect(int index) const
{
    const int border = ThemeManager::instance().metrics().borderWidth;
    const QRectF inner = QRectF(rect()).adjusted(border, border, -border, -border);
    const qreal height = inner.height() / rows_.size();
    return {inner.left(), inner.top() + index * height, inner.width(), height};
}

int PreviewModeToggle::rowAt(const QPointF& position) const
{
    for (int i = 0; i < rows_.size(); ++i) {
        const QRectF row = rowRect(i);
        if (position.x() >= row.left() && position.x() < row.right()
            && position.y() >= row.top() && position.y() < row.bottom())
            return i;
    }
    return -1;
}

void PreviewModeToggle::paintEvent(QPaintEvent*)
{
    const auto& theme = ThemeManager::instance();
    const auto& metrics = theme.metrics();
    const auto& colors = theme.colors();
    const PreviewMediaMode current = PreviewMediaModeService::instance().mode();

    QPainter painter(this);
    painter.setRenderHint(QPainter::Antialiasing);
    const qreal border = metrics.borderWidth;
    const qreal outerRadius = metrics.radiusMedium;
    const qreal innerRadius = qMax<qreal>(0, outerRadius - border);
    const bool leadingLeft = isLeftToRight();
    const auto leading = [leadingLeft](qreal top, qreal bottom) {
        return leadingLeft ? CornerRadii{top, 0, 0, bottom} : CornerRadii{0, top, bottom, 0};
    };
    const QFont font = labelFont();
    const QFontMetricsF fontMetrics(font);
    painter.setFont(font);
    for (int i = 0; i < rows_.size(); ++i) {
        const QRectF area = rowRect(i);
        const bool selected = rows_[i].mode == current;
        const QPainterPath fill = cornerPath(area, leading(i == 0 ? innerRadius : 0, i == rows_.size() - 1 ? innerRadius : 0));
        if (selected)
            painter.fillPath(fill, rows_[i].mode == PreviewMediaMode::Original ? colors.toolOriginal : colors.toolConverted);
        else if (i == hoveredRow_ || hasFocus())
            painter.fillPath(fill, colors.hoverOverlay);
        painter.setPen(selected ? colors.activatedText : i == hoveredRow_ ? colors.textPrimary : colors.textSecondary);
        const qreal labelWidth = fontMetrics.horizontalAdvance(rows_[i].label);
        painter.drawText(QPointF(area.center().x() - labelWidth / 2, area.center().y() + fontMetrics.capHeight() / 2),
                         rows_[i].label);
    }
}

void PreviewModeToggle::mouseMoveEvent(QMouseEvent* event)
{
    const int row = rowAt(event->position());
    if (row != hoveredRow_) {
        hoveredRow_ = row;
        update();
    }
}

void PreviewModeToggle::mousePressEvent(QMouseEvent* event)
{
    const int row = rowAt(event->position());
    if (event->button() == Qt::LeftButton && row >= 0)
        PreviewMediaModeService::instance().setMode(rows_[row].mode);
}

void PreviewModeToggle::keyPressEvent(QKeyEvent* event)
{
    auto& service = PreviewMediaModeService::instance();
    int current = 0;
    while (current < rows_.size() && rows_[current].mode != service.mode())
        ++current;
    int next = -1;
    switch (event->key()) {
    case Qt::Key_Up: next = qMax(0, current - 1); break;
    case Qt::Key_Down: next = qMin(int(rows_.size()) - 1, current + 1); break;
    case Qt::Key_Space: next = (current + 1) % rows_.size(); break;
    default: QWidget::keyPressEvent(event); return;
    }
    service.setMode(rows_[next].mode);
}

void PreviewModeToggle::focusInEvent(QFocusEvent* event)
{
    QWidget::focusInEvent(event);
    update();
}

void PreviewModeToggle::focusOutEvent(QFocusEvent* event)
{
    QWidget::focusOutEvent(event);
    update();
}

void PreviewModeToggle::leaveEvent(QEvent*)
{
    hoveredRow_ = -1;
    update();
}

void PreviewModeToggle::refresh()
{
    const PreviewMediaMode current = PreviewMediaModeService::instance().mode();
    for (const auto& row : rows_)
        if (row.mode == current)
            setAccessibleDescription(row.label);
    update();
}

}
