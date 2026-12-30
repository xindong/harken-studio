
#pragma once

#include "Core/Components/VAudio.h"
#include "Core/Components/VMixNode.h"
#include "Core/Components/VSpatial.h"
#include "Core/ContainerBehaviorSemantics.h"
#include "Core/PlayablePropertyAuthoringV1.h"
#include "Core/FieldGroups.h"
#include "SendsFieldSchema.h"
#include "VoiceLimitFieldSchema.h"
#include "EffectsFieldSchema.h"
#include "ProjectItemInspectorRows.h"
#include "Shared/SchemaFieldPick.h"

#include <algorithm>
#include <iterator>
#include <utility>

namespace harken::studio {

inline PropertySchema contentObjectInspectorRows(ProjectItem::Type type)
{
    PropertySchema out;
    out.reserve(std::size(harken::studio::PlayablePropertyAuthoringV1::fields()));
    for (const auto& field : harken::studio::PlayablePropertyAuthoringV1::fields()) {
        if (!PlayablePropertyAuthoringV1::isInspectorVisible(field.id)
            || field.id == static_cast<uint8_t>(harkenplayableproperties::PlayablePropertyIdV1::LoopCount))
            continue;
        const auto group = FieldGroupForProperty(
            static_cast<harkenplayableproperties::PlayablePropertyIdV1>(field.id));
        if (group ? !PlayablePropertyAuthoringV1::isFieldGroupDefinitionType(type)
                  : !PlayablePropertyAuthoringV1::isSlotApplicable(type, field.id))
            continue;
        const PropertySchema* schema = nullptr;
        const QLatin1String component(field.component);
        if (component == QLatin1String("audio")) schema = &VAudio::schema();
        else if (component == QLatin1String("mixnode")) schema = &VMixNode::schema();
        else if (component == QLatin1String("spatial")) schema = &VSpatial::schema();
        if (!schema) continue;
        const auto* storage = pickSchemaField(
            *schema, QLatin1String(field.storageField));
        if (!storage) continue;
        PropertyDescriptor descriptor = field.wire
                == harkenplayableproperties::PlayablePropertyWireV1::RowSpan
            ? routesInspectorDescriptor(SendType::Send) : *storage;
        descriptor.field = QLatin1String(field.fieldName);
        descriptor.jsonKey = QLatin1String(field.jsonKey);
        descriptor.flags.sourceIndicator = false;
        auto position = out.end();
        if (field.referenceRole
            == harkenplayableproperties::PlayablePropertyReferenceRoleV1::OutputBus) {
            descriptor.refFilter = static_cast<int>(ProjectItem::Type::Bus);
            position = std::find_if(out.begin(), out.end(), [](const PropertyDescriptor& d) {
                return d.field == QLatin1String("outputBusVolume");
            });
        } else if (field.referenceRole
                 == harkenplayableproperties::PlayablePropertyReferenceRoleV1::Attenuation) {
            descriptor.refFilter = static_cast<int>(ProjectItem::Type::Attenuation);
            position = std::find_if(out.begin(), out.end(), [](const PropertyDescriptor& d) {
                return d.field == QLatin1String("spatialAttenuationDistanceScaling");
            });
        }
        out.insert(position, std::move(descriptor));
        if (field.wire == harkenplayableproperties::PlayablePropertyWireV1::RowSpan)
            out.push_back(routesInspectorDescriptor(SendType::Sidechain));
    }
    if (const auto* filter = pickSchemaField(VMixNode::schema(), QLatin1String("filter"))) {
        auto afterPitch = std::find_if(out.begin(), out.end(), [](const PropertyDescriptor& d) {
            return d.field == QLatin1String("pitch");
        });
        out.insert(afterPitch == out.end() ? out.end() : std::next(afterPitch), *filter);
    }
    out.push_back(effectsInspectorDescriptor());
    PropertyDescriptor conversion;
    conversion.field = QStringLiteral("settingsRef");
    conversion.type = PropType::ObjectRef;
    conversion.label = QStringLiteral("Settings");
    conversion.section = PropertySection::Conversion;
    conversion.flags.serialize = false;
    conversion.refFilter = static_cast<int>(ProjectItem::Type::Conversion);
    out.push_back(std::move(conversion));
    for (const auto [field, label] : {std::pair{"stream", "Stream"}, {"separateMediaFile", "Separate Media File"}}) {
        PropertyDescriptor mediaLoading;
        mediaLoading.field = QLatin1String(field);
        mediaLoading.type = PropType::Bool;
        mediaLoading.label = QLatin1String(label);
        mediaLoading.section = PropertySection::MediaLoading;
        mediaLoading.flags.serialize = false;
        out.push_back(std::move(mediaLoading));
    }
    for (auto& row : voiceLimitInspectorRows()) out.push_back(std::move(row));
    out.push_back(notesInspectorDescriptor());
    return out;
}

inline PropertyDescriptor loopInspectorDescriptor(PropertySection section)
{
    auto loop = *pickSchemaField(VAudio::schema(), QLatin1String("loopCount"));
    loop.section = section;
    loop.appliesTo = ContainerBehaviorSemantics::hasLoop;
    return loop;
}

}
