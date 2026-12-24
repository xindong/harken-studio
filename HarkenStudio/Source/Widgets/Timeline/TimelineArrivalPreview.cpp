#include "TimelineArrivalPreview.h"

#include "TimelineLaneCell.h"
#include "Core/FontManager.h"
#include "Core/ThemeManager.h"

#include <QFontMetrics>
#include <QPainter>

#include <algorithm>

namespace harken::studio {
namespace {

int rowHeight()
{
    const auto& metrics = ThemeManager::instance().metrics();
    return std::max(metrics.table.rowHeight,
        QFontMetrics(FontManager::instance().getFont(FontRole::Body)).height() + metrics.table.cellPaddingY * 2);
}

}

TimelineArrivalPreview::TimelineArrivalPreview(QWidget* parent)
    : QWidget(parent)
{
    setObjectName(QStringLiteral("timelineArrivalPreview"));
    setAttribute(Qt::WA_TransparentForMouseEvents);
    hide();
}

void TimelineArrivalPreview::present(std::vector<TimelineArrivingPart> parts, const TimelineHeaderGrid& grid,
                                     int top, int laneLeft)
{
    parts_ = std::move(parts);
    spans_ = stackTimelineLanes(parts_, [height = rowHeight()](int) { return height; });
    grid_ = grid;
    laneLeft_ = std::max(laneLeft, grid.width);
    const int height = spans_.empty() ? 0 : spans_.back().bottom();
    const QRect visible = parentWidget()->visibleRegion().boundingRect();
    setGeometry(0, std::max(visible.top(), std::min(top, visible.bottom() + 1 - height)),
                parentWidget()->width(), height);
    setVisible(!parts_.empty());
    raise();
    update();
}

void TimelineArrivalPreview::paintEvent(QPaintEvent*)
{
    const auto theme = ThemeManager::instance().snapshot();
    const auto& colors = theme->ui.colors;
    const auto& metrics = theme->ui.metrics;
    const int border = metrics.borderWidth;
    QPainter painter(this);
    painter.fillRect(rect(), theme->domains.timeline.trackBackground);
    painter.fillRect(rect(), colors.dropTargetOverlay);
    for (int index = 0; index < std::ssize(parts_); ++index) {
        const TimelineArrivingPart& part = parts_[index];
        const bool divided = part.last > index;
        const QRect cell = grid_.cell(part.depth, divided, spans_[index]);
        const TimelineLaneLayout layout = layoutTimelineLane(cell, cell);
        paintTimelineLaneFrame(painter, cell, layout.handle, divided);
        painter.fillRect(layout.reference, colors.inputBorder);
        painter.fillRect(layout.reference.adjusted(border, border, -border, -border), colors.inputBackground);
        part.icon.paint(&painter, layout.icon);
        painter.setFont(FontManager::instance().getFont(FontRole::Body));
        painter.setPen(colors.textPrimary);
        painter.drawText(layout.name, Qt::AlignLeft | Qt::AlignVCenter,
                         painter.fontMetrics().elidedText(part.name, Qt::ElideRight, layout.name.width()));
        if (divided) continue;
        const QRect lane(laneLeft_, cell.top(), width() - laneLeft_, cell.height());
        painter.fillRect(lane.left(), lane.bottom() + 1 - border, lane.width(), border,
                         theme->domains.timeline.border);
        painter.setFont(FontManager::instance().getFont(FontRole::Caption));
        painter.setPen(colors.activated);
        painter.drawText(lane.adjusted(metrics.layout.panelPadding, 0, -metrics.table.cellPaddingX, 0),
                         Qt::AlignLeft | Qt::AlignVCenter, part.origin);
    }
    painter.setPen(QPen(colors.activated, border));
    painter.drawRect(rect().adjusted(0, 0, -1, -1));
}

}
