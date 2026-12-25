#include "RouteListing.h"

#include <algorithm>

namespace harken::studio {
namespace {

class Lister
{
public:
    Lister(const RouteModel& model, const RouteFolds& folds, bool hideSounds)
        : model_(model), folds_(folds), hideSounds_(hideSounds)
    {
    }

    RouteListing list()
    {
        result_.shownAs.resize(model_.entries.size());
        for (const size_t entry : model_.layers) {
            if (!listable(entry)) continue;
            result_.cards.emplace_back();
            addRow(entry, 0, RouteFold::Closed);
        }
        if (model_.master) addBus(*model_.master);
        for (size_t entry = 0; entry < model_.entries.size(); ++entry) {
            const auto parent = model_.entries[entry].parent;
            if (!result_.shownAs[entry] && parent) result_.shownAs[entry] = result_.shownAs[*parent];
        }
        return std::move(result_);
    }

    RouteFold fold(size_t entry) const
    {
        const auto fold = folds_.layers.value(model_.entries[entry].key(), RouteFold::Closed);
        return (fold == RouteFold::Routed ? canBeRouted(entry) : foldable(entry)) ? fold : RouteFold::Closed;
    }

    bool canBeRouted(size_t entry) const
    {
        return !model_.entries[entry].parent && leadsToRouting(entry);
    }

    bool listable(size_t entry) const
    {
        return !hideSounds_ || model_.entries[entry].type != ProjectItemType::Sound;
    }

    bool lists(RouteFold fold, size_t child) const
    {
        return listable(child) && (fold == RouteFold::Open
            || (fold == RouteFold::Routed && (model_.ownsRouting(child) || leadsToRouting(child))));
    }

private:
    bool leadsToRouting(size_t entry) const
    {
        for (size_t inside = entry + 1; inside < model_.entries[entry].end; ++inside)
            if (listable(inside) && model_.ownsRouting(inside)) return true;
        return false;
    }

    bool foldable(size_t entry) const
    {
        const auto& children = model_.entries[entry].children;
        return std::any_of(children.begin(), children.end(), [&](size_t child) { return listable(child); });
    }

    void addRow(size_t entry, int depth, RouteFold above)
    {
        const bool routed = above == RouteFold::Routed;
        const auto current = routed ? RouteFold::Routed : fold(entry);
        result_.shownAs[entry] = entry;
        result_.cards.back().push_back({entry, depth, current, !routed && foldable(entry)});
        for (const size_t child : model_.entries[entry].children)
            if (lists(current, child)) addRow(child, depth + 1, current);
    }

    void addBus(size_t entry)
    {
        result_.shownAs[entry] = entry;
        result_.buses.push_back(entry);
        if (folds_.closedBuses.contains(model_.entries[entry].key())) return;
        for (const size_t child : model_.entries[entry].children) addBus(child);
    }

    const RouteModel& model_;
    const RouteFolds& folds_;
    bool hideSounds_ = false;
    RouteListing result_;
};

}

RouteListing listRoutes(const RouteModel& model, const RouteFolds& folds, bool hideSounds)
{
    return Lister(model, folds, hideSounds).list();
}

bool canBeRouted(const RouteModel& model, size_t entry, bool hideSounds)
{
    return Lister(model, {}, hideSounds).canBeRouted(entry);
}

RouteFold nextRouteFold(const RouteModel& model, size_t entry, RouteFold current, bool hideSounds)
{
    if (current == RouteFold::Open) return RouteFold::Closed;
    return current == RouteFold::Closed && canBeRouted(model, entry, hideSounds) ? RouteFold::Routed : RouteFold::Open;
}

void revealRoute(const RouteModel& model, RouteFolds& folds, size_t entry, bool hideSounds)
{
    size_t outermost = entry;
    std::vector<QString> above;
    while (const auto parent = model.entries[outermost].parent) {
        outermost = *parent;
        above.push_back(model.entries[outermost].key());
    }
    if (model.entries[entry].isBus()) {
        for (const auto& bus : above) folds.closedBuses.remove(bus);
        return;
    }
    const Lister lister(model, folds, hideSounds);
    if (!lister.listable(entry)
        || (lister.fold(outermost) == RouteFold::Routed && lister.lists(RouteFold::Routed, entry))) return;
    for (const auto& object : above) folds.layers.insert(object, RouteFold::Open);
}

}
