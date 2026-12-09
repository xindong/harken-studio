#include "HighlightLineOverlay.h"

#include "Core/HighlightLine.h"
#include "Core/ThemeManager.h"

#include <QEvent>
#include <QPainter>

namespace harken::studio {

HighlightLineOverlay::HighlightLineOverlay(QWidget* parent, Qt::Orientation orientation)
    : QWidget(parent), orientation_(orientation)
{
    setAttribute(Qt::WA_TransparentForMouseEvents);
    setAttribute(Qt::WA_NoSystemBackground);
    setFocusPolicy(Qt::NoFocus);
    hide();
}

void HighlightLineOverlay::followEdge(Qt::Edge edge)
{
    edge_ = edge;
    parentWidget()->installEventFilter(this);
    sync();
}

void HighlightLineOverlay::bindProperty(const char* name)
{
    property_ = name;
    parentWidget()->installEventFilter(this);
    sync();
}

bool HighlightLineOverlay::eventFilter(QObject* watched, QEvent* event)
{
    if (watched == parentWidget()
        && (event->type() == QEvent::Resize || event->type() == QEvent::DynamicPropertyChange))
        sync();
    return false;
}

void HighlightLineOverlay::sync()
{
    const QRect host = parentWidget()->rect();
    if (edge_) {
        const int thickness = ThemeManager::instance().metrics().borderWidth;
        switch (*edge_) {
        case Qt::TopEdge: setGeometry(0, 0, host.width(), thickness); break;
        case Qt::BottomEdge: setGeometry(0, host.height() - thickness, host.width(), thickness); break;
        case Qt::LeftEdge: setGeometry(0, 0, thickness, host.height()); break;
        case Qt::RightEdge: setGeometry(host.width() - thickness, 0, thickness, host.height()); break;
        }
    }
    if (!property_.isEmpty())
        setVisible(parentWidget()->property(property_.constData()).toBool());
    if (isVisible())
        raise();
}

void HighlightLineOverlay::paintEvent(QPaintEvent*)
{
    const auto& colors = ThemeManager::instance().colors();
    QPainter painter(this);
    paintHighlightLine(painter, rect(), orientation_, colors.highlightFirst, colors.highlightSecond);
}

}
