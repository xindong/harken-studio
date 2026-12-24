#include "TimelineClipContent.h"

#include "Core/Components/VSelection.h"
#include "Core/Components/VTrack.h"
#include "Core/PartLayer.h"
#include "Core/ProjectManager.h"
#include "Core/Timeline/TimelineEditing.h"

#include <algorithm>
#include <limits>

namespace harken::studio {

TimelineMiniature miniatureOf(const ProjectItem& owner)
{
    TimelineMiniature miniature;
    const SegmentTimeSpec time = TimelineEditing::timeSpecOf(owner);
    PartLayer::visitPartTracks(owner, [&](const ProjectItem& track) {
        const int row = miniature.rows++;
        for (const Clip& clip : track.comp<VTrack>()->clips.items) {
            const ProjectItem* target = ProjectManager::instance().findItemByGuid(clip.targetGuid);
            const uint32_t color = track.color != 0 ? track.color : target ? target->color : 0;
            const TimelineSpan span = TimelineSemantics::clipSpan(clip, time);
            miniature.spans.push_back({span.start, span.end, row,
                                       color != 0 ? QColor::fromRgba(color) : QColor()});
        }
    });
    return miniature;
}

UnplayedPickup unplayedPickupOf(const ProjectItem& target, PlatformScope scope)
{
    if (target.type == ProjectItem::Type::Segment) {
        int64_t start = 0;
        PartLayer::visitPartTracks(target, [&start, time = TimelineEditing::timeSpecOf(target)](const ProjectItem& track) {
            for (const Clip& clip : track.comp<VTrack>()->clips.items)
                start = std::min(start, TimelineSemantics::clipSpan(clip, time).start);
        });
        return {-start, -start};
    }
    const auto* selection = target.comp<VSelection>();
    if (!selection) return {};
    auto rows = selection->activeRows(scope);
    if (rows.empty()) return {};
    if (selection->mode == SelectionMode::Sequence && selection->isQueue() && !selection->behavior.resumeFromLast)
        rows.resize(1);
    UnplayedPickup result{std::numeric_limits<int64_t>::max(), 0};
    for (const auto& row : rows) {
        const ProjectItem* child = ProjectManager::instance().findItemByGuid(row.childGuid);
        const UnplayedPickup pickup = child ? unplayedPickupOf(*child, scope) : UnplayedPickup{};
        result.shortest = std::min(result.shortest, pickup.shortest);
        result.longest = std::max(result.longest, pickup.longest);
    }
    return result;
}

}
