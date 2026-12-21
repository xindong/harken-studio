#pragma once

#include "Tooling/Harkenizer/Core/ProjectPackExporter.h"

#include <harken_studio/ObjectId.h>

#include <QJsonArray>
#include <QMultiHash>
#include <QString>
#include <memory>
#include <optional>
#include <set>
#include <vector>
#include <utility>

class QLockFile;

namespace harken::studio {

struct PackBuildPlan;

struct PackOutputApproval
{
    QMultiHash<QString, QString> writes;
    QMultiHash<QString, QString> removals;

    void addWrite(const QString& path);
    void addRemove(const QString& path);
    bool allowsWrite(const QString& path, QString* error = nullptr) const;
    bool allowsRemove(const QString& path, QString* error = nullptr) const;
};

struct PackOutputPreflightPlatform
{
    QString platform;
    bool known = false;
    ProjectPlatform definition;
    QString outputDir;
    std::shared_ptr<const PackBuildPlan> buildPlan;
    std::shared_ptr<QLockFile> platformLock;
    bool lockedByOther = false;
    bool restored = false;
    ProjectPackExporter::ExportResult restoredResult;
    std::vector<ProjectPackExporter::PackBuildRecord> restoredRecords;
};

struct PackOutputPreflightResult
{
    bool canceled = false;
    QJsonArray blockedPaths;
    QString error;
    std::shared_ptr<const PackOutputApproval> approval;
    std::vector<PackOutputPreflightPlatform> platforms;
    QStringList skippedWaveformCleanupDirs;
    std::vector<std::pair<QString, std::shared_ptr<QLockFile>>> waveformLocks;
};

PackOutputPreflightResult PreflightPackOutputs(
    const QString& outputRoot, const ProjectData& project,
    const QStringList& platforms, const ProjectPackExporter::ExportOptions& options,
    const std::optional<ProjectPackExporter::RedundantExportScope>& cleanupScope,
    const std::function<bool()>& cancelCheck);

struct CanonicalPackSetExportRequest
{
    const ProjectData* project = nullptr;
    QString outputDir;
    ProjectPackExporter::ExportOptions options;
    std::set<harken::studio::types::ObjectId> includedActionIds;
    std::set<std::pair<harken::studio::types::ObjectId, QString>> failedActionVariants;
    const PackBuildPlan* plan = nullptr;
    harken::studio::types::ObjectId snapshotBus = harken::studio::types::kMasterBusObjectId;
    harken::studio::types::ObjectId snapshotParent = {};
    harken::studio::types::ObjectId snapshotSendSource = {};
    harken::studio::types::ObjectId snapshotSendTarget = {};
    harken::studio::types::ObjectId snapshotDownmix = harken::studio::types::kMasterBusObjectId;
    harken::studio::types::ObjectId snapshotMaster = harken::studio::types::kMasterBusObjectId;
};

ProjectPackExporter::ExportResult ExportCanonicalPackSet(
    ProjectPackExporter& exporter, const CanonicalPackSetExportRequest& request,
    std::vector<ProjectPackExporter::PackBuildRecord>* outRecords);

bool ReadPackPublication(const QString& directory, const QString& projectId,
                         const QString& platformId, QJsonArray* packs,
                         QStringList* managedFiles, QString* error,
                         bool requireComplete = true,
                         const QStringList& expectedPackPaths = {},
                         bool allowPlatformReplacement = false,
                         const std::function<bool()>& cancelCheck = {});

inline bool ValidateSnapshotBusIds(harken::studio::types::ObjectId bus, harken::studio::types::ObjectId parent,
                                   harken::studio::types::ObjectId sendSource, harken::studio::types::ObjectId sendTarget,
                                   harken::studio::types::ObjectId downmix, harken::studio::types::ObjectId master)
{
    const harken::studio::types::ObjectId ids[] = {bus, parent, sendSource, sendTarget, downmix, master};
    for (const harken::studio::types::ObjectId id : ids) {
        if (id.high != 0)
            return false;
    }
    return true;
}

} // namespace harken::studio
