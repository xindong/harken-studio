#include "LayerState.h"

#include "Components/VSegment.h"
#include "Components/VSelection.h"
#include "Components/VTrack.h"
#include "PartLayer.h"
#include "Timeline/TimelineEditing.h"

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

LayerFrame detachedFrame(const LayerFrame& frame, const ProjectItem* segment)
{
    LayerFrame result = frame;
    if (!segment) return result;
    const TimelineState timeline = TimelineEditing::captureTimeline(const_cast<ProjectItem&>(*segment));
    result.time = timeline.clock();
    result.exitNanoseconds = timeline.exitPoint();
    return result;
}

void carryState(const ProjectItem& source, ProjectItem& copy)
{
    const ProjectItem* segment = PartLayer::owningSegment(source);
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
