
#include "../CommandSchemas.h"
#include "../IPC/DesktopCommandSchemas.h"
#include "../IPC/LegacySessionHandles.h"
#include "../ActionManager.h"
#include "../AuthoringPolicy.h"
#include "../ContainerBehaviorSemantics.h"
#include "../ItemTypeCatalog.h"
#include "../PlayablePropertyAuthoringV1.h"
#include "../FieldGroups.h"
#include "../ProjectManager.h"
#include "../UndoCommands.h"
#include "../Components/VSelection.h"
#include "ActionSelectors.h"

#include <QJsonArray>
#include <QSet>
#include <algorithm>

namespace harken::studio {

ProjectItem* findItemByPathInProject(ProjectData* project, const QString& path);
ProjectItem* findItemByLegacyHandle(ProjectData* project, uint32_t handle);
uint32_t itemShortID(const ProjectItem* item);
ProjectItem* resolveItemByPathOrHandle(ProjectData* project,
                                       const QString& path,
                                       uint32_t handle);
QString buildItemFullPath(ProjectData* project, ProjectItem* item);
QString itemTypeToString(ProjectItem::Type type);
ActionResult handlePlayableItemProperty(ProjectManager*, ProjectItem*, const QString&,
                                       const QJsonObject&, const QObject*);

void registerContainerActions(ActionManager& mgr,
                              ProjectManager* projectManager)
{

    {
        ActionDef def;
        def.id = "add_child_to_container";
        def.displayName = "Add Child to Container";
        def.category = "container";
        def.paramSchema = commandInputSchema(def.id);
        def.undoable = false;
        def.handler = [projectManager](const QJsonObject& args) -> ActionResult {
            if (!projectManager || !projectManager->isProjectOpen())
                return {false, {}, "NO_PROJECT_OPEN", "No project is currently open"};

            QString containerPath = args["container_path"].toString();
            if (!containerPath.isEmpty()) {
                const auto sel = resolveProjectSelector(projectManager->currentProject(), containerPath);
                if (!sel.ok) return {false, {{"candidates", sel.candidates}}, sel.errorCode, sel.errorMessage};
                containerPath = sel.item->guid().toString(QUuid::WithoutBraces);
            }
            uint32_t containerID = static_cast<uint32_t>(args["container_id"].toInteger(0));
            QString childPath = args["child_path"].toString();
            if (!childPath.isEmpty()) {
                const auto sel = resolveProjectSelector(projectManager->currentProject(), childPath);
                if (!sel.ok) return {false, {{"candidates", sel.candidates}}, sel.errorCode, sel.errorMessage};
                childPath = sel.item->guid().toString(QUuid::WithoutBraces);
            }
            uint32_t childID = static_cast<uint32_t>(args["child_id"].toInteger(0));

            if ((containerPath.isEmpty() && containerID == 0) ||
                (childPath.isEmpty() && childID == 0))
                return {false, {}, "INVALID_ARGS",
                        "container_path/container_id and child_path/child_id are required"};

            ProjectData* project = projectManager->currentProject();
            if (!project) return {false, {}, "NO_PROJECT_OPEN", "Project closed during command"};
            if (!containerPath.isEmpty() && containerID != 0) {
                ProjectItem* byPath = findItemByPathInProject(project, containerPath);
                ProjectItem* byID = findItemByLegacyHandle(project, containerID);
                if (byPath && byID && byPath != byID)
                    return {false, {}, "INVALID_ARGS",
                            "container_path and container_id refer to different items"};
            }
            if (!childPath.isEmpty() && childID != 0) {
                ProjectItem* byPath = findItemByPathInProject(project, childPath);
                ProjectItem* byID = findItemByLegacyHandle(project, childID);
                if (byPath && byID && byPath != byID)
                    return {false, {}, "INVALID_ARGS",
                            "child_path and child_id refer to different items"};
            }

            ProjectItem* container = resolveItemByPathOrHandle(project, containerPath, containerID);
            ProjectItem* child = resolveItemByPathOrHandle(project, childPath, childID);

            if (!container)
                return {false, {},
                        "CONTAINER_NOT_FOUND",
                        containerID != 0
                            ? QString("Container with object_id '%1' not found").arg(containerID)
                            : QString("Container '%1' not found").arg(containerPath)};
            if (!child)
                return {false, {},
                        "CHILD_NOT_FOUND",
                        childID != 0
                            ? QString("Child with object_id '%1' not found").arg(childID)
                            : QString("Child '%1' not found").arg(childPath)};
            if (container->type == ProjectItem::Type::Bus)
                return {false, {}, "USE_BUS_API",
                        "Use bus commands (move_bus / create_bus) for bus topology, not container commands"};
            if (!ItemTypeCatalog::canBeChildOf(child->type, container->type))
                return {false, {}, "NOT_A_CONTAINER",
                        QString("'%1' cannot contain '%2'")
                            .arg(buildItemFullPath(project, container),
                                 buildItemFullPath(project, child))};

            if (!projectManager->moveItem(child, container))
                return {false, {}, "MOVE_ITEM_FAILED",
                        QString("Failed to move '%1' under container '%2'")
                            .arg(buildItemFullPath(project, child),
                                 buildItemFullPath(project, container))};

            ActionResult r;
            r.success = true;
            r.data = QJsonObject{
                {"success", true},
                {"container_id", static_cast<qint64>(itemShortID(container))},
                {"container_authoring_handle", static_cast<qint64>(LegacySessionHandles::handleFor(project, container))},
                {"child_id", static_cast<qint64>(itemShortID(child))},
                {"child_authoring_handle", static_cast<qint64>(LegacySessionHandles::handleFor(project, child))},
                {"container_path", buildItemFullPath(project, container)},
                {"child_path", buildItemFullPath(project, child)}
            };
            return r;
        };
        mgr.registerAction(def);
    }

    {
        ActionDef def;
        def.id = "remove_child_from_container";
        def.displayName = "Remove Child from Container";
        def.category = "container";
        def.paramSchema = commandInputSchema(def.id);
        def.undoable = false;
        def.handler = [projectManager](const QJsonObject& args) -> ActionResult {
            if (!projectManager || !projectManager->isProjectOpen())
                return {false, {}, "NO_PROJECT_OPEN", "No project is currently open"};

            QString containerPath = args["container_path"].toString();
            if (!containerPath.isEmpty()) {
                const auto sel = resolveProjectSelector(projectManager->currentProject(), containerPath);
                if (!sel.ok) return {false, {{"candidates", sel.candidates}}, sel.errorCode, sel.errorMessage};
                containerPath = sel.item->guid().toString(QUuid::WithoutBraces);
            }
            uint32_t containerID = static_cast<uint32_t>(args["container_id"].toInteger(0));
            QString childPath = args["child_path"].toString();
            if (!childPath.isEmpty()) {
                const auto sel = resolveProjectSelector(projectManager->currentProject(), childPath);
                if (!sel.ok) return {false, {{"candidates", sel.candidates}}, sel.errorCode, sel.errorMessage};
                childPath = sel.item->guid().toString(QUuid::WithoutBraces);
            }
            uint32_t childID = static_cast<uint32_t>(args["child_id"].toInteger(0));

            if ((containerPath.isEmpty() && containerID == 0) ||
                (childPath.isEmpty() && childID == 0))
                return {false, {}, "INVALID_ARGS",
                        "container_path/container_id and child_path/child_id are required"};

            ProjectData* project = projectManager->currentProject();
            if (!project) return {false, {}, "NO_PROJECT_OPEN", "Project closed during command"};
            if (!containerPath.isEmpty() && containerID != 0) {
                ProjectItem* byPath = findItemByPathInProject(project, containerPath);
                ProjectItem* byID = findItemByLegacyHandle(project, containerID);
                if (byPath && byID && byPath != byID)
                    return {false, {}, "INVALID_ARGS",
                            "container_path and container_id refer to different items"};
            }
            if (!childPath.isEmpty() && childID != 0) {
                ProjectItem* byPath = findItemByPathInProject(project, childPath);
                ProjectItem* byID = findItemByLegacyHandle(project, childID);
                if (byPath && byID && byPath != byID)
                    return {false, {}, "INVALID_ARGS",
                            "child_path and child_id refer to different items"};
            }

            ProjectItem* container = resolveItemByPathOrHandle(project, containerPath, containerID);
            ProjectItem* child = resolveItemByPathOrHandle(project, childPath, childID);

            if (!container)
                return {false, {},
                        "CONTAINER_NOT_FOUND",
                        containerID != 0
                            ? QString("Container with object_id '%1' not found").arg(containerID)
                            : QString("Container '%1' not found").arg(containerPath)};
            if (!child)
                return {false, {},
                        "CHILD_NOT_FOUND",
                        childID != 0
                            ? QString("Child with object_id '%1' not found").arg(childID)
                            : QString("Child '%1' not found").arg(childPath)};
            if (container->type == ProjectItem::Type::Bus)
                return {false, {}, "USE_BUS_API",
                        "Use bus commands (move_bus / create_bus) for bus topology, not container commands"};
            if (!ItemTypeCatalog::canBeChildOf(child->type, container->type))
                return {false, {}, "NOT_A_CONTAINER",
                        QString("'%1' cannot contain '%2'")
                            .arg(buildItemFullPath(project, container),
                                 buildItemFullPath(project, child))};

            auto& children = container->children();
            auto it = std::find_if(children.begin(), children.end(),
                [child](const std::shared_ptr<ProjectItem>& c) { return c.get() == child; });
            if (it == children.end())
                return {false, {}, "CHILD_NOT_IN_CONTAINER",
                        QString("'%1' is not a child of '%2'")
                            .arg(buildItemFullPath(project, child),
                                 buildItemFullPath(project, container))};

            ProjectItem* fallbackParent = container->parent();
            if (!fallbackParent)
                return {false, {}, "INVALID_CONTAINER_STATE",
                        QString("Container '%1' has no parent to receive detached child")
                            .arg(buildItemFullPath(project, container))};

            if (!projectManager->moveItem(child, fallbackParent))
                return {false, {}, "MOVE_ITEM_FAILED",
                        QString("Failed to detach '%1' from '%2'")
                            .arg(buildItemFullPath(project, child),
                                 buildItemFullPath(project, container))};

            ProjectManager::instance().requestResync(container);
            ProjectManager::instance().requestResync(fallbackParent);

            ActionResult r;
            r.success = true;
            r.data = QJsonObject{
                {"success", true},
                {"container_id", static_cast<qint64>(itemShortID(container))},
                {"container_authoring_handle", static_cast<qint64>(LegacySessionHandles::handleFor(project, container))},
                {"child_id", static_cast<qint64>(itemShortID(child))},
                {"child_authoring_handle", static_cast<qint64>(LegacySessionHandles::handleFor(project, child))},
                {"container_path", buildItemFullPath(project, container)},
                {"removed_child", buildItemFullPath(project, child)}
            };
            return r;
        };
        mgr.registerAction(def);
    }

    {
        ActionDef def;
        def.id = "reorder_container_children";
        def.displayName = "Reorder Container Children";
        def.category = "container";
        def.paramSchema = commandInputSchema(def.id);
        def.undoable = false;
        def.handler = [projectManager](const QJsonObject& args) -> ActionResult {
            if (!projectManager || !projectManager->isProjectOpen())
                return {false, {}, "NO_PROJECT_OPEN", "No project is currently open"};

            QString containerPath = args["container_path"].toString();
            if (!containerPath.isEmpty()) {
                const auto sel = resolveProjectSelector(projectManager->currentProject(), containerPath);
                if (!sel.ok) return {false, {{"candidates", sel.candidates}}, sel.errorCode, sel.errorMessage};
                containerPath = sel.item->guid().toString(QUuid::WithoutBraces);
            }
            uint32_t containerID = static_cast<uint32_t>(args["container_id"].toInteger(0));
            QJsonArray orderArray = args["child_order"].toArray();
            QJsonArray orderIDs = args["child_order_ids"].toArray();

            if ((containerPath.isEmpty() && containerID == 0) ||
                (orderArray.isEmpty() && orderIDs.isEmpty()))
                return {false, {}, "INVALID_ARGS",
                        "container_path/container_id and child_order/child_order_ids are required"};

            ProjectData* project = projectManager->currentProject();
            if (!project) return {false, {}, "NO_PROJECT_OPEN", "Project closed during command"};
            if (!containerPath.isEmpty() && containerID != 0) {
                ProjectItem* byPath = findItemByPathInProject(project, containerPath);
                ProjectItem* byID = findItemByLegacyHandle(project, containerID);
                if (byPath && byID && byPath != byID)
                    return {false, {}, "INVALID_ARGS",
                            "container_path and container_id refer to different items"};
            }

            ProjectItem* container = resolveItemByPathOrHandle(project, containerPath, containerID);
            if (!container)
                return {false, {},
                        "CONTAINER_NOT_FOUND",
                        containerID != 0
                            ? QString("Container with object_id '%1' not found").arg(containerID)
                            : QString("Container '%1' not found").arg(containerPath)};

            const std::vector<std::shared_ptr<ProjectItem>> oldOrder = container->children();

            std::vector<std::shared_ptr<ProjectItem>> newOrder;
            if (!orderIDs.isEmpty()) {
                for (const auto& val : orderIDs) {
                    const uint32_t childHandle = static_cast<uint32_t>(val.toInteger(0));
                    if (std::count_if(container->children().begin(), container->children().end(),
                            [childHandle](const auto& child) { return itemShortID(child.get()) == childHandle; }) > 1)
                        return {false, {}, "AMBIGUOUS_SELECTOR", "Multiple children match this name hash; use GUIDs in child_order."};
                    auto cit = std::find_if(container->children().begin(), container->children().end(),
                        [childHandle](const std::shared_ptr<ProjectItem>& c) {
                            return itemShortID(c.get()) == childHandle;
                        });
                    if (cit != container->children().end()) {
                        newOrder.push_back(*cit);
                    } else {
                        return {false, {}, "CHILD_NOT_FOUND",
                                QString("Child with object_id '%1' not found in container")
                                    .arg(childHandle)};
                    }
                }
            } else {
                for (const auto& val : orderArray) {
                    const QString childRef = val.toString();
                    auto matches = project->findItemsBySelector(childRef);
                    std::erase_if(matches, [container](const auto* child) { return child->parent() != container; });
                    if (matches.size() > 1)
                        return {false, {}, "AMBIGUOUS_SELECTOR", "Multiple children match this name or path; use GUIDs in child_order."};
                    auto cit = std::find_if(container->children().begin(), container->children().end(),
                        [&matches](const std::shared_ptr<ProjectItem>& c) {
                            return matches.size() == 1 && c.get() == matches.front();
                        });
                    if (cit != container->children().end()) {
                        newOrder.push_back(*cit);
                    } else {
                        return {false, {}, "CHILD_NOT_FOUND",
                                QString("Child '%1' not found in container").arg(childRef)};
                    }
                }
            }

            for (auto& ch : container->children()) {
                auto fit = std::find(newOrder.begin(), newOrder.end(), ch);
                if (fit == newOrder.end())
                    newOrder.push_back(ch);
            }

            if (!projectManager->reorderItemChildrenInternal(container, newOrder))
                return {false, {}, "REORDER_FAILED",
                        QString("Failed to reorder children for '%1'").arg(containerPath)};

            UndoRedoManager::instance().push(
                new SequenceReorderCommand(container, oldOrder, newOrder));

            ActionResult r;
            r.success = true;
            r.data = QJsonObject{
                {"success", true},
                {"container_id", static_cast<qint64>(itemShortID(container))},
                {"container_authoring_handle", static_cast<qint64>(LegacySessionHandles::handleFor(project, container))},
                {"container_path", buildItemFullPath(project, container)},
                {"new_child_count", static_cast<int>(container->children().size())}
            };
            return r;
        };
        mgr.registerAction(def);
    }


    {
        ActionDef def;
        def.id = "set_container_property";
        def.displayName = "Set Container Property";
        def.category = "container";
        def.paramSchema = commandInputSchema(def.id);
        def.undoable = true;
        def.handler = [projectManager](const QJsonObject& args) -> ActionResult {
            if (!projectManager || !projectManager->isProjectOpen())
                return {false, {}, "NO_PROJECT_OPEN", "No project is currently open"};

            QString containerPath = args["container_path"].toString();
            if (!containerPath.isEmpty()) {
                const auto sel = resolveProjectSelector(projectManager->currentProject(), containerPath);
                if (!sel.ok) return {false, {{"candidates", sel.candidates}}, sel.errorCode, sel.errorMessage};
                containerPath = sel.item->guid().toString(QUuid::WithoutBraces);
            }
            uint32_t containerID = static_cast<uint32_t>(args["container_id"].toInteger(0));
            QString propertyName = args["property"].toString();

            if ((containerPath.isEmpty() && containerID == 0) || propertyName.isEmpty())
                return {false, {}, "INVALID_ARGS",
                        "container_path/container_id and property are required"};

            ProjectData* project = projectManager->currentProject();
            if (!project) return {false, {}, "NO_PROJECT_OPEN", "Project closed during command"};
            if (!containerPath.isEmpty() && containerID != 0) {
                ProjectItem* byPath = findItemByPathInProject(project, containerPath);
                ProjectItem* byID = findItemByLegacyHandle(project, containerID);
                if (byPath && byID && byPath != byID)
                    return {false, {}, "INVALID_ARGS",
                            "container_path and container_id refer to different items"};
            }

            ProjectItem* container = resolveItemByPathOrHandle(project, containerPath, containerID);
            if (!container)
                return {false, {},
                        "CONTAINER_NOT_FOUND",
                        containerID != 0
                            ? QString("Container with object_id '%1' not found").arg(containerID)
                            : QString("Container '%1' not found").arg(containerPath)};
            if (PlayablePropertyAuthoringV1::isFieldGroupDefinitionType(container->type)) {
                const auto* field = PlayablePropertyAuthoringV1::fieldByName(propertyName);
                if ((field && FieldGroupForProperty(
                        static_cast<harkenplayableproperties::PlayablePropertyIdV1>(field->id)))
                    || propertyName == QStringLiteral("outputBusId")
                    || propertyName == QStringLiteral("outputBus")
                    || propertyName == QStringLiteral("output_bus"))
                    return {false, {}, "FIELD_GROUP_COMMAND_REQUIRED",
                            "Use field group commands to edit Output, Send, or Spatial Rating"};
            }

            static const QSet<QString> properties = {
                QStringLiteral("volume"), QStringLiteral("pitch"),
                QStringLiteral("spatializationMix"),
                QStringLiteral("attenuationDistanceScaling"),
                QStringLiteral("is3DEnabled")};
            if (!properties.contains(propertyName))
                return {false, {}, "UNKNOWN_PROPERTY",
                        QString("Unknown container property '%1'").arg(propertyName)};

            auto result = handlePlayableItemProperty(projectManager, container, propertyName,
                args, ActionManager::instance().executeOriginator());
            if (!result.success) return result;
            result.data.insert(QStringLiteral("success"), true);
            result.data.insert(QStringLiteral("container_id"), static_cast<qint64>(itemShortID(container)));
            result.data.insert(QStringLiteral("container_authoring_handle"), static_cast<qint64>(LegacySessionHandles::handleFor(project, container)));
            result.data.insert(QStringLiteral("container_path"), buildItemFullPath(project, container));
            return result;
        };
        mgr.registerAction(def);
    }
}

}
