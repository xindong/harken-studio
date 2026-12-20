#pragma once

#include <QHash>
#include <QJsonObject>
#include <QList>
#include <QSet>
#include <QUuid>
#include <memory>

namespace harken::studio {

struct ProjectData;
struct ProjectItem;
class ProjectSerializer;

class ProjectItemSaveState
{
public:
    ProjectItemSaveState();
    ~ProjectItemSaveState();
    bool markSaved(const ProjectData& project);
    bool markSaved(const ProjectData& project, const ProjectSerializer& serializer,
                   const QHash<QUuid, QJsonObject>& serializedItems);
    bool acceptSaved(const ProjectData& project, const QSet<QUuid>& accepted,
                     const ProjectSerializer& serializer,
                     const QHash<QUuid, QJsonObject>& serializedItems);
    bool prepareAccepted(const ProjectData& project, const QSet<QUuid>& accepted,
                         const ProjectSerializer& serializer,
                         const QHash<QUuid, QJsonObject>& serializedItems,
                         QHash<QUuid, QJsonObject>* states);
    void publishAccepted(const QHash<QUuid, QJsonObject>& states);
    void publishStructuralChanges(const ProjectData& project);
    void sync(const ProjectData& project);
    QList<ProjectItem*> refresh(const ProjectData& project);
    bool ensurePrepared(const ProjectData& project);
    ProjectSerializer& serializer();
    ProjectItem* findItem(const ProjectData& project, const QUuid& guid) const;
    QJsonObject savedItem(const QUuid& guid) const { return saved_.value(guid); }
    const QSet<QUuid>& candidates() const { return candidates_; }
    bool isDirty(const QUuid& guid) const { return dirty_.contains(guid); }
    bool isDirty(const ProjectData& project, const QUuid& guid);
    bool requiresFullSave() const { return requiresFullSave_; }
    const QSet<QUuid>& structuralChanges() const { return structuralChanges_; }
    void requireFullSave();

private:
    bool rebuildSerializer(const ProjectData& project);
    QList<ProjectItem*> refreshItems(const QList<ProjectItem*>& items);
    QHash<QUuid, QJsonObject> saved_;
    std::unique_ptr<ProjectSerializer> serializer_;
    QSet<QUuid> pending_;
    QSet<QUuid> candidates_;
    QSet<QUuid> dirty_;
    QSet<QUuid> structuralChanges_;
    quint64 consumedRevision_ = 0;
    bool requiresFullRefresh_ = true;
    bool requiresFullSave_ = true;
};

}
