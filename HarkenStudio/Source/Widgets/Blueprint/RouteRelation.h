#pragma once

#include "RouteModel.h"

namespace harken::studio {

struct RouteSubjects
{
    std::vector<size_t> selected;
    std::vector<size_t> routes;
    std::vector<size_t> users; // of what is selected in the Explorer
};

// What belongs to the ways sound takes through the subjects, all the way to the Master Bus.
struct RouteRelation
{
    // Including what the related objects are inside of. A Bus is only related when sound passes it.
    std::vector<bool> entries;
    std::vector<bool> routes;
    // Selected objects, whatever they contain; objects whose sound goes to a selected Bus or through a
    // selected route; users. Buses only ever count as users.
    std::vector<bool> counted;
    std::vector<size_t> inside; // how many of the counted are inside each entry
};

RouteRelation relateRoutes(const RouteModel& model, const RouteSubjects& subjects);

// The objects and Buses that the given Actions work on, or that use the given items directly.
std::vector<QUuid> routeUsers(const ProjectData& project, const std::vector<const ProjectItem*>& items);

}
