#include "SegmentInspectorSchema.h"
#include "ContentObjectSchemaRows.h"
#include "TimeFieldSchema.h"

namespace harken::studio {

const PropertySchema& segmentInspectorSchema()
{
    static const PropertySchema s = [] {
        auto rows = contentObjectInspectorRows(ProjectItem::Type::Segment);
        rows.push_back(timeInspectorDescriptor());
        return rows;
    }();
    return s;
}

}
