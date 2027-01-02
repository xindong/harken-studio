#pragma once

#include "ProjectContract.h"
#include "ProjectDataPolicy.h"
#include "ProjectIssue.h"
#include "ProjectMigration.h"
#include "ProjectVolume.h"

#include <QString>
#include <QStringList>

#include <QByteArray>
#include <QJsonObject>

#include <functional>
#include <utility>

namespace harken::studio {

class MigrationManager;

enum class ProjectBackupIssue
{
    None,
    FolderUnavailable,
    InsideProject,
    UnsupportedLocation,
    InsufficientSpace,
};

enum class ProjectUpgradePhase
{
    Analyzing,
    CopyingStaging,
    Migrating,
    ValidatingStaging,
    BackingUp,
    Replacing,
    ValidatingProject,
    Committing,
    RollingBack,
    Completed,
};

struct ProjectUpgradeProgress
{
    ProjectUpgradePhase phase = ProjectUpgradePhase::Analyzing;
    int completedItems = 0;
    int totalItems = 0;
    qint64 completedBytes = 0;
    qint64 totalBytes = 0;
    QString detail;
};

using ProjectUpgradeProgressCallback = std::function<void(
    const ProjectUpgradeProgress&)>;

struct ProjectUpgradeStorageRequirements
{
    qint64 projectBytes = 0;
    qint64 backupBytes = 0;
    qint64 combinedBytes = 0;
};

struct ProjectUpgradeAnalysis
{
    bool ok = false;
    bool upgradeRequired = false;
    ProjectIssue issue = ProjectIssue::None;
    QString detail;
    QString projectFilePath;
    QString projectDirectory;
    int sourceSchema = 0;
    int targetSchema = 0;
    QByteArray sourceFingerprint;
    QByteArray sourceTreeFingerprint;
    ProjectDataPolicy dataPolicy;
    ProjectContractProbe probe;
    ProjectMigrationPlan migrationPlan;
    ProjectVolumeInfo projectVolume;
    ProjectUpgradeStorageRequirements storage;
    qint64 stagingBytes = 0;
    qint64 transactionBytes = 0;
    int stagingFileCount = 0;
    int transactionFileCount = 0;
    QStringList warnings;
    QStringList blockingErrors;
};

// Returns the folder that receives the backup, or an empty string when the upgrade is not approved.
using ProjectUpgradeApprovalCallback = std::function<QString(
    const ProjectUpgradeAnalysis&)>;

struct ProjectUpgradeResult
{
    bool ok = false;
    bool changed = false;
    ProjectIssue issue = ProjectIssue::None;
    QString detail;
    QString projectFilePath;
    QString backupPath;
    QString transactionPath;
    QByteArray backupFingerprint;
    QByteArray committedFingerprint;
    QStringList warnings;
    QString error;
};

using StagedProjectValidator = std::function<bool(const QString&, QString*)>;

class ProjectUpgradeManager
{
public:
    explicit ProjectUpgradeManager(MigrationManager* migrationManager = nullptr);

    using ProjectTreeValidatorForTesting = std::function<QStringList(
        const QString& projectDirectory, const QJsonObject& projectRoot,
        bool requireCurrentSchema)>;
    void setTargetSchemaForTesting(int schema) { targetSchemaForTesting_ = schema; }
    void setProjectTreeValidatorForTesting(ProjectTreeValidatorForTesting validator)
    {
        treeValidatorForTesting_ = std::move(validator);
    }

    ProjectUpgradeAnalysis analyze(
        const QString& projectFilePath,
        ProjectUpgradeProgressCallback progress = {},
        ProjectContractReadContext* context = nullptr) const;

    ProjectUpgradeAnalysis analyzeForProjectOpen(
        const QString& projectFilePath,
        ProjectUpgradeProgressCallback progress = {},
        ProjectContractReadContext* context = nullptr) const;

    ProjectUpgradeAnalysis recoverAndAnalyze(
        const QString& projectFilePath,
        ProjectUpgradeProgressCallback progress = {},
        ProjectContractReadContext* context = nullptr) const;

    static ProjectUpgradeStorageRequirements storageRequirements(
        qint64 stagingBytes,
        qint64 transactionSourceBytes,
        qint64 transactionTargetBytes,
        int fileCount);

    static ProjectBackupIssue checkBackupDirectory(const ProjectUpgradeAnalysis& analysis,
                                                   const QString& backupDirectory);

    ProjectUpgradeResult execute(const ProjectUpgradeAnalysis& analysis,
                                 const QString& backupDirectory,
                                 StagedProjectValidator validator = {},
                                 ProjectUpgradeProgressCallback progress = {}) const;

    bool finalize(ProjectUpgradeResult& result, QString* error = nullptr) const;

    ProjectUpgradeResult readReceipt(const QString& projectFilePath,
                                     QString* error = nullptr) const;

    bool rollbackLastUpgrade(const QString& projectFilePath,
                             QString* error = nullptr) const;

    bool recover(const QString& projectFilePath, QString* error = nullptr) const;

    bool rollback(const ProjectUpgradeResult& result,
                  QString* error = nullptr) const;

private:
    MigrationManager* migrationManager_ = nullptr;
    int targetSchemaForTesting_ = 0;
    ProjectTreeValidatorForTesting treeValidatorForTesting_;
};

}
