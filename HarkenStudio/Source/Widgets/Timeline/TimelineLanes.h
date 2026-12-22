#pragma once

#include "Core/ProjectPlatform.h"

#include <QSet>
#include <QString>
#include <QUuid>

#include <vector>

namespace harken::studio {

struct ProjectItem;

struct TimelineLane
{
    QUuid guid;
    ProjectItem* item = nullptr;
    QString name;
    QString number;
    QString condition;
    QString summary;
    int depth = 0;
    int parts = 0;
    bool group = false;
    bool collapsed = false;
    bool used = true;

    bool sameRow(const TimelineLane& other) const;
};

std::vector<TimelineLane> buildTimelineLanes(ProjectItem& owner, const QSet<QUuid>& collapsed,
                                             PlatformScope scope);

}
