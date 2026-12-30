#include "Core/Components/VSelection.h"
#include "SignalPathEditing.h"
#include "../../Core/ObjectRegistry.h"

#include "Core/BusRouteGraph.h"
#include "Core/Components/VMixNode.h"
#include "Core/Components/VTrack.h"
#include "Core/ItemTypeCatalog.h"
#include "Core/PlatformContextService.h"
#include "Core/PhysicalFolderOperations.h"
#include "Core/ProjectManager.h"
#include "Core/FieldGroupDerivedView.h"
#include "Core/FieldGroupProjectAdapter.h"
#include "Core/UndoCommands.h"
#include <QScopeGuard>

#include <algorithm>
#include <map>
#include <set>
#include <tuple>

namespace harken::studio {
namespace {

const SignalPathPortPair* port(const SignalPathGraph& graph, SignalPathEndpoint endpoint)
{
    if (endpoint.occurrenceIndex >= graph.nodes.size()) return nullptr;
    const auto& pairs = graph.nodes[endpoint.occurrenceIndex].portPairs;
    return endpoint.portPairIndex < pairs.size() ? &pairs[endpoint.portPairIndex] : nullptr;
}

bool pathsStillCurrent(const ProjectData& project, const SignalPathGraph& graph,
                       const SignalPathPortPair& from, const SignalPathPortPair& to)
{
    std::set<size_t> indices(from.pathIndices.begin(), from.pathIndices.end());
    if (to.routing) indices.insert(to.pathIndices.begin(), to.pathIndices.end());
    std::vector<SignalPathIdentity> identities;
    for (const auto index : indices) {
        if (index >= graph.paths.size()) return false;
        identities.push_back(graph.paths[index].identity);
    }
    const auto current = buildSignalPathGraph(project, identities, graph.platform);
    if (!current.ok() || current.paths.size() != indices.size()) return false;
    size_t next = 0;
    for (const auto index : indices) {
        const auto& before = graph.paths[index];
        const auto& after = current.paths[next++];
        if (before.identity != after.identity || before.routing != after.routing
            || before.computation.size() != after.computation.size()) return false;
        for (size_t step = 0; step < before.computation.size(); ++step)
            if (graph.nodes[before.computation[step].occurrenceIndex].key
                != current.nodes[after.computation[step].occurrenceIndex].key) return false;
    }
    return true;
}

bool validBusRouting(const SignalPathConnectPlan& plan, bool redo)
{
    auto& manager = ProjectManager::instance();
    const auto* master = manager.getMasterBusItem();
    const auto* project = manager.currentProject();
    if (!master || !project) return false;
    QHash<QUuid, QUuid> parents;
    for (const auto& reset : plan.busOutputResets)
        parents.insert(reset.definition, redo ? master->guid() : reset.parent);
    for (const auto& move : plan.moves) {
        const auto* item = manager.findItemByGuid(move.object);
        if (item && item->type == ProjectItemType::Bus)
            parents.insert(move.object, redo ? move.afterParent : move.beforeParent);
    }
    return validateBusRouting(*project, redo ? plan.busSendsAfter : plan.busSendsBefore, parents).isEmpty();
}

bool stageBusSends(SignalPathConnectPlan& plan, const ProjectItem& bus,
                   const std::function<void(BusSendState&)>& edit)
{
    const auto existing = std::find_if(plan.busSendsAfter.begin(), plan.busSendsAfter.end(),
        [&](const auto& state) { return state.bus == bus.guid(); });
    if (existing != plan.busSendsAfter.end()) {
        edit(*existing);
        return true;
    }
    const auto before = captureBusSendState(bus);
    if (!before) return false;
    auto after = *before;
    edit(after);
    if (after == *before) return true;
    plan.busSendsBefore.push_back(*before);
    plan.busSendsAfter.push_back(std::move(after));
    return true;
}

bool stageBusOutput(SignalPathConnectPlan& plan, const ProjectItem& bus, const QUuid& output)
{
    return stageBusSends(plan, bus, [&](BusSendState& state) {
        state = withoutOutputConflicts(std::move(state), output);
    });
}

bool canInheritRouting(const ProjectItem& item)
{
    return item.type != ProjectItemType::Bus && item.parent();
}

bool busSendStatesMatch(const std::vector<BusSendState>& states)
{
    for (const auto& expected : states) {
        const auto* item = ProjectManager::instance().findItemByGuid(expected.bus);
        const auto current = item ? captureBusSendState(*item) : std::nullopt;
        if (!current || *current != expected) return false;
    }
    return true;
}

bool applyBusSendStates(const std::vector<BusSendState>& states)
{
    auto& manager = ProjectManager::instance();
    for (const auto& state : states) {
        auto* item = manager.findItemByGuid(state.bus);
        if (!item || !restoreBusSendState(*item, state)) return false;
        ProjectManager::syncPlayablePropertyToRuntime(item,
            static_cast<uint8_t>(harkenplayableproperties::PlayablePropertyIdV1::Sends));
        manager.notifyBusChanged(item->guid(), QStringLiteral("send"));
    }
    return true;
}

// Whether both hold the same rows in the same order. The numbers behind them may differ: undoing a later step
// closes gaps in the order and does not give back the ordinals that the step used up.
bool sameLists(const SelectionData& a, const SelectionData& b)
{
    const auto sameTable = [&](const SelectionTable& first, const SelectionTable& second) {
        return first.occurrenceRows() == second.occurrenceRows() && first.matchRows == second.matchRows
            && first.mixing(a.blendAxes).toJson() == second.mixing(b.blendAxes).toJson();
    };
    const auto sameMode = [&](const SelectionModeTables& first, const SelectionModeTables& second) {
        return sameTable(first.shared, second.shared)
            && std::equal(first.platforms.begin(), first.platforms.end(), second.platforms.begin(), second.platforms.end(),
                [&](const auto& left, const auto& right) {
                    return left.first == right.first && sameTable(left.second, right.second);
                });
    };
    return a.matchAxes == b.matchAxes && a.blendAxes == b.blendAxes
        && sameMode(a.random, b.random) && sameMode(a.sequence, b.sequence)
        && sameMode(a.match, b.match) && sameMode(a.blend, b.blend);
}

UndoWriteSet signalPathWriteSet(const SignalPathConnectPlan& plan)
{
    UndoWriteSet writes;
    for (const auto& snapshot : plan.before) writes.objects.insert(snapshot.definition);
    for (const auto& snapshot : plan.after) writes.objects.insert(snapshot.definition);
    for (const auto& state : plan.busSendsBefore) writes.objects.insert(state.bus);
    for (const auto& state : plan.busSendsAfter) writes.objects.insert(state.bus);
    for (const auto& move : plan.moves) writes.objects |= {move.object, move.beforeParent, move.afterParent};
    for (const auto& detach : plan.detachments) writes.objects |= {detach.object, detach.parent};
    for (const auto& reset : plan.busOutputResets) writes.objects |= {reset.definition, reset.parent};
    writes.objects.remove(QUuid{});
    return writes;
}

class SignalPathConnectCommand : public TransactionalUndoCommand
{
public:
    explicit SignalPathConnectCommand(SignalPathConnectPlan plan)
        : TransactionalUndoCommand(plan.description, nullptr, false), plan_(std::move(plan))
    {}

protected:
    bool apply(bool redo) override
    {
        auto& manager = ProjectManager::instance();
        auto* project = manager.currentProject();
        auto* from = manager.findItemByGuid(plan_.from);
        auto* to = manager.findItemByGuid(plan_.to);
        if (!project || project->projectId != plan_.projectId || !from || !to) return false;
        const auto& expected = redo ? plan_.before : plan_.after;
        const auto& replacement = redo ? plan_.after : plan_.before;
        for (const auto& snapshot : expected) {
            const auto* item = manager.findItemByGuid(snapshot.definition);
            if (!item || item->fieldGroups != snapshot.groups) return false;
        }
        std::vector<FieldGroupParentSnapshot> parents;
        for (const auto& snapshot : plan_.observedGroups) {
            const auto changed = std::find_if(expected.begin(), expected.end(),
                [&](const auto& entry) { return entry.definition == snapshot.definition; });
            const auto* item = manager.findItemByGuid(snapshot.definition);
            if (!item || item->fieldGroups != (changed == expected.end() ? snapshot.groups : changed->groups))
                return false;
        }
        for (const auto& snapshot : plan_.observedParents) {
            const auto changed = std::find_if(plan_.moves.begin(), plan_.moves.end(),
                [&](const auto& entry) { return entry.object == snapshot.definition; });
            const auto parent = !redo && changed != plan_.moves.end() ? changed->afterParent : snapshot.parent;
            const auto* item = manager.findItemByGuid(snapshot.definition);
            if (!item || (item->parent() ? item->parent()->guid() : QUuid{}) != parent) return false;
        }
        for (size_t index = 0; index < plan_.observedClips.size(); ++index) {
            const auto& snapshot = plan_.observedClips[index];
            const auto* owner = manager.findItemByGuid(snapshot.owner);
            const auto* timeline = owner ? owner->comp<VTrack>() : nullptr;
            if (!timeline || timeline->clips.items != (redo ? snapshot.clips.items : appliedClips_[index].items))
                return false;
        }
        for (size_t index = 0; index < plan_.observedSelections.size(); ++index) {
            const auto& snapshot = plan_.observedSelections[index];
            const auto* owner = manager.findItemByGuid(snapshot.owner);
            const auto* selection = owner ? owner->comp<VSelection>() : nullptr;
            if (!selection || selection->mode != snapshot.mode
                || !sameLists(selection->selections, redo ? snapshot.selections : appliedSelections_[index].first)
                || selection->behavior != (redo ? snapshot.behavior : appliedSelections_[index].second)) return false;
        }
        for (const auto& move : plan_.moves) {
            const auto* item = manager.findItemByGuid(move.object);
            const auto destinationGuid = redo ? move.afterParent : move.beforeParent;
            const auto* destination = manager.findItemByGuid(destinationGuid);
            if (!item || (!destinationGuid.isNull() && !destination)) return false;
            QString reason;
            if (destination && !manager.validateMoveConstraints(item, destination, &reason)) return false;
            if (PlayablePropertyAuthoringV1::isFieldGroupDefinitionType(item->type))
                parents.push_back({item->guid(), destinationGuid});
        }
        const auto& expectedSends = redo ? plan_.busSendsBefore : plan_.busSendsAfter;
        const auto& replacementSends = redo ? plan_.busSendsAfter : plan_.busSendsBefore;
        if (!busSendStatesMatch(expectedSends)) return false;
        if (!validateFieldGroupProject(*project, replacement, parents).ok()
            || !validBusRouting(plan_, redo)) return false;

        const auto setGroups = [&](const auto& snapshots) {
            for (const auto& snapshot : snapshots)
                manager.findItemByGuid(snapshot.definition)->fieldGroups = snapshot.groups;
        };
        std::vector<std::function<void()>> rollbackSteps;
        auto rollback = qScopeGuard([&] {
            for (auto it = rollbackSteps.rbegin(); it != rollbackSteps.rend(); ++it) (*it)();
            for (const auto& snapshot : replacement)
                project->registry().touch(snapshot.definition);
            refreshFieldGroupDerivedViews(*project);
        });
        if (moves_.empty()) {
            for (const auto& move : plan_.moves) {
                auto* item = manager.findItemByGuid(move.object);
                moves_.push_back(move.afterParent.isNull()
                    ? std::make_unique<MoveItemCommand>(item, QString::fromLatin1(ItemTypeCatalog::kLayersFolderName))
                    : std::make_unique<MoveItemCommand>(item, manager.findItemByGuid(move.afterParent)));
            }
        }
        if (!redo) {
            for (const auto& move : plan_.moves)
                if (move.rootGroups) manager.findItemByGuid(move.object)->fieldGroups = *move.rootGroups;
            rollbackSteps.push_back([&] { setGroups(expected); });
        }
        for (size_t step = 0; step < moves_.size(); ++step) {
            const auto index = redo ? step : moves_.size() - step - 1;
            const auto& move = plan_.moves[index];
            auto* item = manager.findItemByGuid(move.object);
            const auto parentBefore = item->parent();
            if (redo) moves_[index]->redo();
            else moves_[index]->undo();
            if (item->parent() != parentBefore) {
                rollbackSteps.push_back([&, index] {
                    if (redo) moves_[index]->undo();
                    else moves_[index]->redo();
                });
            }
            if ((item->parent() ? item->parent()->guid() : QUuid{}) != (redo ? move.afterParent : move.beforeParent))
                return false;
        }
        std::vector<FieldGroupDefinitionSnapshot> movedGroups;
        for (const auto& snapshot : replacement)
            movedGroups.push_back({snapshot.definition, manager.findItemByGuid(snapshot.definition)->fieldGroups});
        setGroups(replacement);
        rollbackSteps.push_back([&, movedGroups] { setGroups(movedGroups); });
        for (const auto& snapshot : replacement)
            project->registry().touch(snapshot.definition);
        if (!refreshFieldGroupDerivedViews(*project)) return false;
        std::vector<BusSendState> sendsBeforeApply;
        for (const auto& state : replacementSends) {
            const auto current = captureBusSendState(*manager.findItemByGuid(state.bus));
            if (!current) return false;
            sendsBeforeApply.push_back(*current);
        }
        rollbackSteps.push_back([&, sendsBeforeApply] { applyBusSendStates(sendsBeforeApply); });
        if (!applyBusSendStates(replacementSends)) return false;
        if (redo) {
            appliedClips_.clear();
            for (const auto& snapshot : plan_.observedClips)
                appliedClips_.push_back(manager.findItemByGuid(snapshot.owner)->comp<VTrack>()->clips);
            appliedSelections_.clear();
            for (const auto& snapshot : plan_.observedSelections) {
                const auto* owner = manager.findItemByGuid(snapshot.owner);
                appliedSelections_.emplace_back(owner->comp<VSelection>()->selections, owner->comp<VSelection>()->behavior);
            }
        }
        rollback.dismiss();
        for (const auto& snapshot : replacement) {
            auto* item = manager.findItemByGuid(snapshot.definition);
            manager.notifyItemPropertyChanged(item, QStringLiteral("fieldGroups"));
        }
        return true;
    }

public:
    UndoWriteSet writeSet() const override { return signalPathWriteSet(plan_); }

private:
    SignalPathConnectPlan plan_;
    std::vector<std::unique_ptr<MoveItemCommand>> moves_;
    std::vector<ClipLedger> appliedClips_;
    std::vector<std::pair<SelectionData, SelectionBehaviorDef>> appliedSelections_;
};

class SignalPathDisconnectCommand : public TransactionalUndoCommand
{
public:
    explicit SignalPathDisconnectCommand(SignalPathConnectPlan plan)
        : TransactionalUndoCommand(plan.description, nullptr, false), plan_(std::move(plan))
    {}

protected:
    bool apply(bool redo) override
    {
        auto& manager = ProjectManager::instance();
        auto* project = manager.currentProject();
        const auto* master = manager.getMasterBusItem();
        if (!project || project->projectId != plan_.projectId || !master) return false;
        if (redo) {
            for (const auto& locator : plan_.observedOccurrences) {
                const auto* owner = manager.findItemByGuid(locator.ownerGuid);
                if (!owner) return false;
                const auto current = locator.kind == PlayablePropertyTargetKindV1::TrackClip
                    ? PlayablePropertyAuthoringV1::trackClipLocator(*owner, locator.occurrenceGuid)
                    : PlayablePropertyAuthoringV1::containerChildLocator(
                        *owner, locator.stableOccurrenceOrdinal, plan_.occurrenceScope);
                if (!current || *current != locator) return false;
            }
        }
        const auto& expected = redo ? plan_.before : plan_.after;
        const auto& replacement = redo ? plan_.after : plan_.before;
        for (const auto& snapshot : plan_.observedGroups) {
            const auto changed = std::find_if(expected.begin(), expected.end(),
                [&](const auto& entry) { return entry.definition == snapshot.definition; });
            const auto& groups = changed == expected.end() ? snapshot.groups : changed->groups;
            const auto* item = manager.findItemByGuid(snapshot.definition);
            if (!item || item->fieldGroups != groups) return false;
        }
        for (const auto& snapshot : plan_.observedParents) {
            const auto detached = std::find_if(plan_.detachments.begin(), plan_.detachments.end(),
                [&](const auto& entry) { return entry.object == snapshot.definition; });
            const auto reset = std::find_if(plan_.busOutputResets.begin(), plan_.busOutputResets.end(),
                [&](const auto& entry) { return entry.definition == snapshot.definition; });
            const auto parent = !redo && detached != plan_.detachments.end() ? QUuid{}
                : !redo && reset != plan_.busOutputResets.end() ? master->guid() : snapshot.parent;
            const auto* item = manager.findItemByGuid(snapshot.definition);
            if (!item || (item->parent() ? item->parent()->guid() : QUuid{}) != parent) return false;
        }
        for (const auto& snapshot : expected) {
            const auto* item = manager.findItemByGuid(snapshot.definition);
            if (!item || item->fieldGroups != snapshot.groups) return false;
        }
        for (size_t index = 0; index < plan_.observedClips.size(); ++index) {
            const auto& snapshot = plan_.observedClips[index];
            const auto* owner = manager.findItemByGuid(snapshot.owner);
            const auto* timeline = owner ? owner->comp<VTrack>() : nullptr;
            if (!timeline || timeline->clips.items != (redo ? snapshot.clips.items : appliedClips_[index].items))
                return false;
        }
        for (size_t index = 0; index < plan_.observedSelections.size(); ++index) {
            const auto& snapshot = plan_.observedSelections[index];
            const auto* owner = manager.findItemByGuid(snapshot.owner);
            const auto* selection = owner ? owner->comp<VSelection>() : nullptr;
            if (!selection || selection->mode != snapshot.mode
                || !sameLists(selection->selections, redo ? snapshot.selections : appliedSelections_[index].first)
                || selection->behavior != (redo ? snapshot.behavior : appliedSelections_[index].second))
                return false;
        }
        std::vector<FieldGroupParentSnapshot> parents;
        for (const auto& detach : plan_.detachments) {
            const auto* item = manager.findItemByGuid(detach.object);
            const auto* parent = manager.findItemByGuid(detach.parent);
            if (!item || !parent || item->parent() != (redo ? parent : nullptr)) return false;
            parents.push_back({detach.object, redo ? QUuid{} : detach.parent});
        }
        for (const auto& reset : plan_.busOutputResets) {
            const auto* item = manager.findItemByGuid(reset.definition);
            const auto* parent = manager.findItemByGuid(reset.parent);
            if (!item || !parent || item->type != ProjectItemType::Bus
                || item->parent() != (redo ? parent : master)) return false;
        }
        const auto& expectedSends = redo ? plan_.busSendsBefore : plan_.busSendsAfter;
        const auto& replacementSends = redo ? plan_.busSendsAfter : plan_.busSendsBefore;
        if (!busSendStatesMatch(expectedSends)) return false;
        if (!validateFieldGroupProject(*project, replacement, parents).ok()
            || !validBusRouting(plan_, redo)) return false;

        const auto setGroups = [&](const auto& snapshots) {
            for (const auto& snapshot : snapshots)
                manager.findItemByGuid(snapshot.definition)->fieldGroups = snapshot.groups;
        };
        std::vector<std::function<void()>> rollbackSteps;
        auto rollback = qScopeGuard([&] {
            for (auto it = rollbackSteps.rbegin(); it != rollbackSteps.rend(); ++it) (*it)();
            for (const auto& snapshot : replacement)
                project->registry().touch(snapshot.definition);
            refreshFieldGroupDerivedViews(*project);
        });
        const auto changeSends = [&] {
            rollbackSteps.push_back([&] { applyBusSendStates(expectedSends); });
            return applyBusSendStates(replacementSends);
        };
        const auto changeMoves = [&](bool forward) {
            if (moves_.empty()) {
                for (const auto& detach : plan_.detachments)
                    moves_.push_back(std::make_unique<MoveItemCommand>(
                        manager.findItemByGuid(detach.object),
                        QString::fromLatin1(ItemTypeCatalog::kLayersFolderName)));
                for (const auto& reset : plan_.busOutputResets)
                    moves_.push_back(std::make_unique<MoveItemCommand>(
                        manager.findItemByGuid(reset.definition), manager.getMasterBusItem()));
            }
            for (size_t step = 0; step < moves_.size(); ++step) {
                const auto index = forward ? step : moves_.size() - step - 1;
                if (forward) moves_[index]->redo();
                else moves_[index]->undo();
                rollbackSteps.push_back([&, index, forward] {
                    if (forward) moves_[index]->undo();
                    else moves_[index]->redo();
                });
                const bool detach = index < plan_.detachments.size();
                const auto guid = detach ? plan_.detachments[index].object
                    : plan_.busOutputResets[index - plan_.detachments.size()].definition;
                const auto parent = forward ? (detach ? QUuid{} : master->guid())
                    : detach ? plan_.detachments[index].parent
                             : plan_.busOutputResets[index - plan_.detachments.size()].parent;
                const auto* item = manager.findItemByGuid(guid);
                if (!item || (item->parent() ? item->parent()->guid() : QUuid{}) != parent) return false;
            }
            return true;
        };
        if (redo) {
            if (!changeSends()) return false;
            setGroups(replacement);
            rollbackSteps.push_back([&] { setGroups(expected); });
            if (!changeMoves(true)) return false;
        } else {
            if (!changeMoves(false)) return false;
            setGroups(replacement);
            rollbackSteps.push_back([&] { setGroups(expected); });
        }
        setGroups(replacement);
        for (const auto& snapshot : replacement)
            project->registry().touch(snapshot.definition);
        if (!refreshFieldGroupDerivedViews(*project)) return false;
        if (!redo && !changeSends()) return false;
        if (redo) {
            appliedClips_.clear();
            for (const auto& snapshot : plan_.observedClips)
                appliedClips_.push_back(manager.findItemByGuid(snapshot.owner)->comp<VTrack>()->clips);
            appliedSelections_.clear();
            for (const auto& snapshot : plan_.observedSelections) {
                const auto* owner = manager.findItemByGuid(snapshot.owner);
                appliedSelections_.emplace_back(owner->comp<VSelection>()->selections, owner->comp<VSelection>()->behavior);
            }
        }
        rollback.dismiss();
        for (const auto& snapshot : replacement) {
            auto* item = manager.findItemByGuid(snapshot.definition);
            manager.notifyItemPropertyChanged(item, QStringLiteral("fieldGroups"));
        }
        return true;
    }

public:
    UndoWriteSet writeSet() const override { return signalPathWriteSet(plan_); }

private:
    SignalPathConnectPlan plan_;
    std::vector<std::unique_ptr<MoveItemCommand>> moves_;
    std::vector<ClipLedger> appliedClips_;
    std::vector<std::pair<SelectionData, SelectionBehaviorDef>> appliedSelections_;
};

}

namespace {

SignalPathConnectPlan prepareObjectConnections(const SignalPathGraph& graph,
    const std::vector<SignalPathEndpoint>& endpoints, SignalPathEndpoint target, bool addSend, bool nodeDrop)
{
    SignalPathConnectPlan plan;
    const auto fail = [&](const QString& error) { plan.error = error; return plan; };
    auto& manager = ProjectManager::instance();
    auto* project = manager.currentProject();
    const auto* master = manager.getMasterBusItem();
    const auto* targetPort = port(graph, target);
    if (!project || !master || !graph.ok() || endpoints.empty() || !targetPort)
        return fail(QObject::tr("The signal path is unavailable"));
    plan.projectId = project->projectId;
    plan.to = graph.nodes[target.occurrenceIndex].key.objectGuid;
    auto* to = manager.findItemByGuid(plan.to);
    if (!to) return fail(QObject::tr("Object no longer exists"));
    const auto supported = [](const ProjectItem* item) {
        return item->type == ProjectItemType::Bus
            || PlayablePropertyAuthoringV1::isFieldGroupDefinitionType(item->type);
    };
    if (!supported(to)) return fail(QObject::tr("This object cannot be connected"));
    if (addSend && to->type != ProjectItemType::Bus)
        return fail(QObject::tr("A Send must target a Bus"));
    const bool toBus = to->type == ProjectItemType::Bus;
    std::vector<ProjectItem*> sources;
    SignalPathPortPair affectedPaths = *targetPort;
    std::set<QUuid> selected;
    for (const auto endpoint : endpoints) {
        const auto* sourcePort = port(graph, endpoint);
        if (!sourcePort) return fail(QObject::tr("The selected interface is unavailable"));
        auto* source = manager.findItemByGuid(graph.nodes[endpoint.occurrenceIndex].key.objectGuid);
        if (!source) return fail(QObject::tr("Object no longer exists"));
        if (!supported(source)) return fail(QObject::tr("This object cannot be connected"));
        if (source == to) return fail(QObject::tr("Cannot connect an object to itself"));
        if (selected.insert(source->guid()).second) sources.push_back(source);
        affectedPaths.pathIndices.insert(affectedPaths.pathIndices.end(),
            sourcePort->pathIndices.begin(), sourcePort->pathIndices.end());
    }
    if (!pathsStillCurrent(*project, graph, affectedPaths, {}))
        return fail(QObject::tr("The signal path changed during the connection; try again"));
    if (nodeDrop) {
        std::erase_if(sources, [&](const auto* item) {
            for (auto* parent = item->parent(); parent; parent = parent->parent())
                if (selected.contains(parent->guid())) return true;
            return false;
        });
    }
    const auto view = buildFieldGroupProjectView(*project);
    if (!view.ok()) return fail(view.diagnostics.front().message);
    const FieldGroupResolver resolver(view.definitions, toFieldGroupGuid(master->guid()));
    std::set<QUuid> observed;
    const auto observe = [&](const ProjectItem* item) {
        for (; item; item = item->parent()) {
            if (!observed.insert(item->guid()).second) continue;
            plan.observedParents.push_back({item->guid(), item->parent() ? item->parent()->guid() : QUuid{}});
            if (PlayablePropertyAuthoringV1::isFieldGroupDefinitionType(item->type))
                plan.observedGroups.push_back({item->guid(), item->fieldGroups});
            if (const auto* timeline = item->comp<VTrack>())
                plan.observedClips.push_back({item->guid(), timeline->clips});
            if (const auto* selection = item->comp<VSelection>())
                plan.observedSelections.push_back({item->guid(), item->comp<VSelection>()->selections,
                    selection->mode, selection->behavior});
        }
    };
    observe(to);
    for (auto* from : sources) {
        if (plan.from.isNull()) plan.from = from->guid();
        observe(from);
        const bool fromBus = from->type == ProjectItemType::Bus;
        if (fromBus && !toBus) return fail(QObject::tr("A Bus must output to another Bus"));
        if (fromBus && addSend) {
            if (from->parent() == to)
                return fail(QObject::tr("Send rejected: output conflict"));
            bool duplicate = false;
            if (!stageBusSends(plan, *from, [&](BusSendState& state) {
                    for (const auto& scope : busRoutingScopes(*project))
                        for (const auto& row : state.sends)
                            duplicate |= row.forPlatform(scope).targetBusGuid == to->guid();
                    if (!duplicate) state.sends.push_back({QUuid::createUuid(), to->guid(), 0.0f, false, {}});
                })) return fail(QObject::tr("The Bus routing is unavailable"));
            if (duplicate) return fail(QObject::tr("Send already exists on this object"));
            plan.busSend = true;
            continue;
        }
        const bool root = nodeDrop && toBus && !fromBus;
        auto* destination = root ? nullptr : to;
        const bool move = !addSend && (!toBus || fromBus || root) && from->parent() != destination;
        DefinitionFieldGroups groups = from->fieldGroups;
        if (move) {
            if (from == master) return fail(QObject::tr("Master Bus cannot be reparented"));
            SignalPathReparent change{from->guid(), from->parent() ? from->parent()->guid() : QUuid{},
                destination ? destination->guid() : QUuid{}, {}};
            if (root) {
                const auto allowed = ProjectManager::allowedTopLevelTypesForBucket(
                    QString::fromLatin1(ItemTypeCatalog::kLayersFolderName));
                if (std::find(allowed.begin(), allowed.end(), from->type) == allowed.end())
                    return fail(QObject::tr("This object cannot be placed at the Layers root"));
                change.rootGroups = manager.captureRootFieldGroups(from, &plan.error);
                if (!change.rootGroups) return fail(plan.error);
                groups = *change.rootGroups;
            } else if (!manager.validateMoveConstraints(from, destination, &plan.error)) return plan;
            plan.moves.push_back(std::move(change));
            if (fromBus && !stageBusOutput(plan, *from, destination->guid()))
                return fail(QObject::tr("The Bus routing is unavailable"));
        }
        if (fromBus || !toBus) continue;
        const auto guid = toFieldGroupGuid(from->guid());
        const auto bus = toFieldGroupGuid(to->guid());
        if (addSend) {
            const auto resolved = resolver.Resolve(guid, {}, FieldGroupId::Send);
            if (!resolved.ok()) return fail(QObject::tr("The inherited Send configuration cannot be resolved"));
            auto sends = std::get<SendFieldGroup>(resolved.value->payload);
            if (std::any_of(sends.sends.begin(), sends.sends.end(), [&](const auto& send) {
                    return send.targetBusID == bus;
                }))
                return fail(QObject::tr("Send already exists on this object"));
            sends.sends.push_back({toFieldGroupGuid(QUuid::createUuid()), bus, 0.0f, {}});
            groups.send.shared = {FieldGroupMode::Local, std::move(sends)};
        }
        if (!addSend) {
            const auto resolved = resolver.Resolve(guid, {}, FieldGroupId::Output);
            if (!resolved.ok()) return fail(QObject::tr("The inherited Output configuration cannot be resolved"));
            auto output = std::get<OutputFieldGroup>(resolved.value->payload);
            if (output.outputBusRef != bus) {
                output.outputBusRef = bus;
                groups.output.shared = {FieldGroupMode::Local, output};
            }
        }
        if (groups != from->fieldGroups) {
            plan.before.push_back({from->guid(), from->fieldGroups});
            plan.after.push_back({from->guid(), std::move(groups)});
        }
    }
    std::vector<FieldGroupParentSnapshot> parents;
    for (const auto& move : plan.moves)
        if (manager.findItemByGuid(move.object)->type != ProjectItemType::Bus)
            parents.push_back({move.object, move.afterParent});
    const auto validation = validateFieldGroupProject(*project, plan.after, parents);
    if (!validation.ok()) return fail(validation.diagnostics.front().message);
    if (!validBusRouting(plan, true)) return fail(QObject::tr("Connection rejected: output conflict or Bus cycle"));
    if (plan.moves.empty() && plan.after.empty() && !plan.busSend)
        return fail(QObject::tr("Connection already exists"));
    plan.description = addSend ? QObject::tr("Add Send")
        : nodeDrop && toBus ? QObject::tr("Move Objects and Change Output")
        : !toBus ? QObject::tr("Change Parent") : QObject::tr("Change Output");
    return plan;
}

}

SignalPathConnectPlan prepareSignalPathConnect(const SignalPathGraph& graph,
    SignalPathEndpoint from, SignalPathEndpoint to, bool addSend)
{
    return prepareSignalPathConnect(graph, {from, to, SignalPathConnectGesture::Output,
        SignalPathConnectTarget::Input, addSend});
}

SignalPathConnectPlan prepareSignalPathConnect(const SignalPathGraph& graph,
    const SignalPathConnectRequest& request)
{
    const bool reverse = request.gesture == SignalPathConnectGesture::Input;
    if (request.targetPart != SignalPathConnectTarget::Body
        && request.targetPart != (reverse ? SignalPathConnectTarget::Output : SignalPathConnectTarget::Input)) {
        SignalPathConnectPlan plan;
        plan.error = QObject::tr("Connect an output pin to an input pin");
        return plan;
    }
    if (request.addSend && reverse && port(graph, request.source)
        && graph.nodes[request.source.occurrenceIndex].type != ProjectItemType::Bus) {
        SignalPathConnectPlan plan;
        plan.error = QObject::tr("Start a Send from the object's output pin");
        return plan;
    }
    auto plan = prepareObjectConnections(graph, {reverse ? request.target : request.source},
        reverse ? request.source : request.target,
        request.addSend && request.gesture != SignalPathConnectGesture::Node,
        request.gesture == SignalPathConnectGesture::Node);
    if (plan.ok() && request.addSend && reverse) plan.description = QObject::tr("Add Receive");
    return plan;
}

SignalPathConnectPlan prepareSignalPathConnect(const SignalPathGraph& graph,
    const std::vector<SignalPathEndpoint>& sources, SignalPathEndpoint bus, bool addSend)
{
    return prepareObjectConnections(graph, sources, bus, addSend, false);
}

SignalPathConnectPlan prepareSignalPathNodeDrop(const SignalPathGraph& graph,
    const std::vector<SignalPathEndpoint>& sources, SignalPathEndpoint target)
{
    return prepareObjectConnections(graph, sources, target, false, true);
}

bool signalPathEdgeDeletable(const SignalPathGraph& graph, size_t edgeIndex)
{
    if (edgeIndex >= graph.edges.size()) return false;
    const auto& edge = graph.edges[edgeIndex];
    const auto& manager = ProjectManager::instance();
    if (edge.kind != SignalPathEdgeKind::Output
        || graph.nodes[edge.to.occurrenceIndex].key.objectGuid != manager.masterBusGuid()) return true;
    const auto* definition = edge.routingSource
        ? manager.findItemByGuid(edge.routingSource->objectGuid) : nullptr;
    return definition && canInheritRouting(*definition);
}

SignalPathConnectPlan prepareSignalPathDisconnect(const SignalPathGraph& graph,
    const std::vector<size_t>& edgeIndices)
{
    SignalPathConnectPlan plan;
    plan.occurrenceScope = graph.platform
        ? PlatformScope{fromFieldGroupGuid(*graph.platform)} : std::nullopt;
    const auto fail = [&](const QString& error) { plan.error = error; return plan; };
    auto& manager = ProjectManager::instance();
    auto* project = manager.currentProject();
    const auto* master = manager.getMasterBusItem();
    if (!project || !master || !graph.ok())
        return fail(QObject::tr("The signal path is unavailable"));
    plan.projectId = project->projectId;
    if (edgeIndices.empty()) return fail(QObject::tr("Select a connection to delete"));
    const auto view = buildFieldGroupProjectView(*project);
    if (!view.ok()) return fail(view.diagnostics.front().message);
    const FieldGroupResolver resolver(view.definitions, toFieldGroupGuid(master->guid()));
    std::map<QUuid, std::set<std::tuple<QUuid, SendType, bool>>> removedSends;
    std::map<QUuid, OutputFieldGroup> resetOutputs;
    std::set<QUuid> playbackOwners;
    std::set<QUuid> detachments;
    std::set<QUuid> resetBuses;
    std::set<QUuid> observed;
    SignalPathPortPair affectedPaths;
    for (const auto index : std::set<size_t>(edgeIndices.begin(), edgeIndices.end())) {
        if (index >= graph.edges.size())
            return fail(QObject::tr("The selected connection is unavailable"));
        const auto& edge = graph.edges[index];
        if (!port(graph, edge.from) || !port(graph, edge.to))
            return fail(QObject::tr("The selected interface is unavailable"));
        const auto fromGuid = graph.nodes[edge.from.occurrenceIndex].key.objectGuid;
        const auto toGuid = graph.nodes[edge.to.occurrenceIndex].key.objectGuid;
        auto* from = manager.findItemByGuid(fromGuid);
        auto* to = manager.findItemByGuid(toGuid);
        if (!from || !to) return fail(QObject::tr("Object no longer exists"));
        if (plan.from.isNull()) {
            plan.from = fromGuid;
            plan.to = toGuid;
        }
        observed.insert(fromGuid);
        observed.insert(toGuid);
        affectedPaths.pathIndices.insert(affectedPaths.pathIndices.end(),
            edge.pathIndices.begin(), edge.pathIndices.end());
        if (edge.kind == SignalPathEdgeKind::Through) {
            if (from->parent() != to
                || ItemTypeCatalog::bucketOf(from->type) != ItemTypeCatalog::Bucket::Layers)
                return fail(QObject::tr("The parent connection has changed"));
            const auto allowed = manager.allowedTopLevelTypesForBucket(
                QString::fromLatin1(ItemTypeCatalog::kLayersFolderName));
            if (std::find(allowed.begin(), allowed.end(), from->type) == allowed.end())
                return fail(QObject::tr("This object cannot be moved to the root level"));
            detachments.insert(fromGuid);
            playbackOwners.insert(toGuid);
            continue;
        }
        if (to->type != ProjectItemType::Bus)
            return fail(QObject::tr("The routing connection is unavailable"));
        if (!signalPathEdgeDeletable(graph, index))
            return fail(QObject::tr("Output to Master cannot be deleted"));
        if (from->type == ProjectItemType::Bus) {
            if (edge.kind == SignalPathEdgeKind::Output) {
                if (from == master || from->parent() != to)
                    return fail(QObject::tr("The Bus output connection has changed"));
                if (!manager.validateMoveConstraints(from, master, &plan.error)) return plan;
                if (resetBuses.insert(fromGuid).second)
                    plan.busOutputResets.push_back({fromGuid, toGuid});
            } else {
                const auto sends = effectiveBusSends(*from, plan.occurrenceScope);
                if (!sends) return fail(QObject::tr("The Bus routing is unavailable"));
                const auto send = std::find_if(sends->begin(), sends->end(),
                    [&](const auto& entry) {
                        return entry.targetBusGuid == to->guid() && entry.type == edge.type
                            && entry.duckTarget == edge.duckTarget;
                    });
                if (send == sends->end() || !qFuzzyCompare(send->sendLevel, edge.sendLevel))
                    return fail(QObject::tr("The Send connection has changed"));
                if (!stageBusSends(plan, *from, [&](BusSendState& state) {
                        std::erase_if(edge.type == SendType::Sidechain ? state.sidechains : state.sends,
                            [&](const BusRoute& row) {
                                const auto route = row.forPlatform(plan.occurrenceScope);
                                return route.targetBusGuid == to->guid() && route.duckTarget == edge.duckTarget;
                            });
                    })) return fail(QObject::tr("The Bus routing is unavailable"));
            }
            continue;
        }
        if (edge.pathIndices.empty() || !edge.routingSource)
            return fail(QObject::tr("The routing connection has no configuration source"));
        const auto group = edge.kind == SignalPathEdgeKind::Output ? FieldGroupId::Output
            : edge.type == SendType::Sidechain ? FieldGroupId::Sidechain : FieldGroupId::Send;
        for (const auto pathIndex : edge.pathIndices) {
            if (pathIndex >= graph.paths.size())
                return fail(QObject::tr("The signal path has changed"));
            const auto origin = toFieldGroupGuid(graph.paths[pathIndex].identity.sourceGuid);
            const auto current = resolver.Resolve(origin, graph.platform, group);
            if (!current.ok() || current.value->source.isDefault
                || fromFieldGroupGuid(current.value->source.definition) != edge.routingSource->objectGuid
                || current.value->source.scope != edge.routingSource->scope)
                return fail(QObject::tr("The routing configuration source has changed"));
            if (edge.kind != SignalPathEdgeKind::Output) {
                const auto provider = fromFieldGroupGuid(current.value->source.definition);
                observed.insert(provider);
                removedSends[provider].emplace(toGuid, edge.type, edge.duckTarget);
                continue;
            }
            const auto resolved = resolver.Resolve(origin, {}, group);
            if (!resolved.ok()) return fail(QObject::tr("The routing configuration cannot be resolved"));
            if (resolved.value->source.isDefault) continue;
            const auto provider = fromFieldGroupGuid(resolved.value->source.definition);
            observed.insert(provider);
            auto output = std::get<OutputFieldGroup>(resolved.value->payload);
            output.outputBusRef = toFieldGroupGuid(master->guid());
            resetOutputs[provider] = output;
        }
    }
    if (!pathsStillCurrent(*project, graph, affectedPaths, {}))
        return fail(QObject::tr("The signal path changed; select the connection again"));
    for (const auto& reset : plan.busOutputResets)
        if (!stageBusOutput(plan, *manager.findItemByGuid(reset.definition), master->guid()))
            return fail(QObject::tr("The Bus routing is unavailable"));
    for (const auto index : affectedPaths.pathIndices) {
        for (const auto& endpoint : graph.paths[index].computation)
            observed.insert(graph.nodes[endpoint.occurrenceIndex].key.objectGuid);
        for (const auto& occurrence : graph.paths[index].identity.occurrences)
            if (std::find(plan.observedOccurrences.begin(), plan.observedOccurrences.end(), occurrence)
                == plan.observedOccurrences.end()) plan.observedOccurrences.push_back(occurrence);
    }
    std::map<QUuid, DefinitionFieldGroups> candidates;
    for (const auto& [guid, output] : resetOutputs) {
        const auto* provider = manager.findItemByGuid(guid);
        if (!provider) return fail(QObject::tr("The routing configuration source no longer exists"));
        auto& shared = candidates.try_emplace(guid, provider->fieldGroups).first->second.output.shared;
        if (canInheritRouting(*provider)) shared.mode = FieldGroupMode::Inherit;
        else shared = {FieldGroupMode::Local, output};
    }
    for (const auto& [guid, targets] : removedSends) {
        const auto* provider = manager.findItemByGuid(guid);
        if (!provider) return fail(QObject::tr("The routing configuration source no longer exists"));
        auto& groups = candidates.try_emplace(guid, provider->fieldGroups).first->second;
        const auto removeRows = [&]<typename Payload>(AuthoredGroup<Payload>& authored, SendType type) {
            const auto resolved = resolver.Resolve(toFieldGroupGuid(guid), {}, Payload::groupId);
            if (!resolved.ok()) return false;
            auto payload = std::get<Payload>(resolved.value->payload);
            FieldGroupPayload effective = payload;
            if (graph.platform) ApplyFieldGroupPlatform(effective, *graph.platform);
            const auto& shown = std::get<Payload>(effective);
            auto& rows = [&]() -> auto& {
                if constexpr (std::is_same_v<Payload, SendFieldGroup>) return payload.sends;
                else return payload.sidechains;
            }();
            const auto& shownRows = [&]() -> const auto& {
                if constexpr (std::is_same_v<Payload, SendFieldGroup>) return shown.sends;
                else return shown.sidechains;
            }();
            std::remove_cvref_t<decltype(rows)> kept;
            for (size_t index = 0; index < rows.size(); ++index) {
                bool duck = false;
                if constexpr (std::is_same_v<Payload, SidechainFieldGroup>) duck = shownRows[index].duckTarget;
                if (!targets.contains({fromFieldGroupGuid(shownRows[index].targetBusID), type, duck}))
                    kept.push_back(rows[index]);
            }
            if (kept.size() == rows.size()) return true;
            if (kept.empty() && canInheritRouting(*provider)) {
                authored.shared.mode = FieldGroupMode::Inherit;
                return true;
            }
            rows = std::move(kept);
            authored.shared = {FieldGroupMode::Local, std::move(payload)};
            return true;
        };
        if (!removeRows(groups.send, SendType::Send) || !removeRows(groups.sidechain, SendType::Sidechain))
            return fail(QObject::tr("The Send configuration cannot be resolved"));
    }
    std::vector<FieldGroupDefinitionSnapshot> routedGroups;
    for (const auto& [guid, groups] : candidates) routedGroups.push_back({guid, groups});
    for (const auto& guid : detachments) {
        auto* item = manager.findItemByGuid(guid);
        const auto rootGroups = manager.captureRootFieldGroups(item, &plan.error, routedGroups);
        if (!rootGroups) return plan;
        candidates[guid] = *rootGroups;
        plan.detachments.push_back({guid, item->parent()->guid(), *rootGroups});
    }
    const auto beforeInHierarchy = [&](const QUuid& first, const QUuid& second) {
        const auto* left = manager.findItemByGuid(first);
        const auto* right = manager.findItemByGuid(second);
        const auto depth = [](const ProjectItem* item) {
            size_t value = 0;
            for (; item->parent(); item = item->parent()) ++value;
            return value;
        };
        if (depth(left) != depth(right)) return depth(left) > depth(right);
        if (left->parent() != right->parent()) return left->parent()->guid() < right->parent()->guid();
        const auto& children = left->parent()->children();
        const auto position = [&](const auto* item) {
            return std::find_if(children.begin(), children.end(),
                [&](const auto& child) { return child.get() == item; });
        };
        return position(left) > position(right);
    };
    std::sort(plan.detachments.begin(), plan.detachments.end(),
        [&](const auto& a, const auto& b) { return beforeInHierarchy(a.object, b.object); });
    std::sort(plan.busOutputResets.begin(), plan.busOutputResets.end(),
        [&](const auto& a, const auto& b) { return beforeInHierarchy(a.definition, b.definition); });
    for (const auto& guid : playbackOwners) {
        const auto* owner = manager.findItemByGuid(guid);
        if (const auto* timeline = owner->comp<VTrack>())
            plan.observedClips.push_back({guid, timeline->clips});
        if (const auto* selection = owner->comp<VSelection>())
            plan.observedSelections.push_back({guid, owner->comp<VSelection>()->selections,
                selection->mode, selection->behavior});
    }
    for (const auto& guid : observed) {
        const auto* item = manager.findItemByGuid(guid);
        if (!item) return fail(QObject::tr("Path object no longer exists"));
        plan.observedGroups.push_back({guid, item->fieldGroups});
        plan.observedParents.push_back({guid, item->parent() ? item->parent()->guid() : QUuid{}});
    }
    for (const auto& [guid, groups] : candidates) {
        const auto& original = manager.findItemByGuid(guid)->fieldGroups;
        if (groups == original) continue;
        plan.before.push_back({guid, original});
        plan.after.push_back({guid, groups});
    }
    if (plan.before.empty() && plan.detachments.empty()
        && plan.busOutputResets.empty() && plan.busSendsAfter.empty())
        return fail(QObject::tr("The connection has no editable configuration in the selected platforms"));
    std::vector<FieldGroupParentSnapshot> parents;
    for (const auto& detach : plan.detachments) parents.push_back({detach.object, {}});
    const auto validation = validateFieldGroupProject(*project, plan.after, parents);
    if (!validation.ok()) return fail(validation.diagnostics.front().message);
    if (!validBusRouting(plan, true))
        return fail(QObject::tr("Output reset conflicts with a remaining Send or Bus cycle"));
    plan.disconnect = true;
    plan.description = edgeIndices.size() == 1
        ? QObject::tr("Delete Connection") : QObject::tr("Delete Connections");
    return plan;
}

bool applySignalPathConnect(SignalPathConnectPlan plan)
{
    if (!plan.ok()) return false;
    auto& manager = ProjectManager::instance();
    const auto* project = manager.currentProject();
    if (!project || project->projectId != plan.projectId) return false;
    std::vector<PhysicalItemMove> physicalMoves;
    const auto addMove = [&](const QUuid& guid, const QUuid& parentGuid) {
        auto* item = manager.findItemByGuid(guid);
        const auto* parent = manager.findItemByGuid(parentGuid);
        if (!item || (!parentGuid.isNull() && !parent)) return false;
        if (ItemTypeCatalog::isFolderAddressable(item->type))
            physicalMoves.push_back({item, project->objectFolder(parent)});
        return true;
    };
    for (const auto& move : plan.moves)
        if (!addMove(move.object, move.afterParent)) return false;
    for (const auto& detach : plan.detachments)
        if (!addMove(detach.object, {})) return false;
    if (plan.disconnect) {
        for (const auto& detach : plan.detachments)
            if (!ProjectManager::instance().findItemByGuid(detach.object)) return false;
        for (const auto& state : plan.busSendsBefore)
            if (!ProjectManager::instance().findItemByGuid(state.bus)) return false;
        return executePhysicalMoves(physicalMoves, {},
            std::make_unique<SignalPathDisconnectCommand>(std::move(plan)));
    }
    return executePhysicalMoves(physicalMoves, {},
        std::make_unique<SignalPathConnectCommand>(std::move(plan)));
}

}
