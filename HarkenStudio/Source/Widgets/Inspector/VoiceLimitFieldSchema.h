#pragma once

#include "Core/PropertyDescriptor.h"
#include "Core/VoiceLimitAuthoring.h"

namespace harken::studio {

inline constexpr char kParentVoiceLimitsField[] = "parentVoiceLimits";

inline PropertySchema voiceLimitInspectorRows()
{
    const auto row = [](const char* field, const char* label, PropType type) {
        PropertyDescriptor descriptor;
        descriptor.field = QLatin1String(field);
        descriptor.ownerComponent = ComponentType::MixNode;
        descriptor.type = type;
        descriptor.label = QLatin1String(label);
        descriptor.section = PropertySection::VoiceLimit;
        descriptor.flags.serialize = false;
        return descriptor;
    };
    auto parents = row(kParentVoiceLimitsField, "Parent Limits", PropType::String);
    parents.flags.readOnly = true;
    parents.flags.settableByName = false;
    auto instances = row("voiceLimitMaxInstances", "Max Voice Instances", PropType::Float);
    instances.decimals = 0;
    instances.min = VoiceLimitSemantics::kMinInstances;
    instances.max = VoiceLimitSemantics::kMaxInstances;
    instances.def = VoiceLimit{}.maxInstances;
    auto scope = row("voiceLimitScope", "Limit Scope", PropType::Enum);
    scope.options = {{QStringLiteral("Per Emitter"), QStringLiteral("perEmitter")},
                     {QStringLiteral("Global"), QStringLiteral("global")}};
    auto behavior = row("voiceLimitBehavior", "When Limit Reached", PropType::Enum);
    behavior.options = {{QStringLiteral("Reject New"), QStringLiteral("rejectNew")},
                        {QStringLiteral("Stop Oldest"), QStringLiteral("stopOldest")}};
    for (auto* own : {&instances, &scope, &behavior})
        own->editCondition = QStringLiteral("voiceLimitEnabled == true");
    return {row(VoiceLimitAuthoring::kShareParentField, "Share Parent Limit", PropType::Bool), parents,
            row("voiceLimitEnabled", "Own Limit", PropType::Bool), instances, scope, behavior};
}

}
