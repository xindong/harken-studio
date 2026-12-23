#pragma once

#include "Utils/ObjectId.h"

#include <QJsonArray>
#include <QJsonObject>
#include <QStringList>
#include <optional>
#include <vector>

namespace harken::studio {

struct ActionPackTargeting
{
    harken::studio::types::ObjectId stableId{};
    bool allPlatforms = true;
    QStringList platformIds;
    std::optional<QString> language = std::nullopt;

    bool includesPlatform(const QString& platform) const {
        return allPlatforms || platformIds.contains(platform);
    }

    bool operator==(const ActionPackTargeting& other) const {
        return stableId == other.stableId
            && allPlatforms == other.allPlatforms
            && platformIds == other.platformIds
            && language == other.language;
    }
    bool operator!=(const ActionPackTargeting& other) const { return !(*this == other); }

    QJsonObject toJson() const {
        QJsonObject obj;
        obj["stableId"] = objectIdString(stableId);
        obj["allPlatforms"] = allPlatforms;
        QJsonArray platformArray;
        for (const auto& p : platformIds) platformArray.append(p);
        obj["platformIds"] = platformArray;
        if (language) obj["language"] = *language;
        return obj;
    }

    static ActionPackTargeting fromJson(const QJsonObject& obj) {
        ActionPackTargeting targeting;
        if (!parseObjectIdJson(obj["stableId"], &targeting.stableId)) return {};
        QStringList rawPlatforms;
        for (const auto& v : obj["platformIds"].toArray())
            rawPlatforms.append(v.toString());
        targeting.platformIds = rawPlatforms;
        targeting.allPlatforms = obj["allPlatforms"].toBool();
        if (obj.contains("language")) targeting.language = obj["language"].toString();
        return targeting;
    }
};

struct ProjectData;

struct PackExportSelection
{
    QString currentPlatformId;
    QStringList selectedPlatformIds;
    std::vector<ActionPackTargeting> actionTargeting;

    bool includesActionPack(harken::studio::types::ObjectId id, const QString& platform,
                            const QString& language) const;
    PackExportSelection reconciled(const ProjectData& project) const;
    bool operator==(const PackExportSelection&) const = default;
};

class PackExportSelectionStore
{
public:
    static PackExportSelectionStore& instance();

    void openProject(const ProjectData& project);
    void relocateProject(const ProjectData& project);
    void closeProject();
    const PackExportSelection& selection() const;
    void setSelection(const ProjectData& project, PackExportSelection selection);

private:
    void save() const;

    QString projectRoot_;
    PackExportSelection selection_;
};

}
