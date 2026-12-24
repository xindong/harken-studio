#pragma once

#include <QRectF>

class QPainter;

namespace harken::studio {

struct RouteView;

inline constexpr qreal kRouteDimmed = 0.35;

// Paints in the coordinates of the layout. `exposed` is the part that has to be painted.
void paintRoutes(QPainter& painter, const RouteView& view, const QRectF& exposed, qreal zoom);

}
