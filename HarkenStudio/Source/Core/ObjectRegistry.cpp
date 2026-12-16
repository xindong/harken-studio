#include "ObjectRegistry.h"

#include "Components/VMixNode.h"
#include "Components/VSegment.h"
#include "Components/VTrack.h"
#include "ItemTypeCatalog.h"
#include "NameValidator.h"

#include <QSet>

#include <algorithm>
#include <functional>

namespace harken::studio {

namespace {

const std::vector<ProjectItem*> kEmptyItems;

const std::vector<ProjectFileBinding>* bucketFor(const ProjectData& project,
                                                 ItemTypeCatalog::Bucket bucket)
{
    switch (bucket) {
    case ItemTypeCatalog::Bucket::Layers:       return &project.layers;
    case ItemTypeCatalog::Bucket::Busses:       return &project.busses;
    case ItemTypeCatalog::Bucket::Actions:      return &project.actions;
    case ItemTypeCatalog::Bucket::Variables:    return &project.variables;
    case ItemTypeCatalog::Bucket::Attenuations: return &project.attenuationItems;
    case ItemTypeCatalog::Bucket::Effects:      return &project.effectItems;
    case ItemTypeCatalog::Bucket::Conversions:  return &project.conversionItems;
    case ItemTypeCatalog::Bucket::None:         return nullptr;
    }
    return nullptr;
}

}

size_t ObjectRegistry::typeIndex(ProjectItem::Type type)
{
    return static_cast<size_t>(type);
}

bool ObjectRegistry::isCallableType(ProjectItem::Type type)
{
    return type == ProjectItem::Type::Action || type == ProjectItem::Type::Variable;
}

QString ObjectRegistry::callableKey(ProjectItem::Type type, const QString& name)
{
    return ItemTypeCatalog::canonicalName(type) + QChar('\0') + name;
}

ProjectItem* ObjectRegistry::item(const QUuid& guid) const
{
    if (guid.isNull()) return nullptr;
    const auto it = entries_.constFind(guid);
    if (it == entries_.cend() || it->kind != ObjectKind::Item) return nullptr;
    return it->item;
}

const ObjectEntry* ObjectRegistry::entry(const QUuid& guid) const
{
    if (guid.isNull()) return nullptr;
    const auto it = entries_.constFind(guid);
    return it == entries_.cend() ? nullptr : &it.value();
}

const std::vector<ProjectItem*>& ObjectRegistry::itemsOfType(ProjectItem::Type type) const
{
    const size_t idx = typeIndex(type);
    if (idx >= kTypeCount) return kEmptyItems;
    return itemsByType_[idx];
}

ProjectItem* ObjectRegistry::callable(ProjectItem::Type type, const QString& name) const
{
    if (!isCallableType(type) || name.isEmpty()) return nullptr;
    const auto it = callableNames_.constFind(callableKey(type, name));
    if (it == callableNames_.cend()) return nullptr;
    return item(it.value());
}

void ObjectRegistry::clear()
{
    entries_.clear();
    for (auto& list : itemsByType_) list.clear();
    typePositions_.clear();
    callableNames_.clear();
    ownedSubobjects_.clear();
    rootBindingIndices_.clear();
}

void ObjectRegistry::addTypeEntry(ProjectItem* item)
{
    if (!item || item->guid.isNull()) return;
    const size_t idx = typeIndex(item->type);
    if (idx >= kTypeCount) return;
    auto& list = itemsByType_[idx];
    typePositions_.insert(item->guid, list.size());
    list.push_back(item);
}

void ObjectRegistry::removeTypeEntry(const ProjectItem* item)
{
    if (!item || item->guid.isNull()) return;
    const auto posIt = typePositions_.constFind(item->guid);
    if (posIt == typePositions_.cend()) return;
    const size_t pos = posIt.value();
    const size_t idx = typeIndex(item->type);
    if (idx < kTypeCount) {
        auto& list = itemsByType_[idx];
        if (pos < list.size() && list[pos] == item) {
            const size_t last = list.size() - 1;
            if (pos != last) {
                ProjectItem* moved = list[last];
                list[pos] = moved;
                if (moved) typePositions_.insert(moved->guid, pos);
            }
            list.pop_back();
        }
    }
    typePositions_.remove(item->guid);
}

void ObjectRegistry::registerSubobjectsUnchecked(ProjectItem* item)
{
    if (!item || item->guid.isNull()) return;
    QVector<QUuid> subobjects;
    const auto addSub = [&](const QUuid& guid, ObjectKind kind) {
        if (guid.isNull()) return;
        entries_.insert(guid, ObjectEntry{guid, kind, item, item->guid});
        subobjects.push_back(guid);
    };
    if (const auto* mix = item->comp<VMixNode>()) {
        for (const auto& binding : mix->bindings.entries()) {
            if (binding.typed && !binding.guid.isNull())
                addSub(binding.guid, ObjectKind::Binding);
        }
        QSet<QUuid> effectGuids;
        const auto collectEffects = [&](const EffectChainLedger& effects, FieldGroupScope) {
            for (const auto& effect : effects.entries()) {
                if (!effect.typed || effect.guid.isNull() || effectGuids.contains(effect.guid))
                    continue;
                effectGuids.insert(effect.guid);
                addSub(effect.guid, ObjectKind::Effect);
            }
        };
        collectEffects(mix->effects, {});
        for (const auto& [platform, effects] : mix->effectPlatforms)
            collectEffects(effects, {});
        VisitAuthoredEffectChains(item->fieldGroups, collectEffects);
    }
    if (const auto* timeline = item->comp<VTrack>()) {
        for (const auto& clip : timeline->clips.items)
            addSub(clip.clipGuid, ObjectKind::Clip);
    }
    if (const auto* timeline = item->comp<VSegment>()) {
        for (const auto& marker : timeline->markers.items)
            addSub(marker.markerGuid, ObjectKind::Marker);
    }
    if (!subobjects.isEmpty())
        ownedSubobjects_.insert(item->guid, std::move(subobjects));
}

void ObjectRegistry::unregisterSubobjects(const QUuid& ownerGuid)
{
    const auto it = ownedSubobjects_.find(ownerGuid);
    if (it == ownedSubobjects_.end()) return;
    for (const QUuid& subGuid : it.value()) {
        const auto entryIt = entries_.constFind(subGuid);
        if (entryIt != entries_.cend() && entryIt->owner == ownerGuid)
            entries_.erase(entryIt);
    }
    ownedSubobjects_.erase(it);
}

void ObjectRegistry::registerItemUnchecked(ProjectItem* item)
{
    if (!item || item->guid.isNull()) return;
    const auto existing = entries_.constFind(item->guid);
    if (existing != entries_.cend() && existing->kind == ObjectKind::Item) {
        if (existing->item == item) {
            refreshSubobjects(item);
            return;
        }
        removeTypeEntry(existing->item);
    }
    entries_.insert(item->guid, ObjectEntry{item->guid, ObjectKind::Item, item, {}});
    addTypeEntry(item);
    if (isCallableType(item->type) && !item->name.isEmpty())
        callableNames_.insert(callableKey(item->type, item->name), item->guid);
    registerSubobjectsUnchecked(item);
}

void ObjectRegistry::unregisterItemUnchecked(const ProjectItem* item)
{
    if (!item || item->guid.isNull()) return;
    unregisterSubobjects(item->guid);
    const auto existing = entries_.constFind(item->guid);
    if (existing != entries_.cend() && existing->kind == ObjectKind::Item
        && existing->item == item) {
        entries_.erase(existing);
    }
    removeTypeEntry(item);
    if (isCallableType(item->type)) {
        const QString key = callableKey(item->type, item->name);
        const auto callableIt = callableNames_.constFind(key);
        if (callableIt != callableNames_.cend() && callableIt.value() == item->guid)
            callableNames_.erase(callableIt);
    }
    rootBindingIndices_.remove(item->guid);
}

void ObjectRegistry::registerSubtree(ProjectItem* root)
{
    if (!root) return;
    registerItemUnchecked(root);
    for (const auto& child : root->children)
        registerSubtree(child.get());
}

void ObjectRegistry::unregisterSubtree(const ProjectItem* root)
{
    if (!root) return;
    for (const auto& child : root->children)
        unregisterSubtree(child.get());
    unregisterItemUnchecked(root);
}

void ObjectRegistry::refreshSubobjects(ProjectItem* item)
{
    if (!item || item->guid.isNull()) return;
    const auto existing = entries_.constFind(item->guid);
    if (existing == entries_.cend() || existing->kind != ObjectKind::Item
        || existing->item != item) {
        return;
    }
    unregisterSubobjects(item->guid);
    registerSubobjectsUnchecked(item);
}

void ObjectRegistry::updateCallableName(ProjectItem* item, const QString& oldName)
{
    if (!item || !isCallableType(item->type) || item->guid.isNull()) return;
    if (!oldName.isEmpty()) {
        const QString oldKey = callableKey(item->type, oldName);
        const auto oldIt = callableNames_.constFind(oldKey);
        if (oldIt != callableNames_.cend() && oldIt.value() == item->guid)
            callableNames_.erase(oldIt);
    }
    if (!item->name.isEmpty())
        callableNames_.insert(callableKey(item->type, item->name), item->guid);
}

void ObjectRegistry::setRootBindingIndex(const QUuid& guid, size_t index)
{
    if (!guid.isNull()) rootBindingIndices_.insert(guid, index);
}

void ObjectRegistry::removeRootBindingIndex(const QUuid& guid)
{
    if (!guid.isNull()) rootBindingIndices_.remove(guid);
}

std::optional<size_t> ObjectRegistry::rootBindingIndex(const QUuid& guid) const
{
    if (guid.isNull()) return std::nullopt;
    const auto it = rootBindingIndices_.constFind(guid);
    if (it == rootBindingIndices_.cend()) return std::nullopt;
    return it.value();
}

bool ObjectRegistry::loadFromProject(const ProjectData& project, QString* error,
                                     bool strictObjectIds)
{
    ObjectRegistry next;
    qsizetype estimatedRoots = 0;
    for (const ItemTypeCatalog::Bucket bucket : ItemTypeCatalog::allBuckets()) {
        if (const auto* bindings = bucketFor(project, bucket))
            estimatedRoots += static_cast<qsizetype>(bindings->size());
    }
    if (estimatedRoots > 0) {
        next.entries_.reserve(estimatedRoots * 2);
        next.typePositions_.reserve(estimatedRoots * 2);
        next.rootBindingIndices_.reserve(estimatedRoots);
    }

    QSet<const ProjectItem*> visited;
    QSet<uint32_t> objectIds;
    uint32_t maxObjectId = 0;
    if (strictObjectIds && estimatedRoots > 0) {
        visited.reserve(estimatedRoots * 2);
        objectIds.reserve(estimatedRoots * 2);
    }

    auto claim = [&](const QUuid& guid, ObjectKind kind, ProjectItem* ownerItem,
                     const QUuid& ownerGuid) -> bool {
        if (runtimeObjectId(guid) == harken::studio::types::kMasterBusObjectId) {
            if (error) *error = QStringLiteral("The Runtime output root UUID is reserved");
            return false;
        }
        if (guid.isNull() || next.entries_.contains(guid)) {
            if (error) {
                *error = QStringLiteral("Project contains a missing or duplicate object UUID: %1")
                             .arg(guid.toString(QUuid::WithoutBraces));
            }
            return false;
        }
        next.entries_.insert(guid, ObjectEntry{guid, kind, ownerItem, ownerGuid});
        return true;
    };

    std::function<bool(ProjectItem*, const ProjectItem*, ItemTypeCatalog::Bucket)> visit =
        [&](ProjectItem* item, const ProjectItem* expectedParent,
            ItemTypeCatalog::Bucket expectedBucket) -> bool {
        if (!item || visited.contains(item)) {
            if (!strictObjectIds) return true;
            if (error) *error = QStringLiteral("Project contains a null or cyclic item");
            return false;
        }
        visited.insert(item);

        if (strictObjectIds) {
            if (item->parent != expectedParent) {
                if (error) *error = QStringLiteral("Project item parent links are inconsistent");
                return false;
            }
            if (expectedBucket != ItemTypeCatalog::Bucket::None) {
                if (item->type == ProjectItem::Type::None
                    || ItemTypeCatalog::bucketOf(item->type) != expectedBucket) {
                    if (error) {
                        *error = QStringLiteral("Project object '%1' has type '%2' incompatible with bucket '%3'")
                                     .arg(item->name,
                                          ItemTypeCatalog::canonicalName(item->type),
                                          ItemTypeCatalog::folderNameOf(expectedBucket));
                    }
                    return false;
                }
            }
            if (item->objectID == 0 || objectIds.contains(item->objectID)) {
                if (error) *error = QStringLiteral("Project contains a missing or duplicate object ID");
                return false;
            }
            objectIds.insert(item->objectID);
            maxObjectId = std::max(maxObjectId, item->objectID);
        }

        if (!claim(item->guid, ObjectKind::Item, item, {}))
            return false;
        next.addTypeEntry(item);

        if (isCallableType(item->type)) {
            if (strictObjectIds && !NameValidator::validateItemName(item->name, item->type)) {
                if (error) {
                    *error = QStringLiteral("Project contains an invalid callable object name: %1")
                                 .arg(item->name);
                }
                return false;
            }
            if (!item->name.isEmpty()) {
                const QString key = callableKey(item->type, item->name);
                const auto existing = next.callableNames_.constFind(key);
                if (existing != next.callableNames_.cend() && existing.value() != item->guid) {
                    if (strictObjectIds) {
                        if (error) {
                            *error = QStringLiteral("Project contains a duplicate %1 name: %2")
                                         .arg(ItemTypeCatalog::canonicalName(item->type), item->name);
                        }
                        return false;
                    }
                } else {
                    next.callableNames_.insert(key, item->guid);
                }
            }
        }

        QVector<QUuid> subobjects;
        if (const auto* mix = item->comp<VMixNode>()) {
            for (const auto& binding : mix->bindings.entries()) {
                if (!binding.typed) {
                    if (error) {
                        *error = QStringLiteral("Project contains an invalid binding in %1")
                                     .arg(item->name);
                    }
                    return false;
                }
                if (!claim(binding.guid, ObjectKind::Binding, item, item->guid))
                    return false;
                subobjects.push_back(binding.guid);
            }
            QSet<QUuid> effectGuids;
            bool validEffects = true;
            const auto claimEffects = [&](const EffectChainLedger& effects, FieldGroupScope) {
                QSet<QUuid> chainGuids;
                for (const auto& effect : effects.entries()) {
                    if (!validEffects) return;
                    if (!effect.typed || chainGuids.contains(effect.guid)) {
                        if (error) {
                            *error = QStringLiteral("Project contains an invalid effect in %1")
                                         .arg(item->name);
                        }
                        validEffects = false;
                        return;
                    }
                    chainGuids.insert(effect.guid);
                    if (effectGuids.contains(effect.guid)) continue;
                    validEffects = claim(effect.guid, ObjectKind::Effect, item, item->guid);
                    if (!validEffects) return;
                    effectGuids.insert(effect.guid);
                    subobjects.push_back(effect.guid);
                }
            };
            claimEffects(mix->effects, {});
            for (const auto& [platform, effects] : mix->effectPlatforms)
                claimEffects(effects, {});
            VisitAuthoredEffectChains(item->fieldGroups, claimEffects);
            if (!validEffects) return false;
        }
        if (const auto* timeline = item->comp<VTrack>()) {
            for (const auto& clip : timeline->clips.items) {
                if (!claim(clip.clipGuid, ObjectKind::Clip, item, item->guid))
                    return false;
                subobjects.push_back(clip.clipGuid);
            }
        }
        if (const auto* timeline = item->comp<VSegment>()) {
            for (const auto& marker : timeline->markers.items) {
                if (!claim(marker.markerGuid, ObjectKind::Marker, item, item->guid))
                    return false;
                subobjects.push_back(marker.markerGuid);
            }
        }
        if (!subobjects.isEmpty())
            next.ownedSubobjects_.insert(item->guid, std::move(subobjects));

        for (const auto& child : item->children) {
            if (!visit(child.get(), item, expectedBucket))
                return false;
        }
        return true;
    };

    if (project.root && !visit(project.root.get(), nullptr, ItemTypeCatalog::Bucket::None))
        return false;

    for (const ItemTypeCatalog::Bucket bucket : ItemTypeCatalog::allBuckets()) {
        const auto* bindings = bucketFor(project, bucket);
        if (!bindings) continue;
        const QString expectedFolder = ItemTypeCatalog::folderNameOf(bucket);
        for (size_t i = 0; i < bindings->size(); ++i) {
            const ProjectFileBinding& binding = (*bindings)[i];
            if (!binding.rootItem) {
                if (strictObjectIds) {
                    if (error) *error = QStringLiteral("Project contains an empty file binding");
                    return false;
                }
                continue;
            }
            if (strictObjectIds && !binding.parentFolder.isEmpty()
                && binding.parentFolder != expectedFolder) {
                if (error) {
                    *error = QStringLiteral("Project object '%1' is in unexpected folder '%2'")
                                 .arg(binding.rootItem->name, binding.parentFolder);
                }
                return false;
            }
            if (!visit(binding.rootItem.get(), nullptr, bucket))
                return false;
            next.rootBindingIndices_.insert(binding.rootItem->guid, i);
        }
    }

    if (strictObjectIds && (project.nextObjectID == 0 || project.nextObjectID <= maxObjectId)) {
        if (error) *error = QStringLiteral("Project identity counters are behind loaded data");
        return false;
    }

    *this = std::move(next);
    return true;
}

bool ObjectRegistry::validateProject(const ProjectData& project, QString* error,
                                     bool strictObjectIds)
{
    ObjectRegistry probe;
    return probe.loadFromProject(project, error, strictObjectIds);
}

}
