#include "FieldGroupProjectAdapter.h"

#include "ObjectRegistry.h"
#include "PlayablePropertyAuthoringV1.h"
#include "Tooling/Harkenizer/Core/CanonicalRuntimeProjectAdapterPrivate.h"
#include "ProjectTypes.h"

#include <QJsonObject>
#include <QSet>
#include <QtEndian>
#include <map>

namespace harken::studio {
namespace {

harken::studio::project_schema::ContentKind definitionKind(ProjectItem::Type type)
{
    using Kind = harken::studio::project_schema::ContentKind;
    switch (type) {
    case ProjectItem::Type::Layer: return Kind::Layer;
    case ProjectItem::Type::Sound: return Kind::Sound;
    case ProjectItem::Type::Container: return Kind::Container;
    case ProjectItem::Type::Track: return Kind::Track;
    case ProjectItem::Type::Segment: return Kind::Segment;
    default: return static_cast<Kind>(UINT32_MAX);
    }
}

}

FieldGroupDefinitionView fieldGroupDefinitionView(const ProjectItem& item)
{
    return {toFieldGroupGuid(item.guid()), definitionKind(item.type),
            item.parent() ? toFieldGroupGuid(item.parent()->guid()) : harken::studio::project_schema::AuthoringGuid{},
            &item.fieldGroups};
}

harken::studio::project_schema::AuthoringGuid toFieldGroupGuid(const QUuid& guid)
{
    const auto bytes = guid.toRfc4122();
    return {qFromBigEndian<quint64>(bytes.constData()),
            qFromBigEndian<quint64>(bytes.constData() + 8)};
}

QUuid fromFieldGroupGuid(harken::studio::project_schema::AuthoringGuid guid)
{
    QByteArray bytes(16, Qt::Uninitialized);
    qToBigEndian<quint64>(guid.high, bytes.data());
    qToBigEndian<quint64>(guid.low, bytes.data() + 8);
    return QUuid::fromRfc4122(bytes);
}

bool parseFieldGroupGuid(const QJsonValue& value, harken::studio::project_schema::AuthoringGuid& guid)
{
    if (!value.isString()) return false;
    const auto text = value.toString();
    const QUuid parsed(text);
    if (text.size() != 36 || parsed.toString(QUuid::WithoutBraces).compare(text, Qt::CaseInsensitive) != 0)
        return false;
    guid = toFieldGroupGuid(parsed);
    return true;
}

namespace {

template <typename Row>
bool routeRowsFromJson(const QJsonValue& value, std::vector<Row>& rows)
{
    using Guid = harken::studio::project_schema::AuthoringGuid;
    if (!value.isArray()) return false;
    for (const auto& entry : value.toArray()) {
        const auto object = entry.toObject();
        Row row;
        constexpr bool sidechain = requires { row.duckTarget; };
        for (auto it = object.begin(); it != object.end(); ++it)
            if (it.key() != QLatin1String("id") && it.key() != QLatin1String("targetBusID")
                && it.key() != QLatin1String("sendLevel") && it.key() != QLatin1String("platforms")
                && !(sidechain && it.key() == QLatin1String("duckTarget")))
                return false;
        if (!entry.isObject() || !parseFieldGroupGuid(object.value(QStringLiteral("id")), row.id)
            || !parseFieldGroupGuid(object.value(QStringLiteral("targetBusID")), row.targetBusID)
            || !object.value(QStringLiteral("sendLevel")).isDouble())
            return false;
        row.sendLevel = static_cast<float>(object.value(QStringLiteral("sendLevel")).toDouble());
        if constexpr (sidechain) {
            const auto duck = object.value(QStringLiteral("duckTarget"));
            if (!duck.isUndefined() && !duck.isBool()) return false;
            row.duckTarget = duck.toBool();
        }
        const auto platforms = object.value(QStringLiteral("platforms"));
        if (!platforms.isUndefined() && !platforms.isObject()) return false;
        const auto cellsByPlatform = platforms.toObject();
        for (auto it = cellsByPlatform.begin(); it != cellsByPlatform.end(); ++it) {
            Guid platform;
            if (!parseFieldGroupGuid(it.key(), platform) || !it.value().isObject()) return false;
            typename decltype(row.platforms)::mapped_type cells;
            const auto values = it.value().toObject();
            for (auto cell = values.begin(); cell != values.end(); ++cell) {
                if (cell.key() == QLatin1String("sendLevel") && cell.value().isDouble()) {
                    cells.sendLevel = static_cast<float>(cell.value().toDouble());
                } else if constexpr (sidechain) {
                    if (cell.key() != QLatin1String("duckTarget") || !cell.value().isBool()) return false;
                    cells.duckTarget = cell.value().toBool();
                } else {
                    return false;
                }
            }
            row.platforms.emplace(platform, cells);
        }
        rows.push_back(std::move(row));
    }
    return true;
}

template <typename Row>
QJsonArray routeRowsToJson(const std::vector<Row>& rows)
{
    const auto guidText = [](harken::studio::project_schema::AuthoringGuid guid) {
        return fromFieldGroupGuid(guid).toString(QUuid::WithoutBraces);
    };
    QJsonArray result;
    for (const auto& row : rows) {
        QJsonObject object{{QStringLiteral("id"), guidText(row.id)},
                           {QStringLiteral("targetBusID"), guidText(row.targetBusID)},
                           {QStringLiteral("sendLevel"), row.sendLevel}};
        if constexpr (requires { row.duckTarget; }) object.insert(QStringLiteral("duckTarget"), row.duckTarget);
        QJsonObject platforms;
        for (const auto& [platform, cells] : row.platforms) {
            QJsonObject values;
            if (cells.sendLevel) values.insert(QStringLiteral("sendLevel"), *cells.sendLevel);
            if constexpr (requires { cells.duckTarget; })
                if (cells.duckTarget) values.insert(QStringLiteral("duckTarget"), *cells.duckTarget);
            platforms.insert(guidText(platform), values);
        }
        if (!platforms.isEmpty()) object.insert(QStringLiteral("platforms"), platforms);
        result.append(object);
    }
    return result;
}

}

bool fieldGroupRouteRowsFromJson(const QJsonValue& value, std::vector<SendFieldGroupRow>& rows)
{
    return routeRowsFromJson(value, rows);
}

bool fieldGroupRouteRowsFromJson(const QJsonValue& value, std::vector<SidechainFieldGroupRow>& rows)
{
    return routeRowsFromJson(value, rows);
}

QJsonArray fieldGroupRouteRowsToJson(const std::vector<SendFieldGroupRow>& rows)
{
    return routeRowsToJson(rows);
}

QJsonArray fieldGroupRouteRowsToJson(const std::vector<SidechainFieldGroupRow>& rows)
{
    return routeRowsToJson(rows);
}

FieldGroupScope toFieldGroupScope(PlatformScope scope)
{
    return scope ? FieldGroupScope{toFieldGroupGuid(*scope)} : std::nullopt;
}

FieldGroupProjectView buildFieldGroupProjectView(const ProjectData& project)
{
    return buildFieldGroupProjectView(project, [](const ProjectItem& item) {
        return &item.fieldGroups;
    });
}

FieldGroupProjectView buildFieldGroupProjectView(
    const ProjectData& project,
    const harken::studio::bridge::CanonicalRuntimeProjectSourceIndexV1& source,
    const std::function<const DefinitionFieldGroups*(
        const ProjectItem&)>& groupsForDefinition)
{
    using namespace harken::studio::project_schema;
    using namespace harken::studio::bridge;
    FieldGroupProjectView result;
    result.diagnostics = source.structureDiagnostics;
    const auto fail = [&](ProjectInputDiagnosticCode code, const QString& message,
                          const ProjectItem* item, const QString& field) {
        result.diagnostics.push_back(
            {code, message, item ? item->guid() : QUuid{}, {}, field});
    };
    if (!source.valid || !source.duplicateGuids.empty()) {
        if (result.diagnostics.empty())
            fail(ProjectInputDiagnosticCode::DuplicateIdentity,
                 QStringLiteral("Project source identity is ambiguous"),
                 nullptr, QStringLiteral("guid"));
        return result;
    }
    std::map<const ProjectItem*, AuthoringGuid> identities;
    for (const auto& [guid, item] : source.byGuid)
        identities.emplace(item, guid);
    for (const auto& [guid, item] : source.byGuid) {
        auto kind = FieldGroupReferenceKind::Other;
        if (item->type == ProjectItem::Type::Bus)
            kind = FieldGroupReferenceKind::Bus;
        else if (item->type == ProjectItem::Type::Attenuation)
            kind = FieldGroupReferenceKind::Attenuation;
        else if (item->type == ProjectItem::Type::Effect)
            kind = FieldGroupReferenceKind::Effect;
        else if (item->type == ProjectItem::Type::Conversion)
            kind = FieldGroupReferenceKind::Conversion;
        result.referenceTargets.push_back({guid, kind});
    }
    for (ProjectItem* item : source.definitions) {
        const auto identity = identities.find(item);
        if (identity == identities.end()) {
            fail(ProjectInputDiagnosticCode::MissingIdentity,
                 QStringLiteral("Field group definition has no authoring GUID"),
                 item, QStringLiteral("guid"));
            continue;
        }
        const ProjectItem* parent = source.parentDefinition.at(item);
        AuthoringGuid parentGuid{};
        if (parent) {
            const auto parentIdentity = identities.find(parent);
            if (parentIdentity == identities.end()) {
                fail(ProjectInputDiagnosticCode::MissingIdentity,
                     QStringLiteral("Field group parent has no authoring GUID"),
                     item, QStringLiteral("parent"));
                continue;
            }
            parentGuid = parentIdentity->second;
        }
        if (item->parentRef.hasGuid()
            && (item->parentRef.kind != ParentRef::Kind::Item
                || !parent || item->parentRef.guid != parent->guid())) {
            fail(ProjectInputDiagnosticCode::MissingReference,
                 QStringLiteral("Field group parent reference is not attached to its ownership parent"),
                 item, QStringLiteral("parentRef"));
            continue;
        }
        const auto* groups = groupsForDefinition ? groupsForDefinition(*item) : nullptr;
        if (!groups) {
            fail(ProjectInputDiagnosticCode::MissingReference,
                 QStringLiteral("Field group definition state is missing"),
                 item, QStringLiteral("fieldGroups"));
            continue;
        }
        const auto validatePlatforms = [&](const auto& authored) {
            for (const auto& [platform, state] : authored.platforms) {
                if (!ProjectPlatformSemantics::find(project.platforms, fromFieldGroupGuid(platform)))
                    fail(ProjectInputDiagnosticCode::MissingReference,
                         QStringLiteral("Field group platform ID does not belong to the project"),
                         item, QStringLiteral("fieldGroups.platforms"));
            }
        };
        validatePlatforms(groups->output);
        validatePlatforms(groups->send);
        validatePlatforms(groups->spatialRating);
        validatePlatforms(groups->effects);
        validatePlatforms(groups->conversion);
        validatePlatforms(groups->mediaLoading);
        auto definition = fieldGroupDefinitionView(*item);
        definition.guid = identity->second;
        definition.parentGuid = parentGuid;
        definition.groups = groups;
        result.definitions.push_back(definition);
    }
    if (!result.ok()) {
        result.definitions.clear();
        result.referenceTargets.clear();
    }
    return result;
}

FieldGroupProjectView buildFieldGroupProjectView(
    const ProjectData& project,
    const std::function<const DefinitionFieldGroups*(
        const ProjectItem&)>& groupsForDefinition)
{
    const auto source = harken::studio::bridge::canonicalRuntimeProjectSourceIndex(project);
    return buildFieldGroupProjectView(project, *source, groupsForDefinition);
}

FieldGroupProjectView buildFieldGroupProjectView(
    const ProjectData& project,
    const harken::studio::bridge::CanonicalRuntimeProjectSourceIndexV1& source)
{
    return buildFieldGroupProjectView(project, source, [](const ProjectItem& item) {
        return &item.fieldGroups;
    });
}

FieldGroupEffectiveSnapshot buildFieldGroupEffectiveSnapshot(
    const ProjectData& project, FieldGroupScope scope)
{
    return buildFieldGroupEffectiveSnapshot(project, scope, [](const ProjectItem& item) {
        return &item.fieldGroups;
    });
}

FieldGroupEffectiveSnapshot buildFieldGroupEffectiveSnapshot(
    const ProjectData& project, FieldGroupScope scope,
    const std::function<const DefinitionFieldGroups*(const ProjectItem&)>& groupsForDefinition)
{
    const auto source = harken::studio::bridge::canonicalRuntimeProjectSourceIndex(project);
    return buildFieldGroupEffectiveSnapshot(project, scope, *source, groupsForDefinition);
}

FieldGroupEffectiveSnapshot buildFieldGroupEffectiveSnapshot(
    const ProjectData& project, FieldGroupScope scope,
    const harken::studio::bridge::CanonicalRuntimeProjectSourceIndexV1& source)
{
    return buildFieldGroupEffectiveSnapshot(project, scope, source, [](const ProjectItem& item) {
        return &item.fieldGroups;
    });
}

FieldGroupEffectiveSnapshot buildFieldGroupEffectiveSnapshot(
    const ProjectData& project, FieldGroupScope scope,
    const harken::studio::bridge::CanonicalRuntimeProjectSourceIndexV1& source,
    const std::function<const DefinitionFieldGroups*(const ProjectItem&)>& groupsForDefinition)
{
    using namespace harken::studio::project_schema;
    using namespace harken::studio::bridge;
    FieldGroupEffectiveSnapshot result;
    result.scope = scope;
    const auto view = buildFieldGroupProjectView(project, source, groupsForDefinition);
    result.diagnostics = view.diagnostics;
    if (!view.ok()) return result;
    const auto fail = [&](const QString& message, AuthoringGuid definition = {},
                          const QString& field = QStringLiteral("fieldGroups")) {
        result.diagnostics.push_back({ProjectInputDiagnosticCode::FrontEndRejected,
            message, fromFieldGroupGuid(definition), {}, field});
    };
    if (!IsFieldGroupScopeValid(scope)
        || (scope && !ProjectPlatformSemantics::find(project.platforms, fromFieldGroupGuid(*scope)))) {
        fail(QStringLiteral("Field group platform is invalid"));
        return result;
    }
    const auto* master = project.busses().empty() ? nullptr : project.busses().front().rootItem.get();
    if (!master || master->type != ProjectItem::Type::Bus || master->guid().isNull()
        || !source.byGuid.contains(toFieldGroupGuid(master->guid()))) {
        fail(QStringLiteral("Project Master Bus must have a valid persistent GUID"));
        return result;
    }
    const auto append = [&](const std::vector<FieldGroupDiagnostic>& diagnostics,
                            AuthoringGuid definition) {
        for (const auto& diagnostic : diagnostics) {
            fail(QStringLiteral("Field group resolution failed (%1)")
                     .arg(static_cast<unsigned>(diagnostic.code)),
                 IsNull(diagnostic.definition) ? definition : diagnostic.definition,
                 QString::fromUtf8(diagnostic.field.data(),
                                   static_cast<qsizetype>(diagnostic.field.size())));
        }
    };
    const FieldGroupResolver resolver(view.definitions, toFieldGroupGuid(master->guid()));
    append(resolver.diagnostics(), {});
    if (!result.ok()) return result;
    const FieldGroupReferenceCatalog references(view.referenceTargets);
    for (const auto& definition : view.definitions) {
        const auto output = resolver.Resolve(definition.guid, scope, FieldGroupId::Output);
        const auto send = resolver.Resolve(definition.guid, scope, FieldGroupId::Send);
        const auto sidechain = resolver.Resolve(definition.guid, scope, FieldGroupId::Sidechain);
        const auto spatial = resolver.Resolve(definition.guid, scope, FieldGroupId::SpatialRating);
        const auto effects = resolver.Resolve(definition.guid, scope, FieldGroupId::Effect);
        const auto conversion = resolver.Resolve(definition.guid, scope, FieldGroupId::Conversion);
        const auto mediaLoading = resolver.Resolve(definition.guid, scope, FieldGroupId::MediaLoading);
        for (const auto* resolved : {&output, &send, &sidechain, &spatial, &effects, &conversion, &mediaLoading}) {
            append(resolved->diagnostics, definition.guid);
            if (resolved->value)
                append(references.Validate(resolved->value->group,
                    resolved->value->payload), definition.guid);
        }
        if (!output.ok() || !send.ok() || !sidechain.ok() || !spatial.ok() || !effects.ok()
            || !conversion.ok() || !mediaLoading.ok()) continue;
        EffectiveDefinitionFieldGroups groups{
            std::get<OutputFieldGroup>(output.value->payload),
            std::get<SendFieldGroup>(send.value->payload),
            std::get<SpatialRatingFieldGroup>(spatial.value->payload),
            output.value->source, send.value->source, spatial.value->source,
            std::get<EffectFieldGroup>(effects.value->payload), effects.value->source,
            std::get<ConversionFieldGroup>(conversion.value->payload), conversion.value->source,
            std::get<SidechainFieldGroup>(sidechain.value->payload), sidechain.value->source,
            std::get<MediaLoadingValues>(mediaLoading.value->payload), mediaLoading.value->source};
        for (const auto& row : groups.send.sends)
            if (row.targetBusID == groups.output.outputBusRef)
                fail(QStringLiteral("A Send cannot target the effective Output"),
                     definition.guid, QStringLiteral("targetBusID"));
        for (const auto& row : groups.sidechain.sidechains)
            if (row.duckTarget && row.targetBusID == groups.output.outputBusRef)
                fail(QStringLiteral("Only a Sidechain with Target Ducking off can target the effective Output"),
                     definition.guid, QStringLiteral("targetBusID"));
        result.definitions.emplace(definition.guid, std::move(groups));
    }
    if (!result.ok()) {
        result.definitions.clear();
        return result;
    }
    result.objects.insert(source.byGuid.begin(), source.byGuid.end());
    return result;
}

FieldGroupEffectiveSnapshot buildFieldGroupEffectiveSnapshotForItems(
    const ProjectData& project, FieldGroupScope scope,
    const std::vector<const ProjectItem*>& items)
{
    using namespace harken::studio::project_schema;
    using namespace harken::studio::bridge;
    FieldGroupEffectiveSnapshot result;
    result.scope = scope;
    const auto fail = [&](const QString& message, AuthoringGuid definition = {},
                          const QString& field = QStringLiteral("fieldGroups")) {
        result.diagnostics.push_back({ProjectInputDiagnosticCode::FrontEndRejected,
            message, fromFieldGroupGuid(definition), {}, field});
    };
    if (!IsFieldGroupScopeValid(scope)
        || (scope && !ProjectPlatformSemantics::find(project.platforms, fromFieldGroupGuid(*scope)))) {
        fail(QStringLiteral("Field group platform is invalid"));
        return result;
    }
    const auto* master = project.busses().empty() ? nullptr : project.busses().front().rootItem.get();
    if (!master || master->type != ProjectItem::Type::Bus || master->guid().isNull()) {
        fail(QStringLiteral("Project Master Bus must have a valid persistent GUID"));
        return result;
    }
    const auto& registry = project.registry();
    const auto masterGuid = toFieldGroupGuid(master->guid());
    result.objects.emplace(masterGuid, master);

    const auto definitionParent = [](const ProjectItem* item) -> const ProjectItem* {
        for (const ProjectItem* parent = item ? item->parent() : nullptr; parent; parent = parent->parent()) {
            if (PlayablePropertyAuthoringV1::isFieldGroupDefinitionType(parent->type))
                return parent;
        }
        return nullptr;
    };

    QSet<const ProjectItem*> contextItems;
    for (const ProjectItem* item : items) {
        for (const ProjectItem* current = item; current; current = current->parent()) {
            if (PlayablePropertyAuthoringV1::isFieldGroupDefinitionType(current->type))
                contextItems.insert(current);
        }
    }
    if (contextItems.isEmpty())
        return result;

    std::vector<FieldGroupDefinitionView> views;
    views.reserve(static_cast<size_t>(contextItems.size()));
    for (const ProjectItem* item : contextItems) {
        if (item->guid().isNull()) {
            fail(QStringLiteral("Field group definition has no authoring GUID"), {}, QStringLiteral("guid"));
            continue;
        }
        const auto guid = toFieldGroupGuid(item->guid());
        result.objects.emplace(guid, item);
        auto definition = fieldGroupDefinitionView(*item);
        const ProjectItem* parent = definitionParent(item);
        definition.parentGuid = parent ? toFieldGroupGuid(parent->guid()) : AuthoringGuid{};
        views.push_back(definition);
    }
    if (!result.ok())
        return result;

    const auto append = [&](const std::vector<FieldGroupDiagnostic>& diagnostics,
                            AuthoringGuid definition) {
        for (const auto& diagnostic : diagnostics) {
            fail(QStringLiteral("Field group resolution failed (%1)")
                     .arg(static_cast<unsigned>(diagnostic.code)),
                 IsNull(diagnostic.definition) ? definition : diagnostic.definition,
                 QString::fromUtf8(diagnostic.field.data(),
                                   static_cast<qsizetype>(diagnostic.field.size())));
        }
    };
    const auto recordTarget = [&](AuthoringGuid targetGuid, ProjectItem::Type expectedType,
                                  AuthoringGuid definition, const QString& field) {
        if (IsNull(targetGuid))
            return;
        const ProjectItem* target = registry.item(fromFieldGroupGuid(targetGuid));
        if (!target || target->type != expectedType) {
            fail(QStringLiteral("Field group reference target is missing or invalid"), definition, field);
            return;
        }
        result.objects.emplace(targetGuid, target);
    };

    const FieldGroupResolver resolver(views, masterGuid);
    append(resolver.diagnostics(), {});
    if (!result.ok())
        return result;

    for (const auto& definition : views) {
        const auto output = resolver.Resolve(definition.guid, scope, FieldGroupId::Output);
        const auto send = resolver.Resolve(definition.guid, scope, FieldGroupId::Send);
        const auto sidechain = resolver.Resolve(definition.guid, scope, FieldGroupId::Sidechain);
        const auto spatial = resolver.Resolve(definition.guid, scope, FieldGroupId::SpatialRating);
        const auto effects = resolver.Resolve(definition.guid, scope, FieldGroupId::Effect);
        const auto conversion = resolver.Resolve(definition.guid, scope, FieldGroupId::Conversion);
        const auto mediaLoading = resolver.Resolve(definition.guid, scope, FieldGroupId::MediaLoading);
        for (const auto* resolved : {&output, &send, &sidechain, &spatial, &effects, &conversion, &mediaLoading})
            append(resolved->diagnostics, definition.guid);
        if (!output.ok() || !send.ok() || !sidechain.ok() || !spatial.ok() || !effects.ok()
            || !conversion.ok() || !mediaLoading.ok())
            continue;
        EffectiveDefinitionFieldGroups groups{
            std::get<OutputFieldGroup>(output.value->payload),
            std::get<SendFieldGroup>(send.value->payload),
            std::get<SpatialRatingFieldGroup>(spatial.value->payload),
            output.value->source, send.value->source, spatial.value->source,
            std::get<EffectFieldGroup>(effects.value->payload), effects.value->source,
            std::get<ConversionFieldGroup>(conversion.value->payload), conversion.value->source,
            std::get<SidechainFieldGroup>(sidechain.value->payload), sidechain.value->source,
            std::get<MediaLoadingValues>(mediaLoading.value->payload), mediaLoading.value->source};
        recordTarget(groups.output.outputBusRef, ProjectItem::Type::Bus,
                     definition.guid, QStringLiteral("outputBusRef"));
        recordTarget(groups.spatialRating.spatialAttenuationRef, ProjectItem::Type::Attenuation,
                     definition.guid, QStringLiteral("spatial.attenuationRef"));
        recordTarget(groups.conversion.settingsRef, ProjectItem::Type::Conversion,
                     definition.guid, QStringLiteral("settingsRef"));
        for (const auto& entry : groups.effects.effects.entries()) {
            if (entry.mode == EffectMode::Shared && !entry.effectGuid.isNull())
                recordTarget(toFieldGroupGuid(entry.effectGuid), ProjectItem::Type::Effect,
                             definition.guid, QStringLiteral("effectRef"));
        }
        for (const auto& row : groups.send.sends) {
            recordTarget(row.targetBusID, ProjectItem::Type::Bus,
                         definition.guid, QStringLiteral("targetBusID"));
            if (row.targetBusID == groups.output.outputBusRef)
                fail(QStringLiteral("A Send cannot target the effective Output"),
                     definition.guid, QStringLiteral("targetBusID"));
        }
        for (const auto& row : groups.sidechain.sidechains) {
            recordTarget(row.targetBusID, ProjectItem::Type::Bus,
                         definition.guid, QStringLiteral("targetBusID"));
            if (row.duckTarget && row.targetBusID == groups.output.outputBusRef)
                fail(QStringLiteral("Only a Sidechain with Target Ducking off can target the effective Output"),
                     definition.guid, QStringLiteral("targetBusID"));
        }
        result.definitions.emplace(definition.guid, std::move(groups));
    }
    if (!result.ok())
        result.definitions.clear();
    return result;
}

}
