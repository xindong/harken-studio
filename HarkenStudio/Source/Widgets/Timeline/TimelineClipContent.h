#pragma once

#include "Core/ProjectPlatform.h"

#include <QColor>

#include <cstdint>
#include <vector>

namespace harken::studio {

struct ProjectItem;

struct TimelineMiniature
{
    struct Span
    {
        int64_t start = 0;
        int64_t end = 0;
        int row = 0;
        QColor color;
    };

    std::vector<Span> spans;
    int rows = 0;
};

struct UnplayedPickup
{
    int64_t shortest = 0;
    int64_t longest = 0;
};

TimelineMiniature miniatureOf(const ProjectItem& owner);
TimelineMiniature overviewOf(const ProjectItem& owner);
UnplayedPickup unplayedPickupOf(const ProjectItem& target, PlatformScope scope);

}
