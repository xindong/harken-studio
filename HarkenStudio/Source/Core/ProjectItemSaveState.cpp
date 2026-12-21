#include "ProjectItemSaveState.h"

#include "ObjectRegistry.h"
#include "ProjectSerializer.h"
#include "ProjectTypes.h"

namespace harken::studio {
namespace {

QJsonObject persistentState(const ProjectItem& item, QJsonObject state)
{
    if (state.isEmpty()) return {};
    QJsonArray children;
    for (const auto& child : item.children())
        children.append(child->guid().toString(QUuid::WithoutBraces));
    state.insert(QStringLiteral("children"), children);
    return state;
}

void collectSubtree(const ProjectItem& item, QSet<QUuid>& out)
{
    out.insert(item.guid());
    for (const auto& child : item.children())
        collectSubtree(*child, out);
}

}

ProjectItemSaveState::ProjectItemSaveState() = default;
ProjectItemSaveState::~ProjectItemSaveState() = default;

bool ProjectItemSaveState::rebuildSerializer(const ProjectData& project)
{
    auto serializer = std::make_unique<ProjectSerializer>();
    if (!serializer->prepareReferenceWrite(project)) return false;
    serializer_ = std::move(serializer);
    return true;
}

bool ProjectItemSaveState::ensurePrepared(const ProjectData& project)
{
    sync(project);
    return serializer_ || rebuildSerializer(project);
}

ProjectSerializer& ProjectItemSaveState::serializer()
{
    return *serializer_;
}

ProjectItem* ProjectItemSaveState::findItem(const ProjectData& project, const QUuid& guid) const
{
    return serializer_ ? project.registry().item(guid) : nullptr;
}

bool ProjectItemSaveState::markSaved(const ProjectData& project)
{
    ProjectSerializer serializer;
    if (!serializer.prepareReferenceWrite(project)) return false;
    return markSaved(project, serializer, {});
}

bool ProjectItemSaveState::markSaved(
    const ProjectData& project, const ProjectSerializer& serializer,
    const QHash<QUuid, QJsonObject>& serializedItems)
{
    QHash<QUuid, QJsonObject> next;
    const auto visit = [&](const auto& self, const ProjectItem& item) -> bool {
        const auto serialized = serializedItems.constFind(item.guid());
        auto state = persistentState(item, serialized == serializedItems.cend()
            ? serializer.projectItemToJson(item, false) : *serialized);
        if (state.isEmpty()) return false;
        next.insert(item.guid(), std::move(state));
        for (const auto& child : item.children())
            if (!self(self, *child)) return false;
        return true;
    };
    for (const auto* binding : project.allFileBindings())
        if (!visit(visit, *binding->rootItem)) return false;
    if (!rebuildSerializer(project)) return false;
    saved_ = std::move(next);
    pending_.clear();
    candidates_.clear();
    dirty_.clear();
    structuralChanges_.clear();
    consumedRevision_ = project.registry().revision();
    requiresFullRefresh_ = false;
    requiresFullSave_ = false;
    return true;
}

bool ProjectItemSaveState::acceptSaved(
    const ProjectData& project, const QSet<QUuid>& accepted,
    const ProjectSerializer& serializer,
    const QHash<QUuid, QJsonObject>& serializedItems)
{
    QHash<QUuid, QJsonObject> states;
    if (!prepareAccepted(project, accepted, serializer, serializedItems, &states)) return false;
    publishAccepted(states);
    return true;
}

bool ProjectItemSaveState::prepareAccepted(
    const ProjectData& project, const QSet<QUuid>& accepted,
    const ProjectSerializer& serializer,
    const QHash<QUuid, QJsonObject>& serializedItems,
    QHash<QUuid, QJsonObject>* states)
{
    if (!states || !ensurePrepared(project)) return false;
    QHash<QUuid, QJsonObject> next;
    for (const auto& guid : accepted) {
        const auto* item = findItem(project, guid);
        if (!item) return false;
        const auto serialized = serializedItems.constFind(guid);
        auto state = persistentState(*item, serialized == serializedItems.cend()
            ? serializer.projectItemToJson(*item, false) : *serialized);
        if (state.isEmpty()) return false;
        next.insert(guid, std::move(state));
    }
    *states = std::move(next);
    return true;
}

void ProjectItemSaveState::publishAccepted(const QHash<QUuid, QJsonObject>& states)
{
    for (auto it = states.cbegin(); it != states.cend(); ++it) {
        saved_.insert(it.key(), it.value());
        pending_.remove(it.key());
        candidates_.remove(it.key());
        dirty_.remove(it.key());
    }
}

void ProjectItemSaveState::publishStructuralChanges(const ProjectData& project)
{
    for (const auto& guid : std::as_const(structuralChanges_))
        if (!project.registry().item(guid)) saved_.remove(guid);
    structuralChanges_.clear();
}

void ProjectItemSaveState::requireFullSave()
{
    serializer_.reset();
    requiresFullRefresh_ = true;
    requiresFullSave_ = true;
}

void ProjectItemSaveState::sync(const ProjectData& project)
{
    const auto& registry = project.registry();
    if (registry.revision() == consumedRevision_) return;
    const ObjectChanges changes = registry.changesSince(consumedRevision_);
    consumedRevision_ = changes.toRevision;
    for (const auto& guid : changes.removed) {
        pending_.remove(guid);
        candidates_.remove(guid);
        dirty_.remove(guid);
    }
    if (!changes.complete) {
        requireFullSave();
        return;
    }
    const bool referencesChanged = changes.folders || !changes.created.isEmpty()
        || !changes.removed.isEmpty() || !changes.moved.isEmpty() || !changes.renamed.isEmpty();
    if (referencesChanged) serializer_.reset();
    if (changes.folders || changes.project) requiresFullSave_ = true;
    structuralChanges_ |= changes.created | changes.removed | changes.moved | changes.renamed;
    QSet<QUuid> affected = changes.created | changes.renamed | changes.touched;
    for (const auto& guid : changes.renamed)
        for (const auto& reference : registry.referencesTo(guid))
            affected.insert(reference.source);
    for (const auto& guid : changes.moved) {
        const auto* item = registry.item(guid);
        if (!item) continue;
        QSet<QUuid> subtree;
        collectSubtree(*item, subtree);
        for (const auto& member : subtree)
            for (const auto& reference : registry.referencesTo(member))
                affected.insert(reference.source);
        affected |= subtree;
    }
    for (const auto& guid : affected)
        if (registry.item(guid)) pending_.insert(guid);
}

QList<ProjectItem*> ProjectItemSaveState::refreshItems(const QList<ProjectItem*>& items)
{
    QList<ProjectItem*> changed;
    bool complete = true;
    for (auto* item : items) {
        const QUuid guid = item->guid();
        const bool wasDirty = dirty_.contains(guid);
        pending_.remove(guid);
        const auto state = persistentState(*item, serializer_->projectItemToJson(*item, false));
        if (state.isEmpty()) {
            complete = false;
            candidates_.insert(guid);
            continue;
        }
        const auto saved = saved_.constFind(guid);
        const bool dirty = saved == saved_.cend() || *saved != state;
        if (dirty) {
            candidates_.insert(guid);
            dirty_.insert(guid);
        } else {
            candidates_.remove(guid);
            dirty_.remove(guid);
        }
        if (wasDirty != dirty) changed.append(item);
    }
    requiresFullRefresh_ = !complete;
    if (!complete) requiresFullSave_ = true;
    return changed;
}

bool ProjectItemSaveState::isDirty(const ProjectData& project, const QUuid& guid)
{
    sync(project);
    if (pending_.contains(guid) && !requiresFullRefresh_ && ensurePrepared(project))
        if (auto* item = project.registry().item(guid)) refreshItems({item});
    return dirty_.contains(guid);
}

QList<ProjectItem*> ProjectItemSaveState::refresh(const ProjectData& project)
{
    if (!ensurePrepared(project)) {
        requireFullSave();
        return {};
    }
    QList<ProjectItem*> items;
    if (requiresFullRefresh_) {
        const auto visit = [&](const auto& self, ProjectItem& item) -> void {
            items.append(&item);
            for (const auto& child : item.children())
                self(self, *child);
        };
        for (const auto* binding : project.allFileBindings())
            visit(visit, *binding->rootItem);
        for (auto* tracked : {&pending_, &candidates_, &dirty_})
            tracked->removeIf([&](const QUuid& guid) { return !project.registry().item(guid); });
    } else {
        items.reserve(pending_.size());
        const QSet<QUuid> pending = pending_;
        for (const auto& guid : pending) {
            if (auto* item = project.registry().item(guid)) items.append(item);
            else pending_.remove(guid);
        }
    }
    return refreshItems(items);
}

}
