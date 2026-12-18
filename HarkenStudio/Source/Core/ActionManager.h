
#pragma once

#include <QObject>
#include <QJsonObject>
#include <QJsonArray>
#include <QString>
#include <QMap>
#include <QStringList>
#include <QSet>
#include <QUuid>
#include <functional>
#include <memory>
#include <optional>
#include <QThread>
#include <QCoreApplication>
#include <QDateTime>
#include "EditorCommandCatalog.h"


namespace harken::studio {

class UndoCommand;

enum class ActionSource { GUI, IPC, Remote, Internal };

struct ActionResult {
    bool success = false;
    QJsonObject data;
    QString errorCode;
    QString errorMessage;
    std::function<void()> undoFn;
    std::function<void()> redoFn;
    QString undoText;
    int mergeId = 0;
    std::function<bool()> canReplay;
    QSet<QUuid> authoringWriteSet;
    bool projectMetadataWrite = false;
};

struct ActionDef {
    QString id;
    QString displayName;
    QString category;
    QJsonObject paramSchema;
    bool undoable = true;

    std::function<ActionResult(const QJsonObject& args)> handler;
    std::function<QString(const QJsonObject& args)> validate;
    bool requiresDesktop = false;
};

class ActionManager : public QObject {
    Q_OBJECT

public:
    static ActionManager& instance();

    void registerAction(const ActionDef& def);
    void setCommandHost(CommandHost host);
    void setActionHandler(const QString& id,
                          std::function<ActionResult(const QJsonObject&)> handler);
    void setDesktopAvailable(bool available) { desktopAvailable_ = available; }
    bool hasAction(const QString& id) const;

    ActionResult execute(const QString& actionId,
                         const QJsonObject& args,
                         ActionSource source = ActionSource::Internal,
                         const QObject* originator = nullptr,
                         UndoCommand* undoParent = nullptr);

    // GUI originator of the execute() call currently on the stack (nullptr
    // outside execute, including undo/redo replay). Handlers forward it into
    // itemPropertyChanged / busChanged so panels can filter their own echo.
    const QObject* executeOriginator() const { return executeOriginator_; }

    const ActionDef* findAction(const QString& id) const;
    QStringList actionNames() const;
    QStringList actionsInCategory(const QString& category) const;
    QJsonObject actionCatalog() const;

    void clearAllForTesting();

signals:
    void actionExecuted(const QString& actionId,
                        const QJsonObject& args,
                        const QJsonObject& result,
                        harken::studio::ActionSource source);

private:
    ActionManager();
    ~ActionManager() override = default;

    QMap<QString, ActionDef> actions_;
    CommandHost commandHost_ = CommandHost::Desktop;
    bool desktopAvailable_ = false;
    const QObject* executeOriginator_ = nullptr;
};

class AudioEngine;
class ProjectManager;
class MainWindow;
class ProjectExplorer;
struct PhysicalFolder;
class BlueprintCanvasWidget;
class IPCServer;

}

namespace harken::studio {
class AuditionManager;
}

namespace harken::studio {

void registerMixerActions(ActionManager& mgr,
                          AudioEngine* engine,
                          ProjectManager* projectManager,
                          MainWindow* mainWindow);
void registerFieldGroupActions(ActionManager& mgr, ProjectManager* projectManager);
void registerConversionActions(ActionManager& mgr, ProjectManager* projectManager);
void registerProjectActions(ActionManager& mgr,
                           ProjectManager* projectManager,
                           std::function<bool(PhysicalFolder*)> selectFolder = {});
void registerProjectPlatformActions(ActionManager& mgr, ProjectManager* projectManager);
void registerContainerActions(ActionManager& mgr,
                              ProjectManager* projectManager);
void registerEditorActions(ActionManager& mgr,
                           ProjectManager* projectManager,
                           AudioEngine* engine,
                           BlueprintCanvasWidget* blueprintCanvas,
                           IPCServer* ipcServer);
void registerAuditionActions(ActionManager& mgr,
                              harken::studio::AuditionManager* auditionManager,
                              AudioEngine* engine = nullptr);
void registerSpatialActions(ActionManager& mgr,
                            AudioEngine* engine,
                            ProjectManager* projectManager);
void registerBindingActions(ActionManager& mgr);
void registerAdvancedActions(ActionManager& mgr,
                             AudioEngine* engine);
void registerAssetActions(ActionManager& mgr,
                          AudioEngine* engine,
                          ProjectManager* projectManager);
void registerRemoteActions(ActionManager& mgr);
void registerSystemActions(ActionManager& mgr,
                           AudioEngine* engine,
                           harken::studio::AuditionManager* audition,
                           QMap<quintptr, QJsonObject>* activePlaybacks);
void registerReadonlyActions(ActionManager& mgr, IPCServer* ipcServer);

}
