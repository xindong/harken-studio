
#include "../CommandSchemas.h"
#include "../IPC/DesktopCommandSchemas.h"
#include "../ActionManager.h"
#include "../ObjectCommand.h"
#include "../AuthoringPolicy.h"
#include "../ContainerBehaviorSemantics.h"
#include "../ItemTypeCatalog.h"
#include "../PlayablePropertyAuthoringV1.h"
#include "../FieldGroups.h"
#include "../ProjectManager.h"
#include "../UndoCommands.h"
#include "../Components/VSelection.h"
#include "../CommandErrors.h"

#include <QJsonArray>
#include <QSet>
#include <algorithm>

namespace harken::studio {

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
                return {false, {}, CommandError::kNoProjectOpen, "No project is currently open"};

            ProjectData* project = projectManager->currentProject();
            if (!project) return {false, {}, CommandError::kNoProjectOpen, "Project closed during command"};
            const auto containerResolved = resolveObject(project, args.value(QStringLiteral("id")).toString());
            const auto childResolved = resolveObject(project, args.value(QStringLiteral("child_id")).toString());
            if (!containerResolved.item)
                return {false, {}, containerResolved.code, containerResolved.message};
            if (!childResolved.item)
                return {false, {}, childResolved.code, childResolved.message};
            ProjectItem* container = containerResolved.item;
            ProjectItem* child = childResolved.item;
            if (container->type == ProjectItem::Type::Bus)
                return {false, {}, CommandError::kUseBusApi,
                        "Use bus commands (move_bus / create_bus) for bus topology, not container commands"};
            if (!ItemTypeCatalog::canBeChildOf(child->type, container->type))
                return {false, {}, CommandError::kNotAContainer,
                        QString("'%1' cannot contain '%2'")
                            .arg(project->registry().path(container->guid()),
                                 project->registry().path(child->guid()))};

            if (!projectManager->moveItem(child, container))
                return {false, {}, CommandError::kMoveItemFailed,
                        QString("Failed to move '%1' under container '%2'")
                            .arg(project->registry().path(child->guid()),
                                 project->registry().path(container->guid()))};

            ActionResult r;
            r.success = true;
            QJsonObject data = objectIdentity(project, container);
            data.insert(QStringLiteral("success"), true);
            data.insert(QStringLiteral("child"), objectIdentity(project, child));
            r.data = data;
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
                return {false, {}, CommandError::kNoProjectOpen, "No project is currently open"};

            ProjectData* project = projectManager->currentProject();
            if (!project) return {false, {}, CommandError::kNoProjectOpen, "Project closed during command"};
            const auto containerResolved = resolveObject(project, args.value(QStringLiteral("id")).toString());
            const auto childResolved = resolveObject(project, args.value(QStringLiteral("child_id")).toString());
            if (!containerResolved.item)
                return {false, {}, containerResolved.code, containerResolved.message};
            if (!childResolved.item)
                return {false, {}, childResolved.code, childResolved.message};
            ProjectItem* container = containerResolved.item;
            ProjectItem* child = childResolved.item;
            if (container->type == ProjectItem::Type::Bus)
                return {false, {}, CommandError::kUseBusApi,
                        "Use bus commands (move_bus / create_bus) for bus topology, not container commands"};
            if (!ItemTypeCatalog::canBeChildOf(child->type, container->type))
                return {false, {}, CommandError::kNotAContainer,
                        QString("'%1' cannot contain '%2'")
                            .arg(project->registry().path(container->guid()),
                                 project->registry().path(child->guid()))};

            auto& children = container->children();
            auto it = std::find_if(children.begin(), children.end(),
                [child](const std::shared_ptr<ProjectItem>& c) { return c.get() == child; });
            if (it == children.end())
                return {false, {}, CommandError::kChildNotInContainer,
                        QString("'%1' is not a child of '%2'")
                            .arg(project->registry().path(child->guid()),
                                 project->registry().path(container->guid()))};

            ProjectItem* fallbackParent = container->parent();
            if (!fallbackParent)
                return {false, {}, CommandError::kInvalidContainerState,
                        QString("Container '%1' has no parent to receive detached child")
                            .arg(project->registry().path(container->guid()))};

            if (!projectManager->moveItem(child, fallbackParent))
                return {false, {}, CommandError::kMoveItemFailed,
                        QString("Failed to detach '%1' from '%2'")
                            .arg(project->registry().path(child->guid()),
                                 project->registry().path(container->guid()))};

