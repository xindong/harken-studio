#include "StartupCoordinator.h"

#include "Core/AudioEngine.h"
#include "Core/ChangelogRecord.h"
#include "Core/HelpCatalog.h"
#include "Core/MessageBox.h"
#include "Core/ProjectTemplateLoader.h"
#include "Core/ProjectInstance.h"
#include "Core/ProjectOpenApproval.h"
#include "Core/ProjectUpgradeManager.h"
#include "Core/RuntimeSyncCoordinator.h"
#include "Dialogs/ChangelogWindow.h"
#include "Dialogs/StartupLoadingWindow.h"
#include "MainWindow.h"
#include "Core/IPC/StudioInstanceTransport.h"
#include "Tooling/StudioCli/Shell.h"
#include "Tooling/StudioCli/StudioSession.h"

#include <QApplication>
#include <QDir>
#include <QFileInfo>
#include <QMessageBox>
#include <QPointer>
#include <QScopeGuard>
#include <QTimer>
#include <QtConcurrent>

namespace harken::studio {

StartupCoordinator::StartupCoordinator(
    QApplication& application,
    StartupLoadingWindow& loading,
    StartupArguments startupArguments,
    QString projectFile,
    QObject* parent)
    : QObject(parent),
      application_(application),
      loading_(loading),
      startupArguments_(std::move(startupArguments)),
      projectFile_(std::move(projectFile))
{
    connect(&loading_, &StartupLoadingWindow::cancelRequested,
            this, &StartupCoordinator::cancelProjectOpen);
    connect(&analysisWatcher_,
            &QFutureWatcher<ProjectUpgradeAnalysis>::finished,
            this, &StartupCoordinator::finishProjectAnalysis);
    connect(&preparationWatcher_,
            &QFutureWatcher<std::shared_ptr<PreparedProject>>::finished,
            this, [this]() {
        if (terminal_) {
            finishCancellation();
            return;
        }
        prepared_ = preparationWatcher_.result();
        projectPrepared_ = true;
        tryCommit();
    });
    connect(&cleanupWatcher_, &QFutureWatcher<void>::finished,
            this, &StartupCoordinator::finishCancellation);
}

StartupCoordinator::~StartupCoordinator()
{
    if (analysisWatcher_.isRunning())
        analysisWatcher_.waitForFinished();
    if (preparationWatcher_.isRunning())
        preparationWatcher_.waitForFinished();
    if (cleanupWatcher_.isRunning())
        cleanupWatcher_.waitForFinished();
}

void StartupCoordinator::start()
{
    if (terminal_)
        return;
    loading_.setPhase(StartupPhase::PreparingApplication);
    ProjectInstance::setActivationWindow(&loading_);
    const QString instancePath = startupArguments_.createProject
        ? QDir(QDir(startupArguments_.projectLocation.trimmed())
                   .filePath(startupArguments_.projectName.trimmed()))
              .filePath(startupArguments_.projectName.trimmed() + QStringLiteral(".hsp"))
        : projectFile_;
    auto acquisition = ProjectInstance::acquire(instancePath, startupArguments_.shell
        ? ProjectInstance::Role::Cli : ProjectInstance::Role::Editor);
    if (acquisition.status == ProjectInstance::Status::Failed) {
        fail(ProjectUpgradeMessages::presentation(acquisition.error),
             QStringLiteral("PROJECT_INSTANCE_UNAVAILABLE"));
        return;
    }
    if (acquisition.status == ProjectInstance::Status::Forwarded) {
        if (startupArguments_.createProject) {
            fail(ProjectUpgradeMessages::presentation(tr("This project is already open in another Studio window.")),
                 QStringLiteral("PROJECT_ALREADY_OPEN"));
            return;
        }
        terminal_ = true;
        loading_.dismiss();
        application_.exit(0);
        return;
    }
    projectInstance_ = std::move(acquisition.instance);
    startProjectPreparation();
    if (!terminal_)
        startMainWindowInitialization();
}

void StartupCoordinator::startProjectPreparation()
{
    loading_.setPhase(startupArguments_.createProject
                          ? StartupPhase::CreatingWorkspace
                          : StartupPhase::ReadingProject);
    if (startupArguments_.createProject) {
        ProjectConfig config;
        config.name = startupArguments_.projectName.trimmed();
        config.location = startupArguments_.projectLocation.trimmed();
        if (!startupArguments_.projectTemplateId.isEmpty()) {
            const auto projectTemplate = ProjectTemplateLoader::load(startupArguments_.projectTemplateId);
            if (!projectTemplate) {
                fail(ProjectUpgradeMessages::presentation(
                    tr("The project template is unavailable: %1").arg(startupArguments_.projectTemplateId)));
                return;
            }
            config.templateId = startupArguments_.projectTemplateId;
            config.templateData = projectTemplate->toJson();
        }
        preparationWatcher_.setFuture(QtConcurrent::run(
            [config, cancelled = cancellationRequested_]() {
                return std::make_shared<PreparedProject>(
                    ProjectManager::prepareProject(config, [cancelled]() {
                        return cancelled->load(std::memory_order_relaxed);
                    }));
            }));
        return;
    }

    if (projectFile_.isEmpty()) {
        preparationWatcher_.setFuture(QtConcurrent::run([cancelled = cancellationRequested_]() {
            return std::make_shared<PreparedProject>(
                ProjectManager::prepareProject(QString(), false, {}, {}, [cancelled]() {
                    return cancelled->load(std::memory_order_relaxed);
                }));
        }));
        return;
    }

    const QString projectFile = projectFile_;
    const ProjectUpgradeProgressCallback progress = upgradeProgressCallback();
    projectReadContext_ = std::make_shared<ProjectContractReadContext>();
    analysisWatcher_.setFuture(QtConcurrent::run(
        [projectFile, progress, context = projectReadContext_]() {
            return ProjectUpgradeManager().recoverAndAnalyze(projectFile, progress, context.get());
        }));
}

void StartupCoordinator::finishProjectAnalysis()
{
    if (terminal_) {
        finishCancellation();
        return;
    }
    analysis_ = analysisWatcher_.result();
    if (!analysis_.ok) {
        fail(ProjectUpgradeMessages::presentation(analysis_.issue, analysis_.detail),
             projectIssueCode(analysis_.issue));
        return;
    }
    if (startupArguments_.shell && analysis_.upgradeRequired) {
        fail(ProjectUpgradeMessages::presentation(QStringLiteral("Open and upgrade this project in Studio before starting --shell.")),
             QStringLiteral("PROJECT_UPGRADE_SELECTION_REQUIRED"));
        return;
    }
    const ProjectOpenDecision decision = confirmProjectOpen(analysis_, &loading_);
    if (terminal_)
        return;
    if (decision.cancelled) {
        cancelProjectOpen();
        return;
    }
    if (!decision.proceed) {
        fail(ProjectUpgradeMessages::presentation(decision.issue), projectIssueCode(decision.issue));
        return;
    }
    upgradeApproval_ = decision.upgradeApproval;
    startExistingProjectPreparation();
}

void StartupCoordinator::startExistingProjectPreparation()
{
    const QString projectFile = projectFile_;
    const ProjectUpgradeApprovalCallback approval = upgradeApproval_;
    const ProjectUpgradeProgressCallback progress = upgradeProgressCallback();
    preparationWatcher_.setFuture(QtConcurrent::run(
        [projectFile, approval, progress, cancelled = cancellationRequested_,
         context = std::move(projectReadContext_)]() {
            return std::make_shared<PreparedProject>(
                ProjectManager::prepareProject(projectFile, static_cast<bool>(approval),
                                               progress, approval, [cancelled]() {
                    return cancelled->load(std::memory_order_relaxed);
                }, context.get()));
        }));
}

ProjectUpgradeProgressCallback StartupCoordinator::upgradeProgressCallback()
{
    const QPointer<StartupCoordinator> self(this);
    return [self](const ProjectUpgradeProgress& progress) {
        if (!self)
            return;
        QMetaObject::invokeMethod(
            self,
            [self, progress]() {
                if (self)
                    self->showUpgradeProgress(progress);
            },
            Qt::QueuedConnection);
    };
}

void StartupCoordinator::showUpgradeProgress(
    const ProjectUpgradeProgress& progress)
{
    if (terminal_)
        return;
    // A confirmed upgrade restarts the bar and owns it up to the point where the project loads.
    const int end = startupProgressFor(StartupPhase::LoadingProjectContent).percent - 1;
    const int start = upgradeApproval_ ? 0 : startupProgressFor(StartupPhase::ReadingProject).percent;
    const int percent = start + (end - start) * ProjectUpgradeMessages::progressPercent(progress) / 100;
    loading_.setProgress(percent, ProjectUpgradeMessages::progressText(progress.phase), progress.detail);
}

void StartupCoordinator::startMainWindowInitialization()
{
    mainWindow_ = std::make_unique<MainWindow>(
        nullptr, std::function<void(StartupPhase)>(),
        MainWindow::InitializationMode::Deferred);
    mainWindow_->initializeDeferred(
        [this](StartupPhase phase) {
            if (!upgradeApproval_)
                loading_.setPhase(phase);
        },
        [this]() {
            if (terminal_)
                return;
            windowInitialized_ = true;
            tryCommit();
        },
        [cancelled = cancellationRequested_]() {
            return cancelled->load(std::memory_order_relaxed);
        });
}

void StartupCoordinator::tryCommit()
{
    if (terminal_ || !projectPrepared_ || !windowInitialized_)
        return;
    if (!prepared_ || !prepared_->project) {
        if (!prepared_ || prepared_->error.isEmpty()) {
            fail(ProjectUpgradeMessages::presentation(tr("Harken Studio could not open the project")));
        } else {
            const auto message = ProjectUpgradeMessages::presentation(
                prepared_->error, !startupArguments_.createProject);
            const QString writeAccessCode = projectIssueCode(ProjectIssue::ProjectUpgradeFilesNotWritable);
            if (prepared_->error.startsWith(writeAccessCode + QLatin1Char(':')))
                fail(message, writeAccessCode);
            else
                fail(message);
        }
        return;
    }

    loading_.setPhase(StartupPhase::LoadingProjectContent);
    ProjectManager& manager = ProjectManager::instance();
    auto& runtime = AudioEngine::instance().runtimeSyncCoordinator();
    runtime.beginSubmissionBatch();
    auto submissionBatch = qScopeGuard([&runtime] { runtime.endSubmissionBatch(); });
    prepared_->instance = std::move(projectInstance_);
    if (!manager.commitPreparedProject(std::move(*prepared_))) {
        fail(ProjectUpgradeMessages::presentation(tr("Harken Studio could not open the project")));
        return;
    }

    QTimer::singleShot(0, this, [this, submissionBatch = std::move(submissionBatch)]() {
        if (terminal_)
            return;
        ProjectManager& manager = ProjectManager::instance();
        projectFile_ = manager.currentProject()->projectPath;
        mainWindow_->finishPreparedProject(
            projectFile_, startupArguments_.createProject,
            [this](StartupPhase phase) { loading_.setPhase(phase); });
        beginRuntimeSync();
    });
}

void StartupCoordinator::beginRuntimeSync()
{
    if (terminal_)
        return;
    loading_.setPhase(StartupPhase::PreparingRuntime);
    ProjectManager& manager = ProjectManager::instance();
    runtimeSyncContext_ = std::make_unique<QObject>();
    ProjectManager::syncProjectToRuntimeAsync(
        manager.currentProject(), runtimeSyncContext_.get(), [this]() {
            if (terminal_)
                return;
            ProjectManager::instance().startWatchingCurrentProject();
            ProjectManager::instance().publishProjectOpened();
            finish();
        });
}

void StartupCoordinator::finish()
{
    if (terminal_ || presentationStarted_)
        return;
    presentationStarted_ = true;
    loading_.setPhase(StartupPhase::ShowingEditor);
    connect(mainWindow_.get(), &MainWindow::startupPresentationFinished,
            this, [this](bool shown) {
        if (!terminal_ && !shown)
            cancelProjectOpen();
    });
    mainWindow_->prepareWindowForStartup(loading_.screen());
    mainWindow_->show();
    QTimer::singleShot(0, this, [this]() {
        if (terminal_)
            return;
        terminal_ = true;
        ProjectInstance::setActivationWindow(mainWindow_.get());
        loading_.setPhase(StartupPhase::Ready);
        loading_.dismiss();
        auto* instanceServer = new StudioInstanceServer(mainWindow_->ipcServer(), mainWindow_.get());
        QString instanceError;
        if (!instanceServer->start(&instanceError))
            qWarning().noquote() << "Studio instance commands unavailable:" << instanceError;
        if (startupArguments_.shell) {
            using Exit = harken::studio::cli::ShellExitRequest;
            const auto result = harken::studio::cli::runDesktopShell(
                *mainWindow_->ipcServer(), startupArguments_.shellJson, [this](Exit request) -> QJsonObject {
                    const bool discarded = request == Exit::Discard
                        && ProjectManager::instance().hasUnsavedChanges();
                    if (!mainWindow_->closeFromShell(request == Exit::Discard))
                        return harken::studio::cli::failure(QStringLiteral("EXIT_NOT_COMPLETED"),
                            QStringLiteral("Studio did not close. Resolve the active operation or canceled close request before retrying."));
                    return {{"status", "ok"}, {"result", QJsonObject{{"exiting", true}, {"discarded", discarded}}}};
                });
            if (result.exitRequest != Exit::None) application_.quit();
        } else {
            const QString changelogVersion = HelpCatalog::changelog().version;
            // The upgrade page already offered this changelog.
            if (!upgradeApproval_ && ChangelogRecord::isUnseen(changelogVersion))
                ChangelogWindow::open(mainWindow_.get());
            ChangelogRecord::markSeen(changelogVersion);
        }
    });
}

void StartupCoordinator::cancelProjectOpen()
{
    if (terminal_)
        return;
    terminal_ = true;
    cancelling_ = true;
    cancellationRequested_->store(true, std::memory_order_relaxed);
    loading_.showCancelling();
    runtimeSyncContext_.reset();
    if (mainWindow_)
        mainWindow_->hide();
    finishCancellation();
}

void StartupCoordinator::finishCancellation()
{
    if (!cancelling_ || analysisWatcher_.isRunning()
        || preparationWatcher_.isRunning() || cleanupWatcher_.isRunning())
        return;
    if (!prepared_ && preparationWatcher_.future().resultCount() > 0)
        prepared_ = preparationWatcher_.result();
    if (prepared_ && prepared_->upgradePending) {
        cleanupWatcher_.setFuture(QtConcurrent::run([prepared = prepared_]() {
            prepared->rollbackUpgrade();
        }));
        return;
    }
    cancelling_ = false;
    QTimer::singleShot(0, this, [this]() {
        loading_.dismiss();
        if (startupArguments_.shell)
            harken::studio::cli::writeShellResponse(harken::studio::cli::failure(QStringLiteral("CANCELED"),
                QStringLiteral("Project opening was canceled before the shell became ready.")));
        application_.exit(startupArguments_.shell ? 130 : 0);
    });
}

void StartupCoordinator::fail(const ProjectUpgradeMessages::Presentation& message,
                              const QString& errorCode)
{
    if (terminal_)
        return;
    terminal_ = true;
    if (startupArguments_.shell) {
        harken::studio::cli::writeShellResponse(harken::studio::cli::failure(errorCode, message.userText()));
        loading_.dismiss();
    } else {
        StudioMessageBox box(QMessageBox::Critical, tr("Harken Studio"), {}, QMessageBox::Ok, &loading_);
        const QString details = message.detailedText();
        box.setContent(message.primaryText(), details.isEmpty() ? errorCode : details);
        loading_.showFailure(box.text());
        box.exec();
    }
    QTimer::singleShot(0, &application_, [this]() { application_.exit(3); });
}

}
