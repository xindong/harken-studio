#pragma once

#include "../Component.h"
#include "../Timeline/TimeSettings.h"
#include "../Timeline/TimelineTypes.h"

namespace harken::studio {

class VSegment final : public IComponent, public TimelineBounds
{
public:
    static constexpr ComponentType kType = ComponentType::Segment;
    static constexpr int64_t kDefaultDurationSeconds = 10;

    ComponentType getType() const override { return kType; }
    QJsonObject toJson() const override;
    bool fromJson(const QJsonObject& json) override;

    TimeSettings time;
    SegmentTimeSpec clock() const { return time.clock(); }
};

}
