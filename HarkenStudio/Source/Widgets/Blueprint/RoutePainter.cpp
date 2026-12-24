#include "RoutePainter.h"

#include "BlueprintPainting.h"
#include "RouteView.h"
#include "Core/FontManager.h"
#include "Core/HarkenStyle.h"
#include "Core/ThemeAssetCatalog.h"
#include "Core/ThemeManager.h"

#include <QFontMetricsF>
#include <QPainter>

#include <algorithm>
#include <map>

namespace harken::studio {
namespace {

constexpr qreal kOffered = 0.55; // a port that is only there to pull a line from

// How a line stands out, each on its own ground, so that a lit line covers a dimmed one that plays.
enum Strength { Plays = 1, Lit = 2, Selected = 4 };

class Painter
{
public:
    Painter(QPainter& painter, const RouteView& view, const QRectF& exposed, qreal zoom)
        : painter_(painter), view_(view), exposed_(exposed), zoom_(zoom),
          theme_(ThemeManager::instance().snapshot()), metrics_(theme_->ui.metrics),
          borderWidth_(metrics_.borderWidth * std::max(1.0, 1.0 / zoom)),
          leaving_(view.model.entries.size()), arriving_(view.model.entries.size())
    {
    }

    void paint()
    {
        paintLines();
        const qreal margin = Blueprint::shadowMargin(metrics_) + Blueprint::selectionHalo(metrics_);
        const auto visible = [&](const QRectF& rect) {
            return rect.adjusted(-margin, -margin, margin, margin).intersects(exposed_);
        };
        for (const auto& card : view_.layout.cards)
            if (visible(card.rect)) paintCard(card);
        for (const auto& bus : view_.layout.buses)
            if (visible(bus.rect)) paintBus(bus);
    }

private:
    bool lit(size_t entry) const { return !view_.relation || view_.relation->entries[entry]; }

    bool hovers(size_t entry) const { return view_.hovered && view_.hovered->entry == entry; }
    bool hovers(size_t entry, RoutePart part) const { return view_.hovered == RouteSpot{entry, part}; }

    int strength(const RouteRun& run) const
    {
        int result = 0;
        for (const size_t route : run.routes) {
            if (view_.playingRoutes[route]) result |= Plays;
            if (!view_.relation || view_.relation->routes[route]) result |= Lit;
            if (view_.selectedRoutes[route]) result |= Selected;
        }
        return result;
    }

    QColor lineColor(int strength) const
    {
        const auto& blueprint = theme_->domains.blueprint;
        return strength & Selected ? blueprint.selected
            : strength & Plays ? theme_->ui.colors.play : blueprint.connection;
    }

    QPen linePen(RouteKind kind, int strength) const
    {
        QPen pen(lineColor(strength), Blueprint::lineWidth(metrics_, zoom_, strength & Selected, strength & Plays),
                 Qt::SolidLine, Qt::FlatCap);
        if (kind == RouteKind::Send) pen.setDashPattern({6, 3});
        if (kind == RouteKind::Sidechain) pen.setDashPattern({1, 2.5});
        return pen;
    }

    void paintLines()
    {
        std::multimap<int, std::pair<RouteKind, QPainterPath>> paths;
        for (const auto& strand : view_.layout.strands) {
            std::vector<int> strengths;
            for (const auto& run : strand.runs) {
                strengths.push_back(strength(run));
                strongest(leaving_[run.source], strengths.back());
                strongest(arriving_[strand.target], strengths.back());
            }
            const qreal halo = metrics_.connection.maximumOverviewWidth;
            if (!strand.bounds().adjusted(-halo, -halo, halo, halo).intersects(exposed_)) continue;
            const auto lines = strand.lines(strengths);
            std::map<int, QPainterPath> joined;
            for (size_t run = 0; run < lines.size(); ++run) joined[strengths[run]].addPath(lines[run]);
            for (auto& [strength, path] : joined) paths.emplace(strength, std::pair{strand.kind, std::move(path)});
        }
        painter_.setBrush(Qt::NoBrush);
        for (const auto& [strength, line] : paths) {
            painter_.setOpacity(strength & Lit ? 1.0 : kRouteDimmed);
            painter_.setPen(linePen(line.first, strength));
            painter_.drawPath(line.second);
        }
        painter_.setOpacity(1.0);
    }

