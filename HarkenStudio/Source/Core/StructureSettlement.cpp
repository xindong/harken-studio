#include "StructureSettlement.h"

#include "Components/VSegment.h"
#include "Components/VSelection.h"
#include "Components/VTime.h"
#include "Components/VTrack.h"
#include "PartLayer.h"
#include "ProjectManager.h"
#include "Timeline/TimeInheritance.h"
#include "Timeline/TimelineCoordinates.h"
#include "Timeline/TimelineEditing.h"
#include "UndoCommands.h"

#include <QHash>
#include <QMap>
#include <QSet>

#include <algorithm>
#include <utility>

namespace harken::studio {
namespace {

bool needsTrack(const ProjectItem& item)
{
    const auto* selection = item.comp<VSelection>();
    return item.type == ProjectItem::Type::Sound || item.type == ProjectItem::Type::Segment
        || (selection && selection->isQueue());
}

void planContainer(const ProjectItem& container, std::vector<const ProjectItem*>* wrapped)
{
    for (const auto& child : container.children()) {
        if (needsTrack(*child)) wrapped->push_back(child.get());
        else if (child->type == ProjectItem::Type::Container) planContainer(*child, wrapped);
    }
}

template <typename Visitor>
void visitTree(ProjectItem& item, const Visitor& visit)
{
    visit(item);
    for (const auto& child : item.children())
        if (child) visitTree(*child, visit);
}

void applySelection(const QUuid& guid, const SelectionData& selections, const TransitionTableDef& transitions)
{
    auto& manager = ProjectManager::instance();
    ProjectItem* item = manager.findItemByGuid(guid);
    auto* selection = item ? item->comp<VSelection>() : nullptr;
    if (!selection) return;
    selection->selections = selections;
    selection->transitions = transitions;
    item->touch();
    manager.notifyItemPropertyChanged(item, QStringLiteral("selections"));
    manager.notifyItemPropertyChanged(item, QStringLiteral("transitions"));
}

struct TrackState
{
    ClipLedger clips;
    TimelineBounds bounds;
    std::optional<LayerFrame> frame;
};

void applyTrack(const QUuid& guid, const TrackState& state)
{
    auto& manager = ProjectManager::instance();
    ProjectItem* item = manager.findItemByGuid(guid);
    auto* track = item ? item->comp<VTrack>() : nullptr;
    if (!track) return;
    track->clips = state.clips;
    static_cast<TimelineBounds&>(*track) = state.bounds;
    track->frame = state.frame;
    item->touch();
    manager.notifyItemPropertyChanged(item, QStringLiteral("clips"));
    manager.notifyItemPropertyChanged(item, QStringLiteral("markers"));
}

void applyContainerFrame(const QUuid& guid, const std::optional<LayerFrame>& frame)
{
    auto& manager = ProjectManager::instance();
    ProjectItem* item = manager.findItemByGuid(guid);
    auto* selection = item ? item->comp<VSelection>() : nullptr;
    if (!selection) return;
    selection->frame = frame;
    manager.notifyItemPropertyChanged(item, QStringLiteral("playType"));
}

class Steps
{
public:
    void run(const QSet<QUuid>& writes, std::function<void()> undo, std::function<void()> redo)
    {
        writes_ |= writes;
        redo();
        steps_.push_back({std::move(undo), std::move(redo)});
    }

