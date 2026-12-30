#include "RouteRelation.h"

#include "Core/ObjectRegistry.h"

#include <algorithm>
#include <set>

namespace harken::studio {
namespace {

class Relation
{
public:
    explicit Relation(const RouteModel& model)
        : model_(model), incoming_(model.entries.size())
    {
        result_.entries.resize(model.entries.size());
        result_.routes.resize(model.routes.size());
        result_.counted.resize(model.entries.size());
        result_.inside.resize(model.entries.size());
        for (size_t route = 0; route < model.routes.size(); ++route)
            incoming_[model.routes[route].target].push_back(route);
    }

    RouteRelation relate(const RouteSubjects& subjects)
    {
        for (const size_t entry : subjects.selected) {
            if (model_.entries[entry].isBus()) {
                followBack(entry);
                followOn(entry);
            } else {
                result_.counted[entry] = true;
                for (size_t object = entry; object < model_.entries[entry].end; ++object) startAt(object);
            }
        }
        for (const size_t route : subjects.routes) {
            result_.routes[route] = true;
            addUsers(route);
            followOn(model_.routes[route].target);
        }
        for (const size_t entry : subjects.users) {
            result_.counted[entry] = true;
            if (model_.entries[entry].isBus()) followOn(entry);
            else startAt(entry);
        }

        for (size_t entry = model_.entries.size(); entry-- > 0;) { // children before what they are inside of
            const auto above = model_.entries[entry].parent;
            if (!above) continue;
            if (result_.entries[entry]) result_.entries[*above] = true;
            result_.inside[*above] += result_.inside[entry] + (result_.counted[entry] ? 1 : 0);
        }
        for (const size_t bus : reached_) result_.entries[bus] = true;
        return std::move(result_);
    }

private:
    void startAt(size_t object)
    {
        result_.entries[object] = true;
        for (const auto kind : kRouteKinds) {
            for (const size_t route : model_.entries[*model_.entries[object].definers[static_cast<size_t>(kind)]].routes) {
                if (model_.routes[route].kind != kind) continue;
                result_.routes[route] = true;
                followOn(model_.routes[route].target);
            }
        }
    }

    // Everything that sends through the route.
    void addUsers(size_t route)
    {
        const auto& [kind, source, target, edges] = model_.routes[route];
        if (model_.entries[source].isBus()) {
            followBack(source);
            return;
        }
        for (size_t object = source; object < model_.entries[source].end; ++object)
            if (model_.entries[object].definers[static_cast<size_t>(kind)] == source)
                result_.entries[object] = result_.counted[object] = true;
    }

    void followOn(size_t bus)
    {
        if (!onward_.insert(bus).second) return;
        reached_.insert(bus);
        for (const size_t route : model_.entries[bus].routes) {
            result_.routes[route] = true;
            followOn(model_.routes[route].target);
        }
    }

    void followBack(size_t bus)
    {
        if (!backward_.insert(bus).second) return;
        reached_.insert(bus);
        for (const size_t route : incoming_[bus]) {
            result_.routes[route] = true;
            addUsers(route);
        }
    }

    const RouteModel& model_;
    std::vector<std::vector<size_t>> incoming_;
    std::set<size_t> onward_;
    std::set<size_t> backward_;
    std::set<size_t> reached_;
    RouteRelation result_;
};

}

RouteRelation relateRoutes(const RouteModel& model, const RouteSubjects& subjects)
{
    return Relation(model).relate(subjects);
}

std::vector<QUuid> routeUsers(const ProjectData& project, const std::vector<const ProjectItem*>& items)
{
    const auto& registry = project.registry();
    std::vector<QUuid> users;
    std::vector<const ProjectItem*> actions;
    for (const auto* item : items) {
        if (item->type == ProjectItemType::Action) {
            actions.push_back(item);
            continue;
        }
        for (const auto& reference : registry.referencesTo(item->guid())) users.push_back(reference.source);
    }
    for (size_t next = 0; next < actions.size(); ++next) {
        for (const auto& reference : registry.referencesFrom(actions[next]->guid())) {
            if (reference.role != RefRole::ActionTarget) continue;
            const auto* target = registry.item(reference.target);
            if (!target || target->type != ProjectItemType::Action) users.push_back(reference.target);
            else if (std::find(actions.begin(), actions.end(), target) == actions.end()) actions.push_back(target);
        }
    }
    return users;
}

}
