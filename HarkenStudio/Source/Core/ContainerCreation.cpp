#include "ContainerCreation.h"

#include "ActionManager.h"
#include "Components/VSelection.h"
#include "PartLayer.h"
#include "ProjectManager.h"
#include "UndoCommands.h"

#include <QJsonObject>
#include <QObject>

#include <utility>

namespace harken::studio::ContainerCreation {
namespace {

bool edit(const ProjectItem& item, const QString& property, const QJsonValue& value)
{
    return ActionManager::instance().execute(QStringLiteral("set_item_property"),
        {{QStringLiteral("id"), item.guid().toString(QUuid::WithoutBraces)},
         {QStringLiteral("property"), property}, {QStringLiteral("value"), value}},
        ActionSource::GUI).success;
}

bool listChildren(const ProjectItem& container, SelectionMode mode)
{
    SelectionData selections = container.comp<VSelection>()->selections;
    if (mode == SelectionMode::Match) {
        DiscreteGridDef grid = selections.matchGrid();
        for (const auto& child : container.children()) grid.addRow(child->guid());
        if (!selections.setMatchGrid(grid)) return false;
    } else if (mode == SelectionMode::Blend) {
        MixingDef mixing = selections.mixing();
        MixingRowDef row;
        for (const auto& child : container.children()) row.children.push_back({child->guid(), {}, {}});
        mixing.rows.push_back(std::move(row));
        if (!selections.setMixing(mixing)) return false;
    } else {
        return true;
    }
    return edit(container, QStringLiteral("selections"), selections.toJson());
}

}

bool setMode(ProjectItem& container, SelectionMode mode)
{
    return edit(container, QStringLiteral("mode"), static_cast<int>(mode))
        && (mode != SelectionMode::Match || !PartLayer::isPart(container)
            || edit(container, QStringLiteral("variableResponse"), static_cast<int>(VariableResponse::Live)));
}

ProjectItem* createParent(const QList<ProjectItem*>& children, SelectionMode mode)
{
    AutoComplexUndo step(QObject::tr("New Parent"));
    step.open();
    ProjectItem* container = ProjectManager::instance().createParentContainer(
        children, ProjectItem::Type::Container, QStringLiteral("New_Container"));
    if (container && setMode(*container, mode) && listChildren(*container, mode)) return container;
    step.cancel();
    return nullptr;
}

}
