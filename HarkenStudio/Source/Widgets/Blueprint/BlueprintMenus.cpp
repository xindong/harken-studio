#include "BlueprintMenus.h"

#include "SignalPathEditing.h"
#include "Core/ItemTypeCatalog.h"
#include "Core/ProjectManager.h"
#include "Widgets/LogPanel/LogPanel.h"
#include "Widgets/Shared/ProjectItemMenuController.h"

#include <QAction>
#include <QMenu>

namespace harken::studio::Blueprint {

void populateObjectMenu(QMenu& menu, ProjectItem& object, const ItemCallback& created,
                        const std::function<void()>& rename)
{
    ProjectItemMenuController::Callbacks callbacks;
    callbacks.selectResult = created;
    auto* controller = new ProjectItemMenuController(std::move(callbacks), &menu);
    controller->buildNewChildMenu(&menu);
    controller->updateActionVisibility(&object, {});
    if (controller->newChildMenu()->menuAction()->isVisible()) menu.addSeparator();

    QObject::connect(menu.addAction(QObject::tr("Rename")), &QAction::triggered, &menu, rename);
    menu.addSeparator();

    auto* remove = menu.addAction(QObject::tr("Delete"));
    remove->setEnabled(&object != ProjectManager::instance().getMasterBusItem());
    QObject::connect(remove, &QAction::triggered, &menu, [guid = object.guid()] {
        auto& manager = ProjectManager::instance();
        if (auto* item = manager.findItemByGuid(guid)) manager.deleteItem(item);
    });
}

void populateCreationMenu(QMenu& menu, const ItemCallback& created)
{
    if (!ProjectManager::instance().isProjectOpen()) return;
    ProjectItemMenuController::Callbacks callbacks;
    callbacks.creationParent = [](ProjectItemType type) -> ProjectItem* {
        return type == ProjectItemType::Bus ? ProjectManager::instance().getMasterBusItem() : nullptr;
    };
    callbacks.selectResult = created;
    auto* controller = new ProjectItemMenuController(std::move(callbacks), &menu);
    auto types = ItemTypeCatalog::userFacingChildTypesOf(ProjectItemType::Layer);
    const auto busTypes = ItemTypeCatalog::userFacingChildTypesOf(ProjectItemType::Bus);
    types.insert(types.end(), busTypes.begin(), busTypes.end());
    controller->buildCreationMenu(menu.addMenu(QObject::tr("Create")), types);
}

void populateLineMenu(QMenu& menu, const SignalPathGraph& graph, const std::vector<size_t>& edges,
                      const std::function<void()>& deleted)
{
    auto plan = prepareSignalPathDisconnect(graph, edges);
    auto* action = menu.addAction(QObject::tr("Delete"));
    action->setEnabled(plan.ok());
    action->setToolTip(edges.empty() ? QObject::tr("Master Output connections cannot be deleted")
        : plan.ok() ? plan.description : plan.error);
    QObject::connect(action, &QAction::triggered, &menu, [plan = std::move(plan), deleted] {
        if (applySignalPathConnect(plan)) deleted();
        else LogPanel::logError(LogCategory::GUI,
            QObject::tr("The connections changed and could not be deleted"));
    });
}

}
