#include "TimelineEditing.h"

#include "TimeInheritance.h"
#include "TimelineCoordinates.h"
#include "../AuthoringPolicy.h"
#include "../Components/VSegment.h"
#include "../Components/VSelection.h"
#include "../Components/VTime.h"
#include "../Components/VAudio.h"
#include "../Components/VMixNode.h"
#include "../Components/VTrack.h"
#include "../PlatformContextService.h"
#include "../ProjectManager.h"
#include "../SoundSourceEditing.h"
#include "../LanguageContextService.h"
#include "../PartLayer.h"
#include "../PhysicalFolderOperations.h"
#include "../UndoCommands.h"

#include <QHash>
#include <QSet>
#include <QSignalBlocker>

#include <algorithm>
#include <limits>

namespace harken::studio {

uint32_t itemShortID(const ProjectItem* item);

namespace TimelineEditing {
namespace {

ActionResult failure(const QString& code, const QString& message)
{
    return {false, {}, code, message};
}

QJsonObject propertyResult(const ProjectItem* item,
                           const QString& property,
                           const QJsonValue& value)
{
    return {
        {QStringLiteral("name"), item->name},
        {QStringLiteral("object_id"), static_cast<qint64>(itemShortID(item))},
        {QStringLiteral("authoring_handle"), static_cast<qint64>(item->objectID)},
        {QStringLiteral("property"), property},
        {QStringLiteral("value"), value}
    };
}

std::vector<ProjectItem*> projectRoots(ProjectData* project)
{
    std::vector<ProjectItem*> roots;
    if (!project) return roots;
    for (ProjectFileBinding* binding : project->allFileBindings())
        if (binding && binding->rootItem)
            roots.push_back(binding->rootItem.get());
    return roots;
}

TimelineValidation validateEntityIdentities(ProjectData* project,
                                            const ProjectItem* replacedOwner,
                                            const ClipLedger* replacementClips,
                                            const MarkerLedger* replacementMarkers)
{
    QSet<QUuid> identities;
    std::vector<ProjectItem*> stack = projectRoots(project);
    while (!stack.empty()) {
        ProjectItem* item = stack.back();
        stack.pop_back();
        if (!item) continue;
        auto insert = [&identities](const QUuid& guid) -> TimelineValidation {
            if (guid.isNull())
                return TimelineValidation::failure(
                    TimelineError::EmptyGuid,
                    QStringLiteral("Timeline entity GUID must not be empty"));
            if (identities.contains(guid))
                return TimelineValidation::failure(
                    TimelineError::DuplicateGuid,
                    QStringLiteral("Timeline entity GUIDs must be project-wide unique"));
            identities.insert(guid);
            return TimelineValidation::success();
        };
        if (const TimelineValidation validity = insert(item->guid); !validity)
            return validity;
        if (const auto* mix = item->comp<VMixNode>()) {
            for (const auto& binding : mix->bindings.entries())
                if (const auto validity = insert(binding.guid); !validity) return validity;
            QSet<QUuid> effectGuids;
            auto validity = TimelineValidation::success();
            const auto claimEffects = [&](const EffectChainLedger& effects, FieldGroupScope) {
                QSet<QUuid> chainGuids;
                for (const auto& effect : effects.entries()) {
                    if (!validity) return;
                    if (chainGuids.contains(effect.guid)) {
                        validity = TimelineValidation::failure(TimelineError::DuplicateGuid,
                            QStringLiteral("Effect slot GUIDs must be unique within a chain"));
                        return;
                    }
                    chainGuids.insert(effect.guid);
                    if (effectGuids.contains(effect.guid)) continue;
                    validity = insert(effect.guid);
                    effectGuids.insert(effect.guid);
                }
            };
            claimEffects(mix->effects, {});
            for (const auto& [platform, effects] : mix->effectPlatforms)
                claimEffects(effects, {});
            VisitAuthoredEffectChains(item->fieldGroups, claimEffects);
            if (!validity) return validity;
        }
        if (const auto* timeline = item->comp<VTrack>()) {
            const ClipLedger& ledger = item == replacedOwner && replacementClips
                ? *replacementClips : timeline->clips;
            for (const Clip& clip : ledger.items)
                if (const TimelineValidation validity = insert(clip.clipGuid); !validity)
                    return validity;
        }
        if (const auto* timeline = boundsOf(item)) {
            const MarkerLedger& ledger = item == replacedOwner && replacementMarkers
                ? *replacementMarkers : timeline->markers;
            for (const Marker& marker : ledger.items)
                if (const TimelineValidation validity = insert(marker.markerGuid); !validity)
                    return validity;
        }
        for (auto& child : item->children) stack.push_back(child.get());
    }
    return TimelineValidation::success();
}

int clipMergeId(const QUuid& clipGuid)
{
    const uint value = qHash(clipGuid) & 0x3fffffffU;
    return static_cast<int>(value == 0 ? 1 : value);
}

struct FixedLength
{
    int64_t body = 0;
    int64_t tail = 0;

