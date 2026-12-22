#pragma once

#include "Core/SelectionData.h"

#include <QIcon>
#include <QList>
#include <QString>

#include <cstdint>
#include <functional>
#include <vector>

class QMenu;

namespace harken::studio {

struct ProjectItem;

struct TimelineArrivingPart
{
    QString number;
    QString name;
    QString detail;
    QIcon icon;
    int depth = 0;
    bool created = false;
};

namespace TimelineParts {

ProjectItem* laneItemOf(ProjectItem& item);

void addModeMenu(QMenu& menu, const QString& title, const QString& name, bool enabled,
                 const std::function<void(SelectionMode)>& choose);

ProjectItem* createContainer(ProjectItem& parent, SelectionMode mode);
ProjectItem* createParent(const QList<ProjectItem*>& parts, SelectionMode mode);

QList<ProjectItem*> withoutNested(const QList<ProjectItem*>& items);
bool canAdd(const QList<ProjectItem*>& items, const ProjectItem& destination, QString* error);
bool add(const QList<ProjectItem*>& items, ProjectItem& destination);
bool place(ProjectItem& item, ProjectItem& track, int64_t start);
std::vector<TimelineArrivingPart> preview(const QList<ProjectItem*>& items, const ProjectItem& destination,
                                          const QString& destinationNumber, int depth);

}
}
