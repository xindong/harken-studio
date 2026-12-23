#include "LayerState.h"

#include "Components/VSegment.h"
#include "Components/VSelection.h"
#include "Components/VTime.h"
#include "Components/VTrack.h"
#include "PartLayer.h"
#include "Timeline/TimeInheritance.h"

namespace harken::studio::LayerState {
namespace {

void adoptFrames(ProjectItem& item)
{
    const ProjectItem* segment = PartLayer::owningSegment(item);
    const LayerFrame frame{segment ? segment->guid() : QUuid{}, {}, {}};
    if (auto* track = item.comp<VTrack>()) track->frame = frame;
    if (auto* selection = item.comp<VSelection>()) selection->frame = frame;
    for (const auto& child : item.children())
        if (child) adoptFrames(*child);
}

void pinUnsourcedTime(ProjectItem& item)
{
    auto* time = item.comp<VTime>();
    if (time && time->inherit && TimeInheritance::carriesTime(item) && !TimeInheritance::source(item)) {
        time->inherit = false;
        time->local = time->local.value_or(time->effective);
    }
    for (const auto& child : item.children())
        if (child) pinUnsourcedTime(*child);
}

LayerFrame detachedFrame(const LayerFrame& frame, const ProjectItem* segment)
{
    LayerFrame result = frame;
    if (!segment) return result;
    const auto& timeline = *segment->comp<VSegment>();
    result.time = timeline.segmentTime;
    if (const Marker* exit = timeline.markers.find(MarkerKind::Exit)) {
        result.exit = exit->position;
        return result;
    }
    int64_t end = 0;
    PartLayer::visitPartTracks(*segment, [&end](const ProjectItem& track) {
        for (const Clip& clip : track.comp<VTrack>()->clips.items) end = std::max(end, clip.start + clip.duration);
    });
    result.exit = end;
    return result;
}

void carryState(const ProjectItem& source, ProjectItem& copy)
{
    const ProjectItem* segment = PartLayer::owningSegment(source);
    if (const auto* time = source.comp<VTime>())
        copy.comp<VTime>()->effective = (segment ? segment->comp<VTime>() : time)->effective;
    if (const auto* timeline = source.comp<VSegment>()) copy.comp<VSegment>()->segmentTime = timeline->segmentTime;
    const bool outsidePart = PartLayer::owningSegment(copy) == nullptr;
    if (const auto* track = source.comp<VTrack>(); track && track->frame && outsidePart)
        copy.comp<VTrack>()->frame = detachedFrame(*track->frame, segment);
    if (const auto* selection = source.comp<VSelection>(); selection && selection->frame && outsidePart)
        copy.comp<VSelection>()->frame = detachedFrame(*selection->frame, segment);
    for (size_t index = 0; index < std::min(source.children().size(), copy.children().size()); ++index)
        carryState(*source.children()[index], *copy.children()[index]);
}

}

void adopt(ProjectItem& root)
{
    adoptFrames(root);
    pinUnsourcedTime(root);
    TimeInheritance::refresh(root);
}

void adoptProject(ProjectData& project)
{
    for (auto* binding : project.allFileBindings())
        if (binding && binding->rootItem) adopt(*binding->rootItem);
}

void carryOver(const ProjectItem& source, ProjectItem& copy)
{
    adoptFrames(copy);
    carryState(source, copy);
}

}