    bool operator==(const FixedLength&) const = default;
};

std::optional<FixedLength> fixedLength(const ProjectItem& item);

std::optional<int64_t> repeated(int64_t length, uint32_t times)
{
    if (times == 0 || length > std::numeric_limits<int64_t>::max() / times) return std::nullopt;
    return length * times;
}

std::optional<FixedLength> fixedContainerLength(const ProjectItem& container)
{
    const auto& selection = *container.comp<VSelection>();
    if (selection.mode == SelectionMode::Match || selection.isBlendByRegion()) return std::nullopt;
    std::vector<FixedLength> rows;
    for (const auto& row : selection.activeRows(
             currentWorldPlatformScope(PlatformContextService::instance().context()))) {
        const auto child = std::find_if(container.children.begin(), container.children.end(),
            [&row](const auto& candidate) { return candidate->guid == row.childGuid; });
        const auto length = child != container.children.end() ? fixedLength(**child) : std::nullopt;
        if (!length) return std::nullopt;
        const auto body = repeated(length->body, selection.isQueue() ? row.repeat : 1);
        if (!body) return std::nullopt;
        rows.push_back({*body, length->tail});
    }
    if (rows.empty()) return std::nullopt;
    if (selection.mode == SelectionMode::Blend) {
        int64_t longest = 0;
        for (const auto& row : rows) longest = std::max(longest, row.body + row.tail);
        return FixedLength{longest, 0};
    }
    const bool sameLength = std::equal(rows.begin() + 1, rows.end(), rows.begin());
    if (!selection.isQueue()) return sameLength ? std::optional(rows.front()) : std::nullopt;
    const uint32_t loops = container.comp<VAudio>()->loopCount;
    const bool sameTail = std::all_of(rows.begin(), rows.end(),
        [&rows](const FixedLength& row) { return row.tail == rows.front().tail; });
    if (selection.behavior.resumeFromLast
        || (selection.mode == SelectionMode::Random && !sameTail)) return std::nullopt;
    int64_t round = 0;
    for (const auto& row : rows) {
        if (row.body > std::numeric_limits<int64_t>::max() - round) return std::nullopt;
        round += row.body;
    }
    const auto body = repeated(round, loops);
    return body ? std::optional(FixedLength{*body, rows.back().tail}) : std::nullopt;
}

std::optional<FixedLength> fixedLength(const ProjectItem& item)
{
    if (item.type == ProjectItem::Type::Container) return fixedContainerLength(item);
    if (item.type == ProjectItem::Type::Sound) {
        const uint32_t loops = item.comp<VAudio>()->loopCount;
        const auto seconds = SoundSourceEditing::activeTrimmedDuration(item,
            PlatformContextService::instance().context().primary,
            SoundSourceEditing::previewLanguage(item, LanguageContextService::instance().language()));
        const auto body = seconds && *seconds > 0.0
            ? repeated(TimelineCoordinates::fromSeconds(*seconds, {}).value, loops) : std::nullopt;
        return body ? std::optional(FixedLength{*body, 0}) : std::nullopt;
    }
    const TimelineState timeline = captureTimeline(const_cast<ProjectItem&>(item));
    const auto content = timeline.content();
    const Marker* exit = timeline.bounds.markers.find(MarkerKind::Exit);
    const int64_t contentEnd = content ? content->end : 0;
    const int64_t exitPoint = exit ? exit->position : contentEnd;
    const auto* segment = item.comp<VSegment>();
    const SegmentTimeSpec time = segment ? segment->segmentTime : SegmentTimeSpec{};
    const int64_t body = TimelineCoordinates::toNanoseconds(exitPoint, time).value;
    const int64_t end = TimelineCoordinates::toNanoseconds(std::max(contentEnd, exitPoint), time).value;
    return end > 0 ? std::optional(FixedLength{body, end - body}) : std::nullopt;
}

bool offset(int64_t& coordinate, int64_t origin)
{
    if (origin > 0 ? coordinate < std::numeric_limits<int64_t>::min() + origin
                   : coordinate > std::numeric_limits<int64_t>::max() + origin)
        return false;
    coordinate -= origin;
    return true;
}

ActionResult commitTimeline(ProjectItem& owner, const TimelineState& before,
                            const TimelineState& after, const QObject* originator,
                            const QString& undoText)
{
    ActionResult result;
    result.success = true;
    if (before == after) return result;
    const QUuid guid = owner.guid;
    applyTimeline(guid, after, originator);
    result.undoFn = [guid, before] { applyTimeline(guid, before); };
    result.redoFn = [guid, after] { applyTimeline(guid, after); };
    result.undoText = undoText;
    result.authoringWriteSet = QSet<QUuid>{guid};
    for (auto it = after.clips.cbegin(); it != after.clips.cend(); ++it)
        if (before.clips.value(it.key()) != it.value()) result.authoringWriteSet->insert(it.key());
    return result;
}

bool segmentReaches(ProjectManager* projectManager,
                  const ProjectItem* segment,
                  const ProjectItem* target,
                  const ProjectItem* replacedTrack,
                  const ClipLedger& replacement)
{
    if (!segment || !target || segment->type != ProjectItem::Type::Segment)
        return false;
    QSet<QUuid> visited;
    std::vector<const ProjectItem*> stack{segment};
    while (!stack.empty()) {
        const ProjectItem* current = stack.back();
        stack.pop_back();
        if (current == target)
            return true;
        if (!current || visited.contains(current->guid))
            continue;
        visited.insert(current->guid);
        PartLayer::visitPartTracks(*current, [&](const ProjectItem& track) {
            const auto* timeline = track.comp<VTrack>();
            if (!timeline)
                return;
            const ClipLedger& clips = &track == replacedTrack
                ? replacement : timeline->clips;
            for (const Clip& clip : clips.items) {
                const ProjectItem* referenced = projectManager->findItemByGuid(clip.targetGuid);
                if (referenced && referenced->type == ProjectItem::Type::Segment)
                    stack.push_back(referenced);
            }
        });
    }
    return false;
}

}

ProjectItem* timelineOwner(ProjectItem* item)
{
    if (!item || item->type == ProjectItem::Type::Segment) return item;
    if (ProjectItem* segment = PartLayer::owningSegment(*item)) return segment;
    return item->type == ProjectItem::Type::Track ? item : nullptr;
}

const TimelineBounds* boundsOf(const ProjectItem* owner)
{
    if (!owner) return nullptr;
    if (const auto* segment = owner->comp<VSegment>()) return segment;
    return PartLayer::isPart(*owner) ? nullptr : owner->comp<VTrack>();
}

TimelineBounds* boundsOf(ProjectItem* owner)
{
    return const_cast<TimelineBounds*>(boundsOf(static_cast<const ProjectItem*>(owner)));
}

TimelineState captureTimeline(ProjectItem& owner)
{
    TimelineState state;
    if (const auto* track = owner.comp<VTrack>()) state.clips.insert(owner.guid, track->clips);
    else PartLayer::visitPartTracks(owner, [&state](const ProjectItem& track) {
        state.clips.insert(track.guid, track.comp<VTrack>()->clips);
    });
    state.bounds = *boundsOf(&owner);
    return state;
}

void applyTimeline(const QUuid& ownerGuid, const TimelineState& state, const QObject* originator)
{
    auto& manager = ProjectManager::instance();
    ProjectItem* owner = manager.findItemByGuid(ownerGuid);
    auto* bounds = boundsOf(owner);
    if (!bounds) return;
    std::vector<ProjectItem*> changed;
    for (auto it = state.clips.cbegin(); it != state.clips.cend(); ++it) {
        ProjectItem* track = manager.findItemByGuid(it.key());
        auto* timeline = track ? track->comp<VTrack>() : nullptr;
        if (!timeline || !timeline->clips.restore(it.value())) continue;
        track->markDirty();
        changed.push_back(track);
    }
    const bool boundsChanged = *bounds != state.bounds;
    if (boundsChanged) {
        *bounds = state.bounds;
        owner->markDirty();
    }
    for (ProjectItem* track : changed)
        emit manager.itemPropertyChanged(track, QStringLiteral("clips"), originator);
    if (boundsChanged)
        emit manager.itemPropertyChanged(owner, QStringLiteral("markers"), originator);
}

TimelineBounds initialBounds(const SegmentTimeSpec& time)
{
    TimelineBounds bounds;
    bounds.markers.items = {
        {QUuid::createUuid(), MarkerKind::Entry, {}, 0},
        {QUuid::createUuid(), MarkerKind::Exit, {},
         TimelineCoordinates::fromSeconds(VSegment::kDefaultDurationSeconds, time).value}};
    bounds.exitFollowsContent = true;
    return bounds;
}

int64_t initialClipLength(const ProjectItem& track, const ProjectItem& child, int64_t start)
{
    const SegmentTimeSpec time = timeSpecForTrackParent(track.parent);
    if (const auto length = fixedLength(child))
        return std::max<int64_t>(1, TimelineCoordinates::fromNanoseconds(length->body + length->tail, time).value);
    const ProjectItem* segment = PartLayer::owningSegment(track);
    const auto* bounds = boundsOf(segment ? segment : &track);
    const Marker* exit = bounds ? bounds->markers.find(MarkerKind::Exit) : nullptr;
    return exit && exit->position > start ? exit->position - start : TimelineCoordinates::fromSeconds(1.0, time).value;
}

SegmentTimeSpec timeSpecForTrackParent(const ProjectItem* parent)
{
    if (const ProjectItem* segment = PartLayer::owningSegmentUnder(parent))
        if (const auto* timeline = segment->comp<VSegment>())
            return timeline->segmentTime;
    return {};
}

std::optional<ClipLedger> convertClipLedger(const ClipLedger& source,
                                            const SegmentTimeSpec& sourceTime,
                                            const SegmentTimeSpec& destinationTime,
                                            QString* error)
{
    const TimelineValidation sourceValidity = source.validateStructure();
    if (!sourceValidity) {
        if (error) *error = sourceValidity.message;
        return std::nullopt;
    }
    if (sourceTime == destinationTime) return source;
    ClipLedger converted = source;
    for (Clip& clip : converted.items) {
        if (clip.start > std::numeric_limits<int64_t>::max() - clip.duration) {
            if (error) *error = QStringLiteral("Clip end overflows the timeline coordinate");
            return std::nullopt;
        }
        const CoordinateResult start = TimelineCoordinates::convert(
            clip.start, sourceTime, destinationTime);
        const CoordinateResult end = TimelineCoordinates::convert(
            clip.start + clip.duration, sourceTime, destinationTime);
        if (!start || !end) {
            if (error) *error = !start ? start.validation.message : end.validation.message;
            return std::nullopt;
        }
        clip.start = start.value;
        clip.duration = std::max<int64_t>(1, end.value - start.value);
    }
    const TimelineValidation validity = converted.validateStructure();
    if (!validity) {
        if (error) *error = validity.message;
        return std::nullopt;
    }
    return converted;
}

TimelineValidation validateClipPlacement(ProjectManager* projectManager,
                                         ProjectItem* track,
                                         const ClipLedger& clips)
{
    if (!projectManager || !track || track->type != ProjectItem::Type::Track)
        return TimelineValidation::failure(
            TimelineError::MissingTimeline,
            QStringLiteral("Clip placement requires a Track timeline"));
    const TimelineValidation targets = clips.validateTargets(
        *track, [projectManager](const QUuid& guid) {
            return projectManager->findItemByGuid(guid);
        });
    if (!targets)
        return targets;
    const ProjectItem* hostSegment = PartLayer::owningSegment(*track);
    if (!hostSegment)
        return TimelineValidation::success();
    for (const Clip& clip : clips.items) {
        ProjectItem* target = projectManager->findItemByGuid(clip.targetGuid);
        if (!target || target->type != ProjectItem::Type::Segment)
            continue;
        if (segmentReaches(projectManager, target, hostSegment, track, clips))
            return TimelineValidation::failure(
                TimelineError::Cycle,
                QStringLiteral("Clip placement would create a Segment reference cycle"));
    }
    return TimelineValidation::success();
}

ActionResult replaceClips(ProjectManager* projectManager,
                          ProjectItem* track,
                          const ClipLedger& clips,
                          const QObject* originator,
                          const QString& undoText)
{
    auto* timeline = track ? track->comp<VTrack>() : nullptr;
    if (!projectManager || !timeline)
        return failure(QStringLiteral("INVALID_TIMELINE_OWNER"),
                       QStringLiteral("clips requires a Track timeline"));
    ProjectData* project = projectManager->currentProject();
    if (!project)
        return failure(QStringLiteral("NO_PROJECT_OPEN"),
                       QStringLiteral("No project is currently open"));
    const auto resolve = [projectManager](const QUuid& guid) {
        return projectManager->findItemByGuid(guid);
    };
    const auto authoring = AuthoringPolicy::validateTimeline(*track, resolve);
    if (!authoring)
        return failure(QStringLiteral("AUTHORING_RESTRICTED"), authoring.message);
    for (const Clip& clip : clips.items) {
        if (const ProjectItem* target = resolve(clip.targetGuid)) {
            const auto targetAuthoring = AuthoringPolicy::validateNewSubtree(
                *target, nullptr, resolve);
            if (!targetAuthoring)
                return failure(QStringLiteral("AUTHORING_RESTRICTED"), targetAuthoring.message);
        }
    }
    if (clips.occurrenceOrdinalHighWater
        < timeline->clips.occurrenceOrdinalHighWater)
        return failure(QStringLiteral("INVALID_ARGS"),
                       QStringLiteral("Clip occurrence high-water must not decrease"));
    const TimelineValidation placement = validateClipPlacement(
        projectManager, track, clips);
    if (!placement)
        return failure(QStringLiteral("INVALID_ARGS"), placement.message);
    const TimelineValidation identities = validateEntityIdentities(
        project, track, &clips, nullptr);
    if (!identities)
        return failure(QStringLiteral("INVALID_ARGS"), identities.message);

    ProjectItem* owner = timelineOwner(track);
    const TimelineState before = captureTimeline(*owner);
    TimelineState after = before;
    after.clips[track->guid] = clips;
    if (!after.settle())
        return failure(QStringLiteral("INVALID_ARGS"),
                       QStringLiteral("Clip positions exceed the timeline coordinate range"));
    ActionResult result = commitTimeline(*owner, before, after, originator,
        undoText.isEmpty() ? QStringLiteral("Set clips") : undoText);
    result.data = propertyResult(
        track, QStringLiteral("clips"), after.clips.value(track->guid).toJsonObject());
    return result;
}

ActionResult addClip(ProjectManager* projectManager,
                     ProjectItem* track,
                     Clip clip,
                     const QObject* originator)
{
    auto* timeline = track ? track->comp<VTrack>() : nullptr;
    if (!timeline)
        return failure(QStringLiteral("INVALID_TIMELINE_OWNER"),
                       QStringLiteral("Clip creation requires a Track timeline"));
    if (clip.clipGuid.isNull()) clip.clipGuid = QUuid::createUuid();
    ClipLedger clips = timeline->clips;
    if (!clips.mintOccurrenceOrdinal(&clip))
        return failure(QStringLiteral("OCCURRENCE_ORDINAL_OVERFLOW"),
                       QStringLiteral("Track occurrence ordinal space is exhausted"));
    clips.items.push_back(std::move(clip));
    return replaceClips(projectManager, track, clips, originator,
                        QStringLiteral("Add clip"));
}

ActionResult removeClip(ProjectManager* projectManager,
                        ProjectItem* track,
                        const QUuid& clipGuid,
                        const QObject* originator)
{
    auto* timeline = track ? track->comp<VTrack>() : nullptr;
    if (!timeline)
        return failure(QStringLiteral("INVALID_TIMELINE_OWNER"),
                       QStringLiteral("Clip deletion requires a Track timeline"));
    ClipLedger clips = timeline->clips;
    const auto it = std::find_if(clips.items.begin(), clips.items.end(),
                                 [&clipGuid](const Clip& clip) {
                                     return clip.clipGuid == clipGuid;
                                 });
    if (it == clips.items.end())
        return failure(QStringLiteral("CLIP_NOT_FOUND"),
                       QStringLiteral("Clip does not exist"));
    clips.items.erase(it);
    return replaceClips(projectManager, track, clips, originator,
                        QStringLiteral("Delete clip"));
}

ActionResult moveClip(ProjectManager* projectManager,
                      ProjectItem* track,
                      const QUuid& clipGuid,
                      int64_t start,
                      const QObject* originator)
{
    auto* timeline = track ? track->comp<VTrack>() : nullptr;
    if (!timeline)
        return failure(QStringLiteral("INVALID_TIMELINE_OWNER"),
                       QStringLiteral("Clip movement requires a Track timeline"));
    ClipLedger clips = timeline->clips;
    const auto it = std::find_if(clips.items.begin(), clips.items.end(),
                                 [&clipGuid](const Clip& clip) {
                                     return clip.clipGuid == clipGuid;
                                 });
    if (it == clips.items.end())
        return failure(QStringLiteral("CLIP_NOT_FOUND"),
                       QStringLiteral("Clip does not exist"));
    it->start = start;
    ActionResult result = replaceClips(projectManager, track, clips, originator,
                                       QStringLiteral("Move clip"));
    if (result.success) result.mergeId = clipMergeId(clipGuid);
    return result;
}

ActionResult resizeClip(ProjectManager* projectManager,
                        ProjectItem* track,
                        const QUuid& clipGuid,
                        int64_t start,
                        int64_t duration,
                        const QObject* originator)
{
    auto* timeline = track ? track->comp<VTrack>() : nullptr;
    if (!timeline)
        return failure(QStringLiteral("INVALID_TIMELINE_OWNER"),
                       QStringLiteral("Clip resize requires a Track timeline"));
    ClipLedger clips = timeline->clips;
    const auto it = std::find_if(clips.items.begin(), clips.items.end(),
                                 [&clipGuid](const Clip& clip) {
                                     return clip.clipGuid == clipGuid;
                                 });
    if (it == clips.items.end())
        return failure(QStringLiteral("CLIP_NOT_FOUND"),
                       QStringLiteral("Clip does not exist"));
    it->start = start;
    it->duration = duration;
    ActionResult result = replaceClips(projectManager, track, clips, originator,
                                       QStringLiteral("Resize clip"));
    if (result.success) result.mergeId = clipMergeId(clipGuid);
    return result;
}

namespace {

struct ClipMoveTrackState {
    ProjectItem* track = nullptr;
    ClipLedger before;
    ClipLedger after;
};

struct TimelineChange {
    ProjectItem* owner = nullptr;
    TimelineState before;
    TimelineState after;
};

struct ClipMoveTargetState {
    ProjectItem* target = nullptr;
    ProjectItem* beforeParent = nullptr;
    ProjectItem* afterParent = nullptr;
    bool cloned = false;
};

class ClipMoveCommand final : public TransactionalUndoCommand
{
public:
    ClipMoveCommand(ProjectData* project, std::vector<TimelineChange> timelines,
                    std::vector<ClipMoveTargetState> targets,
                    std::unique_ptr<TransactionalUndoCommand> hierarchy)
        : TransactionalUndoCommand(QStringLiteral("Move clips"), nullptr, false)
        , project_(project), timelines_(std::move(timelines)), targets_(std::move(targets))
        , hierarchy_(std::move(hierarchy))
    {}

private:
    bool apply(bool redo) override
    {
        auto& manager = ProjectManager::instance();
        if (blocked_ || manager.currentProject() != project_)
            return false;
        for (const auto& change : timelines_) {
            if (manager.findItemByGuid(change.owner->guid) != change.owner
                || !holds(*change.owner, redo ? change.before : change.after)) {
                emit manager.errorOccurred(QStringLiteral("The tracks changed after this clip move was prepared."));
                return false;
            }
        }

        QString error;
        {
            const QSignalBlocker blocker(&manager);
            const auto bindings = project_->documentBindings;
            QHash<ProjectItem*, bool> dirty;
            auto pending = projectRoots(project_);
            while (!pending.empty()) {
                auto* item = pending.back();
                pending.pop_back();
                dirty.insert(item, item->dirtyBit);
                for (const auto& child : item->children)
                    pending.push_back(child.get());
            }
            const auto install = [&](bool after) {
                for (const auto& change : timelines_)
                    applyTimeline(change.owner->guid, after ? change.after : change.before);
            };
            const bool hierarchyApplied = !hierarchy_ || hierarchy_->tryReplay(redo);
            if (!hierarchyApplied) {
                error = QStringLiteral("The clip objects could not be moved to their destination tracks.");
            } else {
                install(redo);
                for (ProjectItem* track : changedTracks()) {
                    const auto validity = validateClipPlacement(&manager, track, track->comp<VTrack>()->clips);
                    if (!validity) {
                        error = validity.message;
                        break;
                    }
                }
                if (error.isEmpty()) {
                    const auto identities = validateEntityIdentities(project_, nullptr, nullptr, nullptr);
                    if (!identities) error = identities.message;
                }
            }
            if (!error.isEmpty()) {
                if (hierarchyApplied && hierarchy_ && !hierarchy_->tryReplay(!redo))
                    blocked_ = true;
                install(!redo);
                project_->documentBindings = bindings;
                for (auto it = dirty.cbegin(); it != dirty.cend(); ++it)
                    it.key()->dirtyBit = it.value();
            }
        }
        if (!error.isEmpty()) {
            emit manager.errorOccurred(error);
            return false;
        }
        for (const auto& target : targets_) {
            if (target.cloned) {
                if (redo) emit manager.itemCreated(target.target);
                else emit manager.itemDeleted(target.target);
            } else {
                emit manager.itemMoved(target.target,
                    redo ? target.beforeParent : target.afterParent,
                    redo ? target.afterParent : target.beforeParent);
            }
        }
        for (ProjectItem* track : changedTracks())
            emit manager.itemPropertyChanged(track, QStringLiteral("clips"));
        for (const auto& change : timelines_)
            if (change.before.bounds != change.after.bounds)
                emit manager.itemPropertyChanged(change.owner, QStringLiteral("markers"));
        return true;
    }

