#pragma once

#include "ProjectTypes.h"

#include <QHash>
#include <QString>
#include <QUuid>
#include <QVector>

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <vector>

namespace harken::studio {

enum class ObjectKind : uint8_t
{
    Item,
    Clip,
    Marker,
    Binding,
    Effect
};

struct ObjectEntry
{
    QUuid guid;
    ObjectKind kind = ObjectKind::Item;
    ProjectItem* item = nullptr;
    QUuid owner;
};

class ObjectRegistry
{
public:
    ProjectItem* item(const QUuid& guid) const;
    const ObjectEntry* entry(const QUuid& guid) const;
    const std::vector<ProjectItem*>& itemsOfType(ProjectItem::Type type) const;
    ProjectItem* callable(ProjectItem::Type type, const QString& name) const;

    bool empty() const { return entries_.isEmpty(); }
    size_t size() const { return static_cast<size_t>(entries_.size()); }

    bool loadFromProject(const ProjectData& project, QString* error = nullptr,
                         bool strictObjectIds = false);
    static bool validateProject(const ProjectData& project, QString* error = nullptr,
                                bool strictObjectIds = false);

    void clear();
    void registerSubtree(ProjectItem* root);
    void unregisterSubtree(const ProjectItem* root);
    void refreshSubobjects(ProjectItem* item);
    void updateCallableName(ProjectItem* item, const QString& oldName);
    void setRootBindingIndex(const QUuid& guid, size_t index);
    void removeRootBindingIndex(const QUuid& guid);
    std::optional<size_t> rootBindingIndex(const QUuid& guid) const;

private:
    static constexpr size_t kTypeCount = 12;

    static size_t typeIndex(ProjectItem::Type type);
    static bool isCallableType(ProjectItem::Type type);
    static QString callableKey(ProjectItem::Type type, const QString& name);

    void addTypeEntry(ProjectItem* item);
    void removeTypeEntry(const ProjectItem* item);
    void registerItemUnchecked(ProjectItem* item);
    void unregisterItemUnchecked(const ProjectItem* item);
    void registerSubobjectsUnchecked(ProjectItem* item);
    void unregisterSubobjects(const QUuid& ownerGuid);

    QHash<QUuid, ObjectEntry> entries_;
    std::array<std::vector<ProjectItem*>, kTypeCount> itemsByType_;
    QHash<QUuid, size_t> typePositions_;
    QHash<QString, QUuid> callableNames_;
    QHash<QUuid, QVector<QUuid>> ownedSubobjects_;
    QHash<QUuid, size_t> rootBindingIndices_;
};

}
