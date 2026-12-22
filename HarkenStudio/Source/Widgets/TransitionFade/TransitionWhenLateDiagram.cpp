#include "TransitionWhenLateDiagram.h"
#include "TransitionFadePath.h"
#include "TransitionText.h"

#include "Core/FontManager.h"
#include "Core/ThemeManager.h"
#include "Core/ToolTip.h"

#include <QHelpEvent>
#include <QMouseEvent>
#include <QPainter>

#include <algorithm>
#include <array>

namespace harken::studio {
namespace {

constexpr std::array kValues{TransitionWhenLate::Postpone, TransitionWhenLate::StayOnTime};
constexpr double kSpan = 1.7;
constexpr double kChange = 0.35;
constexpr double kWantedSync = 0.8;
constexpr double kLaterSync = 1.25;
constexpr double kLead = 0.75;
constexpr qreal kUnselectedOpacity = 0.45;
constexpr qreal kPlayingOpacity = 0.55;

QColor faded(QColor color, qreal opacity)
{
    color.setAlphaF(float(color.alphaF() * opacity));
    return color;
}

}

TransitionWhenLateDiagram::TransitionWhenLateDiagram(QWidget* parent)
    : QWidget(parent)
{
    setObjectName(QStringLiteral("transitionWhenLateDiagram"));
    setMouseTracking(true);
    setCursor(Qt::PointingHandCursor);
    setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    connect(&ThemeManager::instance(), &ThemeManager::appearanceChanged, this, [this] {
        updateGeometry();
        update();
    });
}

void TransitionWhenLateDiagram::setValue(TransitionWhenLate value)
{
    value_ = value;
    update();
}

QSize TransitionWhenLateDiagram::sizeHint() const
{
    const auto& metrics = ThemeManager::instance().metrics();
    const QFontMetrics caption(FontManager::instance().getFont(FontRole::Caption), this);
    return {metrics.panel.preferredWidth,
            caption.height() + metrics.layout.rowHeight * 2 + metrics.layout.controlGap * 4};
}

QSize TransitionWhenLateDiagram::minimumSizeHint() const
{
    return {0, sizeHint().height()};
}

QRect TransitionWhenLateDiagram::panelRect(TransitionWhenLate value) const
{
    const int half = width() / 2;
    return value == TransitionWhenLate::Postpone ? QRect(0, 0, half, height())
                                                 : QRect(half, 0, width() - half, height());
}

std::optional<TransitionWhenLate> TransitionWhenLateDiagram::panelAt(const QPoint& position) const
{
    for (const TransitionWhenLate value : kValues)
        if (panelRect(value).contains(position)) return value;
    return std::nullopt;
}

void TransitionWhenLateDiagram::paintPanel(QPainter& painter, TransitionWhenLate value) const
{
    const auto theme = ThemeManager::instance().snapshot();
    const auto& colors = theme->ui.colors;
    const auto& metrics = theme->ui.metrics;
    const auto& timeline = theme->domains.timeline;
    const QRect panel = panelRect(value);
    painter.save();
    painter.setClipRect(panel);
    painter.fillRect(panel, colors.trackBackground);
    if (hovered_ == value) painter.fillRect(panel, colors.hoverOverlay);
    painter.setPen(QPen(colors.borderSecondary, metrics.borderWidth));
    painter.drawRect(panel.adjusted(value == TransitionWhenLate::Postpone ? 0 : -metrics.borderWidth,
                                    -metrics.borderWidth, -metrics.borderWidth, -metrics.borderWidth));
    if (value != value_) painter.setOpacity(kUnselectedOpacity);

    painter.setFont(FontManager::instance().getFont(FontRole::Caption));
    const QFontMetrics caption = painter.fontMetrics();
    const int gap = metrics.layout.controlGap;
    const QRect inner = panel.adjusted(gap * 2, gap, -gap * 2, -gap);
    const QRect labels(inner.left(), inner.top(), inner.width(), caption.height());
    const QRectF lanes(inner.left(), labels.bottom() + 1 + gap, inner.width(),
                       inner.bottom() - labels.bottom() - gap);
    const auto x = [&](double time) { return lanes.left() + time / kSpan * lanes.width(); };
    const qreal laneHeight = (lanes.height() - gap) / 2.0;
    const QRectF source(lanes.left(), lanes.top(), lanes.width(), laneHeight);
    const QRectF target(lanes.left(), lanes.bottom() - laneHeight, lanes.width(), laneHeight);
    const bool postponed = value == TransitionWhenLate::Postpone;
    const double sync = postponed ? kLaterSync : kWantedSync;
    const double lead = postponed ? kLead : kWantedSync - kChange;

    painter.fillRect(QRectF(source.topLeft(), QPointF(x(sync), source.bottom())), faded(timeline.clip, kPlayingOpacity));
    TransitionFadeDef fade = canonicalTransitionFade(float(lead));
    fade.offsetSeconds = float(sync - lead);
    const auto map = [&](double seconds, double gain) {
        return QPointF(x(seconds), target.bottom() - gain * target.height());
    };
    const QPainterPath curve = transitionFadePath(fade, TransitionFadeSide::In, sync - lead, kSpan, map);
    QPainterPath body = curve;
    body.lineTo(map(kSpan, 0.0));
    body.closeSubpath();
    painter.setRenderHint(QPainter::Antialiasing);
    painter.fillPath(body, faded(timeline.clip, kPlayingOpacity));
    painter.setPen(QPen(theme->domains.curve.colors.gridFade, theme->domains.curve.metrics.curveLineWidth));
    painter.setBrush(Qt::NoBrush);
    painter.drawPath(curve);
    painter.setRenderHint(QPainter::Antialiasing, false);

    const auto line = [&](double time, const QColor& color, Qt::PenStyle style) {
        painter.setPen(QPen(color, metrics.borderWidth, style));
        painter.drawLine(QPointF(x(time), lanes.top()), QPointF(x(time), lanes.bottom()));
    };
    line(kChange, colors.textSecondary, Qt::DotLine);
    if (postponed) line(kWantedSync, timeline.transition, Qt::DashLine);
    line(sync, timeline.transition, Qt::SolidLine);
    if (postponed) {
        const qreal y = source.center().y();
        const qreal head = metrics.spacingXSmall;
        const QPointF tip(x(sync) - metrics.layout.tightGap, y);
        painter.setRenderHint(QPainter::Antialiasing);
        painter.drawLine(QPointF(x(kWantedSync) + metrics.layout.tightGap, y), tip);
        painter.drawLine(tip, tip + QPointF(-head, -head));
        painter.drawLine(tip, tip + QPointF(-head, head));
        painter.setRenderHint(QPainter::Antialiasing, false);
    }

    const auto label = [&](double time, const QString& text, const QColor& color, int minimumLeft) {
        const int textWidth = caption.horizontalAdvance(text);
        const int left = std::clamp(int(x(time)) - textWidth / 2, minimumLeft,
                                    std::max(minimumLeft, labels.right() + 1 - textWidth));
        painter.setPen(color);
        painter.drawText(QRect(left, labels.top(), labels.right() + 1 - left, labels.height()),
                         Qt::AlignLeft | Qt::AlignVCenter,
                         caption.elidedText(text, Qt::ElideRight, labels.right() + 1 - left));
        return left + textWidth + gap * 2;
    };
    const int next = label(kChange, tr("Change"), colors.textSecondary, labels.left());
    label(sync, tr("Sync Point"), timeline.transition, next);
    painter.restore();
}

void TransitionWhenLateDiagram::paintEvent(QPaintEvent*)
{
    QPainter painter(this);
    for (const TransitionWhenLate value : kValues) paintPanel(painter, value);
}

void TransitionWhenLateDiagram::mousePressEvent(QMouseEvent* event)
{
    const auto value = panelAt(event->pos());
    if (event->button() == Qt::LeftButton && value) emit picked(*value);
    else QWidget::mousePressEvent(event);
}

void TransitionWhenLateDiagram::mouseMoveEvent(QMouseEvent* event)
{
    const auto value = panelAt(event->pos());
    if (hovered_ == value) return;
    hovered_ = value;
    update();
}

void TransitionWhenLateDiagram::leaveEvent(QEvent* event)
{
    hovered_.reset();
    update();
    QWidget::leaveEvent(event);
}

bool TransitionWhenLateDiagram::event(QEvent* event)
{
    if (event->type() != QEvent::ToolTip) return QWidget::event(event);
    const auto* help = static_cast<QHelpEvent*>(event);
    if (const auto value = panelAt(help->pos()))
        ToolTip::showText(help->globalPos(), TransitionText::description(*value), this, panelRect(*value));
    return true;
}

}
