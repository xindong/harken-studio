#include "RouteView.h"

#include "Core/FontManager.h"
#include "Core/ItemTypeCatalog.h"
#include "Core/ThemeManager.h"

#include <QFontMetricsF>

#include <algorithm>
#include <cmath>
#include <utility>

namespace harken::studio {
namespace {

const QString kUnsaved = QStringLiteral(" *");

const ThemeMetrics& metrics()
{
    return ThemeManager::instance().metrics();
}

QFont titleFont(bool unsaved)
{
    QFont font = FontManager::instance().getFont(FontRole::Body);
    font.setItalic(unsaved);
    return font;
}

struct TitleFonts
{
    QFontMetricsF saved{titleFont(false)};
    QFontMetricsF unsaved{titleFont(true)};
};

qreal titleHeight(const TitleFonts& fonts)
{
    return std::max<qreal>(metrics().node.headerHeight, fonts.saved.height() + metrics().spacingSmall);
}

qreal rightMargin()
{
    return metrics().spacingSmall + metrics().spacingCompact;
}

// The number of an entry is about what is inside it. Buses are shown one by one, so there it is about the Bus
// itself and only what is folded away.
size_t countOf(const RouteView& view, size_t entry, size_t itself, size_t inside)
{
    const auto& item = view.model.entries[entry];
    if (!item.isBus()) return inside;
    const bool folded = !item.children.empty() && !view.listing.shows(item.children.front());
    return itself + (folded ? inside : 0);
}

QString countText(const RouteEntry& entry, size_t related)
{
    if (entry.isBus()) return related ? QString::number(related) : QString();
    if (!entry.objectCount) return {};
    const QString total = QString::number(entry.objectCount);
    return related ? QStringLiteral("%1 / %2").arg(related).arg(total) : total;
}

// Has room for everything that can be next to the name, so that selecting, playing and saving move nothing.
qreal titleWidth(const RouteView& view, size_t entry, qreal indent, const TitleFonts& fonts)
{
    const auto& metrics = studio::metrics();
    const auto& item = view.model.entries[entry];
    qreal width = metrics.spacingSmall + indent + metrics.iconExtent + metrics.layout.controlGap
        + std::max(fonts.saved.horizontalAdvance(item.name), fonts.unsaved.horizontalAdvance(item.name + kUnsaved))
        + rightMargin();
    if (view.editable[entry] || ItemTypeCatalog::isAuditionable(item.type))
        width += metrics.layout.controlGap + metrics.iconExtent;
    if (const QString count = countText(item, countOf(view, entry, 1, item.objectCount)); !count.isEmpty())
        width += metrics.spacingSmall + fonts.saved.horizontalAdvance(count);
    return std::ceil(width);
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

RouteMetrics routeMetrics(const RouteView& view, const QSizeF& fields)
{
    const auto& metrics = studio::metrics();
    const TitleFonts fonts;
    RouteMetrics result;
    for (const auto& card : view.listing.cards)
        for (const auto& row : card)
            result.cardWidth = std::max(result.cardWidth,
                titleWidth(view, row.entry, (row.depth + 1) * metrics.iconExtent, fonts));
    result.cardWidth += metrics.node.portShellThickness;
    result.cardSpacing = metrics.spacingSmall;
    result.cardFoot = metrics.spacingXSmall;
    result.titleHeight = titleHeight(fonts);
    result.origin = {metrics.spacingXLarge + fields.width(), std::max<qreal>(metrics.spacingXLarge,
        metrics.spacingSmall + (fields.height() - result.titleHeight) / 2)};
    result.rowHeight = std::max<qreal>(metrics.node.rowHeight, fonts.saved.height() + metrics.spacingXSmall);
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
    return view.modified[entry] ? name + kUnsaved : name;
}

QFont routeTitleFont(const RouteView& view, size_t entry)
{
    return titleFont(view.modified[entry]);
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

    const auto* row = view.layout.row(entry);
    qreal left = parts.title.left() + metrics.spacingSmall;
    if (row) { // like in the Explorer, where an arrow is right below the icon of what contains it
        left += row->depth * metrics.iconExtent;
        if (row->foldable) parts.arrow = square(left, metrics.iconExtent);
        left += metrics.iconExtent;
    }
    parts.icon = square(left, metrics.iconExtent);
    left = parts.icon.right() + metrics.layout.controlGap;

    qreal right = parts.title.right() - rightMargin();
    const size_t related = view.relation
        ? countOf(view, entry, view.relation->counted[entry], view.relation->inside[entry]) : 0;
    parts.countsRelated = related > 0;
    parts.countText = countText(view.model.entries[entry], related);
    if (!parts.countText.isEmpty()) {
        const qreal width = QFontMetricsF(titleFont(false)).horizontalAdvance(parts.countText);
        parts.count = QRectF(right - width, parts.title.top(), width, parts.title.height());
        right = parts.count.left() - metrics.spacingSmall;
    }
    const auto takeIcon = [&] {
        const QRectF icon = square(right - metrics.iconExtent, metrics.iconExtent);
        right = icon.left() - metrics.layout.controlGap;
        return icon;
    };
    if (view.editable[entry]) parts.fields = takeIcon();
    if (view.audition == entry) parts.audition = takeIcon();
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
    const TitleFonts fonts;
    const qreal shells = metrics().node.portShellThickness * (bus == *view.model.master ? 1 : 2);
    return {std::max(titleWidth(view, bus, 0, fonts), fields.width()) + shells, titleHeight(fonts) + fields.height()};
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
