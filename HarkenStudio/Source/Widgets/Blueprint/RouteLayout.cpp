#include "RouteLayout.h"

#include <QLineF>
#include <QPolygonF>

#include <algorithm>
#include <cmath>
#include <limits>
#include <map>
#include <numeric>
#include <utility>

namespace harken::studio {
namespace {

using Span = std::pair<qreal, qreal>;

// The vertical part of a strand inside one strip of parallel tracks.
struct Track
{
    size_t strand = 0;
    qreal lane = 0;
    std::vector<qreal> ports;
    qreal x = 0;

    Span span() const
    {
        const auto [low, high] = std::minmax_element(ports.begin(), ports.end());
        return {std::min(*low, lane), std::max(*high, lane)};
    }
};

bool within(qreal y, const Span& span) { return y > span.first && y < span.second; }

// Moves single tracks for as long as that saves crossings. A line that has to run along another one's
// lane before it reaches its track is worse than any number of them.
void orderTracks(std::vector<Track>& tracks)
{
    constexpr int kOverlap = 1'000'000;
    const size_t count = tracks.size();
    std::vector<Span> spans;
    for (const auto& track : tracks) spans.push_back(track.span());
    std::vector<std::vector<int>> costs(count, std::vector<int>(count));
    for (size_t left = 0; left < count; ++left) {
        for (size_t right = 0; right < count; ++right) {
            if (left == right) continue;
            const auto& ports = tracks[right].ports;
            costs[left][right] = (within(tracks[left].lane, spans[right]) ? 1 : 0)
                + static_cast<int>(std::count_if(ports.begin(), ports.end(),
                      [&](qreal y) { return within(y, spans[left]); }))
                + (std::find(ports.begin(), ports.end(), tracks[left].lane) != ports.end() ? kOverlap : 0);
        }
    }

    std::vector<size_t> order(count);
    std::iota(order.begin(), order.end(), size_t{0});
    for (bool improved = true; improved;) {
        improved = false;
        for (size_t track = 0; track < count; ++track) {
            const size_t from = std::find(order.begin(), order.end(), track) - order.begin();
            size_t to = from;
            int best = 0;
            int change = 0;
            for (size_t place = from; place-- > 0;) {
                change += costs[track][order[place]] - costs[order[place]][track];
                if (change < best) {
                    best = change;
                    to = place;
                }
            }
            change = 0;
            for (size_t place = from + 1; place < count; ++place) {
                change += costs[order[place]][track] - costs[track][order[place]];
                if (change < best) {
                    best = change;
                    to = place;
                }
            }
            if (to == from) continue;
            order.erase(order.begin() + from);
            order.insert(order.begin() + to, track);
            improved = true;
        }
    }

    std::vector<Track> sorted;
    for (const size_t track : order) sorted.push_back(std::move(tracks[track]));
    tracks = std::move(sorted);
}

struct Stop
{
    std::optional<qreal> track;
    std::optional<qreal> lane;
};

// Where the run has turned from its port onto the track.
qreal turned(const RouteStrand& strand, const RouteRun& run)
{
    const qreal drop = strand.lane - run.port.y();
    return run.port.y() + std::clamp(drop / 2, -strand.cornerRadius, strand.cornerRadius);
}

QPainterPath trace(const RouteStrand& strand, const RouteRun& run, const Stop& stop)
{
    QPainterPath path(run.port);
    if (run.track) {
        const qreal turn = turned(strand, run) - run.port.y();
        const qreal x = *run.track;
        path.lineTo(x - std::abs(turn), run.port.y());
        path.quadTo(x, run.port.y(), x, run.port.y() + turn);
        if (stop.track) {
            path.lineTo(x, turn < 0 ? std::max(*stop.track, strand.lane - turn) : std::min(*stop.track, strand.lane - turn));
            return path;
        }
        path.lineTo(x, strand.lane - turn);
        path.quadTo(x, strand.lane, x + std::abs(turn), strand.lane);
    }
    if (stop.lane) {
        path.lineTo(*stop.lane, strand.lane);
        return path;
    }
    path.lineTo(strand.bend, strand.lane);
    const qreal middle = (strand.bend + strand.dock.x()) / 2;
    path.cubicTo(middle, strand.lane, middle, strand.dock.y(), strand.dock.x(), strand.dock.y());
    return path;
}

QPolygonF outline(const RouteStrand& strand, const RouteRun& run)
{
    QPolygonF points{run.port};
    if (run.track) points << QPointF(*run.track, run.port.y()) << QPointF(*run.track, strand.lane);
    constexpr int kSteps = 12;
    for (int step = 0; step <= kSteps; ++step) {
        const qreal t = qreal(step) / kSteps;
        const qreal across = 1.5 * t * (1 - t) + t * t * t;
        const qreal down = t * t * (3 - 2 * t);
        points << QPointF(strand.bend + across * (strand.dock.x() - strand.bend),
                          strand.lane + down * (strand.dock.y() - strand.lane));
    }
    return points;
}

class Builder
{
public:
    Builder(const RouteModel& model, const RouteListing& listing, const RouteMetrics& metrics,
            const std::function<QSizeF(size_t)>& busSize)
        : model_(model), listing_(listing), metrics_(metrics)
    {
        layout_.positions.resize(model.entries.size());
        for (const size_t entry : listing.buses) {
            layout_.positions[entry] = layout_.buses.size();
            layout_.buses.push_back({entry, QRectF(QPointF(), busSize(entry)), {}, {}});
        }
    }

