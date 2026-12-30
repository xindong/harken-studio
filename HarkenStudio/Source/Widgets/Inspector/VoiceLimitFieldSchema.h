#pragma once

#include "Core/PropertyDescriptor.h"
#include "Core/VoiceLimitAuthoring.h"

namespace harken::studio {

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
    auto instances = row("voiceLimitMaxInstances", "Max Voice Instances", PropType::Float);
    instances.decimals = 0;
    instances.min = VoiceLimitSemantics::kMinInstances;
    instances.max = VoiceLimitSemantics::kMaxInstances;
    instances.def = VoiceLimit{}.maxInstances;
    auto scope = row("voiceLimitScope", "Limit Scope", PropType::Enum);
    scope.options = {{QStringLiteral("Per Emitter"), QStringLiteral("perEmitter")},
                     {QStringLiteral("Global"), QStringLiteral("global")}};
    auto behavior = row("voiceLimitBehavior", "Limit Behavior", PropType::Enum);
    behavior.options = {{QStringLiteral("Reject New"), QStringLiteral("rejectNew")},
                        {QStringLiteral("Stop Oldest"), QStringLiteral("stopOldest")}};
    for (auto* own : {&instances, &scope, &behavior})
        own->editCondition = QStringLiteral("voiceLimitEnabled == true");
    return {row(VoiceLimitAuthoring::kIgnoreParentField, "Ignore Parent Limit", PropType::Bool),
            row("voiceLimitEnabled", "Enable Own Limit", PropType::Bool), instances, scope, behavior};
}

}
