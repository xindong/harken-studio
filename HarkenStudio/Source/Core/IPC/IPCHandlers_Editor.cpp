#include "CommandArgumentValidator.h"
#include "IPCServerInternal.h"
#include "../ObjectCommand.h"
#include "ActionManager.h"
#include "../UndoCommands.h"
#include "../ActionStepEditing.h"
#include "../Components/VAudio.h"
#include "../Components/VMixNode.h"
#include "../../Query/LMDBService.h"
#include "../../Query/LMDBQueryPipeline.h"
#include "../../Query/LMDBBenchmark.h"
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
    commandHandlers_["get_referencing_actions"] = [this](const QJsonObject& args) { return handleGetReferencingActions(args); };


    commandHandlers_["get_action_definition"] = [this](const QJsonObject& args) { return handleGetActionDefinition(args); };
    commandHandlers_["list_actions"] = [this](const QJsonObject& args) { return handleListActions(args); };

    commandHandlers_["undo"] = [this](const QJsonObject& args) { return handleUndo(args); };
    commandHandlers_["redo"] = [this](const QJsonObject& args) { return handleRedo(args); };
    commandHandlers_["can_undo"] = [this](const QJsonObject& args) { return handleCanUndo(args); };
    commandHandlers_["can_redo"] = [this](const QJsonObject& args) { return handleCanRedo(args); };
    commandHandlers_["query"] = [this](const QJsonObject& args) { return handleQuery(args); };
    commandHandlers_["batch"] = [this](const QJsonObject& args) { return handleBatch(args); };

    commandHandlers_["search_fulltext"] = [this](const QJsonObject& args) -> QJsonObject {
        QString query = args["query"].toString();
        if (query.isEmpty())
            return errorResponse(CommandError::kInvalidArguments, "query is required");
        int maxResults = args["max_results"].toInt(100);

        auto* project = ProjectManager::instance().currentProject();
        if (!project)
            return errorResponse(CommandError::kNoProjectOpen, "No project open");

        if (!vqlEngine_)
            return errorResponse(CommandError::kNoEngine, "VQL engine not available");

        vqlEngine_->setProject(project);

#ifdef HARKEN_HAS_LMDB
        auto* svc = vqlEngine_->lmdbService();
        if (!svc || !svc->isOpen())
            return errorResponse(CommandError::kSearchUnavailable, "The project search index could not be initialized or rebuilt");

        LMDBQueryPipeline pipeline(svc);
        pipeline.setQuery(query);
        pipeline.setMaxResults(maxResults);
        while (!pipeline.isFinished()) {
            auto status = pipeline.step(256);
            if (status == PipelineStatus::Error)
                return errorResponse(CommandError::kSearchError, "Pipeline error at stage: " + pipeline.stageName());
        }

        QJsonArray items;
        for (const auto& r : pipeline.results()) {
            QJsonObject obj;
            obj["objectID"] = static_cast<qint64>(r.objectID);
            obj["name"] = r.name;
            obj["type"] = r.type;
            obj["score"] = static_cast<double>(r.score);
            items.append(obj);
        }

        return successResponse(QJsonObject{
            {"items", items},
            {"count", items.size()},
            {"query", query}
        });
#else
        return errorResponse(CommandError::kSearchUnavailable, "This build does not include the full-text search backend");
#endif
    };

    commandHandlers_["search_status"] = [this](const QJsonObject&) -> QJsonObject {
        if (!vqlEngine_)
            return errorResponse(CommandError::kNoEngine, "VQL engine not available");
        bool searching = vqlEngine_->isSearching();
        return successResponse(QJsonObject{
            {"searching", searching}
        });
    };

    commandHandlers_["run_search_benchmark"] = [this](const QJsonObject& args) -> QJsonObject {
        Q_UNUSED(this);
        int count = args["object_count"].toInt(1000);
        if (count < 1) count = 1;
        if (count > 500000) count = 500000;

        auto benchResult = LMDBBenchmark::runSynthetic(count);
        if (!benchResult.complete) {
            auto response = errorResponse(CommandError::kSearchBenchmarkFailed, "The search benchmark could not complete");
            response.insert("result", benchResult.toJson());
            return response;
        }
        return successResponse(benchResult.toJson());
    };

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

    QString name = args["name"].toString();
    if (name.isEmpty())
    {
        return errorResponse(CommandError::kInvalidArguments,
                             "Action name is required",
                             "Provide a 'name' parameter with the action path or name.");
    }

    ProjectData* project = projectManager_->currentProject();
    if (!project) return errorResponse(CommandError::kNoProjectOpen, "Project closed during command");

    ProjectItem* actionItem = nullptr;
    const auto resolved = resolveObject(project, name);
    if (resolved.item)
        actionItem = resolved.item;
    else if (resolved.code == CommandError::kInvalidReference)
        actionItem = const_cast<ProjectItem*>(project->registry().callable(ProjectItem::Type::Action, name));
    else
        return errorResponse(resolved.code, resolved.message);
    if (!actionItem ||
        actionItem->type != ProjectItem::Type::Action)
    {
        return successResponse(QJsonObject{
            {"name", name},
            {"found", false},
            {"actions", QJsonArray{}}
        });
    }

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
    info.insert(QStringLiteral("found"), true);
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
    
    std::vector<const ProjectItem*> actions;
    std::function<void(const ProjectItem*)> collect = [&](const ProjectItem* item) {
        if (!item) return;
        if (item->type == ProjectItem::Type::Action)
            actions.push_back(item);
        for (const auto& child : item->children())
            collect(child.get());
    };
    for (const auto* binding : project->allFileBindings()) {
        if (binding && binding->rootItem) collect(binding->rootItem.get());
    }

    const quint64 revision = project->registry().revision();
    const auto page = readPage(args, revision);
    if (page.revisionChanged)
        return errorResponse(CommandError::kRevisionChanged, QStringLiteral("The project revision changed"));
    return successResponse(paginateItems(actions, page, revision, [project](const ProjectItem* item) {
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



QJsonObject IPCServer::handleQuery(const QJsonObject& args)
{
    QString vql = args["vql"].toString();
    if (vql.isEmpty())
        return errorResponse(CommandError::kInvalidQuery, "Missing 'vql' parameter",
                             "Provide a VQL query string, e.g. $ type:Sound where volume < -6");

    auto* project = ProjectManager::instance().currentProject();
    if (!project)
        return errorResponse(CommandError::kNoProjectOpen, "No project is loaded");

    vqlEngine_->setProject(project);

    std::vector<QString> returnFields;
    QJsonArray retArr = args["return"].toArray();
    for (const auto& v : retArr)
        returnFields.push_back(v.toString());

    VQLError error;
    QJsonArray results = vqlEngine_->queryJson(vql, returnFields, &error);

    if (error.isError())
        return errorResponse(CommandError::kQueryError, error.toString());

    QJsonObject result;
    result["items"]  = results;
    result["count"]  = results.size();
    result["vql"]    = vql;
    return successResponse(result);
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

    const QString label = args.value(QStringLiteral("label")).toString(QStringLiteral("Batch"));
    UndoRedoManager::instance().beginMacro(label);
    QJsonArray results;
    for (qsizetype index = 0; index < commands.size(); ++index) {
        const auto request = commands.at(index).toObject();
        const auto name = request.value(QStringLiteral("cmd")).toString();
        auto response = handleCommand(name, request.value(QStringLiteral("args")).toObject());
        response.insert(QStringLiteral("command"), name);
        response.insert(QStringLiteral("index"), static_cast<int>(index));
        results.append(response);
        if (response.value(QStringLiteral("status")) == QLatin1String("ok"))
            continue;
        UndoRedoManager::instance().cancelMacro();
        QJsonObject failure = errorResponse(CommandError::kBatchFailed,
            QStringLiteral("Command %1 failed").arg(index));
        failure.insert(QStringLiteral("index"), static_cast<int>(index));
        failure.insert(QStringLiteral("command"), name);
        failure.insert(QStringLiteral("error"), response);
        failure.insert(QStringLiteral("results"), results);
        return failure;
    }
    UndoRedoManager::instance().endMacro();
    const ProjectData* project = projectManager_ ? projectManager_->currentProject() : nullptr;
    return successResponse(QJsonObject{
        {QStringLiteral("results"), results},
        {QStringLiteral("revision"), project ? static_cast<qint64>(project->registry().revision()) : 0}
    });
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
    result["result"] = view.toJson();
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





QJsonObject IPCServer::handleGetReferencingActions(const QJsonObject& args)
{
    auto* project = ProjectManager::instance().currentProject();
    if (!project) {
        return errorResponse(CommandError::kNoProjectOpen, "No project is open");
    }

    const auto resolved = resolveObject(project, args.value(QStringLiteral("id")).toString());
    ProjectItem* targetItem = resolved.item;
    if (!targetItem)
        return errorResponse(resolved.code, resolved.message);

    const auto refs = targetItem
        ? ProjectManager::findReferencingActions(project, targetItem->guid())
        : std::vector<ProjectManager::ActionReference>{};

    QJsonArray actions;
    for (const auto& ref : refs) {
        QJsonObject action;
        action["actionName"] = ref.actionName;
        if (const auto* actionItem = project->registry().item(ref.actionGuid))
            action["action"] = objectIdentity(project, actionItem);
        action["actionType"] = ref.actionType;
        actions.append(action);
    }

    QJsonObject result;
    result["status"] = "ok";
    result["result"] = QJsonObject{
        {"id", targetItem->guid().toString(QUuid::WithoutBraces).toLower()},
        {"count", static_cast<int>(refs.size())},
        {"actions", actions}
    };
    return result;
}


}
