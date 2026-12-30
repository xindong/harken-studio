#pragma once

#include "ProjectTypes.h"

namespace harken::studio::LayerState {

void adopt(ProjectItem& root);
void adoptProject(ProjectData& project);
void carryOver(const ProjectItem& source, ProjectItem& copy);

}