    RouteLayout build()
    {
        placeCards();
        collectStrands();
        if (!listing_.buses.empty()) placeBus(listing_.buses.front(), metrics_.margin);
        alignLanes();
        placeColumns();
        for (const auto& card : layout_.cards) layout_.bounds |= card.rect;
        for (const auto& bus : layout_.buses) layout_.bounds |= bus.rect;
        for (const auto& strand : layout_.strands) layout_.bounds |= strand.bounds();
        return std::move(layout_);
    }

private:
    RouteLayout::Bus& bus(size_t entry) { return layout_.buses[*layout_.positions[entry]]; }
    bool isBus(size_t entry) const { return model_.entries[entry].isBus(); }

    void placeCards()
    {
        const qreal left = metrics_.margin + metrics_.fieldSpace;
        qreal y = metrics_.margin;
        for (const auto& card : listing_.cards) {
            RouteLayout::Card placed;
            placed.firstRow = layout_.rows.size();
            placed.rowCount = card.size();
            const qreal top = y;
            for (const auto& row : card) {
                const qreal height = row.depth ? metrics_.rowHeight : metrics_.titleHeight;
                layout_.positions[row.entry] = layout_.rows.size();
                layout_.rows.push_back({row, QRectF(left, y, metrics_.cardWidth - metrics_.shell, height),
                                        QPointF(left + metrics_.cardWidth, y + height / 2)});
                y += height;
            }
            if (card.size() > 1) y += metrics_.cardFoot;
            placed.rect = QRectF(left, top, metrics_.cardWidth, y - top);
            layout_.cards.push_back(placed);
            y += metrics_.cardSpacing;
        }
    }

    // Lines start at shown entries only; a hidden target is reached through the Bus shown for it.
    void collectStrands()
    {
        std::map<std::pair<size_t, RouteKind>, size_t> shared;
        for (size_t index = 0; index < model_.routes.size(); ++index) {
            const auto& route = model_.routes[index];
            if (!listing_.shows(route.source)) continue;
            const size_t target = *listing_.shownAs[route.target];
            const bool branch = isBus(route.source) && route.kind == RouteKind::Output;
            size_t strand = layout_.strands.size();
            if (!branch) strand = shared.try_emplace({target, route.kind}, strand).first->second;
            if (strand == layout_.strands.size()) {
                layout_.strands.push_back({route.kind, target, 0, 0, metrics_.cornerRadius, {}, {}});
                if (!branch) arriving_[target].push_back(strand);
            }
            auto& runs = layout_.strands[strand].runs;
            const auto known = std::find_if(runs.begin(), runs.end(),
                [&](const auto& run) { return run.source == route.source; });
            if (known != runs.end()) known->routes.push_back(index);
            else runs.push_back({route.source, {index}, {}, {}});
        }
        for (auto& [target, strands] : arriving_)
            std::sort(strands.begin(), strands.end(),
                [&](size_t a, size_t b) { return layout_.strands[a].kind < layout_.strands[b].kind; });
    }

    // Every Bus gets a height range of its own, shared only with the ones below it in the tree, so that
    // nothing lies in the way of the lanes that lead to it. Returns the end of the range.
    qreal placeBus(size_t entry, qreal top)
    {
        const auto& children = model_.entries[entry].children;
        const bool branches = !children.empty() && listing_.shows(children.front());
        const qreal half = metrics_.titleHeight / 2;
        qreal center = top + half;
        qreal bottom = top;
        qreal lane = center;
        if (branches) {
            for (const size_t child : children) bottom = placeBus(child, bottom) + metrics_.cardSpacing;
            center = (bus(children.front()).rect.top() + bus(children.back()).rect.top()) / 2 + half;
            lane = bottom + metrics_.laneSpacing / 2;
            bottom -= metrics_.cardSpacing;
        }
        for (const size_t strand : arriving_[entry]) {
            layout_.strands[strand].lane = lane;
            bottom = lane + metrics_.laneSpacing / 2;
            lane += metrics_.laneSpacing;
        }
        bus(entry).rect.moveTop(center - half);
        return std::max(bottom, bus(entry).rect.bottom());
    }

