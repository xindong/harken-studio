#pragma once

namespace harken::studio {

struct ProjectData;
bool refreshFieldGroupDerivedViews(ProjectData& project);
bool rebuildFieldGroupDerivedViews(ProjectData& project);

}
