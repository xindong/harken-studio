#pragma once

#include "../Component.h"
#include "../Timeline/TimeSettings.h"

#include <optional>

namespace harken::studio {

class VTime final : public IComponent
{
public:
    static constexpr ComponentType kType = ComponentType::Time;

    ComponentType getType() const override { return kType; }
    QJsonObject toJson() const override;
    bool fromJson(const QJsonObject& json) override;

    bool inherit = true;
    std::optional<TimeSettings> local;

    TimeSettings effective;
};

}
