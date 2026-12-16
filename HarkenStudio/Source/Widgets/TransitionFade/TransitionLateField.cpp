#include "TransitionLateField.h"

#include "Core/CurveSemantics.h"
#include "Core/FontManager.h"
#include "Core/ThemeManager.h"
#include "Core/ToolTip.h"

#include <QHelpEvent>
#include <QMouseEvent>
#include <QPainter>
#include <QPainterPath>

#include <algorithm>
#include <functional>

namespace harken::studio {

TransitionLateField::TransitionLateField(QWidget* parent)
    : QWidget(parent)
{
    setObjectName(QStringLiteral("transitionLateField"));
    setMouseTracking(true);
    setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    connect(&ThemeManager::instance(), &ThemeManager::appearanceChanged, this, [this] {
        updateGeometry();
        update();
    });
}

void TransitionLateField::setPreview(const TransitionPreview& preview)
{
    preview_ = preview;
    setCursor(preview_.effective.lateStart.editable() ? Qt::PointingHandCursor : Qt::ArrowCursor);
    update();
}

QSize TransitionLateField::sizeHint() const
{
    const auto& metrics = ThemeManager::instance().metrics();
    const QFontMetrics body(FontManager::instance().getFont(FontRole::Body), this);
    return {metrics.timeline.laneHeight * 6, body.height() + metrics.timeline.laneHeight + 4 * metrics.spacingSmall};
}

QSize TransitionLateField::minimumSizeHint() const
{
    return {ThemeManager::instance().metrics().timeline.laneHeight * 3, sizeHint().height()};
}

QRect TransitionLateField::cardRect(int index) const
{
    const int gap = ThemeManager::instance().metrics().spacingSmall;
    const int cardWidth = (width() - gap) / 2;
    return {index * (cardWidth + gap), 0, cardWidth, height()};
}

int TransitionLateField::cardAt(const QPoint& position) const
{
    for (int index = 0; index < int(kOptions.size()); ++index)
        if (cardRect(index).contains(position))
            return index;
    return -1;
}

void TransitionLateField::paintCard(QPainter& painter, const ThemeSnapshot& theme, int index) const
{
    const auto& colors = theme.ui.colors;
    const auto& metrics = theme.ui.metrics;
    const auto& timeline = theme.domains.timeline;
    const TransitionLateStart option = kOptions[index];
    const bool applies = preview_.effective.lateStart.applies();
    const bool selected = applies && preview_.lateStart == option;
    const QRect card = cardRect(index).adjusted(0, 0, -1, -1);

    painter.save();
    painter.setRenderHint(QPainter::Antialiasing, false);
    painter.setPen(QPen(selected ? colors.activated : timeline.border, 1));
    painter.setBrush(hovered_ == index && applies ? timeline.trackHeaderBackground : timeline.trackBackground);
    painter.drawRect(card);
    if (selected)
        painter.drawRect(card.adjusted(1, 1, -1, -1));

    const QRect inner = card.adjusted(metrics.spacingSmall, metrics.spacingSmall,
                                      -metrics.spacingSmall, -metrics.spacingSmall);
    painter.setFont(FontManager::instance().getFont(FontRole::Body));
    const int titleHeight = painter.fontMetrics().height();
    painter.setPen(applies ? colors.textPrimary : colors.disabled(colors.textPrimary));
    painter.drawText(QRect(inner.left(), inner.top(), inner.width(), titleHeight), Qt::AlignLeft | Qt::AlignVCenter,
                     option == TransitionLateStart::Postpone ? tr("Postpone") : tr("Stay on Time"));

    const QRect plot = inner.adjusted(0, titleHeight + metrics.spacingXSmall, 0, 0);
    painter.setFont(FontManager::instance().getFont(FontRole::Caption));
    if (!applies || preview_.leadSeconds() <= 0.0) {
        painter.setPen(colors.textSecondary);
        painter.drawText(plot, Qt::AlignCenter | Qt::TextWordWrap, !applies ? tr("Not used by this rule")
            : tr("Nothing has to start early here, so it is never late"));
        painter.restore();
        return;
    }

    painter.setClipRect(plot.adjusted(0, 0, 1, 1));
    const int captionHeight = painter.fontMetrics().height();
    const QRect lanes = plot.adjusted(0, captionHeight, 0, 0);
    const double lead = lanes.width() * 0.44;
    const double arrival = lanes.left() + lanes.width() * 0.16;
    const double wanted = arrival + lead / 2.0;
    const bool postponed = option == TransitionLateStart::Postpone;
    const double sync = postponed ? arrival + lead : wanted;
    const QRectF upper(lanes.left(), lanes.top(), lanes.width(), lanes.height() / 2.0 - 1);
    const QRectF lower(lanes.left(), lanes.top() + lanes.height() / 2.0 + 1, lanes.width(), lanes.height() / 2.0 - 1);

    QColor source = preview_.source.color.isValid() ? preview_.source.color : timeline.clip;
    QColor target = preview_.target.color.isValid() ? preview_.target.color : timeline.clip;
    source.setAlphaF(0.35f);
    target.setAlphaF(0.35f);
    const double perSecond = lead / preview_.leadSeconds();
    const auto drawFade = [&](const QRectF& lane, const TransitionFadeDef& fade, double left, double right,
                              const std::function<double(double)>& progressAt, bool out) {
        QPainterPath path;
        constexpr int kSamples = 64;
        for (int step = 0; step <= kSamples; ++step) {
            const double x = left + (right - left) * step / kSamples;
            const double value = curveBezierValueAt(fade.curve, fade.handles,
                                                    float(std::clamp(progressAt(x), 0.0, 1.0)));
            const QPointF point(x, lane.bottom() - (out ? 1.0 - value : value) * lane.height());
            if (step == 0) path.moveTo(point);
            else path.lineTo(point);
        }
        painter.setRenderHint(QPainter::Antialiasing);
        painter.setBrush(Qt::NoBrush);
        painter.setPen(QPen(theme.domains.curve.colors.gridFade, theme.domains.curve.metrics.curveLineWidth));
        painter.drawPath(path);
        painter.setRenderHint(QPainter::Antialiasing, false);
    };
    if (preview_.source.kind != TransitionPreviewClip::Kind::None) {
        const double duration = preview_.fadeOut.durationSeconds * perSecond;
        const double start = std::max(arrival, sync + preview_.fadeOut.offsetSeconds * perSecond);
        const double end = duration > 0.0 ? std::max(sync, std::min(start + duration, upper.right())) : sync;
        painter.fillRect(QRectF(upper.left(), upper.top(), end - upper.left(), upper.height()), source);
        if (duration > 0.0)
            drawFade(upper, preview_.fadeOut, upper.left(), end,
                     [&](double x) { return (x - start) / duration; }, true);
    }
    painter.fillRect(QRectF(sync, lower.top(), lower.right() - sync, lower.height()), target);

    const bool fading = preview_.fadeIn.durationSeconds > 0.0f;
    const bool pickup = !preview_.target.midBody;
    if (pickup) {
        QColor entry = timeline.entry;
        entry.setAlphaF(0.45f);
        painter.fillRect(QRectF(arrival, lower.top(), sync - arrival, lower.height()), entry);
    } else {
        painter.fillRect(QRectF(arrival, lower.top(), sync - arrival, lower.height()), target);
    }
    if (fading) {
        const double leadSeconds = preview_.leadSeconds();
        drawFade(lower, preview_.fadeIn, arrival, lower.right(), [&](double x) {
            const double time = x < sync ? -leadSeconds * (sync - x) / (sync - arrival) : (x - sync) / perSecond;
            return (time - preview_.fadeIn.offsetSeconds) / preview_.fadeIn.durationSeconds;
        }, false);
    }

    const auto mark = [&](double x, const QColor& color, Qt::PenStyle style, const QString& text, Qt::Alignment side) {
        painter.setPen(QPen(color, 1, style));
        painter.drawLine(QPointF(x, lanes.top()), QPointF(x, lanes.bottom()));
        painter.setPen(color);
        const QRectF label = side == Qt::AlignRight ? QRectF(plot.left(), plot.top(), x - plot.left() - 2, captionHeight)
                                                    : QRectF(x + 2, plot.top(), plot.right() - x - 2, captionHeight);
        painter.drawText(label, side | Qt::AlignVCenter,
                         painter.fontMetrics().elidedText(text, Qt::ElideRight, int(label.width())));
    };
    mark(arrival, colors.textSecondary, Qt::DotLine, tr("change"), Qt::AlignRight);
    if (postponed) {
        painter.setPen(QPen(colors.textSecondary, 1, Qt::DashLine));
        painter.drawLine(QPointF(wanted, lanes.top()), QPointF(wanted, lanes.bottom()));
    }
    mark(sync, colors.textPrimary, Qt::SolidLine, postponed ? tr("later sync point") : tr("sync point"), Qt::AlignLeft);
    painter.restore();
}

void TransitionLateField::paintEvent(QPaintEvent*)
{
    QPainter painter(this);
    const auto theme = ThemeManager::instance().snapshot();
    for (int index = 0; index < int(kOptions.size()); ++index)
        paintCard(painter, *theme, index);
}

void TransitionLateField::mousePressEvent(QMouseEvent* event)
{
    const int index = cardAt(event->position().toPoint());
    if (event->button() == Qt::LeftButton && index >= 0 && preview_.effective.lateStart.editable())
        emit picked(kOptions[index]);
    else
        QWidget::mousePressEvent(event);
}

void TransitionLateField::mouseMoveEvent(QMouseEvent* event)
{
    const int index = cardAt(event->position().toPoint());
    if (hovered_ == index) return;
    hovered_ = index;
    update();
}

void TransitionLateField::leaveEvent(QEvent* event)
{
    hovered_ = -1;
    update();
    QWidget::leaveEvent(event);
}

bool TransitionLateField::event(QEvent* event)
{
    if (event->type() == QEvent::ToolTip) {
        auto* help = static_cast<QHelpEvent*>(event);
        const int index = cardAt(help->pos());
        if (index < 0) return true;
        QString text = kOptions[index] == TransitionLateStart::Postpone
            ? tr("The sync point moves to the next one that leaves enough time, and the target plays everything it has before it.")
            : tr("The sync point stays. The fade-in is squeezed into the time left, and a pre-entry only plays its last part.");
        if (!preview_.effective.lateStart.applies())
            text = preview_.effective.lateStart.reason;
        ToolTip::showText(help->globalPos(), text, this);
        return true;
    }
    return QWidget::event(event);
}

}
