#include "FieldGroupInspectorView.h"

#include "Tooling/Harkenizer/Core/CanonicalRuntimeProjectAdapterPrivate.h"
#include "Core/ProjectTypes.h"
#include "Core/FieldGroupJson.h"
#include "Core/FieldGroupProjectAdapter.h"

#include <QJsonArray>
#include <QJsonDocument>

#include <algorithm>

namespace harken::studio {
namespace {

QVariant payloadField(const FieldGroupPayload& payload, const QString& field)
{
    QVariant result;
    std::visit([&](const auto& group) {
        VisitFieldGroupFields(group, [&](auto, const char* name, const auto& value) {
            if (field != QLatin1String(name)) return;
            using Value = std::remove_cvref_t<decltype(value)>;
            if constexpr (std::is_same_v<Value, harken::studio::project_schema::AuthoringGuid>)
                result = fromFieldGroupGuid(value);
            else if constexpr (std::is_same_v<Value, EffectChainLedger>)
                result = value.toJson().toVariantList();
            else if constexpr (std::is_same_v<Value, std::vector<SendFieldGroupRow>>
                               || std::is_same_v<Value, std::vector<SidechainFieldGroupRow>>)
                result = fieldGroupRouteRowsToJson(value).toVariantList();
            else
                result = value;
        });
    }, payload);
    return result;
}

QString platformName(const ProjectData& project, const ProjectPlatformId& id)
{
    const auto* platform = ProjectPlatformSemantics::find(project.platforms, id);
    return platform ? platform->name : ProjectPlatformSemantics::idString(id);
}

}

const FieldGroupInspectorScopeView* FieldGroupInspectorView::displayed() const
{
    const auto current = std::find_if(perScope.begin(), perScope.end(), [this](const auto& target) {
        return target.scope && fromFieldGroupGuid(*target.scope) == context.primary;
    });
    if (current != perScope.end()) return &*current;
    return perScope.empty() ? nullptr : &perScope.front();
}

FieldGroupInspectorFieldView FieldGroupInspectorView::field(const QString& fieldName) const
{
    FieldGroupInspectorFieldView result;
    if (!valid || perScope.empty() || FieldGroupForField(fieldName.toStdString()) != group) return result;
    result.valid = true;
    result.perScope.reserve(static_cast<qsizetype>(perScope.size()));
    for (const auto& target : perScope) {
        const auto value = payloadField(target.resolved.payload, fieldName);
        if (&target == displayed()) result.value = value;
        result.perScope.append({target.scope, value});
    }
    if (shared) result.shared = payloadField(shared->payload, fieldName);
    return result;
}

QJsonObject FieldGroupInspectorView::actionArgs(PlatformScope platform) const
{
    if (!valid) return {};
    std::string json;
    std::string error;
    if (!WriteFieldGroupsJson(expectedBefore, json, error)) return {};
    QJsonObject result{
        {QStringLiteral("definition_guid"), definition.toString(QUuid::WithoutBraces)},
        {QStringLiteral("group"), QString::fromLatin1(FieldGroupName(group).data())},
        {QStringLiteral("expected_before"), QJsonDocument::fromJson(QByteArray::fromStdString(json)).object()}};
    if (platform)
        result.insert(QStringLiteral("platform_ids"), QJsonArray{ProjectPlatformSemantics::idString(*platform)});
    else
        result.insert(QStringLiteral("scope"), QStringLiteral("Shared"));
    return result;
}

std::optional<EffectChainLedger> FieldGroupInspectorView::effectChain() const
{
    if (!valid || group != FieldGroupId::Effect) return {};
    return EffectChainLedger::fromJson(QJsonArray::fromVariantList(field(QStringLiteral("effects")).value.toList()));
}

FieldGroupEditScopes fieldGroupEditScopes(PlatformScope platform)
{
    FieldGroupEditScopes scopes;
    if (platform) scopes.platforms.push_back(toFieldGroupGuid(*platform));
    else scopes.shared = true;
    return scopes;
}

FieldGroupInspectorView buildFieldGroupInspectorView(
    const ProjectData& project, const QUuid& definition,
    FieldGroupId group, const PlatformContext& context)
{
    return FieldGroupInspectorRead(project).read(definition, group, context);
}

FieldGroupInspectorRead::FieldGroupInspectorRead(const ProjectData& project)
    : project_(project)
    , source_(bridge::canonicalRuntimeProjectSourceIndex(project))
    , view_(buildFieldGroupProjectView(project, *source_))
    , resolver_(view_.definitions, project.busses().empty() || !project.busses().front().rootItem
        ? project_schema::AuthoringGuid{} : toFieldGroupGuid(project.busses().front().rootItem->guid()))
{}

FieldGroupInspectorView FieldGroupInspectorRead::read(
    const QUuid& definition, FieldGroupId group, const PlatformContext& context)
{
    const auto& project = project_;
    FieldGroupInspectorView result;
    result.definition = definition;
    result.group = group;
    result.context = context;
    if (definition.isNull() || FieldGroupName(group).empty()) {
        result.diagnostics.append(QStringLiteral("Select a valid definition and field group"));
        return result;
    }
    const auto current = currentWorldPlatformScope(context);
    if (current && !ProjectPlatformSemantics::find(project.platforms, *current)) {
        result.diagnostics.append(QStringLiteral("Select a valid project target platform"));
        return result;
    }
    const auto& view = view_;
    for (const auto& diagnostic : view.diagnostics)
        result.diagnostics.append(diagnostic.message);
    if (!view.ok()) return result;
    const auto guid = toFieldGroupGuid(definition);
    const auto authored = std::find_if(view.definitions.begin(), view.definitions.end(),
        [&](const FieldGroupDefinitionView& candidate) { return candidate.guid == guid; });
    if (authored == view.definitions.end()) {
        result.diagnostics.append(QStringLiteral("This object is not a field group definition"));
        return result;
    }
    result.expectedBefore = *authored->groups;
    result.canInherit = !harken::studio::project_schema::IsNull(authored->parentGuid);
    for (auto* item = source_->byQtGuid.at(definition); item; item = source_->parentDefinition.at(item))
        result.ancestry.append(item->guid());
    const auto* master = project.busses().empty() ? nullptr : project.busses().front().rootItem.get();
    if (!master || master->type != ProjectItem::Type::Bus || master->guid().isNull()) {
        result.diagnostics.append(QStringLiteral("Project Master Bus must have a valid persistent GUID"));
        return result;
    }
    std::vector<FieldGroupScope> scopes;
    if (current) scopes.push_back(toFieldGroupGuid(*current));
    for (const auto scope : scopes) {
        const auto [diagnostics, inserted] = scopeDiagnostics_.try_emplace(scope);
        if (inserted) {
            const auto snapshot = buildFieldGroupEffectiveSnapshot(project, scope, *source_);
            for (const auto& diagnostic : snapshot.diagnostics)
                diagnostics->second.append(QStringLiteral("%1: %2").arg(platformName(project, *current), diagnostic.message));
        }
        if (!diagnostics->second.empty()) {
            result.diagnostics.append(diagnostics->second);
            result.perScope.clear();
            return result;
        }
        const auto resolved = resolver_.Resolve(guid, scope, group);
        if (!resolved.ok()) {
            result.diagnostics.append(QStringLiteral("The field group cannot be resolved"));
            result.perScope.clear();
            return result;
        }
        result.perScope.push_back({scope, *resolved.value});
    }
    if (result.perScope.empty()) {
        result.diagnostics.append(QStringLiteral("The project has no target platforms"));
        return result;
    }
    if (IsFieldGroupRowList(group)) {
        const auto resolved = resolver_.Resolve(guid, std::nullopt, group);
        if (!resolved.ok()) {
            result.diagnostics.append(QStringLiteral("The field group cannot be resolved"));
            result.perScope.clear();
            return result;
        }
        result.shared = *resolved.value;
    }
    result.effectiveInherit = result.displayed()->resolved.effectiveInherit;
    result.fieldsEditable = !result.canInherit || !result.effectiveInherit;
    result.valid = true;
    return result;
}

}
