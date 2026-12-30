#include "TimelineLaneCell.h"

#include "Core/FontManager.h"
#include "Core/ItemTypeIcons.h"
#include "Core/QtControlSkin.h"
#include "Core/ThemeManager.h"

#include <QFocusEvent>
#include <QFontMetrics>
#include <QPainter>

#include <algorithm>

namespace harken::studio {

TimelineLaneLayout layoutTimelineLane(const QRect& area, const QRect& shown, bool conditioned)
{
    const auto theme = ThemeManager::instance().snapshot();
    const auto& metrics = theme->ui.metrics;
    const int border = metrics.borderWidth;
    const int icon = metrics.iconExtent;
    const int handle = metrics.table.compactColumnWidth;
    const int line = QtControlSkin(theme).fieldHeight();
    const int detail = QFontMetrics(FontManager::instance().getFont(FontRole::Caption)).height();
    const int height = area.height() - border;
    const int padding = std::clamp((area.width() - handle - icon) / 2, 0, metrics.table.cellPaddingX);
    const int left = area.left() + handle + padding;
    const int width = area.right() + 1 - padding - left;
    const int indent = icon + metrics.layout.controlGap;
    const bool detailed = conditioned && width >= icon * 2 && height >= line + detail;
    const int top = std::min(shown.top(), area.top() + height - line - (detailed ? detail : 0));

    TimelineLaneLayout layout;
    layout.handle = QRect(area.left(), shown.top(), handle - border, shown.height());
    layout.icon = QRect(left, top + (line - icon) / 2, icon, icon);
    layout.name = QRect(left + indent, top, std::max(0, width - indent), line);
    if (detailed) layout.condition = QRect(left, top + line, width, detail);
    return layout;
}

void paintTimelineLane(QPainter& painter, const QRect& area, const TimelineLaneLayout& layout,
                       const QIcon& icon, const QString& name, bool divided)
{
    const auto theme = ThemeManager::instance().snapshot();
    const QColor& line = theme->domains.timeline.border;
    const int border = theme->ui.metrics.borderWidth;
    painter.fillRect(area.left(), area.bottom() + 1 - border, area.width(), border, line);
    painter.fillRect(layout.handle.right() + 1, area.top(), border, area.height(), line);
    if (divided) painter.fillRect(area.right() + 1 - border, area.top(), border, area.height(), line);
    QtControlSkin(theme).paintDragHandle(painter, layout.handle);
    icon.paint(&painter, layout.icon);
    painter.setFont(FontManager::instance().getFont(FontRole::Body));
    painter.setPen(theme->ui.colors.textPrimary);
    painter.drawText(layout.name.adjusted(0, 0, 0, -border), Qt::AlignLeft | Qt::AlignVCenter,
                     painter.fontMetrics().elidedText(name, Qt::ElideRight, layout.name.width()));
}

TimelineLaneCell::TimelineLaneCell(const QUuid& guid, QWidget* parent)
    : QWidget(parent)
    , guid_(guid)
    , handle_(new QWidget(this))
{
    setObjectName(QStringLiteral("timelineLane"));
    setFocusPolicy(Qt::TabFocus);
    handle_->setCursor(Qt::SizeVerCursor);
}

void TimelineLaneCell::display(const TimelineLane& lane, bool divided)
{
    icon_ = iconForItem(*lane.item);
    name_ = lane.name;
    condition_ = lane.condition;
    used_ = lane.used;
    divided_ = divided;
    setAccessibleName(name_);
    setToolTip(condition_.isEmpty() ? name_ : name_ + QLatin1Char('\n')
        + (used_ ? tr("Plays: %1").arg(condition_)
                 : tr("Not used: no row of the Container plays this part.")));
    place(geometry());
}

void TimelineLaneCell::place(const QRect& area)
{
    setGeometry(area);
    const QRect shown = visibleRegion().boundingRect();
    layout_ = layoutTimelineLane(rect(), shown.isEmpty() ? rect() : shown, !condition_.isEmpty());
    handle_->setGeometry(0, 0, layout_.handle.width(), height());
    update();
}

void TimelineLaneCell::setState(State state, bool on)
{
    if (states_.testFlag(state) == on) return;
    states_.setFlag(state, on);
    update();
}

bool TimelineLaneCell::isOnHandle(const QPoint& point) const
{
    return handle_->geometry().contains(point);
}

void TimelineLaneCell::focusInEvent(QFocusEvent* event)
{
    if (event->reason() == Qt::TabFocusReason || event->reason() == Qt::BacktabFocusReason) framed_ = true;
    emit focused();
    QWidget::focusInEvent(event);
}

void TimelineLaneCell::mousePressEvent(QMouseEvent* event)
{
    framed_ = false;
    update();
    QWidget::mousePressEvent(event);
}

void TimelineLaneCell::paintEvent(QPaintEvent*)
{
    const auto theme = ThemeManager::instance().snapshot();
    const auto& colors = theme->ui.colors;
    const int border = theme->ui.metrics.borderWidth;
    QPainter painter(this);
    painter.fillRect(rect(), theme->domains.timeline.trackHeaderBackground);
    if (states_.testFlag(State::Selected)) painter.fillRect(rect(), theme->domains.timeline.trackSelected);
    if (states_.testFlag(State::DropTarget)) painter.fillRect(rect(), colors.dropTargetOverlay);
    paintTimelineLane(painter, rect(), layout_, icon_, name_, divided_);
    if (!layout_.condition.isEmpty()) {
        painter.setFont(FontManager::instance().getFont(FontRole::Caption));
        painter.setPen(used_ ? colors.textSecondary : colors.warning);
        painter.drawText(layout_.condition, Qt::AlignLeft | Qt::AlignVCenter,
            painter.fontMetrics().elidedText(condition_, Qt::ElideRight, layout_.condition.width()));
    }
    if (states_.testFlag(State::Lifted))
        painter.fillRect(0, 0, width(), border, theme->domains.timeline.border);
    if (hasFocus() && framed_) {
        painter.setPen(QPen(colors.activated, border));
        painter.drawRect(rect().adjusted(0, 0, -border, -border));
    }
}

}
