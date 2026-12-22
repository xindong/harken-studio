#pragma once

#include "Components/VConversion.h"
#include "FieldGroups.h"

namespace harken::studio { struct ProjectData; }

namespace harken::studio::ConversionDefaults {

void createProjectConversions(ProjectData& project);
ConversionConfig newConfig();
void applyRootDefaults(const ProjectData& project, AuthoredGroup<ConversionFieldGroup>& conversion);

}