    // An Output lane that nearly meets one of its own ports runs straight into it. All others keep clear:
    // with one Output per port, whatever else leaves there can turn off before anyone joins that lane.
    void alignLanes()
    {
        std::map<qreal, std::vector<size_t>> ports;
        for (size_t strand = 0; strand < layout_.strands.size(); ++strand)
            for (const auto& run : layout_.strands[strand].runs)
                if (!isBus(run.source)) ports[layout_.row(run.source)->port.y()].push_back(strand);
        for (const auto& [target, strands] : arriving_) {
            for (const size_t strand : strands) {
                auto& lane = layout_.strands[strand].lane;
                const auto& runs = layout_.strands[strand].runs;
                if (std::all_of(runs.begin(), runs.end(), [&](const auto& run) { return isBus(run.source); })) continue;
                const auto near = ports.upper_bound(lane - metrics_.laneClearance);
                if (near == ports.end() || near->first >= lane + metrics_.laneClearance) continue;
                const bool own = layout_.strands[strand].kind == RouteKind::Output
                    && std::find(near->second.begin(), near->second.end(), strand) != near->second.end();
                lane = near->first + (own ? 0 : lane < near->first ? -metrics_.laneClearance : metrics_.laneClearance);
            }
        }
    }

    // To the left of every Bus it sends to.
    size_t column(size_t entry)
    {
        if (entry == *model_.master) return 0;
        auto& column = columns_[entry];
        if (column) return column;
        size_t next = this->column(*model_.entries[entry].parent);
        for (const size_t route : model_.entries[entry].routes)
            next = std::max(next, this->column(*listing_.shownAs[model_.routes[route].target]));
        return column = next + 1;
    }

    // The runs that start in one column and have to change height on their way.
    template<typename Belongs>
    std::vector<Track> tracksOf(const Belongs& belongs)
    {
        std::vector<Track> tracks;
        for (size_t index = 0; index < layout_.strands.size(); ++index) {
            const auto& strand = layout_.strands[index];
            Track track{index, strand.lane, {}, 0};
            for (const auto& run : strand.runs)
                if (belongs(run) && run.port.y() != strand.lane) track.ports.push_back(run.port.y());
            if (!track.ports.empty()) tracks.push_back(std::move(track));
        }
        orderTracks(tracks);
        return tracks;
    }

    void placeColumns()
    {
        std::vector<std::vector<size_t>> columns;
        for (const size_t entry : listing_.buses) {
            const size_t index = column(entry);
            if (columns.size() <= index) columns.resize(index + 1);
            columns[index].push_back(entry);
        }
        for (auto& strand : layout_.strands) {
            for (auto& run : strand.runs) {
                run.port = isBus(run.source)
                    ? QPointF(0, bus(run.source).rect.top() + metrics_.titleHeight / 2) : layout_.row(run.source)->port;
                if (isBus(run.source) && strand.kind == RouteKind::Output) strand.lane = run.port.y();
            }
        }

        const auto turn = [&](const std::vector<Track>& tracks, const auto& belongs) {
            for (const auto& track : tracks) {
                for (auto& run : layout_.strands[track.strand].runs)
                    if (belongs(run) && run.port.y() != track.lane) run.track = track.x;
            }
        };
        const auto fromLayers = [&](const RouteRun& run) { return !isBus(run.source); };
        qreal x = metrics_.margin + metrics_.fieldSpace + metrics_.cardWidth + metrics_.trackLead;
        auto tracks = tracksOf(fromLayers);
        for (auto& track : tracks) {
            track.x = x;
            x += metrics_.trackSpacing;
        }
        turn(tracks, fromLayers);
        x += metrics_.busSpacing - (tracks.empty() ? 0 : metrics_.trackSpacing);

        for (size_t index = columns.size(); index-- > 0;) {
            const auto fromColumn = [&](const RouteRun& run) { return isBus(run.source) && column(run.source) == index; };
            qreal width = 0;
            for (const size_t entry : columns[index]) width = std::max(width, bus(entry).rect.width());
            for (const size_t entry : columns[index]) {
                auto& rect = bus(entry).rect;
                rect = QRectF(x, rect.top(), width, rect.height());
                bus(entry).input = QPointF(rect.left(), rect.top() + metrics_.titleHeight / 2);
                bus(entry).output = QPointF(rect.right(), bus(entry).input.y());
            }
            x += width;
            for (auto& strand : layout_.strands)
                for (auto& run : strand.runs)
                    if (fromColumn(run)) run.port.setX(x);
            tracks = tracksOf(fromColumn);
            for (auto& track : tracks) track.x = x += metrics_.trackSpacing;
            turn(tracks, fromColumn);
            x += metrics_.busSpacing;
        }

        for (auto& strand : layout_.strands) {
            strand.dock = bus(strand.target).input;
            strand.bend = strand.dock.x() - metrics_.busSpacing;
            for (const auto& run : strand.runs)
                strand.bend = std::max(strand.bend, run.track ? *run.track + metrics_.cornerRadius : run.port.x());
        }
    }

