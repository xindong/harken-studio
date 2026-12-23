#include "TimelineArrivalPreview.h"

#include "Core/FontManager.h"
#include "Core/ThemeManager.h"

#include <QFontMetrics>
#include <QPainter>

#include <algorithm>

namespace harken::studio {

TimelineArrivalPreview::TimelineArrivalPreview(QWidget* parent)
    : QWidget(parent)
{
    setObjectName(QStringLiteral("timelineArrivalPreview"));
    setAttribute(Qt::WA_TransparentForMouseEvents);
    hide();
}

int TimelineArrivalPreview::rowHeight() const
{
    const auto& metrics = ThemeManager::instance().metrics();
    return std::max(metrics.table.rowHeight,
        QFontMetrics(FontManager::instance().getFont(FontRole::Body)).height() + metrics.table.cellPaddingY * 2);
}

void TimelineArrivalPreview::present(std::vector<TimelineArrivingPart> parts, int top, int numberWidth, int detailLeft)
{
    parts_ = std::move(parts);
    numberWidth_ = numberWidth;
    detailLeft_ = detailLeft;
    const QFontMetrics body(FontManager::instance().getFont(FontRole::Body));
    for (const TimelineArrivingPart& part : parts_)
        numberWidth_ = std::max(numberWidth_, body.horizontalAdvance(part.number)
            + ThemeManager::instance().metrics().table.cellPaddingX * 2);
    const int height = static_cast<int>(parts_.size()) * rowHeight();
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
    const QFont body = FontManager::instance().getFont(FontRole::Body);
    const QFont caption = FontManager::instance().getFont(FontRole::Caption);
    const QFontMetrics bodyMetrics(body);
    const int height = rowHeight();
    const int padding = metrics.table.cellPaddingX;
    QPainter painter(this);
    painter.fillRect(rect(), theme->domains.timeline.trackBackground);
    painter.fillRect(rect(), colors.dropTargetOverlay);
    int top = 0;
    for (const TimelineArrivingPart& part : parts_) {
        const QRect row(0, top, width(), height);
        painter.setFont(body);
        painter.setPen(colors.textSecondary);
        painter.drawText(QRect(0, top, numberWidth_, height), Qt::AlignCenter, part.number);
        int left = numberWidth_ + padding + part.depth * metrics.layout.indent;
        part.icon.paint(&painter, left, top + (height - metrics.iconExtent) / 2, metrics.iconExtent, metrics.iconExtent);
        left += metrics.iconExtent + metrics.layout.controlGap;
        painter.setPen(colors.textPrimary);
        painter.drawText(row.adjusted(left, 0, 0, 0), Qt::AlignLeft | Qt::AlignVCenter,
                         bodyMetrics.elidedText(part.name, Qt::ElideRight, detailLeft_ - left - padding));
        left = detailLeft_ + metrics.layout.panelPadding;
        painter.setFont(caption);
        painter.setPen(part.created ? colors.activated : colors.textSecondary);
        painter.drawText(row.adjusted(left, 0, 0, 0), Qt::AlignLeft | Qt::AlignVCenter,
                         painter.fontMetrics().elidedText(part.detail, Qt::ElideRight, width() - left - padding));
        top += height;
        painter.fillRect(0, top - metrics.borderWidth, width(), metrics.borderWidth, theme->domains.timeline.border);
    }
    painter.setPen(QPen(colors.activated, metrics.borderWidth));
    painter.drawRect(rect().adjusted(0, 0, -1, -1));
}

}
