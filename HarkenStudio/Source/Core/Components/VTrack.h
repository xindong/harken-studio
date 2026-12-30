#pragma once

#include "../Component.h"
#include "../Timeline/TimelineTypes.h"

namespace harken::studio {

class VTrack final : public IComponent, public TimelineBounds
{
public:
    static constexpr ComponentType kType = ComponentType::Track;

    ComponentType getType() const override { return kType; }
    QJsonObject toJson() const override;
    bool fromJson(const QJsonObject& json) override;

    ClipLedger clips;

    std::optional<LayerFrame> frame;
};

}
