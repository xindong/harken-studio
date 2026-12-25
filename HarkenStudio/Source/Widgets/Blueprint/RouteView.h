#pragma once

#include "RouteLayout.h"
#include "RouteRelation.h"

#include <QColor>
#include <QFont>
#include <QPointF>
#include <QRectF>
#include <QString>

#include <cstdint>
#include <optional>
#include <vector>

namespace harken::studio {

enum class RoutePart : uint8_t { Body, Arrow, Audition, Fields, Input, Output };

struct RouteSpot
{
    size_t entry = 0;
    RoutePart part = RoutePart::Body;

    bool operator==(const RouteSpot&) const = default;
};

// Everything there is to see on the canvas, in the coordinates of the layout. The lists are by entry
// or by route of the model.
struct RouteView
{
    explicit RouteView(RouteModel shown = {});

    RouteModel model;
    RouteListing listing;
    RouteLayout layout;
    std::optional<RouteRelation> relation; // the rest is dimmed

    std::vector<QColor> colors; // of the names that do not have the usual one
    std::vector<bool> modified;
    std::vector<bool> selected;
    std::vector<bool> selectedRoutes;
    std::vector<bool> playing;
    std::vector<bool> playingRoutes;
    std::vector<bool> editable; // Buses with fields to open
    std::vector<bool> opened;   // Buses whose fields are open

    std::optional<size_t> audition;
    bool auditionLocked = false;
    std::optional<size_t> renaming;
    std::optional<RouteSpot> hovered;

    // While something is dragged: the ports a line is pulled from, and where it would end.
    std::vector<RouteSpot> pulled;
    std::optional<RouteSpot> target;
    bool targetFits = false;
};

// Where the parts of a row, a title or a Bus are. Parts that it does not have are empty.
struct RouteParts
{
    QRectF title;
    QRectF arrow;
    QRectF icon;
    QRectF name;
    QRectF count;
    QRectF audition;
    QRectF fields;
    QString countText;
    bool countsRelated = false;
};

// For the entries that the view lists. `fields` is the room to the left of an object, level with its middle,
// where its fields are shown.
RouteMetrics routeMetrics(const RouteView& view, const QSizeF& fields);
RouteParts routeParts(const RouteView& view, size_t entry);
QString routeTitle(const RouteView& view, size_t entry);
QFont routeTitleFont(const RouteView& view, size_t entry);

// The size of a Bus card that has room for its name and for `fields` below it.
QSizeF routeBusSize(const RouteView& view, size_t bus, const QSizeF& fields);
// A Bus card without the strips for the ports.
QRectF routeBusBody(const RouteView& view, const RouteLayout::Bus& bus);

std::optional<RouteSpot> routeSpotAt(const RouteView& view, const QPointF& point);
// The routes that share the line at the point.
std::vector<size_t> routesAt(const RouteView& view, const QPointF& point, qreal reach);
std::vector<size_t> routesIn(const RouteView& view, const QRectF& area);

}