    static bool holds(ProjectItem& owner, const TimelineState& expected)
    {
        TimelineState current = captureTimeline(owner);
        for (auto it = current.clips.begin(); it != current.clips.end(); ++it)
            it->occurrenceOrdinalHighWater = expected.clips.value(it.key()).occurrenceOrdinalHighWater;
        return current == expected;
    }

    std::vector<ProjectItem*> changedTracks() const
    {
        std::vector<ProjectItem*> tracks;
        for (const auto& change : timelines_)
            for (auto it = change.after.clips.cbegin(); it != change.after.clips.cend(); ++it)
                if (change.before.clips.value(it.key()) != it.value())
                    tracks.push_back(ProjectManager::instance().findItemByGuid(it.key()));
        return tracks;
    }

    ProjectData* project_ = nullptr;
    std::vector<TimelineChange> timelines_;
    std::vector<ClipMoveTargetState> targets_;
    std::unique_ptr<TransactionalUndoCommand> hierarchy_;
    bool blocked_ = false;
};

}

std::unique_ptr<TransactionalUndoCommand> makeClipMoveCommand(
    ProjectManager* projectManager, const std::vector<ClipMove>& moves, QString* error)
{
    if (error) error->clear();
    const auto fail = [error](const QString& message) -> std::unique_ptr<TransactionalUndoCommand> {
        if (error) *error = message;
        return {};
    };
    auto* project = projectManager ? projectManager->currentProject() : nullptr;
    if (!project)
        return fail(QStringLiteral("No project is currently open."));
    std::vector<ClipMoveTrackState> tracks;
    QHash<QUuid, size_t> trackIndices;
    QSet<QUuid> requestedClips;
    const auto includeTrack = [&](ProjectItem* track) {
        if (trackIndices.contains(track->guid)) return;
        trackIndices.insert(track->guid, tracks.size());
        const auto& clips = track->comp<VTrack>()->clips;
        tracks.push_back({track, clips, clips});
    };
    const auto resolve = [projectManager](const QUuid& guid) {
        return projectManager->findItemByGuid(guid);
    };
    for (const auto& move : moves) {
        auto* source = resolve(move.sourceTrackGuid);
        auto* destination = resolve(move.destinationTrackGuid);
        if (!source || !destination || !source->comp<VTrack>() || !destination->comp<VTrack>())
            return fail(QStringLiteral("The clip or destination track is unavailable."));
        if (requestedClips.contains(move.clipGuid))
            return fail(QStringLiteral("A clip cannot be moved more than once in the same operation."));
        requestedClips.insert(move.clipGuid);
        includeTrack(source);
        includeTrack(destination);
    }
    for (const auto& state : tracks) {
        const auto authoring = AuthoringPolicy::validateNewSubtree(
            *state.track, state.track->parent, resolve);
        if (!authoring) return fail(authoring.message);
        const auto validity = validateClipPlacement(projectManager, state.track, state.before);
        if (!validity) return fail(validity.message);
    }

    struct PreparedMove {
        const ClipMove* move;
        Clip clip;
    };
    std::vector<PreparedMove> prepared;
    prepared.reserve(moves.size());
    for (const auto& move : moves) {
        const auto& source = tracks[trackIndices.value(move.sourceTrackGuid)];
        const auto found = std::find_if(source.before.items.begin(), source.before.items.end(),
            [&](const Clip& clip) { return clip.clipGuid == move.clipGuid; });
        if (found == source.before.items.end())
            return fail(QStringLiteral("The clip does not exist in its source track."));
        prepared.push_back({&move, *found});
    }
    std::sort(prepared.begin(), prepared.end(), [](const auto& left, const auto& right) {
        if (left.move->sourceTrackGuid != right.move->sourceTrackGuid)
            return left.move->sourceTrackGuid < right.move->sourceTrackGuid;
        return left.clip.stableOccurrenceOrdinal < right.clip.stableOccurrenceOrdinal;
    });

    QHash<QUuid, QSet<QUuid>> targetDestinations;
    for (const auto& entry : prepared) {
        const auto& move = *entry.move;
        auto& source = tracks[trackIndices.value(move.sourceTrackGuid)];
        auto& destination = tracks[trackIndices.value(move.destinationTrackGuid)];
        Clip moved = entry.clip;
        moved.start = move.start;
        auto existing = std::find_if(source.after.items.begin(), source.after.items.end(),
            [&](const Clip& clip) { return clip.clipGuid == move.clipGuid; });
        if (move.sourceTrackGuid == move.destinationTrackGuid) {
            existing->start = move.start;
        } else {
            source.after.items.erase(existing);
            if (!destination.after.mintOccurrenceOrdinal(&moved))
                return fail(QStringLiteral("Track occurrence ordinal space is exhausted."));
            destination.after.items.push_back(moved);
            targetDestinations[moved.targetGuid].insert(move.destinationTrackGuid);
        }
    }

    std::vector<ClipMoveTargetState> targets;
    std::vector<std::unique_ptr<TransactionalUndoCommand>> commands;
    std::vector<PhysicalItemMove> physicalMoves;
    QHash<QUuid, QSet<QString>> reservedNames;
    for (auto targetIt = targetDestinations.cbegin(); targetIt != targetDestinations.cend(); ++targetIt) {
        auto* target = resolve(targetIt.key());
        const auto& source = tracks[trackIndices.value(target->parent->guid)];
        const bool remains = std::any_of(source.after.items.begin(), source.after.items.end(),
            [&](const Clip& clip) { return clip.targetGuid == targetIt.key(); });
        for (const auto& destinationGuid : targetIt.value()) {
            auto* destination = resolve(destinationGuid);
            QString reason;
            if (remains || targetIt.value().size() > 1) {
                ProjectItem* clone = nullptr;
                auto command = projectManager->makeClipTargetCloneCommand(
                    target, destination, &clone, &reason);
                if (!command) return fail(reason);
                auto& names = reservedNames[destinationGuid];
                clone->name = projectManager->suggestUniqueName(target->type, target->name,
                    nullptr, names, destination);
                names.insert(clone->name);
                auto& clips = tracks[trackIndices.value(destinationGuid)].after;
                for (auto& clip : clips.items)
                    if (clip.targetGuid == targetIt.key()) clip.targetGuid = clone->guid;
                targets.push_back({clone, nullptr, destination, true});
                commands.push_back(std::move(command));
            } else {
                if (!projectManager->validateMoveConstraints(target, destination, &reason))
                    return fail(reason);
                targets.push_back({target, target->parent, destination, false});
                commands.push_back(std::make_unique<MoveItemCommand>(target, destination));
                physicalMoves.push_back({target, project->objectFolder(destination)});
            }
        }
    }
    for (const auto& state : tracks) {
        const auto validity = state.after.validateStructure();
        if (!validity) return fail(validity.message);
    }
    if (std::all_of(tracks.begin(), tracks.end(), [](const auto& state) {
            return state.before == state.after;
        })) return {};
    bool valid = false;
    auto hierarchy = makePhysicalMoveCommand(physicalMoves, {}, valid,
        makeMoveCommand(std::move(commands), QStringLiteral("Move clip objects")));
    if (!valid)
        return fail(QStringLiteral("The destination object folders are unavailable."));
    std::vector<TimelineChange> timelines;
    for (const auto& state : tracks) {
        ProjectItem* owner = timelineOwner(state.track);
        auto change = std::find_if(timelines.begin(), timelines.end(),
            [owner](const TimelineChange& candidate) { return candidate.owner == owner; });
        if (change == timelines.end()) {
            const TimelineState current = captureTimeline(*owner);
            change = timelines.insert(timelines.end(), {owner, current, current});
        }
        change->after.clips[state.track->guid] = state.after;
    }
    for (auto& change : timelines)
        if (!change.after.settle())
            return fail(QStringLiteral("Clip positions exceed the timeline coordinate range"));
    return std::make_unique<ClipMoveCommand>(project, std::move(timelines), std::move(targets),
        std::move(hierarchy));
}

ActionResult replaceMarkers(ProjectManager* projectManager,
                         ProjectItem* owner,
                         const MarkerLedger& markers,
                         const QObject* originator,
                         const QString& undoText)
{
    if (owner && owner->type == ProjectItem::Type::Track && PartLayer::isPart(*owner))
        return failure(QStringLiteral("PART_HAS_NO_MARKERS"),
                       QStringLiteral("A Track inside a Segment uses the Entry and Exit of that Segment"));
    if (!projectManager || !boundsOf(owner))
        return failure(QStringLiteral("INVALID_TIMELINE_OWNER"),
                       QStringLiteral("markers requires a Segment or a Track timeline"));
    ProjectData* project = projectManager->currentProject();
    if (!project)
        return failure(QStringLiteral("NO_PROJECT_OPEN"),
                       QStringLiteral("No project is currently open"));
    const auto authoring = AuthoringPolicy::validateTimeline(*owner,
        [projectManager](const QUuid& guid) { return projectManager->findItemByGuid(guid); });
    if (!authoring)
        return failure(QStringLiteral("AUTHORING_RESTRICTED"), authoring.message);
    const TimelineValidation identities = validateEntityIdentities(
        project, owner, nullptr, &markers);
    if (!identities)
        return failure(QStringLiteral("INVALID_ARGS"), identities.message);

    const TimelineState before = captureTimeline(*owner);
    TimelineState after = before;
    const auto exitPosition = [](const MarkerLedger& ledger) {
        const Marker* exit = ledger.find(MarkerKind::Exit);
        return exit ? std::optional(exit->position) : std::nullopt;
    };
    after.bounds.markers = markers;
    if (exitPosition(markers) != exitPosition(before.bounds.markers))
        after.bounds.exitFollowsContent = false;
    if (!after.settle())
        return failure(QStringLiteral("INVALID_ARGS"),
                       QStringLiteral("Marker positions exceed the timeline coordinate range"));
    const TimelineValidation validity = after.bounds.markers.validate();
    if (!validity)
        return failure(QStringLiteral("INVALID_ARGS"), validity.message);
    ActionResult result = commitTimeline(*owner, before, after, originator,
        undoText.isEmpty() ? QStringLiteral("Set markers") : undoText);
    result.data = propertyResult(owner, QStringLiteral("markers"), after.bounds.markers.toJson());
    return result;
}

ActionResult addMarker(ProjectManager* projectManager,
                    ProjectItem* owner,
                    Marker marker,
                    const QObject* originator)
{
    const auto* bounds = boundsOf(owner);
    if (marker.markerGuid.isNull()) marker.markerGuid = QUuid::createUuid();
    MarkerLedger markers = bounds ? bounds->markers : MarkerLedger{};
    markers.items.push_back(std::move(marker));
    return replaceMarkers(projectManager, owner, markers, originator,
                       QStringLiteral("Add marker"));
}

ActionResult updateMarker(ProjectManager* projectManager,
                       ProjectItem* owner,
                       const Marker& marker,
                       const QObject* originator)
{
    const auto* bounds = boundsOf(owner);
    MarkerLedger markers = bounds ? bounds->markers : MarkerLedger{};
    const auto it = std::find_if(markers.items.begin(), markers.items.end(),
                                 [&marker](const Marker& current) {
                                     return current.markerGuid == marker.markerGuid;
                                 });
    if (it == markers.items.end())
        return failure(QStringLiteral("MARKER_NOT_FOUND"),
                       QStringLiteral("Marker does not exist"));
    *it = marker;
    return replaceMarkers(projectManager, owner, markers, originator,
                       QStringLiteral("Edit marker"));
}

ActionResult removeMarker(ProjectManager* projectManager,
                       ProjectItem* owner,
                       const QUuid& markerGuid,
                       const QObject* originator)
{
    const auto* bounds = boundsOf(owner);
    MarkerLedger markers = bounds ? bounds->markers : MarkerLedger{};
    if (std::erase_if(markers.items, [&markerGuid](const Marker& marker) {
            return marker.markerGuid == markerGuid; }) == 0)
        return failure(QStringLiteral("MARKER_NOT_FOUND"),
                       QStringLiteral("Marker does not exist"));
    return replaceMarkers(projectManager, owner, markers, originator,
                       QStringLiteral("Delete marker"));
}

ActionResult setExitFollowsContent(ProjectManager* projectManager,
                                   ProjectItem* owner,
                                   bool follows,
                                   const QObject* originator)
{
    if (!projectManager || !boundsOf(owner))
        return failure(QStringLiteral("INVALID_TIMELINE_OWNER"),
                       QStringLiteral("exitFollowsContent requires a Segment or a Track outside Segments"));
    const TimelineState before = captureTimeline(*owner);
    TimelineState after = before;
    after.bounds.exitFollowsContent = follows;
    if (follows && !after.bounds.markers.find(MarkerKind::Exit)) {
        const auto content = after.content();
        after.bounds.markers.items.push_back({QUuid::createUuid(), MarkerKind::Exit, {},
            content ? content->end : TimelineCoordinates::fromSeconds(
                VSegment::kDefaultDurationSeconds, timeSpecForTrackParent(owner)).value});
    }
    after.settle();
    ActionResult result = commitTimeline(*owner, before, after, originator,
        follows ? QStringLiteral("Follow content with Exit") : QStringLiteral("Fix Exit"));
    result.data = propertyResult(owner, QStringLiteral("exitFollowsContent"), follows);
    return result;
}

void applyTime(const QUuid& guid, bool inherit, const std::optional<TimeSettings>& local,
               const QObject* originator)
{
    auto& manager = ProjectManager::instance();
    ProjectItem* item = manager.findItemByGuid(guid);
    auto* time = item ? item->comp<VTime>() : nullptr;
    if (!time) return;
    time->inherit = inherit;
    time->local = local;
    item->markDirty();
    QList<ProjectItem*> changed;
    TimeInheritance::refresh(*item, [&](ProjectItem& affected) {
        if (&affected != item) changed.append(&affected);
    });
    emit manager.itemPropertyChanged(item, QStringLiteral("time"), originator);
    for (ProjectItem* affected : changed)
        emit manager.itemPropertyChanged(affected, QStringLiteral("time"));
}

namespace {

ActionResult commitTime(ProjectItem& item, bool inherit, const std::optional<TimeSettings>& local,
                        const QObject* originator, const QString& undoText)
{
    const auto& time = *item.comp<VTime>();
    ActionResult result;
    result.success = true;
    const bool changed = time.inherit != inherit || time.local != local;
    if (changed) {
        const QUuid guid = item.guid;
        result.undoFn = [guid, before = time.inherit, value = time.local] { applyTime(guid, before, value); };
        result.redoFn = [guid, inherit, local] { applyTime(guid, inherit, local); };
        result.undoText = undoText;
        applyTime(guid, inherit, local, originator);
    }
    result.data = propertyResult(&item, QStringLiteral("time"), QJsonObject{
        {QStringLiteral("inherit"), time.inherit},
        {QStringLiteral("tempo"), time.effective.tempo()},
        {QStringLiteral("timeSignature"), time.effective.timeSignature()}});
    return result;
}

ActionResult requireTime(const ProjectItem* item)
{
    if (!item || !TimeInheritance::carriesTime(*item))
        return failure(QStringLiteral("NO_TIME_SETTINGS"),
                       QStringLiteral("Only a Segment, or a Container outside Segments, has Time settings"));
    ActionResult result;
    result.success = true;
    return result;
}

}

ActionResult setTimeInherited(ProjectManager*, ProjectItem* item, bool inherit, const QObject* originator)
{
    if (auto requirement = requireTime(item); !requirement.success) return requirement;
    if (inherit && !TimeInheritance::source(*item))
        return failure(QStringLiteral("NO_TIME_TO_INHERIT"),
                       QStringLiteral("Time can only be inherited from a parent Container that has Time settings"));
    const auto& time = *item->comp<VTime>();
    return commitTime(*item, inherit, inherit || time.local ? time.local : std::optional(time.effective),
                      originator, QStringLiteral("Set Inherit Time"));
}

ActionResult setTime(ProjectManager*, ProjectItem* item, const TimeSettings& settings, const QObject* originator)
{
    if (auto requirement = requireTime(item); !requirement.success) return requirement;
    if (!settings.isValid())
        return failure(QStringLiteral("INVALID_ARGS"),
                       QStringLiteral("Tempo must be between 1 and 999 and the time signature must use a power of two up to 32"));
    if (item->comp<VTime>()->inherit)
        return failure(QStringLiteral("TIME_INHERITED"),
                       QStringLiteral("Turn off inherit before editing Time"));
    return commitTime(*item, false, settings, originator, QStringLiteral("Set Time"));
}

}

std::optional<TimelineSpan> TimelineState::content() const
{
    std::optional<TimelineSpan> span;
    for (const ClipLedger& ledger : clips)
        for (const Clip& clip : ledger.items) {
            const int64_t end = clip.start + clip.duration;
            span = span ? TimelineSpan{std::min(span->start, clip.start), std::max(span->end, end)}
                        : TimelineSpan{clip.start, end};
        }
    return span;
}

bool TimelineState::settle()
{
    const auto span = content();
    const Marker* entry = bounds.markers.find(MarkerKind::Entry);
    const int64_t origin = entry ? entry->position : span ? span->start : 0;
    if (origin != 0) {
        for (ClipLedger& ledger : clips)
            for (Clip& clip : ledger.items)
                if (!TimelineEditing::offset(clip.start, origin)) return false;
        for (Marker& marker : bounds.markers.items)
            if (!TimelineEditing::offset(marker.position, origin)) return false;
        bounds.originShift += origin;
    }
    for (Marker& marker : bounds.markers.items) {
        if (marker.kind != MarkerKind::Exit) continue;
        if (bounds.exitFollowsContent && span) marker.position = std::max<int64_t>(0, span->end - origin);
        else if (!entry) marker.position = std::max<int64_t>(0, marker.position);
    }
    return true;
}

}
