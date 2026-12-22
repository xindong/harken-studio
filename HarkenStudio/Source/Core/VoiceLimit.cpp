#include "VoiceLimit.h"

#include <cmath>

namespace harken::studio::VoiceLimitSemantics {
namespace {

constexpr auto kEnabledKey = "enabled";
constexpr auto kMaxInstancesKey = "maxInstances";
constexpr auto kScopeKey = "scope";
constexpr auto kBehaviorKey = "behavior";
constexpr auto kGlobal = "global";
constexpr auto kPerEmitter = "perEmitter";
constexpr auto kRejectNew = "rejectNew";
constexpr auto kStopOldest = "stopOldest";

std::optional<int> boundedInteger(const QJsonValue& value, int minimum, int maximum)
{
    const double number = value.toDouble(minimum - 1.0);
    if (!value.isDouble() || number != std::trunc(number) || number < minimum || number > maximum)
        return std::nullopt;
    return static_cast<int>(number);
}

}

QJsonObject toJson(const VoiceLimit& limit)
{
    return {
        {QLatin1String(kEnabledKey), limit.enabled},
        {QLatin1String(kMaxInstancesKey), limit.maxInstances},
        {QLatin1String(kScopeKey), QLatin1String(
            limit.scope == VoiceLimitScope::PerEmitter ? kPerEmitter : kGlobal)},
        {QLatin1String(kBehaviorKey), QLatin1String(
            limit.behavior == VoiceLimitBehavior::StopOldest ? kStopOldest : kRejectNew)}};
}

std::optional<VoiceLimit> fromJson(const QJsonObject& json)
{
    const auto enabled = json.value(QLatin1String(kEnabledKey));
    const auto maxInstances = boundedInteger(
        json.value(QLatin1String(kMaxInstancesKey)), kMinInstances, kMaxInstances);
    const auto scope = json.value(QLatin1String(kScopeKey)).toString();
    const auto behavior = json.value(QLatin1String(kBehaviorKey)).toString();
    if (json.size() != 4 || !enabled.isBool() || !maxInstances
        || (scope != QLatin1String(kGlobal) && scope != QLatin1String(kPerEmitter))
        || (behavior != QLatin1String(kRejectNew) && behavior != QLatin1String(kStopOldest)))
        return std::nullopt;
    return VoiceLimit{
        enabled.toBool(), *maxInstances,
        scope == QLatin1String(kPerEmitter) ? VoiceLimitScope::PerEmitter : VoiceLimitScope::Global,
        behavior == QLatin1String(kStopOldest) ? VoiceLimitBehavior::StopOldest
                                               : VoiceLimitBehavior::RejectNew};
}

std::optional<int> globalInstancesFromJson(const QJsonValue& value)
{
    return boundedInteger(value, kUnlimitedGlobalInstances, kMaxGlobalInstances);
}

}