    static void strongest(std::optional<int>& current, int strength)
    {
        current = std::max(current.value_or(0), strength);
    }

    void paintFrame(const QRectF& body, bool playing)
    {
        painter_.setBrush(Qt::NoBrush);
        painter_.setPen(QPen(playing ? theme_->ui.colors.play : theme_->domains.blueprint.nodeBorder,
            playing ? std::max(borderWidth_, metrics_.accentBorderWidth * borderWidth_ / metrics_.borderWidth) : borderWidth_,
            Qt::SolidLine, Qt::SquareCap, Qt::MiterJoin));
        painter_.drawRect(body);
    }

    void paintCard(const RouteLayout::Card& card)
    {
        const auto& rows = view_.layout.rows;
        const auto first = rows.begin() + card.firstRow;
        const auto last = first + card.rowCount;
        const bool alive = std::any_of(first, last, [&](const auto& row) { return lit(row.entry); });
        QRectF body = card.rect;
        body.setWidth(first->rect.width());
        painter_.setOpacity(alive ? 1.0 : kRouteDimmed);
        Blueprint::paintNodeShadow(painter_, *theme_, body);
        painter_.fillRect(QRectF(body.topRight(), card.rect.bottomRight()), theme_->domains.blueprint.nodeShellBackground);
        painter_.fillRect(body, theme_->domains.nodeGraphNode.bodyNormal);
        painter_.fillRect(first->rect, theme_->domains.nodeGraphNode.headerBackground);
        for (auto row = first; row != last; ++row) {
            if (!row->rect.adjusted(0, 0, card.rect.width(), 0).intersects(exposed_)) continue;
            painter_.setOpacity(lit(row->entry) ? 1.0 : kRouteDimmed);
            if (view_.selected[row->entry] && row != first)
                painter_.fillRect(row->rect, theme_->ui.colors.selectedBackground);
            paintTitle(row->entry, view_.playing[row->entry] && row != first);
        }
        painter_.setOpacity(alive ? 1.0 : kRouteDimmed);
        paintFrame(body, view_.playing[first->entry]);
        painter_.setOpacity(1.0);
        if (view_.selected[first->entry]) paintRing(body);
        for (auto row = first; row != last; ++row)
            if (!view_.model.entries[row->entry].isFolder()) paintPort({row->entry, RoutePart::Output}, row->port);
    }

    void paintBus(const RouteLayout::Bus& bus)
    {
        const QRectF body = routeBusBody(view_, bus);
        painter_.setOpacity(lit(bus.entry) ? 1.0 : kRouteDimmed);
        Blueprint::paintNodeShadow(painter_, *theme_, body);
        painter_.fillRect(bus.rect, theme_->domains.blueprint.nodeShellBackground);
        painter_.fillRect(body, theme_->domains.nodeGraphNode.bodyNormal);
        painter_.fillRect(routeParts(view_, bus.entry).title, theme_->domains.nodeGraphNode.headerBackground);
        paintTitle(bus.entry, false);
        paintFrame(body, view_.playing[bus.entry]);
        painter_.setOpacity(1.0);
        if (view_.selected[bus.entry]) paintRing(body);
        paintPort({bus.entry, RoutePart::Input}, bus.input);
        if (bus.entry != *view_.model.master) paintPort({bus.entry, RoutePart::Output}, bus.output);
    }

    void paintRing(const QRectF& body)
    {
        Blueprint::paintSelectionRing(painter_, *theme_, body, borderWidth_, Blueprint::selectionHalo(metrics_));
    }

