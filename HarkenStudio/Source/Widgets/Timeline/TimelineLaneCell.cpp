#include "TimelineLaneCell.h"

#include "Core/FontManager.h"
#include "Core/QtControlSkin.h"
#include "Core/ThemeManager.h"
#include "Widgets/Selector/ObjectRefWidget.h"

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
    const int field = QtControlSkin(theme).fieldHeight();
    const int detail = QFontMetrics(FontManager::instance().getFont(FontRole::Caption)).height();
    const int height = area.height() - border;
    const int padding = std::clamp((area.width() - handle - icon) / 2 - border, 0, metrics.table.cellPaddingX);
    const int inset = std::clamp((height - field) / 2, 0, metrics.table.cellPaddingY);
    const int left = area.left() + handle + padding;
    const int width = area.right() + 1 - padding - left;
    const int lead = border + std::clamp(width - border * 2 - icon, 0, metrics.spacingXSmall);
    const int indent = lead + icon + metrics.layout.controlGap;
    const int text = std::max(0, width - indent - border - metrics.spacingSmall);
    const bool detailed = conditioned && width >= icon * 2 && height >= inset + field + detail;
    const int top = std::min(shown.top(), area.top() + height - inset - field - (detailed ? detail : 0)) + inset;

    TimelineLaneLayout layout;
    layout.handle = QRect(area.left(), shown.top(), handle - border, shown.height());
    layout.reference = QRect(left, top, width, field);
    layout.icon = QRect(left + lead, top + (field - icon) / 2, icon, icon);
    layout.name = QRect(left + indent, top, text, field);
    if (detailed) layout.condition = QRect(left + lead, top + field, width - lead, detail);
    return layout;
}

void paintTimelineLaneFrame(QPainter& painter, const QRect& area, const QRect& handle, bool divided)
{
    const auto theme = ThemeManager::instance().snapshot();
    const QColor& line = theme->domains.timeline.border;
    const int border = theme->ui.metrics.borderWidth;
    painter.fillRect(area.left(), area.bottom() + 1 - border, area.width(), border, line);
    painter.fillRect(handle.right() + 1, area.top(), border, area.height(), line);
    if (divided) painter.fillRect(area.right() + 1 - border, area.top(), border, area.height(), line);
    QtControlSkin(theme).paintDragHandle(painter, handle);
}

TimelineLaneCell::TimelineLaneCell(const QUuid& guid, QWidget* parent)
    : QWidget(parent)
    , guid_(guid)
    , handle_(new QWidget(this))
    , reference_(new ObjectRefWidget(this))
{
    setObjectName(QStringLiteral("timelineLane"));
    setFocusPolicy(Qt::TabFocus);
    handle_->setCursor(Qt::SizeVerCursor);
    reference_->setCompact(true);
    reference_->setReadOnly(true);
    reference_->setCurrentGuid(guid);
}

void TimelineLaneCell::display(const TimelineLane& lane, bool divided)
{
    condition_ = lane.condition;
    used_ = lane.used;
    divided_ = divided;
    const QString plays = condition_.isEmpty() ? QString() : used_ ? tr("Plays: %1").arg(condition_)
        : tr("Not used: no row of the Container plays this part.");
    setAccessibleName(lane.name);
    setToolTip(plays);
    reference_->setSupplementalToolTip(plays);
    place(geometry());
}

void TimelineLaneCell::place(const QRect& area)
{
    setGeometry(area);
    const QRect shown = visibleRegion().boundingRect();
    layout_ = layoutTimelineLane(rect(), shown.isEmpty() ? rect() : shown, !condition_.isEmpty());
    handle_->setGeometry(0, 0, layout_.handle.width(), height());
    reference_->setGeometry(layout_.reference);
    update();
}

void TimelineLaneCell::setState(State state, bool on)
{
    if (states_.testFlag(state) == on) return;
    states_.setFlag(state, on);
    QtControlSkin::setSemanticProperty(reference_, "dropActive", states_.testFlag(State::DropTarget));
    update();
}

bool TimelineLaneCell::isOnHandle(const QPoint& point) const
{
    return handle_->geometry().contains(point);
}

void TimelineLaneCell::paintEvent(QPaintEvent*)
{
    const auto theme = ThemeManager::instance().snapshot();
    const auto& colors = theme->ui.colors;
    const int border = theme->ui.metrics.borderWidth;
    QPainter painter(this);
    painter.fillRect(rect(), theme->domains.timeline.trackHeaderBackground);
    if (states_.testFlag(State::DropTarget)) painter.fillRect(rect(), colors.dropTargetOverlay);
    paintTimelineLaneFrame(painter, rect(), layout_.handle, divided_);
    if (!layout_.condition.isEmpty()) {
        painter.setFont(FontManager::instance().getFont(FontRole::Caption));
        painter.setPen(used_ ? colors.textSecondary : colors.warning);
        painter.drawText(layout_.condition, Qt::AlignLeft | Qt::AlignVCenter,
            painter.fontMetrics().elidedText(condition_, Qt::ElideRight, layout_.condition.width()));
    }
    if (states_.testFlag(State::Lifted))
        painter.fillRect(0, 0, width(), border, theme->domains.timeline.border);
    if (hasFocus()) {
        painter.setPen(QPen(colors.activated, border));
        painter.drawRect(rect().adjusted(0, 0, -border, -border));
    }
}

}