            ProjectManager::instance().requestResync(container);
            ProjectManager::instance().requestResync(fallbackParent);

            ActionResult r;
            r.success = true;
            QJsonObject data = objectIdentity(project, container);
            data.insert(QStringLiteral("success"), true);
            data.insert(QStringLiteral("child"), objectIdentity(project, child));
            r.data = data;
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
                return {false, {}, CommandError::kNoProjectOpen, "No project is currently open"};

            ProjectData* project = projectManager->currentProject();
            if (!project) return {false, {}, CommandError::kNoProjectOpen, "Project closed during command"};
            const auto containerResolved = resolveObject(project, args.value(QStringLiteral("id")).toString());
            if (!containerResolved.item)
                return {false, {}, containerResolved.code, containerResolved.message};
            ProjectItem* container = containerResolved.item;
            const QJsonArray childIds = args.value(QStringLiteral("child_ids")).toArray();

            const std::vector<std::shared_ptr<ProjectItem>> oldOrder = container->children();
            std::vector<std::shared_ptr<ProjectItem>> newOrder;
            for (const auto& val : childIds) {
                const auto childResolved = resolveObject(project, val.toString());
                if (!childResolved.item || childResolved.item->parent() != container)
                    return {false, {}, childResolved.item ? CommandError::kChildNotInContainer : childResolved.code,
                            childResolved.item ? QStringLiteral("Child is not in the container") : childResolved.message};
                auto cit = std::find_if(container->children().begin(), container->children().end(),
                    [&](const std::shared_ptr<ProjectItem>& child) { return child.get() == childResolved.item; });
                newOrder.push_back(*cit);
            }

            for (auto& ch : container->children()) {
                auto fit = std::find(newOrder.begin(), newOrder.end(), ch);
                if (fit == newOrder.end())
                    newOrder.push_back(ch);
            }

            if (!projectManager->reorderItemChildrenInternal(container, newOrder))
                return {false, {}, CommandError::kReorderFailed,
                        QString("Failed to reorder children for '%1'").arg(container->name())};

            UndoRedoManager::instance().push(
                new SequenceReorderCommand(container, oldOrder, newOrder));

            ActionResult r;
            r.success = true;
            QJsonObject data = objectIdentity(project, container);
            data.insert(QStringLiteral("success"), true);
            data.insert(QStringLiteral("new_child_count"), static_cast<int>(container->children().size()));
            r.data = data;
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
                return {false, {}, CommandError::kNoProjectOpen, "No project is currently open"};

            QString propertyName = args["property"].toString();
            if (propertyName.isEmpty())
                return {false, {}, CommandError::kInvalidArguments, "property is required"};

            ProjectData* project = projectManager->currentProject();
            if (!project) return {false, {}, CommandError::kNoProjectOpen, "Project closed during command"};
            const auto containerResolved = resolveObject(project, args.value(QStringLiteral("id")).toString());
            if (!containerResolved.item)
                return {false, {}, containerResolved.code, containerResolved.message};
            ProjectItem* container = containerResolved.item;
            if (PlayablePropertyAuthoringV1::isFieldGroupDefinitionType(container->type)) {
                const auto* field = PlayablePropertyAuthoringV1::fieldByName(propertyName);
                if ((field && FieldGroupForProperty(
                        static_cast<harkenplayableproperties::PlayablePropertyIdV1>(field->id)))
                    || propertyName == QStringLiteral("outputBusId")
                    || propertyName == QStringLiteral("outputBus")
                    || propertyName == QStringLiteral("output_bus"))
                    return {false, {}, CommandError::kFieldGroupCommandRequired,
                            "Use field group commands to edit Output, Send, or Spatial Rating"};
            }

            static const QSet<QString> properties = {
                QStringLiteral("volume"), QStringLiteral("pitch"),
                QStringLiteral("spatializationMix"),
                QStringLiteral("attenuationDistanceScaling"),
                QStringLiteral("is3DEnabled")};
            if (!properties.contains(propertyName))
                return {false, {}, CommandError::kUnknownProperty,
                        QString("Unknown container property '%1'").arg(propertyName)};

            auto result = handlePlayableItemProperty(projectManager, container, propertyName,
                args, ActionManager::instance().executeOriginator());
            if (!result.success) return result;
            result.data.insert(QStringLiteral("success"), true);
            const auto identity = objectIdentity(project, container);
            for (auto it = identity.constBegin(); it != identity.constEnd(); ++it)
                result.data.insert(it.key(), it.value());
            return result;
        };
        mgr.registerAction(def);
    }
}

}
