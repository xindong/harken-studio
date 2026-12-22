#pragma once

#include "PlayablePropertyAuthoringV1.h"
#include "VoiceLimit.h"

namespace harken::studio::VoiceLimitAuthoring {

inline constexpr char kIgnoreParentField[] = "ignoreParentVoiceLimit";
inline constexpr char kLimitField[] = "voiceLimit";

bool isSupported(const ProjectItem& item);
bool canIgnoreParent(const ProjectItem& item);
bool isLimitMember(const QString& field);
bool isLimitField(const QString& field);

VoiceLimit effectiveLimit(const ProjectItem& item, PlatformScope scope = std::nullopt);
std::optional<PlayablePropertyStateV1> readProperty(
    const ProjectItem& item, const QString& field, PlatformScope scope = std::nullopt,
    bool overlayOnly = false);
bool restoreProperty(ProjectItem& item, const QString& field,
                     const PlayablePropertyStateV1& state, PlatformScope scope);

}
