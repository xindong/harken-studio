#include "AmbientLightLayer.h"

#include "Core/ThemeManager.h"

#include <QEvent>
#include <QHash>
#include <QPainter>
#include <QPaintEvent>
#include <QPointer>
#include <QRadialGradient>

#include <optional>

namespace harken::studio {

namespace {

struct NeutralArea
{
    QPointer<QWidget> widget;
    std::optional<QRegion> area;
};

QHash<const QWidget*, NeutralArea>& neutralAreas()
{
    static QHash<const QWidget*, NeutralArea> areas;
    return areas;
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
    neutralAreas().insert(widget, {widget, std::nullopt});
}

void AmbientLightLayer::excludeArea(const QPainter& painter, const QRect& area, const QRect& scope)
{
    auto* widget = dynamic_cast<QWidget*>(painter.device());
    if (!widget)
        return;
    auto& entry = neutralAreas()[widget];
    if (entry.widget && !entry.area)
        return;
    const QTransform& transform = painter.worldTransform();
    entry.widget = widget;
    entry.area = (entry.area.value_or(QRegion()) - transform.mapRect(scope)) | transform.mapRect(area);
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
    auto& areas = neutralAreas();
    areas.removeIf([](const auto& entry) { return !entry.value().widget; });
    for (const auto& entry : std::as_const(areas)) {
        const QWidget* widget = entry.widget;
        if (!widget->isVisible() || widget->window() != window())
            continue;
        const QRect visible = visibleRect(widget, parentWidget());
        region -= entry.area ? entry.area->translated(widget->mapTo(parentWidget(), QPoint())) & visible : QRegion(visible);
    }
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
