#pragma once

#include "ObjectQuery.h"
#include "../Core/ProjectTypes.h"

#include <QHash>
#include <QJsonObject>
#include <QString>
#include <QUuid>

#include <cstddef>
#include <cstdint>
#include <unordered_map>
#include <vector>

namespace harken::studio {

class ObjectSearchIndex
{
public:
    void sync(const ProjectData& project);
    void clear();
    ObjectQueryResult search(const ProjectData& project, const QJsonObject& args);
    size_t indexedCount() const { return liveCount_; }

private:
    struct Doc
    {
        QUuid guid;
        ProjectItem::Type type = ProjectItem::Type::None;
        bool alive = false;
        uint16_t trigramCount = 0;
        QString nameLower;
        QString pathLower;
        QString notesLower;
        QString sourceLower;
    };

    void rebuild(const ProjectData& project);
    void indexItem(const ProjectItem* item, const QString& itemPath);
    void removeGuid(const QUuid& guid);

    quint64 boundInstanceId_ = 0;
    quint64 indexedRevision_ = 0;
    quint64 indexedProjectionRevision_ = 0;

    std::vector<Doc> docs_;
    QHash<QUuid, uint32_t> guidToDoc_;
    std::unordered_map<uint64_t, std::vector<uint32_t>> postings_;
    size_t liveCount_ = 0;
    size_t deadCount_ = 0;

    std::vector<uint16_t> hitCounts_;
    std::vector<uint32_t> touchedDocs_;
    std::vector<uint64_t> scratchTrigrams_;
};

}
