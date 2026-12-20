
#include "BusInspectorSchema.h"
#include "SendsFieldSchema.h"
#include "EffectsFieldSchema.h"
#include "ProjectItemInspectorRows.h"
#include "Core/Components/VBus.h"
#include "Core/Components/VMixNode.h"
#include "Core/ProjectManager.h"
#include "Shared/SchemaFieldPick.h"

namespace harken::studio {

namespace {

#if defined(__clang__)
#  pragma clang diagnostic push
#  pragma clang diagnostic ignored "-Wmissing-designated-field-initializers"
#  pragma clang diagnostic ignored "-Wmissing-field-initializers"
#endif
PropertyDescriptor inputsDescriptor()
{
    return {
        .field="inputs", .ownerComponent=ComponentType::Bus,
        .type=PropType::List, .label="Inputs", .section=PropertySection::Input,
        .flags={.readOnly=true, .serialize=false, .settableByName=false},
        .elementSchema={
            { .field="source", .type=PropType::ObjectRef, .label="Source" },
            { .field="level", .type=PropType::Float, .label="Volume", .unit=" dB",
              .min=-96.0, .max=24.0, .decimals=1 },
        },
        .listPresentation=ListPresentation::Display,
        .get=[](const IComponent* c) -> QVariant {
            const ProjectItem* host = c ? c->hostItem() : nullptr;
            if (!host) return {};
            QVariantList out;
            for (const auto& input : ProjectManager::instance().collectMainInputs(host->guid()))
            {
                out.push_back(QVariantMap{
                    { QStringLiteral("source"), input.sourceGuid.toString(QUuid::WithoutBraces) },
                    { QStringLiteral("level"),  input.levelDb } });
            }
            return QVariant(out);
        },
    };
}

PropertyDescriptor receivesDescriptor()
{
    const auto& sendColumns = pickSchemaField(VMixNode::schema(), QLatin1String("sends"))->elementSchema;
    auto level = *pickSchemaField(sendColumns, QLatin1String("sendLevel"));
    level.field = QStringLiteral("level");
    return withInspectorRowOrder({
        .field="receives", .ownerComponent=ComponentType::Bus,
        .type=PropType::List, .label="Receives", .section=PropertySection::Receive,
        .flags={.readOnly=true, .serialize=false, .settableByName=false},
        .elementSchema={
            { .field="source", .type=PropType::ObjectRef, .label="Source" },
            level,
            { .field="type", .type=PropType::String, .label="Type", .def="Send" },
            { .field="duckTarget", .type=PropType::Bool, .label="Ducking" },
        },
        .listPresentation=ListPresentation::Display,
        .get=[](const IComponent* c) -> QVariant {
            const ProjectItem* host = c ? c->hostItem() : nullptr;
            if (!host) return {};
            QVariantList out;
            for (const auto& in : ProjectManager::instance().collectIncomingSends(host->guid()))
                out.push_back(QVariantMap{
                    { QStringLiteral("type"), sendTypeName(in.type) },
                    { QStringLiteral("duckTarget"), in.type == SendType::Sidechain ? QVariant(in.duckTarget) : QVariant{} },
                    { QStringLiteral("source"), in.sourceGuid.toString(QUuid::WithoutBraces) },
                    { QStringLiteral("level"),  VMixNode::linearToDb(in.level) } });
            return QVariant(out);
        },
    });
}
#if defined(__clang__)
#  pragma clang diagnostic pop
#endif

}

const PropertySchema& busInspectorSchema()
{
    static const PropertySchema s = [] {
        struct Entry { const PropertySchema& src; QLatin1String field; };
        const Entry entries[] = {
            { VMixNode::schema(), QLatin1String("volume") },
            { VMixNode::schema(), QLatin1String("pitch") },
            { VMixNode::schema(), QLatin1String("filter") },
            { VBus::schema(),     QLatin1String("pan") },
            { VMixNode::schema(), QLatin1String("outputBusId") },
            { VMixNode::schema(), QLatin1String("outputBusVolume") },
        };

        PropertySchema out;
        for (const auto& e : entries)
            if (const auto* d = pickSchemaField(e.src, e.field))
                out.push_back(*d);
        for (auto& d : out)
            if (d.field == QLatin1String("outputBusId"))
                d.flags.readOnly = true;
        out.push_back(effectsInspectorDescriptor());
        out.push_back(inputsDescriptor());
        out.push_back(routesInspectorDescriptor(SendType::Send));
        out.push_back(routesInspectorDescriptor(SendType::Sidechain));
        out.push_back(receivesDescriptor());
        out.push_back(notesInspectorDescriptor());
        return out;
    }();
    return s;
}

}
