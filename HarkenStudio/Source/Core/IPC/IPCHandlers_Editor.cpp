#include "CommandArgumentValidator.h"
#include "IPCServerInternal.h"
#include "../ObjectCommand.h"
#include "ActionManager.h"
#include "../UndoCommands.h"
#include "../ActionStepEditing.h"
#include "../Components/VAudio.h"
#include "../Components/VMixNode.h"
#include "../CommandErrors.h"
#include <QElapsedTimer>
#include <QDateTime>
#include <algorithm>

namespace harken::studio {

QJsonObject deprecateCommand(QJsonObject response, const char* replacement);

void IPCServer::registerEditorHandlers()
{
    registerDesktopHandler("get_blueprint");
    commandHandlers_["get_signal_chain"] = [this](const QJsonObject& args) { return handleGetSignalChain(args); };
    registerDesktopHandler("set_blueprint_layer");
    registerDesktopHandler("get_blueprint_layers");


    commandHandlers_["get_action_definition"] = [this](const QJsonObject& args) { return handleGetActionDefinition(args); };
    commandHandlers_["list_actions"] = [this](const QJsonObject& args) { return handleListActions(args); };

    commandHandlers_["undo"] = [this](const QJsonObject& args) { return handleUndo(args); };
    commandHandlers_["redo"] = [this](const QJsonObject& args) { return handleRedo(args); };
    commandHandlers_["can_undo"] = [this](const QJsonObject& args) { return handleCanUndo(args); };
    commandHandlers_["can_redo"] = [this](const QJsonObject& args) { return handleCanRedo(args); };
    commandHandlers_["query_objects"] = [this](const QJsonObject& args) { return handleQueryObjects(args); };
    commandHandlers_["search_objects"] = [this](const QJsonObject& args) { return handleSearchObjects(args); };
    commandHandlers_["get_references"] = [this](const QJsonObject& args) { return handleGetReferences(args); };
    commandHandlers_["get_changes"] = [this](const QJsonObject& args) { return handleGetChanges(args); };
    commandHandlers_["batch"] = [this](const QJsonObject& args) { return handleBatch(args); };

    registerDesktopHandler("list_open_dialogs");

    registerDesktopHandler("dismiss_dialog");
}









QJsonObject IPCServer::handleGetActionDefinition(const QJsonObject& args)
{

    if (!projectManager_ || !projectManager_->isProjectOpen())
    {
        return errorResponse(CommandError::kNoProjectOpen,
                             "No project is currently open");
    }

    ProjectData* project = projectManager_->currentProject();
    const auto resolved = resolveObject(project, args.value(QStringLiteral("id")).toString());
    if (!resolved.item)
        return errorResponse(resolved.code, resolved.message);
    ProjectItem* actionItem = resolved.item;
    if (actionItem->type != ProjectItem::Type::Action)
        return errorResponse(CommandError::kInvalidArguments, "id must reference an Action");

    QJsonArray actionsArray;
    auto* actionComponent = actionItem->comp<VAction>();
    if (actionComponent)
    {
        for (const auto& action : actionComponent->steps)
        {
            const ProjectItem* target = project ? project->registry().item(action.targetGuid) : nullptr;
            QJsonObject actionObj;
            actionObj["type"] = action.typeString();
            if (target)
                actionObj["target"] = objectIdentity(project, target);
            actionObj["delay"] = static_cast<double>(action.delay);
            actionObj["fade_time"] = static_cast<double>(action.fadeTime);
            actionsArray.append(actionObj);
        }
    }

    QJsonObject info = objectIdentity(project, actionItem);
    info.insert(QStringLiteral("actions"), actionsArray);
    info.insert(QStringLiteral("steps"), actionComponent ? ActionStepEditing::stepsToJson(actionComponent->steps) : QJsonArray{});
    return successResponse(info);
}


QJsonObject IPCServer::handleListActions(const QJsonObject& args)
{
    
    if (!projectManager_ || !projectManager_->isProjectOpen())
    {
        return errorResponse(CommandError::kNoProjectOpen, 
                             "No project is currently open");
    }
    
    ProjectData* project = projectManager_->currentProject();
    if (!project) return errorResponse(CommandError::kNoProjectOpen, "Project closed during command");
    
    std::vector<ProjectItem*> actions = project->registry().itemsOfType(ProjectItem::Type::Action);
    project->registry().sortInTreeOrder(actions);

    const auto page = readPage(args, project);
    if (!page.errorCode.isEmpty())
        return errorResponse(page.errorCode, page.errorMessage);
    return successResponse(paginateItems(actions, page, [project](const ProjectItem* item) {
        return objectIdentity(project, item);
    }));
}





QJsonObject IPCServer::handleUndo(const QJsonObject& args)
{
    Q_UNUSED(args);
    
    UndoRedoManager& undoManager = UndoRedoManager::instance();
    
    if (!undoManager.undo())
    {
        return errorResponse(CommandError::kCannotUndo, 
                             undoManager.undoStack()->canUndo()
                                 ? "Undo is blocked by active work or a changed project"
                                 : "Nothing to undo");
    }
    
    
    return successResponse(QJsonObject{
        {"success", true}
    });
}


QJsonObject IPCServer::handleRedo(const QJsonObject& args)
{
    Q_UNUSED(args);
    
    UndoRedoManager& undoManager = UndoRedoManager::instance();
    
    if (!undoManager.redo())
    {
        return errorResponse(CommandError::kCannotRedo, 
                             undoManager.undoStack()->canRedo()
                                 ? "Redo is blocked by active work or a changed project"
                                 : "Nothing to redo");
    }
    
    
    return successResponse(QJsonObject{
        {"success", true}
    });
}


QJsonObject IPCServer::handleCanUndo(const QJsonObject& args)
{
    Q_UNUSED(args);
    
    UndoRedoManager& undoManager = UndoRedoManager::instance();
    
    QJsonObject result;
    result["can_undo"] = undoManager.canUndo();
    result["text"] = undoManager.undoStack()->undoText();
    
    return successResponse(result);
}


QJsonObject IPCServer::handleCanRedo(const QJsonObject& args)
{
    Q_UNUSED(args);
    
    UndoRedoManager& undoManager = UndoRedoManager::instance();
    
    QJsonObject result;
    result["can_redo"] = undoManager.canRedo();
    result["text"] = undoManager.undoStack()->redoText();
    
    return successResponse(result);
}



QJsonObject IPCServer::handleQueryObjects(const QJsonObject& args)
{
    auto* project = projectManager_ ? projectManager_->currentProject()
                                    : ProjectManager::instance().currentProject();
    if (!project)
        return errorResponse(CommandError::kNoProjectOpen, "No project is currently open");
    const auto result = queryObjects(*project, args);
    if (!result.ok)
        return errorResponse(result.errorCode, result.errorMessage);
    return successResponse(result.data);
}

QJsonObject IPCServer::handleSearchObjects(const QJsonObject& args)
{
    auto* project = projectManager_ ? projectManager_->currentProject()
                                    : ProjectManager::instance().currentProject();
    if (!project)
        return errorResponse(CommandError::kNoProjectOpen, "No project is currently open");
    if (!searchIndex_)
        searchIndex_ = std::make_unique<ObjectSearchIndex>();
    const auto result = searchIndex_->search(*project, args);
    if (!result.ok)
        return errorResponse(result.errorCode, result.errorMessage);
    return successResponse(result.data);
}

QJsonObject IPCServer::handleGetReferences(const QJsonObject& args)
{
    auto* project = projectManager_ ? projectManager_->currentProject()
                                    : ProjectManager::instance().currentProject();
    if (!project)
        return errorResponse(CommandError::kNoProjectOpen, "No project is currently open");
    const auto result = getObjectReferences(*project, args);
    if (!result.ok)
        return errorResponse(result.errorCode, result.errorMessage);
    return successResponse(result.data);
}



namespace {

ObjectChanges normalizePrimaryChanges(const ObjectRegistry& registry, ObjectChanges changes)
{
    QSet<QUuid> owners;
    for (auto* group : {&changes.created, &changes.moved, &changes.renamed, &changes.touched, &changes.removed}) {
        group->removeIf([&](const QUuid& guid) {
            const auto* entry = registry.entry(guid);
            if (!entry) return group != &changes.removed && !changes.removed.contains(guid);
            if (entry->kind == ObjectKind::Item) return false;
            if (registry.item(entry->owner)) owners.insert(entry->owner);
            return true;
        });
    }
    changes.touched.unite(owners);
    return changes;
}

ObjectChanges primaryChanges(const ObjectRegistry& registry, RevisionToken since)
{
    if (since.instanceId != registry.instanceId()) {
        ObjectChanges unavailable;
        unavailable.complete = false;
        return unavailable;
    }
    return normalizePrimaryChanges(registry, registry.changesSince(since.revision));
}

QSet<QUuid> changedIds(const ObjectChanges& changes)
{
    return changes.created | changes.removed | changes.moved | changes.renamed | changes.touched;
}

QJsonArray guidList(const QSet<QUuid>& ids)
{
    QJsonArray result;
    for (const auto& id : ids)
        result.append(id.toString(QUuid::WithoutBraces));
    return result;
}

}

QJsonObject IPCServer::handleGetChanges(const QJsonObject& args)
{
    const auto* project = projectManager_ ? projectManager_->currentProject()
                                          : ProjectManager::instance().currentProject();
    if (!project)
        return errorResponse(CommandError::kNoProjectOpen, "No project is currently open");
    const auto expected = parseRevision(args.value("revision"));
    if (!expected)
        return errorResponse(CommandError::kInvalidArguments, "Invalid revision token");
    auto changes = primaryChanges(project->registry(), *expected);
    if (changedIds(changes).size() > 1000) {
        changes = {};
        changes.complete = false;
    }
    return successResponse(QJsonObject{
        {"revision", revisionToken(project)}, {"complete", changes.complete},
        {"created", guidList(changes.created)}, {"removed", guidList(changes.removed)},
        {"moved", guidList(changes.moved)}, {"renamed", guidList(changes.renamed)},
        {"touched", guidList(changes.touched)}, {"project", changes.project},
        {"folders", changes.folders}, {"projection", changes.projection}
    });
}

QJsonObject IPCServer::handleBatch(const QJsonObject& args)
{
    const QJsonArray commands = args.value(QStringLiteral("commands")).toArray();
    if (commands.isEmpty())
        return errorResponse(CommandError::kInvalidArguments, "commands must contain at least one command");

    for (qsizetype index = 0; index < commands.size(); ++index) {
        const auto request = commands.at(index).toObject();
        const auto name = request.value(QStringLiteral("cmd")).toString();
        if (name == QLatin1String("batch"))
            return errorResponse(CommandError::kNotBatchable, QStringLiteral("Nested batch is not allowed"));
        const auto description = describeEditorCommand(name, this);
        if (!description.value(QStringLiteral("registered")).toBool())
            return errorResponse(CommandError::kInvalidArguments,
                QStringLiteral("Unknown command '%1'").arg(name));
        const bool readOnly = isReadOnlyCommand(name);
        const ActionDef* action = ActionManager::instance().findAction(name);
        if (!readOnly && !(action && action->undoable))
            return errorResponse(CommandError::kNotBatchable,
                QStringLiteral("Command '%1' cannot run inside a batch").arg(name));
        const auto schema = description.value(QStringLiteral("inputSchema")).toObject();
        QString error;
        if (!schema.isEmpty()
            && !validateCommandArguments(request.value(QStringLiteral("args")).toObject(), schema, &error))
            return errorResponse(CommandError::kInvalidArguments, error);
    }

    auto* project = projectManager_ ? projectManager_->currentProject()
                                    : ProjectManager::instance().currentProject();
    std::optional<ObjectChanges> others;
    QSet<QUuid> otherIds;
    if (args.contains("revision")) {
        const auto expected = parseRevision(args.value("revision"));
        if (!expected)
            return errorResponse(CommandError::kInvalidArguments, "Invalid revision token");
        if (!project)
            return errorResponse(CommandError::kNoProjectOpen, "No project is currently open");
        others = primaryChanges(project->registry(), *expected);
        if (!others->complete)
            return errorResponse(CommandError::kRevisionChanged, "The project revision is no longer available");
        otherIds = changedIds(*others);
    }

    const QString label = args.value(QStringLiteral("label")).toString(QStringLiteral("Batch"));
    UndoRedoManager::instance().beginMacro(label);
    const bool checkConflicts = others && (!otherIds.isEmpty() || others->project || others->folders);
    ObjectChanges capturedOwn;
    QJsonArray results;
    {
        std::optional<ObjectRegistry::ChangeCapture> capture;
        if (checkConflicts)
            capture.emplace(project->registry(), capturedOwn);
        for (qsizetype index = 0; index < commands.size(); ++index) {
            const auto request = commands.at(index).toObject();
            const auto name = request.value(QStringLiteral("cmd")).toString();
            auto response = handleCommand(name, request.value(QStringLiteral("args")).toObject());
            response.insert(QStringLiteral("command"), name);
            response.insert(QStringLiteral("index"), static_cast<int>(index));
            results.append(response);
            if (response.value(QStringLiteral("status")) == QLatin1String("ok"))
                continue;
            capture.reset();
            UndoRedoManager::instance().cancelMacro();
            QJsonObject failure = errorResponse(CommandError::kBatchFailed,
                QStringLiteral("Command %1 failed").arg(index));
            failure.insert(QStringLiteral("index"), static_cast<int>(index));
            failure.insert(QStringLiteral("command"), name);
            failure.insert(QStringLiteral("error"), response);
            failure.insert(QStringLiteral("results"), results);
            return failure;
        }
    }
    if (checkConflicts) {
        const auto own = normalizePrimaryChanges(project->registry(), std::move(capturedOwn));
        const auto conflicts = otherIds & changedIds(own);
        if (!own.complete || !conflicts.isEmpty() || (others->project && own.project)
            || (others->folders && own.folders)) {
            UndoRedoManager::instance().cancelMacro();
            auto failure = errorResponse(CommandError::kRevisionChanged, "The project changed before this batch");
            failure.insert("conflicts", guidList(conflicts));
            failure.insert("revision", revisionToken(project));
            return failure;
        }
    }
    UndoRedoManager::instance().endMacro();
    return successResponse(QJsonObject{
        {QStringLiteral("results"), results},
        {QStringLiteral("revision"), revisionToken(project)}
    });
}

namespace {

QJsonObject signalChainNodeJson(const ProjectData& project, const SignalChainNode& node)
{
    QJsonObject obj = objectIdentity(&project, project.registry().item(node.guid));
    obj[QStringLiteral("volume")] = node.volume;
    obj[QStringLiteral("pitch")] = node.pitch;
    obj[QStringLiteral("child_count")] = node.childCount;
    if (!node.mediaPath.isEmpty())
        obj[QStringLiteral("media_path")] = node.mediaPath;
    return obj;
}

QJsonArray signalChainNodesJson(const ProjectData& project, const std::vector<SignalChainNode>& nodes)
{
    QJsonArray array;
    for (const auto& node : nodes)
        array.append(signalChainNodeJson(project, node));
    return array;
}

QJsonObject signalChainJson(const ProjectData& project, const SignalChainView& view)
{
    QJsonArray busChain;
    for (const auto& bus : view.busChain) {
        QJsonObject busObj = objectIdentity(&project, project.registry().item(bus.busGuid));
        busObj[QStringLiteral("bus_type")] = bus.type;
        busObj[QStringLiteral("volume")] = bus.volume;
        QJsonArray sends;
        for (const auto& send : bus.sends) {
            sends.append(QJsonObject{
                {QStringLiteral("target_bus_id"), send.targetBusGuid.toString(QUuid::WithoutBraces)},
                {QStringLiteral("target_bus_name"), send.targetBusName},
                {QStringLiteral("send_level"), send.sendLevel},
                {QStringLiteral("type"), sendTypeName(send.type)},
                {QStringLiteral("duck_target"), send.duckTarget}});
        }
        busObj[QStringLiteral("sends")] = sends;
        busChain.append(busObj);
    }

    QJsonArray slotSources;
    for (const auto& source : view.slotSources) {
        slotSources.append(QJsonObject{
            {QStringLiteral("slot"), source.slot},
            {QStringLiteral("slot_owner_id"), source.ownerGuid.toString(QUuid::WithoutBraces)},
            {QStringLiteral("slot_owner_name"), source.ownerName},
            {QStringLiteral("source"), source.source},
            {QStringLiteral("via"), source.via}});
    }

    QJsonArray breadcrumb;
    for (const auto& crumb : view.breadcrumb)
        breadcrumb.append(crumb);

    QJsonObject obj{
        {QStringLiteral("self"), signalChainNodeJson(project, view.self)},
        {QStringLiteral("children"), signalChainNodesJson(project, view.children)},
        {QStringLiteral("placement_chain"), signalChainNodesJson(project, view.placementChain)},
        {QStringLiteral("organization_chain"), signalChainNodesJson(project, view.organizationChain)},
        {QStringLiteral("bus_chain"), busChain},
        {QStringLiteral("breadcrumb"), breadcrumb},
        {QStringLiteral("bus_slot_owner_id"), view.busSlotOwnerGuid.toString(QUuid::WithoutBraces)},
        {QStringLiteral("slot_sources"), slotSources},
        {QStringLiteral("placement_context_valid"), view.placementContextValid}};
    if (!view.placementContextError.isEmpty())
        obj[QStringLiteral("placement_context_error")] = view.placementContextError;
    return obj;
}

}

QJsonObject IPCServer::handleGetSignalChain(const QJsonObject& args)
{
    QJsonObject result;
    auto* project = ProjectManager::instance().currentProject();
    if (!project) {
        result["status"] = "error";
        result["code"] = CommandError::kNoProjectOpen;
        result["message"] = "No project is open";
        return result;
    }

    const auto resolved = resolveObject(project, args.value(QStringLiteral("id")).toString());
    ProjectItem* item = resolved.item;
    if (!item) {
        result["status"] = "error";
        result["code"] = resolved.code;
        result["message"] = resolved.message;
        return result;
    }

    auto view = ProjectManager::buildSignalChainView(project, item);

    result["status"] = "ok";
    result["result"] = signalChainJson(*project, view);
    return result;
}

QJsonObject deprecateCommand(QJsonObject response, const char* replacement)
{
    if (response["status"].toString() == QLatin1String("ok")) {
        response["deprecated"] = true;
        response["use_instead"] = QLatin1String(replacement);
    }
    return response;
}

}
