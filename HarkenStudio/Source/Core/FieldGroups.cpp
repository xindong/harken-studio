#include "FieldGroups.h"

#include <cmath>
#include <set>
#include <tuple>
#include <utility>

namespace harken::studio {
namespace {

using harken::studio::project_schema::AuthoringGuid;
using harken::studio::project_schema::ContentKind;

using DiagnosticCode = FieldGroupDiagnosticCode;
using Diagnostics = std::vector<FieldGroupDiagnostic>;
using PropertyId = harkenplayableproperties::PlayablePropertyIdV1;

void AddDiagnostic(Diagnostics& diagnostics, DiagnosticCode code,
                   std::optional<FieldGroupId> group = {},
                   std::string_view field = {},
                   std::optional<std::size_t> row = {},
                   AuthoringGuid relatedGuid = {})
{
    diagnostics.push_back({code, {}, group, {}, field, row, relatedGuid});
}

bool IsContentKindValid(ContentKind kind)
{
    switch (kind) {
    case ContentKind::Layer:
    case ContentKind::Sound:
    case ContentKind::Container:
    case ContentKind::Track:
    case ContentKind::Segment:
        return true;
    }
    return false;
}

template <typename Row>
void ValidateRouteRows(const std::vector<Row>& rows, FieldGroupId group, Diagnostics& diagnostics)
{
    std::set<AuthoringGuid> ids;
    for (std::size_t i = 0; i < rows.size(); ++i) {
        const auto& row = rows[i];
        if (harken::studio::types::IsNull(row.id) || !ids.insert(row.id).second)
            AddDiagnostic(diagnostics, DiagnosticCode::InvalidValue, group, "id", i);
        if (harken::studio::types::IsNull(row.targetBusID))
            AddDiagnostic(diagnostics, DiagnosticCode::EmptyRequiredReference,
                          group, "targetBusID", i);
        if (!(std::isfinite(row.sendLevel) && row.sendLevel >= -96.0f && row.sendLevel <= 24.0f))
            AddDiagnostic(diagnostics, DiagnosticCode::InvalidValue, group, "sendLevel", i);
        for (const auto& [platform, cells] : row.platforms) {
            if (harken::studio::types::IsNull(platform))
                AddDiagnostic(diagnostics, DiagnosticCode::InvalidPlatform, group, "platforms", i);
            if (cells == decltype(cells){})
                AddDiagnostic(diagnostics, DiagnosticCode::InvalidValue, group, "platforms", i);
            if (cells.sendLevel && !(std::isfinite(*cells.sendLevel)
                    && *cells.sendLevel >= -96.0f && *cells.sendLevel <= 24.0f))
                AddDiagnostic(diagnostics, DiagnosticCode::InvalidValue, group, "sendLevel", i);
        }
    }
}

template <typename Row, typename Apply>
void ApplyRows(std::vector<Row>& rows, AuthoringGuid platform, Apply apply)
{
    for (auto& row : rows) {
        const auto found = row.platforms.find(platform);
        if (found != row.platforms.end()) apply(row, found->second);
        row.platforms.clear();
    }
}

bool IsModeValid(FieldGroupMode mode)
{
    switch (mode) {
    case FieldGroupMode::Inherit:
    case FieldGroupMode::Local:
    case FieldGroupMode::UseShared:
        return true;
    }
    return false;
}

bool InRange(float value, float minimum, float maximum)
{
    return std::isfinite(value) && value >= minimum && value <= maximum;
}

template <typename Payload>
void ValidateState(const GroupState<Payload>& state, FieldGroupId group,
                   FieldGroupScope scope, AuthoringGuid definition,
                   Diagnostics& diagnostics)
{
    const auto first = diagnostics.size();
    if (!IsModeValid(state.mode)) {
        AddDiagnostic(diagnostics, DiagnosticCode::InvalidMode, group, "mode");
    } else if (scope && state.mode != FieldGroupMode::UseShared) {
        AddDiagnostic(diagnostics, DiagnosticCode::InvalidMode, group, "mode");
    } else if (!scope && state.mode == FieldGroupMode::UseShared) {
        AddDiagnostic(diagnostics, DiagnosticCode::SharedUseShared, group, "mode");
    } else if (!state.localHistory && ((!scope && state.mode == FieldGroupMode::Local)
               || (scope && group == FieldGroupId::MediaLoading))) {
        AddDiagnostic(diagnostics, DiagnosticCode::MissingLocalHistory,
                      group, "localHistory");
    }
    if (state.localHistory) {
        if (state.localFields == 0
            || (state.localFields & ~(scope ? FieldGroupPlatformMask(group) : FieldGroupPropertyMask(group))) != 0
            || ((!scope || group == FieldGroupId::MediaLoading) && state.localFields != FieldGroupPropertyMask(group)))
            AddDiagnostic(diagnostics, DiagnosticCode::InvalidValue, group, "values");
        auto payloadDiagnostics = ValidateFieldGroupPayload(group, *state.localHistory);
        for (const auto& diagnostic : payloadDiagnostics) {
            bool present = false;
            VisitFieldGroupFields(*state.localHistory, [&](auto property, const char* field, const auto&) {
                if (diagnostic.field == field || IsFieldGroupRowList(group) || group == FieldGroupId::Effect)
                    present = (state.localFields & (FieldGroupFieldMask(property))) != 0;
            });
            if (present) diagnostics.push_back(diagnostic);
        }
    }
    for (auto i = first; i < diagnostics.size(); ++i) {
        diagnostics[i].definition = definition;
        diagnostics[i].scope = scope;
    }
}

template <typename Payload>
void ValidateAuthoredGroup(const AuthoredGroup<Payload>& authored,
                          FieldGroupId group, AuthoringGuid definition,
                          Diagnostics& diagnostics)
{
    ValidateState(authored.shared, group, {}, definition, diagnostics);
    if (IsFieldGroupRowList(group) && !authored.platforms.empty())
        diagnostics.push_back({DiagnosticCode::InvalidPlatform, definition,
                               group, {}, "platforms", {}, {}});
    for (const auto& [platform, state] : authored.platforms) {
        if (harken::studio::types::IsNull(platform)) {
            diagnostics.push_back({DiagnosticCode::InvalidPlatform, definition,
                                   group, platform, "platforms", {}, {}});
        }
        ValidateState(state, group, platform, definition, diagnostics);
        const auto local = ResolveFieldGroupLocal(authored, platform);
        if (local.mode == FieldGroupMode::Local
            && (!local.localHistory || local.localFields != FieldGroupPropertyMask(group)))
            diagnostics.push_back({DiagnosticCode::MissingLocalHistory, definition,
                                   group, platform, "values", {}, {}});
    }
}

template <typename Payload>
void ValidateRootGroup(const AuthoredGroup<Payload>& authored,
                       FieldGroupId group, AuthoringGuid definition,
                       Diagnostics& diagnostics)
{
    const auto validate = [&](FieldGroupScope scope) {
        const auto state = ResolveFieldGroupLocal(authored, scope);
        if (!state.localHistory || state.localFields != FieldGroupPropertyMask(group))
            diagnostics.push_back({DiagnosticCode::MissingLocalHistory, definition,
                                   group, scope, "localHistory", {}, {}});
    };
    validate({});
    for (const auto& [platform, state] : authored.platforms)
        validate(platform);
}

template <typename Payload>
FieldGroupResolutionResult ResolveGroup(
    const std::map<AuthoringGuid, FieldGroupDefinitionView>& definitions,
    const FieldGroupDefinitionView& requestedDefinition,
    FieldGroupScope scope, FieldGroupId group,
    const AuthoredGroup<Payload> DefinitionFieldGroups::* member)
{
    ResolvedFieldGroup result;
    result.group = group;
    const auto* definition = &requestedDefinition;
    while (true) {
        const auto& authored = definition->groups->*member;
        Diagnostics diagnostics;
        ValidateAuthoredGroup(authored, group, definition->guid, diagnostics);
        if (harken::studio::types::IsNull(definition->parentGuid))
            ValidateRootGroup(authored, group, definition->guid, diagnostics);
        if (!diagnostics.empty()) return {{}, std::move(diagnostics)};
        const auto selected = ResolveFieldGroupLocal(authored, scope);
        const auto platform = scope ? authored.platforms.find(*scope) : authored.platforms.end();
        if (definition == &requestedDefinition) {
            result.requestedMode = !scope ? authored.shared.mode
                : platform == authored.platforms.end() ? FieldGroupMode::UseShared : platform->second.mode;
            result.effectiveInherit = selected.mode == FieldGroupMode::Inherit;
        }
        if (selected.mode == FieldGroupMode::Local
            || harken::studio::types::IsNull(definition->parentGuid)) {
            if (!selected.localHistory || selected.localFields != FieldGroupPropertyMask(group)) {
                diagnostics.push_back({DiagnosticCode::MissingLocalHistory, definition->guid,
                                       group, scope, "values", {}, {}});
                return {{}, std::move(diagnostics)};
            }
            result.payload = *selected.localHistory;
            if (scope) ApplyFieldGroupPlatform(result.payload, *scope);
            result.source = {definition->guid, platform != authored.platforms.end()
                && platform->second.localHistory ? scope : FieldGroupScope{}, false};
            return {std::move(result), {}};
        }
        definition = &definitions.at(definition->parentGuid);
    }
}

}

void ApplyFieldGroupPlatform(FieldGroupPayload& payload, AuthoringGuid platform)
{
    if (auto* send = std::get_if<SendFieldGroup>(&payload)) {
        ApplyRows(send->sends, platform, [](SendFieldGroupRow& row, const SendFieldGroupCells& cells) {
            if (cells.sendLevel) row.sendLevel = *cells.sendLevel;
        });
    } else if (auto* sidechain = std::get_if<SidechainFieldGroup>(&payload)) {
        ApplyRows(sidechain->sidechains, platform,
            [](SidechainFieldGroupRow& row, const SidechainFieldGroupCells& cells) {
                if (cells.sendLevel) row.sendLevel = *cells.sendLevel;
                if (cells.duckTarget) row.duckTarget = *cells.duckTarget;
            });
    }
}

bool IsFieldGroupScopeValid(FieldGroupScope scope) noexcept
{
    return !scope || !harken::studio::project_schema::IsNull(*scope);
}

DefinitionFieldGroups MakeRootFieldGroups(AuthoringGuid masterBusGuid)
{
    DefinitionFieldGroups groups;
    groups.output.shared = {
        FieldGroupMode::Inherit, OutputFieldGroup{masterBusGuid, 0.0f}};
    groups.send.shared = {FieldGroupMode::Inherit, SendFieldGroup{}};
    groups.sidechain.shared = {FieldGroupMode::Inherit, SidechainFieldGroup{}};
    groups.spatialRating.shared = {
        FieldGroupMode::Inherit, SpatialRatingFieldGroup{}};
    groups.effects.shared = {FieldGroupMode::Inherit, EffectFieldGroup{}};
    groups.conversion.shared = {FieldGroupMode::Local, ConversionFieldGroup{}};
    groups.mediaLoading.shared = {FieldGroupMode::Local, MediaLoadingValues{}};
    return groups;
}

std::string_view FieldGroupName(FieldGroupId group) noexcept
{
    switch (group) {
    case FieldGroupId::Output: return "output";
    case FieldGroupId::Send: return "send";
    case FieldGroupId::Sidechain: return "sidechain";
    case FieldGroupId::SpatialRating: return "spatialRating";
    case FieldGroupId::Effect: return "effect";
    case FieldGroupId::Conversion: return "conversion";
    case FieldGroupId::MediaLoading: return "mediaLoading";
    }
    return {};
}

std::optional<FieldGroupId> FieldGroupForField(std::string_view field) noexcept
{
    if (field == "outputBusRef" || field == "outputBusVolume")
        return FieldGroupId::Output;
    if (field == "sends") return FieldGroupId::Send;
    if (field == "sidechains") return FieldGroupId::Sidechain;
    if (field == "effects") return FieldGroupId::Effect;
    if (field == "settingsRef") return FieldGroupId::Conversion;
    if (field == "separateMediaFile" || field == "stream") return FieldGroupId::MediaLoading;
    if (field == "spatialPanning" || field == "spatialIs3DEnabled" ||
        field == "spatialAttenuationRef" ||
        field == "spatialAttenuationDistanceScaling")
        return FieldGroupId::SpatialRating;
    return {};
}

std::optional<FieldGroupId> FieldGroupForProperty(PropertyId property) noexcept
{
    switch (property) {
    case PropertyId::OutputBusRef:
    case PropertyId::OutputBusVolume:
        return FieldGroupId::Output;
    case PropertyId::Sends:
        return FieldGroupId::Send;
    case PropertyId::SignalGraph:
        return FieldGroupId::Effect;
    case PropertyId::SpatialPanning:
    case PropertyId::SpatialIs3DEnabled:
    case PropertyId::SpatialAttenuationDistanceScaling:
    case PropertyId::SpatialAttenuationRef:
        return FieldGroupId::SpatialRating;
    default:
        return {};
    }
}

std::uint64_t FieldGroupPropertyMask(FieldGroupId group) noexcept
{
    switch (group) {
    case FieldGroupId::Output: return UINT64_C(0x60);
    case FieldGroupId::Send: return UINT64_C(0x80);
    case FieldGroupId::Sidechain: return FieldGroupFieldMask(SidechainFieldId::Rows);
    case FieldGroupId::SpatialRating: return UINT64_C(0x2d00);
    case FieldGroupId::Effect: return FieldGroupFieldMask(PropertyId::SignalGraph);
    case FieldGroupId::Conversion: return FieldGroupFieldMask(ConversionFieldId::Settings);
    case FieldGroupId::MediaLoading:
        return FieldGroupFieldMask(MediaLoadingField::SeparateMediaFile) | FieldGroupFieldMask(MediaLoadingField::Stream);
    }
    return 0;
}

std::uint64_t FieldGroupPlatformMask(FieldGroupId group) noexcept
{
    const auto mask = FieldGroupPropertyMask(group);
    return group == FieldGroupId::Output ? mask & ~FieldGroupFieldMask(PropertyId::OutputBusRef) : mask;
}

std::vector<FieldGroupDiagnostic> ValidateFieldGroupPayload(
    FieldGroupId group, const FieldGroupPayload& payload)
{
    Diagnostics diagnostics;
    switch (group) {
    case FieldGroupId::Output: {
        const auto* output = std::get_if<OutputFieldGroup>(&payload);
        if (!output) {
            AddDiagnostic(diagnostics, DiagnosticCode::PayloadGroupMismatch, group);
            break;
        }
        if (harken::studio::types::IsNull(output->outputBusRef))
            AddDiagnostic(diagnostics, DiagnosticCode::EmptyRequiredReference,
                          group, "outputBusRef");
        if (!std::isfinite(output->outputBusVolume))
            AddDiagnostic(diagnostics, DiagnosticCode::InvalidValue,
                          group, "outputBusVolume");
        break;
    }
    case FieldGroupId::Send: {
        const auto* send = std::get_if<SendFieldGroup>(&payload);
        if (!send) {
            AddDiagnostic(diagnostics, DiagnosticCode::PayloadGroupMismatch, group);
            break;
        }
        ValidateRouteRows(send->sends, group, diagnostics);
        break;
    }
    case FieldGroupId::Sidechain: {
        const auto* sidechain = std::get_if<SidechainFieldGroup>(&payload);
        if (!sidechain) {
            AddDiagnostic(diagnostics, DiagnosticCode::PayloadGroupMismatch, group);
            break;
        }
        ValidateRouteRows(sidechain->sidechains, group, diagnostics);
        break;
    }
    case FieldGroupId::SpatialRating: {
        const auto* spatial = std::get_if<SpatialRatingFieldGroup>(&payload);
        if (!spatial) {
            AddDiagnostic(diagnostics, DiagnosticCode::PayloadGroupMismatch, group);
            break;
        }
        if (!InRange(spatial->spatialPanning, -1.0f, 1.0f))
            AddDiagnostic(diagnostics, DiagnosticCode::InvalidValue,
                          group, "spatialPanning");
        if (!InRange(spatial->spatialAttenuationDistanceScaling, 0.01f, 100.0f))
            AddDiagnostic(diagnostics, DiagnosticCode::InvalidValue,
                          group, "spatialAttenuationDistanceScaling");
        break;
    }
    case FieldGroupId::Effect: {
        const auto* effects = std::get_if<EffectFieldGroup>(&payload);
        if (!effects) {
            AddDiagnostic(diagnostics, DiagnosticCode::PayloadGroupMismatch, group);
            break;
        }
        std::set<harken::studio::types::ObjectId> identities;
        const auto& rows = effects->effects.entries();
        if (rows.size() > EffectChainLedger::kCapacity)
            AddDiagnostic(diagnostics, DiagnosticCode::InvalidValue, group, "effects");
        for (std::size_t i = 0; i < rows.size(); ++i) {
            const auto& row = rows[i];
            if (!EffectChainSemantics::validate(row)
                || harken::studio::types::IsNull(row.runtimeId())
                || row.runtimeId() == harken::studio::types::kMasterBusObjectId
                || !identities.insert(row.runtimeId()).second)
                AddDiagnostic(diagnostics, DiagnosticCode::InvalidValue, group, "effects", i);
        }
        break;
    }
    case FieldGroupId::Conversion:
        if (!std::holds_alternative<ConversionFieldGroup>(payload))
            AddDiagnostic(diagnostics, DiagnosticCode::PayloadGroupMismatch, group);
        break;
    case FieldGroupId::MediaLoading:
        if (!std::holds_alternative<MediaLoadingValues>(payload))
            AddDiagnostic(diagnostics, DiagnosticCode::PayloadGroupMismatch, group);
        break;
    default:
        AddDiagnostic(diagnostics, DiagnosticCode::UnknownGroup, group);
        break;
    }
    return diagnostics;
}

std::vector<FieldGroupDiagnostic> ValidateDefinitionFieldGroups(
    const DefinitionFieldGroups& groups, AuthoringGuid definition)
{
    Diagnostics diagnostics;
    ValidateAuthoredGroup(groups.output, FieldGroupId::Output,
                          definition, diagnostics);
    ValidateAuthoredGroup(groups.send, FieldGroupId::Send, definition, diagnostics);
    ValidateAuthoredGroup(groups.sidechain, FieldGroupId::Sidechain, definition, diagnostics);
    ValidateAuthoredGroup(groups.spatialRating, FieldGroupId::SpatialRating,
                          definition, diagnostics);
    ValidateAuthoredGroup(groups.effects, FieldGroupId::Effect, definition, diagnostics);
    ValidateAuthoredGroup(groups.conversion, FieldGroupId::Conversion, definition, diagnostics);
    ValidateAuthoredGroup(groups.mediaLoading, FieldGroupId::MediaLoading, definition, diagnostics);
    return diagnostics;
}

std::vector<FieldGroupDiagnostic> ValidateActiveFieldGroup(
    FieldGroupId group, const FieldGroupPayload& payload,
    std::span<const FieldGroupReferenceTarget> targets)
{
    return FieldGroupReferenceCatalog(targets).Validate(group, payload);
}

FieldGroupReferenceCatalog::FieldGroupReferenceCatalog(
    std::span<const FieldGroupReferenceTarget> targets)
{
    for (const auto& target : targets) {
        const bool validKind = target.kind == FieldGroupReferenceKind::Bus ||
                               target.kind == FieldGroupReferenceKind::Attenuation ||
                               target.kind == FieldGroupReferenceKind::Effect ||
                               target.kind == FieldGroupReferenceKind::Conversion ||
                               target.kind == FieldGroupReferenceKind::Other;
        if (harken::studio::types::IsNull(target.guid) || !validKind ||
            !targets_.emplace(target.guid, target.kind).second)
            invalidTargets_.push_back(target.guid);
    }
}

std::vector<FieldGroupDiagnostic> FieldGroupReferenceCatalog::Validate(
    FieldGroupId group, const FieldGroupPayload& payload) const
{
    auto diagnostics = ValidateFieldGroupPayload(group, payload);
    if (!diagnostics.empty()) return diagnostics;
    for (const auto guid : invalidTargets_)
        AddDiagnostic(diagnostics, DiagnosticCode::InvalidReferenceCatalog,
                      group, {}, {}, guid);
    if (!diagnostics.empty()) return diagnostics;
    const auto validateReference = [&](AuthoringGuid guid,
                                       FieldGroupReferenceKind expectedKind,
                                       std::string_view field,
                                       std::optional<std::size_t> row = {}) {
        const auto target = targets_.find(guid);
        if (target == targets_.end()) {
            AddDiagnostic(diagnostics, DiagnosticCode::MissingReference,
                          group, field, row, guid);
        } else if (target->second != expectedKind) {
            AddDiagnostic(diagnostics, DiagnosticCode::WrongReferenceKind,
                          group, field, row, guid);
        }
    };
    switch (group) {
    case FieldGroupId::Output:
        validateReference(std::get<OutputFieldGroup>(payload).outputBusRef,
                          FieldGroupReferenceKind::Bus, "outputBusRef");
        break;
    case FieldGroupId::Send: {
        std::set<AuthoringGuid> seen;
        const auto& sends = std::get<SendFieldGroup>(payload).sends;
        for (std::size_t i = 0; i < sends.size(); ++i) {
            const auto guid = sends[i].targetBusID;
            if (!seen.insert(guid).second)
                AddDiagnostic(diagnostics, DiagnosticCode::DuplicateSendTarget,
                              group, "targetBusID", i, guid);
            validateReference(guid, FieldGroupReferenceKind::Bus, "targetBusID", i);
        }
        break;
    }
    case FieldGroupId::Sidechain: {
        std::set<std::pair<AuthoringGuid, bool>> seen;
        const auto& sidechains = std::get<SidechainFieldGroup>(payload).sidechains;
        for (std::size_t i = 0; i < sidechains.size(); ++i) {
            const auto guid = sidechains[i].targetBusID;
            if (!seen.emplace(guid, sidechains[i].duckTarget).second)
                AddDiagnostic(diagnostics, DiagnosticCode::DuplicateSendTarget,
                              group, "targetBusID", i, guid);
            validateReference(guid, FieldGroupReferenceKind::Bus, "targetBusID", i);
        }
        break;
    }
    case FieldGroupId::SpatialRating: {
        const auto guid = std::get<SpatialRatingFieldGroup>(payload).spatialAttenuationRef;
        if (!harken::studio::types::IsNull(guid))
            validateReference(guid, FieldGroupReferenceKind::Attenuation,
                              "spatialAttenuationRef");
        break;
    }
    case FieldGroupId::Conversion: {
        const auto guid = std::get<ConversionFieldGroup>(payload).settingsRef;
        if (!harken::studio::types::IsNull(guid))
            validateReference(guid, FieldGroupReferenceKind::Conversion, "settingsRef");
        break;
    }
    case FieldGroupId::MediaLoading:
        break;
    case FieldGroupId::Effect: {
        const auto& effects = std::get<EffectFieldGroup>(payload).effects.entries();
        for (std::size_t i = 0; i < effects.size(); ++i) {
            const auto& row = effects[i];
            if (row.mode != EffectMode::Preset) continue;
            const auto bytes = row.effectGuid.toRfc4122();
            AuthoringGuid guid{};
            for (int index = 0; index < bytes.size(); ++index) {
                auto& word = index < 8 ? guid.high : guid.low;
                word = (word << 8) | static_cast<unsigned char>(bytes[index]);
            }
            validateReference(guid, FieldGroupReferenceKind::Effect, "effectGuid", i);
        }
        break;
    }
    }
    return diagnostics;
}

FieldGroupResolver::FieldGroupResolver(
    std::span<const FieldGroupDefinitionView> definitions,
    AuthoringGuid masterBusGuid)
{
    if (harken::studio::types::IsNull(masterBusGuid))
        AddDiagnostic(diagnostics_, DiagnosticCode::InvalidMasterBus);
    for (const auto& definition : definitions) {
        const auto first = diagnostics_.size();
        if (harken::studio::types::IsNull(definition.guid))
            AddDiagnostic(diagnostics_, DiagnosticCode::InvalidDefinitionGuid);
        if (!IsContentKindValid(definition.kind))
            AddDiagnostic(diagnostics_, DiagnosticCode::InvalidContentKind);
        if (!definition.groups) {
            AddDiagnostic(diagnostics_, DiagnosticCode::MissingGroupState);
        } else {
            auto stateDiagnostics = ValidateDefinitionFieldGroups(*definition.groups);
            diagnostics_.insert(diagnostics_.end(), stateDiagnostics.begin(),
                                stateDiagnostics.end());
            if (harken::studio::types::IsNull(definition.parentGuid)) {
                ValidateRootGroup(definition.groups->output,
                    FieldGroupId::Output, definition.guid, diagnostics_);
                ValidateRootGroup(definition.groups->send,
                    FieldGroupId::Send, definition.guid, diagnostics_);
                ValidateRootGroup(definition.groups->sidechain,
                    FieldGroupId::Sidechain, definition.guid, diagnostics_);
                ValidateRootGroup(definition.groups->spatialRating,
                    FieldGroupId::SpatialRating, definition.guid, diagnostics_);
                ValidateRootGroup(definition.groups->effects,
                    FieldGroupId::Effect, definition.guid, diagnostics_);
                ValidateRootGroup(definition.groups->conversion,
                    FieldGroupId::Conversion, definition.guid, diagnostics_);
                ValidateRootGroup(definition.groups->mediaLoading,
                    FieldGroupId::MediaLoading, definition.guid, diagnostics_);
            }
        }
        if (!harken::studio::types::IsNull(definition.guid) &&
            !definitions_.emplace(definition.guid, definition).second)
            AddDiagnostic(diagnostics_, DiagnosticCode::DuplicateDefinitionGuid);
        for (auto i = first; i < diagnostics_.size(); ++i)
            diagnostics_[i].definition = definition.guid;
    }
    for (const auto& [guid, definition] : definitions_) {
        if (harken::studio::types::IsNull(definition.parentGuid)) continue;
        const auto parent = definitions_.find(definition.parentGuid);
        if (parent == definitions_.end()) {
            diagnostics_.push_back({DiagnosticCode::MissingParent, guid, {}, {},
                                    "parentGuid", {}, definition.parentGuid});
        } else if (IsContentKindValid(parent->second.kind) &&
                   IsContentKindValid(definition.kind) &&
                   !MayOwn(parent->second.kind, definition.kind)) {
            diagnostics_.push_back({DiagnosticCode::IllegalParentKind, guid, {}, {},
                                    "parentGuid", {}, definition.parentGuid});
        }
    }
    std::map<AuthoringGuid, std::uint8_t> colors;
    for (const auto& [guid, definition] : definitions_) {
        if (colors[guid] != 0) continue;
        std::vector<AuthoringGuid> path;
        auto current = guid;
        while (!harken::studio::types::IsNull(current) && definitions_.contains(current)) {
            auto& color = colors[current];
            if (color == 2) break;
            if (color == 1) {
                diagnostics_.push_back({DiagnosticCode::ParentCycle, current, {}, {},
                                        "parentGuid", {}, current});
                break;
            }
            color = 1;
            path.push_back(current);
            current = definitions_.at(current).parentGuid;
        }
        for (const auto visited : path) colors[visited] = 2;
    }
}

FieldGroupResolutionResult FieldGroupResolver::Resolve(
    AuthoringGuid definition, FieldGroupScope scope, FieldGroupId group) const
{
    if (!ok()) return {{}, diagnostics_};
    FieldGroupResolutionResult result;
    if (!IsFieldGroupScopeValid(scope))
        result.diagnostics.push_back({DiagnosticCode::InvalidPlatform, definition,
                                      group, scope, {}, {}, {}});
    if (FieldGroupName(group).empty())
        result.diagnostics.push_back({DiagnosticCode::UnknownGroup, definition,
                                      group, scope, {}, {}, {}});
    const auto found = definitions_.find(definition);
    if (found == definitions_.end())
        result.diagnostics.push_back({DiagnosticCode::UnknownDefinition, definition,
                                      group, scope, {}, {}, {}});
    if (!result.diagnostics.empty()) return result;
    switch (group) {
    case FieldGroupId::Output:
        return ResolveGroup(definitions_, found->second, scope, group,
                            &DefinitionFieldGroups::output);
    case FieldGroupId::Send:
        return ResolveGroup(definitions_, found->second, scope, group,
                            &DefinitionFieldGroups::send);
    case FieldGroupId::Sidechain:
        return ResolveGroup(definitions_, found->second, scope, group,
                            &DefinitionFieldGroups::sidechain);
    case FieldGroupId::SpatialRating:
        return ResolveGroup(definitions_, found->second, scope, group,
                            &DefinitionFieldGroups::spatialRating);
    case FieldGroupId::Effect:
        return ResolveGroup(definitions_, found->second, scope, group,
                            &DefinitionFieldGroups::effects);
    case FieldGroupId::Conversion:
        return ResolveGroup(definitions_, found->second, scope, group,
                            &DefinitionFieldGroups::conversion);
    case FieldGroupId::MediaLoading:
        return ResolveGroup(definitions_, found->second, scope, group,
                            &DefinitionFieldGroups::mediaLoading);
    }
    return result;
}

}
