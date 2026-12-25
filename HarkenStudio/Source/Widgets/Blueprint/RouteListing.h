#pragma once

#include "RouteModel.h"

#include <QSet>

namespace harken::studio {

// What an entry under Layers lists below itself: nothing, everything inside that defines its own routing
// with the way there, or its children. Routed is for a whole card, nothing inside it folds then.
enum class RouteFold : uint8_t { Closed, Routed, Open };

// What the user switched, by RouteEntry::key().
struct RouteFolds
{
    QHash<QString, RouteFold> layers;
    QSet<QString> closedBuses;

    bool operator==(const RouteFolds&) const = default;
};

struct RouteListing
{
    struct Row
    {
        size_t entry = 0;
        int depth = 0;
        RouteFold fold = RouteFold::Closed;
        bool foldable = false;
    };

    std::vector<std::vector<Row>> cards;
    std::vector<size_t> buses;
    // For every entry the shown one that speaks for it: itself, or the nearest one above it.
    std::vector<std::optional<size_t>> shownAs;

    bool shows(size_t entry) const { return shownAs[entry] == entry; }
};

RouteListing listRoutes(const RouteModel& model, const RouteFolds& folds, bool hideSounds);

// Only the outermost entry can, and only while there is something to list.
bool canBeRouted(const RouteModel& model, size_t entry, bool hideSounds);

RouteFold nextRouteFold(const RouteModel& model, size_t entry, RouteFold current, bool hideSounds);

// Opens whatever keeps the entry from being listed.
void revealRoute(const RouteModel& model, RouteFolds& folds, size_t entry, bool hideSounds);

}
