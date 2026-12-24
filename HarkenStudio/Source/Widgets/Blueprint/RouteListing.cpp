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

    RouteFold fold(size_t entry, RouteFold above) const
    {
        const auto chosen = folds_.layers.constFind(model_.entries[entry].key());
        const auto fold = chosen != folds_.layers.cend() ? *chosen
            : above == RouteFold::Routed ? RouteFold::Routed : RouteFold::Closed;
        return !foldable(entry) || (fold == RouteFold::Routed && !leadsToRouting(entry)) ? RouteFold::Closed : fold;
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

    bool leadsToRouting(size_t entry) const
    {
        for (size_t inside = entry + 1; inside < model_.entries[entry].end; ++inside)
            if (listable(inside) && model_.ownsRouting(inside)) return true;
        return false;
    }

private:
    bool foldable(size_t entry) const
    {
        const auto& children = model_.entries[entry].children;
        return std::any_of(children.begin(), children.end(), [&](size_t child) { return listable(child); });
    }

    void addRow(size_t entry, int depth, RouteFold above)
    {
        const auto current = fold(entry, above);
        result_.shownAs[entry] = entry;
        result_.cards.back().push_back({entry, depth, current, foldable(entry)});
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

RouteFold nextRouteFold(const RouteModel& model, size_t entry, RouteFold current, bool hideSounds)
{
    if (current == RouteFold::Open) return RouteFold::Closed;
    return current == RouteFold::Closed && Lister(model, {}, hideSounds).leadsToRouting(entry)
        ? RouteFold::Routed : RouteFold::Open;
}

void revealRoute(const RouteModel& model, RouteFolds& folds, size_t entry, bool hideSounds)
{
    std::vector<size_t> above;
    for (auto parent = model.entries[entry].parent; parent; parent = model.entries[*parent].parent)
        above.insert(above.begin(), *parent);
    if (model.entries[entry].isBus()) {
        for (const size_t bus : above) folds.closedBuses.remove(model.entries[bus].key());
        return;
    }
    const Lister lister(model, folds, hideSounds);
    auto fold = RouteFold::Closed;
    for (size_t level = 0; level < above.size(); ++level) {
        const size_t next = level + 1 < above.size() ? above[level + 1] : entry;
        fold = lister.fold(above[level], fold);
        if (!lister.listable(next) || lister.lists(fold, next)) continue;
        fold = RouteFold::Open;
        folds.layers.insert(model.entries[above[level]].key(), fold);
    }
}

}
