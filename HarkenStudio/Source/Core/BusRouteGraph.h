
#pragma once

#include "ProjectTypes.h"
#include <QHash>
#include <QVector>

#include <cstdint>

namespace harken::studio {

struct BusSendState
{
    QUuid bus;
    std::vector<BusRoute> sends;
    std::vector<BusRoute> sidechains;
    bool operator==(const BusSendState&) const = default;
};

std::optional<BusSendState> captureBusSendState(const ProjectItem& bus);
std::optional<BusRoute> findBusRoute(const BusSendState& state, const QUuid& targetBusGuid, SendType type, bool duckTarget);
bool restoreBusSendState(ProjectItem& bus, const BusSendState& state);
BusSendState withoutOutputConflicts(BusSendState state, const QUuid& outputBusGuid);
std::optional<std::vector<Send>> effectiveBusSends(const ProjectItem& bus, PlatformScope scope = {});
std::vector<PlatformScope> busRoutingScopes(const ProjectData& project);
QString validateBusRouting(const ProjectData& project,
    const std::vector<BusSendState>& replacements = {},
    const QHash<QUuid, QUuid>& parentOverrides = {});

struct BusRouteSnapshot
{
    QHash<QUuid, QUuid> parentOf;
    QHash<QUuid, QVector<QUuid>> sendTargets;
};

bool busFlowReaches(const BusRouteSnapshot& g, const QUuid& startBusGuid, const QUuid& targetBusGuid);

QVector<QUuid> findBusRouteCycle(const BusRouteSnapshot& g);

}
