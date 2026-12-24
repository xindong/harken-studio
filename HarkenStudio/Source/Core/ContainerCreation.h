#pragma once

#include "SelectionData.h"

#include <QList>

namespace harken::studio {

struct ProjectItem;

namespace ContainerCreation {

bool setMode(ProjectItem& container, SelectionMode mode);
ProjectItem* createParent(const QList<ProjectItem*>& children, SelectionMode mode);

}
}
