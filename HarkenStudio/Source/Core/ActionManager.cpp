
#include "ActionManager.h"
#include "CommandArgumentValidator.h"
#include "CommandSchemas.h"
#include "ObjectRegistry.h"
#include "ProjectManager.h"
#include "UndoCommands.h"
#include "CommandErrors.h"
#include <QCoreApplication>
#include <QDebug>

namespace harken::studio {


ActionManager::ActionManager()
    : QObject(nullptr)
{
}

ActionManager& ActionManager::instance()
{
    static ActionManager inst;
    return inst;
}


void ActionManager::registerAction(const ActionDef& def)
{
    if (!commandSupportedByHost(commandHost_, def.id, def.requiresDesktop)) return;
    if (actions_.contains(def.id)) {
        qWarning() << "[ActionManager] Overwriting existing action:" << def.id;
    }
    actions_.insert(def.id, def);
}

void ActionManager::setCommandHost(CommandHost host)
{
    commandHost_ = host;
    for (auto it = actions_.begin(); it != actions_.end();) {
        if (!commandSupportedByHost(host, it.key(), it->requiresDesktop)) it = actions_.erase(it);
        else ++it;
    }
}

bool ActionManager::hasAction(const QString& id) const
{
    return actions_.contains(id);
}

void ActionManager::setActionHandler(const QString& id,
                                    std::function<ActionResult(const QJsonObject&)> handler)
{
    const auto action = actions_.find(id);
    Q_ASSERT(action != actions_.end());
    if (action != actions_.end()) action->handler = std::move(handler);
}


ActionResult ActionManager::execute(const QString& actionId,
                                     const QJsonObject& args,
                                     ActionSource source,
                                     const QObject* originator,
                                     UndoCommand* undoParent)
{
    Q_ASSERT(QThread::currentThread() == QCoreApplication::instance()->thread());

    auto* def = findAction(actionId);
    if (!def) {
        return {false, {}, CommandError::kUnknownAction,
                QString("Action not found: %1").arg(actionId)};
    }

    if (def->requiresDesktop && (!desktopAvailable_ || !def->handler))
        return {false, {}, CommandError::kDesktopRequired, "This action requires the desktop editor."};

    if (def->paramSchema.value("type") == "object") {
        QString error;
        if (!validateCommandArguments(args, def->paramSchema, &error))
            return {false, {}, CommandError::kInvalidArguments, error};
    }

    if (def->validate) {
        QString err = def->validate(args);
        if (!err.isEmpty()) {
            return {false, {}, CommandError::kValidationError, err};
        }
    }

    const QObject* previousOriginator = executeOriginator_;
    executeOriginator_ = originator;
    ActionResult result = def->handler(args);
    executeOriginator_ = previousOriginator;

    if (!result.success && source != ActionSource::IPC) {
        qWarning() << "[ActionManager]" << actionId << "failed:"
                   << result.errorCode << result.errorMessage;
    }

    if (result.success) {
        if (auto* project = ProjectManager::instance().currentProject()) {
            if (!result.authoringWriteSet.isEmpty()) project->registry().touch(result.authoringWriteSet);
            if (result.projectMetadataWrite) project->registry().touchProject();
        }
    }

    Q_ASSERT(!result.success || !def->undoable || !result.undoFn
             || !result.authoringWriteSet.isEmpty() || result.projectMetadataWrite);
    if (result.success && def->undoable && result.undoFn) {
        auto* command = new RuntimeActionCommand(
            result.undoText.isEmpty() ? def->displayName : result.undoText,
            std::move(result.undoFn),
            std::move(result.redoFn),
            result.mergeId,
            undoParent,
            std::move(result.canReplay),
            std::move(result.authoringWriteSet),
            result.projectMetadataWrite);
        if (!undoParent)
            UndoRedoManager::instance().push(command);
    }

    if (result.success) {
        emit actionExecuted(actionId, args, result.data, source);
    }

    return result;
}


const ActionDef* ActionManager::findAction(const QString& id) const
{
    auto it = actions_.constFind(id);
    if (it == actions_.constEnd())
        return nullptr;
    return &it.value();
}

// All registered action ids, unsorted; a lightweight alternative to actionCatalog().
QStringList ActionManager::actionNames() const
{
    QStringList names;
    names.reserve(actions_.size());
    for (auto it = actions_.constBegin(); it != actions_.constEnd(); ++it)
        names.append(it.key());
    return names;
}

QStringList ActionManager::actionsInCategory(const QString& category) const
{
    QStringList result;
    for (auto it = actions_.constBegin(); it != actions_.constEnd(); ++it) {
        if (it.value().category == category)
            result.append(it.key());
    }
    return result;
}

QJsonObject ActionManager::actionCatalog() const
{
    QJsonObject catalog;
    for (auto it = actions_.constBegin(); it != actions_.constEnd(); ++it) {
        const ActionDef& def = it.value();
        QJsonObject entry;
        entry["id"] = def.id;
        entry["displayName"] = def.displayName;
        entry["category"] = def.category;
        entry["paramSchema"] = def.paramSchema;
        entry["undoable"] = def.undoable;
        entry["requiresDesktop"] = def.requiresDesktop;
        catalog[def.id] = entry;
    }
    return catalog;
}


void ActionManager::clearAllForTesting()
{
    actions_.clear();
    commandHost_ = CommandHost::Desktop;
}

}
