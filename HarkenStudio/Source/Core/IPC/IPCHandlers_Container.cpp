#include "IPCServerInternal.h"
#include "../ObjectCommand.h"
#include "../CommandErrors.h"

namespace harken::studio {

void IPCServer::registerContainerHandlers()
{
    commandHandlers_["get_container_info"] = [this](const QJsonObject& args) { return handleGetContainerInfo(args); };
}

QJsonObject IPCServer::handleGetContainerInfo(const QJsonObject& args)
{
    if (!projectManager_ || !projectManager_->isProjectOpen())
    {
        return errorResponse(CommandError::kNoProjectOpen, "No project is currently open");
    }

    ProjectData* project = projectManager_->currentProject();
    if (!project) return errorResponse(CommandError::kNoProjectOpen, "Project closed during command");
    const auto resolved = resolveObject(project, args.value(QStringLiteral("id")).toString());
    if (!resolved.item)
        return errorResponse(resolved.code, resolved.message);
    ProjectItem* container = resolved.item;

    QJsonArray children;
    for (const auto& child : container->children())
    {
        QJsonObject childObj;
        childObj = objectIdentity(project, child.get());
        childObj["source_id"] = static_cast<qint64>(child->sourceID);
        children.append(childObj);
    }

    QJsonObject result;
    result = objectIdentity(project, container);
    result["asset_path"] = container->type == ProjectItem::Type::Sound ? container->sourcePath
        : container->parent() ? QString{} : project->itemFolderPath(container);
    result["children"] = children;
    result["child_count"] = static_cast<int>(container->children().size());

    return successResponse(result);
}

}
