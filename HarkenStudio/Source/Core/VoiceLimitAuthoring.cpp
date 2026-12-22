#include "VoiceLimitAuthoring.h"

#include "Components/VMixNode.h"
#include "ProjectTypes.h"

#include <array>

namespace harken::studio::VoiceLimitAuthoring {
namespace {

struct Member {
    const char* field;
    const char* key;
};

constexpr std::array kMembers{
    Member{"voiceLimitEnabled", "enabled"},
    Member{"voiceLimitMaxInstances", "maxInstances"},
    Member{"voiceLimitScope", "scope"},
    Member{"voiceLimitBehavior", "behavior"},
};

const Member* memberFor(const QString& field)
{
    for (const auto& member : kMembers)
        if (field == QLatin1String(member.field)) return &member;
    return nullptr;
}

QJsonValue valueOf(const VoiceLimit& limit, const Member* member)
{
    const auto json = VoiceLimitSemantics::toJson(limit);
    return member ? json.value(QLatin1String(member->key)) : QJsonValue(json);
}

std::optional<VoiceLimit> withValue(const VoiceLimit& limit, const Member* member, const QJsonValue& value)
{
    if (!member) return VoiceLimitSemantics::fromJson(value.toObject());
    auto json = VoiceLimitSemantics::toJson(limit);
    json.insert(QLatin1String(member->key), value);
    return VoiceLimitSemantics::fromJson(json);
}

}

bool isSupported(const ProjectItem& item)
{
    return PlayablePropertyAuthoringV1::isFieldGroupDefinitionType(item.type) && item.comp<VMixNode>();
}

bool canIgnoreParent(const ProjectItem& item)
{
    return isSupported(item) && item.parent()
        && PlayablePropertyAuthoringV1::isFieldGroupDefinitionType(item.parent()->type);
}

bool isLimitMember(const QString& field)
{
    return memberFor(field) != nullptr;
}

bool isLimitField(const QString& field)
{
    return field == QLatin1String(kLimitField) || isLimitMember(field);
}

VoiceLimit effectiveLimit(const ProjectItem& item, PlatformScope scope)
{
    const auto* overlay = scope ? item.platformOverrides.find(*scope) : nullptr;
    if (overlay && overlay->voiceLimit) return *overlay->voiceLimit;
    const auto* mix = item.comp<VMixNode>();
    return mix ? mix->voiceLimit : VoiceLimit{};
}

std::optional<PlayablePropertyStateV1> readProperty(
    const ProjectItem& item, const QString& field, PlatformScope scope, bool overlayOnly)
{
    if (!isSupported(item)) return std::nullopt;
    if (field == QLatin1String(kIgnoreParentField)) {
        if (scope && overlayOnly) return PlayablePropertyStateV1{false, {}};
        return PlayablePropertyStateV1{true, item.comp<VMixNode>()->ignoreParentVoiceLimit};
    }
    if (!isLimitField(field)) return std::nullopt;
    if (scope && overlayOnly) {
        const auto* overlay = item.platformOverrides.find(*scope);
        if (!overlay || !overlay->voiceLimit) return PlayablePropertyStateV1{false, {}};
    }
    return PlayablePropertyStateV1{true, valueOf(effectiveLimit(item, scope), memberFor(field))};
}

bool restoreProperty(ProjectItem& item, const QString& field,
                     const PlayablePropertyStateV1& state, PlatformScope scope)
{
    if (!isSupported(item) || (scope && scope->isNull())) return false;
    auto& mix = *item.comp<VMixNode>();
    if (field == QLatin1String(kIgnoreParentField)) {
        if (scope || (state.present && !state.value.isBool())) return false;
        mix.ignoreParentVoiceLimit = state.present && state.value.toBool();
        return true;
    }
    if (!isLimitField(field)) return false;
    const auto* member = memberFor(field);
    if (scope && !state.present) {
        if (member) return false;
        if (auto* overlay = item.platformOverrides.find(*scope)) {
            overlay->voiceLimit.reset();
            item.platformOverrides.eraseEmpty(*scope);
        }
        return true;
    }
    const auto next = withValue(effectiveLimit(item, scope), member,
                                state.present ? state.value : valueOf(VoiceLimit{}, member));
    if (!next) return false;
    if (scope) item.platformOverrides.ensure(*scope)->voiceLimit = next;
    else mix.voiceLimit = *next;
    return true;
}

}