    const RouteModel& model_;
    const RouteListing& listing_;
    const RouteMetrics& metrics_;
    std::map<size_t, std::vector<size_t>> arriving_; // strands with a lane, by the Bus they lead to
    std::map<size_t, size_t> columns_;
    RouteLayout layout_;
};

}

QRectF RouteStrand::bounds() const
{
    QRectF result;
    for (const auto& run : runs) result |= outline(*this, run).boundingRect();
    return result;
}

qreal RouteStrand::distance(const RouteRun& run, const QPointF& point) const
{
    const auto points = outline(*this, run);
    qreal nearest = std::numeric_limits<qreal>::max();
    for (qsizetype index = 1; index < points.size(); ++index) {
        const QPointF from = points[index - 1];
        const QPointF along = points[index] - from;
        const qreal length = QPointF::dotProduct(along, along);
        const qreal at = length > 0 ? std::clamp(QPointF::dotProduct(point - from, along) / length, 0.0, 1.0) : 0.0;
        const QPointF away = point - from - at * along;
        nearest = std::min(nearest, std::hypot(away.x(), away.y()));
    }
    return nearest;
}

bool RouteStrand::crosses(const RouteRun& run, const QRectF& area) const
{
    const auto points = outline(*this, run);
    const QLineF sides[]{{area.topLeft(), area.topRight()}, {area.topRight(), area.bottomRight()},
                         {area.bottomRight(), area.bottomLeft()}, {area.bottomLeft(), area.topLeft()}};
    for (qsizetype index = 1; index < points.size(); ++index) {
        const QLineF step(points[index - 1], points[index]);
        if (area.contains(step.p1()) || std::any_of(std::begin(sides), std::end(sides), [&](const QLineF& side) {
                return step.intersects(side) == QLineF::BoundedIntersection;
            }))
            return true;
    }
    return false;
}

QPainterPath RouteStrand::line(const RouteRun& run) const
{
    return trace(*this, run, {});
}

std::vector<QPainterPath> RouteStrand::lines(const std::vector<int>& strength) const
{
    std::vector<Stop> stops(runs.size());
    std::map<qreal, std::vector<size_t>> tracks;
    std::optional<size_t> onLane;
    for (size_t run = 0; run < runs.size(); ++run) {
        if (runs[run].track) tracks[*runs[run].track].push_back(run);
        else onLane = run;
    }
    for (auto& [x, joining] : tracks) {
        std::sort(joining.begin(), joining.end(), [&](size_t a, size_t b) {
            return std::abs(runs[a].port.y() - lane) > std::abs(runs[b].port.y() - lane);
        });
        for (const bool above : {true, false}) {
            std::optional<size_t> onTrack;
            for (const size_t run : joining) {
                if ((runs[run].port.y() < lane) != above) continue;
                const bool takesOver = !onTrack || strength[run] > strength[*onTrack];
                if (onTrack) stops[takesOver ? *onTrack : run].track = turned(*this, runs[run]);
                if (takesOver) onTrack = run;
            }
            if (!onTrack) continue;
            const bool takesOver = !onLane || strength[*onTrack] > strength[*onLane];
            if (onLane) stops[takesOver ? *onLane : *onTrack].lane = x + cornerRadius;
            if (takesOver) onLane = onTrack;
        }
    }
    std::vector<QPainterPath> result;
    for (size_t run = 0; run < runs.size(); ++run) result.push_back(trace(*this, runs[run], stops[run]));
    return result;
}

const RouteLayout::Row* RouteLayout::row(size_t entry) const
{
    return positions[entry] && *positions[entry] < rows.size() && rows[*positions[entry]].entry == entry
        ? &rows[*positions[entry]] : nullptr;
}

const RouteLayout::Bus* RouteLayout::bus(size_t entry) const
{
    return positions[entry] && *positions[entry] < buses.size() && buses[*positions[entry]].entry == entry
        ? &buses[*positions[entry]] : nullptr;
}

RouteLayout layoutRoutes(const RouteModel& model, const RouteListing& listing, const RouteMetrics& metrics,
                         const std::function<QSizeF(size_t)>& busSize)
{
    return Builder(model, listing, metrics, busSize).build();
}

}
