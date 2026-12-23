#pragma once

#include "Core/Components/VSegment.h"
#include "Core/ProjectTypes.h"
#include "Core/PropertyDescriptor.h"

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
        .field="time", .ownerComponent=ComponentType::Segment, .type=PropType::Struct, .label="Time",
        .section=PropertySection::Time, .flags={.serialize=false},
        .elementSchema={
            {.field="tempo", .type=PropType::Float, .label="Tempo",
             .min=TimeSettings::kMinTempo, .max=TimeSettings::kMaxTempo, .decimals=3},
            {.field="timeSignature", .type=PropType::String, .label="Time Signature"},
        },
        .getItem=[](const ProjectItem* item) -> QVariant {
            const auto* segment = item ? item->comp<VSegment>() : nullptr;
            if (!segment) return {};
            return QVariantMap{{QStringLiteral("tempo"), segment->time.tempo()},
                               {QStringLiteral("timeSignature"), segment->time.timeSignature()}};
        },
    };
}

#if defined(__clang__)
#  pragma clang diagnostic pop
#endif

}
