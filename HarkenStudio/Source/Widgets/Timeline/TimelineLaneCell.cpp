#include "TimelineLaneCell.h"

#include "TimelineRenderer.h"
#include "Core/FontManager.h"
#include "Core/ItemTypeIcons.h"
#include "Core/QtControlSkin.h"
#include "Core/ThemeManager.h"

#include <QFocusEvent>
#include <QFontMetrics>
#include <QPainter>
#include <QStyle>

#include <algorithm>

namespace harken::studio {
namespace {

struct FaceLayout
{
    QRect handle;
    QRect icon;
    QRect name;
    QRect condition;
    QFont font;
};

FaceLayout layoutOf(const QRect& area, const QRect& shown, const TimelineLaneFace& face)
{
    const auto& metrics = ThemeManager::instance().metrics();
    const auto& fonts = FontManager::instance();
    const int icon = metrics.iconExtent;
    const int handle = metrics.table.compactColumnWidth;
    const int padding = std::min(metrics.table.cellPaddingX, (area.width() - handle - icon) / 2);
    const int left = area.left() + handle + padding + icon + metrics.layout.controlGap;
    const int width = area.right() + 1 - padding - left;
    const int detail = QFontMetrics(fonts.getFont(FontRole::Caption)).height();
    const int height = area.height() - metrics.borderWidth;
    const int line = std::min(height, TimelineRenderer::clipTitleHeight(metrics));
    const bool conditioned = !face.condition.isEmpty() && width >= icon && height >= line + detail;
    const int top = std::min(shown.top(), area.top() + height - line - (conditioned ? detail : 0));

    FaceLayout layout;
    layout.font = fonts.getFont(face.compact ? FontRole::Caption : FontRole::Body);
    layout.handle = QRect(area.left(), shown.top(), handle - metrics.borderWidth, shown.height());
    layout.icon = QRect(area.left() + handle + padding, top + (line - icon) / 2, icon, icon);
    layout.name = QRect(left, top, width >= icon ? width : 0, line);
    if (conditioned) layout.condition = QRect(left, top + line, width, detail);
    return layout;
}

QString elided(const QFont& font, const QString& text, int width)
{
    return QFontMetrics(font).elidedText(text, Qt::ElideRight, width);
}

}

void paintTimelineLaneFace(QPainter& painter, const QRect& area, const QRect& shown,
                           const TimelineLaneFace& face, bool named)
{
    const auto theme = ThemeManager::instance().snapshot();
    const auto& colors = theme->ui.colors;
    const QColor& line = theme->domains.timeline.border;
    const int border = theme->ui.metrics.borderWidth;
    const FaceLayout layout = layoutOf(area, shown, face);
    painter.fillRect(area.left(), area.bottom() + 1 - border, area.width(), border, line);
    painter.fillRect(layout.handle.right() + 1, area.top(), border, area.height(), line);
    if (face.divided) painter.fillRect(area.right() + 1 - border, area.top(), border, area.height(), line);
    QtControlSkin(theme).paintDragHandle(painter, layout.handle);
    face.icon.paint(&painter, layout.icon);
    if (named) {
        painter.setFont(layout.font);
        painter.setPen(colors.textPrimary);
        painter.drawText(layout.name, Qt::AlignLeft | Qt::AlignVCenter,
                         elided(layout.font, face.name, layout.name.width()));
    }
    if (layout.condition.isEmpty()) return;
    painter.setFont(FontManager::instance().getFont(FontRole::Caption));
    painter.setPen(face.used ? colors.textSecondary : colors.warning);
    painter.drawText(layout.condition, Qt::AlignLeft | Qt::AlignVCenter,
                     elided(painter.font(), face.condition, layout.condition.width()));
}

TimelineLaneCell::TimelineLaneCell(const QUuid& guid, QWidget* parent)
    : QWidget(parent)
    , guid_(guid)
    , handle_(new QWidget(this))
{
    setObjectName(QStringLiteral("timelineLane"));
    setFocusPolicy(Qt::StrongFocus);
    handle_->setCursor(Qt::SizeVerCursor);
}

void TimelineLaneCell::display(const TimelineLane& lane, bool divided)
{
    face_ = {iconForItem(*lane.item), lane.name, lane.condition, lane.used, divided, face_.compact};
    setAccessibleName(lane.name);
    setToolTip(lane.condition.isEmpty() ? lane.name : lane.name + QLatin1Char('\n')
        + (lane.used ? tr("Plays: %1").arg(lane.condition)
                     : tr("Not used: no row of the Container plays this part.")));
    update();
}

void TimelineLaneCell::place(const QRect& area, bool compact)
{
    face_.compact = compact;
    setGeometry(area);
    update();
}

void TimelineLaneCell::setState(State state, bool on)
{
    if (states_.testFlag(state) == on) return;
    states_.setFlag(state, on);
    update();
}

QRect TimelineLaneCell::shownRect() const
{
    const QRect shown = visibleRegion().boundingRect();
    return shown.isEmpty() ? rect() : QRect(0, shown.top(), width(), shown.height());
}

QRect TimelineLaneCell::nameRect() const
{
    return layoutOf(rect(), shownRect(), face_).name;
}

bool TimelineLaneCell::isOnHandle(const QPoint& point) const
{
    return handle_->geometry().contains(point);
}

bool TimelineLaneCell::isOnName(const QPoint& point) const
{
    const FaceLayout layout = layoutOf(rect(), shownRect(), face_);
    const QSize text = QFontMetrics(layout.font).size(Qt::TextSingleLine,
        elided(layout.font, face_.name, layout.name.width()));
    return QStyle::alignedRect(Qt::LeftToRight, Qt::AlignLeft | Qt::AlignVCenter, text, layout.name).contains(point);
}

void TimelineLaneCell::paintEvent(QPaintEvent*)
{
    const auto theme = ThemeManager::instance().snapshot();
    QPainter painter(this);
    painter.fillRect(rect(), theme->domains.timeline.trackHeaderBackground);
    if (states_.testFlag(State::Selected)) QtControlSkin(theme).paintTableCellSelection(painter, rect());
    if (states_.testFlag(State::DropTarget)) painter.fillRect(rect(), theme->ui.colors.dropTargetOverlay);
    paintTimelineLaneFace(painter, rect(), shownRect(), face_, !states_.testFlag(State::Renaming));
    if (states_.testFlag(State::Lifted))
        painter.fillRect(0, 0, width(), theme->ui.metrics.borderWidth, theme->domains.timeline.border);
}

void TimelineLaneCell::resizeEvent(QResizeEvent*)
{
    handle_->setGeometry(0, 0, ThemeManager::instance().metrics().table.compactColumnWidth, height());
}

void TimelineLaneCell::focusInEvent(QFocusEvent* event)
{
    QWidget::focusInEvent(event);
    if (event->reason() == Qt::TabFocusReason || event->reason() == Qt::BacktabFocusReason) emit tabbedInto();
}

}
