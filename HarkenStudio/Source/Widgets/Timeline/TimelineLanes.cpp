#include "TimelineLanes.h"

#include "Core/PartConditions.h"
#include "Core/ProjectTypes.h"

namespace harken::studio {
namespace {

TimelineLane laneOf(ProjectItem& item)
{
    TimelineLane lane;
    lane.guid = item.guid();
    lane.item = &item;
    lane.name = item.name();
    return lane;
}

void appendParts(ProjectItem& parent, int depth, PlatformScope scope, std::vector<TimelineLane>* lanes)
{
    for (const auto& child : parent.children()) {
        const size_t index = lanes->size();
        TimelineLane lane = laneOf(*child);
        lane.depth = depth;
        lane.group = child->type == ProjectItem::Type::Container;
        if (parent.type == ProjectItem::Type::Container) {
            const PartCondition condition = PartConditions::conditionOf(*child, scope);
            lane.condition = condition.text;
            lane.used = condition.used;
        }
        const bool group = lane.group;
        lanes->push_back(std::move(lane));
        if (group) appendParts(*child, depth + 1, scope, lanes);
        (*lanes)[index].last = static_cast<int>(lanes->size()) - 1;
    }
}

}

bool TimelineLane::samePlace(const TimelineLane& other) const
{
    return guid == other.guid && item == other.item && depth == other.depth
        && last == other.last && group == other.group;
}

QRect TimelineHeaderGrid::cell(int depth, bool divided, const TimelineLaneSpan& span) const
{
    const int x = left(depth);
    return {x, span.top, divided ? level : width - x, span.height};
}

std::vector<TimelineLane> buildTimelineLanes(ProjectItem& owner, PlatformScope scope)
{
    if (owner.type == ProjectItem::Type::Track) return {laneOf(owner)};
    std::vector<TimelineLane> lanes;
    appendParts(owner, 0, scope, &lanes);
    return lanes;
}

}
