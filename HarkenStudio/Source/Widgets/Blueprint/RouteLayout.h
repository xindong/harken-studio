#pragma once

#include "RouteListing.h"

#include <QPainterPath>
#include <QPointF>
#include <QRectF>
#include <QSizeF>

#include <functional>

namespace harken::studio {

struct RouteMetrics
{
    qreal margin = 0;
    qreal fieldSpace = 0; // kept free to the left of the cards
    qreal cardWidth = 0;
    qreal cardSpacing = 0;
    qreal cardFoot = 0; // below the last row
    qreal titleHeight = 0;
    qreal rowHeight = 0;
    qreal shell = 0; // the strip along a card's edge that carries the ports
    qreal trackLead = 0;
    qreal trackSpacing = 0;
    qreal busSpacing = 0; // between columns, room for the bend into a port
    qreal laneSpacing = 0;
    qreal laneClearance = 0;
    qreal cornerRadius = 0;
};

// One line from the port of a shown entry to the Bus its strand leads to.
struct RouteRun
{
    size_t source = 0;
    std::vector<size_t> routes;
    QPointF port;
    std::optional<qreal> track; // where it turns towards the lane
};

// Everything of one kind that goes to one shown Bus. The runs join on their track, then on the lane.
struct RouteStrand
{
    RouteKind kind = RouteKind::Output;
    size_t target = 0;
    qreal lane = 0;
    qreal bend = 0; // where the lane leaves for the port
    qreal cornerRadius = 0;
    QPointF dock;
    std::vector<RouteRun> runs;

    QRectF bounds() const;
    qreal distance(const RouteRun& run, const QPointF& point) const;
    bool crosses(const RouteRun& run, const QRectF& area) const;
    QPainterPath line(const RouteRun& run) const;
    // The same lines without drawing anything twice: a run ends where one at least as strong takes over.
    std::vector<QPainterPath> lines(const std::vector<int>& strength) const;
};

struct RouteLayout
{
    struct Row : RouteListing::Row
    {
        QRectF rect;
        QPointF port;
    };
    struct Card
    {
        QRectF rect;
        size_t firstRow = 0;
        size_t rowCount = 0;
    };
    struct Bus
    {
        size_t entry = 0;
        QRectF rect;
        QPointF input;
        QPointF output;
    };

    std::vector<Card> cards;
    std::vector<Row> rows;
    std::vector<Bus> buses;
    std::vector<RouteStrand> strands;
    std::vector<std::optional<size_t>> positions; // by entry, in `rows` or `buses`
    QRectF bounds;

    const Row* row(size_t entry) const;
    const Bus* bus(size_t entry) const;
};

// `busSize` is what a Bus card needs for its content; the cards of a column share the widest.
RouteLayout layoutRoutes(const RouteModel& model, const RouteListing& listing, const RouteMetrics& metrics,
                         const std::function<QSizeF(size_t bus)>& busSize);

}
