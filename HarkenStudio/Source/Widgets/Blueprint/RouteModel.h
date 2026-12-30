#pragma once

#include "SignalPathGraph.h"

#include <QHash>
#include <QString>

#include <array>
#include <cstdint>
#include <optional>
#include <vector>

namespace harken::studio {

enum class RouteKind : uint8_t { Output, Send, Sidechain };
inline constexpr std::array kRouteKinds{RouteKind::Output, RouteKind::Send, RouteKind::Sidechain};

// An object or a Folder under Layers, or a Bus.
struct RouteEntry
{
    QUuid guid;
    const PhysicalFolder* folder = nullptr;
    QString folderPath;
    ProjectItemType type = ProjectItemType::None;
    QString name;
    const char* icon = nullptr;
    std::optional<size_t> parent;
    std::vector<size_t> children;
    size_t end = 0; // everything inside is numbered from the entry's own index + 1 up to here
    size_t objectCount = 0;
    std::array<std::optional<size_t>, kRouteKinds.size()> definers;
    std::vector<size_t> routes;

    bool isFolder() const { return folder; }
    bool isBus() const { return type == ProjectItemType::Bus; }
    // Stays the same when the project is reopened.
    QString key() const { return isFolder() ? folderPath : guid.toString(QUuid::WithoutBraces); }
};

struct Route
{
    RouteKind kind = RouteKind::Output;
    size_t source = 0; // the entry that defines it
    size_t target = 0;
    std::vector<size_t> edges;
};

struct RouteModel
{
    SignalPathGraph graph;
    std::vector<RouteEntry> entries;
    std::vector<size_t> layers; // first level, in Explorer order
    std::optional<size_t> master;
    std::vector<Route> routes;
    QHash<QUuid, size_t> indices;

    std::optional<size_t> find(const QUuid& guid) const;
    bool defines(size_t entry, RouteKind kind) const;
    bool ownsRouting(size_t entry) const;
};

RouteModel buildRouteModel(const ProjectData& project, FieldGroupScope platform = {});

}
