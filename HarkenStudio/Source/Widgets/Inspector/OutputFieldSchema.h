
#pragma once

#include "Core/Components/VMixNode.h"
#include "Core/ProjectManager.h"
#include "Shared/SchemaFieldPick.h"

namespace harken::studio {

inline PropertyDescriptor outputInspectorDescriptor()
{
    PropertyDescriptor d;
    if (const auto* src = pickSchemaField(VMixNode::schema(), QLatin1String("outputBusId")))
        d = *src;
    d.refSelectable = [](const QUuid& hostGuid, const QUuid& candidateGuid) {
        return ProjectManager::instance().outputBusSelectable(hostGuid, candidateGuid);
    };
    return d;
}

}
