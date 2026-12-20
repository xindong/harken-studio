#pragma once

#include <QSet>

namespace harken::studio {

struct ObjectChanges;
struct ProjectData;
struct ProjectItem;
bool refreshFieldGroupDerivedViews(ProjectData& project);
bool rebuildFieldGroupDerivedViews(ProjectData& project);
QSet<ProjectItem*> affectedFieldGroupDefinitions(const ProjectData& project,
                                                const ObjectChanges& changes);

}