    void paintTitle(size_t entry, bool playing)
    {
        const auto parts = routeParts(view_, entry);
        const auto& item = view_.model.entries[entry];
        const auto& colors = theme_->ui.colors;
        if (view_.target == RouteSpot{entry, RoutePart::Body})
            Blueprint::paintDropTarget(painter_, *theme_, parts.title, !view_.targetFits);
        const QColor color = playing ? colors.play : view_.colors[entry].isValid()
            ? view_.colors[entry] : theme_->domains.nodeGraphNode.titleText;
        const auto* row = view_.layout.row(entry);
        const auto fold = row ? row->fold : RouteFold::Open;
        if (!parts.arrow.isEmpty())
            paintIcon(fold == RouteFold::Closed ? ThemeAssetIds::NavigationChevronRight
                : fold == RouteFold::Routed ? ThemeAssetIds::NavigationChevronDownRight
                : ThemeAssetIds::NavigationChevronDown, parts.arrow,
                hovers(entry, RoutePart::Arrow) ? colors.textPrimary : colors.textSecondary);
        paintIcon(item.icon ? item.icon : fold == RouteFold::Closed ? ThemeAssetIds::TreeFolderClosed
            : ThemeAssetIds::TreeFolderOpen, parts.icon, color);
        if (view_.renaming != entry) {
            const QFont font = routeTitleFont(view_, entry);
            painter_.setFont(font);
            painter_.setPen(color);
            painter_.drawText(parts.name, Qt::AlignVCenter | Qt::AlignLeft, QFontMetricsF(font).elidedText(
                routeTitle(view_, entry), Qt::ElideMiddle, parts.name.width()));
        }
        if (!parts.count.isEmpty()) {
            painter_.setFont(FontManager::instance().getFont(FontRole::Body));
            painter_.setPen(parts.countsRelated ? colors.textPrimary : colors.textSecondary);
            painter_.drawText(parts.count, Qt::AlignVCenter | Qt::AlignRight, parts.countText);
        }
        if (!parts.audition.isEmpty())
            Blueprint::paintAuditionIcon(painter_, *theme_, parts.audition, view_.auditionLocked,
                                         hovers(entry, RoutePart::Audition));
        if (!parts.fields.isEmpty() && (view_.opened[entry] || view_.selected[entry] || hovers(entry))) {
            HarkenStyle::paintFlatIconButtonBackground(painter_, parts.fields, *theme_, QColor(),
                                                       hovers(entry, RoutePart::Fields));
            paintIcon(ThemeAssetIds::BlueprintNodeFields, parts.fields,
                view_.opened[entry] ? colors.activated : colors.textPrimary);
        }
    }

    void paintIcon(const char* icon, const QRectF& rect, const QColor& color)
    {
        Blueprint::paintIcon(painter_, QString::fromLatin1(icon), rect, color);
    }

    void paintPort(const RouteSpot& port, const QPointF& position)
    {
        const bool input = port.part == RoutePart::Input;
        const auto& strength = (input ? arriving_ : leaving_)[port.entry];
        const bool pulled = std::find(view_.pulled.begin(), view_.pulled.end(), port) != view_.pulled.end();
        const bool aimed = view_.target == port;
        const bool offered = !view_.model.ownsRouting(port.entry);
        if (offered && !pulled && !aimed && !hovers(port.entry) && !view_.selected[port.entry]) return;

        Blueprint::PortLook look;
        look.radius = metrics_.node.pinRadius;
        look.angle = input ? 180.0 : 0.0;
        look.hovered = hovers(port.entry, port.part);
        if (aimed) look.state = view_.targetFits ? Blueprint::PortState::Ok : Blueprint::PortState::Bad;
        if (strength || pulled || (aimed && view_.targetFits)) look.wire = lineColor(strength.value_or(Lit));
        const auto& children = view_.model.entries[port.entry].children;
        if (input && !children.empty() && view_.pulled.empty()) {
            const bool folded = !view_.listing.shows(children.front());
            if (folded || look.hovered) look.chain = folded ? Qt::Unchecked : Qt::Checked;
        }
        painter_.save();
        painter_.setOpacity(pulled || aimed ? 1.0 : offered && !look.hovered ? kOffered
            : (strength ? *strength & Lit : lit(port.entry)) ? 1.0 : kRouteDimmed);
        painter_.translate(position);
        Blueprint::paintPort(painter_, *theme_, look);
        painter_.restore();
    }

    QPainter& painter_;
    const RouteView& view_;
    const QRectF exposed_;
    const qreal zoom_;
    const ThemeSnapshotPtr theme_;
    const ThemeMetrics& metrics_;
    const qreal borderWidth_;
    std::vector<std::optional<int>> leaving_; // the strongest line at each port, by entry
    std::vector<std::optional<int>> arriving_;
};

}

void paintRoutes(QPainter& painter, const RouteView& view, const QRectF& exposed, qreal zoom)
{
    painter.save();
    Painter(painter, view, exposed, zoom).paint();
    painter.restore();
}

}
