#include "StudioSession.h"
#include "Core/AudioEngine.h"
#include "Core/AuditionManager.h"
#include "Core/EditorCommandCatalog.h"
#include "Core/EditorCommandRegistration.h"
#include "Core/CommandSchemas.h"
#include "Core/CommandArgumentValidator.h"
#include "Core/IPC/IPCServer.h"
#include "Core/IPC/StudioInstanceTransport.h"
#include "Core/PackBuildRunner.h"
#include "Core/PackGenerationRecord.h"
#include "Core/ProjectInstance.h"
#include "Core/ProjectLocator.h"
#include "Core/ProjectManager.h"
#include "Core/RemoteSession.h"
#include "Core/SchemaArchive.h"
#include "Core/CommandErrors.h"

#include <QCoreApplication>
#include <QDir>
#include <QDebug>
#include <QElapsedTimer>
#include <QEvent>
#include <QEventLoop>
#include <QFileInfo>
#include <QJsonArray>
#include <QThread>
#include <QTimer>

namespace harken::studio::cli {

QJsonObject failure(const QString& code, const QString& message)
{
    return {{QStringLiteral("status"), QStringLiteral("error")},
            {QStringLiteral("code"), code}, {QStringLiteral("message"), message}};
}

QJsonObject projectInUse(const QString& message, const QJsonObject& occupant)
{
    auto response = failure(CommandError::kProjectInUse, message);
    if (!occupant.isEmpty()) response.insert(QStringLiteral("occupant"), occupant);
    return response;
}

bool succeeded(const QJsonObject& response)
{
    return response.value(QStringLiteral("status")) == QStringLiteral("ok");
}

struct StudioSession::State {
    harken::studio::ProjectManager& project = harken::studio::ProjectManager::instance();
    harken::studio::AudioEngine& engine = harken::studio::AudioEngine::instance();
    harken::studio::AuditionManager audition{&engine};
    harken::studio::IPCServer dispatcher{&engine, nullptr, harken::studio::CommandHost::Cli};
};

StudioSession::StudioSession(const QString& instanceId, int timeoutMs, std::function<bool()> canceled)
    : timeoutMs_(timeoutMs), canceled_(std::move(canceled))
{
    if (!instanceId.isEmpty()) {
        instance_ = std::make_unique<StudioInstanceClient>(instanceId);
        return;
    }
    state_ = std::make_unique<State>();
    QObject::connect(&state_->project, &harken::studio::ProjectManager::errorOccurred,
        &state_->dispatcher, [](const QString& message) { qWarning().noquote() << message; });
    QObject::connect(&state_->project, &harken::studio::ProjectManager::warningOccurred,
        &state_->dispatcher, [](const QString& message) { qWarning().noquote() << message; });
    state_->dispatcher.setProjectManager(&state_->project);
    state_->dispatcher.setAppState(harken::studio::IPCServer::AppState::Ready);
    harken::studio::registerEditorCommands({&state_->engine, &state_->project,
        &state_->dispatcher, &state_->audition});
}

StudioSession::StudioSession(harken::studio::IPCServer& dispatcher, int timeoutMs, std::function<bool()> canceled)
    : desktopDispatcher_(&dispatcher), timeoutMs_(timeoutMs), canceled_(std::move(canceled))
{
}

StudioSession::~StudioSession()
{
    if (!state_) return;
    state_->dispatcher.waitForPendingOperations();
    QCoreApplication::sendPostedEvents(&state_->dispatcher, QEvent::MetaCall);
    harken::studio::RemoteSession::instance().shutdown();
    if (state_->project.isProjectOpen()) state_->project.closeProject();
    state_->engine.shutdown();
    QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
}

QJsonObject StudioSession::open(const QString& path, int timeoutMs, const std::function<bool()>& canceled)
{
    if (isAttached()) return execute(QStringLiteral("open_project"),
        {{QStringLiteral("path"), path}}, timeoutMs, canceled);
    if (path.trimmed().isEmpty())
        return failure(CommandError::kInvalidArguments, QStringLiteral("Project path is required."));
    const auto location = harken::studio::ProjectLocator::locate(path);
    if (!location.ok())
        return failure(harken::studio::projectIssueCode(location.issue), QStringLiteral("Cannot locate a unique Harken project: %1").arg(path));
    auto acquisition = harken::studio::ProjectInstance::acquire(location.projectFilePath,
        harken::studio::ProjectInstance::Role::Cli);
    if (acquisition.status != harken::studio::ProjectInstance::Status::Acquired)
        return projectInUse(acquisition.error, acquisition.occupant);
    QString error;
    if (!harken::studio::SchemaArchive::instance().verifyBuildSnapshot(&error))
        return failure(CommandError::kSchemaUnavailable, error);
    auto prepared = harken::studio::ProjectManager::prepareProject(location.projectFilePath, false, {}, {}, canceled);
    if (canceled()) return failure(QStringLiteral("CANCELED"), QStringLiteral("Interrupted while opening the project."));
    if (!prepared.project)
        return failure(CommandError::kOpenProjectFailed, prepared.error);
    prepared.instance = acquisition.instance;
    if (state_->project.isProjectOpen() && !state_->project.closeProject())
        return failure(CommandError::kCloseProjectFailed, QStringLiteral("Cannot close the active project."));
    const auto closed = waitForProjectClose(timeoutMs, canceled);
    if (!succeeded(closed)) return closed;
    if (!state_->project.commitPreparedProject(std::move(prepared)))
        return failure(CommandError::kOpenProjectFailed, QStringLiteral("Cannot activate the prepared project."));
    state_->project.startWatchingCurrentProject();
    state_->project.publishProjectOpened();
    return state_->dispatcher.dispatchCommand(QStringLiteral("get_project_info"), {});
}

QJsonObject StudioSession::describe(const QString& name) const
{
    if (isAttached()) return dispatchDesktop(QStringLiteral("get_command_schema"),
        {{QStringLiteral("command"), name}}, timeoutMs_, canceled_);
    return state_->dispatcher.dispatchCommand(QStringLiteral("get_command_schema"),
        {{QStringLiteral("command"), name}});
}

QJsonObject StudioSession::commands() const
{
    if (isAttached()) return dispatchDesktop(QStringLiteral("list_commands"), {}, timeoutMs_, canceled_);
    return state_->dispatcher.dispatchCommand(QStringLiteral("list_commands"), {});
}

QJsonObject StudioSession::validate(const QString& name, const QJsonObject& args) const
{
    if (instance_) return instance_->validate(name, args, timeoutMs_, canceled_);
    if (state_ && !state_->dispatcher.allCommandNames().contains(name))
        return failure(CommandError::kUnknownCommand,
            QStringLiteral("Unknown command '%1'. Run HarkenStudioCLI commands to discover available commands.").arg(name));
    QJsonObject schema;
    if (isAttached()) {
        const auto description = describe(name);
        if (!succeeded(description)) return description;
        schema = description.value(QStringLiteral("result")).toObject().value(QStringLiteral("inputSchema")).toObject();
    } else {
        schema = harken::studio::commandInputSchema(name);
    }
    if (schema.isEmpty())
        return failure(CommandError::kCommandContractMissing,
            QStringLiteral("Command '%1' has no argument contract.").arg(name));
    QString error;
    if (!harken::studio::validateCommandArguments(args, schema, &error)) {
        auto response = failure(CommandError::kInvalidArguments, error);
        response.insert(QStringLiteral("command"), name);
        response.insert(QStringLiteral("suggestion"),
            QStringLiteral("Run HarkenStudioCLI commands %1 for parameter requirements.").arg(name));
        return response;
    }
    return {{QStringLiteral("status"), QStringLiteral("ok")}};
}

QJsonObject StudioSession::dispatchDesktop(const QString& name, const QJsonObject& args,
                                          int timeoutMs, const std::function<bool()>& canceled,
                                          const QString& expectedProjectSession) const
{
    if (instance_) return instance_->execute(name, args, timeoutMs, canceled, expectedProjectSession);
    if (canceled && canceled()) return failure(QStringLiteral("CANCELED"), QStringLiteral("Interrupted."));
    if (!desktopDispatcher_)
        return failure(CommandError::kSessionClosed, QStringLiteral("The Studio command session has ended."));
    harken::studio::IPCServer::IPCDispatchContext context;
    context.source = harken::studio::ActionSource::IPC;
    context.origin = harken::studio::IPCServer::DispatchOrigin::CLI;
    context.expectedProjectSession = expectedProjectSession;
    return desktopDispatcher_->dispatchCommand(name, args, context);
}

QJsonObject StudioSession::execute(const QString& name, const QJsonObject& args,
                                  int timeoutMs, const std::function<bool()>& canceled)
{
    QElapsedTimer timer;
    timer.start();
    QString projectSession;
    while (true) {
        if (canceled && canceled())
            return failure(QStringLiteral("CANCELED"), QStringLiteral("Interrupted before executing the command."));
        auto response = executeOnce(name, args, qMax(1, timeoutMs - static_cast<int>(timer.elapsed())), canceled, projectSession);
        if (response.value(QStringLiteral("code")) != CommandError::kRuntimeSyncPending) return response;
        projectSession = response.value(QStringLiteral("result")).toObject()
            .value(QStringLiteral("project_session_id")).toString();
        if (timer.elapsed() >= timeoutMs)
            return failure(QStringLiteral("TIMEOUT"), QStringLiteral("The current project did not become ready for playback."));
        QCoreApplication::processEvents(QEventLoop::AllEvents, 10);
        if (state_) state_->engine.serviceRuntime();
        QThread::msleep(10);
    }
}

QJsonObject StudioSession::executeOnce(const QString& name, const QJsonObject& args,
                                      int timeoutMs, const std::function<bool()>& canceled,
                                      const QString& expectedProjectSession)
{
    if (isAttached()) {
        auto response = dispatchDesktop(name, args, timeoutMs, canceled, expectedProjectSession);
        if (succeeded(response)
            && (name == QStringLiteral("close_project") || name == QStringLiteral("create_project"))) {
            const auto closed = waitForProjectClose(timeoutMs, canceled);
            if (!succeeded(closed)) return closed;
            auto result = response.value(QStringLiteral("result")).toObject();
            result.insert(QStringLiteral("closing"), false);
            response.insert(QStringLiteral("result"), result);
        }
        return finishOperation(std::move(response), timeoutMs, canceled);
    }
    if (canceled()) return failure(QStringLiteral("CANCELED"), QStringLiteral("Interrupted."));
    const auto validated = validate(name, args);
    if (!succeeded(validated)) return validated;
    QCoreApplication::processEvents(QEventLoop::AllEvents, 10);
    state_->engine.serviceRuntime();
    const auto settled = waitForProjectClose(timeoutMs, canceled);
    if (!succeeded(settled)) return settled;
    if (name == QStringLiteral("open_project")) {
        if (harken::studio::PackBuildRunner::instance().isRunning()
            || harken::studio::PackGenerationRecordStore::instance().isExporting()) {
            return failure(CommandError::kPackBuildInProgress,
                QStringLiteral("The project is read-only while packs are being exported. Wait for completion or cancel_pack_build."));
        }
        return open(args.value(QStringLiteral("path")).toString(), timeoutMs, canceled);
    }
    std::shared_ptr<harken::studio::ProjectInstance> creationInstance;
    if (name == QStringLiteral("create_project")) {
        QString schemaError;
        if (!harken::studio::SchemaArchive::instance().verifyBuildSnapshot(&schemaError))
            return failure(CommandError::kSchemaUnavailable, schemaError);
        const QString projectName = args.value(QStringLiteral("name")).toString();
        const QString location = args.value(QStringLiteral("location")).toString();
        if (projectName.isEmpty() || location.isEmpty())
            return failure(CommandError::kInvalidArguments, QStringLiteral("name and location are required."));
        if (projectName == QStringLiteral(".") || projectName == QStringLiteral("..")
            || projectName.contains('/') || projectName.contains('\\'))
            return failure(CommandError::kInvalidArguments, QStringLiteral("name must be a single directory name."));
        const QString root = QDir(location).filePath(projectName);
        if (QFileInfo::exists(root))
            return failure(CommandError::kProjectExists, QStringLiteral("The project directory already exists: %1").arg(root));
        auto acquisition = harken::studio::ProjectInstance::acquire(QDir(root).filePath(projectName + QStringLiteral(".hsp")),
            harken::studio::ProjectInstance::Role::Cli);
        if (acquisition.status != harken::studio::ProjectInstance::Status::Acquired)
            return projectInUse(acquisition.error, acquisition.occupant);
        creationInstance = std::move(acquisition.instance);
    }
    harken::studio::IPCServer::IPCDispatchContext context;
    context.source = harken::studio::ActionSource::IPC;
    context.origin = harken::studio::IPCServer::DispatchOrigin::IPC;
    context.expectedProjectSession = expectedProjectSession;
    auto response = state_->dispatcher.dispatchCommand(name, args, context);
    if (name == QStringLiteral("close_project") && succeeded(response)) {
        const auto closed = waitForProjectClose(timeoutMs, canceled);
        if (!succeeded(closed)) return closed;
        auto result = response.value(QStringLiteral("result")).toObject();
        result.insert(QStringLiteral("closing"), false);
        response.insert(QStringLiteral("result"), result);
    }
    if (name == QStringLiteral("create_project") && succeeded(response)) {
        const auto closed = waitForProjectClose(timeoutMs, canceled);
        if (!succeeded(closed)) return closed;
        const auto* project = state_->project.currentProject();
        if (!project)
            return failure(CommandError::kCreateProjectFailed, QStringLiteral("The created project could not be opened."));
        auto result = response.value(QStringLiteral("result")).toObject();
        result.insert(QStringLiteral("path"), project->projectPath);
        result.insert(QStringLiteral("closing"), false);
        response.insert(QStringLiteral("result"), result);
    }
    if (name == QStringLiteral("load_pack") || name == QStringLiteral("unload_pack")) {
        const auto backpressured = [&] {
            return !succeeded(response)
                && response.value(QStringLiteral("result")).toObject()
                    .value(QStringLiteral("runtime_result")).toInteger()
                    == static_cast<qint32>(harken::studio::bridge::kEngineBackpressure);
        };
        if (backpressured()) {
            QEventLoop loop;
            QTimer retry;
            QTimer deadline;
            deadline.setSingleShot(true);
            QObject::connect(&retry, &QTimer::timeout, &loop, [&] {
                if (canceled())
                    response = failure(QStringLiteral("CANCELED"), QStringLiteral("Interrupted while applying pack changes."));
                else
                    response = state_->dispatcher.dispatchCommand(name, args, context);
                if (!backpressured()) loop.quit();
            });
            QObject::connect(&deadline, &QTimer::timeout, &loop, [&] {
                response = failure(QStringLiteral("TIMEOUT"), QStringLiteral("The runtime did not finish applying pack changes."));
                loop.quit();
            });
            deadline.start(timeoutMs);
            retry.start(10);
            loop.exec();
        }
    }
    return finishOperation(std::move(response), timeoutMs, canceled);
}

QJsonObject StudioSession::finishOperation(QJsonObject response, int timeoutMs,
                                          const std::function<bool()>& canceled)
{
    if (!succeeded(response)) return response;
    const auto result = response.value(QStringLiteral("result")).toObject();
    if (noWait_ && result.value(QStringLiteral("async")).toBool()) return response;
    if (result.value(QStringLiteral("success")).isBool()
        && !result.value(QStringLiteral("success")).toBool()) {
        response.insert(QStringLiteral("status"), QStringLiteral("error"));
        response.insert(QStringLiteral("code"), CommandError::kCommandFailed);
        return response;
    }
    if (!result.value(QStringLiteral("async")).toBool()) return response;
    const auto operation = result.value(QStringLiteral("operation")).toObject();
    const QString statusCommand = operation.value(QStringLiteral("status_command")).toString();
    const auto statusArgs = operation.value(QStringLiteral("status_args")).toObject();
    if (statusCommand.isEmpty())
        return failure(CommandError::kAsyncProtocolRequired, QStringLiteral("The command has no discoverable completion query."));
    QElapsedTimer timer;
    timer.start();
    harken::studio::IPCServer::IPCDispatchContext context;
    context.source = harken::studio::ActionSource::IPC;
    context.origin = harken::studio::IPCServer::DispatchOrigin::IPC;
    const auto unfinished = [&](QJsonObject error) {
        if (isAttached()) {
            error.insert(QStringLiteral("result"), result);
            error.insert(QStringLiteral("suggestion"), QStringLiteral(
                "The operation may still complete in Studio. Query %1 with the returned operation.status_args before retrying.")
                    .arg(statusCommand));
        }
        return error;
    };
    while (true) {
        if (canceled() || timer.elapsed() >= timeoutMs) {
            if (!isAttached()) {
                const QString cancel = operation.value(QStringLiteral("cancel_command")).toString();
                if (!cancel.isEmpty())
                    state_->dispatcher.dispatchCommand(cancel, operation.value(QStringLiteral("cancel_args")).toObject(), context);
                state_->dispatcher.waitForPendingOperations();
                QCoreApplication::sendPostedEvents(&state_->dispatcher, QEvent::MetaCall);
            }
            return unfinished(failure(canceled() ? QStringLiteral("CANCELED") : QStringLiteral("TIMEOUT"),
                QStringLiteral("The operation did not complete before waiting stopped.")));
        }
        QCoreApplication::processEvents(QEventLoop::AllEvents, 10);
        const auto status = isAttached()
            ? dispatchDesktop(statusCommand, statusArgs,
                qMax(1, timeoutMs - static_cast<int>(timer.elapsed())), canceled)
            : state_->dispatcher.dispatchCommand(statusCommand, statusArgs, context);
        if (!succeeded(status)) return unfinished(status);
        const auto progress = status.value(QStringLiteral("result")).toObject();
        if (!progress.value(QStringLiteral("in_progress")).toBool()) {
            const auto finished = progress.value(QStringLiteral("result")).toObject();
            if (progress.value(QStringLiteral("state")) == QStringLiteral("canceled"))
                return failure(QStringLiteral("CANCELED"), progress.value(QStringLiteral("message")).toString());
            if (finished.isEmpty())
                return failure(CommandError::kAsyncProtocolRequired, QStringLiteral("The operation ended without a completed result."));
            auto completed = finished;
            if (succeeded(completed)
                && completed.value(QStringLiteral("result")).toObject().value(QStringLiteral("success")) == false) {
                completed.insert(QStringLiteral("status"), QStringLiteral("error"));
                completed.insert(QStringLiteral("code"), CommandError::kCommandFailed);
                completed.insert(QStringLiteral("message"), QStringLiteral("One or more operation targets failed."));
            }
            return completed;
        }
        QThread::msleep(10);
    }
}

QJsonObject StudioSession::waitForProjectClose(int timeoutMs, const std::function<bool()>& canceled)
{
    QElapsedTimer timer;
    timer.start();
    while (true) {
        if (isAttached()) {
            const auto info = dispatchDesktop(QStringLiteral("get_project_info"), {},
                qMax(1, timeoutMs - static_cast<int>(timer.elapsed())), canceled);
            if (!succeeded(info)) return info;
            if (!info.value(QStringLiteral("result")).toObject().value(QStringLiteral("closing")).toBool()) break;
        } else if (!state_->project.isClosing()) {
            break;
        }
        if (canceled())
            return failure(QStringLiteral("CANCELED"), QStringLiteral("Interrupted while closing the project."));
        if (timer.elapsed() >= timeoutMs)
            return failure(QStringLiteral("TIMEOUT"), QStringLiteral("The project did not finish closing."));
        QCoreApplication::processEvents(QEventLoop::AllEvents, 10);
        if (state_) state_->engine.serviceRuntime();
        if (isAttached() || state_->project.isClosing()) QThread::msleep(10);
    }
    return {{QStringLiteral("status"), QStringLiteral("ok")}};
}

QJsonObject StudioSession::save()
{
    if (isAttached()) return dispatchDesktop(QStringLiteral("save_project"), {}, timeoutMs_, canceled_);
    if (!state_->project.isProjectOpen())
        return failure(CommandError::kNoProjectOpen, QStringLiteral("No project is open to save."));
    return state_->dispatcher.dispatchCommand(QStringLiteral("save_project"), {});
}

}
