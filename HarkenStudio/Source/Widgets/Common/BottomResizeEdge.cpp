#include "BottomResizeEdge.h"

#include "Core/HighlightLine.h"
#include "Core/ThemeManager.h"

#include <QCursor>
#include <QMouseEvent>
#include <QPainter>
#include <algorithm>

namespace harken::studio {

BottomResizeEdge::BottomResizeEdge(QWidget* target, ThemeManager& theme, bool highlightOnHover)
    : QWidget(target), theme_(theme), highlightOnHover_(highlightOnHover)
{
    setCursor(Qt::SizeVerCursor);
    target->installEventFilter(this);
    theme_.bindMetrics(this, [this](const ThemeMetrics& metrics) {
        setFixedHeight(std::max(2, metrics.table.resizeHandleRadius) * 2);
        positionEdge();
    });
    if (highlightOnHover_)
        connect(&theme_, &ThemeManager::appearanceChanged, this, qOverload<>(&QWidget::update));
}

void BottomResizeEdge::setHeights(std::optional<int> initialHeight, int minimumHeight)
{
    minimumTargetHeight_ = minimumHeight;
    if (requestedBaseHeight_ > 0.0)
        emit heightRequested(std::max(qRound(requestedBaseHeight_ * theme_.snapshot()->uiScale), minimumHeight));
    else if (initialHeight)
        emit heightRequested(std::max(*initialHeight, minimumHeight));
    if (dragging_) {
        startGlobalY_ = QCursor::pos().y();
        startHeight_ = parentWidget()->height();
    }
}

void BottomResizeEdge::positionEdge()
{
    auto* target = parentWidget();
    setGeometry(0, target->height() - height(), target->width(), height());
    raise();
}

bool BottomResizeEdge::eventFilter(QObject* watched, QEvent* event)
{
    if (watched == parentWidget() && (event->type() == QEvent::Resize || event->type() == QEvent::Show))
        positionEdge();
    return QWidget::eventFilter(watched, event);
}

bool BottomResizeEdge::event(QEvent* event)
{
    switch (event->type()) {
    case QEvent::UngrabMouse:
    case QEvent::WindowDeactivate:
    case QEvent::Hide:
        finishDragging();
        break;
    case QEvent::Enter:
    case QEvent::Leave:
        if (highlightOnHover_) update();
        break;
    default:
        break;
    }
    return QWidget::event(event);
}

void BottomResizeEdge::mousePressEvent(QMouseEvent* event)
{
    if (event->button() != Qt::LeftButton) return;
    startGlobalY_ = event->globalPosition().y();
    startHeight_ = parentWidget()->height();
    dragging_ = true;
    grabMouse();
    event->accept();
}

void BottomResizeEdge::mouseMoveEvent(QMouseEvent* event)
{
    if (!dragging_) return;
    if (!(event->buttons() & Qt::LeftButton)) {
        finishDragging();
        return;
    }
    const int delta = qRound(event->globalPosition().y() - startGlobalY_);
    if (delta == 0 && requestedBaseHeight_ == 0.0) return;
    const int requested = std::max(minimumTargetHeight_, startHeight_ + delta);
    requestedBaseHeight_ = requested / theme_.snapshot()->uiScale;
    emit heightRequested(requested);
    event->accept();
}

void BottomResizeEdge::mouseReleaseEvent(QMouseEvent* event)
{
    if (!dragging_ || event->button() != Qt::LeftButton) return;
    finishDragging();
    event->accept();
}

void BottomResizeEdge::finishDragging()
{
    if (!dragging_) return;
    dragging_ = false;
    if (QWidget::mouseGrabber() == this) releaseMouse();
    if (highlightOnHover_) update();
}

void BottomResizeEdge::paintEvent(QPaintEvent*)
{
    if (!highlightOnHover_ || !isEnabled() || (!underMouse() && !dragging_)) return;
    const int borderWidth = theme_.metrics().borderWidth;
    QPainter painter(this);
    paintHighlightLine(painter, QRectF(0, height() - borderWidth, width(), borderWidth), Qt::Horizontal,
                       theme_.colors().highlightFirst, theme_.colors().highlightSecond);
}

}
