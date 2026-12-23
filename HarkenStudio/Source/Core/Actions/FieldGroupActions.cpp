#include "../ActionManager.h"
#include "../ObjectCommand.h"
#include "../CommandSchemas.h"
#include "../ObjectRegistry.h"
#include "../ProjectManager.h"
#include "../FieldGroupEditing.h"
#include "../FieldGroupJson.h"
#include "../FieldGroupProjectAdapter.h"
#include "../CommandErrors.h"

#include <QJsonDocument>

namespace harken::studio {
namespace {

using Property = harkenplayableproperties::PlayablePropertyIdV1;
using Guid = harken::studio::project_schema::AuthoringGuid;

ActionResult invalid(const QString& message)
{
    return {false, {}, CommandError::kInvalidArguments, message};
}

ActionResult executeGroupEdit(ProjectManager* manager, const QString& action,
                              const QJsonObject& args)
{
    if (!manager || !manager->currentProject())
        return {false, {}, CommandError::kNoProjectOpen, QStringLiteral("No project open")};
    auto& project = *manager->currentProject();
    const auto resolved = resolveObject(&project, args.value(QStringLiteral("definition_id")).toString());
    if (!resolved.item)
        return {false, {}, resolved.code, resolved.message};
    FieldGroupEditRequest request;
    request.definition = resolved.item->guid();
    const auto groupName = args.value(QStringLiteral("group")).toString();
    if (groupName == QStringLiteral("output")) request.group = FieldGroupId::Output;
    else if (groupName == QStringLiteral("send")) request.group = FieldGroupId::Send;
    else if (groupName == QStringLiteral("sidechain")) request.group = FieldGroupId::Sidechain;
    else if (groupName == QStringLiteral("spatialRating")) request.group = FieldGroupId::SpatialRating;
    else if (groupName == QStringLiteral("effect")) request.group = FieldGroupId::Effect;
    else if (groupName == QStringLiteral("conversion")) request.group = FieldGroupId::Conversion;
    else if (groupName == QStringLiteral("mediaLoading")) request.group = FieldGroupId::MediaLoading;
    else return invalid(QStringLiteral("Unknown field group"));
    if (args.value(QStringLiteral("scope")) == QJsonValue(QStringLiteral("Shared"))) {
        if (args.contains(QStringLiteral("platform_ids")))
            return invalid(QStringLiteral("Shared and platform scopes are mutually exclusive"));
        request.scopes.shared = true;
    } else {
        if (args.contains(QStringLiteral("scope")) || !args.value(QStringLiteral("platform_ids")).isArray())
            return invalid(QStringLiteral("Specify Shared scope or an explicit platform list"));
        for (const auto& entry : args.value(QStringLiteral("platform_ids")).toArray()) {
            const auto platform = ProjectPlatformSemantics::parseId(entry.toString());
            if (!entry.isString() || !platform
                || !ProjectPlatformSemantics::find(project.platforms, *platform))
                return invalid(QStringLiteral("Unknown project platform ID"));
            request.scopes.platforms.push_back(toFieldGroupGuid(*platform));
        }
    }
    if (args.contains(QStringLiteral("expected_before"))) {
        if (!args.value(QStringLiteral("expected_before")).isObject())
            return invalid(QStringLiteral("expected_before must contain field groups"));
        DefinitionFieldGroups expected;
        std::string error;
        const auto text = QJsonDocument(args.value(QStringLiteral("expected_before")).toObject()).toJson(QJsonDocument::Compact);
        if (!ReadFieldGroupsJson(text.toStdString(), expected, error))
            return invalid(QString::fromStdString(error));
        request.expectedBefore = std::move(expected);
    }
    if (action == QStringLiteral("set_field_group_mode")) {
        const auto mode = args.value(QStringLiteral("mode")).toString();
        if (mode == QStringLiteral("Local")) request.operation = SetFieldGroupMode{FieldGroupMode::Local};
        else if (mode == QStringLiteral("Inherit")) request.operation = SetFieldGroupMode{FieldGroupMode::Inherit};
        else return invalid(QStringLiteral("Unknown field group mode"));
    } else if (action == QStringLiteral("rebuild_field_group_local")) {
        request.operation = RebuildLocalFieldGroup{};
    } else if (action == QStringLiteral("replace_field_group_sends")) {
        SendFieldGroup sends;
        if (!fieldGroupRouteRowsFromJson(args.value(QStringLiteral("sends")), sends.sends))
            return invalid(QStringLiteral("sends must be a complete array of rows"));
        request.operation = ReplaceFieldGroupSends{std::move(sends)};
    } else if (action == QStringLiteral("replace_field_group_sidechains")) {
        SidechainFieldGroup sidechains;
        if (!fieldGroupRouteRowsFromJson(args.value(QStringLiteral("sidechains")), sidechains.sidechains))
            return invalid(QStringLiteral("sidechains must be a complete array of rows"));
        request.operation = ReplaceFieldGroupSidechains{std::move(sidechains)};
    } else if (action == QStringLiteral("replace_field_group_effects")) {
        if (!args.value(QStringLiteral("effects")).isArray())
            return invalid(QStringLiteral("effects must be a complete array"));
        EffectFieldGroup effects{EffectChainLedger::fromJson(args.value(QStringLiteral("effects")).toArray())};
        if (!ValidateFieldGroupPayload(FieldGroupId::Effect, effects).empty())
            return invalid(QStringLiteral("Invalid effect chain"));
        QList<QUuid> effectIds;
        for (const auto& effect : effects.effects.entries()) effectIds.append(effect.guid);
        if (!project.registry().subobjectIdsAvailable(effectIds, request.definition, ObjectKind::Effect))
            return {false, {}, CommandError::kIdInUse, QStringLiteral("Effect guid is already in use")};
        request.operation = ReplaceFieldGroupEffects{std::move(effects)};
    } else if (request.group == FieldGroupId::MediaLoading) {
        const auto name = args.value(QStringLiteral("field")).toString();
        MediaLoadingField field;
        if (name == QLatin1String("separateMediaFile")) field = MediaLoadingField::SeparateMediaFile;
        else if (name == QLatin1String("stream")) field = MediaLoadingField::Stream;
        else return invalid(QStringLiteral("Unknown Media Loading field"));
        if (action == QLatin1String("clear_field_group_field_override")) {
            request.operation = ClearMediaLoadingOverride{};
        } else {
            const auto value = args.value(QStringLiteral("value"));
            if (!value.isBool()) return invalid(QStringLiteral("Media Loading fields require a boolean"));
            request.operation = SetMediaLoadingField{field, value.toBool()};
        }
    } else if (request.group == FieldGroupId::Conversion) {
        if (args.value(QStringLiteral("field")) != QJsonValue(QStringLiteral("settingsRef")))
            return invalid(QStringLiteral("Conversion only supports settingsRef edits"));
        if (action == QStringLiteral("clear_field_group_field_override")) {
            request.operation = ClearConversionFieldGroupOverride{};
        } else {
            Guid ref{};
            const auto value = args.value(QStringLiteral("value"));
            if (!value.isNull() && !parseFieldGroupGuid(value, ref))
                return invalid(QStringLiteral("Conversion settings must be a GUID or null"));
            request.operation = SetConversionFieldGroup{ConversionFieldGroup{ref}};
        }
    } else {
        const auto name = args.value(QStringLiteral("field")).toString();
        const auto* field = PlayablePropertyAuthoringV1::fieldByJsonKey(name);
        if (!field && name != QStringLiteral("effects")) return invalid(QStringLiteral("Unknown group field"));
        SetFieldGroupField edit{field ? static_cast<Property>(field->id) : Property::SignalGraph, 0.0f};
        if (action == QStringLiteral("clear_field_group_field_override")) {
            request.operation = ClearFieldGroupFieldOverride{edit.property};
        } else {
            const auto value = args.value(QStringLiteral("value"));
            if (edit.property == Property::OutputBusRef || edit.property == Property::SpatialAttenuationRef) {
                Guid ref{};
                if (!(value.isNull() && edit.property == Property::OutputBusRef) && !parseFieldGroupGuid(value, ref))
                    return invalid(QStringLiteral("Group reference must be a GUID"));
                edit.value = ref;
            } else if (edit.property == Property::SpatialIs3DEnabled) {
                if (!value.isBool()) return invalid(QStringLiteral("Group field must be a boolean"));
                edit.value = value.toBool();
            } else {
                if (!value.isDouble()) return invalid(QStringLiteral("Group field must be a number"));
                edit.value = static_cast<float>(value.toDouble());
            }
            request.operation = edit;
        }
    }
    const auto prepared = prepareFieldGroupEdit(project, request);
    if (!prepared.ok()) {
        QJsonArray diagnostics;
        for (const auto& error : prepared.diagnostics) {
            QJsonObject detail{
                {"id", error.definition.toString(QUuid::WithoutBraces).toLower()},
                {"message", error.message}, {"field", error.field},
                {"scope", error.scope ? ProjectPlatformSemantics::idString(fromFieldGroupGuid(*error.scope))
                                       : QStringLiteral("Shared")}};
            if (error.group)
                detail.insert(QStringLiteral("group"), QString::fromLatin1(FieldGroupName(*error.group).data()));
            if (error.row) detail.insert(QStringLiteral("row"), static_cast<qint64>(*error.row));
            if (!harken::studio::project_schema::IsNull(error.relatedGuid))
                detail.insert(QStringLiteral("reference_id"), fromFieldGroupGuid(error.relatedGuid).toString(QUuid::WithoutBraces));
            diagnostics.append(detail);
        }
        return {false, {{"diagnostics", diagnostics}}, CommandError::kFieldGroupRejected,
                prepared.diagnostics.front().message};
    }
    ActionResult result;
    result.success = true;
    result.data.insert(QStringLiteral("changed"), prepared.changed);
    if (!prepared.changed) return result;
    auto* item = project.registry().item(request.definition);
    if (!item || !manager->restoreFieldGroupsInternal(item, *prepared.after,
                                                      prepared.before, ActionManager::instance().executeOriginator()))
        return {false, {}, CommandError::kFieldGroupRejected, QStringLiteral("Field group state changed before commit")};
    const auto projectId = project.projectId;
    const auto restore = [manager, projectId, guid = request.definition](
                             const DefinitionFieldGroups& from, const DefinitionFieldGroups& to) {
        auto* current = manager->currentProject();
        if (!current || current->projectId != projectId) return;
        if (auto* target = current->registry().item(guid))
            manager->restoreFieldGroupsInternal(target, to, from);
    };
    result.undoText = QStringLiteral("Edit Field Group");
    result.undoFn = [restore, before = *prepared.before, after = *prepared.after] { restore(after, before); };
    result.redoFn = [restore, before = *prepared.before, after = *prepared.after] { restore(before, after); };
    result.authoringWriteSet = QSet<QUuid>{request.definition};
    return result;
}

}

void registerFieldGroupActions(ActionManager& manager, ProjectManager* projectManager)
{
    for (const auto* name : {"set_field_group_mode", "set_field_group_field",
                             "replace_field_group_sends", "replace_field_group_sidechains",
                             "replace_field_group_effects", "rebuild_field_group_local",
                             "clear_field_group_field_override"}) {
        ActionDef action;
        action.id = QLatin1String(name);
        action.displayName = action.id;
        action.category = QStringLiteral("project");
        action.paramSchema = commandInputSchema(action.id);
        action.handler = [projectManager, id = action.id](const QJsonObject& args) {
            return executeGroupEdit(projectManager, id, args);
        };
        manager.registerAction(action);
    }
}

}
