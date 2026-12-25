#include "RouteModel.h"

#include "SignalPathScope.h"
#include "Core/FieldGroupProjectAdapter.h"
#include "Core/ItemTypeCatalog.h"

#include <algorithm>
#include <map>
#include <tuple>

namespace harken::studio {
namespace {

class Builder
{
public:
    Builder(const ProjectData& project, FieldGroupScope platform)
        : project_(project), platform_(platform),
          groups_(std::make_shared<const FieldGroupEffectiveSnapshot>(
              buildFieldGroupEffectiveSnapshot(project, platform)))
    {
    }

    RouteModel build()
    {
        for (const auto& binding : project_.layers())
            if (binding.rootItem) roots_[project_.objectFolder(binding.rootItem.get())].push_back(binding.rootItem.get());
        for (const auto* folder : project_.folderRootsForBucket(QStringLiteral("Layers")))
            model_.layers.push_back(addFolder(*folder, {}));
        for (const auto* item : roots_.value(nullptr))
            model_.layers.push_back(addItem(*item, {}));
        for (const auto& binding : project_.busses())
            if (binding.rootItem) model_.master = addItem(*binding.rootItem, {});
        addRoutes();
        return std::move(model_);
    }

private:
    size_t addEntry(RouteEntry entry, std::optional<size_t> parent)
    {
        const size_t index = model_.entries.size();
        entry.parent = parent;
        model_.entries.push_back(std::move(entry));
        if (parent) model_.entries[*parent].children.push_back(index);
        return index;
    }

    void close(size_t index)
    {
        auto& entry = model_.entries[index];
        entry.end = model_.entries.size();
        for (const size_t child : entry.children)
            entry.objectCount += model_.entries[child].objectCount + (model_.entries[child].isFolder() ? 0 : 1);
    }

    size_t addFolder(const PhysicalFolder& folder, std::optional<size_t> parent)
    {
        RouteEntry entry;
        entry.folder = &folder;
        entry.folderPath = project_.folderRelPath(&folder);
        entry.name = folder.name;
        const size_t index = addEntry(std::move(entry), parent);
        for (const auto& child : folder.children) addFolder(*child, index);
        for (const auto* item : roots_.value(&folder)) addItem(*item, index);
        close(index);
        return index;
    }

    size_t addItem(const ProjectItem& item, std::optional<size_t> parent)
    {
        RouteEntry entry;
        entry.guid = item.guid();
        entry.type = item.type;
        entry.name = item.name();
        entry.icon = iconLogicalIdForItem(item);
        const size_t index = addEntry(std::move(entry), parent);
        model_.indices.insert(item.guid(), index);
        for (const auto kind : kRouteKinds)
            model_.entries[index].definers[static_cast<size_t>(kind)] = definer(item, index, kind);
        for (const auto& child : item.children()) addItem(*child, index);
        close(index);
        return index;
    }

    size_t definer(const ProjectItem& item, size_t index, RouteKind kind) const
    {
        if (!item.parent() || item.type == ProjectItemType::Bus) return index;
        const auto found = groups_->definitions.find(toFieldGroupGuid(item.guid()));
        if (found != groups_->definitions.end()) {
            const auto& groups = found->second;
            const auto& source = kind == RouteKind::Output ? groups.outputSource
                : kind == RouteKind::Send ? groups.sendSource : groups.sidechainSource;
            if (!source.isDefault) return *model_.find(fromFieldGroupGuid(source.definition));
        }
        for (const auto* child = &item; child->parent(); child = child->parent())
            index = *model_.entries[index].parent;
        return index;
    }

    void addRoutes()
    {
        auto sources = projectSignalPathSources(project_,
            platform_ ? PlatformScope{fromFieldGroupGuid(*platform_)} : std::nullopt);
        // Routing that everything inside replaces with its own is on no path, but it is defined all the same.
        for (size_t index = 0; index < model_.entries.size(); ++index) {
            const auto& entry = model_.entries[index];
            if (!entry.isBus() && !entry.children.empty() && model_.ownsRouting(index))
                sources.push_back({entry.guid, {}});
        }
        std::vector<QUuid> busRoots;
        if (model_.master) busRoots.push_back(model_.entries[*model_.master].guid);
        model_.graph = buildSignalPathGraph(project_, sources, platform_, busRoots, groups_);

        const auto& graph = model_.graph;
        std::map<std::tuple<size_t, RouteKind, size_t>, size_t> known;
        for (size_t index = 0; index < graph.edges.size(); ++index) {
            const auto& edge = graph.edges[index];
            if (edge.kind == SignalPathEdgeKind::Through) continue;
            const auto kind = edge.kind == SignalPathEdgeKind::Output ? RouteKind::Output
                : edge.type == SendType::Sidechain ? RouteKind::Sidechain : RouteKind::Send;
            const size_t from = *model_.find(graph.nodes[edge.from.occurrenceIndex].key.objectGuid);
            const size_t source = model_.find(edge.routingSource->objectGuid).value_or(from);
            const size_t target = *model_.find(graph.nodes[edge.to.occurrenceIndex].key.objectGuid);
            const auto [route, added] = known.try_emplace({source, kind, target}, model_.routes.size());
            if (added) {
                model_.routes.push_back({kind, source, target, {}});
                model_.entries[source].routes.push_back(route->second);
            }
            model_.routes[route->second].edges.push_back(index);
        }
    }

    const ProjectData& project_;
    FieldGroupScope platform_;
    std::shared_ptr<const FieldGroupEffectiveSnapshot> groups_;
    QHash<const PhysicalFolder*, std::vector<const ProjectItem*>> roots_;
    RouteModel model_;
};

}

std::optional<size_t> RouteModel::find(const QUuid& guid) const
{
    const auto found = indices.constFind(guid);
    return found == indices.cend() ? std::nullopt : std::optional{*found};
}

bool RouteModel::defines(size_t entry, RouteKind kind) const
{
    return entries[entry].definers[static_cast<size_t>(kind)] == entry;
}

bool RouteModel::ownsRouting(size_t entry) const
{
    return std::any_of(kRouteKinds.begin(), kRouteKinds.end(),
                       [&](RouteKind kind) { return defines(entry, kind); });
}

RouteModel buildRouteModel(const ProjectData& project, FieldGroupScope platform)
{
    return Builder(project, platform).build();
}

}
