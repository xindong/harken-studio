#include "Core/Components/VSelection.h"
#include "FieldGroupEditing.h"

#include "Tooling/Harkenizer/Core/CanonicalRuntimeProjectAdapterPrivate.h"
#include "Components/VTrack.h"
#include "Components/VSegment.h"
#include "Components/VMixNode.h"
#include "PlayablePropertyAuthoringV1.h"
#include "ProjectTypes.h"
#include "FieldGroupProjectAdapter.h"
#include "FieldGroupDerivedView.h"
#include "ObjectRegistry.h"

#include <algorithm>
#include <array>
#include <map>
#include <set>
#include <type_traits>
#include <utility>

namespace harken::studio {
namespace {

using Guid = harken::studio::project_schema::AuthoringGuid;
using Property = harkenplayableproperties::PlayablePropertyIdV1;
using EditCode = FieldGroupEditDiagnosticCode;
using Diagnostics = std::vector<FieldGroupEditDiagnostic>;
using SourceIndex = harken::studio::bridge::CanonicalRuntimeProjectSourceIndexV1;

struct EditingContext {
    std::shared_ptr<const SourceIndex> source;
    std::map<const ProjectItem*, Guid> identities;
    FieldGroupProjectView view;
    Guid masterBus;
    std::vector<Guid> platforms;
    Diagnostics diagnostics;
};

void addDiagnostic(Diagnostics& diagnostics, EditCode code, const QString& message,
                   const QUuid& definition = {}, std::optional<FieldGroupId> group = {},
                   FieldGroupScope scope = {}, const QString& field = {},
                   std::optional<std::size_t> row = {}, Guid related = {})
{
    diagnostics.push_back({code, message, definition, group, scope, field, row, related, {}});
}

QString fieldName(Property property)
{
    if (property == Property::SignalGraph) return QStringLiteral("effects");
    for (const auto& entry : harkenplayableproperties::kPlayablePropertyRegistryV1)
        if (entry.id == property) return QString::fromLatin1(entry.name);
    return {};
}

QString groupMessage(FieldGroupDiagnosticCode code)
{
    switch (code) {
    case FieldGroupDiagnosticCode::MissingReference:
        return QStringLiteral("Referenced object does not exist");
    case FieldGroupDiagnosticCode::WrongReferenceKind:
        return QStringLiteral("Referenced object has an incompatible type");
    case FieldGroupDiagnosticCode::DuplicateSendTarget:
        return QStringLiteral("A target can have only one route with the same Type and Target Ducking setting");
    case FieldGroupDiagnosticCode::MissingLocalHistory:
        return QStringLiteral("A local or root field group requires a complete current value");
    case FieldGroupDiagnosticCode::EmptyRequiredReference:
        return QStringLiteral("A Bus reference is required");
    case FieldGroupDiagnosticCode::InvalidValue:
        return QStringLiteral("Field group value is outside its valid range");
    case FieldGroupDiagnosticCode::SharedUseShared:
        return QStringLiteral("Shared settings cannot use UseShared mode");
    case FieldGroupDiagnosticCode::InvalidPlatform:
        return QStringLiteral("Field group platform is invalid");
    case FieldGroupDiagnosticCode::InvalidMode:
        return QStringLiteral("Field group mode is invalid");
    default:
        return QStringLiteral("Field group state or ownership is invalid");
    }
}

void appendGroupDiagnostics(Diagnostics& diagnostics, const EditingContext& context,
                            const std::vector<FieldGroupDiagnostic>& errors,
                            std::optional<Guid> definition = {},
                            FieldGroupScope scope = {})
{
    for (const auto& error : errors) {
        const auto identity = definition.value_or(error.definition);
        const auto itemGuid = !context.source || context.source->byGuid.contains(identity)
            ? fromFieldGroupGuid(identity) : QUuid{};
        const bool referenceError = error.code == FieldGroupDiagnosticCode::MissingReference ||
                                    error.code == FieldGroupDiagnosticCode::WrongReferenceKind ||
                                    error.code == FieldGroupDiagnosticCode::DuplicateSendTarget ||
                                    error.code == FieldGroupDiagnosticCode::InvalidReferenceCatalog;
        diagnostics.push_back({
            referenceError ? EditCode::InvalidReference : EditCode::InvalidGroups,
            groupMessage(error.code),
            itemGuid,
            error.group, definition ? scope : error.scope,
            QString::fromUtf8(error.field.data(), static_cast<qsizetype>(error.field.size())),
            error.row, error.relatedGuid, error.code});
    }
}

void validateLegacyGroupState(const ProjectItem& item, Diagnostics& diagnostics)
{
    const auto validatePresence = [&](std::uint64_t bits, FieldGroupScope scope,
                                      const QString& field, std::optional<std::size_t> row = {}) {
        if ((bits & kFieldGroupPropertyMask) != 0)
            addDiagnostic(diagnostics, EditCode::InvalidGroups,
                QStringLiteral("Field group fields cannot use legacy property slots"),
                item.guid(), {}, scope, field, row);
    };
    const auto validatePlatforms = [&](const PlatformOverrideLedgerV1& ledger,
                                       const QString& field, std::optional<std::size_t> row = {}) {
        for (const auto& platform : ledger.rows)
            validatePresence(platform.properties.presence.bits, toFieldGroupGuid(platform.platformId), field, row);
    };
    if (PlayablePropertyAuthoringV1::isFieldGroupDefinitionType(item.type)) {
        validatePresence(item.playablePropertyPresence.bits, {},
                         QStringLiteral("playablePropertyPresence"));
        validatePlatforms(item.platformOverrides, QStringLiteral("platformOverrides"));
    } else if (item.fieldGroups != DefinitionFieldGroups{}) {
        addDiagnostic(diagnostics, EditCode::UnsupportedDefinition,
            QStringLiteral("This object type cannot author field groups"),
            item.guid(), {}, {}, QStringLiteral("fieldGroups"));
    }
    if (const auto* track = item.comp<VTrack>()) {
        for (std::size_t row = 0; row < track->clips.items.size(); ++row) {
            const auto& clip = track->clips.items[row];
            validatePresence(clip.playableProperties.presence.bits, {},
                             QStringLiteral("clips.playableProperties"), row);
            validatePlatforms(clip.platformOverrides,
                              QStringLiteral("clips.platformOverrides"), row);
        }
    }
}

EditingContext buildContext(const ProjectData& project,
                            std::span<const FieldGroupDefinitionSnapshot> replacements = {},
                            std::span<const FieldGroupParentSnapshot> parents = {})
{
    EditingContext context;
    for (const auto& platform : project.platforms)
        context.platforms.push_back(toFieldGroupGuid(platform.id));
    context.source = harken::studio::bridge::canonicalRuntimeProjectSourceIndex(project);
    if (!context.source->valid || !context.source->duplicateGuids.empty()) {
        for (const auto& diagnostic : context.source->structureDiagnostics)
            addDiagnostic(context.diagnostics, EditCode::InvalidProject, diagnostic.message,
                          diagnostic.itemGuid, {}, {}, diagnostic.field);
        if (context.diagnostics.empty())
            addDiagnostic(context.diagnostics, EditCode::InvalidProject,
                          QStringLiteral("Project ownership or identity is ambiguous"));
        return context;
    }
    for (const auto& [identity, item] : context.source->byGuid) {
        context.identities.emplace(item, identity);
        validateLegacyGroupState(*item, context.diagnostics);
    }
    std::map<QUuid, const DefinitionFieldGroups*> authored;
    for (const auto& replacement : replacements) {
        const auto item = context.source->byQtGuid.find(replacement.definition);
        if (item == context.source->byQtGuid.end()) {
            addDiagnostic(context.diagnostics, EditCode::UnknownDefinition,
                          QStringLiteral("Field group definition does not exist"),
                          replacement.definition);
        } else if (!PlayablePropertyAuthoringV1::isFieldGroupDefinitionType(item->second->type)) {
            addDiagnostic(context.diagnostics, EditCode::UnsupportedDefinition,
                          QStringLiteral("This object type cannot author field groups"),
                          replacement.definition);
        } else if (!authored.emplace(replacement.definition, &replacement.groups).second) {
            addDiagnostic(context.diagnostics, EditCode::InvalidOperation,
                          QStringLiteral("A definition cannot be replaced more than once"),
                          replacement.definition);
        }
    }
    if (!context.diagnostics.empty()) return context;
    context.view = buildFieldGroupProjectView(project, *context.source, [&](const ProjectItem& item) {
        const auto replacement = authored.find(item.guid());
        return replacement == authored.end() ? &item.fieldGroups : replacement->second;
    });
    for (const auto& diagnostic : context.view.diagnostics)
        addDiagnostic(context.diagnostics, EditCode::InvalidProject, diagnostic.message,
                      diagnostic.itemGuid, {}, {}, diagnostic.field);
    std::set<QUuid> moved;
    for (const auto& replacement : parents) {
        const auto found = std::find_if(context.view.definitions.begin(), context.view.definitions.end(),
            [&](const auto& definition) { return definition.guid == toFieldGroupGuid(replacement.definition); });
        if (found == context.view.definitions.end() || !moved.insert(replacement.definition).second) {
            addDiagnostic(context.diagnostics, EditCode::InvalidOperation,
                QStringLiteral("A parent replacement requires a distinct existing definition"),
                replacement.definition);
        } else {
            found->parentGuid = toFieldGroupGuid(replacement.parent);
        }
    }
    const auto* master = project.busses().empty() ? nullptr : project.busses().front().rootItem.get();
    if (!master || master->type != ProjectItem::Type::Bus || master->guid().isNull() ||
        !context.identities.contains(master)) {
        addDiagnostic(context.diagnostics, EditCode::InvalidMasterBus,
                      QStringLiteral("Project Master Bus must have a valid persistent GUID"));
    } else {
        context.masterBus = context.identities.at(master);
    }
    return context;
}

ProjectItem* findDefinition(const EditingContext& context, const QUuid& guid,
                            Diagnostics& diagnostics)
{
    const auto found = context.source->byQtGuid.find(guid);
    if (found == context.source->byQtGuid.end()) {
        addDiagnostic(diagnostics, EditCode::UnknownDefinition,
                      QStringLiteral("Field group definition does not exist"), guid);
        return nullptr;
    }
    if (!PlayablePropertyAuthoringV1::isFieldGroupDefinitionType(found->second->type)) {
        addDiagnostic(diagnostics, EditCode::UnsupportedDefinition,
                      QStringLiteral("This object type cannot author field groups"), guid);
        return nullptr;
    }
    return found->second;
}

Diagnostics claimIdentities(const EditingContext& context,
                            std::span<const FieldGroupDefinitionView> definitions)
{
    Diagnostics diagnostics;
    std::map<Guid, std::optional<Guid>> identities;
    const auto claimObject = [&](const QUuid& identity) {
        identities.emplace(toFieldGroupGuid(identity), std::nullopt);
    };
    for (const auto& [guid, item] : context.source->byGuid) {
        claimObject(item->guid());
        if (const auto* mix = item->comp<VMixNode>())
            for (const auto& binding : mix->bindings.entries()) claimObject(binding.guid);
        if (const auto* track = item->comp<VTrack>())
            for (const auto& clip : track->clips.items) claimObject(clip.clipGuid);
        if (const auto* segment = item->comp<VSegment>())
            for (const auto& marker : segment->markers.items) claimObject(marker.markerGuid);
    }
    const auto claimEffects = [&](const EffectChainLedger& effects, Guid owner, FieldGroupScope scope) {
        for (const auto& row : effects.entries()) {
            const auto identity = toFieldGroupGuid(row.guid);
            const auto [found, inserted] = identities.emplace(identity, owner);
            if (harken::studio::types::IsNull(identity) || row.runtimeId() == harken::studio::types::kMasterBusObjectId
                || (!inserted && found->second != owner))
                addDiagnostic(diagnostics, EditCode::InvalidProject,
                    QStringLiteral("Effect identity conflicts with another project object"),
                    fromFieldGroupGuid(owner), FieldGroupId::Effect, scope, QStringLiteral("effects"), {}, identity);
        }
    };
    for (const auto& [guid, item] : context.source->byGuid) {
        if (item->type != ProjectItem::Type::Bus) continue;
        const auto* mix = item->comp<VMixNode>();
        if (!mix) continue;
        claimEffects(mix->effects, guid, {});
        for (const auto& [platform, effects] : mix->effectPlatforms)
            claimEffects(effects, guid, toFieldGroupGuid(platform));
    }
    for (const auto& definition : definitions)
        if (definition.groups)
            VisitAuthoredEffectChains(*definition.groups,
                [&](const EffectChainLedger& effects, FieldGroupScope scope) {
                    claimEffects(effects, definition.guid, scope);
                });
    return diagnostics;
}

Diagnostics validateView(const EditingContext& context,
                         std::span<const FieldGroupDefinitionView> definitions,
                         const std::set<Guid>* checked = nullptr)
{
    Diagnostics diagnostics = checked ? Diagnostics{} : claimIdentities(context, definitions);
    if (!diagnostics.empty()) return diagnostics;
    const FieldGroupResolver resolver(definitions, context.masterBus);
    if (!resolver.ok()) {
        appendGroupDiagnostics(diagnostics, context, resolver.diagnostics());
        return diagnostics;
    }
    const FieldGroupReferenceCatalog references(context.view.referenceTargets);
    std::vector<FieldGroupScope> scopes{std::nullopt};
    for (const auto platform : context.platforms)
        scopes.push_back(platform);
    const auto knownPlatform = [&](Guid platform) {
        return std::find(context.platforms.begin(), context.platforms.end(), platform) != context.platforms.end();
    };
    for (const auto& definition : definitions) {
        if (checked && !checked->contains(definition.guid)) continue;
        const auto& groups = *definition.groups;
        const auto checkRows = [&](FieldGroupId group, const auto& rows) {
            for (const auto& row : rows)
                for (const auto& [platform, cells] : row.platforms)
                    if (!knownPlatform(platform))
                        addDiagnostic(diagnostics, EditCode::InvalidScopes,
                            QStringLiteral("A row platform value does not belong to the project"),
                            fromFieldGroupGuid(definition.guid), group, platform);
        };
        if (groups.send.shared.localHistory) checkRows(FieldGroupId::Send, groups.send.shared.localHistory->sends);
        if (groups.sidechain.shared.localHistory)
            checkRows(FieldGroupId::Sidechain, groups.sidechain.shared.localHistory->sidechains);
        for (const auto scope : scopes) {
            const auto output = resolver.Resolve(definition.guid, scope, FieldGroupId::Output);
            const auto send = resolver.Resolve(definition.guid, scope, FieldGroupId::Send);
            const auto sidechain = resolver.Resolve(definition.guid, scope, FieldGroupId::Sidechain);
            const auto spatial = resolver.Resolve(definition.guid, scope, FieldGroupId::SpatialRating);
            const auto effects = resolver.Resolve(definition.guid, scope, FieldGroupId::Effect);
            const auto conversion = resolver.Resolve(definition.guid, scope, FieldGroupId::Conversion);
            const auto mediaLoading = resolver.Resolve(definition.guid, scope, FieldGroupId::MediaLoading);
            for (const auto* result : {&output, &send, &sidechain, &spatial, &effects, &conversion, &mediaLoading}) {
                appendGroupDiagnostics(diagnostics, context, result->diagnostics);
                if (result->value)
                    appendGroupDiagnostics(diagnostics, context,
                        references.Validate(result->value->group,
                            result->value->payload),
                        definition.guid, scope);
            }
            if (!output.ok() || !send.ok() || !sidechain.ok()) continue;
            const auto outputBus = std::get<OutputFieldGroup>(output.value->payload).outputBusRef;
            const auto& sends = std::get<SendFieldGroup>(send.value->payload).sends;
            for (std::size_t row = 0; row < sends.size(); ++row)
                if (sends[row].targetBusID == outputBus)
                    addDiagnostic(diagnostics, EditCode::OutputSendConflict,
                        QStringLiteral("A Send cannot target the effective Output"),
                        fromFieldGroupGuid(definition.guid),
                        FieldGroupId::Send, scope, QStringLiteral("targetBusID"), row, outputBus);
            const auto& sidechains = std::get<SidechainFieldGroup>(sidechain.value->payload).sidechains;
            for (std::size_t row = 0; row < sidechains.size(); ++row)
                if (sidechains[row].duckTarget && sidechains[row].targetBusID == outputBus)
                    addDiagnostic(diagnostics, EditCode::OutputSendConflict,
                        QStringLiteral("Only a Sidechain with Target Ducking off can target the effective Output"),
                        fromFieldGroupGuid(definition.guid),
                        FieldGroupId::Sidechain, scope, QStringLiteral("targetBusID"), row, outputBus);
        }
    }
    return diagnostics;
}

std::vector<FieldGroupScope> targetScopes(const ProjectData& project,
                                          const FieldGroupEditRequest& request,
                                          Diagnostics& diagnostics)
{
    std::vector<FieldGroupScope> scopes;
    bool valid = request.scopes.shared ? request.scopes.platforms.empty()
                                       : !request.scopes.platforms.empty();
    std::set<Guid> seen;
    for (const auto platform : request.scopes.platforms) {
        if (!ProjectPlatformSemantics::find(project.platforms, fromFieldGroupGuid(platform))
            || !seen.insert(platform).second)
            valid = false;
        scopes.push_back(platform);
    }
    if (!valid) {
        addDiagnostic(diagnostics, EditCode::InvalidScopes,
                      QStringLiteral("Select Shared settings or a nonempty list of distinct target platforms"),
                      request.definition, request.group, {}, QStringLiteral("scopes"));
        return {};
    }
    if (request.scopes.shared) scopes.push_back({});
    return scopes;
}

template <typename Payload>
const GroupState<Payload>* storedState(const AuthoredGroup<Payload>& group,
                                      FieldGroupScope scope)
{
    if (!scope) return &group.shared;
    const auto state = group.platforms.find(*scope);
    return state == group.platforms.end() ? nullptr : &state->second;
}

template <typename Payload>
GroupState<Payload>& writableState(AuthoredGroup<Payload>& group, FieldGroupScope scope)
{
    if (!scope) return group.shared;
    return group.platforms.try_emplace(*scope,
        GroupState<Payload>{FieldGroupMode::UseShared, {}}).first->second;
}

bool setField(OutputFieldGroup& payload, const SetFieldGroupField& edit, Guid master)
{
    if (edit.property == Property::OutputBusRef) {
        const auto* value = std::get_if<Guid>(&edit.value);
        if (!value) return false;
        payload.outputBusRef = harken::studio::project_schema::IsNull(*value) ? master : *value;
        return true;
    }
    if (edit.property == Property::OutputBusVolume) {
        const auto* value = std::get_if<float>(&edit.value);
        if (!value) return false;
        payload.outputBusVolume = *value;
        return true;
    }
    return false;
}

bool setField(SpatialRatingFieldGroup& payload, const SetFieldGroupField& edit, Guid)
{
    if (edit.property == Property::SpatialIs3DEnabled) {
        const auto* value = std::get_if<bool>(&edit.value);
        if (!value) return false;
        payload.spatialIs3DEnabled = *value;
        return true;
    }
    if (edit.property == Property::SpatialAttenuationRef) {
        const auto* value = std::get_if<Guid>(&edit.value);
        if (!value) return false;
        payload.spatialAttenuationRef = *value;
        return true;
    }
    const auto* value = std::get_if<float>(&edit.value);
    if (!value) return false;
    switch (edit.property) {
    case Property::SpatialPanning: payload.spatialPanning = *value; return true;
    case Property::SpatialAttenuationDistanceScaling:
        payload.spatialAttenuationDistanceScaling = *value;
        return true;
    default: return false;
    }
}

bool setField(SendFieldGroup&, const SetFieldGroupField&, Guid)
{
    return false;
}

bool setField(SidechainFieldGroup&, const SetFieldGroupField&, Guid)
{
    return false;
}

bool setField(EffectFieldGroup&, const SetFieldGroupField&, Guid)
{
    return false;
}

bool setField(ConversionFieldGroup&, const SetFieldGroupField&, Guid)
{
    return false;
}

bool setField(MediaLoadingValues&, const SetFieldGroupField&, Guid)
{
    return false;
}

template <typename Payload>
Payload localPayload(const ResolvedFieldGroup& resolved, Guid definition,
                     std::map<QUuid, QUuid>& copiedIdentities)
{
    auto payload = std::get<Payload>(resolved.payload);
    if constexpr (std::is_same_v<Payload, EffectFieldGroup>) {
        if (resolved.source.definition != definition) {
            auto entries = payload.effects.entries();
            for (auto& entry : entries) {
                const auto [identity, inserted] = copiedIdentities.try_emplace(entry.guid);
                if (inserted) identity->second = QUuid::createUuid();
                entry.guid = identity->second;
            }
            payload.effects.replace(std::move(entries));
        }
    }
    return payload;
}

template <typename Payload>
void normalizeGroup(AuthoredGroup<Payload>& group)
{
    for (auto it = group.platforms.begin(); it != group.platforms.end();) {
        auto& state = it->second;
        if (state.localFields == 0) {
            state.localHistory.reset();
            state.localFields = FieldGroupPropertyMask(Payload::groupId);
        } else if (state.localHistory) {
            Payload canonical;
            CopyFieldGroupFields(canonical, *state.localHistory, state.localFields);
            state.localHistory = std::move(canonical);
        }
        if (state.mode == FieldGroupMode::UseShared && !state.localHistory)
            it = group.platforms.erase(it);
        else
            ++it;
    }
}

template <typename Payload>
void editGroup(const EditingContext& context, const FieldGroupResolver& resolver,
               Guid definition, bool canInherit, const FieldGroupEditRequest& request,
               const std::vector<FieldGroupScope>& scopes,
               const AuthoredGroup<Payload>& before, AuthoredGroup<Payload>& after,
               Diagnostics& diagnostics)
{
    const auto* field = std::get_if<SetFieldGroupField>(&request.operation);
    const auto* clear = std::get_if<ClearFieldGroupFieldOverride>(&request.operation);
    const bool sendsEdit = std::holds_alternative<ReplaceFieldGroupSends>(request.operation)
        || std::holds_alternative<ReplaceFieldGroupSidechains>(request.operation);
    const bool effectsEdit = std::holds_alternative<ReplaceFieldGroupEffects>(request.operation);
    const bool conversionEdit = std::holds_alternative<SetConversionFieldGroup>(request.operation);
    const auto* mediaField = std::get_if<SetMediaLoadingField>(&request.operation);
    const bool clearGroup = std::holds_alternative<ClearConversionFieldGroupOverride>(request.operation)
        || std::holds_alternative<ClearMediaLoadingOverride>(request.operation);
    if (field || sendsEdit || effectsEdit || conversionEdit || mediaField || clear || clearGroup) {
        auto inspected = scopes;
        if (request.scopes.shared) {
            inspected.clear();
            for (const auto platform : context.platforms) inspected.push_back(platform);
        }
        std::vector<FieldGroupScope> inherited;
        for (const auto scope : inspected) {
            const auto current = resolver.Resolve(definition, scope, request.group);
            appendGroupDiagnostics(diagnostics, context, current.diagnostics);
            if (current.ok() && canInherit && current.value->effectiveInherit)
                inherited.push_back(scope);
        }
        if (!request.scopes.shared || inherited.size() == inspected.size())
            for (const auto scope : inherited)
                addDiagnostic(diagnostics, EditCode::ReadOnly,
                              QStringLiteral("Inherited field group fields cannot be edited"),
                              request.definition, request.group, scope, QStringLiteral("inherit"));
    }
    if (!diagnostics.empty()) return;
    std::map<QUuid, QUuid> copiedIdentities;
    for (const auto scope : scopes) {
        auto& next = writableState(after, scope);
        const auto replaceLocal = [&](Payload payload) {
            const auto authored = next.localHistory ? next.localFields : 0;
            next.localFields = FieldGroupPropertyMask(request.group);
            if (scope && after.shared.localHistory)
                next.localFields = (authored | FieldGroupDifferenceMask(payload, *after.shared.localHistory))
                    & FieldGroupPlatformMask(request.group);
            next.localHistory = std::move(payload);
        };
        const auto initializeLocal = [&]() {
            const auto local = ResolveFieldGroupLocal(after, scope);
            if (local.localHistory && local.localFields == FieldGroupPropertyMask(request.group))
                return true;
            const auto current = resolver.Resolve(definition, scope, request.group);
            appendGroupDiagnostics(diagnostics, context, current.diagnostics);
            if (!current.ok()) return false;
            auto payload = localPayload<Payload>(*current.value, definition, copiedIdentities);
            if (next.localHistory)
                CopyFieldGroupFields(payload, *next.localHistory, next.localFields);
            replaceLocal(std::move(payload));
            return true;
        };
        if (const auto* mode = std::get_if<SetFieldGroupMode>(&request.operation)) {
            if (mode->mode == FieldGroupMode::UseShared) {
                addDiagnostic(diagnostics, EditCode::InvalidOperation,
                              QStringLiteral("Shared inheritance must be enabled or disabled"),
                              request.definition, request.group, scope, QStringLiteral("inherit"));
                continue;
            }
            if (mode->mode == FieldGroupMode::Local && !initializeLocal()) continue;
            next.mode = mode->mode;
        } else if (std::holds_alternative<RebuildLocalFieldGroup>(request.operation)) {
            const auto current = resolver.Resolve(definition, scope, request.group);
            appendGroupDiagnostics(diagnostics, context, current.diagnostics);
            if (!current.ok()) continue;
            replaceLocal(localPayload<Payload>(*current.value, definition, copiedIdentities));
            next.mode = FieldGroupMode::Local;
            if (!scope) after.platforms.clear();
        } else if (clear || clearGroup) {
            if (next.localHistory)
                next.localFields &= ~(clear ? FieldGroupFieldMask(clear->property)
                                            : FieldGroupPropertyMask(request.group));
        } else {
            if (scope && field && (FieldGroupFieldMask(field->property) & ~FieldGroupPlatformMask(request.group))) {
                addDiagnostic(diagnostics, EditCode::InvalidOperation,
                              QStringLiteral("This field is shared by all platforms"),
                              request.definition, request.group, scope, fieldName(field->property));
                continue;
            }
            if (!scope && !initializeLocal()) continue;
            if (!next.localHistory) {
                if constexpr (std::is_same_v<Payload, MediaLoadingValues>)
                    next.localHistory = before.shared.localHistory;
                else
                    next.localHistory.emplace();
                next.localFields = 0;
            }
            const auto property = field ? field->property
                : effectsEdit ? Property::SignalGraph : Property::Sends;
            const auto bit = conversionEdit || mediaField || request.group == FieldGroupId::Sidechain
                ? FieldGroupPropertyMask(request.group) : FieldGroupFieldMask(property);
            if (field) {
                if (!setField(*next.localHistory, *field, context.masterBus)) {
                    addDiagnostic(diagnostics, EditCode::InvalidOperation,
                                  QStringLiteral("Field group field value has an incompatible type"),
                                  request.definition, request.group, scope, fieldName(field->property));
                    continue;
                }
            } else if constexpr (std::is_same_v<Payload, SendFieldGroup>) {
                *next.localHistory = std::get<ReplaceFieldGroupSends>(request.operation).value;
            } else if constexpr (std::is_same_v<Payload, SidechainFieldGroup>) {
                *next.localHistory = std::get<ReplaceFieldGroupSidechains>(request.operation).value;
            } else if constexpr (std::is_same_v<Payload, EffectFieldGroup>) {
                *next.localHistory = std::get<ReplaceFieldGroupEffects>(request.operation).value;
            } else if constexpr (std::is_same_v<Payload, ConversionFieldGroup>) {
                *next.localHistory = std::get<SetConversionFieldGroup>(request.operation).value;
            } else if constexpr (std::is_same_v<Payload, MediaLoadingValues>) {
                if (mediaField->field == MediaLoadingField::SeparateMediaFile)
                    next.localHistory->separateMediaFile = mediaField->value;
                else
                    next.localHistory->stream = mediaField->value;
            }
            next.localFields |= bit;
        }
    }
    normalizeGroup(after);
}


bool checkExpected(const DefinitionFieldGroups& current,
                   const std::optional<DefinitionFieldGroups>& expected,
                   const QUuid& definition, Diagnostics& diagnostics)
{
    if (!expected || current == *expected) return true;
    addDiagnostic(diagnostics, EditCode::StaleState,
                  QStringLiteral("Field group state changed after this edit was prepared"),
                  definition, {}, {}, QStringLiteral("fieldGroups"));
    return false;
}

void finishCandidate(const EditingContext& context, Guid definition,
                     DefinitionFieldGroups candidate, FieldGroupEditResult& result)
{
    auto definitions = context.view.definitions;
    for (auto& view : definitions)
        if (view.guid == definition) view.groups = &candidate;
    result.diagnostics = validateView(context, definitions);
    if (!result.diagnostics.empty()) return;
    result.changed = candidate != *result.before;
    result.after = std::move(candidate);
}

}

std::optional<DefinitionFieldGroups> previewFieldGroupNumber(
    const ProjectData& project, const ProjectItem& item, const FieldGroupEditScopes& editScopes,
    Property property, float value, std::span<const FieldGroupDefinitionView> ancestry)
{
    const auto group = FieldGroupForProperty(property);
    if (!group || (*group != FieldGroupId::Output && *group != FieldGroupId::SpatialRating)
        || ancestry.empty() || ancestry.front().guid != toFieldGroupGuid(item.guid())
        || project.busses().empty() || !project.busses().front().rootItem) return {};
    FieldGroupEditRequest request{item.guid(), *group, editScopes, SetFieldGroupField{property, value}, {}};
    Diagnostics diagnostics;
    const auto scopes = targetScopes(project, request, diagnostics);
    if (!diagnostics.empty()) return {};
    EditingContext context;
    context.masterBus = toFieldGroupGuid(project.busses().front().rootItem->guid());
    for (const auto& platform : project.platforms)
        context.platforms.push_back(toFieldGroupGuid(platform.id));
    const FieldGroupResolver resolver(ancestry, context.masterBus);
    if (!resolver.ok()) return {};
    auto candidate = item.fieldGroups;
    const auto edit = [&](auto member) {
        editGroup(context, resolver, ancestry.front().guid, !project_schema::IsNull(ancestry.front().parentGuid),
                  request, scopes, item.fieldGroups.*member, candidate.*member, diagnostics);
    };
    if (*group == FieldGroupId::Output) edit(&DefinitionFieldGroups::output);
    else edit(&DefinitionFieldGroups::spatialRating);
    if (!diagnostics.empty() || !ValidateDefinitionFieldGroups(candidate).empty()) return {};
    return candidate;
}

FieldGroupEditResult prepareFieldGroupEdit(
    ProjectData& project, const FieldGroupEditRequest& request)
{
    FieldGroupEditResult result;
    const auto scopes = targetScopes(project, request, result.diagnostics);
    if (const auto* clear = std::get_if<ClearFieldGroupFieldOverride>(&request.operation)) {
        if (request.scopes.shared || FieldGroupForProperty(clear->property) != request.group)
            addDiagnostic(result.diagnostics, EditCode::InvalidOperation,
                          QStringLiteral("Select platforms to reset a field in this field group"),
                          request.definition, request.group, {}, fieldName(clear->property));
    }
    if (FieldGroupName(request.group).empty())
        addDiagnostic(result.diagnostics, EditCode::InvalidOperation,
                      QStringLiteral("Unknown field group"), request.definition, request.group);
    if (const auto* field = std::get_if<SetFieldGroupField>(&request.operation)) {
        if (FieldGroupForProperty(field->property) != request.group ||
            field->property == Property::Sends || field->property == Property::SignalGraph)
            addDiagnostic(result.diagnostics, EditCode::InvalidOperation,
                          QStringLiteral("Field does not belong to this editable field group"),
                          request.definition, request.group, {}, fieldName(field->property));
    }
    if (IsFieldGroupRowList(request.group) && !request.scopes.shared
        && !std::holds_alternative<SetFieldGroupMode>(request.operation))
        addDiagnostic(result.diagnostics, EditCode::InvalidOperation,
                      QStringLiteral("Rows are shared by every platform; platform values live inside each row"),
                      request.definition, request.group, {}, QString::fromLatin1(FieldGroupName(request.group).data()));
    if (std::holds_alternative<ReplaceFieldGroupSidechains>(request.operation) &&
        request.group != FieldGroupId::Sidechain)
        addDiagnostic(result.diagnostics, EditCode::InvalidOperation,
                      QStringLiteral("A Sidechain replacement requires the Sidechain group"),
                      request.definition, request.group, {}, QStringLiteral("sidechains"));
    if (std::holds_alternative<ReplaceFieldGroupSends>(request.operation) &&
        request.group != FieldGroupId::Send)
        addDiagnostic(result.diagnostics, EditCode::InvalidOperation,
                      QStringLiteral("A Send replacement requires the Send group"),
                      request.definition, request.group, {}, QStringLiteral("sends"));
    if (std::holds_alternative<ReplaceFieldGroupEffects>(request.operation) &&
        request.group != FieldGroupId::Effect)
        addDiagnostic(result.diagnostics, EditCode::InvalidOperation,
                      QStringLiteral("An Effect replacement requires the Effect group"),
                      request.definition, request.group, {}, QStringLiteral("effects"));
    if (!request.scopes.shared && (std::holds_alternative<SetFieldGroupMode>(request.operation)
        || std::holds_alternative<RebuildLocalFieldGroup>(request.operation)))
        addDiagnostic(result.diagnostics, EditCode::InvalidOperation,
                      QStringLiteral("Inheritance is shared across platforms"),
                      request.definition, request.group, {}, QStringLiteral("inherit"));
    const bool conversionClear = std::holds_alternative<ClearConversionFieldGroupOverride>(request.operation);
    const bool mediaClear = std::holds_alternative<ClearMediaLoadingOverride>(request.operation);
    if ((conversionClear || mediaClear) && request.scopes.shared)
        addDiagnostic(result.diagnostics, EditCode::InvalidOperation,
                      QStringLiteral("Select platforms to reset a field in this field group"),
                      request.definition, request.group, {}, conversionClear
                          ? QStringLiteral("settingsRef") : QStringLiteral("mediaLoading"));
    const auto* mediaField = std::get_if<SetMediaLoadingField>(&request.operation);
    if ((mediaClear || mediaField) && (request.group != FieldGroupId::MediaLoading
        || (mediaField && mediaField->field != MediaLoadingField::SeparateMediaFile
            && mediaField->field != MediaLoadingField::Stream)))
        addDiagnostic(result.diagnostics, EditCode::InvalidOperation,
                      QStringLiteral("Select a Media Loading field"), request.definition, request.group);
    if ((conversionClear || std::holds_alternative<SetConversionFieldGroup>(request.operation))
        && request.group != FieldGroupId::Conversion)
        addDiagnostic(result.diagnostics, EditCode::InvalidOperation,
                      QStringLiteral("Conversion settings require the Conversion group"),
                      request.definition, request.group, {}, QStringLiteral("settingsRef"));
    if (!result.diagnostics.empty()) return result;
    const auto context = buildContext(project);
    result.diagnostics = context.diagnostics;
    if (!result.diagnostics.empty()) return result;
    const auto* item = findDefinition(context, request.definition, result.diagnostics);
    if (!item) return result;
    result.before = item->fieldGroups;
    if (!checkExpected(*result.before, request.expectedBefore,
                       request.definition, result.diagnostics)) return result;
    const FieldGroupResolver resolver(context.view.definitions, context.masterBus);
    if (!resolver.ok()) {
        appendGroupDiagnostics(result.diagnostics, context, resolver.diagnostics());
        return result;
    }
    const auto definition = context.identities.at(item);
    const bool canInherit = std::any_of(context.view.definitions.begin(),
        context.view.definitions.end(), [&](const FieldGroupDefinitionView& view) {
            return view.guid == definition && !harken::studio::project_schema::IsNull(view.parentGuid);
        });
    const auto* mode = std::get_if<SetFieldGroupMode>(&request.operation);
    if (!canInherit && ((mode && mode->mode != FieldGroupMode::UseShared)
        || std::holds_alternative<RebuildLocalFieldGroup>(request.operation))) {
        addDiagnostic(result.diagnostics, EditCode::ReadOnly,
                      QStringLiteral("Inheritance is unavailable without a parent"),
                      request.definition, request.group, {}, QStringLiteral("mode"));
        return result;
    }
    auto candidate = *result.before;
    switch (request.group) {
    case FieldGroupId::Output:
        editGroup(context, resolver, definition, canInherit, request, scopes,
                  result.before->output, candidate.output, result.diagnostics);
        break;
    case FieldGroupId::Send:
        editGroup(context, resolver, definition, canInherit, request, scopes,
                  result.before->send, candidate.send, result.diagnostics);
        break;
    case FieldGroupId::Sidechain:
        editGroup(context, resolver, definition, canInherit, request, scopes,
                  result.before->sidechain, candidate.sidechain, result.diagnostics);
        break;
    case FieldGroupId::SpatialRating:
        editGroup(context, resolver, definition, canInherit, request, scopes,
                  result.before->spatialRating, candidate.spatialRating, result.diagnostics);
        break;
    case FieldGroupId::Effect:
        editGroup(context, resolver, definition, canInherit, request, scopes,
                  result.before->effects, candidate.effects, result.diagnostics);
        break;
    case FieldGroupId::Conversion:
        editGroup(context, resolver, definition, canInherit, request, scopes,
                  result.before->conversion, candidate.conversion, result.diagnostics);
        break;
    case FieldGroupId::MediaLoading:
        editGroup(context, resolver, definition, canInherit, request, scopes,
                  result.before->mediaLoading, candidate.mediaLoading, result.diagnostics);
        break;
    }
    if (result.diagnostics.empty())
        finishCandidate(context, definition, std::move(candidate), result);
    return result;
}

FieldGroupEditResult prepareFieldGroupRestore(
    ProjectData& project, const QUuid& definition,
    const DefinitionFieldGroups& replacement,
    const std::optional<DefinitionFieldGroups>& expectedBefore)
{
    FieldGroupEditResult result;
    const auto context = buildContext(project);
    result.diagnostics = context.diagnostics;
    if (!result.diagnostics.empty()) return result;
    const auto* item = findDefinition(context, definition, result.diagnostics);
    if (!item) return result;
    result.before = item->fieldGroups;
    if (!checkExpected(*result.before, expectedBefore, definition, result.diagnostics))
        return result;
    finishCandidate(context, context.identities.at(item), replacement, result);
    return result;
}

FieldGroupProjectValidation validateFieldGroupProject(
    const ProjectData& project, std::span<const FieldGroupDefinitionSnapshot> replacements,
    std::span<const FieldGroupParentSnapshot> parents,
    std::span<const FieldGroupCopySnapshot> copies)
{
    const auto context = buildContext(project, replacements, parents);
    if (!context.diagnostics.empty()) return {context.diagnostics};
    if (copies.empty()) return {validateView(context, context.view.definitions)};
    auto definitions = context.view.definitions;
    std::map<Guid, DefinitionFieldGroups> copiedGroups;
    Diagnostics diagnostics;
    for (const auto& copy : copies) {
        const auto collect = [&](auto&& self, const ProjectItem& item, Guid parent) -> void {
            validateLegacyGroupState(item, diagnostics);
            auto definition = fieldGroupDefinitionView(item);
            definition.guid = toFieldGroupGuid(QUuid::createUuid());
            definition.parentGuid = parent;
            if (&item == copy.root && copy.rootGroups)
                definition.groups = copy.rootGroups;
            auto& groups = copiedGroups.emplace(definition.guid, *definition.groups).first->second;
            std::map<QUuid, QUuid> identities;
            VisitAuthoredEffectChains(groups, [&](EffectChainLedger& effects, FieldGroupScope) {
                auto entries = effects.entries();
                for (auto& entry : entries) {
                    const auto [identity, inserted] = identities.try_emplace(entry.guid);
                    if (inserted) identity->second = QUuid::createUuid();
                    entry.guid = identity->second;
                }
                effects.replace(std::move(entries));
            });
            definition.groups = &groups;
            const auto validatePlatforms = [&](const auto& group) {
                for (const auto& [platform, state] : group.platforms)
                    if (std::find(context.platforms.begin(), context.platforms.end(), platform)
                        == context.platforms.end())
                        addDiagnostic(diagnostics, EditCode::InvalidScopes,
                            QStringLiteral("Copied field group platform does not belong to the project"),
                            item.guid());
            };
            validatePlatforms(definition.groups->output);
            validatePlatforms(definition.groups->send);
            validatePlatforms(definition.groups->sidechain);
            validatePlatforms(definition.groups->spatialRating);
            validatePlatforms(definition.groups->effects);
            definitions.push_back(definition);
            for (const auto& child : item.children())
                self(self, *child, definition.guid);
        };
        collect(collect, *copy.root, toFieldGroupGuid(copy.parent));
    }
    if (!diagnostics.empty()) return {diagnostics};
    return {validateView(context, definitions)};
}

FieldGroupProjectValidation validateFieldGroupChanges(const ProjectData& project,
                                                      const ObjectChanges& changes)
{
    Diagnostics diagnostics;
    const auto& registry = project.registry();
    for (const auto* guids : {&changes.created, &changes.moved, &changes.renamed, &changes.touched})
        for (const QUuid& guid : *guids)
            if (const auto* item = registry.item(guid)) validateLegacyGroupState(*item, diagnostics);
    if (!diagnostics.empty()) return {diagnostics};
    const QSet<ProjectItem*> definitions = affectedFieldGroupDefinitions(project, changes);
    if (definitions.isEmpty()) return {};

    EditingContext context;
    for (const auto& platform : project.platforms)
        context.platforms.push_back(toFieldGroupGuid(platform.id));
    const auto* master = project.busses().empty() ? nullptr : project.busses().front().rootItem.get();
    if (!master || master->type != ProjectItem::Type::Bus || master->guid().isNull()) {
        addDiagnostic(diagnostics, EditCode::InvalidMasterBus,
                      QStringLiteral("Project Master Bus must have a valid persistent GUID"));
        return {diagnostics};
    }
    context.masterBus = toFieldGroupGuid(master->guid());
    const auto definitionParent = [](const ProjectItem* item) -> const ProjectItem* {
        for (const ProjectItem* parent = item->parent(); parent; parent = parent->parent())
            if (PlayablePropertyAuthoringV1::isFieldGroupDefinitionType(parent->type)) return parent;
        return nullptr;
    };
    std::set<Guid> checked;
    QSet<const ProjectItem*> involved;
    for (const ProjectItem* item : definitions) {
        checked.insert(toFieldGroupGuid(item->guid()));
        for (const ProjectItem* current = item; current && !involved.contains(current);
             current = definitionParent(current))
            involved.insert(current);
    }
    const auto knownPlatform = [&](Guid platform) {
        return std::find(context.platforms.begin(), context.platforms.end(), platform)
            != context.platforms.end();
    };
    std::vector<FieldGroupDefinitionView> views;
    views.reserve(static_cast<std::size_t>(involved.size()));
    for (const ProjectItem* item : std::as_const(involved)) {
        const ProjectItem* parent = definitionParent(item);
        if (item->parentRef.hasGuid() && (item->parentRef.kind != ParentRef::Kind::Item
                                          || !parent || item->parentRef.guid != parent->guid())) {
            addDiagnostic(diagnostics, EditCode::InvalidProject,
                          QStringLiteral("Field group parent reference is not attached to its ownership parent"),
                          item->guid(), {}, {}, QStringLiteral("parentRef"));
            continue;
        }
        const auto validatePlatforms = [&](const auto& authored) {
            for (const auto& [platform, state] : authored.platforms)
                if (!knownPlatform(platform))
                    addDiagnostic(diagnostics, EditCode::InvalidProject,
                                  QStringLiteral("Field group platform ID does not belong to the project"),
                                  item->guid(), {}, {}, QStringLiteral("fieldGroups.platforms"));
        };
        validatePlatforms(item->fieldGroups.output);
        validatePlatforms(item->fieldGroups.send);
        validatePlatforms(item->fieldGroups.sidechain);
        validatePlatforms(item->fieldGroups.spatialRating);
        validatePlatforms(item->fieldGroups.effects);
        validatePlatforms(item->fieldGroups.conversion);
        validatePlatforms(item->fieldGroups.mediaLoading);
        auto view = fieldGroupDefinitionView(*item);
        view.guid = toFieldGroupGuid(item->guid());
        view.parentGuid = parent ? toFieldGroupGuid(parent->guid()) : Guid{};
        view.groups = &item->fieldGroups;
        views.push_back(view);
    }
    if (!diagnostics.empty()) return {diagnostics};
    constexpr std::array kTargets{
        std::pair{ProjectItem::Type::Bus, FieldGroupReferenceKind::Bus},
        std::pair{ProjectItem::Type::Attenuation, FieldGroupReferenceKind::Attenuation},
        std::pair{ProjectItem::Type::Effect, FieldGroupReferenceKind::Effect},
        std::pair{ProjectItem::Type::Conversion, FieldGroupReferenceKind::Conversion}};
    for (const auto& [type, kind] : kTargets)
        for (const ProjectItem* target : registry.itemsOfType(type))
            context.view.referenceTargets.push_back({toFieldGroupGuid(target->guid()), kind});
    return {validateView(context, views, &checked)};
}

}
