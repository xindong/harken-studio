#include "RouteView.h"

#include "Core/FontManager.h"
#include "Core/ThemeManager.h"

#include <QFontMetricsF>

#include <algorithm>
#include <cmath>
#include <utility>

namespace harken::studio {
namespace {

const ThemeMetrics& metrics()
{
    return ThemeManager::instance().metrics();
}

QFontMetricsF countFont()
{
    return QFontMetricsF(FontManager::instance().getFont(FontRole::Body));
}

qreal titleHeight(const QFontMetricsF& font)
{
    return std::max<qreal>(metrics().node.headerHeight, font.height() + metrics().spacingSmall);
}

qreal iconGap()
{
    return metrics().spacingCompact + metrics().spacingXSmall;
}

qreal rightMargin()
{
    return metrics().spacingSmall + metrics().spacingCompact;
}

// Buses only say how many of them are folded away.
size_t shownCount(const RouteView& view, size_t entry)
{
    const auto& item = view.model.entries[entry];
    return item.isBus() && (item.children.empty() || view.listing.shows(item.children.front()))
        ? 0 : item.objectCount;
}

QRectF titleRect(const RouteView& view, size_t entry)
{
    if (const auto* row = view.layout.row(entry)) return row->rect;
    const auto* bus = view.layout.bus(entry);
    if (!bus) return {};
    QRectF title = routeBusBody(view, *bus);
    title.setHeight(2 * (bus->input.y() - bus->rect.top()));
    return title;
}

}

RouteView::RouteView(RouteModel shown)
    : model(std::move(shown)), colors(model.entries.size()), modified(model.entries.size()),
      selected(model.entries.size()), selectedRoutes(model.routes.size()), playing(model.entries.size()),
      playingRoutes(model.routes.size()), editable(model.entries.size()), opened(model.entries.size())
{
}

RouteMetrics routeMetrics(const ThemeMetrics& metrics, qreal fieldWidth)
{
    const QFontMetricsF font(FontManager::instance().getFont(FontRole::Body, FontEmphasis::Strong));
    RouteMetrics result;
    result.margin = metrics.spacingXLarge;
    result.fieldSpace = fieldWidth + metrics.spacingLarge;
    result.cardWidth = metrics.node.routeCardWidth;
    result.cardSpacing = metrics.spacingSmall;
    result.cardFoot = metrics.spacingXSmall;
    result.titleHeight = titleHeight(font);
    result.rowHeight = std::max<qreal>(metrics.node.rowHeight, font.height() + metrics.spacingXSmall);
    result.shell = metrics.node.portShellThickness;
    result.trackLead = metrics.spacingXLarge;
    result.trackSpacing = metrics.spacingMedium;
    result.busSpacing = metrics.node.columnSpacing;
    result.laneSpacing = metrics.spacingLarge;
    result.laneClearance = metrics.spacingMedium / 2.0;
    result.cornerRadius = metrics.spacingSmall;
    return result;
}

QString routeTitle(const RouteView& view, size_t entry)
{
    const auto& name = view.model.entries[entry].name;
    return view.modified[entry] ? name + QStringLiteral(" *") : name;
}

QFont routeTitleFont(const RouteView& view, size_t entry)
{
    const bool strong = !view.model.entries[entry].isFolder() && view.model.ownsRouting(entry);
    QFont font = FontManager::instance().getFont(FontRole::Body,
        strong ? FontEmphasis::Strong : FontEmphasis::Normal);
    font.setItalic(view.modified[entry]);
    return font;
}

RouteParts routeParts(const RouteView& view, size_t entry)
{
    const auto& metrics = studio::metrics();
    RouteParts parts;
    parts.title = titleRect(view, entry);
    const qreal middle = parts.title.center().y();
    const auto square = [middle](qreal left, qreal extent) {
        return QRectF(left, middle - extent / 2, extent, extent);
    };

    qreal left = parts.title.left() + metrics.spacingSmall;
    if (const auto* row = view.layout.row(entry)) {
        const qreal indent = row->depth ? metrics.spacingMedium + (row->depth - 1) * metrics.spacingLarge : 0;
        left += std::min(indent, parts.title.width() / 2);
        if (row->foldable) parts.arrow = square(left, metrics.control.smallIconExtent);
        left += metrics.control.smallIconExtent + metrics.spacingCompact;
    }
    parts.icon = square(left, metrics.iconExtent);
    left = parts.icon.right() + iconGap();

    qreal right = parts.title.right() - rightMargin();
    if (view.editable[entry]) {
        parts.fields = square(right - metrics.iconExtent, metrics.iconExtent);
        right = parts.fields.left() - iconGap();
    }
    if (view.audition == entry) {
        parts.audition = square(right - metrics.iconExtent, metrics.iconExtent);
        right = parts.audition.left() - iconGap();
    }
    if (const size_t count = shownCount(view, entry)) {
        const auto* row = view.layout.row(entry);
        const size_t related = view.relation && row && row->fold != RouteFold::Open ? view.relation->inside[entry] : 0;
        parts.countsRelated = related > 0 && related < count;
        parts.countText = parts.countsRelated
            ? QStringLiteral("%1 / %2").arg(related).arg(count) : QString::number(count);
        const qreal width = countFont().horizontalAdvance(parts.countText);
        parts.count = QRectF(right - width, parts.title.top(), width, parts.title.height());
        right = parts.count.left() - metrics.spacingSmall;
    }
    parts.name = QRectF(left, parts.title.top(), std::max(0.0, right - left), parts.title.height());
    return parts;
}

QRectF routeBusBody(const RouteView& view, const RouteLayout::Bus& bus)
{
    const qreal shell = metrics().node.portShellThickness;
    return bus.rect.adjusted(shell, 0, bus.entry == *view.model.master ? 0 : -shell, 0);
}

QSizeF routeBusSize(const RouteView& view, size_t bus, const QSizeF& fields)
{
    const auto& metrics = studio::metrics();
    const QFontMetricsF font(FontManager::instance().getFont(FontRole::Body, FontEmphasis::Strong));
    // The mark of unsaved changes always has its room, so that saving moves nothing.
    qreal width = metrics.spacingSmall + metrics.iconExtent + iconGap()
        + std::ceil(font.horizontalAdvance(view.model.entries[bus].name + QStringLiteral(" *"))) + rightMargin();
    if (view.editable[bus]) width += metrics.iconExtent + iconGap();
    if (const size_t count = shownCount(view, bus))
        width += countFont().horizontalAdvance(QString::number(count)) + metrics.spacingSmall;
    const qreal shells = metrics.node.portShellThickness * (bus == *view.model.master ? 1 : 2);
    return {std::max(width, fields.width()) + shells, titleHeight(font) + fields.height()};
}

std::optional<RouteSpot> routeSpotAt(const RouteView& view, const QPointF& point)
{
    const auto& metrics = studio::metrics();
    const auto touches = [&](const QPointF& port) {
        const QPointF away = point - port;
        return std::max(std::abs(away.x()), std::abs(away.y())) <= metrics.node.pinHitRadius;
    };
    const auto partAt = [&](size_t entry) {
        const auto parts = routeParts(view, entry);
        const auto inside = [&](const QRectF& rect) {
            return !rect.isEmpty() && rect.adjusted(-metrics.spacingCompact, -metrics.spacingCompact,
                metrics.spacingCompact, metrics.spacingCompact).contains(point);
        };
        return inside(parts.arrow) ? RoutePart::Arrow : inside(parts.audition) ? RoutePart::Audition
            : inside(parts.fields) ? RoutePart::Fields : RoutePart::Body;
    };
    for (const auto& bus : view.layout.buses) {
        if (touches(bus.input)) return RouteSpot{bus.entry, RoutePart::Input};
        if (bus.entry != *view.model.master && touches(bus.output)) return RouteSpot{bus.entry, RoutePart::Output};
        if (bus.rect.contains(point)) return RouteSpot{bus.entry, partAt(bus.entry)};
    }
    for (const auto& row : view.layout.rows) {
        if (point.y() < row.rect.top() || point.y() >= row.rect.bottom()) continue;
        if (!view.model.entries[row.entry].isFolder() && touches(row.port))
            return RouteSpot{row.entry, RoutePart::Output};
        if (point.x() >= row.rect.left() && point.x() < row.port.x())
            return RouteSpot{row.entry, partAt(row.entry)};
    }
    return {};
}

std::vector<size_t> routesAt(const RouteView& view, const QPointF& point, qreal reach)
{
    std::vector<std::pair<qreal, const RouteRun*>> near;
    qreal nearest = reach;
    for (const auto& strand : view.layout.strands) {
        for (const auto& run : strand.runs) {
            const qreal distance = strand.distance(run, point);
            if (distance > reach) continue;
            near.emplace_back(distance, &run);
            nearest = std::min(nearest, distance);
        }
    }
    // Lines that only cross here are hardly ever equally near.
    std::vector<size_t> routes;
    for (const auto& [distance, run] : near)
        if (distance <= nearest + 0.01) routes.insert(routes.end(), run->routes.begin(), run->routes.end());
    return routes;
}

std::vector<size_t> routesIn(const RouteView& view, const QRectF& area)
{
    std::vector<size_t> routes;
    for (const auto& strand : view.layout.strands)
        for (const auto& run : strand.runs)
            if (strand.crosses(run, area)) routes.insert(routes.end(), run.routes.begin(), run.routes.end());
    return routes;
}

}
