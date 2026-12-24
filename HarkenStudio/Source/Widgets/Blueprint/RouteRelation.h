#pragma once

#include "RouteModel.h"

namespace harken::studio {

struct RouteSubjects
{
    std::vector<size_t> selected; // objects count with everything inside them
    std::vector<size_t> routes;
    std::vector<size_t> users; // objects that refer to something, each on its own
};

// What belongs to the ways sound takes through the subjects, all the way to the Master Bus.
struct RouteRelation
{
    std::vector<bool> entries; // including what the related objects are inside of
    std::vector<bool> routes;
    std::vector<size_t> inside; // related objects inside each entry
};

RouteRelation relateRoutes(const RouteModel& model, const RouteSubjects& subjects);

// The objects and Buses that the given Actions work on, or that use the given items directly.
std::vector<QUuid> routeUsers(const ProjectData& project, const std::vector<const ProjectItem*>& items);

}
