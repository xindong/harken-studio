#pragma once

#include "TimeSettings.h"

#include <functional>

namespace harken::studio {

struct ProjectItem;

namespace TimeInheritance {

bool carriesTime(const ProjectItem& item);
const ProjectItem* source(const ProjectItem& item);
TimeSettings settingsFor(const ProjectItem* parent);
void refresh(ProjectItem& root, const std::function<void(ProjectItem&)>& changed = {});

}
}
