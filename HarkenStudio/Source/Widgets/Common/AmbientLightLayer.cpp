#include "AmbientLightLayer.h"

#include "Core/ThemeManager.h"

#include <QEvent>
#include <QPainter>
#include <QPaintEvent>
#include <QPointer>
#include <QRadialGradient>

namespace harken::studio {

namespace {

QList<QPointer<QWidget>>& excludedWidgets()
{
    static QList<QPointer<QWidget>> widgets;
    return widgets;
}

QRect visibleRect(const QWidget* widget, const QWidget* window)
{
    QRect rect(widget->mapTo(window, QPoint()), widget->size());
    for (auto* parent = widget->parentWidget(); parent && parent != window; parent = parent->parentWidget())
        rect &= QRect(parent->mapTo(window, QPoint()), parent->size());
    return rect;
}

}

AmbientLightLayer::AmbientLightLayer(QWidget* window)
    : QWidget(window)
{
    setAttribute(Qt::WA_TransparentForMouseEvents);
    setAttribute(Qt::WA_NoSystemBackground);
    setFocusPolicy(Qt::NoFocus);
    setGeometry(window->rect());
    window->installEventFilter(this);
    connect(&ThemeManager::instance(), &ThemeManager::appearanceChanged, this, [this] { update(); });
    raise();
    show();
}

void AmbientLightLayer::install(QWidget* window)
{
    new AmbientLightLayer(window);
}

void AmbientLightLayer::exclude(QWidget* widget)
{
    excludedWidgets().append(widget);
}

bool AmbientLightLayer::eventFilter(QObject* watched, QEvent* event)
{
    if (watched == parentWidget()) {
        if (event->type() == QEvent::Resize)
            setGeometry(parentWidget()->rect());
        else if (event->type() == QEvent::ChildAdded)
            raise();
    }
    return false;
}

void AmbientLightLayer::paintEvent(QPaintEvent* event)
{
    QRegion region = event->region();
    auto& excluded = excludedWidgets();
    excluded.removeAll(nullptr);
    for (const auto& widget : std::as_const(excluded))
        if (widget->isVisible() && widget->window() == window())
            region -= visibleRect(widget, parentWidget());
    if (region.isEmpty())
        return;

    const auto& theme = ThemeManager::instance();
    const bool light = theme.snapshot()->colorScheme == ThemeColorScheme::Light;
    const auto tone = [&](qreal falloff) {
        QColor color = theme.colors().bloom;
        color.setAlphaF(color.alphaF() * falloff);
        return color;
    };
    QRadialGradient glow(0.5, 1.08, 0.9);
    glow.setCoordinateMode(QGradient::ObjectBoundingMode);
    glow.setColorAt(0.0, tone(1.0));
    glow.setColorAt(0.3, tone(0.6));
    glow.setColorAt(0.6, tone(0.2));
    glow.setColorAt(1.0, tone(0.0));

    QPainter painter(this);
    painter.setClipRegion(region);
    painter.setCompositionMode(light ? QPainter::CompositionMode_Multiply : QPainter::CompositionMode_Screen);
    painter.fillRect(rect(), glow);
}

}
