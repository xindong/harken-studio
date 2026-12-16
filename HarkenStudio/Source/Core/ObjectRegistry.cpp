#include "ObjectRegistry.h"

#include "BindingSemantics.h"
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

#include <QJsonArray>
#include <QJsonObject>
#include <QSet>

#include <algorithm>
#include <functional>

namespace harken::studio {

namespace {

const std::vector<ProjectItem*> kEmptyItems;
const std::vector<ObjectReference> kEmptyReferences;

constexpr std::array<RefFieldDescriptor, 15> kRefFieldDescriptors{{
    {RefRole::Parent,            "parent",             "item",      "parentRef",        ProjectItem::Type::None},
    {RefRole::OutputBus,         "output_bus",         "mixnode",   "outputBusRef",     ProjectItem::Type::Bus},
    {RefRole::Send,              "send",               "mixnode",   "sends",            ProjectItem::Type::Bus},
    {RefRole::Sidechain,         "sidechain",          "mixnode",   "sidechains",       ProjectItem::Type::Bus},
    {RefRole::Effect,            "effect",             "mixnode",   "effects",          ProjectItem::Type::Effect},
    {RefRole::Attenuation,       "attenuation",        "spatial",   "attenuationRef",   ProjectItem::Type::Attenuation},
    {RefRole::Conversion,        "conversion",         "conversion","settingsRef",      ProjectItem::Type::Conversion},
    {RefRole::ActionTarget,      "action_target",      "action",    "steps.target",     ProjectItem::Type::None},
    {RefRole::ActionVariable,    "action_variable",    "action",    "steps.variable",   ProjectItem::Type::Variable},
    {RefRole::QuantizeReference, "quantize_reference", "action",    "steps.quantize",   ProjectItem::Type::None},
    {RefRole::BindingVariable,   "binding_variable",   "mixnode",   "bindings",         ProjectItem::Type::Variable},
    {RefRole::SelectionMember,   "selection_member",   "selection", "selections",       ProjectItem::Type::None},
    {RefRole::MixingMember,      "mixing_member",      "selection", "axes",             ProjectItem::Type::Variable},
    {RefRole::ClipTarget,        "clip_target",        "track",     "clips.targetGuid", ProjectItem::Type::None},
    {RefRole::Label,             "label",              "selection", "matchRows.cells",  ProjectItem::Type::Variable},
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
    if (idx < kRefFieldDescriptors.size())
        return kRefFieldDescriptors[idx].name;
    return "";
}

std::optional<RefRole> parseRefRole(QStringView name)
{
    for (const auto& desc : kRefFieldDescriptors) {
        if (name == QLatin1StringView(desc.name))
            return desc.role;
    }
    return std::nullopt;
}

std::span<const RefFieldDescriptor> refFieldDescriptors()
{
    return kRefFieldDescriptors;
}

ObjectRegistry::ObjectRegistry(ProjectData* project)
    : project_(project)
{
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

QUuid ObjectRegistry::guidForObjectId(uint32_t objectId) const
{
    if (objectId == 0) return {};
    return objectIdToGuid_.value(objectId);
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
        if (const auto* timeline = owner->comp<VSegment>()) {
            for (const auto& marker : timeline->markers.items) {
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
    entries_.clear();
    for (auto& list : itemsByType_) list.clear();
    typePositions_.clear();
    callableNames_.clear();
    ownedSubobjects_.clear();
    rootBindingIndices_.clear();
    objectIdToGuid_.clear();
    forwardRefs_.clear();
    reverseRefs_.clear();
}

void ObjectRegistry::updateBucketIndices(const std::vector<ProjectFileBinding>& bucket,
                                         size_t fromIndex)
{
    for (size_t i = fromIndex; i < bucket.size(); ++i) {
        if (bucket[i].rootItem && !bucket[i].rootItem->guid().isNull())
            rootBindingIndices_.insert(bucket[i].rootItem->guid(), i);
    }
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
    if (project_) created->objectID = project_->generateObjectID();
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
        rootBindingIndices_.remove(guid);
        updateBucketIndices(*bucket, foundIndex);
    }

    const int count = static_cast<int>(newParent->children_.size());
    const int insertAt = (index >= 0 && index <= count) ? index : count;
    owned->parent_ = newParent;
    newParent->children_.insert(newParent->children_.begin() + insertAt, std::move(owned));
    refreshReferencesUnchecked(node);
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
    node->name_ = name;
    return true;
}

std::shared_ptr<ProjectItem> ObjectRegistry::detach(const QUuid& guid)
{
    ProjectItem* node = item(guid);
    if (!node) return nullptr;

    std::shared_ptr<ProjectItem> owned;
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
    } else {
        auto* bucket = mutableBucket(ItemTypeCatalog::bucketOf(node->type));
        if (!bucket) return nullptr;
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
        if (foundIndex == bucket->size()) return nullptr;
        owned = std::move((*bucket)[foundIndex].rootItem);
        bucket->erase(bucket->begin() + static_cast<std::ptrdiff_t>(foundIndex));
        rootBindingIndices_.remove(guid);
        updateBucketIndices(*bucket, foundIndex);
    }

    unregisterSubtree(owned.get());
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
    parent->children_ = orderedChildren;
    return true;
}

void ObjectRegistry::touch(const QUuid& guid)
{
    ProjectItem* node = item(guid);
    if (!node) return;
    if (node->objectID != 0)
        objectIdToGuid_.insert(node->objectID, guid);
    unregisterSubobjects(guid);
    registerSubobjectsUnchecked(node);
    refreshReferencesUnchecked(node);
}

void ObjectRegistry::touch(const QSet<QUuid>& guids)
{
    for (const QUuid& guid : guids)
        touch(guid);
}

void ObjectRegistry::forEachItemReference(
    const ProjectItem& node,
    const std::function<QUuid(uint32_t)>& resolveObjectId,
    const std::function<void(const ObjectReference&)>& visitor)
{
    if (node.guid_.isNull() || !visitor) return;
    const QUuid source = node.guid_;
    const auto emitRef = [&](const QUuid& sourceObject, RefRole role, const QUuid& target) {
        if (!target.isNull())
            visitor(ObjectReference{source, sourceObject, role, target});
    };
    const auto emitFieldGroupGuid = [&](const QUuid& sourceObject, RefRole role,
                                        harken::studio::project_schema::AuthoringGuid target) {
        if (target.high != 0 || target.low != 0)
            emitRef(sourceObject, role, fromFieldGroupGuid(target));
    };
    const auto extractPlayableOccurrence = [&](const QUuid& sourceObject,
                                               const PlayablePropertyOccurrenceV1& occurrence) {
        using Prop = harkenplayableproperties::PlayablePropertyIdV1;
        if (occurrence.presence.Has(Prop::OutputBusRef)) {
            if (const auto* val = occurrence.value(Prop::OutputBusRef)) {
                if (const auto* id = std::get_if<harken::studio::types::ObjectId>(val)) {
                    if (!harken::studio::types::IsNull(*id))
                        emitRef(sourceObject, RefRole::OutputBus, authoringUuid(*id));
                }
            }
        }
        if (occurrence.presence.Has(Prop::SpatialAttenuationRef)) {
            if (const auto* val = occurrence.value(Prop::SpatialAttenuationRef)) {
                if (const auto* id = std::get_if<harken::studio::types::ObjectId>(val)) {
                    if (!harken::studio::types::IsNull(*id))
                        emitRef(sourceObject, RefRole::Attenuation, authoringUuid(*id));
                }
            }
        }
        if (occurrence.presence.Has(Prop::Sends)) {
            if (const auto* val = occurrence.value(Prop::Sends)) {
                if (const auto* rows = std::get_if<QJsonArray>(val)) {
                    for (const QJsonValue& rowVal : *rows) {
                        const QJsonObject row = rowVal.toObject();
                        const auto targetId = static_cast<uint32_t>(
                            row.value(QStringLiteral("targetBusID")).toInteger(0));
                        if (targetId != 0 && resolveObjectId) {
                            const QUuid rowId(row.value(QStringLiteral("id")).toString());
                            emitRef(rowId.isNull() ? sourceObject : rowId,
                                    RefRole::Send, resolveObjectId(targetId));
                        }
                    }
                }
            }
        }
    };

    if (node.parentRef.hasGuid())
        emitRef({}, RefRole::Parent, node.parentRef.guid);

    const auto visitOutputGroup = [&](const GroupState<OutputFieldGroup>& state) {
        if (state.localHistory)
            emitFieldGroupGuid({}, RefRole::OutputBus, state.localHistory->outputBusRef);
    };
    visitOutputGroup(node.fieldGroups.output.shared);
    for (const auto& [platform, state] : node.fieldGroups.output.platforms)
        visitOutputGroup(state);

    const auto visitSendGroup = [&](const GroupState<SendFieldGroup>& state) {
        if (!state.localHistory) return;
        for (const auto& row : state.localHistory->sends)
            emitFieldGroupGuid(fromFieldGroupGuid(row.id), RefRole::Send, row.targetBusID);
    };
    visitSendGroup(node.fieldGroups.send.shared);
    for (const auto& [platform, state] : node.fieldGroups.send.platforms)
        visitSendGroup(state);

    const auto visitSidechainGroup = [&](const GroupState<SidechainFieldGroup>& state) {
        if (!state.localHistory) return;
        for (const auto& row : state.localHistory->sidechains)
            emitFieldGroupGuid(fromFieldGroupGuid(row.id), RefRole::Sidechain, row.targetBusID);
    };
    visitSidechainGroup(node.fieldGroups.sidechain.shared);
    for (const auto& [platform, state] : node.fieldGroups.sidechain.platforms)
        visitSidechainGroup(state);

    const auto visitSpatialGroup = [&](const GroupState<SpatialRatingFieldGroup>& state) {
        if (state.localHistory)
            emitFieldGroupGuid({}, RefRole::Attenuation, state.localHistory->spatialAttenuationRef);
    };
    visitSpatialGroup(node.fieldGroups.spatialRating.shared);
    for (const auto& [platform, state] : node.fieldGroups.spatialRating.platforms)
        visitSpatialGroup(state);

    const auto visitConversionGroup = [&](const GroupState<ConversionFieldGroup>& state) {
        if (state.localHistory)
            emitFieldGroupGuid({}, RefRole::Conversion, state.localHistory->settingsRef);
    };
    visitConversionGroup(node.fieldGroups.conversion.shared);
    for (const auto& [platform, state] : node.fieldGroups.conversion.platforms)
        visitConversionGroup(state);

    VisitAuthoredEffectChains(node.fieldGroups, [&](const EffectChainLedger& ledger, FieldGroupScope) {
        for (const auto& effect : ledger.entries()) {
            if (effect.mode == EffectMode::Preset)
                emitRef(effect.guid, RefRole::Effect, effect.effectGuid);
        }
    });

    for (const auto& row : node.platformOverrides.rows)
        extractPlayableOccurrence({}, row.properties);

    if (const auto* mix = node.comp<VMixNode>()) {
        if (!PlayablePropertyAuthoringV1::isFieldGroupDefinitionType(node.type)) {
            if (mix->outputBusId != 0 && resolveObjectId)
                emitRef({}, RefRole::OutputBus, resolveObjectId(mix->outputBusId));
            if (!harken::studio::types::IsNull(mix->outputBusRef))
                emitRef({}, RefRole::OutputBus, authoringUuid(mix->outputBusRef));
            for (const auto& row : mix->sends) {
                if (row.targetBusID != 0 && resolveObjectId)
                    emitRef(row.id, RefRole::Send, resolveObjectId(row.targetBusID));
            }
            for (const auto& row : mix->sidechains) {
                if (row.targetBusID != 0 && resolveObjectId)
                    emitRef(row.id, RefRole::Sidechain, resolveObjectId(row.targetBusID));
            }
            const auto visitEffects = [&](const EffectChainLedger& ledger) {
                for (const auto& effect : ledger.entries()) {
                    if (effect.mode == EffectMode::Preset)
                        emitRef(effect.guid, RefRole::Effect, effect.effectGuid);
                }
            };
            visitEffects(mix->effects);
            for (const auto& [platform, ledger] : mix->effectPlatforms)
                visitEffects(ledger);
        }
        for (const auto& binding : mix->bindings.entries())
            emitRef(binding.guid, RefRole::BindingVariable, binding.variable);
    }

    if (const auto* action = node.comp<VAction>()) {
        for (const auto& step : action->steps) {
            if (step.targetObjectID != 0 && resolveObjectId) {
                const RefRole role = step.type == VActionStep::Type::SetVariable
                    ? RefRole::ActionVariable : RefRole::ActionTarget;
                emitRef({}, role, resolveObjectId(step.targetObjectID));
            }
            if (step.quantize.referenceObjectID != 0 && resolveObjectId)
                emitRef({}, RefRole::QuantizeReference, resolveObjectId(step.quantize.referenceObjectID));
        }
    }

    if (const auto* timeline = node.comp<VTrack>()) {
        for (const auto& clip : timeline->clips.items) {
            emitRef(clip.clipGuid, RefRole::ClipTarget, clip.targetGuid);
            for (const auto& row : clip.platformOverrides.rows)
                extractPlayableOccurrence(clip.clipGuid, row.properties);
        }
    }

    if (const auto* selection = node.comp<VSelection>()) {
        for (const auto* table : selection->selections.tables()) {
            for (const auto& entry : table->entries)
                emitRef({}, RefRole::SelectionMember, entry.childGuid);
            for (const auto& row : table->matchRows) {
                emitRef({}, RefRole::SelectionMember, row.target);
                for (const auto& [axisGuid, cell] : row.cells) {
                    if (!cell.labelId.isNull())
                        emitRef({}, RefRole::Label, axisGuid);
                }
            }
        }
        for (const auto& axisGuid : selection->selections.matchAxes)
            emitRef({}, RefRole::MixingMember, axisGuid);
        for (const auto& axis : selection->selections.blendAxes)
            emitRef(axis.guid, RefRole::MixingMember, axis.variable);
        for (const auto& rule : selection->transitions.rules) {
            if (rule.source) emitRef({}, RefRole::SelectionMember, *rule.source);
            if (rule.target) emitRef({}, RefRole::SelectionMember, *rule.target);
        }
    }
}

bool ObjectRegistry::isRegisteredItem(const ProjectItem* node) const
{
    if (!node || node->guid_.isNull()) return false;
    const auto it = entries_.constFind(node->guid_);
    return it != entries_.cend() && it->kind == ObjectKind::Item && it->item == node;
}

bool ObjectRegistry::attachDetachedChild(ProjectItem& parent, std::shared_ptr<ProjectItem> child,
                                         int index)
{
    if (!child) return false;
    if (isRegisteredItem(&parent) || isRegisteredItem(child.get())) return false;
    const int count = static_cast<int>(parent.children_.size());
    const int insertAt = (index >= 0 && index <= count) ? index : count;
    child->parent_ = &parent;
    parent.children_.insert(parent.children_.begin() + insertAt, std::move(child));
    return true;
}

bool ObjectRegistry::clearDetachedChildren(ProjectItem& parent)
{
    if (isRegisteredItem(&parent)) return false;
    parent.children_.clear();
    return true;
}

bool ObjectRegistry::sortDetachedChildren(
    ProjectItem& parent,
    const std::function<bool(const std::shared_ptr<ProjectItem>&,
                             const std::shared_ptr<ProjectItem>&)>& less)
{
    if (isRegisteredItem(&parent) || !less) return false;
    std::stable_sort(parent.children_.begin(), parent.children_.end(), less);
    return true;
}

bool ObjectRegistry::setDetachedIdentity(ProjectItem& target, const QUuid& guid, const QString& name)
{
    if (isRegisteredItem(&target)) return false;
    target.guid_ = guid;
    target.name_ = name;
    return true;
}

bool ObjectRegistry::setDetachedName(ProjectItem& target, const QString& name)
{
    if (isRegisteredItem(&target)) return false;
    target.name_ = name;
    return true;
}

bool ObjectRegistry::setDetachedParent(ProjectItem& target, ProjectItem* parent)
{
    if (isRegisteredItem(&target)) return false;
    target.parent_ = parent;
    return true;
}

bool ObjectRegistry::rebindDetachedTree(ProjectItem& root, ProjectItem* parent)
{
    if (isRegisteredItem(&root)) return false;
    std::function<void(ProjectItem&, ProjectItem*)> rebind =
        [&](ProjectItem& node, ProjectItem* expectedParent) {
            node.parent_ = expectedParent;
            for (const auto& child : node.children_) {
                if (child) rebind(*child, &node);
            }
        };
    rebind(root, parent);
    return true;
}

bool ObjectRegistry::remintDetachedSubtree(
    ProjectItem& root,
    QHash<QUuid, QUuid>* guidMap,
    QHash<uint32_t, uint32_t>* objectIdMap,
    QHash<harken::studio::types::ObjectId, harken::studio::types::ObjectId>* stableIdMap)
{
    if (isRegisteredItem(&root)) return false;
    std::function<void(ProjectItem*, ProjectItem*)> walk =
        [&](ProjectItem* node, ProjectItem* expectedParent) {
            if (!node) return;
            const QUuid oldGuid = node->guid_;
            const uint32_t oldObjectId = node->objectID;
            const auto oldStableId = node->runtimeId();
            node->guid_ = QUuid::createUuid();
            node->name_ = node->name_.normalized(QString::NormalizationForm_C);
            node->parent_ = expectedParent;
            if (project_) node->objectID = project_->generateObjectID();
            if (guidMap && !oldGuid.isNull()) guidMap->insert(oldGuid, node->guid_);
            if (objectIdMap && oldObjectId != 0) objectIdMap->insert(oldObjectId, node->objectID);
            if (stableIdMap && !harken::studio::types::IsNull(oldStableId))
                stableIdMap->insert(oldStableId, node->runtimeId());
            for (const auto& child : node->children_)
                walk(child.get(), node);
        };
    walk(&root, nullptr);
    return true;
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
    if (const auto* timeline = item->comp<VSegment>()) {
        for (const auto& marker : timeline->markers.items)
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

void ObjectRegistry::refreshReferencesUnchecked(const ProjectItem* node)
{
    if (!node || node->guid_.isNull()) return;
    std::vector<ObjectReference> extracted;
    forEachItemReference(
        *node,
        [this](uint32_t objectId) { return guidForObjectId(objectId); },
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
            if (item->objectID != 0)
                objectIdToGuid_.insert(item->objectID, item->guid_);
            refreshSubobjects(item);
            if (extractRefs) refreshReferencesUnchecked(item);
            return;
        }
        removeTypeEntry(existing->item);
    }
    entries_.insert(item->guid_, ObjectEntry{item->guid_, ObjectKind::Item, item, {}});
    addTypeEntry(item);
    if (item->objectID != 0)
        objectIdToGuid_.insert(item->objectID, item->guid_);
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
    unregisterSubobjects(item->guid_);
    const auto existing = entries_.constFind(item->guid_);
    if (existing != entries_.cend() && existing->kind == ObjectKind::Item
        && existing->item == item) {
        entries_.erase(existing);
    }
    if (item->objectID != 0) {
        const auto objIt = objectIdToGuid_.constFind(item->objectID);
        if (objIt != objectIdToGuid_.cend() && objIt.value() == item->guid_)
            objectIdToGuid_.erase(objIt);
    }
    removeTypeEntry(item);
    if (isCallableType(item->type)) {
        const QString key = callableKey(item->type, item->name_);
        const auto callableIt = callableNames_.constFind(key);
        if (callableIt != callableNames_.cend() && callableIt.value() == item->guid_)
            callableNames_.erase(callableIt);
    }
    rootBindingIndices_.remove(item->guid_);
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

bool ObjectRegistry::loadFromProject(const ProjectData& project, QString* error,
                                     bool strictObjectIds, bool buildReferences)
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
        next.objectIdToGuid_.reserve(estimatedRoots * 2);
        if (buildReferences) {
            next.forwardRefs_.reserve(estimatedRoots * 2);
            next.reverseRefs_.reserve(estimatedRoots);
        }
    }

    QSet<const ProjectItem*> visited;
    std::vector<const ProjectItem*> orderedItems;
    QSet<uint32_t> objectIds;
    uint32_t maxObjectId = 0;
    if (estimatedRoots > 0) {
        visited.reserve(estimatedRoots * 2);
        orderedItems.reserve(static_cast<size_t>(estimatedRoots * 2));
        if (strictObjectIds)
            objectIds.reserve(estimatedRoots * 2);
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
            if (!strictObjectIds) return true;
            if (error) *error = QStringLiteral("Project contains a null or cyclic item");
            return false;
        }
        visited.insert(item);

        if (strictObjectIds) {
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
            if (item->objectID == 0 || objectIds.contains(item->objectID)) {
                if (error) *error = QStringLiteral("Project contains a missing or duplicate object ID");
                return false;
            }
            objectIds.insert(item->objectID);
            maxObjectId = std::max(maxObjectId, item->objectID);
        }

        if (!claim(item->guid_, ObjectKind::Item, item, {}))
            return false;
        next.addTypeEntry(item);
        if (item->objectID != 0)
            next.objectIdToGuid_.insert(item->objectID, item->guid_);
        orderedItems.push_back(item);

        if (isCallableType(item->type)) {
            if (strictObjectIds && !NameValidator::validateItemName(item->name_, item->type)) {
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
                    if (strictObjectIds) {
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
        if (const auto* timeline = item->comp<VSegment>()) {
            for (const auto& marker : timeline->markers.items) {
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
                if (strictObjectIds) {
                    if (error) *error = QStringLiteral("Project contains an empty file binding");
                    return false;
                }
                continue;
            }
            if (strictObjectIds && !binding.parentFolder.isEmpty()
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
        }
    }

    if (strictObjectIds && (project.nextObjectID == 0 || project.nextObjectID <= maxObjectId)) {
        if (error) *error = QStringLiteral("Project identity counters are behind loaded data");
        return false;
    }

    if (buildReferences) {
        for (const ProjectItem* item : orderedItems)
            next.refreshReferencesUnchecked(item);
    }

    *this = std::move(next);
    return true;
}

bool ObjectRegistry::validateProject(const ProjectData& project, QString* error,
                                     bool strictObjectIds)
{
    ObjectRegistry probe;
    return probe.loadFromProject(project, error, strictObjectIds, false);
}

}
