#pragma once

#include <QJsonObject>

#include <optional>

namespace harken::studio {

enum class VoiceLimitScope { Global, PerEmitter };
enum class VoiceLimitBehavior { RejectNew, StopOldest };

struct VoiceLimit {
    bool enabled = false;
    int maxInstances = 32;
    VoiceLimitScope scope = VoiceLimitScope::Global;
    VoiceLimitBehavior behavior = VoiceLimitBehavior::RejectNew;

    bool operator==(const VoiceLimit&) const = default;
};

namespace VoiceLimitSemantics {

inline constexpr int kMinInstances = 1;
inline constexpr int kMaxInstances = 1000;

inline constexpr int kUnlimitedGlobalInstances = 0;
inline constexpr int kDefaultGlobalInstances = 256;
inline constexpr int kMaxGlobalInstances = 16384;

constexpr bool isGlobalInstances(int value)
{
    return value >= kUnlimitedGlobalInstances && value <= kMaxGlobalInstances;
}

QJsonObject toJson(const VoiceLimit& limit);
std::optional<VoiceLimit> fromJson(const QJsonObject& json);
std::optional<int> globalInstancesFromJson(const QJsonValue& value);

}

}
