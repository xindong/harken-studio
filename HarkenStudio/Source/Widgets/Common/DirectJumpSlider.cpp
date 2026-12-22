#include "DirectJumpSlider.h"

#include "Core/ThemeManager.h"

#include <QLinearGradient>
#include <QMouseEvent>
#include <QPainter>
#include <QStyle>
#include <QStyleOptionSlider>

#include <algorithm>

namespace harken::studio {

DirectJumpSlider::DirectJumpSlider(Qt::Orientation orientation, QWidget* parent)
    : QSlider(orientation, parent)
{
}

QRect DirectJumpSlider::handleRect() const
{
    QStyleOptionSlider option;
    initStyleOption(&option);
    return style()->subControlRect(QStyle::CC_Slider, &option, QStyle::SC_SliderHandle, this);
}

void DirectJumpSlider::setFillOrigin(int origin)
{
    if (fillOrigin_ == origin)
        return;
    fillOrigin_ = origin;
    update();
}

bool DirectJumpSlider::event(QEvent* event)
{
    switch (event->type())
    {
        case QEvent::UngrabMouse:
        case QEvent::Hide:
        case QEvent::WindowDeactivate:
            if (directDrag_)
            {
                directDrag_ = false;
                setSliderDown(false);
            }
            break;
        default:
            break;
    }
    return QSlider::event(event);
}

void DirectJumpSlider::paintEvent(QPaintEvent*)
{
    QPainter painter(this);
    QStyleOptionSlider option;
    initStyleOption(&option);
    option.subControls = QStyle::SC_SliderGroove;
    style()->drawComplexControl(QStyle::CC_Slider, &option, &painter, this);

    const int origin = std::clamp(fillOrigin_, minimum(), maximum());
    if (option.sliderPosition != origin)
    {
        const QRect groove = style()->subControlRect(
            QStyle::CC_Slider, &option, QStyle::SC_SliderGroove, this);
        const QRect handle = style()->subControlRect(
            QStyle::CC_Slider, &option, QStyle::SC_SliderHandle, this);
        const bool horizontal = orientation() == Qt::Horizontal;
        const int handleLength = horizontal ? handle.width() : handle.height();
        const int span = (horizontal ? groove.width() : groove.height()) - handleLength;
        const int start = horizontal ? groove.left() : groove.top();
        const int offset = QStyle::sliderPositionFromValue(minimum(), maximum(), origin, span, option.upsideDown);
        // The handle center stops short of the groove ends; a fill from an end still covers the edge.
        const int from = offset <= 0 ? start
            : offset >= span ? (horizontal ? groove.right() : groove.bottom())
            : start + handleLength / 2 + offset;
        const int to = horizontal ? handle.center().x() : handle.center().y();
        const QRect fill = horizontal
            ? QRect(QPoint(std::min(from, to), groove.top()), QPoint(std::max(from, to), groove.bottom()))
            : QRect(QPoint(groove.left(), std::min(from, to)), QPoint(groove.right(), std::max(from, to)));
        const auto& colors = ThemeManager::instance().colors();
        const auto tone = [&](const QColor& color) { return isEnabled() ? color : colors.disabled(color); };
        QLinearGradient gradient(horizontal ? QPointF(from, 0) : QPointF(0, from),
                                 horizontal ? QPointF(to, 0) : QPointF(0, to));
        gradient.setColorAt(0, tone(colors.sliderFillStart));
        gradient.setColorAt(1, tone(colors.sliderFill));
        painter.fillRect(fill, gradient);
    }

    option.subControls = QStyle::SC_SliderHandle;
    style()->drawComplexControl(QStyle::CC_Slider, &option, &painter, this);
}

void DirectJumpSlider::mousePressEvent(QMouseEvent* event)
{
    if (event->button() != Qt::LeftButton
        || (event->buttons() ^ event->button())
        || minimum() == maximum())
    {
        QSlider::mousePressEvent(event);
        return;
    }

    const QRect handle = handleRect();
    if (handle.contains(event->position().toPoint()))
    {
        QSlider::mousePressEvent(event);
        return;
    }

    directDrag_ = true;
    dragOffset_ = orientation() == Qt::Horizontal
        ? handle.center().x() - handle.left()
        : handle.center().y() - handle.top();
    event->accept();
    setSliderDown(true);
    setSliderPosition(positionFromPoint(event->position()));
}

void DirectJumpSlider::mouseMoveEvent(QMouseEvent* event)
{
    if (!directDrag_)
    {
        QSlider::mouseMoveEvent(event);
        return;
    }

    if (!(event->buttons() & Qt::LeftButton))
    {
        directDrag_ = false;
        setSliderDown(false);
        event->ignore();
        return;
    }

    setSliderPosition(positionFromPoint(event->position()));
    event->accept();
}

void DirectJumpSlider::mouseReleaseEvent(QMouseEvent* event)
{
    if (!directDrag_ || event->button() != Qt::LeftButton)
    {
        QSlider::mouseReleaseEvent(event);
        return;
    }

    directDrag_ = false;
    setSliderPosition(positionFromPoint(event->position()));
    setSliderDown(false);
    event->accept();
}

int DirectJumpSlider::positionFromPoint(const QPointF& point) const
{
    QStyleOptionSlider option;
    initStyleOption(&option);
    const QRect groove = style()->subControlRect(
        QStyle::CC_Slider, &option, QStyle::SC_SliderGroove, this);
    const QRect handle = style()->subControlRect(
        QStyle::CC_Slider, &option, QStyle::SC_SliderHandle, this);

    const bool horizontal = orientation() == Qt::Horizontal;
    const int sliderMin = horizontal ? groove.left() : groove.top();
    const int sliderMax = horizontal
        ? groove.right() - handle.width() + 1
        : groove.bottom() - handle.height() + 1;
    const int coordinate = qRound(horizontal ? point.x() : point.y());
    return QStyle::sliderValueFromPosition(
        minimum(), maximum(), coordinate - dragOffset_ - sliderMin,
        sliderMax - sliderMin, option.upsideDown);
}

}
