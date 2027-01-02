#include "ProjectOpenApproval.h"

#include "Dialogs/ProjectUpgradePage.h"
#include "Dialogs/StartupLoadingWindow.h"
#include "HelpCatalog.h"
#include "ProjectOpenProtocol.h"

#include <QCoreApplication>
#include <QEventLoop>
#include <QFileInfo>
#include <QUuid>

#include <utility>

namespace harken::studio {

namespace {

struct ProjectOpenApprovalBinding
{
    QString requestId;
    QString digest;
    QString expectedBuildId;
};

QString text(const char* value)
{
    return QCoreApplication::translate("ProjectOpenApproval", value);
}

bool matches(const ProjectUpgradeAnalysis& analysis,
             const ProjectOpenApprovalBinding& binding)
{
    return analysis.ok && analysis.upgradeRequired && analysis.migrationPlan.ok
        && analysis.sourceSchema > 0 && analysis.sourceSchema < analysis.targetSchema
        && !binding.requestId.trimmed().isEmpty() && !binding.digest.isEmpty()
        && (binding.expectedBuildId.isEmpty() || binding.expectedBuildId == currentStudioBuildId())
        && projectOpenApprovalDigest(analysis, binding.requestId) == binding.digest;
}

QString backupProblemText(ProjectBackupIssue issue)
{
    switch (issue) {
    case ProjectBackupIssue::None:
        return {};
    case ProjectBackupIssue::FolderUnavailable:
        return text("Harken Studio cannot write to this folder. Choose another folder.");
    case ProjectBackupIssue::InsideProject:
        return text("This folder is inside the project. Choose a folder outside it.");
    case ProjectBackupIssue::UnsupportedLocation:
        return text("An interrupted update needs the backup to restore the project. Choose a folder on an internal drive, not on a network, cloud-synced or removable drive.");
    case ProjectBackupIssue::InsufficientSpace:
        return text("There is not enough free space for the backup. Choose a folder on another drive.");
    }
    return {};
}

// Returns the chosen backup folder, or an empty string when the upgrade is declined.
QString confirmUpgrade(const ProjectUpgradeAnalysis& analysis, StartupLoadingWindow& window)
{
    ProjectUpgradePage::Content content;
    content.title = QFileInfo(analysis.projectFilePath).completeBaseName();
    content.description = text("This project was saved by an older version. Update it to open it in Harken Studio %1.")
                              .arg(currentStudioVersion());
    content.changes = HelpCatalog::upgradeNotices(analysis.sourceSchema, analysis.targetSchema);
    content.backupNote = text("Original files changed by the update are copied here. Older Studio versions may not open the updated project.");
    if (analysis.projectVolume.kind != ProjectVolumeKind::CertifiedInternal)
        content.backupNote += QLatin1Char(' ')
            + text("Keep the project drive connected until the update finishes.");
    content.browseFrom = QFileInfo(analysis.projectDirectory).absolutePath();
    content.backupProblem = [&analysis](const QString& directory) {
        return backupProblemText(ProjectUpgradeManager::checkBackupDirectory(analysis, directory));
    };

    auto* page = new ProjectUpgradePage(std::move(content), &window);
    QEventLoop loop;
    QString backupDirectory;
    QObject::connect(page, &ProjectUpgradePage::accepted, &loop, [&] {
        backupDirectory = page->backupDirectory();
        loop.quit();
    });
    QObject::connect(page, &ProjectUpgradePage::rejected, &loop, &QEventLoop::quit);
    QObject::connect(&window, &StartupLoadingWindow::cancelRequested, &loop, &QEventLoop::quit);
    window.showPage(page);
    loop.exec();
    window.closePage();
    return backupDirectory;
}

}

ProjectOpenDecision confirmProjectOpen(
    const ProjectUpgradeAnalysis& analysis,
    StartupLoadingWindow* window)
{
    ProjectOpenDecision decision;
    if (!analysis.ok) {
        decision.issue = analysis.issue == ProjectIssue::None
            ? ProjectIssue::InternalFailure : analysis.issue;
        return decision;
    }
    if (!analysis.upgradeRequired) {
        decision.proceed = true;
        return decision;
    }
    ProjectOpenApprovalBinding binding;
    binding.requestId = QUuid::createUuid().toString(QUuid::WithoutBraces);
    binding.expectedBuildId = currentStudioBuildId();
    binding.digest = projectOpenApprovalDigest(analysis, binding.requestId);
    if (!matches(analysis, binding)) {
        decision.issue = ProjectIssue::ProjectChangedDuringUpgrade;
        return decision;
    }
    Q_ASSERT(window);
    const QString backupDirectory = confirmUpgrade(analysis, *window);
    if (backupDirectory.isEmpty()) {
        decision.cancelled = true;
        return decision;
    }
    decision.proceed = true;
    decision.upgradeApproval = [binding, backupDirectory](const ProjectUpgradeAnalysis& current) {
        return matches(current, binding) ? backupDirectory : QString();
    };
    return decision;
}

}
