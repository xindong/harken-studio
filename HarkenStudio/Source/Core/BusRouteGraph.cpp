
#include "BusRouteGraph.h"
#include "Components/VMixNode.h"
#include "ObjectRegistry.h"

#include <QSet>

#include <algorithm>
#include <cmath>
#include <set>

namespace harken::studio {

std::optional<BusSendState> captureBusSendState(const ProjectItem& bus)
{
    if (bus.type != ProjectItemType::Bus) return {};
    const auto* mix = bus.comp<VMixNode>();
    if (!mix) return BusSendState{bus.guid(), {}, {}};
    return BusSendState{bus.guid(), mix->sends, mix->sidechains};
}

std::optional<BusRoute> findBusRoute(const BusSendState& state, const QUuid& targetBusGuid, SendType type, bool duckTarget)
{
    const auto& rows = type == SendType::Sidechain ? state.sidechains : state.sends;
    const auto found = std::find_if(rows.begin(), rows.end(), [&](const BusRoute& row) {
        return row.targetBusGuid == targetBusGuid && row.duckTarget == duckTarget;
    });
    return found == rows.end() ? std::nullopt : std::optional{*found};
}

bool restoreBusSendState(ProjectItem& bus, const BusSendState& state)
{
    if (bus.type != ProjectItemType::Bus || bus.guid() != state.bus) return false;
    auto* mix = bus.compOrCreate<VMixNode>();
    mix->setHostItem(&bus);
    mix->sends = state.sends;
    mix->sidechains = state.sidechains;
    constexpr auto sends = harkenplayableproperties::PlayablePropertyIdV1::Sends;
    if (state.sends.empty())
        bus.playablePropertyPresence.Clear(sends);
    else
        bus.playablePropertyPresence.Set(sends);
    return true;
}

BusSendState withoutOutputConflicts(BusSendState state, const QUuid& outputBusGuid)
{
    for (const bool sidechain : {false, true}) {
        const auto conflicts = [&](const BusRoute& route) {
            return !outputBusGuid.isNull() && route.targetBusGuid == outputBusGuid && (!sidechain || route.duckTarget);
        };
        auto& rows = sidechain ? state.sidechains : state.sends;
        std::erase_if(rows, [&](const BusRoute& row) { return conflicts(row.forPlatform({})); });
        for (auto& row : rows) {
            for (auto& [platform, cells] : row.platforms)
                if (conflicts(row.forPlatform(platform))) cells.duckTarget.reset();
            std::erase_if(row.platforms, [](const auto& cell) { return cell.second == BusRouteCells{}; });
        }
    }
    return state;
}

std::optional<std::vector<Send>> effectiveBusSends(const ProjectItem& bus, PlatformScope scope)
{
    if (bus.type != ProjectItemType::Bus) return {};
    const auto* mix = bus.comp<VMixNode>();
    return mix ? mix->effectiveSends(scope) : std::vector<Send>{};
}

std::vector<PlatformScope> busRoutingScopes(const ProjectData& project)
{
    std::vector<PlatformScope> scopes{{}};
    for (const auto& platform : project.platforms) scopes.push_back(platform.id);
    return scopes;
}

QString validateBusRouting(const ProjectData& project, const std::vector<BusSendState>& replacements,
                          const QHash<QUuid, QUuid>& parentOverrides)
{
    QHash<QUuid, const ProjectItem*> byGuid;
    if (!project.registry().empty()) {
        for (const ProjectItem* bus : project.registry().itemsOfType(ProjectItemType::Bus)) {
            if (bus)
                byGuid.insert(bus->guid(), bus);
        }
    } else {
        QSet<const ProjectItem*> visited;
        std::vector<const ProjectItem*> stack;
        if (project.root)
            stack.push_back(project.root.get());
        for (const auto& binding : project.busses()) {
            if (binding.rootItem)
                stack.push_back(binding.rootItem.get());
        }
        while (!stack.empty()) {
            const ProjectItem* item = stack.back();
            stack.pop_back();
            if (!item || visited.contains(item)) continue;
            visited.insert(item);
            if (item->type == ProjectItemType::Bus)
                byGuid.insert(item->guid(), item);
            for (const auto& child : item->children()) {
                if (child)
                    stack.push_back(child.get());
            }
        }
    }
    for (const auto& state : replacements)
        if (!byGuid.contains(state.bus)) return QStringLiteral("Bus Send owner is unavailable");
    const auto stateFor = [&](const ProjectItem& bus) -> std::optional<BusSendState> {
        const auto found = std::find_if(replacements.begin(), replacements.end(), [&](const auto& state) {
            return state.bus == bus.guid();
        });
        return found == replacements.end() ? captureBusSendState(bus) : std::optional{*found};
    };
    const auto rowsValid = [&](const std::vector<BusRoute>& rows) {
        QSet<QUuid> ids;
        for (const auto& row : rows) {
            if (row.id.isNull() || ids.contains(row.id)) return false;
            ids.insert(row.id);
            for (const auto& [platform, cells] : row.platforms)
                if (!ProjectPlatformSemantics::find(project.platforms, platform)) return false;
        }
        return true;
    };
    for (const auto* bus : byGuid) {
        const auto state = stateFor(*bus);
        if (!state || !rowsValid(state->sends) || !rowsValid(state->sidechains))
            return QStringLiteral("Bus Send rows are invalid");
    }
    for (const auto& scope : busRoutingScopes(project)) {
        BusRouteSnapshot routes;
        for (const auto* bus : byGuid) {
            const auto parentOverride = parentOverrides.constFind(bus->guid());
            const auto* parent = parentOverride == parentOverrides.constEnd() ? bus->parent()
                : byGuid.value(parentOverride.value(), nullptr);
            const QUuid output = parent && parent->type == ProjectItemType::Bus ? parent->guid() : QUuid();
            routes.parentOf.insert(bus->guid(), output);
            const auto state = stateFor(*bus);
            const auto routeValid = [&](const BusRoute& route) {
                return !route.targetBusGuid.isNull() && byGuid.contains(route.targetBusGuid)
                    && route.targetBusGuid != bus->guid()
                    && std::isfinite(route.sendLevelDb) && route.sendLevelDb >= -96.0f && route.sendLevelDb <= 24.0f;
            };
            std::set<QUuid> sendTargets;
            for (const auto& row : state->sends) {
                const auto route = row.forPlatform(scope);
                if (!routeValid(route) || route.targetBusGuid == output || !sendTargets.insert(route.targetBusGuid).second)
                    return QStringLiteral("Bus Send has an invalid target, volume, or output conflict");
                routes.sendTargets[bus->guid()].push_back(route.targetBusGuid);
            }
            std::set<std::pair<QUuid, bool>> sidechainTargets;
            for (const auto& row : state->sidechains) {
                const auto route = row.forPlatform(scope);
                if (!routeValid(route) || (route.duckTarget && route.targetBusGuid == output)
                    || !sidechainTargets.emplace(route.targetBusGuid, route.duckTarget).second)
                    return QStringLiteral("Bus Sidechain has an invalid target, Target Ducking setting, volume, or output conflict");
                routes.sendTargets[bus->guid()].push_back(route.targetBusGuid);
            }
        }
        if (!findBusRouteCycle(routes).isEmpty()) return QStringLiteral("Bus routing would create a cycle");
    }
    return {};
}

namespace {

void appendOutEdges(const BusRouteSnapshot& g, const QUuid& busGuid, QVector<QUuid>& out)
{
    const QUuid parent = g.parentOf.value(busGuid);
    if (!parent.isNull()) out.push_back(parent);
    auto it = g.sendTargets.constFind(busGuid);
    if (it != g.sendTargets.constEnd()) out.append(it.value());
}

}

bool busFlowReaches(const BusRouteSnapshot& g, const QUuid& startBusGuid, const QUuid& targetBusGuid)
{
    if (startBusGuid.isNull() || targetBusGuid.isNull()) return false;
    if (startBusGuid == targetBusGuid) return true;

    QSet<QUuid> visited;
    QVector<QUuid> stack;
    stack.push_back(startBusGuid);
    visited.insert(startBusGuid);

    while (!stack.isEmpty()) {
        const QUuid cur = stack.takeLast();
        QVector<QUuid> next;
        appendOutEdges(g, cur, next);
        for (const QUuid& n : next) {
            if (n == targetBusGuid) return true;
            if (visited.contains(n)) continue;
            visited.insert(n);
            stack.push_back(n);
        }
    }
    return false;
}

QVector<QUuid> findBusRouteCycle(const BusRouteSnapshot& g)
{
    QSet<QUuid> nodes;
    for (auto it = g.parentOf.constBegin(); it != g.parentOf.constEnd(); ++it)
        nodes.insert(it.key());
    for (auto it = g.sendTargets.constBegin(); it != g.sendTargets.constEnd(); ++it)
        nodes.insert(it.key());

    QHash<QUuid, int> inDegree;
    for (const QUuid& n : nodes) inDegree.insert(n, 0);
    for (const QUuid& n : nodes) {
        QVector<QUuid> next;
        appendOutEdges(g, n, next);
        for (const QUuid& t : next) {
            if (nodes.contains(t)) ++inDegree[t];
        }
    }

    QVector<QUuid> queue;
    for (auto it = inDegree.constBegin(); it != inDegree.constEnd(); ++it)
        if (it.value() == 0) queue.push_back(it.key());

    QSet<QUuid> remaining = nodes;
    while (!queue.isEmpty()) {
        const QUuid cur = queue.takeLast();
        remaining.remove(cur);
        QVector<QUuid> next;
        appendOutEdges(g, cur, next);
        for (const QUuid& t : next) {
            if (!remaining.contains(t)) continue;
            if (--inDegree[t] == 0) queue.push_back(t);
        }
    }

    QVector<QUuid> cycle(remaining.begin(), remaining.end());
    std::sort(cycle.begin(), cycle.end());
    return cycle;
}

}