    void push(const QString& text)
    {
        if (steps_.empty()) return;
        UndoRedoManager::instance().push(new RuntimeActionCommand(text,
            [steps = steps_] { for (auto it = steps.rbegin(); it != steps.rend(); ++it) it->first(); },
            [steps = steps_] { for (const auto& step : steps) step.second(); }, 0, nullptr, {}, writes_));
    }

private:
    QSet<QUuid> writes_;
    std::vector<std::pair<std::function<void()>, std::function<void()>>> steps_;
};

QSet<QUuid> writesOf(const ProjectItem& owner, const TimelineState& state)
{
    QSet<QUuid> writes{owner.guid()};
    for (auto it = state.clips.cbegin(); it != state.clips.cend(); ++it) writes.insert(it.key());
    return writes;
}

MarkerLedger entryAndExit(int64_t exit)
{
    return {{{QUuid::createUuid(), MarkerKind::Entry, {}, 0},
             {QUuid::createUuid(), MarkerKind::Exit, {}, std::max<int64_t>(0, exit)}}};
}

int64_t exitPointOf(ProjectItem& segment, const std::vector<ProjectItem*>& leaving)
{
    TimelineState state = TimelineEditing::captureTimeline(segment);
    if (const Marker* exit = state.bounds.markers.find(MarkerKind::Exit)) return exit->position;
    for (ProjectItem* track : leaving) {
        const auto& timeline = *track->comp<VTrack>();
        if (timeline.frame && timeline.frame->segment == segment.guid())
            state.clips.insert(track->guid(), timeline.clips);
    }
    const auto content = state.content();
    return content ? content->end : 0;
}

}

PartArrival PartArrival::plan(const ProjectItem& item, const ProjectItem* destination)
{
    PartArrival arrival;
    const bool wasPart = PartLayer::isPart(item);
    const bool becomesPart = PartLayer::owningSegmentUnder(destination) != nullptr;
    arrival.leavesPart = wasPart && !becomesPart;
    if (!becomesPart) return arrival;
    if (needsTrack(item)) {
        arrival.entersPart = true;
        arrival.wrapped.push_back(&item);
        return arrival;
    }
    arrival.entersPart = !wasPart;
    if (arrival.entersPart && item.type == ProjectItem::Type::Container)
        planContainer(item, &arrival.wrapped);
    return arrival;
}

void StructureSettlement::arrived(const ProjectItem* item)
{
    if (item && !arrived_.contains(item->guid())) arrived_.append(item->guid());
}

void StructureSettlement::contentChanged(const ProjectItem* parent)
{
    if (parent && !changed_.contains(parent->guid())) changed_.append(parent->guid());
}

void StructureSettlement::clipDrafted(const ProjectItem& track, const Clip& clip)
{
    drafted_.push_back({track.guid(), clip.clipGuid, clip.duration});
}

void StructureSettlement::clear()
{
    arrived_.clear();
    changed_.clear();
    drafted_.clear();
}

void StructureSettlement::release()
{
    if (--held_ == 0) UndoRedoManager::instance().settle();
}

void StructureSettlement::replayed()
{
    auto& manager = ProjectManager::instance();
    for (const QUuid& guid : std::exchange(arrived_, {}))
        if (ProjectItem* item = manager.findItemByGuid(guid))
            TimeInheritance::refresh(*item, [&manager](ProjectItem& changed) {
                manager.notifyItemPropertyChanged(&changed, QStringLiteral("time"));
            });
    changed_.clear();
    drafted_.clear();
}

void StructureSettlement::settle()
{
    if (held_ > 0) return;
    const auto resolve = [](const QList<QUuid>& guids) {
        std::vector<ProjectItem*> items;
        for (const QUuid& guid : guids)
            if (ProjectItem* item = ProjectManager::instance().findItemByGuid(guid)) items.push_back(item);
        return items;
    };
    while (!arrived_.isEmpty() || !changed_.isEmpty()) {
        const QList<QUuid> arrivals = std::exchange(arrived_, {});
        const QList<QUuid> changes = std::exchange(changed_, {});
        const auto roots = resolve(arrivals);
        if (wrapParts(roots)) {
            for (const QUuid& guid : arrivals)
                if (!arrived_.contains(guid)) arrived_.append(guid);
            for (const QUuid& guid : changes)
                if (!changed_.contains(guid)) changed_.append(guid);
            continue;
        }
        convert(roots, resolve(changes));
    }
    const QStringList wrapped = std::exchange(wrapped_, {});
    const QStringList detached = std::exchange(detached_, {});
    if (!wrapped.isEmpty() || !detached.isEmpty())
        emit ProjectManager::instance().layersSettled(wrapped, detached);
}

bool StructureSettlement::wrapParts(const std::vector<ProjectItem*>& roots)
{
    QList<ProjectItem*> parts;
    const auto collect = [&parts](ProjectItem& item, const auto& self) -> void {
        if (needsTrack(item) && PartLayer::owningSegmentUnder(item.parent())) {
            if (!parts.contains(&item)) parts.append(&item);
            return;
        }
        for (const auto& child : item.children())
            if (child) self(*child, self);
    };
    for (ProjectItem* root : roots) collect(*root, collect);
    bool wrapped = false;
    for (ProjectItem* part : parts) {
        if (!wrap(*part)) continue;
        wrapped_.append(part->name());
        wrapped = true;
    }
    return wrapped;
}

bool StructureSettlement::wrap(ProjectItem& item)
{
    auto& manager = ProjectManager::instance();
    auto& undo = UndoRedoManager::instance();
    ProjectItem* parent = item.parent();
    const auto position = std::find_if(parent->children().begin(), parent->children().end(),
        [&item](const auto& child) { return child.get() == &item; }) - parent->children().begin();
    const QUuid replaced = item.guid();
    const auto* selection = parent->comp<VSelection>();
    const auto selections = selection ? std::optional(selection->selections) : std::nullopt;
    const auto transitions = selection ? std::optional(selection->transitions) : std::nullopt;

    ProjectItem* track = manager.createParentContainer({&item}, ProjectItem::Type::Track, item.name());
    if (!track) return false;
    manager.renameItem(track, item.name());

    const auto appended = parent->children();
    auto ordered = appended;
    std::rotate(ordered.begin() + position, ordered.end() - 1, ordered.end());
    if (ordered != appended) {
        manager.reorderItemChildrenInternal(parent, ordered);
        undo.push(new SequenceReorderCommand(parent, appended, ordered));
    }
    if (!selections) return true;

    SelectionData remapped = *selections;
    TransitionTableDef rules = *transitions;
    const SelectionData before = selection->selections;
    const TransitionTableDef rulesBefore = selection->transitions;
    const auto current = before.tables();
    const auto tables = remapped.tables();
    for (qsizetype index = 0; index < tables.size(); ++index) {
        SelectionTable& table = *tables[index];
        table.occurrenceOrdinalHighWater = std::max(table.occurrenceOrdinalHighWater,
                                                    current[index]->occurrenceOrdinalHighWater);
        for (auto& entry : table.entries)
            if (entry.childGuid == replaced) entry.childGuid = track->guid();
        for (auto& row : table.matchRows)
            if (row.target == replaced) row.target = track->guid();
    }
    for (auto& rule : rules.rules)
        for (auto* endpoint : {&rule.source, &rule.target})
            endpoint->remap({{replaced, track->guid()}});
    applySelection(parent->guid(), remapped, rules);
    undo.push(new RuntimeActionCommand(QObject::tr("Keep references"),
        [guid = parent->guid(), before, rulesBefore] { applySelection(guid, before, rulesBefore); },
        [guid = parent->guid(), remapped, rules] { applySelection(guid, remapped, rules); },
        0, nullptr, {}, {parent->guid()}));
    return true;
}

void StructureSettlement::convert(const std::vector<ProjectItem*>& roots,
                                  const std::vector<ProjectItem*>& parents)
{
    auto& manager = ProjectManager::instance();
    Steps steps;

    for (ProjectItem* root : roots) {
        visitTree(*root, [&](ProjectItem& item) {
            const auto* time = item.comp<VTime>();
            if (!time || !time->inherit || !TimeInheritance::carriesTime(item) || TimeInheritance::source(item))
                return;
            const auto* selection = item.comp<VSelection>();
            const ProjectItem* left = selection && selection->isPart() && !selection->frame->time
                ? manager.findItemByGuid(selection->frame->segment) : nullptr;
            steps.run({item.guid()}, [guid = item.guid(), local = time->local] { TimelineEditing::applyTime(guid, true, local); },
                      [guid = item.guid(), local = left ? left->comp<VTime>()->effective : time->effective] {
                          TimelineEditing::applyTime(guid, false, local);
                      });
        });
        TimeInheritance::refresh(*root, [&manager](ProjectItem& item) {
            manager.notifyItemPropertyChanged(&item, QStringLiteral("time"));
        });
    }

    std::vector<ProjectItem*> moved;
    std::vector<ProjectItem*> created;
    QSet<QUuid> visited;
    QSet<QUuid> populated;
    for (ProjectItem* root : roots)
        visitTree(*root, [&](ProjectItem& item) {
            if (visited.contains(item.guid())) return;
            visited.insert(item.guid());
            const ProjectItem* segment = PartLayer::owningSegment(item);
            const LayerFrame actual{segment ? segment->guid() : QUuid{}, {}, {}};
            if (auto* selection = item.comp<VSelection>()) {
                if (!selection->frame) selection->frame = actual;
                else if (selection->frame->segment != actual.segment)
                    steps.run({}, [guid = item.guid(), frame = selection->frame] { applyContainerFrame(guid, frame); },
                              [guid = item.guid(), actual] { applyContainerFrame(guid, actual); });
            }
            auto* track = item.comp<VTrack>();
            if (!track) return;
            if (!track->frame) {
                track->frame = actual;
                created.push_back(&item);
            } else if (track->frame->segment != actual.segment) moved.push_back(&item);
        });
    for (ProjectItem* track : moved)
        if (ProjectItem* segment = PartLayer::owningSegment(*track))
            PartLayer::visitPartTracks(*segment, [&](ProjectItem& part) {
                if (part.comp<VTrack>()->frame->segment == segment->guid()
                    && std::find(created.begin(), created.end(), &part) == created.end())
                    populated.insert(segment->guid());
            });

    QHash<QUuid, int64_t> exits;
    for (const ProjectItem* item : moved) {
        const LayerFrame& frame = *item->comp<VTrack>()->frame;
        ProjectItem* segment = frame.time ? nullptr : manager.findItemByGuid(frame.segment);
        if (segment && !exits.contains(segment->guid())) exits.insert(segment->guid(), exitPointOf(*segment, moved));
    }

    for (ProjectItem* item : moved) {
        const auto& track = *item->comp<VTrack>();
        const TrackState before{track.clips, track, track.frame};
        ProjectItem* from = track.frame->time ? nullptr : manager.findItemByGuid(track.frame->segment);
        ProjectItem* to = PartLayer::owningSegment(*item);
        const SegmentTimeSpec fromTime = track.frame->segment.isNull() ? SegmentTimeSpec{}
            : from ? from->comp<VSegment>()->segmentTime : track.frame->time.value_or(SegmentTimeSpec{});
        const SegmentTimeSpec toTime = to ? to->comp<VSegment>()->segmentTime : SegmentTimeSpec{};
        TrackState after{TimelineEditing::convertClipLedger(track.clips, fromTime, toTime).value_or(track.clips),
                         {}, LayerFrame{to ? to->guid() : QUuid{}, {}, {}}};
        if (!to) {
            const int64_t exit = from ? exits.value(from->guid()) : track.frame->exit.value_or(0);
            after.bounds.markers = entryAndExit(TimelineCoordinates::convert(exit, fromTime, toTime).value);
            detached_.append(item->name());
        } else if (before.frame->segment.isNull() && !populated.contains(to->guid())) {
            TimelineState segmentBefore = TimelineEditing::captureTimeline(*to);
            TimelineState segmentAfter = segmentBefore;
            auto& markers = segmentAfter.bounds.markers.items;
            std::erase_if(markers, [](const Marker& marker) { return marker.kind != MarkerKind::Custom; });
            for (Marker marker : before.bounds.markers.items) {
                marker.position = TimelineCoordinates::convert(marker.position, fromTime, toTime).value;
                markers.push_back(marker);
            }
            segmentAfter.bounds.exitFollowsContent = before.bounds.exitFollowsContent;
            steps.run(writesOf(*to, segmentBefore), [guid = to->guid(), segmentBefore] { TimelineEditing::applyTimeline(guid, segmentBefore); },
                      [guid = to->guid(), segmentAfter] { TimelineEditing::applyTimeline(guid, segmentAfter); });
        }
        if (to) populated.insert(to->guid());
        steps.run({item->guid()}, [guid = item->guid(), before] { applyTrack(guid, before); },
                  [guid = item->guid(), after] { applyTrack(guid, after); });
    }

    for (const DraftedClip& draft : std::exchange(drafted_, {})) {
        const ProjectItem* item = manager.findItemByGuid(draft.track);
        if (!item) continue;
        const auto& track = *item->comp<VTrack>();
        const TrackState before{track.clips, track, track.frame};
        TrackState fitted = before;
        const auto clip = std::find_if(fitted.clips.items.begin(), fitted.clips.items.end(), [&draft](const Clip& entry) {
            return entry.clipGuid == draft.clip && entry.duration == draft.duration;
        });
        if (clip == fitted.clips.items.end()) continue;
        clip->duration = TimelineEditing::initialClipLength(*item, *manager.findItemByGuid(clip->targetGuid), clip->start);
        if (clip->duration == draft.duration) continue;
        steps.run({item->guid()}, [guid = item->guid(), before] { applyTrack(guid, before); },
                  [guid = item->guid(), fitted] { applyTrack(guid, fitted); });
    }

    QSet<ProjectItem*> owners;
    for (const auto* items : {&roots, &parents})
        for (ProjectItem* item : *items) {
            ProjectItem* owner = TimelineEditing::timelineOwner(item);
            if (owner && TimelineEditing::boundsOf(owner)) owners.insert(owner);
        }
    for (ProjectItem* owner : owners) {
        const TimelineState before = TimelineEditing::captureTimeline(*owner);
        TimelineState after = before;
        if (!after.settle() || after == before) continue;
        steps.run(writesOf(*owner, before), [guid = owner->guid(), before] { TimelineEditing::applyTimeline(guid, before); },
                  [guid = owner->guid(), after] { TimelineEditing::applyTimeline(guid, after); });
    }
    steps.push(QObject::tr("Settle structure"));
}

}
