#pragma once

#include "Core/Components/VTime.h"
#include "Core/ProjectTypes.h"
#include "Core/PropertyDescriptor.h"
#include "Core/Timeline/TimeInheritance.h"

#include <QVariantMap>

namespace harken::studio {

#if defined(__clang__)
#  pragma clang diagnostic push
#  pragma clang diagnostic ignored "-Wmissing-designated-field-initializers"
#  pragma clang diagnostic ignored "-Wmissing-field-initializers"
#endif

inline PropertyDescriptor timeInspectorDescriptor()
{
    return {
        .field="time", .ownerComponent=ComponentType::Time, .type=PropType::Struct, .label="Time",
        .section=PropertySection::Time, .flags={.serialize=false},
        .elementSchema={
            {.field="inherit", .type=PropType::Bool, .label="Inherit"},
            {.field="tempo", .type=PropType::Float, .label="Tempo",
             .min=TimeSettings::kMinTempo, .max=TimeSettings::kMaxTempo, .decimals=3},
            {.field="timeSignature", .type=PropType::String, .label="Time Signature"},
        },
        .getItem=[](const ProjectItem* item) -> QVariant {
            const auto* time = item ? item->comp<VTime>() : nullptr;
            if (!time) return {};
            return QVariantMap{{QStringLiteral("inherit"), time->inherit},
                               {QStringLiteral("tempo"), time->effective.tempo()},
                               {QStringLiteral("timeSignature"), time->effective.timeSignature()}};
        },
        .appliesTo=TimeInheritance::carriesTime,
    };
}

#if defined(__clang__)
#  pragma clang diagnostic pop
#endif

}
