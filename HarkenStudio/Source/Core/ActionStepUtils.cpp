#include "ActionStepUtils.h"
#include "Components/VAction.h"
#include "ItemTypeCatalog.h"

#include <QStringList>

#include <algorithm>
#include <functional>

namespace harken::studio::EditorUtils {

namespace {

QString leafOf(const QString& name)
{
    const int lastSlash = name.lastIndexOf('/');
    return lastSlash >= 0 ? name.mid(lastSlash + 1) : name;
}

}

const std::vector<ActionStepCatalogEntry>& actionStepCatalog()
{
    using PT = ProjectItem::Type;
    using ET = VActionStep::Type;

    static const std::vector<ActionStepCatalogEntry> catalog = {
        {ET::Play, QStringLiteral("Play"),
         {PT::Sound, PT::Container, PT::Track, PT::Segment},
         true, false, false, false},
        {ET::Stop, QStringLiteral("Stop"),
         {PT::Sound, PT::Container, PT::Track, PT::Segment},
         true, true, false, false},
        {ET::SetVariable, QStringLiteral("Set Variable"),
         {PT::Variable}, false, false, true, false},
        {ET::PostAction, QStringLiteral("Post Action"),
         {PT::Action}, true, false, false, false},
        {ET::Reset, QStringLiteral("Reset"),
         {PT::Container}, false, false, false, true},
    };
    return catalog;
}

const ActionStepCatalogEntry* actionStepCatalogEntry(VActionStep::Type type)
{
    const auto& catalog = actionStepCatalog();
    const auto it = std::find_if(catalog.begin(), catalog.end(),
        [type](const ActionStepCatalogEntry& entry) { return entry.type == type; });
    return it == catalog.end() ? nullptr : &*it;
}

const std::vector<ProjectItem::Type>& actionStepTargetTypes(VActionStep::Type type)
{
    static const std::vector<ProjectItem::Type> empty;
    const ActionStepCatalogEntry* entry = actionStepCatalogEntry(type);
    return entry ? entry->targetTypes : empty;
}

std::vector<ProjectItem::Type> userFacingActionStepTargetTypes(VActionStep::Type type)
{
    std::vector<ProjectItem::Type> out;
    for (ProjectItem::Type target : actionStepTargetTypes(type)) {
        if (ItemTypeCatalog::isUserFacingType(target))
            out.push_back(target);
    }
    return out;
}

bool canActionStepReferenceObject(VActionStep::Type type,
                                  ProjectItem::Type targetType,
                                  const QUuid& targetGuid,
                                  const QUuid& currentActionGuid)
{
    const std::vector<ProjectItem::Type>& valid = actionStepTargetTypes(type);
    if (valid.empty())
        return false;
    if (type == VActionStep::Type::PostAction
        && !targetGuid.isNull()
        && targetGuid == currentActionGuid) {
        return false;
    }
    return std::find(valid.begin(), valid.end(), targetType) != valid.end();
}

bool defaultActionStepTypeForTarget(ProjectItem::Type targetType,
                                    VActionStep::Type& outType)
{
    using PT = ProjectItem::Type;
    using ET = VActionStep::Type;

    switch (targetType) {
        case PT::Action:
            outType = ET::PostAction;
            return true;
        case PT::Variable:
            outType = ET::SetVariable;
            return true;
        case PT::Sound:
        case PT::Container:
        case PT::Track:
        case PT::Segment:
            outType = ET::Play;
            return true;
        default:
            return false;
    }
}

bool isCanonicalActionQuantize(const ActionQuantizeDef& quantize)
{
    return quantize.referenceGuid.isNull()
        && quantize.timing == QuantizeTiming::Immediate
        && quantize.ifSilent == QuantizeIfSilent::Immediate;
}

ActionRuntimeReadiness actionStepRuntimeReadiness(const VActionStep& step)
{
    if (!actionStepCatalogEntry(step.type))
        return {ActionRuntimeReadinessState::UnknownType,
                QStringLiteral("Unknown action step type")};
    return {};
}

ActionTargetLookup makeProjectTargetLookup(const ProjectData& project)
{
    ActionTargetLookup lookup;
    std::function<void(const ProjectItem*)> visit = [&](const ProjectItem* item) {
        if (!item) return;
        lookup.add(*item);
        for (const auto& child : item->children())
            visit(child.get());
    };
    for (const auto* binding : project.allFileBindings())
        if (binding && binding->rootItem)
            visit(binding->rootItem.get());
    return lookup;
}

void ActionTargetLookup::add(const ProjectItem& item)
{
    const QUuid guid = item.guid();
    if (const auto* previous = findByGuid(guid))
        std::erase_if(byLeafName_[previous->name], [&](const auto& record) {
            return record.guid == guid;
        });
    const ActionTargetRecord record{guid, item.type, item.name()};
    byGuid_.insert(record.guid, record);
    byLeafName_[record.name].push_back(record);
    if (item.type == ProjectItem::Type::Action) {
        auto& steps = postActionSteps_[guid];
        steps.clear();
        if (const auto* action = item.comp<VAction>())
            for (const auto& step : action->steps)
                if (step.type == VActionStep::Type::PostAction)
                    steps.push_back(step);
    }
}

void ActionTargetLookup::renameObject(const QUuid& guid, const QString& name)
{
    auto action = byGuid_.find(guid);
    if (action == byGuid_.end() || action->name == name) return;
    const QString previousName = action->name;
    std::erase_if(byLeafName_[previousName], [&](const auto& target) {
        return target.guid == guid;
    });
    action->name = name;
    byLeafName_[name].push_back(action.value());
}

const ActionTargetRecord* ActionTargetLookup::findByGuid(const QUuid& guid) const
{
    if (guid.isNull()) return nullptr;
    const auto it = byGuid_.constFind(guid);
    return it == byGuid_.cend() ? nullptr : &it.value();
}

const std::vector<ActionTargetRecord>& ActionTargetLookup::findByLeafName(
    const QString& leafName) const
{
    static const std::vector<ActionTargetRecord> empty;
    const auto it = byLeafName_.constFind(leafName);
    return it == byLeafName_.cend() ? empty : it.value();
}

const std::vector<VActionStep>& ActionTargetLookup::postActionSteps(const QUuid& guid) const
{
    static const std::vector<VActionStep> empty;
    const auto it = postActionSteps_.constFind(guid);
    return it == postActionSteps_.cend() ? empty : it.value();
}

ActionStepTargetResolution resolveActionStepTarget(
    VActionStep::Type stepType,
    const QUuid& targetGuid,
    const ActionTargetLookup& lookup,
    const QUuid& currentActionGuid)
{
    ActionStepTargetResolution res;
    if (targetGuid.isNull()) {
        res.state = ActionTargetState::Empty;
        return res;
    }
    if (const ActionTargetRecord* item = lookup.findByGuid(targetGuid)) {
        if (canActionStepReferenceObject(stepType, item->type, item->guid, currentActionGuid)) {
            res.state = ActionTargetState::Resolved;
            res.guid = item->guid;
            res.displayName = item->name;
            return res;
        }
    }
    res.state = ActionTargetState::Dangling;
    return res;
}

ActionStepTargetResolution resolveActionStepTargetByName(
    VActionStep::Type stepType,
    const QString& targetName,
    const ActionTargetLookup& lookup,
    const QUuid& currentActionGuid)
{
    ActionStepTargetResolution res;
    res.displayName = targetName;
    if (targetName.isEmpty()) {
        res.state = ActionTargetState::Empty;
        return res;
    }
    std::vector<const ActionTargetRecord*> compatible;
    for (const ActionTargetRecord& candidate : lookup.findByLeafName(leafOf(targetName))) {
        if (canActionStepReferenceObject(stepType, candidate.type,
                                         candidate.guid, currentActionGuid)) {
            compatible.push_back(&candidate);
        }
    }
    if (compatible.size() == 1) {
        res.state = ActionTargetState::Resolved;
        res.guid = compatible.front()->guid;
        res.displayName = compatible.front()->name;
        return res;
    }
    res.state = ActionTargetState::Dangling;
    res.ambiguous = compatible.size() > 1;
    return res;
}

QString postActionCycleError(const QUuid& currentActionGuid,
                             const std::vector<VActionStep>& replacementSteps,
                             const ActionTargetLookup& lookup)
{
    QHash<QUuid, int> states;
    QStringList path;
    QString error;
    const auto visit = [&](const QUuid& guid, const auto& self) -> bool {
        if (states.value(guid) == 2) return true;
        const auto* action = lookup.findByGuid(guid);
        path.append(action ? action->name : guid.toString(QUuid::WithoutBraces));
        if (states.value(guid) == 1) {
            error = QStringLiteral("PostAction dependency cycle: %1")
                .arg(path.join(QStringLiteral(" -> ")));
            return false;
        }
        states.insert(guid, 1);
        const auto& steps = guid == currentActionGuid
            ? replacementSteps : lookup.postActionSteps(guid);
        for (const auto& step : steps) {
            if (step.type != VActionStep::Type::PostAction) continue;
            const auto target = resolveActionStepTarget(step.type, step.targetGuid, lookup);
            if (target.state == ActionTargetState::Resolved
                && !self(target.guid, self))
                return false;
        }
        states.insert(guid, 2);
        path.removeLast();
        return true;
    };
    visit(currentActionGuid, visit);
    return error;
}

void applyActionStepTypeChange(VActionStep& step,
                               VActionStep::Type newType,
                               const ActionTargetLookup& lookup,
                               const QUuid& currentActionGuid)
{
    const ActionStepTargetResolution current = resolveActionStepTarget(
        step.type, step.targetGuid, lookup, currentActionGuid);

    const ActionStepCatalogEntry* oldEntry = actionStepCatalogEntry(step.type);
    const ActionStepCatalogEntry* newEntry = actionStepCatalogEntry(newType);
    const bool oldQuantized = oldEntry && oldEntry->supportsQuantize;
    const bool newQuantized = newEntry && newEntry->supportsQuantize;

    step.type = newType;

    if (!newQuantized || !oldQuantized)
        step.quantize = {};

    if (newType != VActionStep::Type::Stop)
        step.fadeTime = 0.0f;
    if (newType != VActionStep::Type::SetVariable)
        step.value = 0.0f;
    if (newType != VActionStep::Type::Reset)
        step.resetScope = ResetScope::Emitter;

    if (current.state != ActionTargetState::Resolved)
        return;

    const ActionTargetRecord* target = lookup.findByGuid(current.guid);
    if (target && canActionStepReferenceObject(newType, target->type,
                                               target->guid, currentActionGuid)) {
        step.targetGuid = target->guid;
        return;
    }

    step.targetGuid = QUuid();
}

}
