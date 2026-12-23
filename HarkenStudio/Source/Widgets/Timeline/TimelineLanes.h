#pragma once

#include "Core/ProjectPlatform.h"

#include <QRect>
#include <QString>
#include <QUuid>

#include <algorithm>
#include <vector>

namespace harken::studio {

struct ProjectItem;

struct TimelineLane
{
    QUuid guid;
    ProjectItem* item = nullptr;
    QString name;
    QString condition;
    int depth = 0;
    int last = 0;
    bool group = false;
    bool used = true;

    bool samePlace(const TimelineLane& other) const;
};

struct TimelineLaneSpan
{
    int top = 0;
    int height = 0;

    int bottom() const { return top + height; }
    int middle() const { return top + height / 2; }
};

struct TimelineHeaderGrid
{
    int width = 0;
    int level = 0;

    int left(int depth) const { return depth * level; }
    QRect cell(int depth, bool divided, const TimelineLaneSpan& span) const;
};

std::vector<TimelineLane> buildTimelineLanes(ProjectItem& owner, PlatformScope scope);

template <typename Lane>
int timelineLevels(const std::vector<Lane>& lanes)
{
    int levels = 1;
    for (const Lane& lane : lanes) levels = std::max(levels, lane.depth + 1);
    return levels;
}

template <typename Lane, typename RowHeight>
std::vector<TimelineLaneSpan> stackTimelineLanes(const std::vector<Lane>& lanes, const RowHeight& rowHeight)
{
    std::vector<TimelineLaneSpan> spans(lanes.size());
    int top = 0;
    for (int index = 0; index < static_cast<int>(lanes.size()); ++index) {
        spans[index].top = top;
        if (lanes[index].last != index) continue;
        spans[index].height = rowHeight(index);
        top = spans[index].bottom();
    }
    for (size_t index = 0; index < lanes.size(); ++index)
        spans[index].height = spans[lanes[index].last].bottom() - spans[index].top;
    return spans;
}

}
