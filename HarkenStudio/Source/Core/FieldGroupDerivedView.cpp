#include "FieldGroupDerivedView.h"

#include "Components/VMixNode.h"
#include "Components/VSpatial.h"
#include "FieldGroupProjectAdapter.h"
#include "ObjectRegistry.h"
#include "PlayablePropertyAuthoringV1.h"
#include "Tooling/Harkenizer/Core/CanonicalRuntimeProjectAdapterPrivate.h"

#include <QSet>

#include <vector>

namespace harken::studio {
namespace {

bool isDefinition(ProjectItem::Type type)
{
    return PlayablePropertyAuthoringV1::isFieldGroupDefinitionType(type);
}

bool isDerivedReferenceRole(RefRole role)
{
    switch (role) {
    case RefRole::OutputBus:
    case RefRole::Send:
    case RefRole::Sidechain:
    case RefRole::Effect:
    case RefRole::Attenuation:
    case RefRole::Conversion:
        return true;
    default:
        return false;
    }
}

ProjectItem* definitionParent(ProjectItem* item)
{
    for (ProjectItem* parent = item ? item->parent() : nullptr; parent; parent = parent->parent()) {
        if (isDefinition(parent->type))
            return parent;
    }
    return nullptr;
}

QSet<ProjectItem*> withAncestors(const QSet<ProjectItem*>& items)
{
    QSet<ProjectItem*> context = items;
    for (ProjectItem* item : items) {
        for (ProjectItem* parent = definitionParent(item); parent; parent = definitionParent(parent))
            context.insert(parent);
    }
    return context;
}

bool applyDerivedViews(ProjectData& project, const QSet<ProjectItem*>& writeItems,
                       const QSet<ProjectItem*>& contextItems)
{
    if (project.busses().empty() || !project.busses().front().rootItem)
        return false;
    const ProjectItem* master = project.busses().front().rootItem.get();
    const auto masterGuid = toFieldGroupGuid(master->guid());
    std::vector<FieldGroupDefinitionView> views;
    views.reserve(static_cast<size_t>(contextItems.size()));
    for (ProjectItem* item : contextItems) {
        FieldGroupDefinitionView view = fieldGroupDefinitionView(*item);
        if (ProjectItem* parent = definitionParent(item))
            view.parentGuid = toFieldGroupGuid(parent->guid());
        else
            view.parentGuid = {};
        views.push_back(view);
    }
    FieldGroupResolver resolver(views, masterGuid);
    if (!resolver.ok())
        return false;

    const auto& registry = project.registry();
    const auto targetOf = [&](harken::studio::project_schema::AuthoringGuid guid) -> ProjectItem* {
        if (harken::studio::project_schema::IsNull(guid))
            return nullptr;
        return registry.item(fromFieldGroupGuid(guid));
    };

    struct Pending {
        ProjectItem* item;
        QUuid busGuid;
        harken::studio::types::ObjectId busRef;
        float outputVolume;
        std::vector<BusRoute> sends;
        std::vector<BusRoute> sidechains;
        SpatialRatingFieldGroup rating;
        harken::studio::types::ObjectId attenuationRef;
    };
    std::vector<Pending> pending;
    pending.reserve(static_cast<size_t>(writeItems.size()));
    for (ProjectItem* item : writeItems) {
        const auto guid = toFieldGroupGuid(item->guid());
        const auto output = resolver.Resolve(guid, {}, FieldGroupId::Output);
        const auto send = resolver.Resolve(guid, {}, FieldGroupId::Send);
        const auto sidechain = resolver.Resolve(guid, {}, FieldGroupId::Sidechain);
        const auto spatial = resolver.Resolve(guid, {}, FieldGroupId::SpatialRating);
        const auto effects = resolver.Resolve(guid, {}, FieldGroupId::Effect);
        const auto conversion = resolver.Resolve(guid, {}, FieldGroupId::Conversion);
        if (!output.ok() || !send.ok() || !sidechain.ok() || !spatial.ok() || !effects.ok()
            || !conversion.ok())
            return false;
        const auto settingsRef = std::get<ConversionFieldGroup>(conversion.value->payload).settingsRef;
        if (!harken::studio::project_schema::IsNull(settingsRef)) {
            const ProjectItem* settings = targetOf(settingsRef);
            if (!settings || settings->type != ProjectItem::Type::Conversion)
                return false;
        }
        const auto& outputFields = std::get<OutputFieldGroup>(output.value->payload);
        const auto& rating = std::get<SpatialRatingFieldGroup>(spatial.value->payload);
        const ProjectItem* bus = targetOf(outputFields.outputBusRef);
        if (!bus || bus->type != ProjectItem::Type::Bus)
            return false;
        harken::studio::types::ObjectId attenuationRef{};
        if (!harken::studio::project_schema::IsNull(rating.spatialAttenuationRef)) {
            const ProjectItem* attenuation = targetOf(rating.spatialAttenuationRef);
            if (!attenuation || attenuation->type != ProjectItem::Type::Attenuation)
                return false;
            attenuationRef = attenuation->runtimeId();
        }
        Pending row{item, bus->guid(), bus->runtimeId(), outputFields.outputBusVolume, {}, {}, rating,
                    attenuationRef};
        const auto busGuid = [&](harken::studio::project_schema::AuthoringGuid id) -> std::optional<QUuid> {
            const ProjectItem* target = targetOf(id);
            if (!target || target->type != ProjectItem::Type::Bus)
                return std::nullopt;
            return target->guid();
        };
        const auto derive = [&](const auto& rows, std::vector<BusRoute>& routes) {
            for (const auto& authored : rows) {
                const auto target = busGuid(authored.targetBusID);
                if (!target)
                    return false;
                BusRoute route{fromFieldGroupGuid(authored.id), *target, authored.sendLevel, false, {}};
                if constexpr (requires { authored.duckTarget; })
                    route.duckTarget = authored.duckTarget;
                for (const auto& [platform, cells] : authored.platforms) {
                    BusRouteCells derived;
                    derived.sendLevelDb = cells.sendLevel;
                    if constexpr (requires { cells.duckTarget; })
                        derived.duckTarget = cells.duckTarget;
                    route.platforms.emplace(fromFieldGroupGuid(platform), derived);
                }
                routes.push_back(std::move(route));
            }
            return true;
        };
        if (!derive(std::get<SendFieldGroup>(send.value->payload).sends, row.sends)
            || !derive(std::get<SidechainFieldGroup>(sidechain.value->payload).sidechains, row.sidechains))
            return false;
        pending.push_back(std::move(row));
    }
    for (auto& row : pending) {
        if (auto* mix = row.item->comp<VMixNode>()) {
            mix->outputBusGuid = row.busGuid;
            mix->outputBusRef = row.busRef;
            mix->outputBusVolume = row.outputVolume;
            mix->sends = std::move(row.sends);
            mix->sidechains = std::move(row.sidechains);
        }
        if (auto* spatial = row.item->comp<VSpatial>()) {
            spatial->panning = row.rating.spatialPanning;
            spatial->is3DEnabled = row.rating.spatialIs3DEnabled;
            spatial->attenuationDistanceScaling = row.rating.spatialAttenuationDistanceScaling;
            spatial->attenuationRef = row.attenuationRef;
        }
    }
    project.fieldGroupDerivedRevision = project.registry().revision();
    return true;
}

}

bool rebuildFieldGroupDerivedViews(ProjectData& project)
{
    const auto source = harken::studio::bridge::canonicalRuntimeProjectSourceIndex(project);
    const auto view = buildFieldGroupProjectView(project, *source);
    if (!view.ok() || !source->valid || project.busses().empty()
        || !project.busses().front().rootItem)
        return false;
    const auto* master = project.busses().front().rootItem.get();
    harken::studio::project_schema::AuthoringGuid masterGuid{};
    for (const auto& [guid, item] : source->byGuid)
        if (item == master) masterGuid = guid;
    FieldGroupResolver resolver(view.definitions, masterGuid);
    struct Pending {
        ProjectItem* item;
        QUuid busGuid;
        harken::studio::types::ObjectId busRef;
        float outputVolume;
        std::vector<BusRoute> sends;
        std::vector<BusRoute> sidechains;
        SpatialRatingFieldGroup rating;
        harken::studio::types::ObjectId attenuationRef;
    };
    std::vector<Pending> pending;
    for (const auto& definition : view.definitions) {
        const auto output = resolver.Resolve(definition.guid, {}, FieldGroupId::Output);
        const auto send = resolver.Resolve(definition.guid, {}, FieldGroupId::Send);
        const auto sidechain = resolver.Resolve(definition.guid, {}, FieldGroupId::Sidechain);
        const auto spatial = resolver.Resolve(definition.guid, {}, FieldGroupId::SpatialRating);
        const auto effects = resolver.Resolve(definition.guid, {}, FieldGroupId::Effect);
        const auto conversion = resolver.Resolve(definition.guid, {}, FieldGroupId::Conversion);
        if (!output.ok() || !send.ok() || !sidechain.ok() || !spatial.ok() || !effects.ok()
            || !conversion.ok()) return false;
        const auto settingsRef = std::get<ConversionFieldGroup>(conversion.value->payload).settingsRef;
        if (!harken::studio::project_schema::IsNull(settingsRef)) {
            const auto settings = source->byGuid.find(settingsRef);
            if (settings == source->byGuid.end()
                || settings->second->type != ProjectItem::Type::Conversion)
                return false;
        }
        const auto& outputFields = std::get<OutputFieldGroup>(output.value->payload);
        const auto& rating = std::get<SpatialRatingFieldGroup>(spatial.value->payload);
        const auto bus = source->byGuid.find(outputFields.outputBusRef);
        if (bus == source->byGuid.end() || bus->second->type != ProjectItem::Type::Bus)
            return false;
        harken::studio::types::ObjectId attenuationRef{};
        if (!harken::studio::project_schema::IsNull(rating.spatialAttenuationRef)) {
            const auto attenuation = source->byGuid.find(rating.spatialAttenuationRef);
            if (attenuation == source->byGuid.end()
                || attenuation->second->type != ProjectItem::Type::Attenuation)
                return false;
            attenuationRef = attenuation->second->runtimeId();
        }
        Pending row{source->byGuid.at(definition.guid), bus->second->guid(),
                    bus->second->runtimeId(), outputFields.outputBusVolume, {}, {}, rating,
                    attenuationRef};
        const auto busGuid = [&](harken::studio::project_schema::AuthoringGuid guid) -> std::optional<QUuid> {
            const auto target = source->byGuid.find(guid);
            if (target == source->byGuid.end() || target->second->type != ProjectItem::Type::Bus) return std::nullopt;
            return target->second->guid();
        };
        const auto derive = [&](const auto& rows, std::vector<BusRoute>& routes) {
            for (const auto& authored : rows) {
                const auto target = busGuid(authored.targetBusID);
                if (!target) return false;
                BusRoute route{fromFieldGroupGuid(authored.id), *target, authored.sendLevel, false, {}};
                if constexpr (requires { authored.duckTarget; }) route.duckTarget = authored.duckTarget;
                for (const auto& [platform, cells] : authored.platforms) {
                    BusRouteCells derived;
                    derived.sendLevelDb = cells.sendLevel;
                    if constexpr (requires { cells.duckTarget; }) derived.duckTarget = cells.duckTarget;
                    route.platforms.emplace(fromFieldGroupGuid(platform), derived);
                }
                routes.push_back(std::move(route));
            }
            return true;
        };
        if (!derive(std::get<SendFieldGroup>(send.value->payload).sends, row.sends)
            || !derive(std::get<SidechainFieldGroup>(sidechain.value->payload).sidechains, row.sidechains))
            return false;
        pending.push_back(std::move(row));
    }
    for (auto& row : pending) {
        if (auto* mix = row.item->comp<VMixNode>()) {
            mix->outputBusGuid = row.busGuid;
            mix->outputBusRef = row.busRef;
            mix->outputBusVolume = row.outputVolume;
            mix->sends = std::move(row.sends);
            mix->sidechains = std::move(row.sidechains);
        }
        if (auto* spatial = row.item->comp<VSpatial>()) {
            spatial->panning = row.rating.spatialPanning;
            spatial->is3DEnabled = row.rating.spatialIs3DEnabled;
            spatial->attenuationDistanceScaling = row.rating.spatialAttenuationDistanceScaling;
            spatial->attenuationRef = row.attenuationRef;
        }
    }
    project.fieldGroupDerivedRevision = project.registry().revision();
    return true;
}

QSet<ProjectItem*> affectedFieldGroupDefinitions(const ProjectData& project,
                                                const ObjectChanges& changes)
{
    const auto& registry = project.registry();
    QSet<ProjectItem*> seeds;
    const auto consider = [&](const QUuid& guid) {
        if (ProjectItem* item = registry.item(guid); item && isDefinition(item->type))
            seeds.insert(item);
        for (const ObjectReference& ref : registry.referencesTo(guid)) {
            if (!isDerivedReferenceRole(ref.role))
                continue;
            ProjectItem* owner = registry.item(ref.source);
            if (!owner) {
                if (const ObjectEntry* entry = registry.entry(ref.source))
                    owner = entry->item;
            }
            if (owner && isDefinition(owner->type))
                seeds.insert(owner);
        }
    };
    for (const QUuid& guid : changes.created) consider(guid);
    for (const QUuid& guid : changes.removed) consider(guid);
    for (const QUuid& guid : changes.moved) consider(guid);
    for (const QUuid& guid : changes.renamed) consider(guid);
    for (const QUuid& guid : changes.touched) consider(guid);

    QSet<ProjectItem*> affected;
    QSet<ProjectItem*> visited;
    std::vector<ProjectItem*> pending(seeds.begin(), seeds.end());
    while (!pending.empty()) {
        ProjectItem* item = pending.back();
        pending.pop_back();
        if (!item || visited.contains(item))
            continue;
        visited.insert(item);
        if (isDefinition(item->type))
            affected.insert(item);
        for (const auto& child : item->children())
            pending.push_back(child.get());
    }
    return affected;
}

bool refreshFieldGroupDerivedViews(ProjectData& project)
{
    const ObjectChanges changes = project.registry().changesSince(project.fieldGroupDerivedRevision);
    if (!changes.complete || changes.project)
        return rebuildFieldGroupDerivedViews(project);
    const QSet<ProjectItem*> affected = affectedFieldGroupDefinitions(project, changes);
    if (affected.isEmpty()) {
        project.fieldGroupDerivedRevision = project.registry().revision();
        return true;
    }
    return applyDerivedViews(project, affected, withAncestors(affected));
}

}
