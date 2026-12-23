#include "TimelineParts.h"

#include "Core/ActionManager.h"
#include "Core/Components/VSelection.h"
#include "Core/Components/VTrack.h"
#include "Core/ItemTypeCatalog.h"
#include "Core/ItemTypeIcons.h"
#include "Core/PartConditions.h"
#include "Core/PartLayer.h"
#include "Core/ProjectManager.h"
#include "Core/StructureSettlement.h"
#include "Core/Timeline/TimelineEditing.h"
#include "Core/UndoCommands.h"

#include <QJsonArray>
#include <QJsonObject>
#include <QMenu>
#include <QObject>
#include <QSet>

#include <algorithm>
#include <utility>

namespace harken::studio::TimelineParts {
namespace {

bool edit(ProjectItem& item, const QString& property, const QJsonValue& value)
{
    return ActionManager::instance().execute(QStringLiteral("set_item_property"),
        {{QStringLiteral("id"), item.guid().toString(QUuid::WithoutBraces)},
         {QStringLiteral("property"), property}, {QStringLiteral("value"), value}},
        ActionSource::GUI).success;
}

bool setMode(ProjectItem& container, SelectionMode mode)
{
    return edit(container, QStringLiteral("mode"), static_cast<int>(mode))
        && (mode != SelectionMode::Match || edit(container, QStringLiteral("variableResponse"),
                                                 static_cast<int>(VariableResponse::Live)));
}

bool listParts(ProjectItem& container, const QList<ProjectItem*>& parts, SelectionMode mode)
{
    SelectionData selections = container.comp<VSelection>()->selections;
    if (mode == SelectionMode::Match) {
        DiscreteGridDef grid = selections.matchGrid();
        for (const ProjectItem* part : parts) grid.addRow(part->guid());
        if (!selections.setMatchGrid(grid)) return false;
    } else if (mode == SelectionMode::Blend) {
        MixingDef mixing = selections.mixing();
        MixingRowDef row;
        for (const ProjectItem* part : parts) row.children.push_back({part->guid(), {}, {}});
        mixing.rows.push_back(std::move(row));
        if (!selections.setMixing(mixing)) return false;
    } else {
        return true;
    }
    return edit(container, QStringLiteral("selections"), selections.toJson());
}

bool moveLastChildTo(ProjectItem& parent, qsizetype position)
{
    QJsonArray order;
    for (const auto& child : parent.children()) order.append(child->guid().toString(QUuid::WithoutBraces));
    if (position == order.size() - 1) return true;
    order.insert(position, order.takeAt(order.size() - 1));
    return ActionManager::instance().execute(QStringLiteral("reorder_container_children"),
        {{QStringLiteral("id"), parent.guid().toString(QUuid::WithoutBraces)},
         {QStringLiteral("child_ids"), order}}, ActionSource::GUI).success;
}

template <typename Edit>
ProjectItem* asOneStep(const QString& text, const Edit& edit)
{
    auto& undo = UndoRedoManager::instance();
    undo.beginMacro(text);
    ProjectItem* created = nullptr;
    const bool done = edit(&created);
    undo.endMacro();
    if (done) return created;
    undo.undo();
    return nullptr;
}

bool needsNewTrack(const ProjectItem& item, const ProjectItem& destination)
{
    return destination.type == ProjectItem::Type::Segment
        && !ItemTypeCatalog::canBeChildOf(item.type, destination.type)
        && ItemTypeCatalog::canBeChildOf(item.type, ProjectItem::Type::Track);
}

bool contains(const ProjectItem& ancestor, const ProjectItem& item)
{
    for (const ProjectItem* current = &item; current; current = current->parent())
        if (current == &ancestor) return true;
    return false;
}

void appendPreview(const ProjectItem& item, const QString& name, const PartArrival& arrival, const QString& number,
                   int depth, std::vector<TimelineArrivingPart>* parts)
{
    const bool wrapped = std::find(arrival.wrapped.begin(), arrival.wrapped.end(), &item) != arrival.wrapped.end();
    if (wrapped) {
        parts->push_back({number, name, QObject::tr("new Track around %1").arg(item.name()),
                          iconForItemType(ProjectItem::Type::Track), depth, true});
        return;
    }
    parts->push_back({number, name, PartConditions::summaryOf(item), iconForItem(item), depth});
    if (item.type != ProjectItem::Type::Container) return;
    int ordinal = 0;
    for (const auto& child : item.children())
        appendPreview(*child, child->name(), arrival, QStringLiteral("%1.%2").arg(number).arg(++ordinal), depth + 1, parts);
}

}

ProjectItem* laneItemOf(ProjectItem& item)
{
    return PartLayer::isPart(item) ? &item : item.parent();
}

void addModeMenu(QMenu& menu, const QString& title, const QString& name, bool enabled,
                 const std::function<void(SelectionMode)>& choose)
{
    QMenu* modes = menu.addMenu(title);
    modes->setObjectName(name);
    modes->setEnabled(enabled);
    for (const auto& [label, mode] : {std::pair{QObject::tr("Random"), SelectionMode::Random},
                                      std::pair{QObject::tr("Sequence"), SelectionMode::Sequence},
                                      std::pair{QObject::tr("Match"), SelectionMode::Match},
                                      std::pair{QObject::tr("Blend"), SelectionMode::Blend}})
        modes->addAction(label, modes, [choose, mode = mode] { choose(mode); });
}

ProjectItem* createContainer(ProjectItem& parent, SelectionMode mode)
{
    return asOneStep(QObject::tr("New Container"), [&](ProjectItem** created) {
        *created = ProjectManager::instance().createItem(
            &parent, QStringLiteral("New_Container"), ProjectItem::Type::Container);
        return *created && setMode(**created, mode);
    });
}

ProjectItem* createParent(const QList<ProjectItem*>& parts, SelectionMode mode)
{
    ProjectItem* parent = parts.front()->parent();
    const auto first = std::find_if(parent->children().begin(), parent->children().end(),
        [&parts](const auto& child) { return parts.contains(child.get()); }) - parent->children().begin();
    return asOneStep(QObject::tr("New Parent"), [&](ProjectItem** created) {
        *created = ProjectManager::instance().createParentContainer(
            parts, ProjectItem::Type::Container, QStringLiteral("New_Container"));
        return *created && setMode(**created, mode) && listParts(**created, parts, mode)
            && moveLastChildTo(*parent, first);
    });
}

QList<ProjectItem*> withoutNested(const QList<ProjectItem*>& items)
{
    QList<ProjectItem*> outermost;
    for (ProjectItem* item : items)
        if (std::none_of(items.begin(), items.end(),
                [item](const ProjectItem* other) { return other != item && contains(*other, *item); }))
            outermost.append(item);
    return outermost;
}

bool canAdd(const QList<ProjectItem*>& items, const ProjectItem& destination, QString* error)
{
    auto& manager = ProjectManager::instance();
    return !items.isEmpty() && std::all_of(items.begin(), items.end(), [&](const ProjectItem* item) {
        if (item->parent() == &destination) {
            *error = QObject::tr("%1 is already in %2.").arg(item->name(), destination.name());
            return false;
        }
        if (!needsNewTrack(*item, destination))
            return manager.validateMoveConstraints(item, &destination, error);
        if (contains(*item, destination)) {
            *error = QObject::tr("%1 contains this Segment.").arg(item->name());
            return false;
        }
        return true;
    });
}

bool add(const QList<ProjectItem*>& items, ProjectItem& destination)
{
    auto& manager = ProjectManager::instance();
    if (std::none_of(items.begin(), items.end(),
            [&](const ProjectItem* item) { return needsNewTrack(*item, destination); }))
        return manager.moveItems(items, &destination);
    return asOneStep(QObject::tr("Move items"), [&](ProjectItem** created) {
        for (ProjectItem* item : items) {
            ProjectItem* parent = &destination;
            if (needsNewTrack(*item, destination)) {
                parent = manager.createItem(&destination, item->name(), ProjectItem::Type::Track);
                if (!parent) return false;
            }
            if (!manager.moveItem(item, parent)) return false;
        }
        *created = items.front();
        return true;
    }) != nullptr;
}

bool place(ProjectItem& item, ProjectItem& track, int64_t start)
{
    auto& manager = ProjectManager::instance();
    return asOneStep(QObject::tr("Place %1").arg(item.name()), [&](ProjectItem** created) {
        const TimelineBounds& timeline = *TimelineEditing::boundsOf(TimelineEditing::timelineOwner(&track));
        const int64_t origin = timeline.originShift;
        if (!manager.moveItem(&item, &track)) return false;
        const int64_t position = start - (timeline.originShift - origin);
        const auto& clips = track.comp<VTrack>()->clips.items;
        const auto clip = std::find_if(clips.begin(), clips.end(),
            [&item](const Clip& entry) { return entry.targetGuid == item.guid(); });
        if (clip == clips.end()) return false;
        auto result = TimelineEditing::resizeClip(&manager, &track, clip->clipGuid, position,
                                                  TimelineEditing::initialClipLength(track, item, position));
        if (!result.success) return false;
        if (result.undoFn)
            UndoRedoManager::instance().push(new RuntimeActionCommand(
                result.undoText, std::move(result.undoFn), std::move(result.redoFn),
                result.mergeId, nullptr, std::move(result.canReplay), std::move(result.authoringWriteSet)));
        *created = &item;
        return true;
    }) != nullptr;
}

std::vector<TimelineArrivingPart> preview(const QList<ProjectItem*>& items, const ProjectItem& destination,
                                          const QString& destinationNumber, int depth)
{
    std::vector<TimelineArrivingPart> parts;
    int ordinal = static_cast<int>(destination.children().size());
    const QString prefix = destinationNumber.isEmpty() ? QString() : destinationNumber + QLatin1Char('.');
    QSet<QString> taken;
    for (const ProjectItem* item : items) {
        const PartArrival arrival = PartArrival::plan(*item, &destination);
        const QString name = std::find(arrival.wrapped.begin(), arrival.wrapped.end(), item) != arrival.wrapped.end()
            ? ProjectManager::instance().suggestUniqueName(ProjectItem::Type::Track, item->name(), item, taken, &destination)
            : item->name();
        taken.insert(name);
        appendPreview(*item, name, arrival, prefix + QString::number(++ordinal), depth, &parts);
    }
    return parts;
}

}
