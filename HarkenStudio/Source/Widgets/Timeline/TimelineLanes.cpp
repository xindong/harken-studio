#include "TimelineLanes.h"

#include "Core/PartConditions.h"
#include "Core/PartLayer.h"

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

void appendParts(ProjectItem& parent, int depth, const QString& prefix, const QSet<QUuid>& collapsed,
                 PlatformScope scope, std::vector<TimelineLane>* lanes)
{
    int ordinal = 0;
    for (const auto& child : parent.children()) {
        TimelineLane lane = laneOf(*child);
        lane.number = prefix + QString::number(++ordinal);
        lane.depth = depth;
        lane.group = child->type == ProjectItem::Type::Container;
        if (parent.type == ProjectItem::Type::Container) {
            const PartCondition condition = PartConditions::conditionOf(*child, scope);
            lane.condition = condition.text;
            lane.used = condition.used;
        }
        if (lane.group) {
            lane.collapsed = collapsed.contains(lane.guid);
            lane.summary = PartConditions::summaryOf(*child, scope);
            PartLayer::visitPartTracks(*child, [&lane](const ProjectItem&) { ++lane.parts; });
        }
        const bool open = lane.group && !lane.collapsed;
        const QString number = lane.number;
        lanes->push_back(std::move(lane));
        if (open) appendParts(*child, depth + 1, number + QLatin1Char('.'), collapsed, scope, lanes);
    }
}

}

bool TimelineLane::sameRow(const TimelineLane& other) const
{
    return guid == other.guid && item == other.item && number == other.number && depth == other.depth
        && group == other.group && collapsed == other.collapsed;
}

std::vector<TimelineLane> buildTimelineLanes(ProjectItem& owner, const QSet<QUuid>& collapsed,
                                             PlatformScope scope)
{
    if (owner.type == ProjectItem::Type::Track) return {laneOf(owner)};
    std::vector<TimelineLane> lanes;
    appendParts(owner, 0, {}, collapsed, scope, &lanes);
    return lanes;
}

}
