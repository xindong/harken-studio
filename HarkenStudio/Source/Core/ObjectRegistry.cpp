#include "ObjectRegistry.h"

#include "ActionStepUtils.h"
#include "BindingSemantics.h"
#include "BusRouteGraph.h"
#include "ComponentCatalog.h"
#include "Components/VAction.h"
#include "Components/VMixNode.h"
#include "Components/VSegment.h"
#include "Components/VSelection.h"
#include "Components/VTrack.h"
#include "EffectChainSemantics.h"
#include "FieldGroupProjectAdapter.h"
#include "ItemTypeCatalog.h"
#include "NameValidator.h"
#include "PlayablePropertyAuthoringV1.h"
#include "SoundSourceSemantics.h"
#include "CommandErrors.h"

#include <QDir>
#include <QJsonArray>
#include <QJsonObject>
#include <QSet>

#include <algorithm>
#include <atomic>
#include <functional>

namespace harken::studio {

namespace {

const MarkerLedger* markersOf(const ProjectItem& item)
{
    if (const auto* segment = item.comp<VSegment>()) return &segment->markers;
    const auto* track = item.comp<VTrack>();
    return track ? &track->markers : nullptr;
}

std::atomic<quint64> gNextRegistryInstanceId{1};

quint64 nextRegistryInstanceId()
{
    return gNextRegistryInstanceId.fetch_add(1, std::memory_order_relaxed);
}

const std::vector<ProjectItem*> kEmptyItems;
const std::vector<ObjectReference> kEmptyReferences;
const std::vector<uint32_t> kEmptySourceIds;
const std::vector<QUuid> kEmptyOwners;

using VisitReferenceFn = std::function<void(const ObjectReference&)>;

void emitItemRef(const ProjectItem& node, const QUuid& sourceObject, RefRole role,
                 const QUuid& target, const VisitReferenceFn& visitor)
{
    if (!target.isNull())
        visitor(ObjectReference{node.guid(), sourceObject, role, target});
}

void emitFieldGroupRef(const ProjectItem& node, const QUuid& sourceObject, RefRole role,
                       harken::studio::project_schema::AuthoringGuid target,
                       const VisitReferenceFn& visitor)
{
    if (target.high != 0 || target.low != 0)
        emitItemRef(node, sourceObject, role, fromFieldGroupGuid(target), visitor);
}

bool rewriteRouteRows(QJsonArray& rows, bool encode, const RefJsonCodec& codec)
{
    const QString id = QStringLiteral("targetBusID");
    const QString ref = QStringLiteral("targetBusRef");
    const auto rewrite = [&](QJsonObject& owner) {
        if (encode) {
            const QUuid target = QUuid::fromString(owner.value(id).toString());
            const QJsonObject reference = codec.persistentGuidReference(target, ProjectItem::Type::Bus);
            if (target.isNull() || reference.isEmpty()) return false;
            owner.remove(id);
            owner[ref] = reference;
            return true;
        }
        QUuid target;
        if (!codec.transientGuidReference(owner.value(ref), ProjectItem::Type::Bus, &target))
            return false;
        owner.remove(ref);
        owner[id] = target.toString(QUuid::WithoutBraces);
        return true;
    };
    for (qsizetype index = 0; index < rows.size(); ++index) {
        if (!rows[index].isObject()) return false;
        auto row = rows[index].toObject();
        if (!rewrite(row)) return false;
        if (row.contains(QStringLiteral("platforms"))) {
            if (!row.value(QStringLiteral("platforms")).isObject()) return false;
            auto platforms = row.value(QStringLiteral("platforms")).toObject();
            for (auto it = platforms.begin(); it != platforms.end(); ++it) {
                if (!it.value().isObject()) return false;
                auto cells = it.value().toObject();
                if (cells.contains(encode ? id : ref) && !rewrite(cells)) return false;
                it.value() = cells;
            }
            row[QStringLiteral("platforms")] = platforms;
        }
        rows[index] = row;
    }
    return true;
}

bool rewriteEffectRows(QJsonArray& effects, bool encode, const RefJsonCodec& codec)
{
    QJsonArray result;
    if (encode) {
        for (const QJsonValue& value : effects) {
            if (!value.isObject()) return false;
            QJsonObject effect = value.toObject();
            const auto parsed = EffectEntry::fromJson(effect);
            if (!EffectChainSemantics::validate(parsed)) {
                codec.setError(QStringLiteral("Project contains an invalid Effect entry"));
                return false;
            }
            if (parsed.mode == EffectMode::Custom) {
                result.append(effect);
                continue;
            }
            const QUuid guid = QUuid::fromString(
                effect.value(QStringLiteral("effectGuid")).toString());
            const QJsonObject reference = codec.persistentGuidReference(
                guid, ProjectItem::Type::Effect);
            if (reference.isEmpty()) return false;
            effect.remove(QStringLiteral("effectGuid"));
            effect[QStringLiteral("effectRef")] = reference;
            result.append(effect);
        }
    } else {
        for (const QJsonValue& value : effects) {
            if (!value.isObject()) return false;
            QJsonObject effect = value.toObject();
            if (effect.value(QStringLiteral("mode")) == QStringLiteral("custom")) {
                if (!EffectChainSemantics::validate(EffectEntry::fromJson(effect))) {
                    codec.setError(QStringLiteral("Project contains an invalid custom Effect"));
                    return false;
                }
                result.append(effect);
                continue;
            }
            if (effect.contains(QStringLiteral("effectGuid"))) {
                codec.setError(QStringLiteral("Project contains an invalid serialized Effect reference"));
                return false;
            }
            const QJsonValue reference = effect.value(QStringLiteral("effectRef"));
            QUuid targetGuid;
            if (!codec.transientGuidReference(reference, ProjectItem::Type::Effect, &targetGuid))
                return false;
            effect.remove(QStringLiteral("effectRef"));
            effect[QStringLiteral("effectGuid")] = targetGuid.toString(QUuid::WithoutBraces);
            if (!EffectChainSemantics::validate(EffectEntry::fromJson(effect))) {
                codec.setError(QStringLiteral("Project contains an invalid shared Effect"));
                return false;
            }
            result.append(effect);
        }
    }
    effects = std::move(result);
    return true;
}

bool rewritePlayableRuntimeRef(QJsonObject& properties,
                               harkenplayableproperties::PlayablePropertyReferenceRoleV1 refRole,
                               ProjectItem::Type expectedType,
                               bool encode, const RefJsonCodec& codec)
{
    for (const auto& field : PlayablePropertyAuthoringV1::fields()) {
        if (field.referenceRole != refRole) continue;
        const QLatin1String key(field.jsonKey);
        if (!properties.contains(key)) continue;
        if (encode) {
            const QJsonValue value = properties.value(key);
            if (!value.isString()) return false;
            harken::studio::types::ObjectId stableId{};
            if (!parseObjectIdJson(value, &stableId)) return false;
            if (harken::studio::types::IsNull(stableId)) {
                properties[key] = QJsonValue::Null;
                continue;
            }
            const QJsonObject reference = codec.persistentRuntimeReference(stableId, expectedType);
            if (reference.isEmpty()) return false;
            properties[key] = reference;
        } else {
            harken::studio::types::ObjectId stableId{};
            if (!codec.transientRuntimeReference(properties.value(key), expectedType, &stableId))
                return false;
            properties[key] = objectIdString(stableId);
        }
    }
    return true;
}

bool rewriteActionStepsInTarget(RefJsonScope scope, QJsonValue& target,
                                const std::function<bool(QJsonArray&)>& rewriter)
{
    if (scope == RefJsonScope::ActionSteps) {
        if (!target.isArray()) return false;
        QJsonArray steps = target.toArray();
        if (!rewriter(steps)) return false;
        target = steps;
        return true;
    }
    if (scope != RefJsonScope::Component) return true;
    if (!target.isObject()) return false;
    QJsonObject components = target.toObject();
    const QString actionKey = ComponentCatalog::componentName(ComponentType::Action);
    if (!components.value(actionKey).isObject()) return true;
    QJsonObject action = components.value(actionKey).toObject();
    if (!action.contains(QStringLiteral("steps"))) return true;
    if (!action.value(QStringLiteral("steps")).isArray()) return false;
    QJsonArray steps = action.value(QStringLiteral("steps")).toArray();
    if (!rewriter(steps)) return false;
    action[QStringLiteral("steps")] = steps;
    components[actionKey] = action;
    target = components;
    return true;
}

bool rewriteActionStepTargets(QJsonArray& actions, bool encode, const RefJsonCodec& codec,
                              bool variableStepsOnly)
{
    QJsonArray rewritten;
    for (const QJsonValue& value : actions) {
        QJsonObject action = value.toObject();
        const auto type = VActionStep::typeFromString(
            action.value(QStringLiteral("type")).toString());
        if (!type) return false;
        const bool isVariableStep = (*type == VActionStep::Type::SetVariable);
        if (isVariableStep != variableStepsOnly) {
            rewritten.append(action);
            continue;
        }
        if (encode) {
            const QUuid targetGuid = QUuid::fromString(
                action.value(QStringLiteral("target_id")).toString());
            action.remove(QStringLiteral("target_id"));
            if (!targetGuid.isNull()) {
                const auto targetType = codec.targetTypeForGuid(targetGuid);
                if (!targetType
                    || !EditorUtils::canActionStepReferenceObject(
                        *type, *targetType, targetGuid)) {
                    codec.setError(QStringLiteral("Action contains an invalid target reference"));
                    return false;
                }
                const QJsonObject reference = codec.persistentGuidReference(targetGuid, std::nullopt);
                if (reference.isEmpty()) return false;
                action[QStringLiteral("targetRef")] = reference;
            }
        } else {
            QUuid targetGuid;
            if (action.contains(QStringLiteral("targetRef"))) {
                if (!codec.transientGuidReference(action.value(QStringLiteral("targetRef")),
                                                  std::nullopt, &targetGuid))
                    return false;
                const auto targetType = codec.targetTypeForGuid(targetGuid);
                if (!targetType
                    || !EditorUtils::canActionStepReferenceObject(
                        *type, *targetType, targetGuid)) {
                    codec.setError(QStringLiteral("Action contains a target of the wrong type"));
                    return false;
                }
            }
            action.remove(QStringLiteral("targetRef"));
            if (!targetGuid.isNull())
                action[QStringLiteral("target_id")] = targetGuid.toString(QUuid::WithoutBraces);
        }
        rewritten.append(action);
    }
    actions = std::move(rewritten);
    return true;
}

void extractParent(const ProjectItem& node, const VisitReferenceFn& visitor)
{
    if (node.parentRef.hasGuid())
        emitItemRef(node, {}, RefRole::Parent, node.parentRef.guid, visitor);
}

bool rewriteParentRefJson(RefJsonScope scope, QJsonValue& target, bool encode,
                          const RefJsonCodec& codec)
{
    if (scope != RefJsonScope::ParentRef) return true;
    if (!target.isObject()) return false;
    const auto parsed = ParentRef::fromJson(target.toObject());
    if (!parsed) return false;
    ParentRef ref = *parsed;
    if (encode) {
        if (ref.hasGuid()) {
            const QJsonObject resolved = codec.persistentGuidReference(ref.guid, std::nullopt);
            if (resolved.isEmpty()) return false;
            ref.documentId = QUuid::fromString(
                resolved.value(QStringLiteral("documentId")).toString());
        }
        target = ref.toJson();
        return true;
    }
    if (ref.hasGuid()) {
        QUuid ignored;
        if (!codec.transientGuidReference(target, std::nullopt, &ignored))
            return false;
    }
    return true;
}

template<typename Group, typename Edit>
void editActiveFieldGroup(Group& group, bool root, const Edit& edit)
{
    bool sharedActive = root || group.shared.mode == FieldGroupMode::Local;
    for (auto& [platform, state] : group.platforms) {
        const auto local = ResolveFieldGroupLocal(group, platform);
        if (!root && local.mode != FieldGroupMode::Local) continue;
        sharedActive = true;
        if (state.localHistory) {
            auto value = *state.localHistory;
            edit(value);
            CopyFieldGroupFields(*state.localHistory, value, state.localFields);
        }
    }
    if (sharedActive && group.shared.localHistory) edit(*group.shared.localHistory);
}

void recordSelectionBefore(DeletedSubtreeRefLog& log, const QUuid& ownerGuid,
                           const SelectionData& before)
{
    for (const auto& existing : log.selections) {
        if (existing.ownerGuid == ownerGuid) return;
    }
    log.selections.push_back({ownerGuid, before});
}

void scrubOutputBusFieldGroup(DefinitionFieldGroups& after, bool root,
                              const RefDeleteContext& ctx)
{
    editActiveFieldGroup(after.output, root, [&](OutputFieldGroup& output) {
        if (ctx.deletedFieldGroupGuids.contains(output.outputBusRef))
            output.outputBusRef = ctx.fallbackBusGuid;
    });
}

bool scrubOutputBusItem(ProjectItem& item, const RefDeleteContext& ctx,
                        DeletedSubtreeRefLog& log)
{
    auto* mix = item.comp<VMixNode>();
    if (!mix || PlayablePropertyAuthoringV1::isFieldGroupDefinitionType(item.type)
        || !ctx.deletedGuids.contains(mix->outputBusGuid)) {
        return false;
    }
    log.outputBusRefs.push_back({item.guid(), mix->outputBusGuid});
    if (ctx.setOutputBus) ctx.setOutputBus(&item, ctx.fallbackBusItemGuid);
    return true;
}

void restoreOutputBusLog(const DeletedSubtreeRefLog& log, const RefRestoreContext& ctx)
{
    for (const auto& ref : log.outputBusRefs) {
        if (ProjectItem* item = ctx.findByGuid(ref.itemGuid)) {
            if (ctx.setOutputBus) ctx.setOutputBus(item, ref.oldBusGuid);
            if (ctx.touch) ctx.touch(item->guid());
        }
    }
}

void scrubSendFieldGroup(DefinitionFieldGroups& after, bool root,
                         const RefDeleteContext& ctx)
{
    editActiveFieldGroup(after.send, root, [&](SendFieldGroup& send) {
        std::erase_if(send.sends, [&](const auto& row) {
            return ctx.deletedFieldGroupGuids.contains(row.targetBusID);
        });
    });
}

void scrubSidechainFieldGroup(DefinitionFieldGroups& after, bool root,
                              const RefDeleteContext& ctx)
{
    editActiveFieldGroup(after.sidechain, root, [&](SidechainFieldGroup& sidechain) {
        std::erase_if(sidechain.sidechains, [&](const auto& row) {
            return ctx.deletedFieldGroupGuids.contains(row.targetBusID);
        });
    });
}

bool scrubBusRoutesForRole(ProjectItem& item, bool sidechainOnly,
                           const RefDeleteContext& ctx, DeletedSubtreeRefLog& log)
{
    if (item.type != ProjectItem::Type::Bus
        || ctx.deletedGuids.contains(item.guid())
        || PlayablePropertyAuthoringV1::isFieldGroupDefinitionType(item.type)) {
        return false;
    }
    const auto before = captureBusSendState(item);
    if (!before) return false;
    BusSendState after = *before;
    auto& routes = sidechainOnly ? after.sidechains : after.sends;
    std::erase_if(routes, [&](const BusRoute& row) {
        return ctx.deletedGuids.contains(row.targetBusGuid);
    });
    if (after == *before || !restoreBusSendState(item, after))
        return false;
    auto existing = std::find_if(log.sends.begin(), log.sends.end(),
                                 [&](const DeletedSubtreeRefLog::SendRef& entry) {
                                     return entry.ownerGuid == item.guid();
                                 });
    if (existing != log.sends.end()) {
        existing->sendsAfter = after.sends;
        existing->sidechainsAfter = after.sidechains;
    } else {
        log.sends.push_back({item.guid(), before->sends, before->sidechains,
                             after.sends, after.sidechains});
    }
    item.touch();
    if (ctx.notifyBusSendChanged) ctx.notifyBusSendChanged(&item);
    return true;
}

bool scrubSendItem(ProjectItem& item, const RefDeleteContext& ctx, DeletedSubtreeRefLog& log)
{
    return scrubBusRoutesForRole(item, false, ctx, log);
}

bool scrubSidechainItem(ProjectItem& item, const RefDeleteContext& ctx, DeletedSubtreeRefLog& log)
{
    return scrubBusRoutesForRole(item, true, ctx, log);
}

void restoreBusRoutesLog(const DeletedSubtreeRefLog& log, const RefRestoreContext& ctx)
{
    for (const auto& ref : log.sends) {
        ProjectItem* owner = ctx.findByGuid(ref.ownerGuid);
        const auto current = owner ? captureBusSendState(*owner) : std::nullopt;
        if (!current || current->sends != ref.sendsAfter || current->sidechains != ref.sidechainsAfter
            || !restoreBusSendState(*owner, {owner->guid(), ref.sendsBefore, ref.sidechainsBefore})) {
            continue;
        }
        if (ctx.touch) ctx.touch(owner->guid());
        if (ctx.notifyBusSendRestored) ctx.notifyBusSendRestored(owner);
    }
}

void scrubEffectFieldGroup(DefinitionFieldGroups& after, bool, const RefDeleteContext& ctx)
{
    VisitAuthoredEffectChains(after, [&](EffectChainLedger& ledger, FieldGroupScope) {
        auto effects = ledger.entries();
        std::erase_if(effects, [&](const auto& row) {
            return row.mode == EffectMode::Shared
                && ctx.deletedFieldGroupGuids.contains(toFieldGroupGuid(row.effectGuid));
        });
        ledger.replace(std::move(effects));
    });
}

bool scrubEffectItem(ProjectItem& item, const RefDeleteContext& ctx, DeletedSubtreeRefLog& log)
{
    auto* mix = item.comp<VMixNode>();
    if (!mix) return false;
    if (ctx.cancelPropertyEdit) ctx.cancelPropertyEdit(&item, QStringLiteral("effects"));
    const auto cleanLedger = [&](EffectChainLedger& ledger) {
        auto entries = ledger.entries();
        const size_t beforeCount = entries.size();
        std::erase_if(entries, [&](const EffectEntry& row) {
            return row.mode == EffectMode::Shared && ctx.deletedGuids.contains(row.effectGuid);
        });
        if (entries.size() == beforeCount) return false;
        ledger.replace(std::move(entries));
        return true;
    };
    const EffectChainLedger beforeEffects = mix->effects;
    const auto beforePlatforms = mix->effectPlatforms;
    bool changed = cleanLedger(mix->effects);
    for (auto& [platform, ledger] : mix->effectPlatforms)
        changed = cleanLedger(ledger) || changed;
    if (!changed) return false;
    log.effects.push_back({item.guid(), beforeEffects, beforePlatforms});
    item.touch();
    if (ctx.notifyPropertyChanged) ctx.notifyPropertyChanged(&item, QStringLiteral("effects"));
    return true;
}

void restoreEffectLog(const DeletedSubtreeRefLog& log, const RefRestoreContext& ctx)
{
    for (const auto& ref : log.effects) {
        ProjectItem* owner = ctx.findByGuid(ref.ownerGuid);
        auto* mix = owner ? owner->comp<VMixNode>() : nullptr;
        if (!mix) continue;
        if (ctx.cancelPropertyEdit) ctx.cancelPropertyEdit(owner, QStringLiteral("effects"));
        mix->effects = ref.effectsBefore;
        mix->effectPlatforms = ref.platformsBefore;
        if (ctx.touch) ctx.touch(owner->guid());
        if (ctx.notifyPropertyChanged) ctx.notifyPropertyChanged(owner, QStringLiteral("effects"));
    }
}

void scrubAttenuationFieldGroup(DefinitionFieldGroups& after, bool, const RefDeleteContext& ctx)
{
    const auto clearSpatialReference = [&](auto& state) {
        if (state.localHistory
            && ctx.deletedFieldGroupGuids.contains(state.localHistory->spatialAttenuationRef)) {
            state.localHistory->spatialAttenuationRef = {};
        }
    };
    clearSpatialReference(after.spatialRating.shared);
    for (auto& [platform, state] : after.spatialRating.platforms)
        clearSpatialReference(state);
}

void scrubConversionFieldGroup(DefinitionFieldGroups& after, bool, const RefDeleteContext& ctx)
{
    const auto clearConversionReference = [&](auto& state) {
        if (state.localHistory
            && ctx.deletedFieldGroupGuids.contains(state.localHistory->settingsRef)) {
            state.localHistory->settingsRef = {};
        }
    };
    clearConversionReference(after.conversion.shared);
    for (auto& [platform, state] : after.conversion.platforms)
        clearConversionReference(state);
}

bool scrubActionStepTargetsForRole(ProjectItem& item, bool variableStepsOnly,
                                   const RefDeleteContext& ctx, DeletedSubtreeRefLog& log)
{
    auto* action = item.comp<VAction>();
    if (!action || ctx.deletedGuids.contains(item.guid())) return false;
    bool changed = false;
    for (size_t index = 0; index < action->steps.size(); ++index) {
        auto& step = action->steps[index];
        const bool isVariableStep = (step.type == VActionStep::Type::SetVariable);
        if (isVariableStep != variableStepsOnly) continue;
        const ProjectItem* target = ctx.deletedItemsByGuid.value(step.targetGuid, nullptr);
        if (!target || !EditorUtils::canActionStepReferenceObject(
                step.type, target->type, target->guid(), item.guid())) {
            continue;
        }
        log.actionTargetRefs.push_back({item.guid(), index, step.targetGuid});
        step.targetGuid = QUuid();
        changed = true;
    }
    if (!changed) return false;
    item.touch();
    if (ctx.notifyPropertyChanged) ctx.notifyPropertyChanged(&item, QStringLiteral("steps"));
    return true;
}

bool scrubActionTargetItem(ProjectItem& item, const RefDeleteContext& ctx,
                           DeletedSubtreeRefLog& log)
{
    return scrubActionStepTargetsForRole(item, false, ctx, log);
}

bool scrubActionVariableItem(ProjectItem& item, const RefDeleteContext& ctx,
                             DeletedSubtreeRefLog& log)
{
    return scrubActionStepTargetsForRole(item, true, ctx, log);
}

void restoreActionTargetLog(const DeletedSubtreeRefLog& log, const RefRestoreContext& ctx)
{
    QSet<QUuid> changedActionGuids;
    for (const auto& ref : log.actionTargetRefs) {
        ProjectItem* owner = ctx.findByGuid(ref.ownerGuid);
        auto* action = owner ? owner->comp<VAction>() : nullptr;
        if (!action || ref.stepIndex >= action->steps.size()) continue;
        auto& step = action->steps[ref.stepIndex];
        if (!step.targetGuid.isNull()) continue;
        step.targetGuid = ref.targetGuid;
        changedActionGuids.insert(ref.ownerGuid);
    }
    for (const QUuid& guid : changedActionGuids) {
        if (ProjectItem* owner = ctx.findByGuid(guid)) {
            if (ctx.touch) ctx.touch(owner->guid());
            if (ctx.notifyPropertyChanged) ctx.notifyPropertyChanged(owner, QStringLiteral("steps"));
        }
    }
}

bool scrubQuantizeReferenceItem(ProjectItem& item, const RefDeleteContext& ctx,
                                DeletedSubtreeRefLog& log)
{
    auto* action = item.comp<VAction>();
    if (!action || ctx.deletedGuids.contains(item.guid())) return false;
    bool changed = false;
    for (size_t index = 0; index < action->steps.size(); ++index) {
        auto& step = action->steps[index];
        if (!ctx.deletedGuids.contains(step.quantize.referenceGuid)) continue;
        log.actionTimingRefs.push_back({item.guid(), index, step.quantize.referenceGuid});
        step.quantize.referenceGuid = QUuid();
        changed = true;
    }
    if (!changed) return false;
    item.touch();
    if (ctx.notifyPropertyChanged) ctx.notifyPropertyChanged(&item, QStringLiteral("steps"));
    return true;
}

void restoreQuantizeReferenceLog(const DeletedSubtreeRefLog& log, const RefRestoreContext& ctx)
{
    QSet<QUuid> changedActionGuids;
    for (const auto& ref : log.actionTimingRefs) {
        ProjectItem* owner = ctx.findByGuid(ref.ownerGuid);
        auto* action = owner ? owner->comp<VAction>() : nullptr;
        if (!action || ref.stepIndex >= action->steps.size()) continue;
        auto& quantize = action->steps[ref.stepIndex].quantize;
        if (!quantize.referenceGuid.isNull()) continue;
        quantize.referenceGuid = ref.targetGuid;
        changedActionGuids.insert(ref.ownerGuid);
    }
    for (const QUuid& guid : changedActionGuids) {
        if (ProjectItem* owner = ctx.findByGuid(guid)) {
            if (ctx.touch) ctx.touch(owner->guid());
            if (ctx.notifyPropertyChanged) ctx.notifyPropertyChanged(owner, QStringLiteral("steps"));
        }
    }
}

bool scrubBindingVariableItem(ProjectItem& item, const RefDeleteContext& ctx,
                              DeletedSubtreeRefLog& log)
{
    auto* mix = item.comp<VMixNode>();
    if (!mix) return false;
    auto entries = mix->bindings.entries();
    const size_t beforeCount = entries.size();
    std::erase_if(entries, [&](const ParameterBindingDef& binding) {
        return ctx.deletedGuids.contains(binding.variable);
    });
    if (entries.size() == beforeCount) return false;
    log.bindings.push_back({item.guid(), mix->bindings.toJson()});
    mix->bindings.replace(std::move(entries));
    item.touch();
    if (ctx.notifyPropertyChanged) ctx.notifyPropertyChanged(&item, QStringLiteral("bindings"));
    return true;
}

void restoreBindingVariableLog(const DeletedSubtreeRefLog& log, const RefRestoreContext& ctx)
{
    for (const auto& ref : log.bindings) {
        ProjectItem* owner = ctx.findByGuid(ref.ownerGuid);
        auto* mix = owner ? owner->comp<VMixNode>() : nullptr;
        if (!mix) continue;
        mix->bindings = BindingLedger::fromJson(ref.bindingsBefore);
        if (ctx.touch) ctx.touch(owner->guid());
        if (ctx.notifyPropertyChanged) ctx.notifyPropertyChanged(owner, QStringLiteral("bindings"));
    }
}

bool scrubSelectionMemberItem(ProjectItem& item, const RefDeleteContext& ctx,
                              DeletedSubtreeRefLog& log)
{
    auto* selection = item.comp<VSelection>();
    if (!selection) return false;
    bool touched = false;
    SelectionData next = selection->selections;
    for (auto* table : next.tables()) {
        std::erase_if(table->entries, [&](const SelectionMember& member) {
            return ctx.deletedGuids.contains(member.childGuid);
        });
        for (auto& row : table->matchRows) {
            if (ctx.deletedGuids.contains(row.target))
                row.target = QUuid{};
        }
    }
    if (next != selection->selections) {
        recordSelectionBefore(log, item.guid(), selection->selections);
        selection->selections = std::move(next);
        item.touch();
        touched = true;
        if (ctx.notifyPropertyChanged) ctx.notifyPropertyChanged(&item, QStringLiteral("selections"));
    }
    TransitionTableDef nextTransitions = selection->transitions;
    std::erase_if(nextTransitions.rules, [&](const TransitionRuleDef& rule) {
        return (rule.source.isChild() && ctx.deletedGuids.contains(rule.source.child))
            || (rule.target.isChild() && ctx.deletedGuids.contains(rule.target.child));
    });
    if (nextTransitions.rules.size() != selection->transitions.rules.size()) {
        log.transitions.push_back({item.guid(), selection->transitions});
        selection->transitions = std::move(nextTransitions);
        item.touch();
        touched = true;
        if (ctx.notifyPropertyChanged) ctx.notifyPropertyChanged(&item, QStringLiteral("transitions"));
    }
    return touched;
}

void restoreSelectionAndTransitionLog(const DeletedSubtreeRefLog& log,
                                      const RefRestoreContext& ctx)
{
    for (const auto& ref : log.selections) {
        ProjectItem* owner = ctx.findByGuid(ref.ownerGuid);
        auto* selection = owner ? owner->comp<VSelection>() : nullptr;
        if (!selection) continue;
        selection->selections = ref.selections;
        if (ctx.touch) ctx.touch(owner->guid());
        if (ctx.notifyPropertyChanged) ctx.notifyPropertyChanged(owner, QStringLiteral("selections"));
    }
    for (const auto& ref : log.transitions) {
        ProjectItem* owner = ctx.findByGuid(ref.ownerGuid);
        auto* selection = owner ? owner->comp<VSelection>() : nullptr;
        if (!selection) continue;
        selection->transitions = ref.table;
        if (ctx.touch) ctx.touch(owner->guid());
        if (ctx.notifyPropertyChanged) ctx.notifyPropertyChanged(owner, QStringLiteral("transitions"));
    }
}

bool scrubMixingMemberItem(ProjectItem& item, const RefDeleteContext& ctx,
                           DeletedSubtreeRefLog& log)
{
    auto* selection = item.comp<VSelection>();
    if (!selection) return false;
    SelectionData next = selection->selections;
    std::erase_if(next.matchAxes, [&](const QUuid& axisGuid) {
        return ctx.deletedGuids.contains(axisGuid);
    });
    for (auto& axis : next.blendAxes) {
        if (ctx.deletedGuids.contains(axis.variable))
            axis.variable = QUuid{};
    }
    for (auto* table : next.tables()) {
        for (auto& row : table->matchRows) {
            for (auto it = row.cells.begin(); it != row.cells.end();) {
                if (ctx.deletedGuids.contains(it->first)) it = row.cells.erase(it);
                else ++it;
            }
        }
    }
    if (next == selection->selections) return false;
    recordSelectionBefore(log, item.guid(), selection->selections);
    selection->selections = std::move(next);
    item.touch();
    if (ctx.notifyPropertyChanged) ctx.notifyPropertyChanged(&item, QStringLiteral("selections"));
    return true;
}

void restoreClipTargetLog(const DeletedSubtreeRefLog& log, const RefRestoreContext& ctx)
{
    QSet<QUuid> changedTrackGuids;
    for (const auto& ref : log.clips) {
        ProjectItem* owner = ctx.findByGuid(ref.ownerGuid);
        auto* timeline = owner ? owner->comp<VTrack>() : nullptr;
        if (!timeline) continue;
        const int index = std::clamp(
            ref.originalIndex, 0, static_cast<int>(timeline->clips.items.size()));
        timeline->clips.items.insert(timeline->clips.items.begin() + index, ref.clip);
        timeline->clips.occurrenceOrdinalHighWater = std::max(
            timeline->clips.occurrenceOrdinalHighWater, uint64_t(ref.clip.stableOccurrenceOrdinal) + 1);
        changedTrackGuids.insert(ref.ownerGuid);
    }
    for (const QUuid& trackGuid : changedTrackGuids) {
        if (ProjectItem* owner = ctx.findByGuid(trackGuid)) {
            if (ctx.touch) ctx.touch(owner->guid());
            if (ctx.notifyPropertyChanged) ctx.notifyPropertyChanged(owner, QStringLiteral("clips"));
        }
    }
}

bool scrubLabelItem(ProjectItem& item, const RefDeleteContext& ctx, DeletedSubtreeRefLog& log)
{
    auto* selection = item.comp<VSelection>();
    if (!selection) return false;
    SelectionData next = selection->selections;
    for (auto* table : next.tables()) {
        for (auto& row : table->matchRows) {
            for (auto it = row.cells.begin(); it != row.cells.end();) {
                if (ctx.deletedGuids.contains(it->first)) it = row.cells.erase(it);
                else ++it;
            }
        }
    }
    if (next == selection->selections) return false;
    recordSelectionBefore(log, item.guid(), selection->selections);
    selection->selections = std::move(next);
    item.touch();
    if (ctx.notifyPropertyChanged) ctx.notifyPropertyChanged(&item, QStringLiteral("selections"));
    return true;
}

void extractOutputBus(const ProjectItem& node,
                      const VisitReferenceFn& visitor)
{
    const auto visitGroup = [&](const GroupState<OutputFieldGroup>& state) {
        if (state.localHistory)
            emitFieldGroupRef(node, {}, RefRole::OutputBus, state.localHistory->outputBusRef, visitor);
    };
    visitGroup(node.fieldGroups.output.shared);
    for (const auto& [platform, state] : node.fieldGroups.output.platforms)
        visitGroup(state);

    const auto visitOccurrence = [&](const QUuid& sourceObject,
                                     const PlayablePropertyOccurrenceV1& occurrence) {
        using Prop = harkenplayableproperties::PlayablePropertyIdV1;
        if (!occurrence.presence.Has(Prop::OutputBusRef)) return;
        if (const auto* val = occurrence.value(Prop::OutputBusRef)) {
            if (const auto* id = std::get_if<harken::studio::types::ObjectId>(val)) {
                if (!harken::studio::types::IsNull(*id))
                    emitItemRef(node, sourceObject, RefRole::OutputBus, authoringUuid(*id), visitor);
            }
        }
    };
    for (const auto& row : node.platformOverrides.rows)
        visitOccurrence({}, row.properties);
    if (const auto* timeline = node.comp<VTrack>()) {
        for (const auto& clip : timeline->clips.items) {
            for (const auto& row : clip.platformOverrides.rows)
                visitOccurrence(clip.clipGuid, row.properties);
        }
    }
    if (const auto* mix = node.comp<VMixNode>();
        mix && !PlayablePropertyAuthoringV1::isFieldGroupDefinitionType(node.type)) {
        if (!mix->outputBusGuid.isNull())
            emitItemRef(node, {}, RefRole::OutputBus, mix->outputBusGuid, visitor);
        if (!harken::studio::types::IsNull(mix->outputBusRef))
            emitItemRef(node, {}, RefRole::OutputBus, authoringUuid(mix->outputBusRef), visitor);
    }
}

bool rewriteOutputBusJson(RefJsonScope scope, QJsonValue& target, bool encode,
                          const RefJsonCodec& codec)
{
    if (scope == RefJsonScope::Component) {
        if (!target.isObject()) return false;
        QJsonObject components = target.toObject();
        const QString mixKey = ComponentCatalog::componentName(ComponentType::MixNode);
        if (!components.value(mixKey).isObject()) return true;
        QJsonObject mix = components.value(mixKey).toObject();
        if (encode) {
            if (mix.contains(QStringLiteral("outputBusId"))) {
                const QUuid guid = QUuid::fromString(
                    mix.value(QStringLiteral("outputBusId")).toString());
                const QJsonObject reference = codec.persistentGuidReference(guid, ProjectItem::Type::Bus);
                if (!guid.isNull() && reference.isEmpty()) return false;
                mix.remove(QStringLiteral("outputBusId"));
                if (!reference.isEmpty())
                    mix[QStringLiteral("outputBusRef")] = reference;
            }
        } else if (mix.contains(QStringLiteral("outputBusRef"))) {
            QUuid guid;
            if (!codec.transientGuidReference(mix.value(QStringLiteral("outputBusRef")),
                                              ProjectItem::Type::Bus, &guid))
                return false;
            mix.remove(QStringLiteral("outputBusRef"));
            if (!guid.isNull())
                mix[QStringLiteral("outputBusId")] = guid.toString(QUuid::WithoutBraces);
        }
        components[mixKey] = mix;
        target = components;
        return true;
    }
    if (scope == RefJsonScope::PlayableProperties) {
        if (!target.isObject()) return false;
        QJsonObject properties = target.toObject();
        if (!rewritePlayableRuntimeRef(
                properties, harkenplayableproperties::PlayablePropertyReferenceRoleV1::OutputBus,
                ProjectItem::Type::Bus, encode, codec))
            return false;
        target = properties;
    }
    return true;
}

void extractSend(const ProjectItem& node,
                 const VisitReferenceFn& visitor)
{
    const auto visitGroup = [&](const GroupState<SendFieldGroup>& state) {
        if (!state.localHistory) return;
        for (const auto& row : state.localHistory->sends)
            emitFieldGroupRef(node, fromFieldGroupGuid(row.id), RefRole::Send, row.targetBusID, visitor);
    };
    visitGroup(node.fieldGroups.send.shared);
    for (const auto& [platform, state] : node.fieldGroups.send.platforms)
        visitGroup(state);

    const auto visitOccurrence = [&](const QUuid& sourceObject,
                                     const PlayablePropertyOccurrenceV1& occurrence) {
        using Prop = harkenplayableproperties::PlayablePropertyIdV1;
        if (!occurrence.presence.Has(Prop::Sends)) return;
        if (const auto* val = occurrence.value(Prop::Sends)) {
            if (const auto* rows = std::get_if<QJsonArray>(val)) {
                for (const QJsonValue& rowVal : *rows) {
                    const QJsonObject row = rowVal.toObject();
                    const QUuid targetGuid = QUuid::fromString(
                        row.value(QStringLiteral("targetBusID")).toString());
                    if (!targetGuid.isNull()) {
                        const QUuid rowId(row.value(QStringLiteral("id")).toString());
                        emitItemRef(node, rowId.isNull() ? sourceObject : rowId,
                                    RefRole::Send, targetGuid, visitor);
                    }
                }
            }
        }
    };
    for (const auto& row : node.platformOverrides.rows)
        visitOccurrence({}, row.properties);
    if (const auto* timeline = node.comp<VTrack>()) {
        for (const auto& clip : timeline->clips.items) {
            for (const auto& row : clip.platformOverrides.rows)
                visitOccurrence(clip.clipGuid, row.properties);
        }
    }
    if (const auto* mix = node.comp<VMixNode>();
        mix && !PlayablePropertyAuthoringV1::isFieldGroupDefinitionType(node.type)) {
        for (const auto& row : mix->sends) {
            if (!row.targetBusGuid.isNull())
                emitItemRef(node, row.id, RefRole::Send, row.targetBusGuid, visitor);
        }
    }
}

bool rewriteSendJson(RefJsonScope scope, QJsonValue& target, bool encode,
                     const RefJsonCodec& codec)
{
    if (scope == RefJsonScope::Component) {
        if (!target.isObject()) return false;
        QJsonObject components = target.toObject();
        const QString mixKey = ComponentCatalog::componentName(ComponentType::MixNode);
        if (!components.value(mixKey).isObject()) return true;
        QJsonObject mix = components.value(mixKey).toObject();
        const QString sendsKey = QStringLiteral("sends");
        if (!mix.contains(sendsKey)) return true;
        if (!mix.value(sendsKey).isArray()) return false;
        QJsonArray rows = mix.value(sendsKey).toArray();
        if (!rewriteRouteRows(rows, encode, codec)) return false;
        mix[sendsKey] = rows;
        components[mixKey] = mix;
        target = components;
        return true;
    }
    if (scope == RefJsonScope::PlayableProperties) {
        if (!target.isObject()) return false;
        QJsonObject properties = target.toObject();
        for (const auto& field : PlayablePropertyAuthoringV1::fields()) {
            if (field.id != 8) continue;
            const QLatin1String key(field.jsonKey);
            if (!properties.contains(key)) continue;
            const QJsonValue value = properties.value(key);
            if (!value.isArray()) return false;
            QJsonArray sends = value.toArray();
            if (!rewriteRouteRows(sends, encode, codec)) return false;
            properties[key] = sends;
        }
        target = properties;
    }
    return true;
}

void extractSidechain(const ProjectItem& node,
                      const VisitReferenceFn& visitor)
{
    const auto visitGroup = [&](const GroupState<SidechainFieldGroup>& state) {
        if (!state.localHistory) return;
        for (const auto& row : state.localHistory->sidechains)
            emitFieldGroupRef(node, fromFieldGroupGuid(row.id), RefRole::Sidechain, row.targetBusID, visitor);
    };
    visitGroup(node.fieldGroups.sidechain.shared);
    for (const auto& [platform, state] : node.fieldGroups.sidechain.platforms)
        visitGroup(state);
    if (const auto* mix = node.comp<VMixNode>();
        mix && !PlayablePropertyAuthoringV1::isFieldGroupDefinitionType(node.type)) {
        for (const auto& row : mix->sidechains) {
            if (!row.targetBusGuid.isNull())
                emitItemRef(node, row.id, RefRole::Sidechain, row.targetBusGuid, visitor);
        }
    }
}

bool rewriteSidechainJson(RefJsonScope scope, QJsonValue& target, bool encode,
                          const RefJsonCodec& codec)
{
    if (scope != RefJsonScope::Component) return true;
    if (!target.isObject()) return false;
    QJsonObject components = target.toObject();
    const QString mixKey = ComponentCatalog::componentName(ComponentType::MixNode);
    if (!components.value(mixKey).isObject()) return true;
    QJsonObject mix = components.value(mixKey).toObject();
    const QString sidechainsKey = QStringLiteral("sidechains");
    if (!mix.contains(sidechainsKey)) return true;
    if (!mix.value(sidechainsKey).isArray()) return false;
    QJsonArray rows = mix.value(sidechainsKey).toArray();
    if (!rewriteRouteRows(rows, encode, codec)) return false;
    mix[sidechainsKey] = rows;
    components[mixKey] = mix;
    target = components;
    return true;
}

void extractEffect(const ProjectItem& node,
                   const VisitReferenceFn& visitor)
{
    const auto visitLedger = [&](const EffectChainLedger& ledger) {
        for (const auto& effect : ledger.entries()) {
            if (effect.mode == EffectMode::Shared)
                emitItemRef(node, effect.guid, RefRole::Effect, effect.effectGuid, visitor);
        }
    };
    VisitAuthoredEffectChains(node.fieldGroups,
                              [&](const EffectChainLedger& ledger, FieldGroupScope) {
                                  visitLedger(ledger);
                              });
    if (const auto* mix = node.comp<VMixNode>();
        mix && !PlayablePropertyAuthoringV1::isFieldGroupDefinitionType(node.type)) {
        visitLedger(mix->effects);
        for (const auto& [platform, ledger] : mix->effectPlatforms)
            visitLedger(ledger);
    }
}

bool rewriteEffectJson(RefJsonScope scope, QJsonValue& target, bool encode,
                       const RefJsonCodec& codec)
{
    if (scope == RefJsonScope::Component) {
        if (!target.isObject()) return false;
        QJsonObject components = target.toObject();
        const QString mixKey = ComponentCatalog::componentName(ComponentType::MixNode);
        if (!components.value(mixKey).isObject()) return true;
        QJsonObject mix = components.value(mixKey).toObject();
        if (mix.contains(QStringLiteral("effects"))) {
            if (!mix.value(QStringLiteral("effects")).isArray()) return false;
            QJsonArray effects = mix.value(QStringLiteral("effects")).toArray();
            if (!rewriteEffectRows(effects, encode, codec)) return false;
            mix[QStringLiteral("effects")] = effects;
        }
        if (mix.contains(QStringLiteral("effectsPlatforms"))) {
            if (!mix.value(QStringLiteral("effectsPlatforms")).isObject()) return false;
            QJsonObject platforms = mix.value(QStringLiteral("effectsPlatforms")).toObject();
            for (const auto& key : platforms.keys()) {
                if (!platforms.value(key).isArray()) return false;
                const QUuid platform(key);
                if (platform.isNull() || platform.toString(QUuid::WithoutBraces) != key)
                    return false;
                QJsonArray effects = platforms.value(key).toArray();
                if (!rewriteEffectRows(effects, encode, codec)) return false;
                platforms[key] = effects;
            }
            mix[QStringLiteral("effectsPlatforms")] = platforms;
        }
        components[mixKey] = mix;
        target = components;
        return true;
    }
    if (scope == RefJsonScope::FieldGroups) {
        if (!target.isObject()) return false;
        QJsonObject groups = target.toObject();
        const auto rewriteScoped = [&](QJsonObject& scoped) {
            auto state = scoped.value(QStringLiteral("effect")).toObject();
            auto values = state.value(QStringLiteral("values")).toObject();
            if (!values.contains(QStringLiteral("effects"))) return true;
            if (!values.value(QStringLiteral("effects")).isArray()) return false;
            QJsonArray effects = values.value(QStringLiteral("effects")).toArray();
            if (!rewriteEffectRows(effects, encode, codec)) return false;
            values[QStringLiteral("effects")] = effects;
            state[QStringLiteral("values")] = values;
            scoped[QStringLiteral("effect")] = state;
            return true;
        };
        auto shared = groups.value(QStringLiteral("shared")).toObject();
        if (!rewriteScoped(shared)) return false;
        groups[QStringLiteral("shared")] = shared;
        if (groups.contains(QStringLiteral("platforms"))) {
            auto platforms = groups.value(QStringLiteral("platforms")).toObject();
            for (const auto& key : platforms.keys()) {
                auto scoped = platforms.value(key).toObject();
                if (!rewriteScoped(scoped)) return false;
                platforms[key] = scoped;
            }
            groups[QStringLiteral("platforms")] = platforms;
        }
        target = groups;
    }
    return true;
}

void extractAttenuation(const ProjectItem& node,
                        const VisitReferenceFn& visitor)
{
    const auto visitGroup = [&](const GroupState<SpatialRatingFieldGroup>& state) {
        if (state.localHistory)
            emitFieldGroupRef(node, {}, RefRole::Attenuation,
                              state.localHistory->spatialAttenuationRef, visitor);
    };
    visitGroup(node.fieldGroups.spatialRating.shared);
    for (const auto& [platform, state] : node.fieldGroups.spatialRating.platforms)
        visitGroup(state);

    const auto visitOccurrence = [&](const QUuid& sourceObject,
                                     const PlayablePropertyOccurrenceV1& occurrence) {
        using Prop = harkenplayableproperties::PlayablePropertyIdV1;
        if (!occurrence.presence.Has(Prop::SpatialAttenuationRef)) return;
        if (const auto* val = occurrence.value(Prop::SpatialAttenuationRef)) {
            if (const auto* id = std::get_if<harken::studio::types::ObjectId>(val)) {
                if (!harken::studio::types::IsNull(*id))
                    emitItemRef(node, sourceObject, RefRole::Attenuation, authoringUuid(*id), visitor);
            }
        }
    };
    for (const auto& row : node.platformOverrides.rows)
        visitOccurrence({}, row.properties);
    if (const auto* timeline = node.comp<VTrack>()) {
        for (const auto& clip : timeline->clips.items) {
            for (const auto& row : clip.platformOverrides.rows)
                visitOccurrence(clip.clipGuid, row.properties);
        }
    }
}

bool rewriteAttenuationJson(RefJsonScope scope, QJsonValue& target, bool encode,
                            const RefJsonCodec& codec)
{
    if (scope != RefJsonScope::PlayableProperties) return true;
    if (!target.isObject()) return false;
    QJsonObject properties = target.toObject();
    if (!rewritePlayableRuntimeRef(
            properties, harkenplayableproperties::PlayablePropertyReferenceRoleV1::Attenuation,
            ProjectItem::Type::Attenuation, encode, codec))
        return false;
    target = properties;
    return true;
}

void extractConversion(const ProjectItem& node,
                       const VisitReferenceFn& visitor)
{
    const auto visitGroup = [&](const GroupState<ConversionFieldGroup>& state) {
        if (state.localHistory)
            emitFieldGroupRef(node, {}, RefRole::Conversion, state.localHistory->settingsRef, visitor);
    };
    visitGroup(node.fieldGroups.conversion.shared);
    for (const auto& [platform, state] : node.fieldGroups.conversion.platforms)
        visitGroup(state);
}

void extractActionTarget(const ProjectItem& node,
                         const VisitReferenceFn& visitor)
{
    const auto* action = node.comp<VAction>();
    if (!action) return;
    for (const auto& step : action->steps) {
        if (!step.targetGuid.isNull() && step.type != VActionStep::Type::SetVariable)
            emitItemRef(node, {}, RefRole::ActionTarget, step.targetGuid, visitor);
    }
}

bool rewriteActionTargetJson(RefJsonScope scope, QJsonValue& target, bool encode,
                             const RefJsonCodec& codec)
{
    return rewriteActionStepsInTarget(scope, target, [&](QJsonArray& steps) {
        return rewriteActionStepTargets(steps, encode, codec, false);
    });
}

void extractActionVariable(const ProjectItem& node,
                           const VisitReferenceFn& visitor)
{
    const auto* action = node.comp<VAction>();
    if (!action) return;
    for (const auto& step : action->steps) {
        if (!step.targetGuid.isNull() && step.type == VActionStep::Type::SetVariable)
            emitItemRef(node, {}, RefRole::ActionVariable, step.targetGuid, visitor);
    }
}

bool rewriteActionVariableJson(RefJsonScope scope, QJsonValue& target, bool encode,
                               const RefJsonCodec& codec)
{
    return rewriteActionStepsInTarget(scope, target, [&](QJsonArray& steps) {
        return rewriteActionStepTargets(steps, encode, codec, true);
    });
}

void extractQuantizeReference(const ProjectItem& node,
                              const VisitReferenceFn& visitor)
{
    const auto* action = node.comp<VAction>();
    if (!action) return;
    for (const auto& step : action->steps) {
        if (!step.quantize.referenceGuid.isNull())
            emitItemRef(node, {}, RefRole::QuantizeReference,
                        step.quantize.referenceGuid, visitor);
    }
}

bool rewriteQuantizeReferenceJson(RefJsonScope scope, QJsonValue& target, bool encode,
                                  const RefJsonCodec& codec)
{
    return rewriteActionStepsInTarget(scope, target, [&](QJsonArray& steps) {
        QJsonArray rewritten;
        for (const QJsonValue& value : steps) {
            QJsonObject action = value.toObject();
            const auto type = VActionStep::typeFromString(
                action.value(QStringLiteral("type")).toString());
            if (!type) return false;
            if (action.value(QStringLiteral("quantize")).isObject()) {
                QJsonObject quantize = action.value(QStringLiteral("quantize")).toObject();
                const auto isValidTimingType = [](std::optional<ProjectItem::Type> targetType) {
                    return targetType.has_value()
                        && (*targetType == ProjectItem::Type::Sound
                            || *targetType == ProjectItem::Type::Container
                            || *targetType == ProjectItem::Type::Track
                            || *targetType == ProjectItem::Type::Segment);
                };
                if (encode) {
                    const QUuid referenceGuid = QUuid::fromString(
                        quantize.value(QStringLiteral("reference_id")).toString());
                    quantize.remove(QStringLiteral("reference_id"));
                    if (!referenceGuid.isNull()) {
                        if (!isValidTimingType(codec.targetTypeForGuid(referenceGuid))) {
                            codec.setError(QStringLiteral("Action contains an invalid timing reference"));
                            return false;
                        }
                        const QJsonObject reference = codec.persistentGuidReference(
                            referenceGuid, std::nullopt);
                        if (reference.isEmpty()) return false;
                        quantize[QStringLiteral("referenceRef")] = reference;
                    }
                } else {
                    QUuid referenceGuid;
                    if (quantize.contains(QStringLiteral("referenceRef"))) {
                        if (!codec.transientGuidReference(quantize.value(QStringLiteral("referenceRef")),
                                                          std::nullopt, &referenceGuid))
                            return false;
                        if (!isValidTimingType(codec.targetTypeForGuid(referenceGuid))) {
                            codec.setError(QStringLiteral("Action contains a timing target of the wrong type"));
                            return false;
                        }
                    }
                    quantize.remove(QStringLiteral("referenceRef"));
                    if (!referenceGuid.isNull())
                        quantize[QStringLiteral("reference_id")] =
                            referenceGuid.toString(QUuid::WithoutBraces);
                }
                action[QStringLiteral("quantize")] = quantize;
            }
            rewritten.append(action);
        }
        steps = std::move(rewritten);
        return true;
    });
}

void extractBindingVariable(const ProjectItem& node,
                            const VisitReferenceFn& visitor)
{
    if (const auto* mix = node.comp<VMixNode>()) {
        for (const auto& binding : mix->bindings.entries())
            emitItemRef(node, binding.guid, RefRole::BindingVariable, binding.variable, visitor);
    }
}

void extractSelectionMember(const ProjectItem& node,
                            const VisitReferenceFn& visitor)
{
    const auto* selection = node.comp<VSelection>();
    if (!selection) return;
    for (const auto* table : selection->selections.tables()) {
        for (const auto& entry : table->entries)
            emitItemRef(node, {}, RefRole::SelectionMember, entry.childGuid, visitor);
        for (const auto& row : table->matchRows)
            emitItemRef(node, {}, RefRole::SelectionMember, row.target, visitor);
    }
    for (const auto& rule : selection->transitions.rules) {
        for (const auto* endpoint : {&rule.source, &rule.target})
            if (endpoint->isChild()) emitItemRef(node, {}, RefRole::SelectionMember, endpoint->child, visitor);
    }
}

void extractMixingMember(const ProjectItem& node,
                         const VisitReferenceFn& visitor)
{
    const auto* selection = node.comp<VSelection>();
    if (!selection) return;
    for (const auto& axisGuid : selection->selections.matchAxes)
        emitItemRef(node, {}, RefRole::MixingMember, axisGuid, visitor);
    for (const auto& axis : selection->selections.blendAxes)
        emitItemRef(node, axis.guid, RefRole::MixingMember, axis.variable, visitor);
}

void extractClipTarget(const ProjectItem& node,
                       const VisitReferenceFn& visitor)
{
    if (const auto* timeline = node.comp<VTrack>()) {
        for (const auto& clip : timeline->clips.items)
            emitItemRef(node, clip.clipGuid, RefRole::ClipTarget, clip.targetGuid, visitor);
    }
}

void extractLabel(const ProjectItem& node,
                  const VisitReferenceFn& visitor)
{
    const auto* selection = node.comp<VSelection>();
    if (!selection) return;
    for (const auto* table : selection->selections.tables()) {
        for (const auto& row : table->matchRows) {
            for (const auto& [axisGuid, cell] : row.cells) {
                if (!cell.labelId.isNull())
                    emitItemRef(node, {}, RefRole::Label, axisGuid, visitor);
            }
        }
    }
}

constexpr std::array<RefFieldSpec, 15> kRefFieldSpecs{{
    {RefRole::Parent,            "parent",             ProjectItem::Type::None,        &extractParent,            &rewriteParentRefJson,         nullptr,                     nullptr,                    nullptr},
    {RefRole::OutputBus,         "output_bus",         ProjectItem::Type::Bus,         &extractOutputBus,         &rewriteOutputBusJson,         &scrubOutputBusFieldGroup,   &scrubOutputBusItem,        &restoreOutputBusLog},
    {RefRole::Send,              "send",               ProjectItem::Type::Bus,         &extractSend,              &rewriteSendJson,              &scrubSendFieldGroup,        &scrubSendItem,             &restoreBusRoutesLog},
    {RefRole::Sidechain,         "sidechain",          ProjectItem::Type::Bus,         &extractSidechain,         &rewriteSidechainJson,         &scrubSidechainFieldGroup,   &scrubSidechainItem,        nullptr},
    {RefRole::Effect,            "effect",             ProjectItem::Type::Effect,      &extractEffect,            &rewriteEffectJson,            &scrubEffectFieldGroup,      &scrubEffectItem,           &restoreEffectLog},
    {RefRole::Attenuation,       "attenuation",        ProjectItem::Type::Attenuation, &extractAttenuation,       &rewriteAttenuationJson,       &scrubAttenuationFieldGroup, nullptr,                    nullptr},
    {RefRole::Conversion,        "conversion",         ProjectItem::Type::Conversion,  &extractConversion,        nullptr,                       &scrubConversionFieldGroup,  nullptr,                    nullptr},
    {RefRole::ActionTarget,      "action_target",      ProjectItem::Type::None,        &extractActionTarget,      &rewriteActionTargetJson,      nullptr,                     &scrubActionTargetItem,     &restoreActionTargetLog},
    {RefRole::ActionVariable,    "action_variable",    ProjectItem::Type::Variable,    &extractActionVariable,    &rewriteActionVariableJson,    nullptr,                     &scrubActionVariableItem,   nullptr},
    {RefRole::QuantizeReference, "quantize_reference", ProjectItem::Type::None,        &extractQuantizeReference, &rewriteQuantizeReferenceJson, nullptr,                     &scrubQuantizeReferenceItem,&restoreQuantizeReferenceLog},
    {RefRole::BindingVariable,   "binding_variable",   ProjectItem::Type::Variable,    &extractBindingVariable,   nullptr,                       nullptr,                     &scrubBindingVariableItem,  &restoreBindingVariableLog},
    {RefRole::SelectionMember,   "selection_member",   ProjectItem::Type::None,        &extractSelectionMember,   nullptr,                       nullptr,                     &scrubSelectionMemberItem,  &restoreSelectionAndTransitionLog},
    {RefRole::MixingMember,      "mixing_member",      ProjectItem::Type::Variable,    &extractMixingMember,      nullptr,                       nullptr,                     &scrubMixingMemberItem,     nullptr},
    {RefRole::ClipTarget,        "clip_target",        ProjectItem::Type::None,        &extractClipTarget,        nullptr,                       nullptr,                     nullptr,                    &restoreClipTargetLog},
    {RefRole::Label,             "label",              ProjectItem::Type::Variable,    &extractLabel,             nullptr,                       nullptr,                     &scrubLabelItem,            nullptr},
}};

const std::vector<ProjectFileBinding>* bucketFor(const ProjectData& project,
                                                 ItemTypeCatalog::Bucket bucket)
{
    switch (bucket) {
    case ItemTypeCatalog::Bucket::Layers:       return &project.layers();
    case ItemTypeCatalog::Bucket::Busses:       return &project.busses();
    case ItemTypeCatalog::Bucket::Actions:      return &project.actions();
    case ItemTypeCatalog::Bucket::Variables:    return &project.variables();
    case ItemTypeCatalog::Bucket::Attenuations: return &project.attenuationItems();
    case ItemTypeCatalog::Bucket::Effects:      return &project.effectItems();
    case ItemTypeCatalog::Bucket::Conversions:  return &project.conversionItems();
    case ItemTypeCatalog::Bucket::None:         return nullptr;
    }
    return nullptr;
}

}

const char* refRoleName(RefRole role)
{
    const auto idx = static_cast<size_t>(role);
    if (idx < kRefFieldSpecs.size())
        return kRefFieldSpecs[idx].name;
    return "";
}

std::optional<RefRole> parseRefRole(QStringView name)
{
    for (const auto& spec : kRefFieldSpecs) {
        if (name == QLatin1StringView(spec.name))
            return spec.role;
    }
    return std::nullopt;
}

std::span<const RefFieldSpec> refFieldSpecs()
{
    return kRefFieldSpecs;
}

ObjectRegistry::ObjectRegistry(ProjectData* project)
    : project_(project)
    , instanceId_(nextRegistryInstanceId())
{
}

ObjectRegistry::~ObjectRegistry()
{
    clear();
}

ObjectRegistry::ObjectRegistry(ObjectRegistry&& other) noexcept
    : project_(other.project_)
    , entries_(std::move(other.entries_))
    , itemsByType_(std::move(other.itemsByType_))
    , typePositions_(std::move(other.typePositions_))
    , callableNames_(std::move(other.callableNames_))
    , ownedSubobjects_(std::move(other.ownedSubobjects_))
    , rootBindingIndices_(std::move(other.rootBindingIndices_))
    , rootsByName_(std::move(other.rootsByName_))
    , forwardRefs_(std::move(other.forwardRefs_))
    , reverseRefs_(std::move(other.reverseRefs_))
    , mediaFrom_(std::move(other.mediaFrom_))
    , mediaOwners_(std::move(other.mediaOwners_))
    , mediaRevision_(other.mediaRevision_)
    , instanceId_(other.instanceId_)
{
    other.project_ = nullptr;
    other.mediaRevision_ = 0;
    other.instanceId_ = nextRegistryInstanceId();
    restartJournal(other.revision_);
    for (auto it = entries_.cbegin(); it != entries_.cend(); ++it) {
        if (it->kind == ObjectKind::Item && it->item && it->item->ownerRegistry_ == &other)
            it->item->ownerRegistry_ = this;
    }
}

ObjectRegistry& ObjectRegistry::operator=(ObjectRegistry&& other) noexcept
{
    if (this == &other) return *this;
    clear();
    project_ = other.project_;
    entries_ = std::move(other.entries_);
    itemsByType_ = std::move(other.itemsByType_);
    typePositions_ = std::move(other.typePositions_);
    callableNames_ = std::move(other.callableNames_);
    ownedSubobjects_ = std::move(other.ownedSubobjects_);
    rootBindingIndices_ = std::move(other.rootBindingIndices_);
    rootsByName_ = std::move(other.rootsByName_);
    forwardRefs_ = std::move(other.forwardRefs_);
    reverseRefs_ = std::move(other.reverseRefs_);
    mediaFrom_ = std::move(other.mediaFrom_);
    mediaOwners_ = std::move(other.mediaOwners_);
    mediaRevision_ = other.mediaRevision_;
    instanceId_ = other.instanceId_;
    other.project_ = nullptr;
    other.mediaRevision_ = 0;
    other.instanceId_ = nextRegistryInstanceId();
    restartJournal(other.revision_);
    for (auto it = entries_.cbegin(); it != entries_.cend(); ++it) {
        if (it->kind == ObjectKind::Item && it->item && it->item->ownerRegistry_ == &other)
            it->item->ownerRegistry_ = this;
    }
    return *this;
}

void ObjectRegistry::bindProject(ProjectData* project)
{
    project_ = project;
}

std::vector<ProjectFileBinding>* ObjectRegistry::mutableBucket(ItemTypeCatalog::Bucket bucket) const
{
    if (!project_) return nullptr;
    switch (bucket) {
    case ItemTypeCatalog::Bucket::Layers:       return &project_->layers_;
    case ItemTypeCatalog::Bucket::Busses:       return &project_->busses_;
    case ItemTypeCatalog::Bucket::Actions:      return &project_->actions_;
    case ItemTypeCatalog::Bucket::Variables:    return &project_->variables_;
    case ItemTypeCatalog::Bucket::Attenuations: return &project_->attenuationItems_;
    case ItemTypeCatalog::Bucket::Effects:      return &project_->effectItems_;
    case ItemTypeCatalog::Bucket::Conversions:  return &project_->conversionItems_;
    case ItemTypeCatalog::Bucket::None:         return nullptr;
    }
    return nullptr;
}

size_t ObjectRegistry::typeIndex(ProjectItem::Type type)
{
    return static_cast<size_t>(type);
}

bool ObjectRegistry::isCallableType(ProjectItem::Type type)
{
    return type == ProjectItem::Type::Action || type == ProjectItem::Type::Variable;
}

QString ObjectRegistry::callableKey(ProjectItem::Type type, const QString& name)
{
    return ItemTypeCatalog::canonicalName(type) + QChar('\0') + name;
}

ProjectItem* ObjectRegistry::item(const QUuid& guid) const
{
    if (guid.isNull()) return nullptr;
    const auto it = entries_.constFind(guid);
    if (it == entries_.cend() || it->kind != ObjectKind::Item) return nullptr;
    return it->item;
}

const ObjectEntry* ObjectRegistry::entry(const QUuid& guid) const
{
    if (guid.isNull()) return nullptr;
    const auto it = entries_.constFind(guid);
    return it == entries_.cend() ? nullptr : &it.value();
}

bool ObjectRegistry::subobjectIdsAvailable(const QList<QUuid>& guids, const QUuid& owner,
                                           ObjectKind kind) const
{
    return std::ranges::all_of(guids, [&](const QUuid& guid) {
        const ObjectEntry* found = entry(guid);
        return !found || (found->kind == kind && found->owner == owner);
    });
}

const std::vector<ProjectItem*>& ObjectRegistry::itemsOfType(ProjectItem::Type type) const
{
    const size_t idx = typeIndex(type);
    if (idx >= kTypeCount) return kEmptyItems;
    return itemsByType_[idx];
}

ProjectItem* ObjectRegistry::callable(ProjectItem::Type type, const QString& name) const
{
    if (!isCallableType(type) || name.isEmpty()) return nullptr;
    const auto it = callableNames_.constFind(callableKey(type, name));
    if (it == callableNames_.cend()) return nullptr;
    return item(it.value());
}

const std::vector<ObjectReference>& ObjectRegistry::referencesFrom(const QUuid& guid) const
{
    if (guid.isNull()) return kEmptyReferences;
    const auto it = forwardRefs_.constFind(guid);
    return it == forwardRefs_.cend() ? kEmptyReferences : it->refs;
}

const std::vector<ObjectReference>& ObjectRegistry::referencesTo(const QUuid& guid) const
{
    if (guid.isNull()) return kEmptyReferences;
    const auto it = reverseRefs_.constFind(guid);
    return it == reverseRefs_.cend() ? kEmptyReferences : it->refs;
}

const std::vector<uint32_t>& ObjectRegistry::mediaReferencesFrom(const QUuid& guid) const
{
    if (guid.isNull()) return kEmptySourceIds;
    const auto it = mediaFrom_.constFind(guid);
    return it == mediaFrom_.cend() ? kEmptySourceIds : it.value();
}

const std::vector<QUuid>& ObjectRegistry::mediaOwners(uint32_t sourceId) const
{
    if (sourceId == 0) return kEmptyOwners;
    const auto it = mediaOwners_.constFind(sourceId);
    return it == mediaOwners_.cend() ? kEmptyOwners : it.value();
}

bool ObjectRegistry::isMediaReferenced(uint32_t sourceId) const
{
    return sourceId != 0 && mediaOwners_.contains(sourceId);
}

QString ObjectRegistry::path(const QUuid& guid) const
{
    const ObjectEntry* found = entry(guid);
    const ProjectItem* item = found ? found->item : nullptr;
    if (!item || !project_) return {};
    return project_->itemPath(item);
}

ResolveResult ObjectRegistry::resolve(QStringView reference) const
{
    QString text = reference.trimmed().toString();
    if (text.size() >= 2 && text.front() == QLatin1Char('{') && text.back() == QLatin1Char('}'))
        text = text.mid(1, text.size() - 2);
    if (text.isEmpty())
        return {{}, CommandError::kInvalidReference};

    if (text.contains(QLatin1Char('/'))) {
        const QStringList segments = text.split(QLatin1Char('/'));
        QVector<QUuid> matches;
        for (qsizetype rootIndex = 1; rootIndex < segments.size(); ++rootIndex) {
            const auto roots = rootsByName_.constFind(segments[rootIndex]);
            if (roots == rootsByName_.cend()) continue;
            const QString prefix = segments.first(rootIndex).join(QLatin1Char('/'));
            for (const QUuid& rootGuid : *roots) {
                const ProjectItem* root = item(rootGuid);
                if (root && project_ && project_->rootPathPrefix(root) == prefix)
                    collectPathMatches(root, segments, rootIndex + 1, matches);
            }
        }
        if (matches.isEmpty()) return {{}, CommandError::kObjectNotFound};
        if (matches.size() > 1) return {{}, CommandError::kAmbiguousReference};
        return {matches.front(), {}};
    }

    const int colon = text.indexOf(QLatin1Char(':'));
    if (colon >= 0) {
        const QString typeName = text.left(colon);
        const QString name = text.mid(colon + 1);
        ProjectItem::Type type = ProjectItem::Type::None;
        if (typeName == QLatin1String("Action")) type = ProjectItem::Type::Action;
        else if (typeName == QLatin1String("Variable")) type = ProjectItem::Type::Variable;
        else return {{}, CommandError::kInvalidReference};
        if (name.isEmpty()) return {{}, CommandError::kInvalidReference};
        const ProjectItem* item = callable(type, name);
        if (!item) return {{}, CommandError::kObjectNotFound};
        return {item->guid(), {}};
    }

    const QUuid guid = QUuid::fromString(text);
    if (guid.isNull() || text.compare(guid.toString(QUuid::WithoutBraces), Qt::CaseInsensitive) != 0)
        return {{}, CommandError::kInvalidReference};
    if (!entry(guid)) return {{}, CommandError::kObjectNotFound};
    return {guid, {}};
}

QString ObjectRegistry::displayName(const QUuid& guid) const
{
    const ObjectEntry* found = entry(guid);
    if (!found || !found->item) return {};
    const ProjectItem* owner = found->item;
    switch (found->kind) {
    case ObjectKind::Item:
        return owner->name();
    case ObjectKind::Binding:
        if (const auto* mix = owner->comp<VMixNode>()) {
            for (const auto& binding : mix->bindings.entries()) {
                if (binding.guid == guid)
                    return owner->name() + QStringLiteral(" / ") + BindingSemantics::addressKey(binding.address);
            }
        }
        return owner->name();
    case ObjectKind::Effect:
        if (const auto* mix = owner->comp<VMixNode>()) {
            QString foundLabel;
            const auto findEffect = [&](const EffectChainLedger& effects, FieldGroupScope) {
                if (!foundLabel.isEmpty()) return;
                for (const auto& effect : effects.entries()) {
                    if (effect.guid != guid) continue;
                    const ProjectItem* target = item(effect.effectGuid);
                    foundLabel = effect.mode == EffectMode::Custom
                        ? EffectChainSemantics::displayName(effect.custom.type)
                        : target ? target->name() : effect.effectGuid.toString(QUuid::WithoutBraces);
                    return;
                }
            };
            findEffect(mix->effects, {});
            for (const auto& [platform, effects] : mix->effectPlatforms)
                findEffect(effects, {});
            VisitAuthoredEffectChains(owner->fieldGroups, findEffect);
            if (!foundLabel.isEmpty())
                return owner->name() + QStringLiteral(" / ") + foundLabel;
        }
        return owner->name();
    case ObjectKind::Clip:
        if (const auto* timeline = owner->comp<VTrack>()) {
            for (const auto& clip : timeline->clips.items) {
                if (clip.clipGuid == guid) {
                    const ProjectItem* target = item(clip.targetGuid);
                    return owner->name() + QStringLiteral(" / ")
                        + (target ? target->name() : clip.targetGuid.toString(QUuid::WithoutBraces));
                }
            }
        }
        return owner->name();
    case ObjectKind::Marker:
        if (const auto* markers = markersOf(*owner)) {
            for (const auto& marker : markers->items) {
                if (marker.markerGuid == guid)
                    return owner->name() + QStringLiteral(" / ") + marker.name;
            }
        }
        return owner->name();
    }
    return owner->name();
}

void ObjectRegistry::clear()
{
    for (auto it = entries_.cbegin(); it != entries_.cend(); ++it) {
        if (it->kind == ObjectKind::Item && it->item && it->item->ownerRegistry_ == this)
            it->item->ownerRegistry_ = nullptr;
    }
    entries_.clear();
    for (auto& list : itemsByType_) list.clear();
    typePositions_.clear();
    callableNames_.clear();
    ownedSubobjects_.clear();
    rootBindingIndices_.clear();
    rootsByName_.clear();
    forwardRefs_.clear();
    reverseRefs_.clear();
    mediaRevision_ += static_cast<quint64>(mediaOwners_.size());
    mediaFrom_.clear();
    mediaOwners_.clear();
    restartJournal(revision_);
}

bool ObjectChanges::empty() const
{
    return complete && !project && !folders && !projection && created.isEmpty() && removed.isEmpty()
        && moved.isEmpty() && renamed.isEmpty() && touched.isEmpty();
}

bool ObjectChanges::structural() const
{
    return !complete || project || folders || !created.isEmpty() || !removed.isEmpty()
        || !moved.isEmpty() || !renamed.isEmpty();
}

ObjectRegistry::ChangeCapture::ChangeCapture(ObjectRegistry& registry, ObjectChanges& target)
    : registry_(&registry)
    , previous_(registry.changeCapture_)
{
    target.fromRevision = registry.revision_;
    registry.changeCapture_ = &target;
}

ObjectRegistry::ChangeCapture::~ChangeCapture()
{
    if (!registry_) return;
    if (registry_->changeCapture_)
        registry_->changeCapture_->toRevision = registry_->revision_;
    registry_->changeCapture_ = previous_;
}

void ObjectRegistry::applyRecord(ObjectChanges& changes, ChangeKind kind, const QUuid& guid)
{
    switch (kind) {
    case ChangeKind::Created: changes.created.insert(guid); break;
    case ChangeKind::Removed: changes.removed.insert(guid); break;
    case ChangeKind::Moved: changes.moved.insert(guid); break;
    case ChangeKind::Renamed: changes.renamed.insert(guid); break;
    case ChangeKind::Touched: changes.touched.insert(guid); break;
    case ChangeKind::Project: changes.project = true; break;
    case ChangeKind::Folders: changes.folders = true; break;
    case ChangeKind::Projection: changes.projection = true; break;
    }
}

void ObjectRegistry::beginChange()
{
    ++revision_;
}

void ObjectRegistry::record(ChangeKind kind, const QUuid& guid)
{
    if (guid.isNull() && kind != ChangeKind::Project && kind != ChangeKind::Folders
        && kind != ChangeKind::Projection) return;
    if (changeCapture_) applyRecord(*changeCapture_, kind, guid);
    journal_.push_back({revision_, kind, guid});
    while (journal_.size() > kJournalCapacity) {
        horizon_ = journal_.front().revision;
        journal_.pop_front();
    }
}

void ObjectRegistry::recordSubtree(ChangeKind kind, const ProjectItem* root)
{
    if (!root) return;
    record(kind, root->guid_);
    for (const auto& child : root->children_)
        recordSubtree(kind, child.get());
}

void ObjectRegistry::restartJournal(quint64 floor)
{
    revision_ = std::max(revision_, floor) + 1;
    horizon_ = revision_;
    journal_.clear();
    if (changeCapture_) changeCapture_->complete = false;
}

void ObjectRegistry::touchProject()
{
    beginChange();
    record(ChangeKind::Project, {});
}

void ObjectRegistry::touchProjection()
{
    beginChange();
    record(ChangeKind::Projection, {});
}

void ObjectRegistry::touchFolders(const QSet<QUuid>& movedRoots)
{
    beginChange();
    record(ChangeKind::Folders, {});
    for (const QUuid& guid : movedRoots) record(ChangeKind::Moved, guid);
}

void ObjectRegistry::touchAll()
{
    restartJournal(revision_);
}

ObjectChanges ObjectRegistry::changesSince(quint64 revision) const
{
    ObjectChanges changes;
    changes.fromRevision = revision;
    changes.toRevision = revision_;
    if (revision < horizon_ || revision > revision_) {
        changes.complete = false;
        return changes;
    }
    const auto first = std::upper_bound(journal_.cbegin(), journal_.cend(), revision,
        [](quint64 value, const JournalEntry& entry) { return value < entry.revision; });
    for (auto it = first; it != journal_.cend(); ++it)
        applyRecord(changes, it->kind, it->guid);
    return changes;
}

void ObjectRegistry::updateBucketIndices(const std::vector<ProjectFileBinding>& bucket,
                                         size_t fromIndex)
{
    for (size_t i = fromIndex; i < bucket.size(); ++i) {
        if (bucket[i].rootItem && !bucket[i].rootItem->guid().isNull()) {
            rootBindingIndices_.insert(bucket[i].rootItem->guid(), i);
            indexRootName(bucket[i].rootItem.get());
        }
    }
}

void ObjectRegistry::indexRootName(const ProjectItem* root)
{
    auto& roots = rootsByName_[root->name_];
    if (!roots.contains(root->guid_)) roots.append(root->guid_);
}

void ObjectRegistry::unindexRootName(const ProjectItem* root)
{
    const auto it = rootsByName_.find(root->name_);
    if (it == rootsByName_.end()) return;
    it->removeOne(root->guid_);
    if (it->isEmpty()) rootsByName_.erase(it);
}

void ObjectRegistry::collectPathMatches(const ProjectItem* node, const QStringList& segments,
                                        qsizetype index, QVector<QUuid>& matches) const
{
    if (index == segments.size()) {
        if (node->type != ProjectItem::Type::None) matches.append(node->guid_);
        return;
    }
    for (const auto& child : node->children_)
        if (child && child->name_ == segments[index])
            collectPathMatches(child.get(), segments, index + 1, matches);
}

bool ObjectRegistry::canRegisterSubtree(const ProjectItem* root) const
{
    if (!root) return false;
    QSet<QUuid> localGuids;
    QSet<QString> localCallables;
    std::function<bool(const ProjectItem*)> check = [&](const ProjectItem* node) -> bool {
        if (!node) return false;
        const QUuid guid = node->guid();
        if (guid.isNull() || runtimeObjectId(guid) == harken::studio::types::kMasterBusObjectId)
            return false;
        if (entries_.contains(guid) || localGuids.contains(guid))
            return false;
        if (node->ownerRegistry_ != nullptr && node->ownerRegistry_ != this)
            return false;
        localGuids.insert(guid);
        if (isCallableType(node->type) && !node->name().isEmpty()) {
            const QString key = callableKey(node->type, node->name());
            if (callableNames_.contains(key) || localCallables.contains(key))
                return false;
            localCallables.insert(key);
        }
        for (const auto& child : node->children()) {
            if (!check(child.get())) return false;
        }
        return true;
    };
    return check(root);
}

std::shared_ptr<ProjectItem> ObjectRegistry::create(ProjectItem::Type type, const QString& name,
                                                    const QUuid& guid)
{
    const QUuid targetGuid = guid.isNull() ? QUuid::createUuid() : guid;
    if (runtimeObjectId(targetGuid) == harken::studio::types::kMasterBusObjectId)
        return nullptr;
    if (entries_.contains(targetGuid))
        return nullptr;
    auto created = std::make_shared<ProjectItem>(name, type);
    created->guid_ = targetGuid;
    created->parent_ = nullptr;
    created->attachDefaultComponents();
    return created;
}

bool ObjectRegistry::attach(std::shared_ptr<ProjectItem> child, const QUuid& parentGuid, int index)
{
    ProjectItem* parent = item(parentGuid);
    if (!child || !parent || child->parent_ != nullptr) return false;
    if (!canRegisterSubtree(child.get())) return false;
    const int count = static_cast<int>(parent->children_.size());
    const int insertAt = (index >= 0 && index <= count) ? index : count;
    child->parent_ = parent;
    parent->children_.insert(parent->children_.begin() + insertAt, child);
    registerSubtree(child.get());
    beginChange();
    recordSubtree(ChangeKind::Created, child.get());
    record(ChangeKind::Touched, parentGuid);
    return true;
}

bool ObjectRegistry::attachRoot(std::shared_ptr<ProjectItem> root, ItemTypeCatalog::Bucket bucket,
                                PhysicalFolder* folder, int index)
{
    auto* targetBucket = mutableBucket(bucket);
    if (!targetBucket || !root || root->parent_ != nullptr) return false;
    if (!canRegisterSubtree(root.get())) return false;
    const int count = static_cast<int>(targetBucket->size());
    const int insertAt = (index >= 0 && index <= count) ? index : count;
    ProjectFileBinding binding;
    binding.parentFolder = ItemTypeCatalog::folderNameOf(bucket);
    binding.rootItem = root;
    targetBucket->insert(targetBucket->begin() + insertAt, std::move(binding));
    if (project_) {
        const QString existingPath = project_->objectFilePath(root.get());
        if (folder != nullptr || existingPath.isEmpty())
            project_->setObjectFileLocation(root.get(), folder, existingPath);
    }
    registerSubtree(root.get());
    updateBucketIndices(*targetBucket, static_cast<size_t>(insertAt));
    beginChange();
    recordSubtree(ChangeKind::Created, root.get());
    return true;
}

bool ObjectRegistry::move(const QUuid& guid, const QUuid& newParentGuid, int index)
{
    ProjectItem* node = item(guid);
    ProjectItem* newParent = item(newParentGuid);
    if (!node || !newParent) return false;
    for (const ProjectItem* ancestor = newParent; ancestor; ancestor = ancestor->parent_) {
        if (ancestor == node) return false;
    }

    std::shared_ptr<ProjectItem> owned;
    ProjectItem* oldParent = node->parent_;
    if (oldParent) {
        auto& siblings = oldParent->children_;
        const auto it = std::find_if(siblings.begin(), siblings.end(),
                                     [node](const std::shared_ptr<ProjectItem>& ptr) {
                                         return ptr.get() == node;
                                     });
        if (it == siblings.end()) return false;
        const int oldIndex = static_cast<int>(std::distance(siblings.begin(), it));
        owned = std::move(*it);
        siblings.erase(it);
        if (oldParent == newParent && index > oldIndex)
            --index;
    } else {
        auto* bucket = mutableBucket(ItemTypeCatalog::bucketOf(node->type));
        if (!bucket) return false;
        size_t foundIndex = bucket->size();
        if (const auto cached = rootBindingIndex(guid)) {
            if (*cached < bucket->size() && (*bucket)[*cached].rootItem.get() == node)
                foundIndex = *cached;
        }
        if (foundIndex == bucket->size()) {
            for (size_t i = 0; i < bucket->size(); ++i) {
                if ((*bucket)[i].rootItem.get() == node) {
                    foundIndex = i;
                    break;
                }
            }
        }
        if (foundIndex == bucket->size()) return false;
        owned = std::move((*bucket)[foundIndex].rootItem);
        bucket->erase(bucket->begin() + static_cast<std::ptrdiff_t>(foundIndex));
        unindexRootName(node);
        rootBindingIndices_.remove(guid);
        updateBucketIndices(*bucket, foundIndex);
    }

    const int count = static_cast<int>(newParent->children_.size());
    const int insertAt = (index >= 0 && index <= count) ? index : count;
    owned->parent_ = newParent;
    newParent->children_.insert(newParent->children_.begin() + insertAt, std::move(owned));
    refreshReferencesUnchecked(node);
    beginChange();
    record(ChangeKind::Moved, guid);
    if (oldParent) record(ChangeKind::Touched, oldParent->guid_);
    record(ChangeKind::Touched, newParentGuid);
    return true;
}

bool ObjectRegistry::rename(const QUuid& guid, const QString& name)
{
    ProjectItem* node = item(guid);
    if (!node) return false;
    if (node->name_ == name) return true;
    if (isCallableType(node->type)) {
        if (!name.isEmpty()) {
            const QString newKey = callableKey(node->type, name);
            const auto existing = callableNames_.constFind(newKey);
            if (existing != callableNames_.cend() && existing.value() != guid)
                return false;
        }
        if (!node->name_.isEmpty()) {
            const QString oldKey = callableKey(node->type, node->name_);
            const auto oldIt = callableNames_.constFind(oldKey);
            if (oldIt != callableNames_.cend() && oldIt.value() == guid)
                callableNames_.erase(oldIt);
        }
        if (!name.isEmpty())
            callableNames_.insert(callableKey(node->type, name), guid);
    }
    const bool root = rootBindingIndices_.contains(guid);
    if (root) unindexRootName(node);
    node->name_ = name;
    if (root) indexRootName(node);
    beginChange();
    record(ChangeKind::Renamed, guid);
    return true;
}

std::shared_ptr<ProjectItem> ObjectRegistry::detach(const QUuid& guid)
{
    ProjectItem* node = item(guid);
    if (!node) return nullptr;

    std::shared_ptr<ProjectItem> owned;
    QUuid parentGuid;
    if (ProjectItem* parent = node->parent_) {
        auto& siblings = parent->children_;
        const auto it = std::find_if(siblings.begin(), siblings.end(),
                                     [node](const std::shared_ptr<ProjectItem>& ptr) {
                                         return ptr.get() == node;
                                     });
        if (it == siblings.end()) return nullptr;
        owned = std::move(*it);
        siblings.erase(it);
        owned->parent_ = nullptr;
        parentGuid = parent->guid_;
    } else {
        std::vector<ProjectFileBinding>* bucket = mutableBucket(ItemTypeCatalog::bucketOf(node->type));
        size_t foundIndex = 0;
        auto findInBucket = [&](std::vector<ProjectFileBinding>* candidate) -> bool {
            if (!candidate) return false;
            if (const auto cached = rootBindingIndex(guid)) {
                if (*cached < candidate->size() && (*candidate)[*cached].rootItem.get() == node) {
                    bucket = candidate;
                    foundIndex = *cached;
                    return true;
                }
            }
            for (size_t i = 0; i < candidate->size(); ++i) {
                if ((*candidate)[i].rootItem.get() == node) {
                    bucket = candidate;
                    foundIndex = i;
                    return true;
                }
            }
            return false;
        };
        bool found = findInBucket(bucket);
        if (!found && node->type == ProjectItem::Type::None) {
            for (const ItemTypeCatalog::Bucket candidateBucket : ItemTypeCatalog::allBuckets()) {
                if (findInBucket(mutableBucket(candidateBucket))) {
                    found = true;
                    break;
                }
            }
        }
        if (!found || !bucket) return nullptr;
        owned = std::move((*bucket)[foundIndex].rootItem);
        bucket->erase(bucket->begin() + static_cast<std::ptrdiff_t>(foundIndex));
        unindexRootName(node);
        rootBindingIndices_.remove(guid);
        updateBucketIndices(*bucket, foundIndex);
    }

    unregisterSubtree(owned.get());
    beginChange();
    recordSubtree(ChangeKind::Removed, owned.get());
    record(ChangeKind::Touched, parentGuid);
    return owned;
}

bool ObjectRegistry::reorderChildren(
    const QUuid& parentGuid,
    const std::vector<std::shared_ptr<ProjectItem>>& orderedChildren)
{
    ProjectItem* parent = item(parentGuid);
    if (!parent || parent->children_.size() != orderedChildren.size()) return false;
    std::vector<ProjectItem*> remaining;
    remaining.reserve(parent->children_.size());
    for (const auto& child : parent->children_)
        remaining.push_back(child.get());
    for (const auto& child : orderedChildren) {
        if (!child || child->parent_ != parent) return false;
        const auto it = std::find(remaining.begin(), remaining.end(), child.get());
        if (it == remaining.end()) return false;
        remaining.erase(it);
    }
    if (!remaining.empty()) return false;
    const auto previous = std::exchange(parent->children_, orderedChildren);
    beginChange();
    record(ChangeKind::Touched, parentGuid);
    for (size_t i = 0; i < orderedChildren.size(); ++i)
        if (orderedChildren[i] != previous[i]) record(ChangeKind::Moved, orderedChildren[i]->guid_);
    return true;
}

void ProjectItem::touch()
{
    if (ownerRegistry_) ownerRegistry_->touch(guid_);
}

bool ObjectRegistry::touchUnchecked(const QUuid& guid)
{
    ProjectItem* node = item(guid);
    if (!node) return false;
    unregisterSubobjects(guid);
    registerSubobjectsUnchecked(node);
    refreshReferencesUnchecked(node);
    return true;
}

void ObjectRegistry::touch(const QUuid& guid)
{
    if (!item(guid)) return;
    beginChange();
    touchUnchecked(guid);
    record(ChangeKind::Touched, guid);
}

void ObjectRegistry::touch(const QSet<QUuid>& guids)
{
    bool started = false;
    for (const QUuid& guid : guids) {
        if (!item(guid)) continue;
        if (!started) {
            beginChange();
            started = true;
        }
        touchUnchecked(guid);
        record(ChangeKind::Touched, guid);
    }
}

void ObjectRegistry::forEachItemReference(
    const ProjectItem& node,
    const std::function<void(const ObjectReference&)>& visitor)
{
    if (node.guid_.isNull() || !visitor) return;
    for (const RefFieldSpec& spec : kRefFieldSpecs) {
        if (spec.extract)
            spec.extract(node, visitor);
    }
}

bool ObjectRegistry::isRegisteredItem(const ProjectItem* node) const
{
    if (!node || node->guid_.isNull()) return false;
    const auto it = entries_.constFind(node->guid_);
    return it != entries_.cend() && it->kind == ObjectKind::Item && it->item == node;
}

bool ObjectRegistry::appendLoadedRoot(std::shared_ptr<ProjectItem> root,
                                      ItemTypeCatalog::Bucket bucket)
{
    auto* targetBucket = mutableBucket(bucket);
    if (!targetBucket || !root) return false;
    root->parent_ = nullptr;
    ProjectFileBinding binding;
    binding.parentFolder = ItemTypeCatalog::folderNameOf(bucket);
    binding.rootItem = std::move(root);
    targetBucket->push_back(std::move(binding));
    return true;
}

void ObjectRegistry::clearBucket(ItemTypeCatalog::Bucket bucket)
{
    auto* targetBucket = mutableBucket(bucket);
    if (!targetBucket) return;
    for (const auto& binding : *targetBucket) {
        if (binding.rootItem) unregisterSubtree(binding.rootItem.get());
    }
    targetBucket->clear();
}

void ObjectRegistry::addTypeEntry(ProjectItem* item)
{
    if (!item || item->guid_.isNull()) return;
    const size_t idx = typeIndex(item->type);
    if (idx >= kTypeCount) return;
    auto& list = itemsByType_[idx];
    typePositions_.insert(item->guid_, list.size());
    list.push_back(item);
}

void ObjectRegistry::removeTypeEntry(const ProjectItem* item)
{
    if (!item || item->guid_.isNull()) return;
    const auto posIt = typePositions_.constFind(item->guid_);
    if (posIt == typePositions_.cend()) return;
    const size_t pos = posIt.value();
    const size_t idx = typeIndex(item->type);
    if (idx < kTypeCount) {
        auto& list = itemsByType_[idx];
        if (pos < list.size() && list[pos] == item) {
            const size_t last = list.size() - 1;
            if (pos != last) {
                ProjectItem* moved = list[last];
                list[pos] = moved;
                if (moved) typePositions_.insert(moved->guid_, pos);
            }
            list.pop_back();
        }
    }
    typePositions_.remove(item->guid_);
}

void ObjectRegistry::registerSubobjectsUnchecked(ProjectItem* item)
{
    if (!item || item->guid_.isNull()) return;
    QVector<QUuid> subobjects;
    const auto addSub = [&](const QUuid& guid, ObjectKind kind) {
        if (guid.isNull()) return;
        entries_.insert(guid, ObjectEntry{guid, kind, item, item->guid_});
        subobjects.push_back(guid);
    };
    if (const auto* mix = item->comp<VMixNode>()) {
        for (const auto& binding : mix->bindings.entries()) {
            if (binding.typed && !binding.guid.isNull())
                addSub(binding.guid, ObjectKind::Binding);
        }
        QSet<QUuid> effectGuids;
        const auto collectEffects = [&](const EffectChainLedger& effects, FieldGroupScope) {
            for (const auto& effect : effects.entries()) {
                if (!effect.typed || effect.guid.isNull() || effectGuids.contains(effect.guid))
                    continue;
                effectGuids.insert(effect.guid);
                addSub(effect.guid, ObjectKind::Effect);
            }
        };
        collectEffects(mix->effects, {});
        for (const auto& [platform, effects] : mix->effectPlatforms)
            collectEffects(effects, {});
        VisitAuthoredEffectChains(item->fieldGroups, collectEffects);
    }
    if (const auto* timeline = item->comp<VTrack>()) {
        for (const auto& clip : timeline->clips.items)
            addSub(clip.clipGuid, ObjectKind::Clip);
    }
    if (const auto* markers = markersOf(*item)) {
        for (const auto& marker : markers->items)
            addSub(marker.markerGuid, ObjectKind::Marker);
    }
    if (!subobjects.isEmpty())
        ownedSubobjects_.insert(item->guid_, std::move(subobjects));
}

void ObjectRegistry::unregisterSubobjects(const QUuid& ownerGuid)
{
    const auto it = ownedSubobjects_.find(ownerGuid);
    if (it == ownedSubobjects_.end()) return;
    for (const QUuid& subGuid : it.value()) {
        const auto entryIt = entries_.constFind(subGuid);
        if (entryIt != entries_.cend() && entryIt->owner == ownerGuid)
            entries_.erase(entryIt);
    }
    ownedSubobjects_.erase(it);
}

void ObjectRegistry::removeForwardReferences(const QUuid& sourceGuid)
{
    const auto fwdIt = forwardRefs_.find(sourceGuid);
    if (fwdIt == forwardRefs_.end()) return;
    ForwardRefBucket& fwd = fwdIt.value();
    for (size_t i = 0; i < fwd.refs.size(); ++i) {
        const QUuid target = fwd.refs[i].target;
        const size_t revIdx = fwd.reverseIndices[i];
        const auto revIt = reverseRefs_.find(target);
        if (revIt == reverseRefs_.end()) continue;
        ReverseRefBucket& rev = revIt.value();
        if (revIdx < rev.refs.size()) {
            const size_t last = rev.refs.size() - 1;
            if (revIdx != last) {
                const ObjectReference moved = rev.refs[last];
                const size_t movedFwdIdx = rev.forwardIndices[last];
                rev.refs[revIdx] = moved;
                rev.forwardIndices[revIdx] = movedFwdIdx;
                if (moved.source == sourceGuid) {
                    if (movedFwdIdx < fwd.reverseIndices.size())
                        fwd.reverseIndices[movedFwdIdx] = revIdx;
                } else {
                    const auto otherFwdIt = forwardRefs_.find(moved.source);
                    if (otherFwdIt != forwardRefs_.end()
                        && movedFwdIdx < otherFwdIt->reverseIndices.size()) {
                        otherFwdIt->reverseIndices[movedFwdIdx] = revIdx;
                    }
                }
            }
            rev.refs.pop_back();
            rev.forwardIndices.pop_back();
        }
        if (rev.refs.empty())
            reverseRefs_.erase(revIt);
    }
    forwardRefs_.erase(fwdIt);
}

void ObjectRegistry::setMediaReferences(const QUuid& guid, const std::vector<uint32_t>& sourceIds)
{
    if (guid.isNull()) return;
    const auto existing = mediaFrom_.constFind(guid);
    const bool had = existing != mediaFrom_.cend();
    if (had && existing.value() == sourceIds) return;
    if (!had && sourceIds.empty()) return;

    const std::vector<uint32_t> previous = had ? existing.value() : std::vector<uint32_t>{};
    QSet<uint32_t> affected;
    const auto collect = [&](const std::vector<uint32_t>& ids) {
        for (uint32_t id : ids)
            if (id != 0) affected.insert(id);
    };
    collect(previous);
    collect(sourceIds);

    QHash<uint32_t, bool> wasReferenced;
    wasReferenced.reserve(affected.size());
    for (uint32_t id : affected) {
        const auto it = mediaOwners_.constFind(id);
        wasReferenced.insert(id, it != mediaOwners_.cend() && !it.value().empty());
    }

    for (uint32_t id : previous) {
        if (id == 0) continue;
        const auto it = mediaOwners_.find(id);
        if (it == mediaOwners_.end()) continue;
        const auto pos = std::lower_bound(it.value().begin(), it.value().end(), guid);
        if (pos != it.value().end() && *pos == guid)
            it.value().erase(pos);
        if (it.value().empty())
            mediaOwners_.erase(it);
    }
    if (sourceIds.empty())
        mediaFrom_.remove(guid);
    else
        mediaFrom_.insert(guid, sourceIds);
    for (uint32_t id : sourceIds) {
        if (id == 0) continue;
        auto& owners = mediaOwners_[id];
        const auto pos = std::lower_bound(owners.begin(), owners.end(), guid);
        owners.insert(pos, guid);
    }

    for (uint32_t id : affected) {
        const auto it = mediaOwners_.constFind(id);
        const bool now = it != mediaOwners_.cend() && !it.value().empty();
        if (wasReferenced.value(id) != now)
            ++mediaRevision_;
    }
}

void ObjectRegistry::refreshReferencesUnchecked(const ProjectItem* node)
{
    if (!node || node->guid_.isNull()) return;
    std::vector<uint32_t> mediaIds;
    if (const auto* sound = node->type == ProjectItem::Type::Sound ? node->comp<VSound>() : nullptr)
        for (const auto* set : SoundSourceSemantics::sourceSets(sound->sources))
            for (const auto& source : set->entries)
                mediaIds.push_back(source.sourceId);
    setMediaReferences(node->guid_, mediaIds);

    std::vector<ObjectReference> extracted;
    forEachItemReference(
        *node,
        [&](const ObjectReference& ref) { extracted.push_back(ref); });
    const auto existing = forwardRefs_.constFind(node->guid_);
    if (existing != forwardRefs_.cend() && existing->refs == extracted)
        return;
    if (existing == forwardRefs_.cend() && extracted.empty())
        return;
    removeForwardReferences(node->guid_);
    if (extracted.empty()) return;
    ForwardRefBucket fwd;
    fwd.refs.reserve(extracted.size());
    fwd.reverseIndices.reserve(extracted.size());
    for (size_t i = 0; i < extracted.size(); ++i) {
        const ObjectReference& ref = extracted[i];
        ReverseRefBucket& rev = reverseRefs_[ref.target];
        const size_t revIdx = rev.refs.size();
        rev.refs.push_back(ref);
        rev.forwardIndices.push_back(i);
        fwd.refs.push_back(ref);
        fwd.reverseIndices.push_back(revIdx);
    }
    forwardRefs_.insert(node->guid_, std::move(fwd));
}

void ObjectRegistry::registerItemUnchecked(ProjectItem* item, bool extractRefs)
{
    if (!item || item->guid_.isNull()) return;
    const auto existing = entries_.constFind(item->guid_);
    if (existing != entries_.cend() && existing->kind == ObjectKind::Item) {
        if (existing->item == item) {
            refreshSubobjects(item);
            if (extractRefs) refreshReferencesUnchecked(item);
            return;
        }
        removeTypeEntry(existing->item);
    }
    entries_.insert(item->guid_, ObjectEntry{item->guid_, ObjectKind::Item, item, {}});
    if (project_ != nullptr)
        item->ownerRegistry_ = this;
    addTypeEntry(item);
    if (isCallableType(item->type) && !item->name_.isEmpty())
        callableNames_.insert(callableKey(item->type, item->name_), item->guid_);
    registerSubobjectsUnchecked(item);
    if (extractRefs)
        refreshReferencesUnchecked(item);
}

void ObjectRegistry::unregisterItemUnchecked(const ProjectItem* item)
{
    if (!item || item->guid_.isNull()) return;
    removeForwardReferences(item->guid_);
    setMediaReferences(item->guid_, {});
    unregisterSubobjects(item->guid_);
    const auto existing = entries_.constFind(item->guid_);
    if (existing != entries_.cend() && existing->kind == ObjectKind::Item
        && existing->item == item) {
        if (existing->item->ownerRegistry_ == this)
            existing->item->ownerRegistry_ = nullptr;
        entries_.erase(existing);
    }
    removeTypeEntry(item);
    if (isCallableType(item->type)) {
        const QString key = callableKey(item->type, item->name_);
        const auto callableIt = callableNames_.constFind(key);
        if (callableIt != callableNames_.cend() && callableIt.value() == item->guid_)
            callableNames_.erase(callableIt);
    }
    if (rootBindingIndices_.remove(item->guid_)) unindexRootName(item);
}

void ObjectRegistry::registerSubtree(ProjectItem* root)
{
    if (!root) return;
    std::vector<ProjectItem*> nodes;
    std::function<void(ProjectItem*)> collect = [&](ProjectItem* node) {
        if (!node) return;
        registerItemUnchecked(node, false);
        nodes.push_back(node);
        for (const auto& child : node->children_)
            collect(child.get());
    };
    collect(root);
    for (ProjectItem* node : nodes)
        refreshReferencesUnchecked(node);
}

void ObjectRegistry::unregisterSubtree(const ProjectItem* root)
{
    if (!root) return;
    for (const auto& child : root->children_)
        unregisterSubtree(child.get());
    unregisterItemUnchecked(root);
}

void ObjectRegistry::refreshSubobjects(ProjectItem* item)
{
    if (!item || item->guid_.isNull()) return;
    const auto existing = entries_.constFind(item->guid_);
    if (existing == entries_.cend() || existing->kind != ObjectKind::Item
        || existing->item != item) {
        return;
    }
    unregisterSubobjects(item->guid_);
    registerSubobjectsUnchecked(item);
}

void ObjectRegistry::setRootBindingIndex(const QUuid& guid, size_t index)
{
    if (!guid.isNull()) rootBindingIndices_.insert(guid, index);
}

void ObjectRegistry::removeRootBindingIndex(const QUuid& guid)
{
    if (!guid.isNull()) rootBindingIndices_.remove(guid);
}

std::optional<size_t> ObjectRegistry::rootBindingIndex(const QUuid& guid) const
{
    if (guid.isNull()) return std::nullopt;
    const auto it = rootBindingIndices_.constFind(guid);
    if (it == rootBindingIndices_.cend()) return std::nullopt;
    return it.value();
}

std::vector<size_t> ObjectRegistry::treeOrderKey(const ProjectItem& item) const
{
    std::vector<size_t> key;
    const ProjectItem* node = &item;
    while (const ProjectItem* parent = node->parent()) {
        const auto& siblings = parent->children();
        const auto it = std::find_if(siblings.begin(), siblings.end(),
                                     [node](const auto& child) { return child.get() == node; });
        key.push_back(static_cast<size_t>(it - siblings.begin()));
        node = parent;
    }
    const auto& buckets = ItemTypeCatalog::allBuckets();
    const auto bucket = std::find(buckets.begin(), buckets.end(), ItemTypeCatalog::bucketOf(node->type));
    key.push_back(rootBindingIndex(node->guid()).value_or(0));
    key.push_back(bucket == buckets.end() ? 0 : static_cast<size_t>(bucket - buckets.begin()) + 1);
    std::reverse(key.begin(), key.end());
    return key;
}

bool ObjectRegistry::loadFromProject(const ProjectData& project, QString* error,
                                     bool strictValidation, bool buildReferences)
{
    ObjectRegistry next(project_);
    qsizetype estimatedRoots = 0;
    for (const ItemTypeCatalog::Bucket bucket : ItemTypeCatalog::allBuckets()) {
        if (const auto* bindings = bucketFor(project, bucket))
            estimatedRoots += static_cast<qsizetype>(bindings->size());
    }
    if (estimatedRoots > 0) {
        next.entries_.reserve(estimatedRoots * 2);
        next.typePositions_.reserve(estimatedRoots * 2);
        next.rootBindingIndices_.reserve(estimatedRoots);
        if (buildReferences) {
            next.forwardRefs_.reserve(estimatedRoots * 2);
            next.reverseRefs_.reserve(estimatedRoots);
            next.mediaFrom_.reserve(estimatedRoots);
        }
    }

    QSet<const ProjectItem*> visited;
    std::vector<const ProjectItem*> orderedItems;
    if (estimatedRoots > 0) {
        visited.reserve(estimatedRoots * 2);
        orderedItems.reserve(static_cast<size_t>(estimatedRoots * 2));
    }

    auto claim = [&](const QUuid& guid, ObjectKind kind, ProjectItem* ownerItem,
                     const QUuid& ownerGuid) -> bool {
        if (runtimeObjectId(guid) == harken::studio::types::kMasterBusObjectId) {
            if (error) *error = QStringLiteral("The Runtime output root UUID is reserved");
            return false;
        }
        if (guid.isNull() || next.entries_.contains(guid)) {
            if (error) {
                *error = QStringLiteral("Project contains a missing or duplicate object UUID: %1")
                             .arg(guid.toString(QUuid::WithoutBraces));
            }
            return false;
        }
        next.entries_.insert(guid, ObjectEntry{guid, kind, ownerItem, ownerGuid});
        return true;
    };

    std::function<bool(ProjectItem*, const ProjectItem*, ItemTypeCatalog::Bucket)> visit =
        [&](ProjectItem* item, const ProjectItem* expectedParent,
            ItemTypeCatalog::Bucket expectedBucket) -> bool {
        if (!item || visited.contains(item)) {
            if (!strictValidation) return true;
            if (error) *error = QStringLiteral("Project contains a null or cyclic item");
            return false;
        }
        visited.insert(item);

        if (strictValidation) {
            if (item->parent_ != expectedParent) {
                if (error) *error = QStringLiteral("Project item parent links are inconsistent");
                return false;
            }
            if (expectedBucket != ItemTypeCatalog::Bucket::None) {
                if (item->type == ProjectItem::Type::None
                    || ItemTypeCatalog::bucketOf(item->type) != expectedBucket) {
                    if (error) {
                        *error = QStringLiteral("Project object '%1' has type '%2' incompatible with bucket '%3'")
                                     .arg(item->name_,
                                          ItemTypeCatalog::canonicalName(item->type),
                                          ItemTypeCatalog::folderNameOf(expectedBucket));
                    }
                    return false;
                }
            }
        }

        if (!claim(item->guid_, ObjectKind::Item, item, {}))
            return false;
        next.addTypeEntry(item);
        orderedItems.push_back(item);

        if (isCallableType(item->type)) {
            if (strictValidation && !NameValidator::validateItemName(item->name_, item->type)) {
                if (error) {
                    *error = QStringLiteral("Project contains an invalid callable object name: %1")
                                 .arg(item->name_);
                }
                return false;
            }
            if (!item->name_.isEmpty()) {
                const QString key = callableKey(item->type, item->name_);
                const auto existing = next.callableNames_.constFind(key);
                if (existing != next.callableNames_.cend() && existing.value() != item->guid_) {
                    if (strictValidation) {
                        if (error) {
                            *error = QStringLiteral("Project contains a duplicate %1 name: %2")
                                         .arg(ItemTypeCatalog::canonicalName(item->type), item->name_);
                        }
                        return false;
                    }
                } else {
                    next.callableNames_.insert(key, item->guid_);
                }
            }
        }

        QVector<QUuid> subobjects;
        if (const auto* mix = item->comp<VMixNode>()) {
            for (const auto& binding : mix->bindings.entries()) {
                if (!binding.typed) {
                    if (error) {
                        *error = QStringLiteral("Project contains an invalid binding in %1")
                                     .arg(item->name_);
                    }
                    return false;
                }
                if (!claim(binding.guid, ObjectKind::Binding, item, item->guid_))
                    return false;
                subobjects.push_back(binding.guid);
            }
            QSet<QUuid> effectGuids;
            bool validEffects = true;
            const auto claimEffects = [&](const EffectChainLedger& effects, FieldGroupScope) {
                QSet<QUuid> chainGuids;
                for (const auto& effect : effects.entries()) {
                    if (!validEffects) return;
                    if (!effect.typed || chainGuids.contains(effect.guid)) {
                        if (error) {
                            *error = QStringLiteral("Project contains an invalid effect in %1")
                                         .arg(item->name_);
                        }
                        validEffects = false;
                        return;
                    }
                    chainGuids.insert(effect.guid);
                    if (effectGuids.contains(effect.guid)) continue;
                    validEffects = claim(effect.guid, ObjectKind::Effect, item, item->guid_);
                    if (!validEffects) return;
                    effectGuids.insert(effect.guid);
                    subobjects.push_back(effect.guid);
                }
            };
            claimEffects(mix->effects, {});
            for (const auto& [platform, effects] : mix->effectPlatforms)
                claimEffects(effects, {});
            VisitAuthoredEffectChains(item->fieldGroups, claimEffects);
            if (!validEffects) return false;
        }
        if (const auto* timeline = item->comp<VTrack>()) {
            for (const auto& clip : timeline->clips.items) {
                if (!claim(clip.clipGuid, ObjectKind::Clip, item, item->guid_))
                    return false;
                subobjects.push_back(clip.clipGuid);
            }
        }
        if (const auto* markers = markersOf(*item)) {
            for (const auto& marker : markers->items) {
                if (!claim(marker.markerGuid, ObjectKind::Marker, item, item->guid_))
                    return false;
                subobjects.push_back(marker.markerGuid);
            }
        }
        if (!subobjects.isEmpty())
            next.ownedSubobjects_.insert(item->guid_, std::move(subobjects));

        for (const auto& child : item->children_) {
            if (!visit(child.get(), item, expectedBucket))
                return false;
        }
        return true;
    };

    if (project.root && !visit(project.root.get(), nullptr, ItemTypeCatalog::Bucket::None))
        return false;

    for (const ItemTypeCatalog::Bucket bucket : ItemTypeCatalog::allBuckets()) {
        const auto* bindings = bucketFor(project, bucket);
        if (!bindings) continue;
        const QString expectedFolder = ItemTypeCatalog::folderNameOf(bucket);
        for (size_t i = 0; i < bindings->size(); ++i) {
            const ProjectFileBinding& binding = (*bindings)[i];
            if (!binding.rootItem) {
                if (strictValidation) {
                    if (error) *error = QStringLiteral("Project contains an empty file binding");
                    return false;
                }
                continue;
            }
            if (strictValidation && !binding.parentFolder.isEmpty()
                && binding.parentFolder != expectedFolder) {
                if (error) {
                    *error = QStringLiteral("Project object '%1' is in unexpected folder '%2'")
                                 .arg(binding.rootItem->name_, binding.parentFolder);
                }
                return false;
            }
            if (!visit(binding.rootItem.get(), nullptr, bucket))
                return false;
            next.rootBindingIndices_.insert(binding.rootItem->guid_, i);
            next.indexRootName(binding.rootItem.get());
        }
    }

    if (buildReferences) {
        for (const ProjectItem* item : orderedItems)
            next.refreshReferencesUnchecked(item);
        quint64 rev = mediaRevision_;
        QSet<uint32_t> before;
        for (auto it = mediaOwners_.cbegin(); it != mediaOwners_.cend(); ++it)
            before.insert(it.key());
        QSet<uint32_t> after;
        for (auto it = next.mediaOwners_.cbegin(); it != next.mediaOwners_.cend(); ++it)
            after.insert(it.key());
        for (uint32_t id : before) {
            if (!after.contains(id))
                ++rev;
        }
        for (uint32_t id : after) {
            if (!before.contains(id))
                ++rev;
        }
        next.mediaRevision_ = rev;
    }

    *this = std::move(next);
    if (project_ != nullptr && project_ == &project) {
        for (auto it = entries_.cbegin(); it != entries_.cend(); ++it) {
            if (it->kind == ObjectKind::Item && it->item)
                it->item->ownerRegistry_ = this;
        }
    }
    return true;
}

bool ObjectRegistry::validateProject(const ProjectData& project, QString* error,
                                     bool strictValidation)
{
    ObjectRegistry probe;
    return probe.loadFromProject(project, error, strictValidation, false);
}

}
