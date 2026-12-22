#pragma once

#include "ProjectPlatform.h"

#include <QString>

namespace harken::studio {

struct ProjectItem;

struct PartCondition
{
    QString text;
    bool used = true;

    bool operator==(const PartCondition&) const = default;
};

namespace PartConditions {

PartCondition conditionOf(const ProjectItem& child, PlatformScope scope = std::nullopt);
QString summaryOf(const ProjectItem& container, PlatformScope scope = std::nullopt);

}
}
