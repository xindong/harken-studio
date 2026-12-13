#pragma once

#include "../Engine.h"
#include "../HarkenApiInternal.h"
#include "../PlayableRuntime.h"
#include "../playback/ChildHandoff.h"
#include "../action/ActionAdmissionPlan.h"
#include "../action/DeferredAction.h"
#include "../container/ContainerEntry.h"
#include "../container/ContainerSelection.h"
#include "../container/MusicPlayback.h"
#include "../container/OrdinarySuccessor.h"
#include "../container/QueueContinuation.h"
#include "../container/QueuePreparation.h"
#include "../container/QueueResources.h"
#include "../container/TrackPlayback.h"
#include "../container/VariableControlPlayback.h"
#include "../control/Audibility.h"
#include "../control/VoiceControl.h"
#include "PlaybackPreparation.h"
#include "PlaybackRetirement.h"
#include "PlaybackTypes.h"
#include "StartPublication.h"
#include "VoicePublication.h"

namespace harken_api {
using harken::detail::PinnedGenerationCount;

template <typename AuthorityView>
ContainerTraversalStep ClassifySharedContainerTraversalStep(
    harken::Engine& engine,
    const harken::PlayableExecutionAuthority& authority,
    const AuthorityView& view,
    const harken::PlayableRefV1& current) noexcept {
    ContainerTraversalStep out{};
    if (!ResolveSharedContainerProgram(
            authority, view, current, &out.program,
            &out.canonicalParent) || out.program == nullptr) {
        out.status = ContainerTraversalStatus::UnknownProgram;
        return out;
    }
    if (out.program->mode == harken::ContainerModeV1::VariableControl) {
        out.mode = ContainerTraversalMode::VariableControl;
        out.status = ContainerTraversalStatus::Ok;
        return out;
    }
    if (out.program->mode == harken::ContainerModeV1::SequenceQueue ||
        out.program->mode == harken::ContainerModeV1::RandomQueue) {
        out.mode = ContainerTraversalMode::Queue;
        out.status = ContainerTraversalStatus::Ok;
        return out;
    }
    if (out.program->mode != harken::ContainerModeV1::Random &&
        out.program->mode != harken::ContainerModeV1::Sequence) {
        out.status = ContainerTraversalStatus::UnsupportedMode;
        return out;
    }
    out.mode = ContainerTraversalMode::Selection;
    out.status = ContainerTraversalStatus::Ok;
    return out;
}

template <typename AuthorityView>
ContainerTraversalStep PrepareSharedContainerSelectionStep(
    harken::Engine& engine,
    const harken::PlayableExecutionAuthority& authority,
    const AuthorityView& view, ContainerTraversalStep out,
    const ContainerTraversalRequest& request) noexcept {
    if (out.status != ContainerTraversalStatus::Ok ||
        out.mode != ContainerTraversalMode::Selection ||
        out.program == nullptr ||
        request.pathCount > harken::kSelectionPathNodeCapacity ||
        (request.pathCount != 0 && request.path == nullptr)) {
        out.status = ContainerTraversalStatus::SelectionFailed;
        return out;
    }

    harken::SelectionMemoryKeyV1 key{};
    key.world = request.worldGeneration;
    key.containerStableId = out.program->containerStableId;
    key.programSemanticFingerprint =
        out.program->programSemanticFingerprint;
    key.memoryScope = out.program->memoryScope;
    if (out.program->memoryScope == harken::MemoryScopeV1::Emitter) {
        if (request.emitter == 0) {
            out.status = ContainerTraversalStatus::EmitterRequired;
            return out;
        }
        key.emitterSlot = static_cast<std::uint32_t>(request.emitter);
        key.emitterGeneration =
            static_cast<std::uint32_t>(request.emitter >> 32);
    } else if (out.program->memoryScope == harken::MemoryScopeV1::Global) {
        key.emitterSlot = UINT32_MAX;
    } else {
        out.status = ContainerTraversalStatus::InvalidMemoryScope;
        return out;
    }

    if (request.ownership == ContainerTraversalOwnership::DirectDelta) {
        if (request.delta == nullptr) {
            out.status = ContainerTraversalStatus::SelectionFailed;
            return out;
        }
        const harken::SelectionAppendResultV1 appended =
            AppendSharedSelectionPlay(
                engine, key, out.program,
                request.worldSemanticFingerprint, request.rootStableId,
                request.callerSeed, request.acceptedPostOrdinal,
                request.pathCount, request.path,
                request.occurrenceOrdinal, request.ticket,
                request.eventIndex, request.executeFrame);
        out.selectionStatus = appended.status;
        if (appended.status != harken::SelectionMemoryStatusV1::Ok ||
            !appended.delta) {
            out.status = ContainerTraversalStatus::SelectionFailed;
            return out;
        }
        *request.delta = appended.delta;
        const harken::SelectionDeltaViewV1 selected =
            engine.selectionMemory.Delta(appended.delta);
        if (!selected.live ||
            selected.status != harken::SelectionMemoryStatusV1::Ok) {
            (void)engine.selectionMemory.CancelDelta(appended.delta);
            *request.delta = {};
            out.status = ContainerTraversalStatus::SelectionFailed;
            return out;
        }
        out.selectedChildOrdinal = selected.selectedChildOrdinal;
    } else {
        if (request.prepared == nullptr && request.preparation.mode !=
                harken::EngineSelectionPreparationMode::PendingReplacement) {
            out.status = ContainerTraversalStatus::SelectionFailed;
            return out;
        }
        out.selectionStatus = PrepareSharedSelectionPlay(
            engine, key, out.program,
            request.worldSemanticFingerprint, request.rootStableId,
            request.callerSeed, request.acceptedPostOrdinal,
            request.pathCount, request.path,
            request.occurrenceOrdinal, request.ticket,
            request.eventIndex, request.executeFrame, request.prepared,
            &out.selectedChildOrdinal, request.loopIteration, request.preparation, request.operationIndex);
        if (out.selectionStatus != harken::SelectionMemoryStatusV1::Ok) {
            out.status = ContainerTraversalStatus::SelectionFailed;
            return out;
        }
    }

    const harken::ContainerProgramViewV3* resolvedProgram = nullptr;
    if (!ResolveSharedContainerChild(
            authority, view, out.canonicalParent,
            out.selectedChildOrdinal, &resolvedProgram, &out.child,
            &out.canonicalParent, &out.canonicalChild) ||
        resolvedProgram != out.program || out.child == nullptr) {
        if (request.ownership == ContainerTraversalOwnership::DirectDelta) {
            (void)engine.selectionMemory.CancelDelta(*request.delta);
            *request.delta = {};
        } else {
            if (!request.preparation.Cancel(engine.selectionMemory, request.prepared))
                out.selectionStatus = harken::SelectionMemoryStatusV1::RuntimeRecreateRequired;
        }
        out.status = ContainerTraversalStatus::ChildResolutionFailed;
        return out;
    }
    if (request.materializedOrdinal != nullptr)
        *request.materializedOrdinal = out.selectedChildOrdinal;
    out.pathNode = MakeContainerSelectionPathNode(
        out.canonicalParent.stableId, out.selectedChildOrdinal);
    out.status = ContainerTraversalStatus::Ok;
    return out;
}

template <typename AuthorityView, typename RequestFactory,
          typename FailureHandler, typename SelectionHandler,
          typename QueueHandler, typename VariableControlHandler>
bool DriveSharedContainerTraversal(
    harken::Engine& engine,
    const harken::PlayableExecutionAuthority& authority,
    const AuthorityView& view, harken::PlayableRefV1* current,
    RequestFactory&& makeRequest, FailureHandler&& onFailure,
    SelectionHandler&& onSelection, QueueHandler&& onQueue,
    VariableControlHandler&& onVariableControl) noexcept {
    if (current == nullptr) return false;
    while (current->kind == harken::PlayableKindV1::Container) {
        ContainerTraversalStep step = ClassifySharedContainerTraversalStep(
            engine, authority, view, *current);
        if (step.status != ContainerTraversalStatus::Ok) {
            onFailure(step);
            return false;
        }
        if (step.mode == ContainerTraversalMode::Selection) {
            ContainerTraversalRequest request{};
            if (!makeRequest(&request)) return false;
            step = PrepareSharedContainerSelectionStep(
                engine, authority, view, step, request);
            if (step.status != ContainerTraversalStatus::Ok) {
                onFailure(step);
                return false;
            }
        }

        ContainerTraversalDirective directive =
            ContainerTraversalDirective::Fail;
        switch (step.mode) {
        case ContainerTraversalMode::Selection:
            directive = onSelection(step);
            break;
        case ContainerTraversalMode::Queue:
            directive = onQueue(step);
            break;
        case ContainerTraversalMode::VariableControl:
            directive = onVariableControl(step);
            break;
        }
        if (directive == ContainerTraversalDirective::Fail) return false;
        if (directive == ContainerTraversalDirective::Stop) return true;
    }
    return true;
}

template<class Visitor>
bool VisitInitialScheduleAttempts(harken::Engine& engine,
    harken::EngineActionPlayScratch& root, Visitor&& visit, std::size_t depth = 0) noexcept {
    if (depth >= engine.actionPlayScratch.size() || !visit(root)) return false;
    if (root.storage.scheduleChildren == nullptr) return true;
    const auto& children = *root.storage.scheduleChildren;
    if (children.count > children.owners.size()) return false;
    for (std::uint32_t index = 0; index < children.count; ++index) {
        const auto& owner = children.owners[index];
        auto* child = FindFrontierAttempt(engine, owner.child);
        if (owner.engine != &engine || child == nullptr ||
            FindFrontierAttempt(engine, owner.parent) != &root ||
            !VisitInitialScheduleAttempts(engine, *child, visit, depth + 1u)) return false;
    }
    return true;
}

template <typename Visitor>
bool VisitInitialAttemptServices(harken::Engine& engine,
    harken::EngineActionPlayScratch& attempt, Visitor&& visit) noexcept {
    if (attempt.frontierServiceCount > attempt.storage.frontierServices.size()) return false;
    if (attempt.row != nullptr && !visit(*attempt.row)) return false;
    for (std::uint32_t index = 0; index < attempt.frontierServiceCount; ++index) {
        auto* service = engine.ResolvePlayableService(attempt.storage.frontierServices[index].service);
        if (service == nullptr || service == attempt.row || !visit(*service)) return false;
    }
    return true;
}

template<class Visitor>
bool VisitPrivateInitialForest(harken::Engine& engine,
    harken::EngineActionPlayScratch& root, Visitor&& visit, std::size_t depth = 0) noexcept {
    if (depth >= engine.actionPlayScratch.size() || !visit(root)) return false;
    if (root.storage.scheduleChildren == nullptr) return true;
    const auto& children = *root.storage.scheduleChildren;
    if (children.count > children.owners.size()) return false;
    for (std::uint32_t index = 0; index < children.count; ++index) {
        const auto& owner = children.owners[index];
        if (owner.engine != &engine || FindFrontierAttempt(engine, owner.parent) != &root) return false;
        if (!owner.child.Valid()) continue;
        auto* child = FindFrontierAttempt(engine, owner.child);
        if (child == nullptr || !VisitPrivateInitialForest(engine, *child, visit, depth + 1u)) return false;
    }
    return true;
}

template <std::size_t Capacity>
bool CancelPreparedMemberStorage(
    harken::Engine& engine, std::size_t logicalBase, std::uint32_t& count,
    const std::array<std::size_t, Capacity>& physicalSlots,
    const std::array<harken::EnginePlayableMemberReference, Capacity>& priorReferences) noexcept {
    while (count != 0) {
        const auto index = count - 1u;
        const auto slot = physicalSlots[index];
        const auto& reference = engine.ReadPlayableMemberReference(logicalBase + index);
        harken::EnginePlayableServiceRow* owner = nullptr;
        std::size_t resolved = 0;
        if (!engine.ResolvePlayableMember(reference, &owner, &resolved) || resolved != slot) return false;
        if (reference.memberOffset < owner->memberPrograms.size() &&
            !engine.ReleaseMemberProgram(*owner, reference.memberOffset)) return false;
        if (!engine.ReleasePlayableMember(*owner, reference.memberOffset)) return false;
        if (!engine.SetPlayableMemberReference(logicalBase + index, priorReferences[index])) return false;
        --count;
    }
    return true;
}

template <typename WorldView>
ScheduleMaterializeStatus MaterializeVariableControlNestedSchedule(
    const WorldView& world, const harken::ContainerProgramViewV3& program,
    std::uint32_t childStableOrdinal, std::uint64_t sampleRate,
    MaterializedScheduleSet* out, std::uint32_t depth = 0) noexcept;

template<class World>
std::uint32_t ReadSegmentPlayCount(const World& world, VnObjectId id) noexcept {
    if constexpr (std::is_same_v<World, harken::PackPlaybackView>)
        return ReadPlayableLoopCount(world, id, harken::playableproperties::ContentPropertyKindV1::Segment);
    else return ReadPlayableLoopCount(world, id);
}

template<class World>
std::uint32_t ReadTrackPlayCount(const World& world, VnObjectId id) noexcept {
    if constexpr (std::is_same_v<World, harken::PackPlaybackView>)
        return ReadPlayableLoopCount(world, id, harken::playableproperties::ContentPropertyKindV1::Track);
    else return ReadPlayableLoopCount(world, id);
}

template<class World>
bool UsesMusicTimeline(const World& world, const harken::SegmentScheduleProgramViewV1& segment) noexcept {
    return segment.entryMarker.stableMarkerId != VnObjectId{} ||
        segment.bounds.nominalStart != 0 || segment.bounds.nominalEnd != 0 ||
        segment.bounds.contentStart != 0 || segment.bounds.contentEnd != 0 ||
        ReadSegmentPlayCount(world, segment.rootDefinition.stableId) != 1;
}

template<class World>
bool ResolveMusicSegmentDuration(const World& world, const harken::SegmentScheduleProgramViewV1& segment,
    std::int64_t sampleRate, bool fromEntry, std::uint64_t& duration) noexcept {
    harken::TempoSegment tempo;
    harken::ClockKernel clock;
    harken::MarkerIndex markers;
    if (!ActionQuantizeClockFromSegment(segment, sampleRate, &tempo, &clock, &markers)) return false;
    harken::MusicPlaybackTimeline timeline{};
    timeline.timeType = markers.TimeType();
    timeline.entry = segment.bounds.nominalStart;
    timeline.exit = segment.bounds.nominalEnd;
    timeline.contentEnd = segment.bounds.contentEnd;
    timeline.hasExitCue = markers.ExitMarker().present;
    timeline.playCount = ReadSegmentPlayCount(world, segment.rootDefinition.stableId);
    timeline.fromEntry = fromEntry;
    if (harken::MusicPlaybackFrame(timeline, clock, std::max(timeline.exit, timeline.contentEnd),
            timeline.playCount == 0 ? 0 : timeline.playCount - 1u, &duration) != harken::MusicTimelineStatus::Ok)
        return false;
    if (timeline.playCount == 0) duration = UINT64_MAX;
    return true;
}

template<class World, class ScheduleOutput>
ScheduleMaterializeStatus MaterializeScheduleNode(
    const World& world,
    const harken::PlayableRefV1& current,
    harken::ScheduleTimeKindV1 timeKind,
    std::int64_t microsPerQuarter,
    std::int64_t entry,
    std::uint64_t baseOffsetFrames,
    std::uint64_t inheritedEndOffsetFrames,
    std::uint64_t sampleRate,
    std::uint32_t depth,
    std::uint32_t maxKnownScheduleLeaves,
    std::uint32_t maxTrackSegmentScheduleDepth,
    std::array<std::uint32_t, harken::kSelectionPathNodeCapacity>&
        selectedOrdinals,
    std::array<VnObjectId, harken::kSelectionPathNodeCapacity>& pathTrackIds,
    std::uint32_t selectionCount,
    ScheduleOutput* out,
    std::array<harken::SelectionPathNodeV1, harken::kSelectionPathNodeCapacity>* typedPath = nullptr,
    const harken::PlayableRefV1* propertyRoot = nullptr,
    const harken::EngineMusicScheduleState* music = nullptr,
    std::uint64_t musicIteration = 0,
    std::uint64_t musicStartFloor = 0) noexcept {
    if (out == nullptr || depth == 0 ||
        depth > maxTrackSegmentScheduleDepth ||
        depth > harken::kSelectionPathNodeCapacity) {
        return ScheduleMaterializeStatus::Invalid;
    }
    if (current.kind == harken::PlayableKindV1::Segment) {
        const auto segment =
            FindSegmentSchedule(world, current);
        if constexpr (!std::is_same_v<ScheduleOutput, harken::EngineScheduleAggregateState>) {
            if (segment != nullptr && UsesMusicTimeline(world, *segment))
                return ScheduleMaterializeStatus::Dynamic;
        }
        if (segment == nullptr || segment->trackRefCount == 0 ||
            segment->trackRefs == nullptr ||
            (segment->markerCount != 0 && segment->markers == nullptr)) {
            return segment == nullptr ? ScheduleMaterializeStatus::Invalid
                                    : ScheduleMaterializeStatus::ZeroWork;
        }
        std::int64_t segmentEntry = 0;
        if (music == nullptr && segment->startPointKind == 1) {
            bool found = false;
            for (std::uint32_t index = 0; index < segment->markerCount; ++index) {
                if (segment->markers[index].markerId == segment->startMarkerId) {
                    segmentEntry = segment->markers[index].position;
                    found = true;
                    break;
                }
            }
            if (!found) return ScheduleMaterializeStatus::Invalid;
        } else if (music == nullptr && (segment->startPointKind != 0 || segment->startMarkerId != 0)) {
            return ScheduleMaterializeStatus::Invalid;
        }
        const std::uint32_t firstLeaf = MaterializedScheduleTerminalCount(*out);
        for (std::uint32_t index = 0; index < segment->trackRefCount;
             ++index) {
            const harken::ScheduleTrackRefV1& ref = segment->trackRefs[index];
            const auto track =
                FindTrackSchedule(world, ref.trackDefinition);
            if (track == nullptr ||
                track->scheduleSemanticFingerprint !=
                    ref.trackScheduleSemanticFingerprint) {
                return ScheduleMaterializeStatus::Invalid;
            }
            if constexpr (std::is_same_v<ScheduleOutput, harken::EngineScheduleAggregateState>) {
                if (ReadTrackPlayCount(world, ref.trackDefinition.stableId) != 1) {
                    if (typedPath == nullptr || propertyRoot == nullptr) return ScheduleMaterializeStatus::Invalid;
                    auto begin = baseOffsetFrames;
                    auto end = inheritedEndOffsetFrames;
                    auto entryPosition = segmentEntry;
                    if (music != nullptr) {
                        const auto& timeline = music->timeline;
                        entryPosition = musicIteration == 0 && !timeline.fromEntry ? 0 : timeline.entry;
                        const auto windowEnd = timeline.playCount != 0 && musicIteration + 1u == timeline.playCount
                            ? std::max(timeline.exit, timeline.contentEnd) : timeline.exit;
                        std::uint64_t limit = 0;
                        if (harken::MusicPlaybackFrame(timeline, music->clock, entryPosition, musicIteration, &begin) !=
                                harken::MusicTimelineStatus::Ok ||
                            harken::MusicPlaybackFrame(timeline, music->clock, windowEnd, musicIteration, &limit) !=
                                harken::MusicTimelineStatus::Ok) return ScheduleMaterializeStatus::Invalid;
                        if (limit <= music->sourceOffsetFrames) continue;
                        begin = std::max(begin, music->sourceOffsetFrames) - music->sourceOffsetFrames;
                        end = std::min(end, limit - music->sourceOffsetFrames);
                    }
                    if (begin >= end) continue;
                    const auto status = AppendMixedScheduleTerminal(*out, *propertyRoot, ref.trackDefinition,
                        begin, end, selectedOrdinals, pathTrackIds, *typedPath, selectionCount, maxKnownScheduleLeaves);
                    if (status != ScheduleMaterializeStatus::Ok) return status;
                    auto& child = out->children.back();
                    child.scheduleTimeKind = segment->timeKind;
                    child.scheduleMicrosPerQuarter = segment->microsPerQuarter;
                    child.scheduleEntryPosition = entryPosition;
                    child.loopIteration = static_cast<std::uint32_t>(musicIteration);
                    if (music != nullptr) {
                        child.scheduleMusicWindow = music->timeline;
                        child.scheduleMusicIteration = musicIteration;
                        child.scheduleMusicSourceOffset = music->sourceOffsetFrames;
                    }
                    continue;
                }
            }
            const ScheduleMaterializeStatus status = MaterializeScheduleNode(
                world, ref.trackDefinition, segment->timeKind,
                segment->microsPerQuarter, segmentEntry, baseOffsetFrames,
                inheritedEndOffsetFrames, sampleRate, depth + 1u,
                maxKnownScheduleLeaves,
                maxTrackSegmentScheduleDepth, selectedOrdinals, pathTrackIds,
                selectionCount, out, typedPath, propertyRoot, music, musicIteration,
                musicStartFloor);
            if (status == ScheduleMaterializeStatus::ZeroWork) continue;
            if (status != ScheduleMaterializeStatus::Ok) return status;
        }
        return MaterializedScheduleTerminalCount(*out) == firstLeaf
                   ? ScheduleMaterializeStatus::ZeroWork
                   : ScheduleMaterializeStatus::Ok;
    }
    if (current.kind != harken::PlayableKindV1::Track) {
        return ScheduleMaterializeStatus::Invalid;
    }
    const auto track =
        FindTrackSchedule(world, current);
    if constexpr (!std::is_same_v<ScheduleOutput, harken::EngineScheduleAggregateState>) {
        if (track != nullptr && ReadTrackPlayCount(world, current.stableId) != 1)
            return ScheduleMaterializeStatus::Dynamic;
    }
    if (track == nullptr || track->placementCount == 0 ||
        track->placements == nullptr) {
        return track == nullptr ? ScheduleMaterializeStatus::Invalid
                                : ScheduleMaterializeStatus::ZeroWork;
    }
    for (std::uint32_t index = 0; index < track->placementCount; ++index) {
        if (selectionCount >= harken::kSelectionPathNodeCapacity) {
            return ScheduleMaterializeStatus::Capacity;
        }
        const harken::ScheduleClipPlacementV1& placement =
            track->placements[index];
        std::uint64_t sourceOffset = 0;
        std::uint64_t musicStart = 0, musicEnd = UINT64_MAX;
        if (music != nullptr) {
            const auto& timeline = music->timeline;
            const bool final = timeline.playCount != 0 && musicIteration + 1u == timeline.playCount;
            const auto windowStart = musicIteration == 0 && !timeline.fromEntry ? INT64_C(0) : timeline.entry;
            const auto windowEnd = final ? std::max(timeline.exit, timeline.contentEnd) : timeline.exit;
            auto clipEnd = windowEnd;
            if (placement.authoredDuration > 0) {
                if (!CheckedScheduleAdd(placement.authoredStart, placement.authoredDuration, &clipEnd))
                    return ScheduleMaterializeStatus::Invalid;
                clipEnd = std::min(clipEnd, windowEnd);
            }
            const auto clipStart = std::max(placement.authoredStart, windowStart);
            if (clipEnd <= clipStart) continue;
            if (musicIteration > UINT32_MAX ||
                harken::MusicPlaybackFrame(timeline, music->clock, clipStart, musicIteration, &musicStart) !=
                    harken::MusicTimelineStatus::Ok ||
                harken::MusicPlaybackFrame(timeline, music->clock, clipEnd, musicIteration, &musicEnd) !=
                    harken::MusicTimelineStatus::Ok ||
                harken::MusicPlaybackFrameDistance(timeline, music->clock, placement.authoredStart,
                    clipStart, musicIteration, &sourceOffset) != harken::MusicTimelineStatus::Ok)
                return ScheduleMaterializeStatus::Invalid;
            if (musicEnd <= musicStart) continue;
            if (musicEnd <= music->sourceOffsetFrames) continue;
            if (musicStart < music->sourceOffsetFrames) {
                const auto crop = music->sourceOffsetFrames - musicStart;
                if (sourceOffset > UINT64_MAX - crop) return ScheduleMaterializeStatus::Invalid;
                sourceOffset += crop;
                musicStart = music->sourceOffsetFrames;
            }
            musicStart -= music->sourceOffsetFrames;
            musicEnd -= music->sourceOffsetFrames;
        }
        std::int64_t authoredOffset = 0;
        std::uint64_t frameOffset = 0;
        if (music == nullptr) {
            if (placement.authoredStart < entry) {
                if constexpr (!std::is_same_v<ScheduleOutput, harken::EngineScheduleAggregateState>)
                    return ScheduleMaterializeStatus::Dynamic;
                if (placement.authoredDuration > 0) {
                    std::int64_t end = 0;
                    if (!CheckedScheduleAdd(placement.authoredStart, placement.authoredDuration, &end))
                        return ScheduleMaterializeStatus::Invalid;
                    if (end <= entry) {
                        RecordZeroWorkCompletion(out, baseOffsetFrames);
                        continue;
                    }
                }
                // Convert the signed endpoints before subtracting, as music
                // windows do, so fractional negative starts retain source phase.
                std::int64_t beginFrame = 0, entryFrame = 0;
                if (!MaterializeScheduleCoordinate(timeKind, placement.authoredStart, microsPerQuarter, sampleRate, &beginFrame) ||
                    !MaterializeScheduleCoordinate(timeKind, entry, microsPerQuarter, sampleRate, &entryFrame) || entryFrame < beginFrame)
                    return ScheduleMaterializeStatus::Invalid;
                sourceOffset = static_cast<std::uint64_t>(entryFrame) - static_cast<std::uint64_t>(beginFrame);
            } else if (!CheckedScheduleDifference(placement.authoredStart, entry, &authoredOffset) ||
                !MaterializeSchedulePosition(timeKind, authoredOffset, microsPerQuarter, sampleRate, &frameOffset) ||
                frameOffset > UINT64_MAX - baseOffsetFrames) {
                return ScheduleMaterializeStatus::Invalid;
            }
        }
        selectedOrdinals[selectionCount] =
            placement.stableOccurrenceOrdinal;
        pathTrackIds[selectionCount] = track->rootDefinition.stableId;
        if constexpr (std::is_same_v<ScheduleOutput, harken::EngineScheduleAggregateState>) {
            if (typedPath == nullptr || propertyRoot == nullptr)
                return ScheduleMaterializeStatus::Invalid;
            auto& node = (*typedPath)[selectionCount];
            node = {};
            node.kind = harken::PlayableKindV1::Track;
            node.objectId = track->rootDefinition.stableId;
            node.trackId = track->rootDefinition.stableId;
            node.clipId = placement.clipId;
            node.clipGuidHigh = placement.clipGuidHigh;
            node.clipGuidLow = placement.clipGuidLow;
            node.childOrdinal = placement.stableOccurrenceOrdinal;
        }
        const std::uint64_t absoluteOffset =
            music != nullptr ? musicStart : baseOffsetFrames + frameOffset;
        std::uint64_t effectiveEndOffset = std::min(inheritedEndOffsetFrames, musicEnd);
        if (music == nullptr && placement.authoredDuration > 0) {
            std::int64_t authoredEnd = 0;
            std::int64_t authoredEndOffset = 0;
            std::uint64_t endFrameOffset = 0;
            if (!CheckedScheduleAdd(placement.authoredStart,
                                    placement.authoredDuration,
                                    &authoredEnd)) return ScheduleMaterializeStatus::Invalid;
            if (authoredEnd <= entry) {
                RecordZeroWorkCompletion(out, baseOffsetFrames);
                continue;
            }
            if (placement.authoredStart < entry) {
                std::int64_t endFrame = 0, entryFrame = 0;
                if (!MaterializeScheduleCoordinate(timeKind, authoredEnd, microsPerQuarter, sampleRate, &endFrame) ||
                    !MaterializeScheduleCoordinate(timeKind, entry, microsPerQuarter, sampleRate, &entryFrame) || endFrame < entryFrame)
                    return ScheduleMaterializeStatus::Invalid;
                endFrameOffset = static_cast<std::uint64_t>(endFrame) - static_cast<std::uint64_t>(entryFrame);
            } else if (!CheckedScheduleDifference(authoredEnd, entry, &authoredEndOffset) ||
                !MaterializeSchedulePosition(timeKind, authoredEndOffset, microsPerQuarter, sampleRate, &endFrameOffset)) {
                return ScheduleMaterializeStatus::Invalid;
            }
            if (endFrameOffset > UINT64_MAX - baseOffsetFrames) return ScheduleMaterializeStatus::Invalid;
            effectiveEndOffset = std::min(
                effectiveEndOffset, baseOffsetFrames + endFrameOffset);
        }
        if (effectiveEndOffset <= absoluteOffset) {
            RecordZeroWorkCompletion(out, effectiveEndOffset);
            continue;
        }
        if (music != nullptr && absoluteOffset < musicStartFloor) return ScheduleMaterializeStatus::Invalid;
        if (placement.content.kind == harken::PlayableKindV1::Segment &&
            !std::is_same_v<ScheduleOutput, harken::EngineScheduleAggregateState>) {
            const ScheduleMaterializeStatus status = MaterializeScheduleNode(
                world, placement.content,
                harken::ScheduleTimeKindV1::AbsoluteNanoseconds, 0, 0,
                absoluteOffset, effectiveEndOffset, sampleRate, depth + 1u,
                maxKnownScheduleLeaves, maxTrackSegmentScheduleDepth,
                selectedOrdinals, pathTrackIds,
                selectionCount + 1u, out, typedPath, propertyRoot);
            if (status == ScheduleMaterializeStatus::ZeroWork) continue;
            if (status != ScheduleMaterializeStatus::Ok) return status;
            continue;
        }
        if constexpr (std::is_same_v<ScheduleOutput, harken::EngineScheduleAggregateState>) {
            if (placement.content.kind == harken::PlayableKindV1::Container &&
                FindVariableControlNestedContainer(world, placement.content) == nullptr)
                return ScheduleMaterializeStatus::Invalid;
            const auto status = AppendMixedScheduleTerminal(*out, *propertyRoot,
                placement.content, absoluteOffset, effectiveEndOffset,
                selectedOrdinals, pathTrackIds, *typedPath, selectionCount + 1u,
                maxKnownScheduleLeaves);
            if (status != ScheduleMaterializeStatus::Ok) return status;
            out->children.back().sourceOffsetFrames = sourceOffset;
            out->children.back().loopIteration = static_cast<std::uint32_t>(musicIteration);
        } else {
            if (placement.content.kind == harken::PlayableKindV1::Container) {
                return ScheduleMaterializeStatus::Dynamic;
            }
            if (placement.content.kind != harken::PlayableKindV1::Sound) {
                return ScheduleMaterializeStatus::Invalid;
            }
            if (out->leafCount >= maxKnownScheduleLeaves ||
                out->leafCount >= out->leaves.size()) {
                return ScheduleMaterializeStatus::Capacity;
            }
            MaterializedScheduleLeaf& leaf = out->leaves[out->leafCount++];
            leaf = {};
            leaf.leaf = placement.content;
            leaf.startOffsetFrames = absoluteOffset;
            leaf.endOffsetFrames = effectiveEndOffset;
            leaf.selectionCount = selectionCount + 1u;
            std::copy_n(selectedOrdinals.begin(), leaf.selectionCount,
                        leaf.selectedOrdinals.begin());
            std::copy_n(pathTrackIds.begin(), leaf.selectionCount,
                        leaf.pathTrackIds.begin());
        }
    }
    return ScheduleMaterializeStatus::Ok;
}

// Only authored metadata is captured here; Container selection remains at its own frontier.
template<class World>
ScheduleMaterializeStatus PrepareMixedSchedulePlan(
    const World& world, const harken::PlayableRefV1& root,
    std::uint64_t sampleRate, std::uint32_t maxTerminals,
    std::uint32_t maxTrackSegmentScheduleDepth,
    harken::EngineActionPlayScratch& attempt,
    const harken::EngineScheduleChildPropertyContext* prefix = nullptr,
    std::uint64_t sourceOffsetFrames = 0, bool fromEntry = false,
    const harken::EngineScheduleAggregateChild* scheduleChild = nullptr) noexcept {
    if (harken::memguard::IsAudioTagged() || attempt.storage.scheduleAggregatePlan != nullptr ||
        sampleRate == 0 || maxTerminals == 0 || maxTerminals > harken::kMaxKnownScheduleLeaves ||
        maxTrackSegmentScheduleDepth == 0 ||
        maxTrackSegmentScheduleDepth > harken::kSelectionPathNodeCapacity ||
        (root.kind != harken::PlayableKindV1::Track && root.kind != harken::PlayableKindV1::Segment))
        return ScheduleMaterializeStatus::Invalid;
    std::array<std::uint32_t, harken::kSelectionPathNodeCapacity> ordinals{};
    std::array<VnObjectId, harken::kSelectionPathNodeCapacity> trackIds{};
    std::array<harken::SelectionPathNodeV1, harken::kSelectionPathNodeCapacity> typedPath{};
    std::uint32_t prefixCount = 0;
    harken::PlayableRefV1 propertyRoot = root;
    if (prefix != nullptr) {
        if (prefix->propertyRoot.stableId == VnObjectId{} ||
            prefix->ordinals.size() != prefix->trackIds.size() ||
            prefix->ordinals.size() != prefix->typedPrefix.size() ||
            prefix->ordinals.size() > ordinals.size())
            return ScheduleMaterializeStatus::Invalid;
        propertyRoot = prefix->propertyRoot;
        prefixCount = static_cast<std::uint32_t>(prefix->ordinals.size());
        std::copy(prefix->ordinals.begin(), prefix->ordinals.end(), ordinals.begin());
        std::copy(prefix->trackIds.begin(), prefix->trackIds.end(), trackIds.begin());
        std::copy(prefix->typedPrefix.begin(), prefix->typedPrefix.end(), typedPath.begin());
    }
    std::unique_ptr<harken::EngineScheduleAggregateState> candidate;
    std::uint64_t firstIteration = 0;
    bool ended = false;
    try {
        harken::detail::LogicAllocCheckpoint(harken::detail::LogicAllocSite::ActionPlayContainerStorage);
        candidate = std::make_unique<harken::EngineScheduleAggregateState>();
        harken::detail::CheckedGrow(candidate->children, maxTerminals,
            harken::detail::LogicAllocSite::ActionPlayContainerStorage);
        candidate->children.reserve(maxTerminals);
        if (root.kind == harken::PlayableKindV1::Track && ReadTrackPlayCount(world, root.stableId) != 1) {
            candidate->trackRepeat = std::make_unique<harken::EngineTrackRepeatState>();
            candidate->trackRepeat->playCount = ReadTrackPlayCount(world, root.stableId);
            candidate->trackRepeat->sourceOffsetFrames = sourceOffsetFrames;
            if (scheduleChild != nullptr) {
                candidate->trackRepeat->timeKind = scheduleChild->scheduleTimeKind;
                candidate->trackRepeat->microsPerQuarter = scheduleChild->scheduleMicrosPerQuarter;
                candidate->trackRepeat->entryPosition = scheduleChild->scheduleEntryPosition;
            }
            if (prefix != nullptr) candidate->trackRepeat->prefix = *prefix;
            else candidate->trackRepeat->prefix.propertyRoot = root;
        }
        const auto segment = root.kind == harken::PlayableKindV1::Segment
            ? FindSegmentSchedule(world, root) : harken::SegmentProgramHandleV1{};
        const auto playCount = segment != nullptr ? ReadSegmentPlayCount(world, root.stableId) : 1u;
        // A single natural-duration clip can have zero-width authored bounds.
        // Preserve its ordinary completion; repeating an unlocatable body must
        // still fail preparation instead of silently discarding the requested count.
        if (segment != nullptr && HasNativeMusicBody(*segment, playCount)) {
            candidate->music = std::make_unique<harken::EngineMusicScheduleState>();
            auto& music = *candidate->music;
            if (!ActionQuantizeClockFromSegment(*segment, static_cast<std::int64_t>(sampleRate),
                    &music.tempo, &music.clock, &music.markers)) return ScheduleMaterializeStatus::Invalid;
            music.timeline.timeType = music.markers.TimeType();
            music.timeline.entry = segment->bounds.nominalStart;
            music.timeline.exit = segment->bounds.nominalEnd;
            music.timeline.contentEnd = segment->bounds.contentEnd;
            music.timeline.hasExitCue = music.markers.ExitMarker().present;
            music.timeline.playCount = playCount;
            music.timeline.fromEntry = fromEntry;
            music.sourceOffsetFrames = sourceOffsetFrames;
            const auto position = harken::ResolveMusicPlaybackPosition(music.timeline, music.clock, sourceOffsetFrames);
            if (position.status != harken::MusicTimelineStatus::Ok)
                return ScheduleMaterializeStatus::Invalid;
            firstIteration = position.iteration;
            ended = position.phase == harken::MusicPlaybackPhase::Ended;
            if (prefix != nullptr) music.prefix = *prefix;
            else music.prefix.propertyRoot = root;
            if (music.timeline.playCount != 0 &&
                harken::MusicPlaybackFrame(music.timeline, music.clock,
                    std::max(music.timeline.exit, music.timeline.contentEnd), music.timeline.playCount - 1u,
                    &music.finalEndOffsetFrames) != harken::MusicTimelineStatus::Ok)
                return ScheduleMaterializeStatus::Invalid;
            if (music.timeline.playCount != 0)
                music.finalEndOffsetFrames = music.finalEndOffsetFrames > sourceOffsetFrames
                    ? music.finalEndOffsetFrames - sourceOffsetFrames : 0;
            music.finalPassMaterialized = ended ||
                (music.timeline.playCount != 0 && firstIteration + 1u == music.timeline.playCount);
            music.nextIteration = firstIteration + 1u;
            if (!music.finalPassMaterialized &&
                harken::MusicPlaybackFrame(music.timeline, music.clock, music.timeline.entry, music.nextIteration,
                    &music.nextPassOffsetFrames) != harken::MusicTimelineStatus::Ok)
                return ScheduleMaterializeStatus::Invalid;
            if (!music.finalPassMaterialized) {
                if (music.nextPassOffsetFrames < sourceOffsetFrames) return ScheduleMaterializeStatus::Invalid;
                music.nextPassOffsetFrames -= sourceOffsetFrames;
            }
            candidate->hasZeroWorkCompletion = true;
            candidate->zeroWorkCompletionOffsetFrames = music.finalPassMaterialized
                ? music.finalEndOffsetFrames : music.nextPassOffsetFrames;
        }
    } catch (const std::bad_alloc&) { harken::detail::RecordCurrentLogicAllocFailure(harken::detail::LogicAllocSite::EngineStorage);
        return ScheduleMaterializeStatus::Capacity;
    }
    harken::EngineMusicScheduleState inheritedWindow;
    const auto* window = candidate->music.get();
    if (root.kind == harken::PlayableKindV1::Track && scheduleChild != nullptr && scheduleChild->scheduleMusicWindow) {
        inheritedWindow.timeline = *scheduleChild->scheduleMusicWindow;
        inheritedWindow.tempo.microsPerQuarter = scheduleChild->scheduleMicrosPerQuarter;
        if (inheritedWindow.tempo.microsPerQuarter == 0) inheritedWindow.tempo.microsPerQuarter = 500000;
        if (!inheritedWindow.clock.Reset(static_cast<std::int64_t>(sampleRate), &inheritedWindow.tempo, 1))
            return ScheduleMaterializeStatus::Invalid;
        if (scheduleChild->scheduleMusicSourceOffset > UINT64_MAX - scheduleChild->startOffsetFrames)
            return ScheduleMaterializeStatus::Invalid;
        inheritedWindow.sourceOffsetFrames = scheduleChild->scheduleMusicSourceOffset + scheduleChild->startOffsetFrames;
        window = &inheritedWindow;
        firstIteration = scheduleChild->scheduleMusicIteration;
    }
    const auto status = ended ? ScheduleMaterializeStatus::ZeroWork : MaterializeScheduleNode(world, root,
        scheduleChild != nullptr ? scheduleChild->scheduleTimeKind : harken::ScheduleTimeKindV1::AbsoluteNanoseconds,
        scheduleChild != nullptr ? scheduleChild->scheduleMicrosPerQuarter : 0,
        scheduleChild != nullptr ? scheduleChild->scheduleEntryPosition : 0,
        0, UINT64_MAX, sampleRate, 1, maxTerminals, maxTrackSegmentScheduleDepth,
        ordinals, trackIds, prefixCount, candidate.get(), &typedPath, &propertyRoot, window, firstIteration);
    if (candidate->trackRepeat != nullptr)
        for (auto& child : candidate->children) child.loopIteration = 0;
    if (status != ScheduleMaterializeStatus::Ok && status != ScheduleMaterializeStatus::ZeroWork)
        return status;
    if (candidate->music == nullptr && candidate->trackRepeat == nullptr && sourceOffsetFrames != 0) {
        std::erase_if(candidate->children, [&](auto& child) noexcept {
            return child.endOffsetFrames <= sourceOffsetFrames;
        });
        for (auto& child : candidate->children) {
            if (child.startOffsetFrames < sourceOffsetFrames) {
                const auto crop = sourceOffsetFrames - child.startOffsetFrames;
                if (child.sourceOffsetFrames > UINT64_MAX - crop) return ScheduleMaterializeStatus::Invalid;
                child.sourceOffsetFrames += crop;
                child.startOffsetFrames = 0;
            } else child.startOffsetFrames -= sourceOffsetFrames;
            if (child.endOffsetFrames != UINT64_MAX) child.endOffsetFrames -= sourceOffsetFrames;
        }
        if (candidate->hasZeroWorkCompletion)
            candidate->zeroWorkCompletionOffsetFrames = candidate->zeroWorkCompletionOffsetFrames > sourceOffsetFrames
                ? candidate->zeroWorkCompletionOffsetFrames - sourceOffsetFrames : 0;
        if (candidate->children.empty()) candidate->hasZeroWorkCompletion = true;
    }
    std::sort(candidate->children.begin(), candidate->children.end(), MixedSchedulePathLess);
    for (std::size_t index = 0; index < candidate->children.size(); ++index)
        candidate->children[index].stableLeafOrdinal = static_cast<std::uint32_t>(index) + 1u;
    const auto result = candidate->children.empty()
        ? ScheduleMaterializeStatus::ZeroWork : ScheduleMaterializeStatus::Ok;
    // The parent transaction may move this pointer; no child record is relocated.
    attempt.storage.scheduleAggregatePlan = std::move(candidate);
    return result;
}

template <typename WorldView>
ScheduleMaterializeStatus MaterializeVariableControlNestedSchedule(
    const WorldView& world, const harken::ContainerProgramViewV3& program,
    std::uint32_t childStableOrdinal, std::uint64_t sampleRate,
    MaterializedScheduleSet* out, std::uint32_t depth) noexcept {
    if (out == nullptr || depth >= harken::kSelectionPathNodeCapacity) {
        return ScheduleMaterializeStatus::Invalid;
    }
    const auto* child = FindQueueChild(program, childStableOrdinal);
    if (child == nullptr) return ScheduleMaterializeStatus::Invalid;
    if (child->playable.kind == harken::PlayableKindV1::Sound) {
        for (auto& leaf : out->leaves) leaf = {};
        out->leafCount = 1;
        out->leaves[0].leaf = child->playable;
        out->leaves[0].selectionCount = 1;
        out->leaves[0].selectedOrdinals[0] = childStableOrdinal;
        out->leaves[0].stableLeafOrdinal = 1;
        return ScheduleMaterializeStatus::Ok;
    }
    if (child->playable.kind == harken::PlayableKindV1::Container) {
        const auto* nested = FindVariableControlNestedContainer(
            world, child->playable);
        if (nested == nullptr || nested->childCount != 1u ||
            nested->children == nullptr) {
            return ScheduleMaterializeStatus::Dynamic;
        }
        // A single-child nested Container is deterministic without a second
        // selection transaction. Multi-child nested selection is deferred to
        // the retarget path, which owns the selection reservation and ticket.
        const std::uint32_t nestedOrdinal =
            nested->children[0].stableChildOrdinal;
        const auto status = MaterializeVariableControlNestedSchedule(
            world, *nested, nestedOrdinal, sampleRate, out,
            depth + 1u);
        if (status != ScheduleMaterializeStatus::Ok && status != ScheduleMaterializeStatus::ZeroWork) return status;
    } else {
        const auto status = [&]() noexcept {
            if constexpr (std::is_same_v<WorldView, harken::PackPlaybackView>) {
                return MaterializeSchedule(
                    world, child->playable, sampleRate,
                    harken::kMaxKnownScheduleLeaves,
                    harken::kSelectionPathNodeCapacity, out);
            } else {
                return MaterializeSchedule(
                    world, child->playable, sampleRate, out);
            }
        }();
        if (status != ScheduleMaterializeStatus::Ok && status != ScheduleMaterializeStatus::ZeroWork) return status;
    }
    for (std::uint32_t index = 0; index < out->leafCount; ++index) {
        auto& leaf = out->leaves[index];
        if (leaf.selectionCount >= leaf.selectedOrdinals.size()) {
            return ScheduleMaterializeStatus::Capacity;
        }
        std::move_backward(
            leaf.selectedOrdinals.begin(),
            leaf.selectedOrdinals.begin() + leaf.selectionCount,
            leaf.selectedOrdinals.begin() + leaf.selectionCount + 1u);
        std::move_backward(
            leaf.pathTrackIds.begin(),
            leaf.pathTrackIds.begin() + leaf.selectionCount,
            leaf.pathTrackIds.begin() + leaf.selectionCount + 1u);
        leaf.pathTrackIds[0] = {};
        leaf.selectedOrdinals[0] = childStableOrdinal;
        ++leaf.selectionCount;
    }
    return out->leafCount == 0 && out->hasZeroWorkCompletion
        ? ScheduleMaterializeStatus::ZeroWork : ScheduleMaterializeStatus::Ok;
}

template <typename WorldView>
bool PrepareVariableControlRetargetSelection(
    harken::Engine& engine, const WorldView& world,
    const harken::EnginePlayableServiceRow& row,
    const harken::ContainerProgramViewV3& rootProgram,
    std::uint32_t rootChildOrdinal,
    harken::LogicCommitSequence ticket,
    MaterializedScheduleSet* out,
    VariableControlRetargetTreeScratch* tree) noexcept {
    if (out == nullptr || tree == nullptr || ticket == 0) return false;
    tree->selectionPlayCount = 0;
    harken::PlayableStartRequest request{};
    request.playbackRequest = row.Invocation().playbackRequest;
    request.emitterOrigin = row.Invocation().emitterOrigin;
    request.root = row.root;
    request.callerSeed = ticket;
    request.emitter = row.variableControlEmitter;
    if (!PrepareVariableControlFrontierSelection(
            engine, world, request, rootProgram, rootChildOrdinal, ticket,
            *tree, 0, *out)) {
        for (std::uint32_t index = tree->selectionPlayCount;
             index-- > 0;) {
            if (tree->selectionPlays[index].Valid()) {
                (void)engine.selectionMemory.CancelPreparedPlay(
                    &tree->selectionPlays[index]);
            }
        }
        tree->selectionPlayCount = 0;
        return false;
    }
    tree->selectionTicket = ticket;
    if (out->leafCount != 0) {
        const auto& leaf = out->leaves[0];
        tree->selectionCount = leaf.selectionCount;
        if (tree->selectionCount > tree->selectedOrdinals.size()) {
            for (std::uint32_t index = tree->selectionPlayCount;
                 index-- > 0;) {
                if (tree->selectionPlays[index].Valid()) {
                    (void)engine.selectionMemory.CancelPreparedPlay(
                        &tree->selectionPlays[index]);
                }
            }
            tree->selectionPlayCount = 0;
            tree->selectionCount = 0;
            return false;
        }
        for (std::uint32_t index = 0; index < tree->selectionCount; ++index) {
            tree->selectedOrdinals[index] = leaf.selectedOrdinals[index];
            tree->selectionPath[index] = {};
            tree->selectionPath[index].childOrdinal =
                leaf.selectedOrdinals[index];
        }
    }
    return true;
}

template <typename WorldView>
harken::PlayableStartStatus BuildVariableControlScheduleLeafStart(
    harken::Engine& engine, const WorldView& world,
    const harken::EnginePlayableServiceRow& row,
    MaterializedScheduleLeaf materialized, PreparedScheduleLeafStart* out,
    harken::CapturedTimelineVoiceInstall* preparedCapture = nullptr) noexcept {
    const bool inherited = row.VariableControlPropertyRoot().stableId != VnObjectId{};
    if (inherited) {
        if (row.selectionCount > materialized.selectedOrdinals.size() - materialized.selectionCount)
            return harken::PlayableStartStatus::Capacity;
        std::move_backward(materialized.selectedOrdinals.begin(),
            materialized.selectedOrdinals.begin() + materialized.selectionCount,
            materialized.selectedOrdinals.begin() + materialized.selectionCount + row.selectionCount);
        std::move_backward(materialized.pathTrackIds.begin(),
            materialized.pathTrackIds.begin() + materialized.selectionCount,
            materialized.pathTrackIds.begin() + materialized.selectionCount + row.selectionCount);
        std::fill_n(materialized.pathTrackIds.begin(), row.selectionCount, VnObjectId{});
        std::copy_n(row.selectedChildOrdinals.begin(), row.selectionCount, materialized.selectedOrdinals.begin());
        materialized.selectionCount += row.selectionCount;
    }
    const auto& root = inherited ? row.VariableControlPropertyRoot() : row.root;
    if constexpr (std::is_same_v<WorldView, harken::PackPlaybackView>)
        return BuildScheduleLeafStart(engine, world, root, materialized, row.Invocation().packLease, out, true, preparedCapture);
    else return BuildScheduleLeafStart(engine, world, root, materialized, out, true, preparedCapture);
}

template <typename WorldView>
bool PrepareVariableControlRetargetSubtree(
    harken::Engine& engine, harken::EnginePlayableServiceRow& parentService, const WorldView& world,
    const harken::ContainerProgramViewV3& desiredProgram,
    const harken::ContainerChildProgramViewV2& desired,
    const MaterializedScheduleSet& schedule,
    harken::PreparedPlayableInstance& incomingRoot,
    std::array<harken::PreparedPlayableInstance,
               harken::kMaxKnownScheduleLeaves>& leafPrepared,
    std::uint32_t leafPreparedOffset,
    harken::BankVersionToken bank, std::uint64_t onset,
    VariableControlRetargetTreeScratch* out) noexcept {
    if (out == nullptr || !incomingRoot.Valid() ||
        desired.playable.kind != harken::PlayableKindV1::Container ||
        schedule.leafCount > harken::kMaxKnownScheduleLeaves ||
        leafPreparedOffset > leafPrepared.size() ||
        schedule.leafCount > leafPrepared.size() - leafPreparedOffset) {
        return false;
    }
    // The root and selected paths own these rows for this one change of target.
    // Grow before issuing any nested instance or container token.
    std::uint64_t rows = 1ull + out->frontierPolicyCount + schedule.leafCount;
    for (std::uint32_t leaf = 0; leaf < schedule.leafCount; ++leaf) {
        const auto& child = schedule.leaves[leaf];
        if (child.frontierPolicyIndex == UINT32_MAX) rows += child.selectionCount;
    }
    if (rows > UINT32_MAX || !out->PrepareRows(static_cast<std::uint32_t>(rows))) return false;
    const auto resolve = [&](const harken::PlayableRefV1& ref)
        -> const harken::ContainerProgramViewV3* {
        return FindVariableControlNestedContainer(world, ref);
    };
    const auto loopLimit = [&](VnObjectId stableId) {
        return ReadPlayableLoopCount(world, stableId);
    };
    const auto kindOf = [](harken::PlayableKindV1 kind) {
        return kind == harken::PlayableKindV1::Container
            ? harken::PlayableKind::Container
            : kind == harken::PlayableKindV1::Track
                ? harken::PlayableKind::Track
                : kind == harken::PlayableKindV1::Segment
                    ? harken::PlayableKind::Segment
                    : harken::PlayableKind::Sound;
    };
    const auto findNested = [&](harken::PlayableInstanceHandle parent,
                                std::uint32_t ordinal,
                                harken::PlayableKind kind) noexcept {
        for (std::uint32_t index = 0; index < out->nestedCount; ++index) {
            if (index >= out->nestedParents.size() ||
                index >= out->nestedOrdinals.size() ||
                index >= out->nestedKinds.size()) {
                break;
            }
            if (out->nestedParents[index] == parent &&
                out->nestedOrdinals[index] == ordinal &&
                out->nestedKinds[index] == kind) {
                return index;
            }
        }
        return UINT32_MAX;
    };
    const auto findContainer = [&](harken::PlayableInstanceHandle handle)
        noexcept {
        for (std::uint32_t index = 0; index < out->containerCount; ++index) {
            if (index < out->containerInstances.size() &&
                out->containerInstances[index] == handle) {
                return index;
            }
        }
        return UINT32_MAX;
    };
    const auto prepareNested = [&](harken::PlayableInstanceHandle parent,
                                   std::uint32_t ordinal,
                                   harken::PlayableKind kind,
                                   const harken::PlayableRefV1& content,
                                   std::uint32_t* outIndex) noexcept {
        if (outIndex == nullptr) return false;
        const std::uint32_t existing = findNested(parent, ordinal, kind);
        if (existing != UINT32_MAX) {
            *outIndex = existing;
            return true;
        }
        if (out->nestedCount >= out->nestedInstances.size() ||
            out->nestedCount >= out->nestedParents.size() ||
            out->nestedCount >= out->nestedOrdinals.size() ||
            out->nestedCount >= out->nestedKinds.size()) {
            return false;
        }
        const std::uint32_t index = out->nestedCount;
        if (!engine.playableInstances.PrepareAcquire(
                kind, parent, &out->nestedInstances[index])) {
            return false;
        }
        out->nestedParents[index] = parent;
        ObservePreparedContent(engine, out->nestedInstances[index], MonitorContentFor(world, content));
        out->nestedOrdinals[index] = ordinal;
        out->nestedKinds[index] = kind;
        ++out->nestedCount;
        *outIndex = index;
        return true;
    };
    const auto setActiveChild = [&](std::uint32_t containerIndex,
                                    harken::PlayableInstanceHandle child)
        noexcept {
        if (containerIndex >= out->containerCount || child == 0) return false;
        if (out->containerPrograms[containerIndex] != nullptr &&
            out->containerPrograms[containerIndex]->mode == harken::ContainerModeV1::VariableControl) return true;
        auto& active = out->containerActiveChildren[containerIndex];
        if (active == 0) {
            active = child;
            return true;
        }
        return active == child;
    };
    const auto prepareNestedVariableControl =
        [&](harken::PlayableInstanceHandle owner,
            std::uint64_t ownerEpoch,
            const harken::ContainerProgramViewV3* nestedProgram,
            std::uint32_t selectedOrdinal, harken::BankVersionToken ownBank) noexcept {
            if (nestedProgram == nullptr ||
                nestedProgram->mode !=
                    harken::ContainerModeV1::VariableControl) {
                return true;
            }
            for (std::uint32_t index = 0; index < out->nestedVariableControlCount; ++index) {
                const auto* existing = engine.ResolvePlayableService(out->nestedServices[index]);
                if (existing != nullptr && existing->ownerInstance == owner && existing->ownerEpoch == ownerEpoch)
                    return existing->root.stableId == nestedProgram->containerStableId;
            }
            if (!ownBank.Valid() ||
                out->nestedVariableControlCount >=
                    out->nestedVariableControlInstances.size()) {
                return false;
            }
            harken::VariableControlInstanceCreateRequest create{};
            if constexpr (std::is_same_v<WorldView,
                                          harken::PackPlaybackView>) {
                create.world = world.CompositeGeneration();
            } else {
                create.world = world.generation;
            }
            create.rootInstance = owner;
            create.containerStableId = nestedProgram->containerStableId;
            create.programSemanticFingerprint =
                nestedProgram->programSemanticFingerprint;
            const std::uint32_t index =
                out->nestedVariableControlCount;
            auto& prepared =
                out->nestedVariableControlInstances[index];
            if (engine.PrepareVariableControlInstance(parentService, create, &prepared) !=
                harken::VariableControlInstanceStatus::Ok) {
                return false;
            }
            harken::DecisionReserveRequest request{};
            request.world = create.world;
            request.transport = engine.timelinePool.Epoch();
            request.expectedContinuationGeneration = ownerEpoch;
            request.sliceCount = 1;
            auto& decision = out->nestedVariableControlDecisions[index];
            if (ownerEpoch == 0 ||
                !engine.decisions.PrepareReservation(request, &decision)) {
                (void)engine.variableControlInstances.CancelPreparedAcquire(
                    &prepared);
                return false;
            }
            const auto side = nestedProgram->discreteRowCount != 0
                ? harken::VariableControlSide::Discrete
                : harken::VariableControlSide::Continuous;
            out->nestedVariableControlDecisionContinuous[index] =
                side == harken::VariableControlSide::Continuous;
            out->nestedVariableControlBanks[index] = ownBank;
            if (engine.variableControlInstances.PrepareSide(
                    prepared.Token(), side, decision.Token(), ownBank) !=
                harken::VariableControlInstanceStatus::Ok) {
                (void)engine.decisions.CancelPreparedReservation(&decision);
                (void)engine.variableControlInstances.CancelPreparedAcquire(
                    &prepared);
                return false;
            }
            out->nestedVariableControlSelectedChildOrdinals[index] =
                selectedOrdinal;
            out->nestedVariableControlContinuationOrdinals[index] = 0;
            auto* service = PrepareNestedPlayableService(engine, parentService,
                owner, ownerEpoch, *nestedProgram);
            if (service == nullptr) {
                (void)engine.decisions.CancelPreparedReservation(&decision);
                (void)engine.variableControlInstances.CancelPreparedAcquire(&prepared);
                return false;
            }
            service->variableControlInstance = prepared.Token();
            if (side == harken::VariableControlSide::Continuous) {
                service->variableControlContinuousDecision = decision.Token();
                service->variableControlContinuousBank = ownBank;
            } else {
                service->variableControlDiscreteDecision = decision.Token();
                service->variableControlDiscreteBank = ownBank;
            }
            out->nestedServices[index] = PlayableServiceReference(*service);
            ++out->nestedVariableControlCount;
            if (!engine.PrepareVariableControlChildWeights(*service,
                    CountVariableControlContinuousChildren(*nestedProgram))) return false;
            if (nestedProgram->discreteRowCount != 0 && nestedProgram->continuousRowCount != 0) {
                auto& continuous = out->nestedContinuousDecisions[index];
                if (!engine.decisions.PrepareReservation(request, &continuous) ||
                    engine.variableControlInstances.PrepareSide(prepared.Token(),
                        harken::VariableControlSide::Continuous, continuous.Token(), ownBank) !=
                        harken::VariableControlInstanceStatus::Ok) {
                    return false;
                }
                service->variableControlContinuousDecision = continuous.Token();
                service->variableControlContinuousBank = ownBank;
            }
            return true;
        };
    const auto prepareContainerService = [&](std::uint32_t index,
        harken::EnginePlayableServiceRow& parent, std::uint64_t epoch) noexcept {
        if (index >= out->containerServices.size()) return false;
        const auto* program = out->containerPrograms[index];
        const auto owner = out->containerInstances[index];
        harken::EnginePlayableServiceRow* service = nullptr;
        for (std::uint32_t control = 0; control < out->nestedVariableControlCount; ++control) {
            auto* candidate = engine.ResolvePlayableService(out->nestedServices[control]);
            if (candidate != nullptr && candidate->ownerInstance == owner) service = candidate;
        }
        if (service == nullptr) service = PrepareNestedPlayableService(engine, parent, owner, epoch, *program);
        if (service == nullptr) return false;
        out->containerServices[index] = PlayableServiceReference(*service);
        service->parentService = PlayableServiceReference(parent);
        if (program->mode != harken::ContainerModeV1::VariableControl) service->root = parentService.root;
        service->containerLoopAuthorityKind = parentService.containerLoopAuthorityKind;
        service->ContainerLoopWorld() = parentService.ContainerLoopWorld();
        service->ordinaryLifecycleOwned = program->mode != harken::ContainerModeV1::VariableControl;
        if (&parent != &parentService && !parent.variableControlInstance.Valid())
            parent.frontierChildService = PlayableServiceReference(*service);
        if (program->mode == harken::ContainerModeV1::SequenceQueue ||
            program->mode == harken::ContainerModeV1::RandomQueue) {
            QueueRootPlan plan{};
            const auto fingerprint = [&]() {
                if constexpr (std::is_same_v<WorldView, harken::PackPlaybackView>)
                    return world.WorldSemanticFingerprint();
                else return world.identity.runtimeSemanticFingerprint;
            }();
            const QueueRootPlanRequest request{parentService.Invocation().worldGeneration, fingerprint,
                parentService.root.stableId, parentService.variableControlEmitter,
                out->selectionTicket, out->selectionTicket};
            if (PrepareSharedQueueRootPlan(engine, *program, request, &plan) != QueueRootPlanStatus::Ok ||
                !PrepareQueueInstanceOwner(engine, out->containerQueues[index], *service, *program,
                    plan.frontier.initial, plan.frontier.resetInitial,
                    plan.randomSeed,
                    plan.frontier.status == harken::QueueSequenceStepStatus::Successor)) return false;
        }
        return true;
    };
    const auto* rootProgram = resolve(desired.playable);
    if (rootProgram == nullptr || out->containerCount >=
                                      out->containerRows.size() ||
        !engine.containerPlayback.Prepare(engine.playableInstances, incomingRoot.Handle(), incomingRoot.ScheduleEpoch(),
            rootProgram->containerStableId,
            rootProgram->programSemanticFingerprint,
            static_cast<std::uint8_t>(rootProgram->mode),
            loopLimit(rootProgram->containerStableId),
            &out->containerRows[out->containerCount])) {
        return false;
    }
    out->containerInstances[out->containerCount] = incomingRoot.Handle();
    out->containerActiveChildren[out->containerCount] = 0;
    out->containerPrograms[out->containerCount] = rootProgram;
    if (out->queueProgram == rootProgram) {
        out->queueOwnerContainerIndex = out->containerCount;
    }
    const std::uint32_t rootContainerIndex = out->containerCount;
    ++out->containerCount;
    if (rootProgram->mode == harken::ContainerModeV1::VariableControl) {
        auto ownBank = bank;
        for (std::uint32_t index = 0; index < out->frontierPolicyCount; ++index) {
            const auto& node = out->storage.frontierPolicies[index];
            if (node.parentIndex == UINT32_MAX && node.occurrenceOrdinal == desired.stableChildOrdinal &&
                node.controlBank.Valid()) ownBank = node.controlBank;
        }
        const std::uint32_t selectedOrdinal =
            schedule.leafCount != 0 &&
                    schedule.leaves[0].selectionCount > 1u
                ? schedule.leaves[0].selectedOrdinals[1]
                : 0u;
        if (!prepareNestedVariableControl(
                incomingRoot.Handle(), incomingRoot.ScheduleEpoch(),
                rootProgram, selectedOrdinal, ownBank)) {
            return false;
        }
    }
    if (!prepareContainerService(rootContainerIndex, parentService, incomingRoot.ScheduleEpoch())) {
        return false;
    }

    // The selected graph also contains controllers with no selected Sound.
    // Prepare its Container owners before walking the materialized leaf paths.
    for (std::uint32_t policyIndex = 0; policyIndex < out->frontierPolicyCount; ++policyIndex) {
        auto& node = out->storage.frontierPolicies[policyIndex];
        if (node.authored.kind != harken::PlayableKindV1::Container) continue;
        std::uint32_t containerIndex = UINT32_MAX;
        if (node.parentIndex == UINT32_MAX) {
            if (node.occurrenceOrdinal != desired.stableChildOrdinal) continue;
            node.instance = incomingRoot.Handle();
            node.instanceEpoch = incomingRoot.ScheduleEpoch();
            containerIndex = rootContainerIndex;
        } else {
            if (node.parentIndex >= policyIndex) return false;
            auto& parentNode = out->storage.frontierPolicies[node.parentIndex];
            const auto parentIndex = findContainer(parentNode.instance);
            if (parentIndex == UINT32_MAX) continue;
            std::uint32_t nestedIndex = UINT32_MAX;
            if (!prepareNested(parentNode.instance, node.occurrenceOrdinal,
                    harken::PlayableKind::Container, node.authored, &nestedIndex)) return false;
            node.instance = out->nestedInstances[nestedIndex].Handle();
            node.instanceEpoch = out->nestedInstances[nestedIndex].ScheduleEpoch();
            containerIndex = findContainer(node.instance);
            if (containerIndex == UINT32_MAX) {
                const auto* nestedProgram = resolve(node.authored);
                if (nestedProgram == nullptr ||
                    out->containerCount >= out->containerRows.size()) {
                    return false;
                }
                containerIndex = out->containerCount;
                if (!engine.containerPlayback.Prepare(engine.playableInstances,
                        node.instance, node.instanceEpoch,
                        nestedProgram->containerStableId,
                        nestedProgram->programSemanticFingerprint,
                        static_cast<std::uint8_t>(nestedProgram->mode),
                        loopLimit(nestedProgram->containerStableId),
                        &out->containerRows[containerIndex])) {
                    return false;
                }
                out->containerInstances[containerIndex] = node.instance;
                out->containerActiveChildren[containerIndex] = 0;
                out->containerPrograms[containerIndex] = nestedProgram;
                ++out->containerCount;
                if (!prepareNestedVariableControl(node.instance,
                        node.instanceEpoch, nestedProgram,
                        node.selectedOrdinal, node.controlBank)) {
                    return false;
                }
                auto* parent = engine.ResolvePlayableService(out->containerServices[parentIndex]);
                if (parent == nullptr || !prepareContainerService(containerIndex, *parent, node.instanceEpoch)) return false;
            }
            if (!setActiveChild(parentIndex, node.instance)) return false;
        }
        node.service = out->containerServices[containerIndex];
        auto* service = engine.ResolvePlayableService(node.service);
        if (service == nullptr) return false;
        service->parentChildOrdinal = node.occurrenceOrdinal;
        if (!service->variableControlInstance.Valid() &&
            !SetNestedVariableControlPropertyPath(*service, parentService,
                out->storage.frontierPolicies, out->frontierPolicyCount, policyIndex, true)) return false;
        if (node.controlBank.Valid()) {
            service->root = node.authored;
            if (!SetNestedVariableControlPropertyPath(*service, parentService,
                    out->storage.frontierPolicies, out->frontierPolicyCount, policyIndex)) return false;
            bool hasSelectedMember = false;
            for (std::uint32_t child = policyIndex + 1u; child < out->frontierPolicyCount; ++child)
                hasSelectedMember = hasSelectedMember || out->storage.frontierPolicies[child].parentIndex == policyIndex;
            service->variableControlDiscreteSilent = !hasSelectedMember;
            {
                service->schedule.ownerInstance = node.instance;
                service->schedule.ownerInstanceScheduleEpoch = node.instanceEpoch;
                service->variableControlIndependentFrontier = true;
                if (parentService.frontierLifetimeEntry.Valid()) {
                    const auto& entry = parentService.frontierLifetimeEntry;
                    const auto sourceToken = parentService.frontierLifetimePin.Token();
                    const auto* activation = engine.decisions.ResolveFrontierActivation(entry.coordinator);
                    if (sourceToken.slot != entry.coordinator.slot || sourceToken.generation != entry.coordinator.generation ||
                        activation == nullptr || !(activation->Descriptor().entry == entry) ||
                        !engine.decisions.CloneFuturePin(parentService.frontierLifetimePin,
                            &service->frontierLifetimePin)) return false;
                    service->frontierLifetimeEntry = parentService.frontierLifetimeEntry;
                }
            }
        }
    }

    for (std::uint32_t leafIndex = 0; leafIndex < schedule.leafCount;
         ++leafIndex) {
        const auto& leaf = schedule.leaves[leafIndex];
        const std::uint32_t leafSlot = leafPreparedOffset + leafIndex;
        if (leaf.selectionCount < 2u ||
            leaf.selectedOrdinals[0] != desired.stableChildOrdinal ||
            leafPrepared[leafSlot].Valid()) {
            return false;
        }
        const harken::ContainerProgramViewV3* currentProgram = rootProgram;
        harken::PlayableInstanceHandle parent = incomingRoot.Handle();
        std::uint32_t parentContainerIndex = rootContainerIndex;
        bool leafReady = false;
        harken::PlayableInstanceHandle terminalOwner = 0;
        std::uint64_t terminalOwnerEpoch = 0;
        for (std::uint32_t pathIndex = 1;
             pathIndex < leaf.selectionCount; ++pathIndex) {
            const auto* child = FindQueueChild(
                *currentProgram, leaf.selectedOrdinals[pathIndex]);
            if (child == nullptr) return false;
            const harken::PlayableKind childKind = kindOf(child->playable.kind);
            harken::PlayableInstanceHandle childHandle = 0;
            std::uint64_t childScheduleEpoch = 0;
            if (childKind != harken::PlayableKind::Sound) {
                std::uint32_t nestedIndex = UINT32_MAX;
                if (!prepareNested(parent, leaf.selectedOrdinals[pathIndex],
                                   childKind, child->playable, &nestedIndex)) {
                    return false;
                }
                childHandle = out->nestedInstances[nestedIndex].Handle();
                childScheduleEpoch =
                    out->nestedInstances[nestedIndex].ScheduleEpoch();
            }
            if (childKind == harken::PlayableKind::Container) {
                const auto* nestedProgram = resolve(child->playable);
                if (nestedProgram == nullptr) {
                    return false;
                }
                if (nestedProgram->mode == harken::ContainerModeV1::VariableControl) {
                    const std::uint32_t selectedOrdinal =
                        pathIndex + 1u < leaf.selectionCount
                            ? leaf.selectedOrdinals[pathIndex + 1u]
                            : 0u;
                    if (!prepareNestedVariableControl(
                            childHandle, childScheduleEpoch, nestedProgram,
                            selectedOrdinal, bank)) {
                        return false;
                    }
                }
                std::uint32_t nestedContainerIndex = findContainer(childHandle);
                if (nestedContainerIndex == UINT32_MAX) {
                    if (out->containerCount >= out->containerRows.size() ||
                        !engine.containerPlayback.Prepare(engine.playableInstances, childHandle,
                            childScheduleEpoch,
                            nestedProgram->containerStableId,
                            nestedProgram->programSemanticFingerprint,
                            static_cast<std::uint8_t>(nestedProgram->mode),
                            loopLimit(nestedProgram->containerStableId),
                            &out->containerRows[out->containerCount])) {
                        return false;
                    }
                    nestedContainerIndex = out->containerCount;
                    out->containerInstances[nestedContainerIndex] = childHandle;
                    out->containerActiveChildren[nestedContainerIndex] = 0;
                    out->containerPrograms[nestedContainerIndex] = nestedProgram;
                    ++out->containerCount;
                }
                if (!setActiveChild(parentContainerIndex, childHandle)) {
                    return false;
                }
                if (!out->containerServices[nestedContainerIndex].Valid()) {
                    auto* parentOwner = engine.ResolvePlayableService(out->containerServices[parentContainerIndex]);
                    if (parentOwner == nullptr ||
                        !prepareContainerService(nestedContainerIndex, *parentOwner, childScheduleEpoch)) return false;
                }
                parentContainerIndex = nestedContainerIndex;
                if (nestedProgram == out->queueProgram) {
                    out->queueOwnerContainerIndex = nestedContainerIndex;
                }
                currentProgram = nestedProgram;
                parent = childHandle;
                continue;
            }
            if (childKind == harken::PlayableKind::Track ||
                childKind == harken::PlayableKind::Segment) {
                if (!setActiveChild(parentContainerIndex, childHandle) ||
                    !engine.playableInstances.PrepareAcquire(
                        harken::PlayableKind::Sound, childHandle,
                        &leafPrepared[leafSlot])) {
                    return false;
                }
                terminalOwner = childHandle;
                terminalOwnerEpoch = childScheduleEpoch;
                leafReady = true;
            } else if (childKind == harken::PlayableKind::Sound) {
                if (pathIndex + 1u != leaf.selectionCount ||
                    !engine.playableInstances.PrepareAcquire(
                        harken::PlayableKind::Sound, parent,
                        &leafPrepared[leafSlot]) ||
                    !setActiveChild(parentContainerIndex,
                                    leafPrepared[leafSlot].Handle())) {
                    return false;
                }
                terminalOwner = leafPrepared[leafSlot].Handle();
                terminalOwnerEpoch = leafPrepared[leafSlot].ScheduleEpoch();
                leafReady = true;
            }
            break;
        }
        if (!leafReady) return false;
        ObservePreparedContent(engine, leafPrepared[leafSlot], MonitorContentFor(world, leaf.leaf));
        if (leaf.frontierPolicyIndex < out->frontierPolicyCount) {
            auto& node = out->storage.frontierPolicies[leaf.frontierPolicyIndex];
            node.instance = terminalOwner;
            node.instanceEpoch = terminalOwnerEpoch;
        }
        auto* resource = engine.ResolvePlayableService(out->containerServices[parentContainerIndex]);
        if (resource == nullptr) return false;
        if (resource->ordinaryLifecycleOwned) resource->activeLeafInstance = leafPrepared[leafSlot].Handle();

    }
    for (std::uint32_t index = 0; index < out->frontierPolicyCount; ++index) {
        auto& node = out->storage.frontierPolicies[index];
        if (node.parentIndex == UINT32_MAX || node.parentIndex >= index ||
            (node.authored.kind != harken::PlayableKindV1::Track && node.authored.kind != harken::PlayableKindV1::Segment)) continue;
        const auto& parent = out->storage.frontierPolicies[node.parentIndex];
        const auto containerIndex = findContainer(parent.instance);
        if (containerIndex == UINT32_MAX) return false;
        MaterializedScheduleSet logical{};
        const auto status = [&]() noexcept {
            if constexpr (std::is_same_v<WorldView, harken::PackPlaybackView>)
                return MaterializeSchedule(world, node.authored, engine.config.mixRate.SampleRate(),
                    engine.config.maxKnownScheduleLeaves, harken::kSelectionPathNodeCapacity, &logical);
            else return MaterializeSchedule(world, node.authored, engine.config.mixRate.SampleRate(), &logical);
        }();
        if (status != ScheduleMaterializeStatus::Ok && status != ScheduleMaterializeStatus::ZeroWork) return false;
        const auto originalLeafCount = logical.leafCount;
        const auto clipStatus = BoundScheduleToNaturalClip(engine, parentService, onset, logical);
        if (clipStatus == harken::NaturalClipStartStatus::Invalid ||
            clipStatus == harken::NaturalClipStartStatus::Ended) return false;
        std::uint32_t actualLeafCount = 0;
        for (std::uint32_t leaf = 0; leaf < schedule.leafCount; ++leaf)
            actualLeafCount += schedule.leaves[leaf].frontierPolicyIndex == index;
        if (logical.leafCount != actualLeafCount) return false;
        const bool markerOnly = logical.leafCount == 0;
        if (markerOnly != (node.instance == 0)) return false;
        // Keep the selected Track/Segment policy and its real parent edge. Only
        // native Sound members are removed; empty clipped work ends at its marker.
        if (!markerOnly && originalLeafCount == logical.leafCount) continue;
        if (!logical.hasZeroWorkCompletion ||
            logical.zeroWorkCompletionOffsetFrames > UINT64_MAX - onset) return false;
        if (markerOnly) {
            std::uint32_t nestedIndex = UINT32_MAX;
            if (!prepareNested(parent.instance, node.occurrenceOrdinal, kindOf(node.authored.kind),
                    node.authored, &nestedIndex)) return false;
            node.instance = out->nestedInstances[nestedIndex].Handle();
            node.instanceEpoch = out->nestedInstances[nestedIndex].ScheduleEpoch();
        }
        node.parent = parent.instance;
        node.parentEpoch = parent.instanceEpoch;
        node.service = parent.service;
        if (!setActiveChild(containerIndex, node.instance)) return false;
        auto* service = engine.ResolvePlayableService(parent.service);
        if (service == nullptr) return false;
        const auto completionFrame = onset + logical.zeroWorkCompletionOffsetFrames;
        if (service->variableControlInstance.Valid()) {
            if (node.continuousMember) {
                if (service->variableControlContinuousLogicalCount >= service->variableControlContinuousLogicalOrdinals.size()) return false;
                const auto logicalIndex = service->variableControlContinuousLogicalCount++;
                service->variableControlContinuousLogicalOrdinals[logicalIndex] = node.occurrenceOrdinal;
                service->variableControlContinuousLogicalCompletionFrames[logicalIndex] = completionFrame;
            } else {
                service->variableControlDiscreteHasZeroWorkCompletion = true;
                service->variableControlDiscreteZeroWorkCompletionFrame = completionFrame;
            }
            RefreshVariableControlZeroWorkCompletion(*service);
        } else {
            if (markerOnly) service->activeLeafInstance = node.instance;
            service->hasZeroWorkCompletion = true;
            service->zeroWorkCompletionFrame = std::max(service->zeroWorkCompletionFrame, completionFrame);
            service->pendingFutureCount = std::max<std::uint32_t>(1u, service->pendingFutureCount);
            service->startFrame = onset;
            if (service->queueMode) {
                service->QueuePayload().queueCompletionFrame = completionFrame;
                service->queueDeferredNeedsFullPreparation = !service->queueNaturalEnd;
                auto& queue = out->containerQueues[containerIndex];
                auto& current = queue.current;
                current.active = true;
                harken::DecisionReserveRequest request{};
                request.world = service->Invocation().worldGeneration;
                request.transport = engine.timelinePool.Epoch();
                request.expectedContinuationGeneration = service->ownerEpoch;
                request.sliceCount = 1;
                if (!engine.decisions.PrepareReservation(request, &current.decision)) return false;
                service->QueueFiling().queueDecision = current.decision.Token();
                harken::OccurrenceKey key{};
                key.arrangingInstance = service->ownerInstance;
                key.clipId = node.authored.stableId;
                key.occurrenceOrdinal = node.occurrenceOrdinal;
                if (!engine.timelineOccurrences.PrepareAcquire(key, &current.occurrence)) return false;
                current.occurrencePrepared = true;
                service->QueuePayload().queueCurrentOccurrence = current.occurrence;
            } else if (markerOnly) {
                service->zeroWorkMarker = true;
                service->startFrame = completionFrame;
            }
        }
    }
    for (std::uint32_t index = 0; index < out->frontierPolicyCount; ++index) {
        const auto& node = out->storage.frontierPolicies[index];
        if (node.parentIndex == UINT32_MAX || node.parentIndex >= index || node.instance == 0) continue;
        const auto& parent = out->storage.frontierPolicies[node.parentIndex];
        if (!parent.controlBank.Valid()) continue;
        auto* controller = engine.ResolvePlayableService(parent.service);
        if (controller == nullptr) return false;
        bool registered = false;
        for (std::uint32_t child = 0; child < controller->variableControlChildCount; ++child)
            registered = registered || controller->variableControlChildInstances[child] == node.instance;
        if (registered) continue;
        if (controller->variableControlChildCount >= controller->variableControlChildInstances.size()) return false;
        const auto child = controller->variableControlChildCount++;
        controller->variableControlChildInstances[child] = node.instance;
        controller->variableControlChildEpochs[child] = node.instanceEpoch;
        controller->variableControlChildKinds[child] = kindOf(node.authored.kind);
        if (node.continuousMember) {
            const auto* controllerProgram = resolve(parent.authored);
            if (controllerProgram == nullptr || !AddVariableControlChildWeight(*controller,
                    node.occurrenceOrdinal, node.controlWeight, *controllerProgram, onset, parent.controlBank))
                return false;
        } else {
            controller->variableControlDiscreteCurrentChildOrdinal = node.occurrenceOrdinal;
        }
    }
    if (out->queueProgram != nullptr && out->queueSuccessorOrdinal != 0) {
        const std::uint32_t ownerIndex = out->queueOwnerContainerIndex;
        const auto* successor = FindQueueChild(
            *out->queueProgram, out->queueSuccessorOrdinal);
        if (ownerIndex == UINT32_MAX || successor == nullptr ||
            ownerIndex >= out->containerInstances.size() ||
            !engine.playableInstances.PrepareAcquire(
                kindOf(successor->playable.kind),
                out->containerInstances[ownerIndex], &out->queueSuccessor)) {
            return false;
        }
        out->queueSuccessorOwner = out->containerInstances[ownerIndex];
        ObservePreparedContent(engine, out->queueSuccessor, MonitorContentFor(world, successor->playable));
        out->queueSuccessorOwnerEpoch = engine.playableInstances.Classify(
            out->queueSuccessorOwner).scheduleEpoch;
    }
    return true;
}

template<class World>
harken::PlayableStartStatus CaptureScheduleLeafStart(
    harken::Engine& engine, const World& world,
    const harken::PlayableRefV1& root,
    const MaterializedScheduleLeaf& materialized,
    const harken::PackPartitionLease* leaseOrNull,
    harken::CapturedTimelineVoiceInstall* out) noexcept {
    if (out == nullptr || materialized.selectionCount == 0 ||
        (materialized.endOffsetFrames != UINT64_MAX &&
         materialized.endOffsetFrames < materialized.startOffsetFrames) ||
        engine.playablePropertyCutScratch.Resolve(
            world, root, materialized.selectedOrdinals.data(),
            materialized.selectionCount, materialized.pathTrackIds.data()) !=
            harken::ResolvedPlayablePropertyCutStatusV1::Ok)
        return harken::PlayableStartStatus::InvalidInput;
    const auto& cut = engine.playablePropertyCutScratch.View();
    if (!SamePlayableRef(cut.leaf, materialized.leaf))
        return harken::PlayableStartStatus::InvalidInput;
    harken::TimelineSemanticTarget target{};
    target.programSemanticFingerprint = root.expectedProgramSemanticFingerprint;
    target.subjectId = cut.leaf.stableId;
    target.occurrenceOrdinal = materialized.selectedOrdinals[materialized.selectionCount - 1u];
    const auto duration = materialized.endOffsetFrames == UINT64_MAX ? UINT64_MAX :
        materialized.endOffsetFrames - materialized.startOffsetFrames;
    return CaptureTimelineVoiceInstallFromCut(
        engine, cut, leaseOrNull, true, target, out, duration, materialized.sourceOutputOffsetFrames,
        materialized.pathTrackIds[materialized.selectionCount - 1u] != VnObjectId{});
}

template <typename WorldView>
harken::PlayableStartStatus CaptureVariableControlRetargetLeafStarts(
    harken::Engine& engine, const WorldView& world,
    const harken::EnginePlayableServiceRow& row,
    const harken::ContainerProgramViewV3& program,
    const MaterializedScheduleSet& schedule,
    std::span<harken::CapturedTimelineVoiceInstall> captures,
    std::uint64_t baseStartFrame) noexcept {
    if (captures.size() != schedule.leafCount)
        return harken::PlayableStartStatus::InvalidInput;
    for (std::uint32_t index = 0; index < schedule.leafCount; ++index) {
        PreparedScheduleLeafStart prepared{};
        const auto status = BuildVariableControlScheduleLeafStart(
            engine, world, row, schedule.leaves[index], &prepared);
        if (status != harken::PlayableStartStatus::Accepted) return status;
        if (prepared.startOffsetFrames > UINT64_MAX - baseStartFrame)
            return harken::PlayableStartStatus::InvalidInput;
        const auto clipStatus = LimitInheritedNaturalClipDuration(engine, &row, row.ownerInstance,
            baseStartFrame + prepared.startOffsetFrames, &prepared.voice.authoredDurationFrames);
        if (clipStatus == harken::NaturalClipStartStatus::Invalid ||
            clipStatus == harken::NaturalClipStartStatus::Ended)
            return harken::PlayableStartStatus::InvalidInput;
        prepared.voice.target.programSemanticFingerprint = program.programSemanticFingerprint;
        prepared.voice.target.subjectId = prepared.leaf.stableId;
        prepared.voice.target.occurrenceOrdinal = prepared.occurrenceOrdinal;
        const auto captured = CaptureTimelineVoiceInstall(prepared.voice, &captures[index]);
        if (captured != harken::PlayableStartStatus::Accepted) return captured;
    }
    return harken::PlayableStartStatus::Accepted;
}

template <typename Visitor>
bool VisitPreparedQueueFutureCommands(harken::Engine& engine,
    const harken::EngineActionPlayScratch& parent, Visitor&& visit) noexcept {
    const auto append = [&](const harken::EngineActionPlayScratch& future) noexcept {
        for (std::uint32_t index = 0; index < future.queueSuccessorVoiceStartCount; ++index) {
            const auto& prepared = future.queueSuccessorVoiceStarts[index];
            if (!harken::ValidatePreparedTimelineVoiceStartRoutingV1(engine, prepared)) return false;
            for (std::uint32_t i = 0; i < prepared.commandCount; ++i)
                if (!visit(prepared.commands[i])) return false;
        }
        for (std::uint32_t i = 0; i < future.queueSourceCommandCount; ++i)
            if (!visit(future.queueSourceCommands[i])) return false;
        return true;
    };
    if (!append(parent)) return false;
    const auto parentSlot = engine.actionPlayScratch.IndexOf(parent);
    for (std::uint32_t index = 0; index < parent.queueFutureAttemptCount; ++index) {
        const auto* future = FindFrontierAttempt(engine, parent.storage.queueFutureAttempts[index]);
        if (future == nullptr || !future->queueFutureExecution ||
            future->queueFutureParent.slot != parentSlot ||
            future->queueFutureParent.generation != parent.storage.generation || !append(*future)) return false;
    }
    return true;
}

template <typename WorldView>
bool PrepareScheduledQueueChildPath(harken::Engine& engine,
    harken::EngineActionPlayScratch& scratch, harken::EnginePlayableServiceRow& row,
    const WorldView& world, std::uint32_t ordinal,
    harken::PlayableRefV1& terminal, harken::PlayableInstanceHandle& parent,
    std::uint64_t& parentEpoch) noexcept {
    if (terminal.kind != harken::PlayableKindV1::Container) return true;
    PreparedFrontierPath path{};
    if (row.containerInstanceCount > row.containerInstances.size()) return false;
    const auto owner = std::find(row.containerInstances.begin(),
        row.containerInstances.begin() + row.containerInstanceCount, row.ownerInstance);
    if (owner == row.containerInstances.begin() + row.containerInstanceCount) return false;
    const auto prefix = static_cast<std::uint32_t>(owner - row.containerInstances.begin()) + 1u;
    if (prefix >= path.path.size() || prefix > row.selectionCount) return false;
    std::copy_n(row.selectionPath.begin(), prefix, path.path.begin());
    std::copy_n(row.selectedChildOrdinals.begin(), prefix, path.ordinals.begin());
    std::copy_n(row.containerInstances.begin(), prefix, path.containers.begin());
    path.path[prefix - 1u].childOrdinal = ordinal;
    path.ordinals[prefix - 1u] = ordinal;
    path.selectionCount = prefix;
    const auto child = terminal;
    harken::PlayableRefV1 staticTerminal{};
    if (!ResolveStaticQueueChildTerminal(world, child, &staticTerminal,
            static_cast<std::uint32_t>(path.path.size()) - prefix)) return false;
    auto& tree = scratch.playableTreeExecutor;
    for (std::uint32_t depth = 0; terminal.kind == harken::PlayableKindV1::Container; ++depth) {
        const auto* program = FindVariableControlNestedContainer(world, terminal);
        if (program == nullptr) return false;
        path.containers[prefix + depth] = parent;
        path.ordinals[prefix + depth] = program->children[0].stableChildOrdinal;
        path.path[prefix + depth] = MakeContainerSelectionPathNode(
            program->containerStableId, program->children[0].stableChildOrdinal);
        path.adoptedSelectionCount = prefix + depth + 1u;
        if (!tree.PrepareContainer(engine.playableInstances, engine.containerPlayback, parent,
                parentEpoch, program->containerStableId, program->programSemanticFingerprint,
                static_cast<std::uint8_t>(program->mode), 1)) return false;
        terminal = program->children[0].playable;
        const auto kind = terminal.kind == harken::PlayableKindV1::Sound ? harken::PlayableKind::Sound :
            terminal.kind == harken::PlayableKindV1::Track ? harken::PlayableKind::Track :
            terminal.kind == harken::PlayableKindV1::Segment ? harken::PlayableKind::Segment :
            harken::PlayableKind::Container;
        if (!tree.PrepareInstance(engine.playableInstances, kind, parent)) return false;
        const auto slot = tree.InstanceReservationCount() - 1u;
        parent = tree.PreparedInstanceHandle(slot);
        parentEpoch = tree.PreparedInstanceEpoch(slot);
        ObservePreparedContent(engine, tree, parent, MonitorContentFor(world, terminal));
    }
    // A standalone Queue binds these instances to its own program bank. Only a
    // parented Queue promotes members through a separate frontier service.
    if (!row.parentService.Valid()) return true;
    const auto authority = [&]() {
        if constexpr (std::is_same_v<WorldView, harken::PackPlaybackView>) return harken::PlayableExecutionAuthority::Pack(world);
        else return harken::PlayableExecutionAuthority::Current(world);
    }();
    const auto fingerprint = [&]() {
        if constexpr (std::is_same_v<WorldView, harken::PackPlaybackView>) return world.WorldSemanticFingerprint();
        else return world.identity.runtimeSemanticFingerprint;
    }();
    if (!PrepareFrontierContainerPath(engine, scratch, row, authority, world, child, row.ownerInstance,
            row.ownerEpoch, fingerprint, 0, row.ticket, row.QueuePayload().queueCompletionFrame, 0, path)) return false;
    auto* resource = engine.ResolvePlayableService(path.resourceService);
    if (resource == nullptr || resource == &row || !path.rootService.Valid()) return false;
    resource->activeLeafInstance = parent;
    scratch.frontierResourceService = path.resourceService;
    for (std::uint32_t index = 0; index < scratch.frontierServiceCount; ++index) {
        auto* service = engine.ResolvePlayableService(scratch.storage.frontierServices[index].service);
        if (service == nullptr) return false;
        service->phase = harken::EnginePlayableStartPhase::AwaitingArmAck;
        service->pendingFutureCount = 1;
        service->startFrame = row.QueuePayload().queueCompletionFrame;
    }
    return true;
}

template <typename PreparationIdentity>
bool PrepareInitialScheduleReadCuts(harken::Engine& engine,
    harken::EngineActionPlayScratch& root, const PreparationIdentity& issue) noexcept {
    return VisitInitialScheduleAttempts(engine, root, [&](auto& attempt) noexcept {
        auto& storage = attempt.storage;
        const bool nativeForest = attempt.initialNativeForestOwner.Valid();
        auto* forest = nativeForest ? ResolveInitialNativeQueueForest(engine, attempt) : nullptr;
        if (nativeForest && (forest == nullptr ||
            (root.initialNativeForestOwner.Valid() && forest != &root))) return false;
        if (!storage.initialVariableCut.Valid() || (!nativeForest && !OwnsScheduledSelectionReadCut(attempt))) return true;
        if (attempt.initialForestCancellationSealed) return false;
        if constexpr (std::is_same_v<PreparationIdentity, harken::LogicCommitCoordinator::PreparedIssue>) {
            if (!engine.logicCommits.IsOriginalPreparedIssueFor(issue)) return false;
        } else if (!issue.HasPreparation()) return false;

        if (storage.initialVariableService != &engine.variables) return false;
        // A signal-driven Queue can enter a Track or Segment directly. Its
        // continuation owns the read frame even when no container selection was made.
        auto frame = storage.initialSelection.executeFrame;
        if (!storage.initialSelection.BoundFor(storage.generation)) {
            const auto* successor = attempt.continuationScheduleChild.get();
            if (forest != &attempt || attempt.initialQueueSignalAdmission == nullptr || attempt.row == nullptr ||
                successor == nullptr || (successor->content.kind != harken::PlayableKindV1::Track &&
                successor->content.kind != harken::PlayableKindV1::Segment) ||
                attempt.continuationOrder.executeFrame != attempt.row->startFrame) return false;
            frame = attempt.continuationOrder.executeFrame;
        }
        // The VC factory has already prepared and published its own cut. Queue
        // and ordinary shared cuts remain capturing until their forest is complete.
        if (!attempt.variableControl && !engine.variables.PrepareActionReadCutSources(
                engine, storage.initialVariableCut, issue)) return false;
        return engine.variables.PublishReadCut(storage.initialVariableCut, frame) != harken::VariableReadCutStatus::Failed;
    });
}

template <typename WorldView>
bool PrepareInitialFrontierPathServices(harken::Engine& engine,
    harken::EngineActionPlayScratch& scratch, harken::EnginePlayableServiceRow& row,
    const harken::PlayableExecutionAuthority& authority, const WorldView& world,
    std::uint64_t worldFingerprint, std::uint64_t callerSeed,
    std::uint64_t ticket, std::uint64_t startFrame, QueueActionInitialization action = {}) noexcept {
    PreparedFrontierPath path{};
    path.path = row.selectionPath;
    path.ordinals = row.selectedChildOrdinals;
    path.containers = row.containerInstances;
    path.adoptedSelectionCount = row.containerInstanceCount;
    if (!PrepareFrontierContainerPath(engine, scratch, row, authority, world,
            row.root, 0, 0, worldFingerprint, callerSeed, ticket, startFrame, 0, path, false, action) ||
        (path.terminal.kind != harken::PlayableKindV1::Sound &&
         path.terminal.kind != harken::PlayableKindV1::Track &&
         path.terminal.kind != harken::PlayableKindV1::Segment) || !path.rootService.Valid()) return false;
    auto* resource = engine.ResolvePlayableService(path.resourceService);
    if (resource == nullptr) return false;
    resource->activeLeafInstance = row.activeLeafInstance;
    scratch.frontierInitialChild = path.rootService;
    scratch.frontierResourceService = path.resourceService;
    return true;
}

template <typename Visitor>
bool VisitNativeTransitionQueueResources(harken::Engine& engine,
    harken::EngineActionPlayScratch& root, Visitor&& visit) noexcept {
    return VisitInitialScheduleAttempts(engine, root, [&](auto& initial) noexcept {
        if (initial.queueFutureAttemptCount > initial.storage.queueFutureAttempts.size() ||
            !visit(initial)) return false;
        for (std::uint32_t i = 0; i < initial.queueFutureAttemptCount; ++i) {
            auto* future = FindFrontierAttempt(engine, initial.storage.queueFutureAttempts[i]);
            if (future == nullptr || !future->queueFutureExecution ||
                FindFrontierAttempt(engine, future->queueFutureParent) != &initial || !visit(*future)) return false;
        }
        return true;
    });
}

// Translates a set of primed resolved values into wire commands pushed
// into the already-admitted start batch: one command per non-tone target,
// one per touched physical tone section (the section command carries the
// full resolved tuple, so members beyond the first dedupe away). rampMs 0
// throughout — initial instantiation snaps (section 9.2).
template <typename Writer>
bool PushPrimedParamCommandsWith(
    harken::Engine& engine, VnVoiceHandle render,
    const harken::ParamSystem::PrimedValue* primed, std::uint32_t count,
    Writer& writer) {
    for (std::uint32_t i = 0; i < count; ++i) {
        if (primed[i].targetId == harken::kTargetVoiceVolume &&
            !harken::VoiceVolumeTargetConvertible(engine, render, primed[i].resolved)) {
            return false;
        }
    }
    std::uint8_t toneSectionsPushed = 0;
    for (std::uint32_t i = 0; i < count; ++i) {
        harken::ParamCommit commit;
        commit.handle = render;
        commit.targetId = primed[i].targetId;
        commit.resolved = primed[i].resolved;
        commit.pan2d = primed[i].pan2d;
        commit.rampMs = 0;
        const std::uint32_t toneSection =
            ToneSectionOfTarget(commit.targetId);
        if (toneSection < 4) {
            const std::uint8_t bit =
                static_cast<std::uint8_t>(1u << toneSection);
            if ((toneSectionsPushed & bit) != 0) {
                continue;
            }
            toneSectionsPushed |= bit;
        }
        harken::CommandRecord command;
        if (MakeParamCommand(engine, commit, &command)) {
            (void)writer.Push(command);
        }
    }
    return true;
}

// Evaluates a freshly started voice's bindings NOW and pushes the
// resolved initial targets into the already-admitted start batch
// (section 5.7 first-block correctness: a voice never renders a block
// with unbound initial values; initial instantiation snaps).
template <typename Writer>
bool PushPrimedInitialValuesWith(harken::Engine& engine, VnVoiceHandle render,
                                 Writer& writer,
                                 const harken::VariableReadCutReader* reader = nullptr,
                                 bool includeUnchanged = false,
                                 std::uint32_t initialTargetMask = 0) {
    float voiceDb = 0.0f;
    if (!engine.params.TryPeekResolvedVolume(
            render, &engine.emitters, &voiceDb, reader) ||
        !harken::VoiceVolumeTargetConvertible(engine, render, voiceDb)) {
        return false;
    }
    harken::ParamSystem::PrimedValue primed[harken::kBuiltinTargetCount];
    std::uint32_t count = 0;
    if (reader != nullptr) {
        if (!engine.params.TryPrimeVoiceBindings(render, *reader, primed,
                harken::kBuiltinTargetCount, &count, includeUnchanged, initialTargetMask)) return false;
    } else {
        count = engine.params.PrimeVoiceBindings(
            render, &engine.emitters, primed, harken::kBuiltinTargetCount, initialTargetMask);
    }
    return PushPrimedParamCommandsWith(engine, render, primed, count, writer);
}

// Books one replace verb's outcome — the counters and the log-ring record
// (asset class + id) every replace writes, success or refusal — and passes
// the result through so call sites stay one line.
template <typename AssetId>
VnResult NoteHotReload(harken::Engine& engine, VnResult result,
                       std::uint64_t assetClass,
                       AssetId assetId) noexcept {
    harken::LogRecord rec{};
    rec.arg0 = assetClass;
    if constexpr (std::is_same_v<AssetId, VnObjectId>) {
        rec.objectId = assetId;
        rec.projectId = engine.CurrentProjectId();
    } else {
        rec.arg1 = assetId;
    }
    if (result == VN_OK) {
        ++engine.hotReloadCount;
        rec.level = VN_LOG_INFO;
        rec.code = harken::kLogCodeHotReloadApplied;
        // A successful replace is the only moment the pinned total can
        // rise, so this is the single census point for its high water.
        try {
            const std::uint64_t pinned = PinnedGenerationCount(engine);
            if (pinned > engine.pinnedGenerationHighWater) {
                engine.pinnedGenerationHighWater = pinned;
            }
        } catch (...) {
            // High-water diagnostics are best-effort; a completed asset
            // replacement remains successful if the census lock fails.
        }
    } else {
        ++engine.hotReloadRefusedCount;
        rec.level = VN_LOG_WARN;
        rec.code = harken::kLogCodeHotReloadRefused;
    }
    engine.logicLogRing.Push(rec);
    return result;
}

template <typename LiveMatch, typename PendingMatch, typename ParkedMatch>
bool StopTargetSetTouchesGuardedVoice(harken::Engine& engine,
                                      LiveMatch&& liveMatch,
                                      PendingMatch&& pendingMatch,
                                      ParkedMatch&& parkedMatch) {
    bool blocked = false;
    engine.ledger.ForEachLive(
        [&](VnVoiceHandle render, std::uint32_t, std::uint64_t, bool) {
            if (blocked || !liveMatch(render)) {
                return;
            }
            harken::CompletionMutationBinding binding{};
            blocked =
                !engine.ledger.CaptureCompletionMutationForRender(render,
                                                                   &binding) ||
                CompletionMutationBindingBlocks(engine, binding);
        });
    for (const auto& rec : engine.pendingStarts) {
        if (blocked) break;
        const auto slot = engine.pendingStarts.IndexOf(rec);
        if (!rec.active || !pendingMatch(slot, rec)) {
            continue;
        }
        harken::CompletionMutationBinding binding{};
        blocked =
            !engine.ledger.CaptureCompletionMutationForSlot(slot, &binding) ||
            CompletionMutationBindingBlocks(engine, binding);
    }
    for (const auto& rec : engine.parkRecords) {
        if (blocked) break;
        const auto slot = engine.parkRecords.IndexOf(rec);
        if (!rec.active || !parkedMatch(slot, rec)) {
            continue;
        }
        harken::CompletionMutationBinding binding{};
        blocked =
            !engine.ledger.CaptureCompletionMutationForSlot(slot, &binding) ||
            CompletionMutationBindingBlocks(engine, binding);
    }
    return blocked;
}

template <typename World>
bool QueueTargetEntersControl(const World& world, harken::PlayableRefV1 target) noexcept {
    for (std::size_t depth = 0; depth < harken::kSelectionPathNodeCapacity; ++depth) {
        if (target.kind != harken::PlayableKindV1::Container) break;
        const auto* program = FindVariableControlNestedContainer(world, target);
        if (!program) break;
        if (program->mode == harken::ContainerModeV1::VariableControl) return true;
        if (program->childCount != 1 || !program->children) break;
        target = program->children[0].playable;
    }
    return false;
}

template <typename Operations>
bool PrepareContainerSingleLeaf(
    ContainerPreparationContext& context, Operations& operations,
    harken::EngineActionPlayScratch* scratch,
    const harken::PlayableRefV1& root,
    const std::uint32_t* selectedOrdinals,
    std::uint32_t selectionCount,
    harken::PlayableKind instanceKind,
    bool enablePendingImmediate = false,
    bool retainOriginalQueueCurrentSource = false,
    SingleLeafTree tree = SingleLeafTree::Prepare) noexcept {
    if (scratch == nullptr || context.engine == nullptr) {
        return false;
    }
    const bool reusePreparedTree = tree == SingleLeafTree::Reuse;
    const bool directQueueSource = context.directRoot && retainOriginalQueueCurrentSource;
    retainOriginalQueueCurrentSource = retainOriginalQueueCurrentSource && context.allowImmediateLane;
    const bool scheduleTargetFade = context.scheduleTargetFade != nullptr;
    const bool directScheduleLeaf = context.directRoot &&
        (instanceKind == harken::PlayableKind::Track || instanceKind == harken::PlayableKind::Segment || reusePreparedTree);
    harken::Engine& engine = *context.engine;
    const auto& planned = context.entry;
    harken::PlayableWorldViewV1 world{};
    if (!(scratch->packLeaseOwned || scratch->packLeaseBorrowed)) {
        world = context.world;
    }
    const auto cutStatus =
        (scratch->packLeaseOwned || scratch->packLeaseBorrowed)
            ? operations.ResolveProperties(
                  scratch->packPlaybackView, root, selectedOrdinals,
                  selectionCount)
            : operations.ResolveProperties(
                  world, root, selectedOrdinals, selectionCount);
    if (cutStatus !=
        harken::ResolvedPlayablePropertyCutStatusV1::Ok) {
        if ((scratch->packLeaseOwned || scratch->packLeaseBorrowed)) {
            (void)operations.ReleaseLease(scratch);
            context.result =
                cutStatus == harken::ResolvedPlayablePropertyCutStatusV1::Capacity
                    ? VN_NO_VOICE
                    : VN_BAD_PACK;
            return false;
        }
        context.result = cutStatus ==
                              harken::ResolvedPlayablePropertyCutStatusV1::
                                  Capacity
                          ? VN_NO_VOICE
                          : VN_BAD_CURRENT_WORLD;
        return false;
    }
    const auto& cut = engine.playablePropertyCutScratch.View();
    harken::TimelineSemanticTarget finalTarget{};
    finalTarget.programSemanticFingerprint = root.expectedProgramSemanticFingerprint;
    finalTarget.subjectId = cut.leaf.stableId;
    if (context.scheduleChild != nullptr)
        finalTarget.loopIteration = context.scheduleChild->loopIteration;
    finalTarget.occurrenceOrdinal = selectionCount != 0 ? selectedOrdinals[selectionCount - 1u]
        : directScheduleLeaf && !context.prefixOrdinals.empty() ? context.prefixOrdinals.back() : 0;
    harken::CapturedTimelineVoiceInstall capturedVoice;
    const harken::PackPartitionLease* voiceLease =
        (scratch->packLeaseOwned || scratch->packLeaseBorrowed)
            ? &scratch->packLease
            : (context.targetPackLease.leaseToken != 0 ? &context.targetPackLease
                                                    : nullptr);
    const harken::PlayableStartStatus voiceStatus = CaptureTimelineVoiceInstallFromCut(
        engine, cut, voiceLease, true, finalTarget, &capturedVoice,
        context.endFrame == UINT64_MAX ? UINT64_MAX :
            context.endFrame > context.startFrame ? context.endFrame - context.startFrame : 0,
        context.sourceOffsetFrames);
    if (voiceStatus != harken::PlayableStartStatus::Accepted) {
        if (context.directFailure != nullptr) *context.directFailure = voiceStatus;
        if ((scratch->packLeaseOwned || scratch->packLeaseBorrowed)) {
            (void)operations.ReleaseLease(scratch);
            context.result =
                voiceStatus == harken::PlayableStartStatus::MediaMismatch
                    ? VN_BAD_PACK
                    : MapImmediateActionPlayStatus(voiceStatus);
            return false;
        }
        context.result = MapImmediateActionPlayStatus(voiceStatus);
        return false;
    }
    const RetainedTimelineVoiceInstallBorrow voiceBorrow{&capturedVoice, nullptr};
    assert(voiceBorrow.Status() == VN_OK);
    const auto& voice = voiceBorrow.Input();

    if (context.directRoot && capturedVoice.Facts().streamed &&
        instanceKind == harken::PlayableKind::Container && !scratch->initialForestPublication) {
        const harken::ContainerProgramViewV3* initialProgram = nullptr;
        if (ResolveSharedContainerProgram(context.WorldAuthority(), world, root, &initialProgram) &&
            (initialProgram->mode == harken::ContainerModeV1::SequenceQueue ||
             initialProgram->mode == harken::ContainerModeV1::RandomQueue)) {
            // Keep the real Queue entry as the owner of its initial media wait.
            scratch->initialForestPublication = true;
            scratch->initialNativeForestOwner = {engine.actionPlayStorage.IndexOf(scratch->storage),
                scratch->storage.generation};
            scratch->initialReadCutOwner = scratch->initialNativeForestOwner;
            context.initialNativeForestOwner = scratch->initialNativeForestOwner;
            context.initialForestReadCutOwner = &scratch->storage;
        }
    }

    auto& preparedRoot = context.preparedScheduleRoot != nullptr ? *context.preparedScheduleRoot : scratch->instance;
    auto* row = engine.PrepareFreePlayableService(instanceKind != harken::PlayableKind::Sound || scheduleTargetFade);
    if (row == nullptr ||
        (reusePreparedTree ? !preparedRoot.Valid() :
            !operations.PrepareRoot(instanceKind, context.playbackRequest, context.emitterOrigin, *scratch))) {
        (void)operations.ReleaseLease(scratch);
        context.result = VN_NO_VOICE;
        return false;
    }
    harken::PlayableRootMetadata rootMetadata{};
    rootMetadata.projectId = (scratch->packLeaseOwned || scratch->packLeaseBorrowed)
        ? scratch->packPlaybackView.ProjectId() : world.identity.projectId;
    rootMetadata.definitionKind = instanceKind;
    rootMetadata.definitionStableId = root.stableId;
    rootMetadata.programSemanticFingerprint =
        root.expectedProgramSemanticFingerprint;
    rootMetadata.worldGeneration = (scratch->packLeaseOwned || scratch->packLeaseBorrowed)
        ? scratch->packLease.compositeGeneration : world.generation;
    rootMetadata.invocationEmitter = context.emitter;
    rootMetadata.actionFiring =
        context.actionFiring;
    rootMetadata.actionExecutionOrdinal = planned.executionOrdinal;
    if (!scratch->playableTreeExecutor.SetPreparedRootMetadata(
            engine.playableInstances, PreparedServiceMetadata(rootMetadata,
                engine.ResolvePlayableService(context.parentService)))) {
        CancelPlayableExecution(engine, scratch);
        (void)operations.ReleaseLease(scratch);
        context.result = VN_DEVICE_ERROR;
        return false;
    }
    ObservePreparedContent(engine, scratch->playableTreeExecutor, preparedRoot.Handle(),
        (scratch->packLeaseOwned || scratch->packLeaseBorrowed) ? MonitorContentFor(scratch->packPlaybackView, root)
                                : MonitorContentFor(world, root));

    if (directScheduleLeaf && !reusePreparedTree) {
        if (!scratch->playableTreeExecutor.PrepareInstance(engine.playableInstances,
                harken::PlayableKind::Sound, preparedRoot.Handle())) {
            (void)scratch->playableTreeExecutor.Cancel(engine.playableInstances);
            context.result = VN_NO_VOICE;
            return false;
        }
        ObservePreparedContent(engine, scratch->playableTreeExecutor,
            scratch->playableTreeExecutor.PreparedInstanceHandle(0), MonitorContentFor(world, cut.leaf));
    }

    // A direct Sound still owns its original, empty initial-selection domain.
    if (instanceKind == harken::PlayableKind::Sound &&
        !scratch->storage.initialSelection.BoundFor(scratch->storage.generation) &&
        !operations.BindSelection(*scratch, root,
            rootMetadata.worldGeneration,
            (scratch->packLeaseOwned || scratch->packLeaseBorrowed) ? scratch->packPlaybackView.WorldSemanticFingerprint() :
                world.identity.runtimeSemanticFingerprint)) {
        CancelPlayableExecution(engine, scratch);
        (void)operations.ReleaseLease(scratch);
        context.result = VN_REVISION_CONFLICT;
        return false;
    }

    // Materialize every authored Container edge in the executor transaction.
    // Schedule ownership remains on the public root; these instances and rows
    // provide the runtime parent topology used by lifecycle service.
    if (!reusePreparedTree && instanceKind == harken::PlayableKind::Container &&
        selectionCount != 0 && cut.leaf.kind == harken::PlayableKindV1::Sound) {
        const auto loopLimitFor = [&](VnObjectId stableId) noexcept {
            return (scratch->packLeaseOwned || scratch->packLeaseBorrowed)
                       ? ReadPlayableLoopCount(scratch->packPlaybackView,
                                                stableId)
                                             : ReadPlayableLoopCount(world, stableId);
        };
        const bool prepared = (scratch->packLeaseOwned || scratch->packLeaseBorrowed)
            ? PrepareSharedPlayableFrontier(
                  engine, scratch->playableTreeExecutor,
                  harken::PlayableExecutionAuthority::Pack(
                      scratch->packPlaybackView),
                  scratch->packPlaybackView, root, selectedOrdinals,
                  selectionCount, preparedRoot.Handle(),
                  preparedRoot.ScheduleEpoch(), loopLimitFor)
            : PrepareSharedPlayableFrontier(
                  engine, scratch->playableTreeExecutor,
                  context.WorldAuthority(), world,
                  root, selectedOrdinals, selectionCount,
                  preparedRoot.Handle(), preparedRoot.ScheduleEpoch(),
                  loopLimitFor);
        if (!prepared) {
            scratch->playableTreeExecutor.Cancel(engine.playableInstances);
            (void)operations.ReleaseLease(scratch);
            context.result = VN_NO_VOICE;
            return false;
        }
    }

    // Bind display provenance to the exact leased media, never the current registry by ID.
#if HARKEN_ENGINE_DEV
    if (voiceLease != nullptr && voiceLease->leaseToken != 0 && !voice.facts->streamed &&
        (scratch->packLeaseOwned || scratch->packLeaseBorrowed) && selectionCount <= 1 &&
        cut.root.kind == root.kind && cut.root.stableId == root.stableId &&
        cut.root.expectedProgramSemanticFingerprint == root.expectedProgramSemanticFingerprint) {
        harken::MonitorPlayableProvenance provenance{};
        provenance.rootPlayableId = root.stableId;
        provenance.rootProgramFingerprint = root.expectedProgramSemanticFingerprint;
        provenance.childOrdinal = UINT32_MAX;
        const harken::ResolvedPlayablePathRowV1* occurrence = nullptr;
        std::uint32_t occurrenceCount = 0;
        for (std::uint32_t i = 0; i < cut.pathCount; ++i) {
            if (cut.path[i].rowKind == harken::ResolvedPlayablePathRowKindV1::Occurrence) {
                occurrence = &cut.path[i];
                ++occurrenceCount;
            }
        }
        bool supported = instanceKind == harken::PlayableKind::Sound && selectionCount == 0 &&
            occurrenceCount == 0 && cut.leaf.kind == harken::PlayableKindV1::Sound;
        auto instance = preparedRoot.Handle();
        if (instanceKind == harken::PlayableKind::Container && selectionCount == 1) {
            const auto program = scratch->packPlaybackView.ResolveContainer(root.stableId, root.expectedProgramSemanticFingerprint);
            supported = program != nullptr && program->mode == harken::ContainerModeV1::Random &&
                occurrenceCount == 1 && occurrence != nullptr &&
                occurrence->contentPropertyKind == harken::playableproperties::ContentPropertyKindV1::Container &&
                occurrence->stableId == root.stableId &&
                occurrence->stableOccurrenceOrdinal == selectedOrdinals[0] &&
                cut.leaf.kind == harken::PlayableKindV1::Sound;
            if (supported) {
                provenance.childOrdinal = selectedOrdinals[0];
                provenance.occurrenceFingerprint = occurrence->programSemanticFingerprint;
                instance = scratch->playableTreeExecutor.PreparedInstanceHandle(0);
            }
        }
        harken::PCMView media{};
        bool checksumKnown = false;
        if (supported && engine.packs.LookupExactClosure(voiceLease->resourceClosureToken,
                cut.leaf.stableId, engine.registry, &media, &provenance.mediaChecksum, &checksumKnown) == VN_OK &&
            checksumKnown && media.contentRevision == voice.facts->capturedMedia.contentRevision &&
            media.frames == voice.facts->capturedMedia.frames && media.sampleRate == voice.facts->capturedMedia.sampleRate &&
            media.channelCount == voice.facts->capturedMedia.channelCount) {
            provenance.knownFlags = harken::monitor::kPlayableProvenanceKnown;
            (void)scratch->playableTreeExecutor.SetPreparedProvenance(engine.playableInstances, instance, provenance);
        }
    }
#endif

    const std::uint64_t startFrame =
        context.startFrame;
    const bool hasRelativeSoundMember = context.hasRelativeSoundMember;
    const bool mixedSoundTiming = instanceKind == harken::PlayableKind::Sound &&
        context.playCount > 1u && hasRelativeSoundMember;
    // Ordinary leaf batches share placement after all source acknowledgements.
    // Queue and variable-control cohorts retain their own publication owners.
    bool pendingImmediateEntry =
        context.allowImmediateLane && enablePendingImmediate &&
        (instanceKind == harken::PlayableKind::Sound ||
         (instanceKind == harken::PlayableKind::Container &&
          (context.playCount == 1u || context.initialSoundSequenceQueueRoute ||
           context.relativeSoundTreeBatch))) &&
        context.playCount != 0 &&
        ((context.stopCount == 0 && context.variableWriteCount == 0) ||
         (instanceKind == harken::PlayableKind::Sound && context.originalPlainSoundRoute)) &&
        (context.deferredCount == 0 || context.relativeSoundTreeBatch) &&
        context.selectionResetCount == 0 && context.queueResetCount == 0 &&
        context.queueReplacementCount == 0 &&
        (planned.deferredFrame == 0 || mixedSoundTiming) && !planned.deferred &&
        !context.materializingDeferred;
    if (pendingImmediateEntry && !context.initialSoundSequenceQueueRoute &&
        (!context.relativeSoundTreeBatch || planned.deferredFrame != 0)) {
        pendingImmediateEntry = instanceKind == harken::PlayableKind::Container
            ? context.containerBatchCompatible
            : mixedSoundTiming ? context.mixedSoundBatchCompatible : context.soundBatchCompatible;
    }
    const harken::LogicCommitSequence currentSequence =
        engine.logicCommits.Current();
    if (currentSequence == UINT64_MAX) {
        (void)scratch->playableTreeExecutor.Cancel(
            engine.playableInstances);
        (void)operations.ReleaseLease(scratch);
        context.result = VN_RUNTIME_RECREATE_REQUIRED;
        return false;
    }
    const harken::LogicCommitSequence provisionalSequence =
        operations.CommitSequence(currentSequence);

    const bool retainOrdinaryVariables = pendingImmediateEntry &&
        scratch->storage.initialSelection.preparation.mode == harken::EngineSelectionPreparationMode::PendingInitial;
    ScopedActionVariableReadCut initialVariables{engine.variables};
    const bool captureVariables = !context.directRoot && (!voice.bindings.empty() || retainOrdinaryVariables) &&
        (!retainOriginalQueueCurrentSource || pendingImmediateEntry) &&
        (context.originalSingleIssue.Valid() || context.deferredChildIdentity.HasPreparation() || context.claimedResetOrder.Valid());
    if (captureVariables) {
        const bool captured = context.initialForestReadCutOwner != nullptr
            ? BorrowInitialForestReadCut(context, initialVariables)
            : context.claimedResetOrder.Valid()
            ? engine.variables.CaptureReadCut(context.emitter, context.ReadFrame(startFrame),
                context.claimedResetOrder.Sequence(), planned.executionOrdinal, &initialVariables.ref)
            : context.deferredParentFiring != 0
            ? engine.variables.CaptureActionReadCut(engine, context.emitter, context.ReadFrame(startFrame),
                context.deferredChildIdentity, planned.executionOrdinal, &initialVariables.ref, pendingImmediateEntry)
            : engine.variables.CaptureActionReadCut(context.emitter, context.ReadFrame(startFrame),
                context.originalSingleIssue, planned.executionOrdinal, &initialVariables.ref, pendingImmediateEntry);
        if (captured && context.initialForestReadCutOwner != nullptr)
            scratch->initialReadCutOwner = {engine.actionPlayStorage.IndexOf(*context.initialForestReadCutOwner),
                context.initialForestReadCutOwner->generation};
        bool inputsReady = captured;
        const auto reader = engine.variables.ReadCutReader(initialVariables.ref);
        for (std::size_t index = 0; inputsReady && index < voice.bindings.size(); ++index) {
            float value = 0.0f;
            inputsReady = reader.Read(voice.bindings[index].variableId, &value) !=
                harken::VariableReadCutValueStatus::Failed;
        }
        const bool sourcesReady = inputsReady && (context.initialForestReadCutOwner != nullptr ||
            (context.claimedResetOrder.Valid()
                ? engine.variables.PrepareReadCutSources(engine, initialVariables.ref)
                : context.deferredParentFiring != 0
                ? engine.variables.PrepareActionReadCutSources(engine, initialVariables.ref, context.deferredChildIdentity)
                : engine.variables.PrepareActionReadCutSources(engine, initialVariables.ref, context.originalSingleIssue)));
        if (!sourcesReady) {
            (void)scratch->playableTreeExecutor.Cancel(engine.playableInstances);
            (void)operations.ReleaseLease(scratch);
            context.result = VN_BACKPRESSURE;
            return false;
        }
    }

    if (!operations.PrepareService(engine, *row, preparedRoot.Handle(),
                                  preparedRoot.ScheduleEpoch(), nullptr, nullptr, &scratch->storage, nullptr,
                                  instanceKind != harken::PlayableKind::Sound || scheduleTargetFade)) {
        (void)scratch->playableTreeExecutor.Cancel(engine.playableInstances);
        (void)operations.ReleaseLease(scratch);
        context.result = VN_NO_VOICE;
        return false;
    }
    scratch->authorityOwnerContext.service = row;
    scratch->row = row;
    row->actionPrepared = true;
    row->scheduleSourceCohort = context.scheduleSourceCohort;
    row->scheduleCohortSource = context.fixedGroupSource;
    if (context.fixedGroupSource != nullptr) {
        try { context.fixedGroupSource->retention = std::make_unique<harken::EngineScheduleSourceRetention>(); }
        catch (const std::bad_alloc&) { harken::detail::RecordCurrentLogicAllocFailure(harken::detail::LogicAllocSite::EngineStorage); context.result = VN_BACKPRESSURE; return false; }
        if (!engine.originalPlayableServiceLifetimeHolders[row->identity.slot].Borrow(
                &context.fixedGroupSource->retention->service)) return false;
    }
    row->rootInstance = preparedRoot.Handle();
    row->Invocation().scheduleCallerSeed = context.callerSeed;
    row->Invocation().playbackRequest = context.playbackRequest;
    row->Invocation().emitterOrigin = context.emitterOrigin;
    row->Invocation().invocationEmitter = context.emitter;
    row->Invocation().actionFiring =
        context.actionFiring;
    if (!row->parentService.Valid())
        row->Invocation().actionExecutionOrdinal = planned.executionOrdinal;
    row->ticket = provisionalSequence;
    row->Invocation().projectId = rootMetadata.projectId;
    row->Invocation().worldGeneration =
        (scratch->packLeaseOwned || scratch->packLeaseBorrowed) ? scratch->packLease.compositeGeneration
                                : world.generation;
    row->root = root;
    if (instanceKind == harken::PlayableKind::Container) {
        row->containerLoopAuthorityKind = (scratch->packLeaseOwned || scratch->packLeaseBorrowed)
            ? harken::PlayableExecutionAuthorityKind::Pack : context.worldAuthority;
        row->ContainerLoopWorld() = world;
    }
    row->leaf = cut.leaf;
    if (instanceKind == harken::PlayableKind::Sound && (context.directRoot || context.parentService.Valid()))
        row->activeLeafInstance = row->rootInstance;
    row->usesCapturedVoice = true;
    row->capturedVoice = std::move(capturedVoice);
    row->startFrame = startFrame;
    const harken::ContainerProgramViewV3* directContainer = nullptr;
    const bool directOrdinaryStream = context.directRoot &&
        instanceKind == harken::PlayableKind::Container && row->capturedVoice.Facts().streamed &&
        !(scratch->packLeaseOwned || scratch->packLeaseBorrowed) &&
        ResolveSharedContainerProgram(context.WorldAuthority(), world, root, &directContainer) &&
        (directContainer->mode == harken::ContainerModeV1::Random ||
         directContainer->mode == harken::ContainerModeV1::Sequence);
    row->pendingDirectStartBinding = (context.mixedBlendStarts && !pendingImmediateEntry) || (context.directRoot &&
        (instanceKind != harken::PlayableKind::Container || directOrdinaryStream));
    row->pendingDirectEntryFrame = row->pendingDirectStartBinding ? startFrame : 0;
    row->pendingImmediateEntry = pendingImmediateEntry;
    SetPendingImmediateEntryWork(engine, *row, pendingImmediateEntry || row->queueTimingPending);
    if (pendingImmediateEntry) {
        row->pendingImmediateTimeDomain = planned.deferredFrame == 0
            ? harken::ImmediateLaneTimeDomain::RelativeToAnchor
            : harken::ImmediateLaneTimeDomain::FixedAbsoluteFrame;
        row->pendingImmediateFixedEntryFrame = planned.deferredFrame;
        row->queueInitialCohortEntryFrame = startFrame;
        engine.SetPlayableServiceCohortRoot(*row, row->Invocation().actionFiring);
    }
    if (scratch->initialForestPublication && instanceKind == harken::PlayableKind::Container) {
        const auto authority = (scratch->packLeaseOwned || scratch->packLeaseBorrowed)
            ? harken::PlayableExecutionAuthority::Pack(scratch->packPlaybackView)
            : context.WorldAuthority();
        const harken::ContainerProgramViewV3* nativeProgram = nullptr;
        const bool resolved = (scratch->packLeaseOwned || scratch->packLeaseBorrowed)
            ? ResolveSharedContainerProgram(authority, scratch->packPlaybackView, root, &nativeProgram)
            : ResolveSharedContainerProgram(authority, world, root, &nativeProgram);
        if (!resolved || nativeProgram == nullptr ||
            ((nativeProgram->mode == harken::ContainerModeV1::SequenceQueue ||
              nativeProgram->mode == harken::ContainerModeV1::RandomQueue) &&
             !ReserveInitialSourceAdmission(engine, *scratch, *row, context.startFrame))) {
            context.result = VN_BACKPRESSURE;
            (void)operations.Release(scratch);
            return false;
        }
    }
    harken::EnginePlayableServiceRow* frontierChild = nullptr;
    if (instanceKind == harken::PlayableKind::Container && selectionCount > 1u) {
        const auto authority = (scratch->packLeaseOwned || scratch->packLeaseBorrowed)
            ? harken::PlayableExecutionAuthority::Pack(scratch->packPlaybackView)
            : context.WorldAuthority();
        const harken::ContainerProgramViewV3* rootProgram = nullptr;
        const harken::ContainerChildProgramViewV2* firstChild = nullptr;
        const bool resolved = (scratch->packLeaseOwned || scratch->packLeaseBorrowed)
            ? ResolveSharedContainerStep(authority, scratch->packPlaybackView, root, selectedOrdinals[0], &rootProgram, &firstChild, nullptr, nullptr)
            : ResolveSharedContainerStep(authority, world, root, selectedOrdinals[0], &rootProgram, &firstChild, nullptr, nullptr);
        if (resolved && firstChild != nullptr && rootProgram != nullptr &&
            (rootProgram->mode == harken::ContainerModeV1::SequenceQueue ||
             rootProgram->mode == harken::ContainerModeV1::RandomQueue ||
             rootProgram->mode == harken::ContainerModeV1::Sequence ||
             rootProgram->mode == harken::ContainerModeV1::Random)) {
            const harken::ContainerProgramViewV3* childProgram = nullptr;
            const bool childResolved = (scratch->packLeaseOwned || scratch->packLeaseBorrowed)
                ? ResolveSharedContainerProgram(authority, scratch->packPlaybackView, firstChild->playable, &childProgram)
                : ResolveSharedContainerProgram(authority, world, firstChild->playable, &childProgram);
            const bool parentQueue = rootProgram->mode == harken::ContainerModeV1::SequenceQueue ||
                rootProgram->mode == harken::ContainerModeV1::RandomQueue;
            const bool childQueue = childProgram != nullptr &&
                (childProgram->mode == harken::ContainerModeV1::SequenceQueue ||
                 childProgram->mode == harken::ContainerModeV1::RandomQueue);
            if (childResolved && childProgram != nullptr &&
                (childQueue || childProgram->mode == harken::ContainerModeV1::Sequence ||
                 childProgram->mode == harken::ContainerModeV1::Random)) {
                row->selectionCount = selectionCount;
                row->containerInstanceCount = selectionCount;
                row->activeLeafInstance = scratch->playableTreeExecutor.PreparedInstanceHandle(selectionCount - 1u);
                row->containerLoopAuthorityKind = (scratch->packLeaseOwned || scratch->packLeaseBorrowed)
                    ? harken::PlayableExecutionAuthorityKind::Pack : context.worldAuthority;
                auto cursor = root;
                for (std::uint32_t index = 0; index < selectionCount; ++index) {
                    const harken::ContainerProgramViewV3* program = nullptr;
                    const harken::ContainerChildProgramViewV2* child = nullptr;
                    const bool stepResolved = (scratch->packLeaseOwned || scratch->packLeaseBorrowed)
                        ? ResolveSharedContainerStep(authority, scratch->packPlaybackView, cursor, selectedOrdinals[index], &program, &child, nullptr, nullptr)
                        : ResolveSharedContainerStep(authority, world, cursor, selectedOrdinals[index], &program, &child, nullptr, nullptr);
                    if (!stepResolved || child == nullptr || program == nullptr) {
                        context.result = VN_BAD_CURRENT_WORLD;
                        (void)operations.Release(scratch);
                        return false;
                    }
                    row->containerInstances[index] = index == 0 ? preparedRoot.Handle()
                        : scratch->playableTreeExecutor.PreparedInstanceHandle(index - 1u);
                    row->selectionPath[index] = MakeContainerSelectionPathNode(program->containerStableId, selectedOrdinals[index]);
                    row->selectedChildOrdinals[index] = selectedOrdinals[index];
                    cursor = child->playable;
                }
                row->ContainerLoopWorld() = (scratch->packLeaseOwned || scratch->packLeaseBorrowed) ? harken::PlayableWorldViewV1{} : world;
                if (tree != SingleLeafTree::StaticQueuePath) {
                    const auto seed = context.callerSeed;
                    const bool servicesPrepared = (scratch->packLeaseOwned || scratch->packLeaseBorrowed)
                        ? PrepareInitialFrontierPathServices(engine, *scratch, *row, authority, scratch->packPlaybackView,
                            scratch->packPlaybackView.WorldSemanticFingerprint(), seed, provisionalSequence, startFrame, context.actionQueueInitialization)
                        : PrepareInitialFrontierPathServices(engine, *scratch, *row, authority, world,
                            world.identity.runtimeSemanticFingerprint, seed, provisionalSequence, startFrame, context.actionQueueInitialization);
                    if (!servicesPrepared) {
                        context.result = VN_NO_VOICE;
                        (void)operations.Release(scratch);
                        return false;
                    }
                    frontierChild = engine.ResolvePlayableService(scratch->frontierResourceService);
                }
            }
        }
    }
    row->payload.kind = harken::TimelineEventKind::Start;
    row->payload.target = finalTarget;
    row->runtimeProgram.generation = row->rootInstance;
    row->runtimeProgram.payloads = &row->payload;
    row->runtimeProgram.payloadCount = 1;
    row->event.logicCommitSequence = provisionalSequence;
    row->event.executionOrdinal = planned.executionOrdinal;
    row->event.eventIndex = 0;
    row->event.transactionOrdinal = planned.executionOrdinal;
    row->event.subeventPhase = 20;
    row->event.payload = 0;
    row->schedule.ownerInstance = row->rootInstance;
    row->schedule.ownerInstanceScheduleEpoch =
        preparedRoot.ScheduleEpoch();
    row->schedule.transactionId = provisionalSequence;
    row->schedule.entryAnchorFrame = startFrame;
    row->schedule.events = &row->event;
    row->schedule.eventCount = 1;
    row->schedule.runtimeProgram = {row->rootInstance,
                                    &row->runtimeProgram};
    row->pendingFutureCount = 1;

    scratch->row = row;
    if (instanceKind == harken::PlayableKind::Container && selectionCount != 0) {
        row->activeLeafInstance = scratch->playableTreeExecutor.PreparedInstanceHandle(selectionCount - 1u);
        row->runtimeProgram.generation = row->activeLeafInstance;
        row->schedule.runtimeProgram = {row->runtimeProgram.generation, &row->runtimeProgram};
    }
    if (directScheduleLeaf) {
        const auto leafIndex = scratch->playableTreeExecutor.InstanceReservationCount() - 1u;
        row->activeLeafInstance = scratch->playableTreeExecutor.PreparedInstanceHandle(leafIndex);
        row->runtimeProgram.generation = row->activeLeafInstance;
        row->schedule.ownerInstance = row->activeLeafInstance;
        row->schedule.ownerInstanceScheduleEpoch = scratch->playableTreeExecutor.PreparedInstanceEpoch(leafIndex);
        row->schedule.runtimeProgram = {row->activeLeafInstance, &row->runtimeProgram};
    }
    if (frontierChild != nullptr) {
        row->runtimeProgram.generation = row->activeLeafInstance;
        row->schedule.ownerInstance = row->activeLeafInstance;
        row->schedule.ownerInstanceScheduleEpoch = scratch->playableTreeExecutor.PreparedInstanceEpoch(selectionCount - 1u);
        row->schedule.runtimeProgram = {row->runtimeProgram.generation, &row->runtimeProgram};
    }
    if (retainOrdinaryVariables) {
        if (!captureVariables || scratch->storage.initialVariableCut.Valid() ||
            scratch->storage.initialVariableService != nullptr) {
            (void)operations.Release(scratch);
            context.result = VN_BACKPRESSURE;
            return false;
        }
        scratch->storage.initialVariableService = &engine.variables;
        scratch->storage.initialVariableCut = std::exchange(initialVariables.ref, {});
    }
    if (!engine.PrepareNativeVoiceSide(*scratch, false, 1)) {
        (void)operations.Release(scratch);
        context.result = VN_BACKPRESSURE;
        return false;
    }
    const RetainedTimelineVoiceInstallBorrow retainedVoice{engine, *row};
    if (retainedVoice.Status() != VN_OK) {
        (void)operations.Release(scratch);
        context.result = retainedVoice.Status();
        return false;
    }
    const bool ordinarySingle = instanceKind == harken::PlayableKind::Container &&
        !directQueueSource && !retainOriginalQueueCurrentSource && (frontierChild == nullptr || !frontierChild->queueMode);
    bool variableAncestor = false;
    if (context.parentService.Valid() &&
        !ResolveScheduleVariableAncestor(engine, *row, &variableAncestor)) {
        (void)operations.Release(scratch);
        context.result = VN_BACKPRESSURE;
        return false;
    }
    const auto* musicParent = engine.ResolvePlayableService(context.parentService);
    // Scheduled Sounds can finish before logic observes their retired Start arm.
    // Keep their native Source receipt through completion and physical release.
    const bool retainedSound = instanceKind == harken::PlayableKind::Sound &&
        (variableAncestor || (context.privateScheduleOwner != nullptr && context.initialAdmissionGroup.Valid()) ||
            (musicParent != nullptr && (context.scheduleChild != nullptr || HasMusicScheduleAncestor(engine, *musicParent) ||
                (musicParent->queueMode && musicParent->scheduleTerminalChild != nullptr &&
                 musicParent->scheduleTerminalChild->content.kind == harken::PlayableKindV1::Sound))));
    auto* const resourceService = frontierChild != nullptr ? frontierChild
        : ordinarySingle || directQueueSource || retainOriginalQueueCurrentSource || retainedSound || scheduleTargetFade ? row : nullptr;
    const bool retainedNativeQueueSource = directQueueSource && scratch->initialForestPublication &&
        frontierChild == nullptr;
    auto* const memberService = frontierChild != nullptr && !context.directRoot ? frontierChild
        : retainedSound || retainedNativeQueueSource ? row : nullptr;
    harken::CapturedTimelineVoiceInstall memberVoice;
    if (memberService != nullptr) memberVoice = row->capturedVoice.Share();
    const auto memberLeaf = retainedSound ? preparedRoot.Handle() : row->activeLeafInstance;
    const auto memberEpoch = retainedSound ? preparedRoot.ScheduleEpoch() :
        frontierChild == nullptr && !retainedNativeQueueSource ? 0u
            : scratch->playableTreeExecutor.PreparedInstanceEpoch(selectionCount - 1u);
    const auto memberLogicalSlot = memberService == nullptr ? 0u :
        engine.playableStorage.MemberBase(memberService->partition.slot);
    std::size_t memberSlot = 0;
    harken::StableStoragePreparation memberRelations;
    if (memberService != nullptr && !engine.PrepareMemberRelationWrite(1, &memberRelations)) {
        (void)operations.Release(scratch);
        context.result = VN_BACKPRESSURE;
        return false;
    }
    const auto memberRelationUse = memberRelations.Use();
    if (memberService != nullptr && !PreparePlayableMemberStorage(engine, *memberService,
            memberLogicalSlot, memberLeaf, memberEpoch, &memberSlot)) {
        (void)operations.Release(scratch);
        context.result = VN_BACKPRESSURE;
        return false;
    }
    harken::ParentAudioGroupRef admissionGroup{};
    std::uint16_t admissionMember = UINT16_MAX;
    bool queueAdmission = false;
    if (!ResolveContainerInitialAdmission(context, *scratch,
            resourceService != nullptr ? *resourceService : *row, {}, UINT16_MAX,
            &admissionGroup, &admissionMember, &queueAdmission)) {
        context.result = VN_INVALID_ARG;
        (void)operations.Release(scratch);
        return false;
    }
    const auto currentBlock = engine.mixer.BlocksRendered();
    const auto startBlock = startFrame / engine.config.blockFrames;
    const bool tightStart = startBlock >= currentBlock &&
        startBlock - currentBlock <= engine.timelinePool.PublishLeadQuanta() + 1u;
    const bool ordinaryHandoff = tightStart && resourceService != nullptr &&
        context.privateScheduleOwner != nullptr && musicParent != nullptr &&
        musicParent->ordinaryChildHandoff && context.privateScheduleOwner->pendingScheduleChild ==
            &musicParent->ordinaryChildHandoff->entry;
    const bool publishOnInstallation = context.privateScheduleOwner != nullptr && musicParent != nullptr &&
        (ordinaryHandoff || HasMusicScheduleAncestor(engine, *musicParent) ||
         (musicParent->scheduleAggregate != nullptr && musicParent->scheduleAggregate->ordinary != nullptr)) &&
        !admissionGroup.Valid() &&
        !pendingImmediateEntry && !row->pendingDirectStartBinding && !retainOriginalQueueCurrentSource;
    // The native Queue entry owns only the Start operation; SourceTerminal
    // retains the Sound lifetime after that entry releases its timeline page.
    const auto* signalOwner = FindFrontierAttempt(engine, context.queueSignalEntryOwner);
    const bool signalAdmission = signalOwner != nullptr && signalOwner->initialQueueSignalAdmission != nullptr &&
        admissionGroup.Valid() && SameCanonicalDecision(admissionGroup.decision,
            signalOwner->initialQueueSignalAdmission->decision);
    if (queueAdmission || signalAdmission || (variableAncestor && resourceService && admissionGroup.Valid() &&
        (context.queueSignalEntryOwner.Valid() || (context.initialNativeForestOwner.Valid() &&
            musicParent && !HasMusicScheduleAncestor(engine, *musicParent)))))
        row->payload.reserved |= harken::kTimelineEventTransientStartArm;
    const bool pendingNativeSource = !retainOriginalQueueCurrentSource && admissionGroup.Valid() &&
        (InitialNativePlacementOwner(engine, *scratch) != nullptr ||
         ScheduleSourceNativeForestOwner(engine, *scratch) != nullptr);
    const TimelineVoiceInstallResult installed = context.musicQueueExhausted
        ? [] { TimelineVoiceInstallResult empty{}; empty.status = VN_OK; empty.emptySource = true; return empty; }()
        : InstallTimelineVoiceStart(
            engine, retainedVoice.Input(), row->runtimeProgram.generation, startFrame,
            row->rootInstance, row->rootInstance, nullptr, nullptr, admissionGroup, admissionMember,
            nullptr, &scratch->voiceStarts[0], nullptr, resourceService,
            context.parentService.Valid() ? (resourceService != nullptr ? resourceService : row) : nullptr,
            pendingImmediateEntry || row->pendingDirectStartBinding || pendingNativeSource,
            pendingNativeSource || (row->pendingDirectStartBinding && retainedVoice.Input().facts->streamed) ||
                (pendingImmediateEntry && (retainOriginalQueueCurrentSource ||
                scratch->storage.initialSelection.preparation.mode == harken::EngineSelectionPreparationMode::PendingInitial)),
            retainOriginalQueueCurrentSource, false,
            retainOrdinaryVariables ? &scratch->storage.initialVariableCut :
                captureVariables ? &initialVariables.ref : nullptr,
            {context.ReadFrame(startFrame), provisionalSequence, planned.executionOrdinal},
            retainOrdinaryVariables || context.initialForestReadCutOwner != nullptr,
            pendingImmediateEntry ? context.AuthoredOffset(startFrame, 0) : 0u, nullptr,
            publishOnInstallation ? TimelineVoiceInstallPublication::OnInstallation : TimelineVoiceInstallPublication::Default,
            instanceKind == harken::PlayableKind::Sound && !context.directRoot ? row : nullptr, context.privateScheduleOwner,
            context.fixedGroupSource, pendingNativeSource ? scratch : nullptr);
    // A later preparation refusal can retain this real fixed-slot owner.
    if (scratch->voiceStarts[0].prepared) scratch->voiceStartCount = 1;
    if (installed.status != VN_OK) {
        (void)operations.Release(scratch);
        context.result = installed.status;
        return false;
    }
    if (installed.emptySource) {
        // Empty media still owns a real Sound occurrence, but no Source hold.
        bool released = instanceKind == harken::PlayableKind::Sound;
        if (released && queueAdmission) {
            auto* forest = ResolveInitialNativeQueueForest(engine, *scratch);
            InitialSourceAdmission* admission = nullptr;
            released = forest != nullptr && VisitInitialScheduleAttempts(engine, *forest,
                [&](auto& attempt) noexcept {
                    for (auto& owned : attempt.initialSourceAdmissions) {
                        if (owned == nullptr || owned->decision.slot != admissionGroup.decision.slot ||
                            owned->decision.generation != admissionGroup.decision.generation) continue;
                        if (admission != nullptr) return false;
                        admission = owned.get();
                    }
                    return true;
                });
            released = released && admission != nullptr && !admission->prepared.Valid() &&
                !admission->committed.Valid() && admission->memberCount == admissionMember + 1u;
            if (released) --admission->memberCount;
        } else if (released && context.initialAdmissionGroup.Valid()) {
            released = context.initialAdmissionMemberCursor != nullptr &&
                *context.initialAdmissionMemberCursor == admissionMember + 1u;
            if (released) {
                --*context.initialAdmissionMemberCursor;
                if (context.fixedGroupSource != nullptr) context.fixedGroupSource->memberIndex = UINT16_MAX;
            }
        }
        if (released && memberService != nullptr) {
            const auto reference = engine.ReadPlayableMemberReference(memberLogicalSlot);
            harken::EnginePlayableServiceRow* owner = nullptr;
            std::size_t physicalSlot = 0;
            released = engine.ResolvePlayableMember(reference, &owner, &physicalSlot) &&
                owner == memberService && physicalSlot == memberSlot;
            if (released) {
                engine.ClearPlayableMemberReferences(memberLogicalSlot, 1);
                released = engine.ReleasePlayableMember(*memberService,
                    static_cast<std::uint32_t>(memberSlot - engine.playableStorage.MemberBase(memberService->partition.slot)));
            }
        }
        if (!released) {
            (void)operations.Release(scratch);
            context.result = VN_BACKPRESSURE;
            return false;
        }
        if (row->scheduleCohortSource != nullptr) {
            auto& source = *row->scheduleCohortSource;
            if (source.source.Valid() || source.body.Valid() || source.arm.Valid() || source.sourceIdentity != 0) {
                (void)operations.Release(scratch);
                context.result = VN_BACKPRESSURE;
                return false;
            }
            if (source.retention != nullptr) source.retention->service.Return();
            row->scheduleCohortSource = nullptr;
            row->scheduleSourceCohort = nullptr;
        }
        scratch->voiceStartCount = 0;
        row->scheduleLeafCount = 0;
        row->pendingDirectStartBinding = false;
        row->pendingDirectEntryFrame = 0;
        row->pendingImmediateEntry = false;
        SetPendingImmediateEntryWork(engine, *row, row->queueTimingPending);
        row->zeroWorkMarker = true;
        row->pendingFutureCount = 1;
        row->hasZeroWorkCompletion = false;
        row->zeroWorkCompletionFrame = 0;
        row->runtimeProgram.payloadCount = 0;
        row->schedule.eventCount = 0;
    } else {
        scratch->voiceStartCount = 1;
        row->arm = installed.armToken;
        row->renderHandle = installed.renderHandle;
        row->releaseObserver = installed.releaseObserver;
        row->monitorSelection = installed.monitorSelection;
        row->event.armToken = installed.armToken;
        row->schedule.armToken = installed.armToken;
        if (memberService != nullptr) {
            const auto* source = engine.sourceTerminals.Resolve(installed.sourceTerminal);
            const auto epoch = memberEpoch;
            const auto logicalSlot = memberLogicalSlot;
            const auto slot = memberSlot;
            if (source == nullptr || engine.ResolveSourceResourceOwner(source->resourceOwner) != memberService) {
                (void)operations.Release(scratch);
                context.result = VN_NO_VOICE;
                return false;
            }
            // Record the original prepared leaf in its actual Source owner partition.
            engine.MutablePlayableMember(slot).voice = std::move(memberVoice);
            engine.MutablePlayableMember(slot).leaf = row->leaf;
            engine.MutablePlayableMember(slot).arm = installed.armToken;
            engine.MutablePlayableMember(slot).render = installed.renderHandle;
            engine.MutablePlayableMember(slot).release = installed.releaseObserver;
            engine.MutablePlayableMember(slot).startFrame = startFrame;
            engine.SetPlayableMemberCompletion(slot, {memberLeaf, epoch, installed.sourceTerminal});
            engine.MutablePlayableMember(slot).monitorSelection = installed.monitorSelection;
            engine.MutablePlayableMember(slot).dynamic = 0;
            memberService->scheduleStorageBase = static_cast<std::uint32_t>(logicalSlot);
            if (frontierChild != nullptr) frontierChild->scheduleLeafCount = 1;
            // A Sound keeps its existing single-voice lifecycle. This native member
            // retains its source/epoch receipt independently of the Start arm.
            engine.MutablePlayableMember(slot).postSourceTailFrames = installed.postSourceTailFrames;
        }
        if ((ordinarySingle || scheduleTargetFade) && !FreezeInitialOrdinaryProgram(engine, *row, *resourceService, installed,
                row->activeLeafInstance, instanceKind == harken::PlayableKind::Sound ? preparedRoot.ScheduleEpoch()
                    : scratch->playableTreeExecutor.PreparedInstanceEpoch(reusePreparedTree ?
                        scratch->playableTreeExecutor.InstanceReservationCount() - 1u : selectionCount - 1u), context.scheduleTargetFade)) {
            (void)operations.Release(scratch);
            context.result = VN_BACKPRESSURE;
            return false;
        }
    }
    scratch->row = row;
    operations.BindAttemptOrigin(*scratch);
    scratch->prepared = true;

    if (!operations.RecordStep(*row)) {
            (void)operations.Release(scratch);
            context.result = VN_DEVICE_ERROR;
            return false;
        }
    return true;
}

template <typename Operations>
bool PrepareContainerCompositeQueueChild(
    ContainerPreparationContext& context, Operations& operations,
    harken::EngineActionPlayScratch* scratch,
    const harken::PlayableRefV1& root,
    const harken::ContainerProgramViewV3& program,
    const harken::ContainerChildProgramViewV2& selected,
    const MaterializedScheduleSet& authored,
    const harken::EffectiveQueueState& initial,
    const harken::EffectiveQueueState& resetInitial,
    const harken::EffectiveQueueState& next,
    const harken::RandomQueueSeedContext& randomSeed,
    bool randomQueue, bool hasContinuation,
    bool reusePreparedTree = false,
    harken::PlayableInstanceHandle queueOwner = 0,
    std::uint64_t queueOwnerEpoch = 0,
    bool ownQueueLifecycle = true) noexcept {
    std::unique_ptr<MaterializedScheduleSet> cropped;
    if (context.musicQueueExhausted || context.sourceOffsetFrames != 0 || context.endFrame != UINT64_MAX) {
        if (context.engine == nullptr || scratch == nullptr) return false;
        auto& engine = *context.engine;
        const bool pack = scratch->packLeaseOwned || scratch->packLeaseBorrowed;
        try { cropped = std::make_unique<MaterializedScheduleSet>(authored); }
        catch (const std::bad_alloc&) { harken::detail::RecordCurrentLogicAllocFailure(harken::detail::LogicAllocSite::EngineStorage); context.result = VN_BACKPRESSURE; return false; }
        const auto skip = context.sourceOffsetFrames;
        const auto available = context.musicQueueExhausted ? 0 : context.endFrame == UINT64_MAX ? UINT64_MAX :
            context.endFrame > context.startFrame ? context.endFrame - context.startFrame : 0;
        cropped->leafCount = 0;
        for (std::uint32_t index = 0; available != 0 && index < authored.leafCount; ++index) {
            auto leaf = authored.leaves[index];
            const auto originalStart = leaf.startOffsetFrames;
            if (leaf.endOffsetFrames <= skip ||
                (originalStart >= skip && originalStart - skip >= available)) continue;
            leaf.startOffsetFrames = originalStart > skip ? originalStart - skip : 0;
            leaf.endOffsetFrames = leaf.endOffsetFrames == UINT64_MAX ? available :
                std::min(leaf.endOffsetFrames - skip, available);
            leaf.sourceOutputOffsetFrames = skip > originalStart ? skip - originalStart : 0;
            if (leaf.sourceOutputOffsetFrames != 0) {
                auto propertyLeaf = leaf;
                const auto prefix = context.prefixOrdinals.size();
                if (prefix != context.prefixTrackIds.size() ||
                    prefix > propertyLeaf.selectedOrdinals.size() - propertyLeaf.selectionCount) return false;
                std::move_backward(propertyLeaf.selectedOrdinals.begin(),
                    propertyLeaf.selectedOrdinals.begin() + propertyLeaf.selectionCount,
                    propertyLeaf.selectedOrdinals.begin() + propertyLeaf.selectionCount + prefix);
                std::move_backward(propertyLeaf.pathTrackIds.begin(),
                    propertyLeaf.pathTrackIds.begin() + propertyLeaf.selectionCount,
                    propertyLeaf.pathTrackIds.begin() + propertyLeaf.selectionCount + prefix);
                std::copy(context.prefixOrdinals.begin(), context.prefixOrdinals.end(), propertyLeaf.selectedOrdinals.begin());
                std::copy(context.prefixTrackIds.begin(), context.prefixTrackIds.end(), propertyLeaf.pathTrackIds.begin());
                propertyLeaf.selectionCount += static_cast<std::uint32_t>(prefix);
                propertyLeaf.sourceOutputOffsetFrames = 0;
                propertyLeaf.startOffsetFrames = 0;
                propertyLeaf.endOffsetFrames = UINT64_MAX;
                const auto propertyRoot = context.propertyRoot.stableId == VnObjectId{} ? root : context.propertyRoot;
                harken::CapturedTimelineVoiceInstall captured;
                const auto status = pack ? CaptureScheduleLeafStart(engine, scratch->packPlaybackView,
                    propertyRoot, propertyLeaf, &scratch->packLease, &captured) :
                    CaptureScheduleLeafStart(engine, context.world, propertyRoot, propertyLeaf, nullptr, &captured);
                if (status != harken::PlayableStartStatus::Accepted) return false;
                const auto facts = CompletionFactsForVoice(engine, captured.Input(),
                    pack ? harken::PCMView{} : engine.registry.Lookup(captured.Facts().soundId));
                std::uint64_t duration = UINT64_MAX;
                if (facts.loopCount != 0 && harken::ResolveFixedSourceDuration(facts, &duration) !=
                        harken::CompletionPredictability::KnownFinite) {
                    context.result = VN_CAPABILITY_UNAVAILABLE;
                    return false;
                }
                if (leaf.sourceOutputOffsetFrames >= duration) continue;
            }
            cropped->leaves[cropped->leafCount++] = leaf;
        }
        if (cropped->hasZeroWorkCompletion)
            cropped->zeroWorkCompletionOffsetFrames = std::min(available,
                cropped->zeroWorkCompletionOffsetFrames > skip ? cropped->zeroWorkCompletionOffsetFrames - skip : 0);
        if (cropped->leafCount == 0) cropped->hasZeroWorkCompletion = true;
    }
    const auto& materialized = cropped != nullptr ? *cropped : authored;
    const bool markerOnly = materialized.leafCount == 0 &&
        materialized.hasZeroWorkCompletion;
    if (scratch == nullptr || context.engine == nullptr ||

        (materialized.leafCount == 0 && !markerOnly) ||
        materialized.leafCount > harken::kMaxKnownScheduleLeaves) {
        context.result = VN_CAPABILITY_UNAVAILABLE;
        return false;
    }
    harken::Engine& engine = *context.engine;
    const auto& planned = context.entry;
    const bool packQueue = (scratch->packLeaseOwned || scratch->packLeaseBorrowed);
    const harken::PlayableWorldViewV1 world =
        packQueue ? harken::PlayableWorldViewV1{}
                  : context.world;
    if (context.directRoot && !context.directQueueSignalOnlyNoOverlap && hasContinuation && materialized.leafCount > 1u &&
        !engine.compositeCompletionOwners.PrepareAvailable(1u)) {
        context.result = VN_NO_VOICE;
        return false;
    }
    if (context.directRoot && materialized.leafCount == 1u) {
        const auto& leaf = materialized.leaves[0];
        const auto baseFrame = context.startFrame;
        if (leaf.startOffsetFrames > UINT64_MAX - baseFrame ||
            (leaf.endOffsetFrames != UINT64_MAX && leaf.endOffsetFrames > UINT64_MAX - baseFrame) ||
            (materialized.hasZeroWorkCompletion && materialized.zeroWorkCompletionOffsetFrames > UINT64_MAX - baseFrame)) {
            context.result = VN_CAPABILITY_UNAVAILABLE;
            return false;
        }
        if (!reusePreparedTree && !operations.CallPrepareImmediateActionNestedQueueCompositeTree(
                scratch, root, &selected.stableChildOrdinal, 1u, materialized)) return false;
        context.startFrame = baseFrame + leaf.startOffsetFrames;
        if (context.startFrame >= engine.timelinePool.WindowEndFrame() &&
            !engine.timelineDeferred.PrepareAvailable(1)) {
            context.result = VN_OUT_OF_MEMORY;
            return false;
        }
        context.endFrame = leaf.endOffsetFrames == UINT64_MAX ? UINT64_MAX : baseFrame + leaf.endOffsetFrames;
        const auto prefixOrdinals = context.prefixOrdinals;
        const auto prefixTrackIds = context.prefixTrackIds;
        context.prefixOrdinals = {leaf.selectedOrdinals.data(), leaf.selectionCount};
        context.prefixTrackIds = {leaf.pathTrackIds.data(), leaf.selectionCount};
        const bool prepared = PrepareContainerSingleLeaf(context, operations, scratch, root,
            nullptr, 0, harken::PlayableKind::Container, false, ownQueueLifecycle, SingleLeafTree::Reuse);
        context.prefixOrdinals = prefixOrdinals;
        context.prefixTrackIds = prefixTrackIds;
        if (!prepared) return false;
        auto& row = *scratch->row;
        row.selectionCount = 1;
        row.selectedChildOrdinals[0] = selected.stableChildOrdinal;
        row.hasZeroWorkCompletion = materialized.hasZeroWorkCompletion;
        row.zeroWorkCompletionFrame = materialized.hasZeroWorkCompletion
            ? baseFrame + materialized.zeroWorkCompletionOffsetFrames : 0;
        if (ownQueueLifecycle && !operations.CallPrepareImmediateActionQueueRoot(scratch, program,
                initial, resetInitial, hasContinuation, selected.stableChildOrdinal, leaf.leaf,
                queueOwner, queueOwnerEpoch)) return false;
        row.QueueRandomSeed() = randomSeed;
        row.queueRandomSeedValid = randomQueue;
        return true;
    }
    auto leavesStorage = AllocatePreparedScheduleLeaves(engine);
    if (!leavesStorage) {
        if (packQueue) {
            (void)operations.ReleaseLease(scratch);
        }
        context.result = VN_BACKPRESSURE;
        return false;
    }
    auto& leaves = *leavesStorage;
    for (std::uint32_t index = 0; index < materialized.leafCount;
         ++index) {
        const harken::PlayableStartStatus status =
            packQueue
                ? operations.BuildScheduleLeaf(
                      engine, scratch->packPlaybackView, root,
                      materialized.leaves[index], scratch->packLease,
                      &leaves[index], context.initialMediaWaitAllowed)
                : operations.BuildScheduleLeaf(
                      engine, world, root, materialized.leaves[index],
                      &leaves[index], context.initialMediaWaitAllowed);
        if (status != harken::PlayableStartStatus::Accepted) {
            if (packQueue) {
                (void)operations.ReleaseLease(scratch);
            }
            if (context.directFailure != nullptr) *context.directFailure = status;
            context.result = MapImmediateActionPlayStatus(status);
            return false;
        }
    }

    const bool containsStream = std::any_of(leaves.begin(), leaves.begin() + materialized.leafCount,
        [](const auto& leaf) noexcept { return leaf.voice.streamed; });
    if (context.directRoot && containsStream && !scratch->initialForestPublication &&
        (program.mode == harken::ContainerModeV1::SequenceQueue ||
         program.mode == harken::ContainerModeV1::RandomQueue)) {
        scratch->initialForestPublication = true;
        scratch->initialNativeForestOwner = {engine.actionPlayStorage.IndexOf(scratch->storage),
            scratch->storage.generation};
        scratch->initialReadCutOwner = scratch->initialNativeForestOwner;
        context.initialNativeForestOwner = scratch->initialNativeForestOwner;
        context.initialForestReadCutOwner = &scratch->storage;
    }
    const std::uint64_t baseStartFrame =
        context.startFrame;
    std::uint64_t zeroWorkCompletionFrame = 0;
    if (!ResolveZeroWorkCompletionFrame(
            materialized, baseStartFrame, &zeroWorkCompletionFrame)) {
        if (packQueue) {
            (void)operations.ReleaseLease(scratch);
        }
        context.result = VN_CAPABILITY_UNAVAILABLE;
        return false;
    }
    const bool initialQueue =
        program.mode == harken::ContainerModeV1::RandomQueue ||
        program.mode == harken::ContainerModeV1::SequenceQueue;
    const bool pendingImmediateEntry = operations.AllowsSingleImmediateEntry() && !markerOnly &&
        (!hasContinuation || initialQueue) &&
        (program.mode == harken::ContainerModeV1::Random ||
         program.mode == harken::ContainerModeV1::Sequence || initialQueue) &&
        PendingImmediateOffsetsFit(engine, materialized);
    const harken::PlayableStartStatus preflight = markerOnly
        ? harken::PlayableStartStatus::Accepted
        : PreflightScheduleLeafStarts(
              engine, leaves.data(), materialized.leafCount,
              baseStartFrame, 0, pendingImmediateEntry);
    if (preflight != harken::PlayableStartStatus::Accepted) {
        if (context.directFailure != nullptr) *context.directFailure = preflight;
        context.result = MapImmediateActionPlayStatus(preflight);
        return false;
    }

    auto* row = engine.PrepareFreePlayableService();
    if (row == nullptr ||
        (!reusePreparedTree &&
         !operations.PrepareRoot(harken::PlayableKind::Container, context.playbackRequest, context.emitterOrigin, *scratch)) ||
        (reusePreparedTree && !scratch->instance.Valid())) {
        context.result = VN_NO_VOICE;
        return false;
    }
    harken::PlayableRootMetadata rootMetadata{};
    rootMetadata.projectId = packQueue
        ? scratch->packPlaybackView.ProjectId() : world.identity.projectId;
    rootMetadata.definitionKind = harken::PlayableKind::Container;
    rootMetadata.definitionStableId = root.stableId;
    rootMetadata.programSemanticFingerprint =
        root.expectedProgramSemanticFingerprint;
    rootMetadata.worldGeneration = packQueue
        ? scratch->packLease.compositeGeneration : world.generation;
    rootMetadata.invocationEmitter = context.emitter;
    rootMetadata.actionFiring =
        context.actionFiring;
    rootMetadata.actionExecutionOrdinal = planned.executionOrdinal;
    if (!reusePreparedTree &&
        !scratch->playableTreeExecutor.SetPreparedRootMetadata(
            engine.playableInstances, PreparedServiceMetadata(rootMetadata,
                engine.ResolvePlayableService(context.parentService)))) {
        scratch->playableTreeExecutor.Cancel(engine.playableInstances);
        context.result = VN_DEVICE_ERROR;
        return false;
    }
    if (!reusePreparedTree) {
        ObservePreparedContent(engine, scratch->playableTreeExecutor, scratch->instance.Handle(),
            packQueue ? MonitorContentFor(scratch->packPlaybackView, root) : MonitorContentFor(world, root));
    }
    if (!reusePreparedTree) {
        const auto loopLimit = packQueue
            ? ReadPlayableLoopCount(scratch->packPlaybackView, root.stableId)
            : ReadPlayableLoopCount(world, root.stableId);
        if (!scratch->playableTreeExecutor.PrepareContainer(
                engine.playableInstances, engine.containerPlayback,
                scratch->instance.Handle(), scratch->instance.ScheduleEpoch(),
                program.containerStableId, program.programSemanticFingerprint,
                static_cast<std::uint8_t>(program.mode), loopLimit)) {
            scratch->playableTreeExecutor.Cancel(engine.playableInstances);
            context.result = VN_NO_VOICE;
            return false;
        }
        const harken::PlayableKind childKind =
            selected.playable.kind == harken::PlayableKindV1::Track
                ? harken::PlayableKind::Track
                : harken::PlayableKind::Segment;
        if (!scratch->playableTreeExecutor.PrepareInstance(
                engine.playableInstances, childKind,
                scratch->instance.Handle())) {
            scratch->playableTreeExecutor.Cancel(engine.playableInstances);
            context.result = VN_NO_VOICE;
            return false;
        }
        const std::uint32_t childIndex =
            scratch->playableTreeExecutor.InstanceReservationCount() - 1u;
        const harken::PlayableInstanceHandle child =
            scratch->playableTreeExecutor.PreparedInstanceHandle(childIndex);
        ObservePreparedContent(engine, scratch->playableTreeExecutor, child, packQueue
            ? MonitorContentFor(scratch->packPlaybackView, selected.playable)
            : MonitorContentFor(world, selected.playable));
        for (std::uint32_t index = 0; index < materialized.leafCount;
             ++index) {
            if (!scratch->playableTreeExecutor.PrepareInstance(
                    engine.playableInstances, harken::PlayableKind::Sound,
                    child)) {
                scratch->playableTreeExecutor.Cancel(
                    engine.playableInstances);
                context.result = VN_NO_VOICE;
                return false;
            }
            const auto instance = scratch->playableTreeExecutor.PreparedInstanceHandle(
                scratch->playableTreeExecutor.InstanceReservationCount() - 1u);
            ObservePreparedContent(engine, scratch->playableTreeExecutor, instance, packQueue
                ? MonitorContentFor(scratch->packPlaybackView, leaves[index].leaf)
                : MonitorContentFor(world, leaves[index].leaf));
        }
    }

    if (!operations.PrepareService(engine, *row, scratch->instance.Handle(),
                                  scratch->instance.ScheduleEpoch(), nullptr, nullptr, &scratch->storage)) {
        (void)scratch->playableTreeExecutor.Cancel(engine.playableInstances);
        context.result = VN_NO_VOICE;
        return false;
    }
    scratch->authorityOwnerContext.service = row;
    const PlayableStorageBases bases =
        StorageBasesForRow(engine, *row);
    const std::size_t memberBase = bases.member;
    const std::size_t endpointBase = bases.endpoint;
    const std::size_t pairedBase = bases.paired;
    if (memberBase > UINT32_MAX ||
        memberBase + materialized.leafCount >
            engine.PlayableMemberCount() ||
        pairedBase + materialized.leafCount >
            engine.PlayablePairedCount()) {
        scratch->playableTreeExecutor.Cancel(engine.playableInstances);
        const auto reset = ResetPlayableStartRow(engine, *row);
        if (reset != PlayableStartResetResult::Released)
            engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
        context.result = reset == PlayableStartResetResult::Released
            ? VN_DEVICE_ERROR : VN_RUNTIME_RECREATE_REQUIRED;
        return false;
    }
    const harken::LogicCommitSequence currentSequence =
        engine.logicCommits.Current();
    if (currentSequence == UINT64_MAX) {
        scratch->playableTreeExecutor.Cancel(engine.playableInstances);
        if (ResetPlayableStartRow(engine, *row) !=
            PlayableStartResetResult::Released)
            engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
        context.result = VN_RUNTIME_RECREATE_REQUIRED;
        return false;
    }
    const harken::LogicCommitSequence provisionalSequence =
        operations.CommitSequence(currentSequence);
    row->actionPrepared = true;
    row->rootInstance = scratch->instance.Handle();
    row->Invocation().scheduleCallerSeed = context.callerSeed;
    row->Invocation().playbackRequest = context.playbackRequest;
    row->Invocation().emitterOrigin = context.emitterOrigin;
    row->Invocation().invocationEmitter = context.emitter;
    row->Invocation().actionFiring =
        context.actionFiring;
    if (!row->parentService.Valid())
        row->Invocation().actionExecutionOrdinal = planned.executionOrdinal;
    row->ticket = provisionalSequence;
    row->Invocation().projectId = rootMetadata.projectId;
    row->Invocation().worldGeneration = packQueue
        ? scratch->packLease.compositeGeneration
        : world.generation;
    row->root = root;
    row->containerLoopAuthorityKind = packQueue ? harken::PlayableExecutionAuthorityKind::Pack : context.worldAuthority;
    row->ContainerLoopWorld() = world;
    row->selectionCount = 1;
    row->selectedChildOrdinals[0] = selected.stableChildOrdinal;
    row->scheduleStorageBase = static_cast<std::uint32_t>(memberBase);
    row->scheduleLeafCount = materialized.leafCount;
    if (context.directRoot && markerOnly && scratch->playableTreeExecutor.InstanceReservationCount() != 0)
        row->activeLeafInstance = scratch->playableTreeExecutor.PreparedInstanceHandle(
            scratch->playableTreeExecutor.InstanceReservationCount() - 1u);
    row->QueuePayload().queueCurrentScheduleBase =
        static_cast<std::uint32_t>(memberBase);
    row->QueuePayload().queueCurrentScheduleLeafCount = materialized.leafCount;
    row->pendingImmediateEntry = pendingImmediateEntry;
    SetPendingImmediateEntryWork(engine, *row, pendingImmediateEntry || row->queueTimingPending);
    engine.SetPlayableServiceCohortRoot(*row, pendingImmediateEntry
        ? context.rootHandle : 0);
    SetQueueTimingPending(engine, *row, pendingImmediateEntry && initialQueue);
    if (row->queueTimingPending)
        row->queueInitialCohortEntryFrame = context.admittedImmediateFrame;
    row->pendingFutureCount = markerOnly ? 1u : materialized.leafCount;
    row->startFrame = markerOnly
        ? zeroWorkCompletionFrame
        : baseStartFrame + leaves[0].startOffsetFrames;
    row->hasZeroWorkCompletion = materialized.hasZeroWorkCompletion;
    row->zeroWorkCompletionFrame = zeroWorkCompletionFrame;
    row->runtimeProgram.generation = row->rootInstance;
    row->runtimeProgram.payloadCount = materialized.leafCount;
    row->schedule.ownerInstance = row->rootInstance;
    row->schedule.ownerInstanceScheduleEpoch =
        scratch->instance.ScheduleEpoch();
    row->schedule.transactionId = provisionalSequence;
    row->schedule.entryAnchorFrame = row->startFrame;
    row->schedule.eventCount = materialized.leafCount;
    row->schedule.runtimeProgram = {row->rootInstance,
                                    &row->runtimeProgram};
    scratch->row = row;
    operations.BindAttemptOrigin(*scratch);
    scratch->prepared = true;

    if (ownQueueLifecycle && !operations.CallPrepareImmediateActionQueueRoot(scratch, program, initial,
            resetInitial, hasContinuation, selected.stableChildOrdinal,
            selected.playable, queueOwner, queueOwnerEpoch)) {
        if (scratch->prepared) {
            (void)operations.Release(scratch);
        }
        return false;
    }
    row->QueueRandomSeed() = randomSeed;
    row->queueRandomSeedValid = randomQueue;
    if (scratch->initialForestPublication && initialQueue &&
        !ReserveInitialSourceAdmission(engine, *scratch, *row, baseStartFrame)) {
        context.result = VN_BACKPRESSURE;
        (void)operations.Release(scratch);
        return false;
    }
    hasContinuation = hasContinuation && !row->queueSignalOnlyNoOverlap;

    std::uint32_t currentEventCount = materialized.leafCount;
    if (context.scheduleTargetFade != nullptr) {
        for (std::uint32_t index = 0; index < materialized.leafCount; ++index) {
            if (baseStartFrame + leaves[index].startOffsetFrames < context.scheduleTargetFade->envelopeEndFrame)
                ++currentEventCount;
        }
    }
    row->runtimeProgram.payloadCount = currentEventCount;
    row->schedule.eventCount = currentEventCount;
    row->QueuePayload().queueCurrentProgramBank = ReserveQueueProgramBank(engine,
        {materialized.leafCount, currentEventCount});
    if (row->QueuePayload().queueCurrentProgramBank == nullptr) {
        context.queueProgramCapacityRefused = true;
        context.result = VN_BACKPRESSURE;
        (void)operations.Release(scratch);
        return false;
    }
    row->QueuePayload().queueCurrentPrograms = {0, materialized.leafCount};
    auto* const currentBank = row->QueuePayload().queueCurrentProgramBank;
    row->runtimeProgram.payloads = currentBank->payloads.data();
    row->schedule.events = currentBank->events.data();

    std::optional<PreparedImmediateQueueSuccessorSelection> retainedSuccessor;
    std::uint64_t preSourceComplete = 0;
    bool directCurrentCandidate = false;
    const bool observeOriginalDirect = ownQueueLifecycle && !reusePreparedTree &&
        !scratch->queueFutureExecution && hasContinuation && initialQueue &&
        row->pendingImmediateEntry && row->queueTimingPending &&
        scratch->instance.Valid() && scratch->instance.Handle() == row->ownerInstance &&
        scratch->instance.ScheduleEpoch() == row->ownerEpoch &&
        scratch->queueInstance.Valid() &&
        scratch->queueInstance.Token().slot == row->queueInstance.slot &&
        scratch->queueInstance.Token().generation == row->queueInstance.generation &&
        program.transitionProgramIndex == UINT32_MAX &&
        ObserveDirectDelayedCurrentBeforeSource(engine, leaves.data(),
            materialized.leafCount, baseStartFrame, materialized.hasZeroWorkCompletion,
            zeroWorkCompletionFrame, &preSourceComplete);
    if (observeOriginalDirect) {
        retainedSuccessor.emplace(engine);
        if (!retainedSuccessor->Resolve(engine, scratch, *row, program,
                initial, next, false, context.result, context.privateScheduleOwner)) {
            if (context.result == VN_OK) context.result = VN_BACKPRESSURE;
            (void)operations.Release(scratch);
            return false;
        }
        directCurrentCandidate = retainedSuccessor->leafCount == 1u &&
            retainedSuccessor->materialized.leaves[0].startOffsetFrames == 0u;
    }
    row->QueuePayload().queueInitialCurrentMemberIndices.fill(UINT16_MAX);
    row->QueuePayload().queueInitialCurrentDelayedArms.fill(harken::TimelineArmToken{});
    row->QueuePayload().queueInitialCurrentMemberLeafCount = 0u;
    row->QueuePayload().queueInitialCurrentDelayedCount = 0u;
    if (directCurrentCandidate) {
        if (!operations.CallPrepareInitialQueueEntryDecision(*scratch, *row, 1u)) {
            context.result = VN_BACKPRESSURE;
            (void)operations.Release(scratch);
            return false;
        }
        row->QueuePayload().queueInitialCurrentMemberLeafCount = materialized.leafCount;
        for (std::uint32_t leaf = 0; leaf < materialized.leafCount; ++leaf) {
            if (leaves[leaf].startOffsetFrames == 0u) continue;
            row->QueuePayload().queueInitialCurrentMemberIndices[leaf] =
                row->QueuePayload().queueInitialCurrentDelayedCount++;
        }
    }

    std::array<harken::KnownScheduleLeafV1,
               harken::kMaxKnownScheduleLeaves> knownLeaves{};
    std::uint64_t completionFrame = 0;
    bool variableAncestor = false;
    if (context.parentService.Valid() &&
        !ResolveScheduleVariableAncestor(engine, *row, &variableAncestor)) {
        context.result = VN_BACKPRESSURE;
        (void)operations.Release(scratch);
        return false;
    }
    // Native composite leaves keep their original Source resource owner
    // when observed by a VC or carrying the schedule target envelope.
    auto* const resourceService = (ownQueueLifecycle && initialQueue) || variableAncestor ||
        context.scheduleTargetFade != nullptr ? row : nullptr;
    if (!engine.PrepareNativeVoiceSide(*scratch, false, materialized.leafCount)) {
        context.result = VN_BACKPRESSURE;
        (void)operations.Release(scratch);
        return false;
    }
    harken::StableStoragePreparation relationBacking;
    if (!engine.PrepareMemberRelationWrite(materialized.leafCount, &relationBacking)) {
        context.result = VN_BACKPRESSURE;
        (void)operations.Release(scratch);
        return false;
    }
    const auto relationUse = relationBacking.Use();
    for (std::uint32_t index = 0; index < materialized.leafCount;
         ++index) {
        const std::size_t memberSlot = memberBase + index;
        const auto leafIndex = scratch->playableTreeExecutor.InstanceReservationCount() -
            materialized.leafCount + index;
        const auto leafInstance = scratch->playableTreeExecutor.PreparedInstanceHandle(leafIndex);
        const auto leafEpoch = scratch->playableTreeExecutor.PreparedInstanceEpoch(leafIndex);
        std::size_t physicalSlot = 0;
        if (!PreparePlayableMemberStorage(engine, *row, memberSlot,
                leafInstance, leafEpoch, &physicalSlot) || physicalSlot != memberSlot) {
            context.result = VN_NO_VOICE;
            (void)operations.Release(scratch);
            return false;
        }
        const std::size_t endpointSlot = endpointBase + index;
        const std::size_t pairedSlot = pairedBase + index;
        PreparedScheduleLeafStart& source = leaves[index];
        source.voice.target.programSemanticFingerprint =
            program.programSemanticFingerprint;
        source.voice.target.subjectId = source.leaf.stableId;
        source.voice.target.occurrenceOrdinal = source.occurrenceOrdinal;
        const std::uint64_t startFrame =
            baseStartFrame + source.startOffsetFrames;
        harken::OccurrenceToken* progressOccurrence = nullptr;
        harken::PlayableProgramKey completionProgram{};
        if (hasContinuation) {
            harken::OccurrenceKey occurrence{};
            occurrence.arrangingInstance = row->rootInstance;
            occurrence.clipId = source.leaf.stableId;
            occurrence.occurrenceOrdinal = source.occurrenceOrdinal;
            if (!engine.PrepareOriginalOccurrence(
                    occurrence,
                    &scratch->queueCurrentLeafOccurrences[index])) {
                context.result = VN_NO_VOICE;
                (void)operations.Release(scratch);
                return false;
            }
            scratch->queueCurrentLeafOccurrenceCount = index + 1u;
            scratch->queueCurrentLeafOccurrencesPrepared[index] = true;
            engine.MutablePlayableMember(memberSlot).occurrence =
                scratch->queueCurrentLeafOccurrences[index];
            progressOccurrence =
                &scratch->queueCurrentLeafOccurrences[index];
            completionProgram.kind = harken::PlayableKindV1::Sound;
            completionProgram.stableId = source.leaf.stableId;
            completionProgram.world =
                packQueue ? scratch->packLease.compositeGeneration
                          : world.generation;
            completionProgram.runtimeSemanticFingerprint =
                source.leaf.expectedProgramSemanticFingerprint;
        }
        const std::uint16_t initialMember = directCurrentCandidate
            ? row->QueuePayload().queueInitialCurrentMemberIndices[index]
            : static_cast<std::uint16_t>(UINT16_MAX);
        const auto initialParent = initialMember == UINT16_MAX
            ? harken::ParentAudioGroupRef{}
            : harken::ParentAudioGroupRef{row->initialQueueEntryDecision};
        ScopedActionVariableReadCut initialVariables{engine.variables};
        const bool captureVariables = !context.directRoot &&
            (row->pendingImmediateEntry || context.originalReadFrame.has_value()) &&
            !scratch->queueFutureExecution && (!reusePreparedTree || context.originalReadFrame.has_value()) &&
            source.voice.bindingCount != 0 &&
            (context.originalSingleIssue.Valid() || context.deferredChildIdentity.HasPreparation() || context.claimedResetOrder.Valid());
        if (captureVariables) {
            const bool captured = context.initialForestReadCutOwner != nullptr
                ? BorrowInitialForestReadCut(context, initialVariables)
                : context.claimedResetOrder.Valid()
                ? engine.variables.CaptureReadCut(context.emitter, context.ReadFrame(baseStartFrame),
                    context.claimedResetOrder.Sequence(), planned.executionOrdinal, &initialVariables.ref)
                : context.deferredParentFiring != 0
                ? engine.variables.CaptureActionReadCut(engine, context.emitter, context.ReadFrame(baseStartFrame),
                    context.deferredChildIdentity, planned.executionOrdinal, &initialVariables.ref,
                    row->pendingImmediateEntry)
                : engine.variables.CaptureActionReadCut(context.emitter, context.ReadFrame(baseStartFrame),
                    context.originalSingleIssue, planned.executionOrdinal, &initialVariables.ref,
                    row->pendingImmediateEntry);
            if (captured && context.initialForestReadCutOwner != nullptr)
                scratch->initialReadCutOwner = {engine.actionPlayStorage.IndexOf(*context.initialForestReadCutOwner),
                    context.initialForestReadCutOwner->generation};
            bool inputsReady = captured;
            const auto reader = engine.variables.ReadCutReader(initialVariables.ref);
            for (std::uint32_t binding = 0; inputsReady && binding < source.voice.bindingCount; ++binding) {
                float value = 0.0f;
                inputsReady = reader.Read(source.voice.bindings[binding].variableId, &value) !=
                    harken::VariableReadCutValueStatus::Failed;
            }
            const bool sourcesReady = inputsReady && (context.initialForestReadCutOwner != nullptr ||
                (context.claimedResetOrder.Valid()
                    ? engine.variables.PrepareReadCutSources(engine, initialVariables.ref)
                    : context.deferredParentFiring != 0
                    ? engine.variables.PrepareActionReadCutSources(engine, initialVariables.ref,
                        context.deferredChildIdentity)
                    : engine.variables.PrepareActionReadCutSources(engine, initialVariables.ref,
                        context.originalSingleIssue)));
            if (!sourcesReady || (context.initialForestReadCutOwner == nullptr && !row->pendingImmediateEntry &&
                    engine.variables.PublishReadCut(initialVariables.ref, context.ReadFrame(baseStartFrame)) ==
                        harken::VariableReadCutStatus::Failed)) {
                context.result = VN_BACKPRESSURE;
                (void)operations.Release(scratch);
                return false;
            }
        }
        harken::EngineActionPlayScratch::NativeVoiceSide::CapturedInput* captured = nullptr;
        const auto captureStatus = PrepareNativeVoiceCapture(engine, *scratch, false,
            index, source.voice, &captured);
        if (captureStatus != harken::PlayableStartStatus::Accepted) {
            if (context.directFailure != nullptr) *context.directFailure = captureStatus;
            context.result = MapImmediateActionPlayStatus(captureStatus);
            (void)operations.Release(scratch);
            return false;
        }
        harken::ParentAudioGroupRef admissionGroup{};
        std::uint16_t admissionMember = UINT16_MAX;
        bool queueAdmission = false;
        if (!ResolveContainerInitialAdmission(context, *scratch,
                resourceService != nullptr ? *resourceService : *row, initialParent, initialMember,
                &admissionGroup, &admissionMember, &queueAdmission)) {
            context.result = VN_INVALID_ARG;
            (void)operations.Release(scratch);
            return false;
        }
        const TimelineVoiceInstallResult installed =
            InstallTimelineVoiceStart(
                engine, captured->voice.Input(), leafInstance, startFrame,
                row->rootInstance, row->rootInstance, progressOccurrence,
                hasContinuation ? &completionProgram : nullptr, admissionGroup,
                admissionMember, nullptr, &scratch->voiceStarts[index], nullptr,
                resourceService,
                context.parentService.Valid() ? row : nullptr, row->pendingImmediateEntry,
                 ownQueueLifecycle && initialQueue && !reusePreparedTree &&
                     !scratch->queueFutureExecution && materialized.leafCount == 1 &&
                      row->pendingImmediateEntry,
                  context.allowImmediateLane && ownQueueLifecycle && initialQueue && !reusePreparedTree &&
                      !scratch->queueFutureExecution, false,
                captureVariables ? &initialVariables.ref : nullptr,
                {context.ReadFrame(baseStartFrame), provisionalSequence, planned.executionOrdinal}, true,
                row->pendingImmediateEntry
                    ? context.AuthoredOffset(startFrame, source.startOffsetFrames) : 0u,
                nullptr, TimelineVoiceInstallPublication::Default, nullptr, context.privateScheduleOwner);
        // Count retained native ownership before either post-Install failure.
        if (scratch->voiceStarts[index].prepared) scratch->voiceStartCount = index + 1u;
        if (installed.status != VN_OK ||
            (hasContinuation &&
             installed.completionPredictability !=
                 harken::CompletionPredictability::KnownFinite)) {
            context.result = installed.status != VN_OK
                ? installed.status
                : VN_CAPABILITY_UNAVAILABLE;
            (void)operations.Release(scratch);
            return false;
        }
        if (captureVariables && context.initialForestReadCutOwner == nullptr) {
            const bool transferred = engine.variables.TransferReadCutToTimelineUses(initialVariables.ref);
            assert(transferred);
            if (!transferred) {
                context.result = VN_BACKPRESSURE;
                (void)operations.Release(scratch);
                return false;
            }
            initialVariables.ref = {};
        }
        if (initialMember != UINT16_MAX)
            row->QueuePayload().queueInitialCurrentDelayedArms[initialMember] = installed.armToken;
        scratch->voiceStartCount = index + 1u;
        captured->Stage(engine.MutablePlayableMember(memberSlot).voice);
        engine.MutablePlayableMember(memberSlot).leaf = source.leaf;
        engine.MutablePlayableMember(memberSlot).arm = installed.armToken;
        engine.MutablePlayableMember(memberSlot).render =
            installed.renderHandle;
        engine.MutablePlayableMember(memberSlot).startFrame = startFrame;
        engine.MutablePlayableMember(memberSlot).release = installed.releaseObserver;
        engine.SetPlayableMemberSource(engine.MutablePlayableMember(memberSlot), installed.sourceTerminal);
        engine.MutablePlayableMember(memberSlot).monitorSelection = installed.monitorSelection;
        engine.RefreshPlayableMemberOnset(memberSlot);
        engine.MutablePlayableMember(memberSlot).postSourceTailFrames =
            installed.postSourceTailFrames;
        engine.MutablePlayableMember(memberSlot).nativeCompletion =
            installed.completionPredicate;
        harken::TimelineEventPayload payload{};
        payload.kind = harken::TimelineEventKind::Start;
        payload.target = source.voice.target;
        if (initialMember != UINT16_MAX || queueAdmission)
            payload.reserved |= harken::kTimelineEventTransientStartArm;
        harken::EventTemplate event{};
        event.frameOffsetFromEntry = static_cast<std::int64_t>(
            startFrame - row->startFrame);
        event.logicCommitSequence = provisionalSequence;
        event.executionOrdinal = planned.executionOrdinal;
        event.eventIndex = index;
        event.transactionOrdinal = planned.executionOrdinal;
        event.subeventPhase = 20;
        event.armToken = installed.armToken;
        harken::TimelineProgramView runtime{};
        runtime.generation = leafInstance;
        runtime.payloads = &payload;
        runtime.payloadCount = 1;
        harken::ProgramView schedule{};
        schedule.ownerInstance = row->rootInstance;
        schedule.ownerInstanceScheduleEpoch =
            scratch->instance.ScheduleEpoch();
        schedule.transactionId = provisionalSequence;
        schedule.entryAnchorFrame = row->startFrame;
        schedule.events = &event;
        schedule.eventCount = 1;
        schedule.runtimeProgram = {runtime.generation, &runtime};
        schedule.armToken = installed.armToken;
        if (currentBank != nullptr &&
            (RetainQueueProgramMemberAt(engine, *currentBank,
                currentBank->programCount, *row, memberSlot) == nullptr ||
             FreezeQueueProgramWithTargetFade(engine, *currentBank, schedule, context.scheduleTargetFade) == nullptr)) {
            context.queueProgramCapacityRefused = true;
            context.result = VN_BACKPRESSURE;
            (void)operations.Release(scratch);
            return false;
        }
        if (hasContinuation) {
            auto& known = knownLeaves[index];
            known.stableLeafOrdinal =
                materialized.leaves[index].stableLeafOrdinal;
            known.authoredOffset.domain =
                harken::AuthoredTimeDomainV1::SourceFrames;
            known.authoredOffset.numerator =
                static_cast<std::int64_t>(source.startOffsetFrames);
            known.authoredOffset.denominator = 1;
            known.occurrence =
                scratch->queueCurrentLeafOccurrences[index];
            known.renderGeneration = static_cast<std::uint32_t>(
                installed.renderHandle >> 32);
            known.absoluteLeafStartFrame = startFrame;
            known.predicate = installed.completionPredicate;
            completionFrame = std::max(
                completionFrame,
                installed.completionPredicate.
                    absoluteLogicalCompleteFrame);
        }
    }
    if (!markerOnly) {
        row->leaf = engine.ReadPlayableMember(memberBase).leaf;
        row->arm = engine.ReadPlayableMember(memberBase).arm;
        row->renderHandle =
            engine.ReadPlayableMember(memberBase).render;
        row->QueuePayload().queueCurrentTailFrames =
            scratch->voiceStarts[0].postSourceTailFrames;
        row->releaseObserver =
            engine.ReadPlayableMember(memberBase).release;
        row->monitorSelection = engine.ReadPlayableMember(memberBase).monitorSelection;
    } else {
        row->leaf = selected.playable;
        row->QueuePayload().queueCompletionFrame = zeroWorkCompletionFrame;
    }
    if (currentBank != nullptr && materialized.leafCount != 0 &&
        !FreezeQueueAggregate(*currentBank, row->schedule, 0, materialized.leafCount)) {
        context.queueProgramCapacityRefused = true;
        context.result = VN_BACKPRESSURE;
        (void)operations.Release(scratch);
        return false;
    }

    if (hasContinuation && !markerOnly) {
        if (engine.PrepareOriginalCompositeCompletion(
                scratch->queueCurrentOccurrence, 1,
                knownLeaves.data(), materialized.leafCount,
                engine.timelineOccurrences,
                &scratch->queueCurrentCompositeOwner, &scratch->queueCurrentOriginalComposite) !=
            harken::CompositeCompletionAcquireStatus::Ok) {
            context.result = VN_NO_VOICE;
            (void)operations.Release(scratch);
            return false;
        }
        scratch->queueCurrentCompositeOwnerPrepared = true;
        row->QueuePayload().queueCurrentCompositeOwner =
            scratch->queueCurrentCompositeOwner;
        row->QueuePayload().queueCompletionFrame = row->hasZeroWorkCompletion
            ? std::max(completionFrame, row->zeroWorkCompletionFrame)
            : completionFrame;
        for (std::uint32_t index = 0;
             index < materialized.leafCount; ++index) {
            harken::KnownScheduleLeafV1 bound{};
            if (!engine.compositeCompletionOwners.CapturePreparedLeaf(
                    scratch->queueCurrentCompositeOwner, index, &bound) ||
                !engine.BindOriginalCompositeLedgerPreparation(scratch->voiceStarts[index],
                    scratch->queueCurrentOriginalComposite, index)) {
                context.result = VN_NO_VOICE;
                (void)operations.Release(scratch);
                return false;
            }
            scratch->queueCompletionMutationCount = index + 1u;
            engine.MutablePlayableMember(memberBase + index).nativeCompletion =
                bound.predicate;
        }
        if (!engine.PrepareOriginalCompositeLeafCompletionCommits(scratch->queueCurrentOriginalComposite)) {
            context.result = VN_NO_VOICE;
            (void)operations.Release(scratch);
            return false;
        }
    }
    if (directCurrentCandidate && row->QueuePayload().queueCompletionFrame != preSourceComplete) {
        context.result = VN_CAPABILITY_UNAVAILABLE;
        (void)operations.Release(scratch);
        return false;
    }
    if (hasContinuation) {
        if (!operations.CallPrepareImmediateActionQueueContinuation(scratch, program, initial, next, nullptr,
                retainedSuccessor ? &*retainedSuccessor : nullptr)) {
            context.result = VN_BACKPRESSURE;
            (void)operations.Release(scratch);
            return false;
        }
    }

    if (!operations.RecordStep(*row)) {
            (void)operations.Release(scratch);
            context.result = VN_DEVICE_ERROR;
            return false;
        }
    return true;
}

template <typename Operations, typename WorldView>
bool PrepareContainerNestedVariableControl(
    ContainerPreparationContext& context, Operations& operations,
    harken::EngineActionPlayScratch* scratch,
    const harken::PlayableRefV1& outerRoot,
    const harken::PlayableRefV1& nestedRoot,
    const harken::ContainerProgramViewV3& program,
    const WorldView& world,
    const harken::SelectionPathNodeV1* path,
    std::uint32_t pathCount) noexcept {
    if (scratch == nullptr || context.engine == nullptr || path == nullptr ||
        pathCount == 0 ||
        nestedRoot.kind != harken::PlayableKindV1::Container ||
        program.mode != harken::ContainerModeV1::VariableControl) {
        context.result = VN_CAPABILITY_UNAVAILABLE;
        return false;
    }
    harken::Engine& engine = *context.engine;
    const auto& planned = context.entry;
    const bool packVariableControl =
        std::is_same_v<WorldView, harken::PackPlaybackView>;
    scratch->variableControl = true;
    const auto fail = [&](VnResult result) noexcept {
        context.result = result;
        (void)operations.Release(scratch);
        return false;
    };

    harken::PlayableStartRequest outerRequest{};
    outerRequest.playbackRequest = context.playbackRequest;
    outerRequest.emitterOrigin = context.emitterOrigin;
    if (!operations.SealPrefix(*scratch, path, pathCount))
        return fail(VN_REVISION_CONFLICT);
    outerRequest.root = outerRoot;
    outerRequest.emitter = context.emitter;
    outerRequest.callerSeed = context.callerSeed;
    if (!operations.PrepareNestedOuterTree(
            engine, world, outerRequest, path, pathCount, scratch,
            context.actionFiring,
            planned.executionOrdinal)) {
        return fail(VN_CAPABILITY_UNAVAILABLE);
    }

    harken::PlayableRootMetadata metadata{};
    metadata.projectId = PlayableWorldProjectId(world);
    metadata.definitionKind = harken::PlayableKind::Container;
    metadata.definitionStableId = outerRoot.stableId;
    metadata.programSemanticFingerprint =
        outerRoot.expectedProgramSemanticFingerprint;
    metadata.worldGeneration = VariableControlWorldGeneration(world, nullptr);
    metadata.invocationEmitter = context.emitter;
    metadata.actionFiring =
        context.actionFiring;
    metadata.actionExecutionOrdinal = planned.executionOrdinal;
    if (!scratch->variableControlOuterRoot.Valid() ||
        !engine.playableInstances.SetPreparedRootMetadata(
            scratch->variableControlOuterRoot, PreparedServiceMetadata(metadata,
                engine.ResolvePlayableService(context.parentService)))) {
        return fail(VN_DEVICE_ERROR);
    }

    SharedVariableControlDecisionPlan decision{};
    if (CollectSharedVariableControlInputs(program, &decision) !=
        harken::GridEvaluationStatus::Ok) {
        return fail(VN_CAPABILITY_UNAVAILABLE);
    }
    if (!CheckDirectVariableControlInputs(context, decision)) return fail(context.result);
    if (!operations.PrepareVariables()) {
        return fail(context.result);
    }

    std::array<float, 64> values{};
    const harken::LogicCommitSequence overlaySequence =
        operations.CommitSequence(engine.logicCommits.Current());
    const bool immediateLane = context.initialVcUsesImmediateLane &&
        !VariableControlHasDynamicScheduleChildren(engine, world, program);
    const std::uint64_t overlayFrame =
        planned.deferredFrame != 0
            ? planned.deferredFrame
            : immediateLane ? ObserveVariableCall(engine).requestedEffectiveFrame
                            : context.admittedImmediateFrame;
    const bool materializedVariables = context.materializingDeferred &&
        context.materializationSequence != 0 && planned.deferredFrame != 0 &&
            !context.deferredChildIdentity.HasPreparation();
    const bool directInitialVariables = context.directRoot &&
        !VariableControlHasDynamicScheduleChildren(engine, world, program);
    const bool captureInitialVariables = !directInitialVariables && (context.originalSingleIssue.Valid() ||
        context.deferredChildIdentity.HasPreparation() || materializedVariables);
    ScopedActionVariableReadCut initialVariables{engine.variables};
    if (captureInitialVariables) {
        const bool captured = materializedVariables
            ? engine.variables.CaptureReadCut(context.emitter, context.ReadFrame(overlayFrame), context.materializationSequence,
                planned.executionOrdinal, &initialVariables.ref)
            : context.deferredParentFiring != 0
            ? engine.variables.CaptureActionReadCut(engine, context.emitter, context.ReadFrame(overlayFrame),
                context.deferredChildIdentity, planned.executionOrdinal, &initialVariables.ref)
            : engine.variables.CaptureActionReadCut(context.emitter, context.ReadFrame(overlayFrame),
                context.originalSingleIssue, planned.executionOrdinal, &initialVariables.ref, immediateLane);
        if (!captured) return fail(VN_BACKPRESSURE);
    }
    harken::BankVersionToken bank{};
    if (directInitialVariables) {
        if (!engine.variables.CaptureCurrentBank(context.emitter, decision.variableIds.data(),
                decision.variableCount, values.data(), &bank)) return fail(VN_BACKPRESSURE);
    } else if (captureInitialVariables) {
        if (!engine.variables.CaptureCurrentBank(context.emitter, nullptr, 0, nullptr, &bank))
            return fail(VN_BACKPRESSURE);
        const auto reader = engine.variables.ReadCutReader(initialVariables.ref);
        for (std::uint32_t input = 0; input < decision.variableCount; ++input)
            if (reader.Read(decision.variableIds[input], &values[input]) !=
                harken::VariableReadCutValueStatus::Value) return fail(VN_BACKPRESSURE);
    } else if (!engine.variables.CaptureCurrentBankWithPreparedOverlay(
            context.emitter, decision.variableIds.data(), decision.variableCount,
            context.ReadFrame(overlayFrame),
            overlaySequence, planned.executionOrdinal, values.data(),
            &bank)) {
        return fail(VN_BACKPRESSURE);
    }

    const harken::GridEvaluationStatus evaluation =
        PrepareSharedVariableControlDecision(
            engine, world, program, values.data(), decision.variableCount,
            &decision);
    if (evaluation != harken::GridEvaluationStatus::Ok) {
        return fail(evaluation == harken::GridEvaluationStatus::Capacity
                        ? VN_NO_VOICE
                        : VN_CAPABILITY_UNAVAILABLE);
    }
    const harken::DiscreteGridSelection* selectedPtr =
        decision.discreteMatched ? &decision.discrete : nullptr;

    auto* row = engine.PrepareFreePlayableService();
    if (row == nullptr) {
        return fail(VN_NO_VOICE);
    }
    harken::PlayableStartRequest nestedRequest = outerRequest;
    nestedRequest.root = nestedRoot;
    const harken::LogicCommitSequence currentSequence =
        engine.logicCommits.Current();
    if (currentSequence == UINT64_MAX) {
        return fail(VN_RUNTIME_RECREATE_REQUIRED);
    }
    if (captureInitialVariables) {
        if (scratch->storage.initialVariableCut.Valid() ||
            scratch->storage.initialVariableService != nullptr) return fail(VN_DEVICE_ERROR);
        scratch->storage.initialVariableService = &engine.variables;
        scratch->storage.initialVariableCut = std::exchange(initialVariables.ref, {});
        if (scratch->initialNativeForestOwner.Valid())
            scratch->initialReadCutOwner = {engine.actionPlayStorage.IndexOf(scratch->storage), scratch->storage.generation};
    }
    harken::PlayableStartResult prepared{};
    if constexpr (std::is_same_v<WorldView, harken::PackPlaybackView>) {
        prepared = operations.PrepareVariableInitial(
            engine, world, scratch->packLease, nestedRequest, program,
            selectedPtr, decision.weights.data(), decision.weightCount, bank,
            *row,
            operations.CommitSequence(currentSequence), metadata,
            scratch, context.startFrame,
            immediateLane,
            captureInitialVariables ? &scratch->storage.initialVariableCut : nullptr,
            harken::VariablePlaybackOrder{context.ReadFrame(overlayFrame), overlaySequence, planned.executionOrdinal});
    } else {
        prepared = operations.PrepareVariableInitial(
            engine, world, nestedRequest, program, selectedPtr,
            decision.weights.data(), decision.weightCount, bank, *row,
            operations.CommitSequence(currentSequence), metadata,
            scratch, context.startFrame,
            immediateLane,
            captureInitialVariables ? &scratch->storage.initialVariableCut : nullptr,
            harken::VariablePlaybackOrder{context.ReadFrame(overlayFrame), overlaySequence, planned.executionOrdinal});
    }
    if (prepared.status != harken::PlayableStartStatus::Accepted) {
        if (context.directFailure != nullptr) *context.directFailure = prepared.status;
        return fail(MapImmediateActionPlayStatus(prepared.status));
    }

    operations.BindAttemptOrigin(*scratch);
    scratch->row->Invocation().actionFiring = metadata.actionFiring;
    if (!scratch->row->parentService.Valid())
        scratch->row->Invocation().actionExecutionOrdinal = planned.executionOrdinal;
    if (captureInitialVariables && !immediateLane) {
        auto& initialCut = scratch->storage.initialVariableCut;
        const bool sourcesReady = materializedVariables || context.claimedResetOrder.Valid()
            ? engine.variables.PrepareReadCutSources(engine, initialCut)
            : context.deferredParentFiring != 0
            ? engine.variables.PrepareActionReadCutSources(engine, initialCut, context.deferredChildIdentity)
            : engine.variables.PrepareActionReadCutSources(engine, initialCut, context.originalSingleIssue);
        if (!sourcesReady || engine.variables.PublishReadCut(initialCut, context.ReadFrame(overlayFrame)) ==
                harken::VariableReadCutStatus::Failed) return fail(VN_BACKPRESSURE);
    }
    if (!operations.CallPromoteInitialVariableControlQueuesToLane(*scratch, metadata.actionFiring))
        return fail(VN_DEVICE_ERROR);
    if (!operations.RecordStep(*scratch->row)) {
            return fail(VN_DEVICE_ERROR);
        }
    return true;
}

template <typename Operations>
bool PrepareContainerExecution(
    ContainerPreparationContext& context, Operations& operations,
    harken::EngineActionPlayScratch* scratch) noexcept {
    if (scratch == nullptr || context.engine == nullptr) {
        return false;
    }
    harken::Engine& engine = *context.engine;
    scratch->initialMediaWaitAllowed = context.initialMediaWaitAllowed;
    const auto& planned = context.entry;
    const auto containerLoopAuthorityKind = (scratch->packLeaseOwned || scratch->packLeaseBorrowed)
        ? harken::PlayableExecutionAuthorityKind::Pack
        : context.worldAuthority;
    harken::PlayableWorldViewV1 world{};
    if (!(scratch->packLeaseOwned || scratch->packLeaseBorrowed)) {
        world = context.world;
    }
    const auto resolveSharedChild =
        [&](const harken::PlayableRefV1& parent, std::uint32_t ordinal,
            const harken::ContainerProgramViewV3** program,
            const harken::ContainerChildProgramViewV2** child,
            harken::PlayableRefV1* canonicalParent = nullptr,
            harken::PlayableRefV1* canonicalChild = nullptr) noexcept {
        if ((scratch->packLeaseOwned || scratch->packLeaseBorrowed)) {
            return ResolveSharedContainerStep(
                harken::PlayableExecutionAuthority::Pack(
                    scratch->packPlaybackView),
                scratch->packPlaybackView, parent, ordinal, program, child,
                canonicalParent, canonicalChild);
        }
        return ResolveSharedContainerStep(
            context.WorldAuthority(), world, parent,
            ordinal, program, child, canonicalParent, canonicalChild);
    };
    const auto resolveSharedProgramChild =
        [&](const harken::ContainerProgramViewV3& program,
            std::uint32_t ordinal,
            const harken::ContainerChildProgramViewV2** child,
            harken::PlayableRefV1* canonicalChild = nullptr) noexcept {
        const auto authority = (scratch->packLeaseOwned || scratch->packLeaseBorrowed)
            ? harken::PlayableExecutionAuthority::Pack(
                  scratch->packPlaybackView)
            : context.WorldAuthority();
        return ResolveSharedContainerChild(
            authority, program, ordinal, child, canonicalChild);
    };
    const auto authority = (scratch->packLeaseOwned || scratch->packLeaseBorrowed)
        ? harken::PlayableExecutionAuthority::Pack(scratch->packPlaybackView)
        : context.WorldAuthority();
    harken::PlayableRefV1 root = context.root;
    const harken::ContainerProgramViewV3* rootProgram = nullptr;
    const bool rootProgramResolved = (scratch->packLeaseOwned || scratch->packLeaseBorrowed)
        ? ResolveSharedContainerProgram(
              authority, scratch->packPlaybackView, root, &rootProgram)
        : ResolveSharedContainerProgram(authority, world, root, &rootProgram);
    if (!rootProgramResolved || rootProgram == nullptr ||
        rootProgram->programSemanticFingerprint !=
            root.expectedProgramSemanticFingerprint) {
        if ((scratch->packLeaseOwned || scratch->packLeaseBorrowed)) {
            (void)operations.ReleaseLease(scratch);
            context.result = VN_BAD_PACK;
            return false;
        }
        context.result = VN_UNKNOWN_ID;
        return false;
    }
    if (!operations.BindSelection(*scratch, root,
            (scratch->packLeaseOwned || scratch->packLeaseBorrowed) ? scratch->packPlaybackView.CompositeGeneration() : world.generation,
            (scratch->packLeaseOwned || scratch->packLeaseBorrowed) ? scratch->packPlaybackView.WorldSemanticFingerprint() :
                world.identity.runtimeSemanticFingerprint)) {
        (void)operations.ReleaseLease(scratch);
        context.result = VN_REVISION_CONFLICT;
        return false;
    }
    const bool singleImmediate = operations.AllowsSingleImmediateEntry();
    const bool immediateBatch = !singleImmediate && context.allowImmediateLane && !context.materializingDeferred &&
        context.playCount > 1 && !context.stopCount && !context.variableWriteCount &&
        !context.selectionResetCount && !context.queueResetCount && !context.queueReplacementCount &&
        !context.entry.deferredFrame && harken::detail::HasTimelineWorker(engine);
    if ((singleImmediate || immediateBatch) && !context.nativeFixedSelection &&
        (rootProgram->mode == harken::ContainerModeV1::Random ||
         rootProgram->mode == harken::ContainerModeV1::Sequence)) {
        harken::SelectionMemoryKeyV1 key{};
        key.world = scratch->storage.initialSelection.identity.world;
        key.containerStableId = rootProgram->containerStableId;
        key.programSemanticFingerprint = rootProgram->programSemanticFingerprint;
        key.memoryScope = rootProgram->memoryScope;
        if (key.memoryScope == harken::MemoryScopeV1::Emitter) {
            key.emitterSlot = static_cast<std::uint32_t>(context.emitter);
            key.emitterGeneration = static_cast<std::uint32_t>(context.emitter >> 32);
        }
        // Multi-Play actions reserve all roots in one pass. Resolve conflicts
        // with later speculative choices before reserving the first root.
        if (immediateBatch) {
            auto pending = engine.selectionMemory.Snapshot(key).pendingCount;
            while (pending && YieldFutureSelection(engine, key, context.admittedImmediateFrame)) {
                const auto remaining = engine.selectionMemory.Snapshot(key).pendingCount;
                if (remaining >= pending) break;
                pending = remaining;
            }
        } else {
            std::array<const harken::ContainerProgramViewV3*, harken::kSelectionPathNodeCapacity> programs{};
            programs[0] = rootProgram;
            std::uint32_t programCount = 1;
            bool staticSoundTree = true;
            for (std::uint32_t index = 0; staticSoundTree && index < programCount; ++index) {
                const auto& program = *programs[index];
                if (program.children == nullptr && program.childCount != 0) { staticSoundTree = false; break; }
                for (std::uint32_t member = 0; staticSoundTree && member < program.childCount; ++member) {
                    const auto& playable = program.children[member].playable;
                    if (playable.kind == harken::PlayableKindV1::Sound) continue;
                    const harken::ContainerProgramViewV3* nested = nullptr;
                    const bool resolved = playable.kind == harken::PlayableKindV1::Container &&
                        ((scratch->packLeaseOwned || scratch->packLeaseBorrowed)
                            ? ResolveSharedContainerProgram(authority, scratch->packPlaybackView, playable, &nested)
                            : ResolveSharedContainerProgram(authority, world, playable, &nested));
                    if (!resolved || nested == nullptr ||
                        (nested->mode != harken::ContainerModeV1::Random &&
                         nested->mode != harken::ContainerModeV1::Sequence)) { staticSoundTree = false; break; }
                    if (std::find(programs.begin(), programs.begin() + programCount, nested) !=
                        programs.begin() + programCount) continue;
                    if (programCount == programs.size()) { staticSoundTree = false; break; }
                    programs[programCount++] = nested;
                }
            }
            // A shared pending predecessor changes when this real factory may commit.
            if (staticSoundTree && engine.selectionMemory.Snapshot(key).pendingCount != 0)
                scratch->storage.initialSelection.preparation.mode = harken::EngineSelectionPreparationMode::PendingInitial;
        }
    }
    if (!operations.AllowMode(rootProgram->mode)) return false;
    if (rootProgram->mode == harken::ContainerModeV1::VariableControl) {
        const bool packVariableControl = (scratch->packLeaseOwned || scratch->packLeaseBorrowed);
        bool pendingInitialSelectionCandidate = context.multiVariableControlPendingSelection;
        if (!context.materializingDeferred && planned.deferredFrame == 0 && context.playCount == 1 &&
            context.selectionResetCount == 0 && context.queueResetCount == 0) {
            std::array<const harken::ContainerProgramViewV3*, harken::kSelectionPathNodeCapacity> programs{};
            programs[0] = rootProgram;
            std::uint32_t count = 1;
            bool staticTree = true, hasSelection = false;
            for (std::uint32_t index = 0; staticTree && index < count; ++index) {
                const auto& program = *programs[index];
                if (program.children == nullptr && program.childCount != 0) { staticTree = false; break; }
                for (std::uint32_t member = 0; staticTree && member < program.childCount; ++member) {
                    const auto& playable = program.children[member].playable;
                    if (playable.kind != harken::PlayableKindV1::Container) continue;
                    const harken::ContainerProgramViewV3* nested = nullptr;
                    const bool resolved = (scratch->packLeaseOwned || scratch->packLeaseBorrowed)
                        ? ResolveSharedContainerProgram(authority, scratch->packPlaybackView, playable, &nested)
                        : ResolveSharedContainerProgram(authority, world, playable, &nested);
                    if (!resolved || nested == nullptr ||
                        (nested->mode != harken::ContainerModeV1::Random &&
                         nested->mode != harken::ContainerModeV1::Sequence)) { staticTree = false; break; }
                    hasSelection = true;
                    if (std::find(programs.begin(), programs.begin() + count, nested) != programs.begin() + count) continue;
                    if (count == programs.size()) { staticTree = false; break; }
                    programs[count++] = nested;
                }
            }
            pendingInitialSelectionCandidate = staticTree && hasSelection;
        }
        const auto failVariableControl = [&](VnResult result) noexcept {
            if ((scratch->packLeaseOwned || scratch->packLeaseBorrowed)) {
                (void)operations.ReleaseLease(scratch);
            }
            context.result = result;
            return false;
        };
        if (!operations.SealPrefix(*scratch, nullptr, 0))
            return failVariableControl(VN_REVISION_CONFLICT);
        SharedVariableControlDecisionPlan decision{};
        if (CollectSharedVariableControlInputs(*rootProgram, &decision) !=
            harken::GridEvaluationStatus::Ok) {
            return failVariableControl(VN_CAPABILITY_UNAVAILABLE);
        }
        if (!CheckDirectVariableControlInputs(context, decision)) return failVariableControl(context.result);
        if (!operations.PrepareVariables()) {
            if ((scratch->packLeaseOwned || scratch->packLeaseBorrowed)) {
                (void)operations.ReleaseLease(scratch);
            }
            return false;
        }
        std::array<float, 64> values{};
        const harken::LogicCommitSequence overlaySequence =
            operations.CommitSequence(engine.logicCommits.Current());
        std::uint64_t overlayFrame =
            planned.deferredFrame != 0
                ? planned.deferredFrame
                : ObserveVariableCall(engine).requestedEffectiveFrame;
        ScopedActionVariableReadCut initialVariables{engine.variables};
        const bool nativeScheduleBranches = (scratch->packLeaseOwned || scratch->packLeaseBorrowed)
            ? VariableControlHasDynamicScheduleChildren(engine, scratch->packPlaybackView, *rootProgram)
            : VariableControlHasDynamicScheduleChildren(engine, world, *rootProgram);
        const bool directInitialVariables = context.directRoot && !nativeScheduleBranches;
        const bool registeredLaneVariables = !nativeScheduleBranches && planned.deferredFrame == 0 &&
            (context.multiVariableControlImmediateLane ||
             context.initialVcUsesImmediateLane);
        bool pendingRegisteredVariables = registeredLaneVariables;
        const bool materializedVariables = context.materializingDeferred &&
            context.materializationSequence != 0 && planned.deferredFrame != 0 &&
            !context.deferredChildIdentity.HasPreparation();
        bool captureInitialVariables = !directInitialVariables && (planned.deferredFrame != 0 || registeredLaneVariables) &&
            (context.originalSingleIssue.Valid() || context.deferredChildIdentity.HasPreparation() || materializedVariables);
        if (captureInitialVariables) {
            const bool captured = materializedVariables
                ? engine.variables.CaptureReadCut(context.emitter, context.ReadFrame(overlayFrame), context.materializationSequence,
                    planned.executionOrdinal, &initialVariables.ref)
                : context.deferredParentFiring != 0
                ? engine.variables.CaptureActionReadCut(engine, context.emitter, context.ReadFrame(overlayFrame),
                    context.deferredChildIdentity, planned.executionOrdinal, &initialVariables.ref)
                : engine.variables.CaptureActionReadCut(context.emitter, context.ReadFrame(overlayFrame),
                    context.originalSingleIssue, planned.executionOrdinal, &initialVariables.ref,
                    pendingRegisteredVariables);
            if (!captured) return failVariableControl(VN_BACKPRESSURE);
        }
        harken::BankVersionToken bank{};
        if (directInitialVariables) {
            if (!engine.variables.CaptureCurrentBank(context.emitter, decision.variableIds.data(),
                    decision.variableCount, values.data(), &bank)) return failVariableControl(VN_BACKPRESSURE);
        } else if (captureInitialVariables) {
            if (!engine.variables.CaptureCurrentBank(context.emitter, nullptr, 0, nullptr, &bank))
                return failVariableControl(VN_BACKPRESSURE);
            const auto reader = engine.variables.ReadCutReader(initialVariables.ref);
            for (std::uint32_t input = 0; input < decision.variableCount; ++input)
                if (reader.Read(decision.variableIds[input], &values[input]) !=
                    harken::VariableReadCutValueStatus::Value) return failVariableControl(VN_BACKPRESSURE);
        } else if (planned.initialVcSelectionCached) {
            const auto generation = (scratch->packLeaseOwned || scratch->packLeaseBorrowed)
                ? scratch->packLease.compositeGeneration : world.generation;
            if (planned.initialVcSelectionPackAuthority != (scratch->packLeaseOwned || scratch->packLeaseBorrowed) ||
                planned.initialVcSelectionWorldGeneration != generation ||
                planned.initialVcSelectionFingerprint != rootProgram->programSemanticFingerprint ||
                planned.initialVcSelectionSequence != overlaySequence ||
                planned.initialVcSelectionExecutionOrdinal != planned.executionOrdinal ||
                planned.initialVcSelectionValueCount != decision.variableCount ||
                !planned.initialVcSelectionBank.Valid())
                return failVariableControl(VN_REVISION_CONFLICT);
            values = planned.initialVcSelectionValues;
            bank = planned.initialVcSelectionBank;
        } else if (!engine.variables.CaptureCurrentBankWithPreparedOverlay(
                context.emitter, decision.variableIds.data(),
                decision.variableCount, context.ReadFrame(overlayFrame),
                overlaySequence, planned.executionOrdinal, values.data(),
                &bank)) {
            return failVariableControl(VN_BACKPRESSURE);
        }
        const auto evaluateSelection = [&]() noexcept {
            return (scratch->packLeaseOwned || scratch->packLeaseBorrowed)
                ? PrepareSharedVariableControlDecision(
                      engine, scratch->packPlaybackView, *rootProgram,
                      values.data(), decision.variableCount, &decision)
                : PrepareSharedVariableControlDecision(
                      engine, world, *rootProgram, values.data(),
                      decision.variableCount, &decision);
        };
        auto evaluation = evaluateSelection();
        if (evaluation != harken::GridEvaluationStatus::Ok) {
            return failVariableControl(
                evaluation == harken::GridEvaluationStatus::Capacity
                    ? VN_NO_VOICE
                    : VN_CAPABILITY_UNAVAILABLE);
        }
        const bool immediateLane = !scratch->storage.selectionProducer.Valid() &&
            !scratch->storage.musicSelection.enabled && !nativeScheduleBranches &&
            (context.multiVariableControlImmediateLane || context.initialVcUsesImmediateLane ||
             operations.EarlierWrites(*rootProgram, decision));
        if (pendingInitialSelectionCandidate && immediateLane)
            scratch->storage.initialSelection.preparation.mode =
                harken::EngineSelectionPreparationMode::PendingInitial;
        if (!pendingRegisteredVariables && planned.deferredFrame == 0 && immediateLane &&
            decision.discreteMatched && decision.weightCount != 0) {
            const auto* discrete = FindQueueChild(*rootProgram, decision.discrete.childStableOrdinal);
            const auto deterministic = [&context](const auto* child) noexcept {
                return child != nullptr && (child->playable.kind == harken::PlayableKindV1::Sound ||
                    child->playable.kind == harken::PlayableKindV1::Track ||
                    child->playable.kind == harken::PlayableKindV1::Segment ||
                    (context.multiVariableControlImmediateLane &&
                     child->playable.kind == harken::PlayableKindV1::Container));
            };
            if (scratch->storage.initialSelection.preparation.mode ==
                harken::EngineSelectionPreparationMode::PendingInitial) {
                pendingRegisteredVariables = true;
            } else {
                pendingRegisteredVariables = deterministic(discrete);
                for (std::uint32_t weight = 0; weight < decision.weightCount && pendingRegisteredVariables; ++weight)
                    pendingRegisteredVariables = deterministic(
                        FindQueueChild(*rootProgram, decision.weights[weight].childStableOrdinal));
            }
        }
        if (!directInitialVariables && !immediateLane && !captureInitialVariables &&
            (context.originalSingleIssue.Valid() || context.deferredChildIdentity.HasPreparation() || context.claimedResetOrder.Valid())) {
            // Fixed starts share the actual admitted read cut with their leaf bindings.
            overlayFrame = context.startFrame;
            const bool captured = context.claimedResetOrder.Valid()
                ? engine.variables.CaptureReadCut(context.emitter, context.ReadFrame(overlayFrame),
                    context.claimedResetOrder.Sequence(), planned.executionOrdinal, &initialVariables.ref)
                : context.deferredParentFiring != 0
                ? engine.variables.CaptureActionReadCut(engine, context.emitter, context.ReadFrame(overlayFrame),
                    context.deferredChildIdentity, planned.executionOrdinal, &initialVariables.ref)
                : engine.variables.CaptureActionReadCut(context.emitter, context.ReadFrame(overlayFrame),
                    context.originalSingleIssue, planned.executionOrdinal, &initialVariables.ref);
            if (!captured) return failVariableControl(VN_BACKPRESSURE);
            captureInitialVariables = true;
            const auto reader = engine.variables.ReadCutReader(initialVariables.ref);
            for (std::uint32_t input = 0; input < decision.variableCount; ++input)
                if (reader.Read(decision.variableIds[input], &values[input]) !=
                    harken::VariableReadCutValueStatus::Value) return failVariableControl(VN_BACKPRESSURE);
            evaluation = evaluateSelection();
            if (evaluation != harken::GridEvaluationStatus::Ok)
                return failVariableControl(evaluation == harken::GridEvaluationStatus::Capacity
                    ? VN_NO_VOICE : VN_CAPABILITY_UNAVAILABLE);
        }
        if (pendingRegisteredVariables) {
            if (!captureInitialVariables && !engine.variables.CaptureActionReadCut(context.emitter, context.ReadFrame(overlayFrame),
                    context.originalSingleIssue, planned.executionOrdinal, &initialVariables.ref, true))
                return failVariableControl(VN_BACKPRESSURE);
            captureInitialVariables = true;
            const auto reader = engine.variables.ReadCutReader(initialVariables.ref);
            for (std::uint32_t input = 0; input < decision.variableCount; ++input)
                if (reader.Read(decision.variableIds[input], &values[input]) !=
                    harken::VariableReadCutValueStatus::Value) return failVariableControl(VN_BACKPRESSURE);
            evaluation = evaluateSelection();
            if (evaluation != harken::GridEvaluationStatus::Ok)
                return failVariableControl(evaluation == harken::GridEvaluationStatus::Capacity
                    ? VN_NO_VOICE : VN_CAPABILITY_UNAVAILABLE);
        }
        const harken::DiscreteGridSelection* selectedPtr =
            decision.discreteMatched ? &decision.discrete : nullptr;
        harken::PlayableStartRequest request{};
        request.playbackRequest = context.playbackRequest;
        request.emitterOrigin = context.emitterOrigin;
        request.root = root;
        request.emitter = context.emitter;
        request.callerSeed = context.callerSeed;
        harken::PlayableRootMetadata metadata{};
        metadata.projectId = (scratch->packLeaseOwned || scratch->packLeaseBorrowed)
            ? scratch->packPlaybackView.ProjectId() : world.identity.projectId;
        metadata.definitionKind = harken::PlayableKind::Container;
        metadata.definitionStableId = root.stableId;
        metadata.programSemanticFingerprint =
            root.expectedProgramSemanticFingerprint;
        metadata.worldGeneration = (scratch->packLeaseOwned || scratch->packLeaseBorrowed)
            ? scratch->packLease.compositeGeneration : world.generation;
        metadata.invocationEmitter = context.emitter;
        metadata.actionFiring =
            context.actionFiring;
        metadata.actionExecutionOrdinal = planned.executionOrdinal;
        const harken::LogicCommitSequence currentSequence =
            engine.logicCommits.Current();
        if (currentSequence == UINT64_MAX) {
            return failVariableControl(VN_RUNTIME_RECREATE_REQUIRED);
        }
        auto* row = engine.PrepareFreePlayableService();
        if (row == nullptr) {
            return failVariableControl(VN_NO_VOICE);
        }
        if (captureInitialVariables) {
            if (scratch->storage.initialVariableCut.Valid() ||
                scratch->storage.initialVariableService != nullptr) return failVariableControl(VN_DEVICE_ERROR);
            scratch->storage.initialVariableService = &engine.variables;
            scratch->storage.initialVariableCut = std::exchange(initialVariables.ref, {});
            if (scratch->initialNativeForestOwner.Valid())
                scratch->initialReadCutOwner = {engine.actionPlayStorage.IndexOf(scratch->storage), scratch->storage.generation};
        }
        const harken::PlayableStartResult prepared = packVariableControl
            ? operations.PrepareVariableInitial(
                  engine, scratch->packPlaybackView, scratch->packLease,
                  request, *rootProgram, selectedPtr,
                  decision.weights.data(), decision.weightCount, bank, *row,
                  operations.CommitSequence(currentSequence), metadata,
                  scratch, context.startFrame,
                  immediateLane,
                  captureInitialVariables ? &scratch->storage.initialVariableCut : nullptr,
                  harken::VariablePlaybackOrder{context.ReadFrame(overlayFrame), overlaySequence, planned.executionOrdinal})
            : operations.PrepareVariableInitial(
                  engine, world, request, *rootProgram, selectedPtr,
                  decision.weights.data(), decision.weightCount, bank, *row,
                  operations.CommitSequence(currentSequence), metadata,
                  scratch, context.startFrame,
                  immediateLane,
                  captureInitialVariables ? &scratch->storage.initialVariableCut : nullptr,
                  harken::VariablePlaybackOrder{context.ReadFrame(overlayFrame), overlaySequence, planned.executionOrdinal});
        if (prepared.status != harken::PlayableStartStatus::Accepted) {
            if ((scratch->packLeaseOwned || scratch->packLeaseBorrowed)) {
                (void)operations.ReleaseLease(scratch);
            }
            if (context.directFailure != nullptr) *context.directFailure = prepared.status;
            context.result = MapImmediateActionPlayStatus(prepared.status);
            return false;
        }
        operations.BindAttemptOrigin(*scratch);
        scratch->row->Invocation().actionFiring = metadata.actionFiring;
        if (!scratch->row->parentService.Valid())
            scratch->row->Invocation().actionExecutionOrdinal = planned.executionOrdinal;
        if (captureInitialVariables && !pendingRegisteredVariables) {
            auto& initialCut = scratch->storage.initialVariableCut;
            const bool sourcesReady = materializedVariables || context.claimedResetOrder.Valid()
                ? engine.variables.PrepareReadCutSources(engine, initialCut)
                : context.deferredParentFiring != 0
                ? engine.variables.PrepareActionReadCutSources(engine, initialCut, context.deferredChildIdentity)
                : engine.variables.PrepareActionReadCutSources(engine, initialCut, context.originalSingleIssue);
            const bool published = sourcesReady && engine.variables.PublishReadCut(initialCut, context.ReadFrame(overlayFrame)) !=
                harken::VariableReadCutStatus::Failed;
            if (!published) {
                (void)operations.Release(scratch);
                context.result = VN_BACKPRESSURE;
                return false;
            }
        }
        if (!operations.CallPromoteInitialVariableControlQueuesToLane(*scratch, metadata.actionFiring)) {
            (void)operations.Release(scratch);
            context.result = VN_DEVICE_ERROR;
            return false;
        }
        if (!operations.RecordStep(*scratch->row)) {
                (void)operations.Release(scratch);
                context.result = VN_DEVICE_ERROR;
                return false;
            }
        return true;
    }
    if (rootProgram->mode == harken::ContainerModeV1::SequenceQueue ||
        rootProgram->mode == harken::ContainerModeV1::RandomQueue) {
        const harken::LogicCommitSequence currentSequence =
            engine.logicCommits.Current();
        if (currentSequence == UINT64_MAX) {
            context.result = VN_RUNTIME_RECREATE_REQUIRED;
engine.RequireRecreation(VN_RUNTIME_FAULT_GENERATION_EXHAUSTED);
            return false;
        }
        SharedInitialFrontier& queueFrontier = g_actionQueueFrontier;
        std::memset(&queueFrontier, 0, sizeof(queueFrontier));
        queueFrontier.status = SharedInitialFrontierStatus::CapabilityUnavailable;
        const SharedInitialFrontierRequest frontierRequest{
            {(scratch->packLeaseOwned || scratch->packLeaseBorrowed)
                 ? scratch->packLease.compositeGeneration
                 : world.generation,
             (scratch->packLeaseOwned || scratch->packLeaseBorrowed)
                 ? scratch->packPlaybackView.WorldSemanticFingerprint()
                 : world.identity.runtimeSemanticFingerprint,
             root.stableId, context.emitter,
             context.callerSeed,
             operations.CommitSequence(currentSequence)},
            nullptr, 0, engine.config.mixRate.SampleRate(),
            engine.config.maxKnownScheduleLeaves,
            harken::WorldCapacitySummaryV1{}.maxTrackSegmentScheduleDepth,
            context.sourceOffsetFrames != 0 || context.endFrame == UINT64_MAX ? UINT64_MAX :
                context.endFrame > context.startFrame ? context.endFrame - context.startFrame : 0, &context, scratch};
        const SharedInitialFrontierStatus frontierStatus =
            (scratch->packLeaseOwned || scratch->packLeaseBorrowed)
                ? PrepareSharedInitialFrontier(
                      engine, scratch->packPlaybackView, root, rootProgram,
                      nullptr, frontierRequest, &queueFrontier)
                : PrepareSharedInitialFrontier(
                      engine, world, root, rootProgram, nullptr,
                      frontierRequest, &queueFrontier);
        const auto* positionOwner = MusicQueuePositionOwner(engine, *scratch);
        if (frontierStatus == SharedInitialFrontierStatus::Ok && (context.sourceOffsetFrames != 0 || context.musicQueueExhausted) &&
            positionOwner != nullptr && !positionOwner->storage.musicQueuePositions.empty() && queueFrontier.current.kind == harken::PlayableKindV1::Sound &&
            queueFrontier.queue.frontier.status != harken::QueueSequenceStepStatus::Successor) {
            ContainerMixedTerminalRequest request{};
            request.outerRoot = root;
            request.terminal = queueFrontier.current;
            request.count = 1;
            request.ordinals[0] = queueFrontier.queue.frontier.initial.currentChildOrdinal;
            request.path[0] = MakeContainerSelectionPathNode(rootProgram->containerStableId, request.ordinals[0]);
            request.parentProgram = rootProgram;
            request.authoredChild = queueFrontier.authoredChild;
            if (PrepareContainerMixedScheduleTerminal(context, *scratch, request) != ContainerMixedTerminalResult::Prepared)
                return false;
            operations.BindAttemptOrigin(*scratch);
            return scratch->row != nullptr && operations.RecordStep(*scratch->row);
        }
        const bool delegateContainer = DelegatesInitialQueueChild(context, *scratch, queueFrontier, rootProgram);
        if (UsesInitialScheduleTerminal(*scratch, queueFrontier) || delegateContainer) {
            const auto mixed = TryPrepareContainerMixedTerminal(context, *scratch, root,
                queueFrontier, nullptr, 0, rootProgram, queueFrontier.authoredChild, delegateContainer);
            if (mixed == ContainerMixedTerminalResult::Prepared) {
                operations.BindAttemptOrigin(*scratch);
                if (scratch->row != nullptr && operations.RecordStep(*scratch->row)) return true;
                (void)operations.Release(scratch);
                return false;
            }
            if (mixed == ContainerMixedTerminalResult::Failed) {
                (void)operations.Release(scratch);
                return false;
            }
        }
        const bool markerOnlyFrontier =
            frontierStatus == SharedInitialFrontierStatus::ZeroWork &&
            queueFrontier.schedule.leafCount == 0 &&
            queueFrontier.schedule.hasZeroWorkCompletion;
        if ((frontierStatus != SharedInitialFrontierStatus::Ok &&
             !markerOnlyFrontier) ||
            queueFrontier.authoredChild == nullptr) {
            if (frontierStatus ==
                SharedInitialFrontierStatus::RuntimeRecreateRequired) {
                context.result = VN_RUNTIME_RECREATE_REQUIRED;
engine.RequireRecreation(queueFrontier.queue.failureCategory);
            } else if (frontierStatus ==
                       SharedInitialFrontierStatus::Capacity) {
                context.result = VN_NO_VOICE;
            } else {
                context.result = VN_CAPABILITY_UNAVAILABLE;
            }
            return false;
        }
        harken::PlayableRefV1 staticTerminal{};
        // The wrapper itself has no timing hint. For a fixed one-shot path,
        // let the real Sound supply its completion and keep every parent link.
        const bool staticQueueSound = !context.parentService.Valid() &&
            queueFrontier.queue.frontier.status == harken::QueueSequenceStepStatus::Successor &&
            rootProgram->queueSplice == harken::QueueSpliceV1::Butt && rootProgram->transitionProgramIndex == UINT32_MAX &&
            queueFrontier.authoredChild != nullptr &&
            queueFrontier.authoredChild->playable.kind == harken::PlayableKindV1::Container &&
            ((scratch->packLeaseOwned || scratch->packLeaseBorrowed)
                ? ResolveStaticQueueChildTerminal(scratch->packPlaybackView, queueFrontier.authoredChild->playable, &staticTerminal)
                : ResolveStaticQueueChildTerminal(world, queueFrontier.authoredChild->playable, &staticTerminal)) &&
            staticTerminal.kind == harken::PlayableKindV1::Sound;
        if (staticQueueSound) queueFrontier.signalOnlyNoOverlap = false;
        if (!AdmitDirectQueueFrontier(context, *scratch, queueFrontier)) return false;
        const bool randomQueue = queueFrontier.queue.randomQueue;
        const auto& randomSeed = queueFrontier.queue.randomSeed;
        const auto& initial = queueFrontier.queue.frontier.initial;
        const auto& resetInitial =
            queueFrontier.queue.frontier.resetInitial;
        const auto& next = queueFrontier.queue.frontier.next;
        const auto* selected = queueFrontier.authoredChild;
        const auto step = queueFrontier.queue.frontier.status;
        if (selected != nullptr &&
            selected->playable.kind == harken::PlayableKindV1::Container) {
            // Queue ownership stays on the root queue instance while the
            // selected Container is materialized as a normal child subtree.
            // Nested Random/Sequence decisions are prepared into the same
            // action transaction; the queue row is installed below against
            // the resolved leaf so its continuation remains authoritative.
            std::array<std::uint32_t, harken::kSelectionPathNodeCapacity>
                nestedOrdinals{};
        std::array<harken::SelectionPathNodeV1,
                       harken::kSelectionPathNodeCapacity>
                nestedPath{};
            std::uint32_t nestedCount = 1;
            const harken::ContainerProgramViewV3* nestedQueueProgram = nullptr;
            harken::EffectiveQueueState nestedQueueInitial{};
            harken::EffectiveQueueState nestedQueueResetInitial{};
            harken::EffectiveQueueState nestedQueueNext{};
            harken::RandomQueueSeedContext nestedQueueSeed{};
            bool nestedQueueRandom = false;
            bool nestedQueueHasContinuation = false;
            std::uint32_t nestedQueueCurrentOrdinal = 0;
            std::unique_ptr<SharedInitialFrontier> nestedQueueFrontierStorage(
                new (std::nothrow) SharedInitialFrontier{});
            if (!nestedQueueFrontierStorage) {
                harken::detail::RecordLogicAllocFailure(harken::detail::LogicAllocSite::FrontierOwnerLedgerStorage);
                context.result = VN_BACKPRESSURE;
                (void)operations.Release(scratch);
                return false;
            }
            auto& nestedQueueFrontier = *nestedQueueFrontierStorage;
            const harken::ContainerChildProgramViewV2*
                nestedTerminalAuthoredChild = selected;
            nestedOrdinals[0] = selected->stableChildOrdinal;
            nestedPath[0] = MakeContainerSelectionPathNode(
                rootProgram->containerStableId,
                selected->stableChildOrdinal);
            harken::PlayableRefV1 nestedCurrent = selected->playable;
            std::uint32_t nestedOccurrenceOrdinal =
                selected->stableChildOrdinal;
            const auto failNestedTraversal = [&](VnResult failure) noexcept {
                context.result = failure;
                (void)operations.Release(scratch);
            };
            const auto makeNestedTraversalRequest =
                [&](ContainerTraversalRequest* requestOut) noexcept {
                if (requestOut == nullptr ||
                    nestedCount >= nestedOrdinals.size() ||
                    operations.SelectionCount(*scratch) >=
                        scratch->selectionPlays.size()) {
                    context.result = VN_BACKPRESSURE;
                    (void)operations.Release(scratch);
                    return false;
                }
                *requestOut = {
                    scratch->storage.initialSelection.identity.world,
                    scratch->storage.initialSelection.identity.worldSemanticFingerprint,
                    scratch->storage.initialSelection.identity.rootStableId, context.emitter,
                    scratch->storage.initialSelection.identity.callerSeed,
                    scratch->storage.initialSelection.identity.acceptedPostOrdinal,
                    nestedCount, nestedPath.data(),
                    nestedOccurrenceOrdinal,
                    scratch->storage.initialSelection.identity.ticket,
                    scratch->storage.initialSelection.identity.eventBegin + operations.SelectionCount(*scratch),
                    scratch->storage.initialSelection.executeFrame, 0,
                    ContainerTraversalOwnership::PreparedToken, nullptr,
                    &scratch->selectionPlays[operations.SelectionCount(*scratch)], scratch->storage.initialSelection.preparation,
                    &scratch->storage.initialSelection.materializedOrdinals[operations.SelectionCount(*scratch)]};
                return operations.DecorateTraversal(*requestOut) &&
                    DecorateSelectionProducerRequest(engine, *scratch, *requestOut);
            };
            const auto handleNestedTraversalFailure =
                [&](const ContainerTraversalStep& traversal) noexcept {
                RecordDirectTraversalFailure(context, traversal);
                failNestedTraversal(
                    traversal.status ==
                            ContainerTraversalStatus::SelectionFailed
                        ? VN_BACKPRESSURE
                        : traversal.status ==
                                  ContainerTraversalStatus::ChildResolutionFailed
                            ? VN_BAD_CURRENT_WORLD
                            : VN_CAPABILITY_UNAVAILABLE);
            };
            const auto handleNestedSelection =
                [&](const ContainerTraversalStep& traversal) noexcept {
                if (scratch->storage.selectionProducer.Valid() || scratch->storage.musicSelection.enabled) {
                    auto* producer = ResolveSelectionProducer(engine, *scratch);
                    if (producer == nullptr) return ContainerTraversalDirective::Fail;
                    ++producer->storage.musicSelection.count;
                } else if (!operations.AcceptSelection(*scratch)) {
                    failNestedTraversal(VN_BACKPRESSURE);
                    return ContainerTraversalDirective::Fail;
                }
                nestedOrdinals[nestedCount] =
                    traversal.selectedChildOrdinal;
                nestedPath[nestedCount] = traversal.pathNode;
                ++nestedCount;
                nestedCurrent = traversal.canonicalChild;
                nestedTerminalAuthoredChild = traversal.child;
                nestedOccurrenceOrdinal =
                    traversal.selectedChildOrdinal;
                return ContainerTraversalDirective::Advance;
            };
            bool nestedMixedPrepared = false;
            const auto handleNestedQueue =
                [&](const ContainerTraversalStep& traversal) noexcept {
                if (traversal.program == nullptr || !operations.AllowMode(traversal.program->mode))
                    return ContainerTraversalDirective::Fail;
                if (traversal.program == nullptr) {
                    failNestedTraversal(VN_CAPABILITY_UNAVAILABLE);
                    return ContainerTraversalDirective::Fail;
                }
                const std::uint32_t prefixCount = nestedCount;
                const SharedInitialFrontierRequest nestedFrontierRequest{
                    {(scratch->packLeaseOwned || scratch->packLeaseBorrowed)
                         ? scratch->packLease.compositeGeneration
                         : world.generation,
                     (scratch->packLeaseOwned || scratch->packLeaseBorrowed)
                         ? scratch->packPlaybackView.WorldSemanticFingerprint()
                         : world.identity.runtimeSemanticFingerprint,
                     root.stableId, context.emitter,
                     context.callerSeed,
                     operations.CommitSequence(currentSequence)},
                    nestedOrdinals.data(), prefixCount,
                    engine.config.mixRate.SampleRate(),
                    engine.config.maxKnownScheduleLeaves,
                    harken::WorldCapacitySummaryV1{}
                        .maxTrackSegmentScheduleDepth,
            context.sourceOffsetFrames != 0 || context.endFrame == UINT64_MAX ? UINT64_MAX :
                context.endFrame > context.startFrame ? context.endFrame - context.startFrame : 0, &context, scratch};
                const SharedInitialFrontierStatus nestedStatus =
                    (scratch->packLeaseOwned || scratch->packLeaseBorrowed)
                        ? PrepareSharedInitialFrontier(
                              engine, scratch->packPlaybackView,
                              traversal.canonicalParent, traversal.program,
                              nullptr, nestedFrontierRequest,
                              &nestedQueueFrontier)
                        : PrepareSharedInitialFrontier(
                              engine, world, traversal.canonicalParent,
                              traversal.program, nullptr,
                              nestedFrontierRequest, &nestedQueueFrontier);
                const bool delegateContainer = DelegatesInitialQueueChild(context, *scratch, nestedQueueFrontier, traversal.program);
                if (UsesInitialScheduleTerminal(*scratch, nestedQueueFrontier) || delegateContainer) {
                    const auto mixed = TryPrepareContainerMixedTerminal(context, *scratch, root,
                        nestedQueueFrontier, nestedPath.data(), nestedCount, traversal.program,
                        nestedQueueFrontier.authoredChild, delegateContainer);
                    if (mixed == ContainerMixedTerminalResult::Prepared) {
                        operations.BindAttemptOrigin(*scratch);
                        if (scratch->row == nullptr || !operations.RecordStep(*scratch->row)) {
                            failNestedTraversal(VN_DEVICE_ERROR);
                            return ContainerTraversalDirective::Fail;
                        }
                        nestedMixedPrepared = true;
                        return ContainerTraversalDirective::Stop;
                    }
                    if (mixed == ContainerMixedTerminalResult::Failed) {
                        (void)operations.Release(scratch);
                        return ContainerTraversalDirective::Fail;
                    }
                }
                const bool nestedMarker = nestedStatus == SharedInitialFrontierStatus::ZeroWork &&
                    nestedQueueFrontier.schedule.hasZeroWorkCompletion;
                if ((nestedStatus != SharedInitialFrontierStatus::Ok && !nestedMarker) ||
                    nestedQueueFrontier.authoredChild == nullptr) {
                    if (nestedStatus == SharedInitialFrontierStatus::
                                            RuntimeRecreateRequired) {
engine.RequireRecreation(nestedQueueFrontier.queue.failureCategory);
                        failNestedTraversal(VN_RUNTIME_RECREATE_REQUIRED);
                    } else if (nestedStatus ==
                               SharedInitialFrontierStatus::Capacity) {
                        failNestedTraversal(VN_NO_VOICE);
                    } else {
                        failNestedTraversal(VN_CAPABILITY_UNAVAILABLE);
                    }
                    return ContainerTraversalDirective::Fail;
                }
                if (!AdmitDirectQueueFrontier(context, *scratch, nestedQueueFrontier)) {
                    (void)operations.Release(scratch);
                    return ContainerTraversalDirective::Fail;
                }
                nestedQueueProgram = traversal.program;
                nestedQueueInitial =
                    nestedQueueFrontier.queue.frontier.initial;
                nestedQueueResetInitial =
                    nestedQueueFrontier.queue.frontier.resetInitial;
                nestedQueueNext = nestedQueueFrontier.queue.frontier.next;
                nestedQueueSeed = nestedQueueFrontier.queue.randomSeed;
                nestedQueueRandom = nestedQueueFrontier.queue.randomQueue;
                nestedQueueHasContinuation =
                    nestedQueueFrontier.queue.frontier.status ==
                    harken::QueueSequenceStepStatus::Successor;
                nestedQueueCurrentOrdinal =
                    nestedQueueFrontier.queue.frontier.initial
                        .currentChildOrdinal;
                nestedPath[prefixCount] = MakeContainerSelectionPathNode(
                    traversal.program->containerStableId,
                    nestedQueueCurrentOrdinal);
                std::copy_n(nestedQueueFrontier.selectedOrdinals.begin(),
                            nestedQueueFrontier.selectionCount,
                            nestedOrdinals.begin());
                nestedCount = nestedQueueFrontier.selectionCount;
                nestedTerminalAuthoredChild =
                    nestedQueueFrontier.authoredChild;
                nestedCurrent = nestedQueueFrontier.current;
                nestedOccurrenceOrdinal = nestedQueueCurrentOrdinal;
                return ContainerTraversalDirective::Advance;
            };
            const auto handleNestedVariableControl =
                [&](const ContainerTraversalStep&) noexcept {
                return ContainerTraversalDirective::Stop;
            };
            const auto driveNestedTraversal = [&](const auto& view) noexcept {
                return DriveSharedContainerTraversal(
                    engine, authority, view, &nestedCurrent,
                    makeNestedTraversalRequest, handleNestedTraversalFailure,
                    handleNestedSelection, handleNestedQueue,
                    handleNestedVariableControl);
            };
            if (!((scratch->packLeaseOwned || scratch->packLeaseBorrowed)
                      ? driveNestedTraversal(scratch->packPlaybackView)
                      : driveNestedTraversal(world))) {
                return false;
            }
            if (nestedMixedPrepared) return true;
            if (nestedCurrent.kind == harken::PlayableKindV1::Container) {
                const harken::ContainerProgramViewV3* nestedControl = nullptr;
                const bool resolved = (scratch->packLeaseOwned || scratch->packLeaseBorrowed)
                    ? ResolveSharedContainerProgram(authority, scratch->packPlaybackView, nestedCurrent, &nestedControl)
                    : ResolveSharedContainerProgram(authority, world, nestedCurrent, &nestedControl);
                if (!resolved || nestedControl == nullptr || nestedControl->mode != harken::ContainerModeV1::VariableControl)
                    return false;
                return (scratch->packLeaseOwned || scratch->packLeaseBorrowed)
                    ? PrepareContainerNestedVariableControl(context, operations, scratch,
                        root, nestedCurrent, *nestedControl, scratch->packPlaybackView, nestedPath.data(), nestedCount)
                    : PrepareContainerNestedVariableControl(context, operations, scratch,
                        root, nestedCurrent, *nestedControl, world, nestedPath.data(), nestedCount);
            }
            if (nestedCurrent.kind == harken::PlayableKindV1::Track ||
                nestedCurrent.kind == harken::PlayableKindV1::Segment) {
                if (nestedQueueProgram == nullptr) {
                    std::unique_ptr<SharedInitialFrontier> directFrontierStorage(
                        new (std::nothrow) SharedInitialFrontier{});
                    if (!directFrontierStorage) {
                        harken::detail::RecordLogicAllocFailure(harken::detail::LogicAllocSite::FrontierOwnerLedgerStorage);
                        context.result = VN_BACKPRESSURE;
                        (void)operations.Release(scratch);
                        return false;
                    }
                    auto& directFrontier = *directFrontierStorage;
                    const SharedInitialFrontierRequest
                        directFrontierRequest{
                            {}, nestedOrdinals.data(), nestedCount,
                            engine.config.mixRate.SampleRate(),
                            engine.config.maxKnownScheduleLeaves,
                            harken::WorldCapacitySummaryV1{}
                                .maxTrackSegmentScheduleDepth,
            context.sourceOffsetFrames != 0 || context.endFrame == UINT64_MAX ? UINT64_MAX :
                context.endFrame > context.startFrame ? context.endFrame - context.startFrame : 0, &context, scratch};
                    const SharedInitialFrontierStatus directStatus =
                        (scratch->packLeaseOwned || scratch->packLeaseBorrowed)
                            ? PrepareSharedInitialFrontier(
                                  engine, scratch->packPlaybackView,
                                  nestedCurrent, nullptr,
                                  nestedTerminalAuthoredChild,
                                  directFrontierRequest, &directFrontier)
                            : PrepareSharedInitialFrontier(
                                  engine, world, nestedCurrent, nullptr,
                                  nestedTerminalAuthoredChild,
                                  directFrontierRequest, &directFrontier);
                    if (UsesInitialScheduleTerminal(*scratch, directFrontier)) {
                        const auto mixed = TryPrepareContainerMixedTerminal(context, *scratch, root,
                            directFrontier, nestedPath.data(), nestedCount, nullptr, nestedTerminalAuthoredChild);
                        if (mixed == ContainerMixedTerminalResult::Prepared) {
                            operations.BindAttemptOrigin(*scratch);
                            if (scratch->row != nullptr && operations.RecordStep(*scratch->row)) return true;
                            (void)operations.Release(scratch);
                            return false;
                        }
                        if (mixed == ContainerMixedTerminalResult::Failed) {
                            (void)operations.Release(scratch);
                            return false;
                        }
                    }
                    const MaterializedScheduleSet& directMaterialized =
                        directFrontier.schedule;
                    const bool directMarker = directStatus == SharedInitialFrontierStatus::ZeroWork &&
                        directMaterialized.hasZeroWorkCompletion;
                    if ((directStatus != SharedInitialFrontierStatus::Ok && !directMarker) ||
                        (directMaterialized.leafCount == 0 && !directMarker) ||
                        directMaterialized.leafCount >
                            harken::kMaxKnownScheduleLeaves) {
                        context.result = directStatus ==
                                      SharedInitialFrontierStatus::Capacity
                            ? VN_NO_VOICE
                            : VN_CAPABILITY_UNAVAILABLE;
                        (void)operations.Release(scratch);
                        return false;
                    }
                    std::array<std::uint32_t,
                               harken::kSelectionPathNodeCapacity> treePath{};
                    std::copy_n(nestedOrdinals.data(), nestedCount,
                                treePath.data());
                    if (!operations.CallPrepareImmediateActionNestedQueueCompositeTree(scratch, root,
                            treePath.data(), nestedCount,
                            directMaterialized)) {
                        (void)operations.Release(scratch);
                        return false;
                    }
                    const harken::EffectiveQueueState emptyQueue{};
                    if (!PrepareContainerCompositeQueueChild(context, operations, scratch, root, *rootProgram,
                            *selected, directMaterialized, emptyQueue,
                            emptyQueue, emptyQueue, randomSeed, randomQueue,
                            step == harken::QueueSequenceStepStatus::Successor,
                            true, 0, 0, true)) {
                        return false;
                    }
                    scratch->row->selectionCount = nestedCount;
                    for (std::uint32_t pathIndex = 0;
                         pathIndex < nestedCount; ++pathIndex) {
                        scratch->row->selectionPath[pathIndex] =
                            nestedPath[pathIndex];
                        scratch->row->selectedChildOrdinals[pathIndex] =
                            nestedOrdinals[pathIndex];
                    }
                    return true;
                }
                const MaterializedScheduleSet& materialized =
                    nestedQueueFrontier.schedule;
                const harken::ContainerChildProgramViewV2* queueChild =
                    nestedQueueFrontier.authoredChild;
                if (queueChild == nullptr ||
                    !nestedQueueFrontier.hasSchedule ||
                    (materialized.leafCount == 0 && !materialized.hasZeroWorkCompletion) ||
                    materialized.leafCount > harken::kMaxKnownScheduleLeaves) {
                    context.result = VN_CAPABILITY_UNAVAILABLE;
                    (void)operations.Release(scratch);
                    return false;
                }
                std::array<std::uint32_t,
                           harken::kSelectionPathNodeCapacity> treePath{};
                std::copy_n(nestedOrdinals.data(), nestedCount,
                            treePath.data());
                if (!operations.CallPrepareImmediateActionNestedQueueCompositeTree(scratch, root,
                        treePath.data(), nestedCount, materialized)) {
                    (void)operations.Release(scratch);
                    return false;
                }
                harken::PlayableInstanceHandle queueOwner = 0;
                std::uint64_t queueOwnerEpoch = 0;
                harken::PlayableRefV1 cursor = root;
                std::uint32_t instanceIndex = 0;
                for (std::uint32_t pathIndex = 0;
                     pathIndex < nestedCount; ++pathIndex) {
                    if (cursor.stableId == nestedQueueProgram->containerStableId &&
                        cursor.expectedProgramSemanticFingerprint ==
                            nestedQueueProgram->programSemanticFingerprint) {
                        if (instanceIndex == 0) {
                            queueOwner = scratch->instance.Handle();
                            queueOwnerEpoch = scratch->instance.ScheduleEpoch();
                        } else {
                            const auto preparedIndex = instanceIndex;
                            queueOwner = scratch->playableTreeExecutor
                                .PreparedInstanceHandle(preparedIndex);
                            queueOwnerEpoch = scratch->playableTreeExecutor
                                .PreparedInstanceEpoch(preparedIndex);
                        }
                        break;
                    }
                    const harken::ContainerProgramViewV3* cursorProgram =
                        nullptr;
                    const harken::ContainerChildProgramViewV2* cursorChild =
                        nullptr;
                    if (!resolveSharedChild(
                            cursor, nestedOrdinals[pathIndex], &cursorProgram,
                            &cursorChild)) break;
                    ++instanceIndex;
                    cursor = cursorChild->playable;
                }
                if (queueOwner == 0 || queueOwnerEpoch == 0) {
                    context.result = VN_CAPABILITY_UNAVAILABLE;
                    (void)operations.Release(scratch);
                    return false;
                }
                if (!PrepareContainerCompositeQueueChild(context, operations, scratch, root,
                        *nestedQueueProgram, *queueChild, materialized,
                        nestedQueueInitial, nestedQueueResetInitial,
                        nestedQueueNext, nestedQueueSeed, nestedQueueRandom,
                        nestedQueueHasContinuation, true,
                        queueOwner, queueOwnerEpoch)) {
                    return false;
                }
                scratch->row->selectionCount = nestedCount;
                for (std::uint32_t pathIndex = 0; pathIndex < nestedCount;
                     ++pathIndex) {
                    scratch->row->selectionPath[pathIndex] = nestedPath[pathIndex];
                    scratch->row->selectedChildOrdinals[pathIndex] =
                        nestedOrdinals[pathIndex];
                }
                return true;
            }
            if (nestedCurrent.kind != harken::PlayableKindV1::Sound) {
                context.result = VN_CAPABILITY_UNAVAILABLE;
                (void)operations.Release(scratch);
                return false;
            }
            if (!PrepareContainerSingleLeaf(context, operations, scratch, root,
                    nestedOrdinals.data(), nestedCount,
                    harken::PlayableKind::Container, true,
                    nestedQueueProgram != nullptr || staticQueueSound,
                    staticQueueSound ? SingleLeafTree::StaticQueuePath : SingleLeafTree::Prepare)) {
                return false;
            }
            scratch->row->selectionCount = nestedCount;
            for (std::uint32_t pathIndex = 0; pathIndex < nestedCount;
                 ++pathIndex) {
                scratch->row->selectionPath[pathIndex] = nestedPath[pathIndex];
                scratch->row->selectedChildOrdinals[pathIndex] =
                    nestedOrdinals[pathIndex];
            }
            scratch->row->QueueRandomSeed() = randomSeed;
            scratch->row->queueRandomSeedValid = randomQueue;
            if (scratch->frontierInitialChild.Valid() && scratch->row->queueInstance.Valid()) return true;
            if (nestedQueueProgram != nullptr) {
                harken::PlayableInstanceHandle queueOwner = 0;
                std::uint64_t queueOwnerEpoch = 0;
                harken::PlayableRefV1 cursor = root;
                std::uint32_t instanceIndex = 0;
                for (std::uint32_t pathIndex = 0;
                     pathIndex < nestedCount; ++pathIndex) {
                    if (cursor.stableId == nestedQueueProgram->containerStableId &&
                        cursor.expectedProgramSemanticFingerprint ==
                            nestedQueueProgram->programSemanticFingerprint) {
                        if (instanceIndex == 0) {
                            queueOwner = scratch->instance.Handle();
                            queueOwnerEpoch = scratch->instance.ScheduleEpoch();
                        } else {
                            const auto preparedIndex = instanceIndex;
                            queueOwner = scratch->playableTreeExecutor
                                .PreparedInstanceHandle(preparedIndex);
                            queueOwnerEpoch = scratch->playableTreeExecutor
                                .PreparedInstanceEpoch(preparedIndex);
                        }
                        break;
            }
            const harken::ContainerProgramViewV3* cursorProgram = nullptr;
            const harken::ContainerChildProgramViewV2* cursorChild = nullptr;
            if (!resolveSharedChild(
                    cursor, nestedOrdinals[pathIndex], &cursorProgram,
                    &cursorChild)) break;
                    ++instanceIndex;
                    cursor = cursorChild->playable;
                }
                if (queueOwner == 0 || queueOwnerEpoch == 0) {
                    context.result = VN_CAPABILITY_UNAVAILABLE;
                    (void)operations.Release(scratch);
                    return false;
                }
                harken::QueueInstanceCreateRequest parentCreate{};
                parentCreate.projectId = (scratch->packLeaseOwned || scratch->packLeaseBorrowed)
                    ? scratch->packPlaybackView.ProjectId() : world.identity.projectId;
                parentCreate.world = (scratch->packLeaseOwned || scratch->packLeaseBorrowed)
                    ? scratch->packLease.compositeGeneration : world.generation;
                parentCreate.rootInstance = scratch->instance.Handle();
                parentCreate.containerStableId = rootProgram->containerStableId;
                parentCreate.programSemanticFingerprint =
                    rootProgram->programSemanticFingerprint;
                parentCreate.childCount = rootProgram->childCount;
                parentCreate.cycle = rootProgram->queueCycle;
                parentCreate.resumePosition = rootProgram->resumePosition != 0;
                parentCreate.resetEpoch = engine.transportEpochOwner.Current();
                parentCreate.emitterSlot = static_cast<std::uint32_t>(context.emitter);
                parentCreate.emitterGeneration = static_cast<std::uint32_t>(context.emitter >> 32);
                parentCreate.initial = initial;
                parentCreate.resetInitial = resetInitial;
                if (!engine.PrepareOriginalQueueAcquire(
                        parentCreate, &scratch->queueParentInstance,
                        &engine.originalPlayableServiceLifetimeHolders[scratch->row->identity.slot]) ||
                    !PrepareQueueInitializationReset(context.actionQueueInitialization, parentCreate, scratch->queueParentInstance)) {
                    context.result = VN_NO_VOICE;
                    (void)operations.Release(scratch);
                    return false;
                }
                scratch->row->QueuePayload().queueParentContainerStableId = rootProgram->containerStableId;
                scratch->row->QueuePayload().queueParentProgramSemanticFingerprint =
                    rootProgram->programSemanticFingerprint;
                scratch->row->QueueParentInitialState() = initial;
                scratch->row->QueueParentResetInitialState() = resetInitial;
                scratch->row->QueueParentRandomSeed() = randomSeed;
                scratch->row->queueParentRandomSeedValid = randomQueue;
                scratch->row->queueParentResumePosition = rootProgram->resumePosition != 0;
                if (!operations.CallPrepareImmediateActionQueueRoot(scratch, *nestedQueueProgram,
                        nestedQueueInitial, nestedQueueResetInitial,
                        nestedQueueHasContinuation, nestedQueueCurrentOrdinal,
                        nestedCurrent, queueOwner, queueOwnerEpoch)) {
                    if (scratch->prepared) {
                        (void)operations.Release(scratch);
                    }
                    return false;
                }
                scratch->row->queueNestedParentPending =
                    scratch->queueParentInstance.Valid() &&
                    scratch->row->queueNaturalEnd;
                scratch->row->QueueRandomSeed() = nestedQueueSeed;
                scratch->row->queueRandomSeedValid = nestedQueueRandom;
                return true;
            }
            if (!operations.CallPrepareImmediateActionQueueRoot(scratch, *rootProgram,
                    initial, resetInitial,
                    !scratch->frontierInitialChild.Valid() && step == harken::QueueSequenceStepStatus::Successor,
                    selected->stableChildOrdinal, nestedCurrent)) {
                if (scratch->prepared) {
                    (void)operations.Release(scratch);
                }
                return false;
            }
            if (scratch->frontierInitialChild.Valid()) {
                scratch->row->queueNaturalEnd = step == harken::QueueSequenceStepStatus::NaturalEnd;
                scratch->row->queueSignalOnlyNoOverlap = !scratch->row->queueNaturalEnd;
                return true;
            }
            if (step == harken::QueueSequenceStepStatus::Successor &&
                !operations.CallPrepareImmediateActionQueueContinuation(scratch, *rootProgram, initial, next)) {
                context.result = VN_BACKPRESSURE;
                (void)operations.Release(scratch);
                return false;
            }
            return true;
        }
        const bool soundChild =
            selected != nullptr &&
            selected->playable.kind == harken::PlayableKindV1::Sound &&
            !queueFrontier.hasSchedule;
        const bool compositeChild =
            selected != nullptr &&
            (selected->playable.kind == harken::PlayableKindV1::Track ||
             selected->playable.kind == harken::PlayableKindV1::Segment) &&
            (queueFrontier.hasSchedule || markerOnlyFrontier);
        if (!soundChild && !compositeChild) {
            context.result = VN_CAPABILITY_UNAVAILABLE;
            return false;
        }
        const MaterializedScheduleSet& materialized = queueFrontier.schedule;
        if (compositeChild) {
            if (!PrepareContainerCompositeQueueChild(context, operations, scratch, root, *rootProgram,
                    *selected, materialized, initial, resetInitial,
                    next, randomSeed, randomQueue,
                    step == harken::QueueSequenceStepStatus::Successor,
                    false, 0, 0, true)) {
                return false;
            }
            return true;
        }
        const std::array<std::uint32_t, 1> selectedOrdinals{
            selected->stableChildOrdinal};
        if (!PrepareContainerSingleLeaf(context, operations, scratch, root,
                selectedOrdinals.data(),
                static_cast<std::uint32_t>(selectedOrdinals.size()),
                harken::PlayableKind::Container, true, true)) {
            return false;
        }
        scratch->row->selectionCount = 1;
        scratch->row->selectedChildOrdinals[0] =
            selected->stableChildOrdinal;
        scratch->row->QueueRandomSeed() = randomSeed;
        scratch->row->queueRandomSeedValid = randomQueue;
        if (!operations.CallPrepareImmediateActionQueueRoot(scratch, *rootProgram,
                initial, resetInitial,
                step == harken::QueueSequenceStepStatus::Successor,
                selected->stableChildOrdinal, selected->playable)) {
            if (scratch->prepared) {
                (void)operations.Release(scratch);
            }
            return false;
        }
        if (step == harken::QueueSequenceStepStatus::Successor &&
            !operations.CallPrepareImmediateActionQueueContinuation(scratch, *rootProgram, initial, next)) {
            context.result = VN_BACKPRESSURE;
            if (scratch->prepared) {
                (void)operations.Release(scratch);
            }
            return false;
        }
        return true;
    }
    harken::PlayableRefV1 current = root;
    std::array<std::uint32_t, harken::kSelectionPathNodeCapacity>
        selectedOrdinals{};
    std::array<harken::SelectionPathNodeV1,
               harken::kSelectionPathNodeCapacity>
        path{};
    std::uint32_t selectionCount = 0;
    std::uint32_t incomingOccurrenceOrdinal = 0;
    const auto& selectionIdentity = scratch->storage.initialSelection.identity;
    const harken::LogicCommitSequence provisionalSequence = selectionIdentity.ticket;
    const std::uint64_t callerSeed = selectionIdentity.callerSeed;
    const harken::ContainerProgramViewV3* nestedQueueProgram = nullptr;
    const harken::ContainerChildProgramViewV2* nestedQueueSelected = nullptr;
    harken::EffectiveQueueState nestedQueueInitial{};
    harken::EffectiveQueueState nestedQueueResetInitial{};
    harken::EffectiveQueueState nestedQueueNext{};
    harken::RandomQueueSeedContext nestedQueueSeed{};
    bool nestedQueueRandom = false;
    bool nestedQueueHasContinuation = false;
    std::uint32_t nestedQueueCurrentOrdinal = 0;
    SharedInitialFrontier& nestedQueueFrontier = g_actionNestedQueueFrontier;
    std::memset(&nestedQueueFrontier, 0, sizeof(nestedQueueFrontier));
    nestedQueueFrontier.status =
        SharedInitialFrontierStatus::CapabilityUnavailable;
    const harken::ContainerProgramViewV3* terminalParentProgram = nullptr;
    const harken::ContainerChildProgramViewV2* terminalAuthoredChild = nullptr;
    const auto rollbackPrepared = [&]() noexcept {
        if (operations.SelectionCount(*scratch) != 0 || (scratch->packLeaseOwned || scratch->packLeaseBorrowed) ||
            scratch->prepared) {
            (void)operations.Release(scratch);
        }
    };

    const auto makeTraversalRequest =
        [&](ContainerTraversalRequest* requestOut) noexcept {
        if (requestOut == nullptr ||
            selectionCount >= harken::kSelectionPathNodeCapacity ||
            operations.SelectionCount(*scratch) >= scratch->selectionPlays.size()) {
            context.result = VN_BACKPRESSURE;
            rollbackPrepared();
            return false;
        }
        *requestOut = {
            selectionIdentity.world, selectionIdentity.worldSemanticFingerprint,
            selectionIdentity.rootStableId, context.emitter, callerSeed, selectionIdentity.acceptedPostOrdinal,
            selectionCount,
            selectionCount == 0 ? nullptr : path.data(),
            incomingOccurrenceOrdinal, provisionalSequence,
            scratch->storage.initialSelection.identity.eventBegin + operations.SelectionCount(*scratch),
            scratch->storage.initialSelection.executeFrame, 0,
            ContainerTraversalOwnership::PreparedToken, nullptr,
            &scratch->selectionPlays[operations.SelectionCount(*scratch)], scratch->storage.initialSelection.preparation,
            &scratch->storage.initialSelection.materializedOrdinals[operations.SelectionCount(*scratch)]};
        return operations.DecorateTraversal(*requestOut) &&
            DecorateSelectionProducerRequest(engine, *scratch, *requestOut);
    };
    const auto handleTraversalFailure =
        [&](const ContainerTraversalStep& traversal) noexcept {
        context.result =
            traversal.status == ContainerTraversalStatus::UnknownProgram
                ? ((scratch->packLeaseOwned || scratch->packLeaseBorrowed) ? VN_BAD_PACK : VN_UNKNOWN_ID)
                : traversal.status ==
                          ContainerTraversalStatus::SelectionFailed &&
                      traversal.selectionStatus ==
                          harken::SelectionMemoryStatusV1::Capacity
                    ? VN_BACKPRESSURE
                    : traversal.status ==
                              ContainerTraversalStatus::SelectionFailed &&
                          traversal.selectionStatus ==
                              harken::SelectionMemoryStatusV1::
                                  RuntimeRecreateRequired
                        ? VN_RUNTIME_RECREATE_REQUIRED
                        : traversal.status ==
                                  ContainerTraversalStatus::SelectionFailed &&
                              traversal.selectionStatus ==
                                  harken::SelectionMemoryStatusV1::
                                      SequenceComplete
                            ? VN_CAPABILITY_UNAVAILABLE
                            : traversal.status ==
                                      ContainerTraversalStatus::EmitterRequired
                                ? VN_INVALID_ARG
                                : traversal.status ==
                                          ContainerTraversalStatus::
                                              UnsupportedMode
                                    ? VN_CAPABILITY_UNAVAILABLE
                                    : VN_BAD_CURRENT_WORLD;
        RecordDirectTraversalFailure(context, traversal);
        rollbackPrepared();
    };
    const auto handleSelection =
        [&](const ContainerTraversalStep& traversal) noexcept {
        if (selectionCount == 0 && scratch->row != nullptr &&
            scratch->selectionPlayCount < scratch->selectionPlays.size() &&
            scratch->selectionPlays[scratch->selectionPlayCount].Valid()) {
            scratch->row->selectionSeedProbe =
                engine.selectionMemory.PreparedPlaySeedProbe(
                    scratch->selectionPlays[scratch->selectionPlayCount]);
        }
        if (scratch->storage.selectionProducer.Valid() || scratch->storage.musicSelection.enabled) {
            auto* producer = ResolveSelectionProducer(engine, *scratch);
            if (producer == nullptr) return ContainerTraversalDirective::Fail;
            auto& choices = producer->storage.musicSelection;
            if (selectionCount == 0 && scratch->row != nullptr)
                scratch->row->selectionSeedProbe = engine.selectionMemory.PreparedPlaySeedProbe(choices.prepared[choices.count]);
            ++choices.count;
        } else if (!operations.AcceptSelection(*scratch)) {
            context.result = VN_BACKPRESSURE;
            rollbackPrepared();
            return ContainerTraversalDirective::Fail;
        }
        selectedOrdinals[selectionCount] = traversal.selectedChildOrdinal;
        path[selectionCount] = traversal.pathNode;
        ++selectionCount;
        terminalParentProgram = traversal.program;
        terminalAuthoredChild = traversal.child;
        current = traversal.canonicalChild;
        incomingOccurrenceOrdinal = traversal.selectedChildOrdinal;
        return ContainerTraversalDirective::Advance;
    };
    bool mixedTerminalPrepared = false;
    const auto preparePendingNativeTerminal = [&](const ContainerTraversalStep& traversal) noexcept {
        if (selectionCount == 0 || !scratch->initialForestPublication ||
            (!context.initialNativeForestOwner.Valid() && !context.queueSignalEntryOwner.Valid()) ||
            (context.queueSignalEntryOwner.Valid() && FindFrontierAttempt(engine, context.queueSignalEntryOwner) == scratch))
            return ContainerMixedTerminalResult::NotHandled;
        if (auto* owner = FindFrontierAttempt(engine, context.initialNativeForestOwner);
            owner && owner->row && owner->row->InvocationValid() &&
            owner->row->Invocation().actionFiring != 0 && owner->row->startFrame == context.startFrame)
            return ContainerMixedTerminalResult::NotHandled;
        const auto earliest = QueueEarliestContinuationFrame(engine);
        const auto block = static_cast<std::uint64_t>(engine.config.blockFrames);
        if (block == 0 || earliest > UINT64_MAX - block || context.startFrame < earliest + block)
            return ContainerMixedTerminalResult::NotHandled;
        if (traversal.program == nullptr || context.prepareMixedTerminal == nullptr ||
            (traversal.program->mode != harken::ContainerModeV1::VariableControl &&
             traversal.program->mode != harken::ContainerModeV1::RandomQueue &&
             traversal.program->mode != harken::ContainerModeV1::SequenceQueue))
            return ContainerMixedTerminalResult::Failed;
        ContainerMixedTerminalRequest request{};
        request.outerRoot = root;
        request.terminal = traversal.canonicalParent;
        request.count = selectionCount;
        request.pendingNativeEntry = true;
        std::copy_n(selectedOrdinals.begin(), selectionCount, request.ordinals.begin());
        std::copy_n(path.begin(), selectionCount, request.path.begin());
        const auto result = context.prepareMixedTerminal(context, *scratch, request);
        if (result != ContainerMixedTerminalResult::Prepared) return result;
        operations.BindAttemptOrigin(*scratch);
        if (scratch->row == nullptr || !operations.RecordStep(*scratch->row))
            return ContainerMixedTerminalResult::Failed;
        mixedTerminalPrepared = true;
        return result;
    };
    const auto handleQueue =
        [&](const ContainerTraversalStep& traversal) noexcept {
        const auto pending = preparePendingNativeTerminal(traversal);
        if (pending == ContainerMixedTerminalResult::Prepared) return ContainerTraversalDirective::Stop;
        if (pending == ContainerMixedTerminalResult::Failed) {
            rollbackPrepared();
            return ContainerTraversalDirective::Fail;
        }
        if (traversal.program == nullptr || !operations.AllowMode(traversal.program->mode))
            return ContainerTraversalDirective::Fail;
        if (traversal.program == nullptr) {
            context.result = VN_CAPABILITY_UNAVAILABLE;
            rollbackPrepared();
            return ContainerTraversalDirective::Fail;
        }
        const SharedInitialFrontierRequest frontierRequest{
            {(scratch->packLeaseOwned || scratch->packLeaseBorrowed)
                 ? scratch->packLease.compositeGeneration
                 : world.generation,
             (scratch->packLeaseOwned || scratch->packLeaseBorrowed)
                 ? scratch->packPlaybackView.WorldSemanticFingerprint()
                 : world.identity.runtimeSemanticFingerprint,
             root.stableId, context.emitter, callerSeed, provisionalSequence},
            selectionCount == 0 ? nullptr : selectedOrdinals.data(),
             selectionCount, engine.config.mixRate.SampleRate(),
             engine.config.maxKnownScheduleLeaves,
             harken::WorldCapacitySummaryV1{}.maxTrackSegmentScheduleDepth,
            context.sourceOffsetFrames != 0 || context.endFrame == UINT64_MAX ? UINT64_MAX :
                context.endFrame > context.startFrame ? context.endFrame - context.startFrame : 0, &context, scratch};
        const SharedInitialFrontierStatus frontierStatus =
            (scratch->packLeaseOwned || scratch->packLeaseBorrowed)
                ? PrepareSharedInitialFrontier(
                      engine, scratch->packPlaybackView,
                      traversal.canonicalParent, traversal.program, nullptr,
                      frontierRequest, &nestedQueueFrontier)
                : PrepareSharedInitialFrontier(
                      engine, world, traversal.canonicalParent,
                      traversal.program, nullptr, frontierRequest,
                      &nestedQueueFrontier);
        // Preserve a real Queue child edge before selecting inside an ordinary
        // wrapper. Music SourceExit retires that same selected subtree.
        const bool delegateContainer = DelegatesInitialQueueChild(context, *scratch, nestedQueueFrontier, traversal.program);
        if (UsesInitialScheduleTerminal(*scratch, nestedQueueFrontier) || delegateContainer) {
            const auto mixed = TryPrepareContainerMixedTerminal(context, *scratch, root,
                nestedQueueFrontier, path.data(), selectionCount, traversal.program,
                nestedQueueFrontier.authoredChild, delegateContainer);
            if (mixed == ContainerMixedTerminalResult::Prepared) {
                operations.BindAttemptOrigin(*scratch);
                if (scratch->row == nullptr || !operations.RecordStep(*scratch->row)) {
                    rollbackPrepared();
                    return ContainerTraversalDirective::Fail;
                }
                mixedTerminalPrepared = true;
                return ContainerTraversalDirective::Stop;
            }
            if (mixed == ContainerMixedTerminalResult::Failed) {
                rollbackPrepared();
                return ContainerTraversalDirective::Fail;
            }
        }
        const bool nestedMarker = frontierStatus == SharedInitialFrontierStatus::ZeroWork &&
            nestedQueueFrontier.schedule.hasZeroWorkCompletion;
        if ((frontierStatus != SharedInitialFrontierStatus::Ok && !nestedMarker) ||
            nestedQueueFrontier.authoredChild == nullptr) {
            context.result = frontierStatus ==
                                  SharedInitialFrontierStatus::
                                      RuntimeRecreateRequired
                              ? VN_RUNTIME_RECREATE_REQUIRED
                              : frontierStatus ==
                                        SharedInitialFrontierStatus::Capacity
                                    ? VN_NO_VOICE
                                    : VN_CAPABILITY_UNAVAILABLE;
            if (frontierStatus == SharedInitialFrontierStatus::
                                      RuntimeRecreateRequired) {
engine.RequireRecreation(nestedQueueFrontier.queue.failureCategory);
            }
            rollbackPrepared();
            return ContainerTraversalDirective::Fail;
        }
        if (!AdmitDirectQueueFrontier(context, *scratch, nestedQueueFrontier)) {
            rollbackPrepared();
            return ContainerTraversalDirective::Fail;
        }
        nestedQueueProgram = traversal.program;
        nestedQueueSelected = nestedQueueFrontier.authoredChild;
        nestedQueueInitial = nestedQueueFrontier.queue.frontier.initial;
        nestedQueueResetInitial =
            nestedQueueFrontier.queue.frontier.resetInitial;
        nestedQueueNext = nestedQueueFrontier.queue.frontier.next;
        nestedQueueSeed = nestedQueueFrontier.queue.randomSeed;
        nestedQueueRandom = nestedQueueFrontier.queue.randomQueue;
        nestedQueueCurrentOrdinal =
            nestedQueueFrontier.queue.frontier.initial.currentChildOrdinal;
        nestedQueueHasContinuation =
            nestedQueueFrontier.queue.frontier.status ==
            harken::QueueSequenceStepStatus::Successor;
        std::copy_n(nestedQueueFrontier.selectedOrdinals.begin(),
                    nestedQueueFrontier.selectionCount,
                    selectedOrdinals.begin());
        path[selectionCount] = MakeContainerSelectionPathNode(
            traversal.program->containerStableId,
            nestedQueueCurrentOrdinal);
        selectionCount = nestedQueueFrontier.selectionCount;
        terminalParentProgram = traversal.program;
        terminalAuthoredChild = nestedQueueSelected;
        current = nestedQueueFrontier.current;
        incomingOccurrenceOrdinal = nestedQueueCurrentOrdinal;
        return ContainerTraversalDirective::Advance;
    };
    const auto handleVariableControl =
        [&](const ContainerTraversalStep& traversal) noexcept {
        const auto pending = preparePendingNativeTerminal(traversal);
        if (pending == ContainerMixedTerminalResult::Failed) {
            rollbackPrepared();
            return ContainerTraversalDirective::Fail;
        }
        current = traversal.canonicalParent;
        return ContainerTraversalDirective::Stop;
    };
    const auto driveTraversal = [&](const auto& view) noexcept {
        return DriveSharedContainerTraversal(
            engine, authority, view, &current, makeTraversalRequest,
            handleTraversalFailure, handleSelection, handleQueue,
            handleVariableControl);
    };
    if (!((scratch->packLeaseOwned || scratch->packLeaseBorrowed)
              ? driveTraversal(scratch->packPlaybackView)
              : driveTraversal(world))) {
        return false;
    }
    if (mixedTerminalPrepared) return true;
    const bool sharedSelectedTerminal = context.scheduleSourceCohort != nullptr &&
        context.scheduleChild != nullptr && context.scheduleChild->sourceCohort == context.scheduleSourceCohort;
    const bool queueSignalControl = current.kind == harken::PlayableKindV1::Container &&
        context.queueSignalEntryOwner.Valid();
    if ((context.sourceOffsetFrames != 0 || context.preparedScheduleRoot != nullptr || sharedSelectedTerminal || queueSignalControl) &&
        selectionCount != 0 && nestedQueueProgram == nullptr) {
        ContainerMixedTerminalRequest request{};
        request.outerRoot = root;
        request.terminal = current;
        request.count = selectionCount;
        request.sharedSelectedTerminal = sharedSelectedTerminal;
        std::copy_n(selectedOrdinals.begin(), selectionCount, request.ordinals.begin());
        std::copy_n(path.begin(), selectionCount, request.path.begin());
        request.parentProgram = terminalParentProgram;
        request.authoredChild = terminalAuthoredChild;
        if (context.prepareMixedTerminal == nullptr ||
            context.prepareMixedTerminal(context, *scratch, request) != ContainerMixedTerminalResult::Prepared) {
            rollbackPrepared();
            return false;
        }
        operations.BindAttemptOrigin(*scratch);
        if (scratch->row != nullptr && operations.RecordStep(*scratch->row)) return true;
        rollbackPrepared();
        return false;
    }
    const auto configureContainerLoopState =
        [&](std::uint32_t activeLeafReservationIndex) noexcept {
        if (scratch->row == nullptr || selectionCount == 0 ||
            selectionCount > scratch->row->selectionPath.size() ||
            activeLeafReservationIndex >=
                scratch->playableTreeExecutor.InstanceReservationCount()) {
            return false;
        }
        auto& row = *scratch->row;
        row.selectionCount = selectionCount;
        std::copy_n(path.begin(), selectionCount, row.selectionPath.begin());
        std::copy_n(selectedOrdinals.begin(), selectionCount,
                    row.selectedChildOrdinals.begin());
        if (scratch->selectionPlayCount != 0 &&
            scratch->selectionPlays[0].Valid()) {
            row.selectionSeedProbe =
                engine.selectionMemory.PreparedPlaySeedProbe(
                    scratch->selectionPlays[0]);
        }
        row.containerLoopAuthorityKind = containerLoopAuthorityKind;
        row.ContainerLoopWorld() = (scratch->packLeaseOwned || scratch->packLeaseBorrowed)
            ? harken::PlayableWorldViewV1{}
            : world;
        row.ordinaryLifecycleOwned = false;
        row.containerInstanceCount = 1;
        row.containerInstances[0] = row.ownerInstance;
        harken::PlayableRefV1 cursor = root;
        for (std::uint32_t index = 0; index < selectionCount; ++index) {
            const harken::ContainerProgramViewV3* program = nullptr;
            const harken::ContainerChildProgramViewV2* child = nullptr;
            if (!resolveSharedChild(
                    cursor, selectedOrdinals[index], &program, &child) ||
                program == nullptr || child == nullptr) {
                return false;
            }
            if (program->mode == harken::ContainerModeV1::Random ||
                program->mode == harken::ContainerModeV1::Sequence) {
                row.ordinaryLifecycleOwned = true;
            }
            if (child->playable.kind ==
                harken::PlayableKindV1::Container) {
                if (index >= scratch->playableTreeExecutor.
                                 InstanceReservationCount() ||
                    row.containerInstanceCount >=
                        row.containerInstances.size()) {
                    return false;
                }
                row.containerInstances[row.containerInstanceCount++] =
                    scratch->playableTreeExecutor.PreparedInstanceHandle(
                        index);
            }
            cursor = child->playable;
        }
        row.activeLeafInstance =
            scratch->playableTreeExecutor.PreparedInstanceHandle(
                activeLeafReservationIndex);
        return row.activeLeafInstance != 0;
    };

    if (current.kind == harken::PlayableKindV1::Container) {
        const harken::ContainerProgramViewV3* nestedProgram = nullptr;
        harken::PlayableRefV1 canonicalCurrent{};
        const bool nestedProgramResolved = (scratch->packLeaseOwned || scratch->packLeaseBorrowed)
            ? ResolveSharedContainerProgram(
                  authority, scratch->packPlaybackView, current,
                  &nestedProgram, &canonicalCurrent)
            : ResolveSharedContainerProgram(
                  authority, world, current, &nestedProgram,
                  &canonicalCurrent);
        if (nestedProgramResolved && nestedProgram != nullptr &&
            nestedProgram->mode == harken::ContainerModeV1::VariableControl) {
            const bool prepared = (scratch->packLeaseOwned || scratch->packLeaseBorrowed)
                ? PrepareContainerNestedVariableControl(context, operations, scratch, root, current,
                      *nestedProgram, scratch->packPlaybackView,
                      path.data(), selectionCount)
                : PrepareContainerNestedVariableControl(context, operations, scratch, root, current,
                      *nestedProgram, world, path.data(), selectionCount);
            return prepared;
        }
    }
    if (nestedQueueProgram != nullptr &&
        (current.kind == harken::PlayableKindV1::Track ||
         current.kind == harken::PlayableKindV1::Segment)) {
        const MaterializedScheduleSet& materialized =
            nestedQueueFrontier.schedule;
        if (!operations.CallPrepareImmediateActionNestedQueueCompositeTree(scratch, root,
                selectedOrdinals.data(), selectionCount,
                materialized)) {
            rollbackPrepared();
            return false;
        }
        harken::PlayableInstanceHandle queueOwner = 0;
        std::uint64_t queueOwnerEpoch = 0;
        harken::PlayableRefV1 cursor = root;
        std::uint32_t instanceIndex = 0;
        for (std::uint32_t pathIndex = 0; pathIndex < selectionCount;
             ++pathIndex) {
            if (cursor.stableId == nestedQueueProgram->containerStableId &&
                cursor.expectedProgramSemanticFingerprint ==
                    nestedQueueProgram->programSemanticFingerprint) {
                if (instanceIndex == 0) {
                    queueOwner = scratch->instance.Handle();
                    queueOwnerEpoch = scratch->instance.ScheduleEpoch();
                } else {
                    const auto preparedIndex = (scratch->packLeaseOwned || scratch->packLeaseBorrowed)
                        ? instanceIndex - 1u : instanceIndex;
                    queueOwner = scratch->playableTreeExecutor
                        .PreparedInstanceHandle(preparedIndex);
                    queueOwnerEpoch = scratch->playableTreeExecutor
                        .PreparedInstanceEpoch(preparedIndex);
                }
                break;
            }
            const harken::ContainerProgramViewV3* cursorProgram = nullptr;
            const harken::ContainerChildProgramViewV2* cursorChild = nullptr;
            if (!resolveSharedChild(
                    cursor, selectedOrdinals[pathIndex], &cursorProgram,
                    &cursorChild)) break;
            ++instanceIndex;
            cursor = cursorChild->playable;
        }
        if (queueOwner == 0 || queueOwnerEpoch == 0 ||
            !PrepareContainerCompositeQueueChild(context, operations, scratch, root, *nestedQueueProgram,
                *nestedQueueSelected, materialized, nestedQueueInitial,
                nestedQueueResetInitial, nestedQueueNext, nestedQueueSeed,
                nestedQueueRandom, nestedQueueHasContinuation, true,
                queueOwner, queueOwnerEpoch)) {
            rollbackPrepared();
            return false;
        }
        return true;
    }
    if (nestedQueueProgram == nullptr &&
        (current.kind == harken::PlayableKindV1::Track ||
         current.kind == harken::PlayableKindV1::Segment) &&
        selectionCount != 0) {
        SharedInitialFrontier& terminalFrontier = g_actionTerminalFrontier;
        std::memset(&terminalFrontier, 0, sizeof(terminalFrontier));
        terminalFrontier.status =
            SharedInitialFrontierStatus::CapabilityUnavailable;
        const SharedInitialFrontierRequest frontierRequest{
            {}, selectedOrdinals.data(), selectionCount,
            engine.config.mixRate.SampleRate(),
            engine.config.maxKnownScheduleLeaves,
            harken::WorldCapacitySummaryV1{}.maxTrackSegmentScheduleDepth,
            context.sourceOffsetFrames != 0 || context.endFrame == UINT64_MAX ? UINT64_MAX :
                context.endFrame > context.startFrame ? context.endFrame - context.startFrame : 0, &context, scratch};
        const SharedInitialFrontierStatus frontierStatus =
            (scratch->packLeaseOwned || scratch->packLeaseBorrowed)
                ? PrepareSharedInitialFrontier(
                      engine, scratch->packPlaybackView, current, nullptr,
                      terminalAuthoredChild, frontierRequest,
                      &terminalFrontier)
                : PrepareSharedInitialFrontier(
                      engine, world, current, nullptr,
                      terminalAuthoredChild, frontierRequest,
                      &terminalFrontier);
        if (terminalFrontier.dynamicSchedule || ((scratch->initialExternalAdmission.Valid() ||
            scratch->queueSignalEntryOwner.Valid() || context.initialNativeForestOwner.Valid()) && UsesInitialScheduleTerminal(*scratch, terminalFrontier))) {
            const auto mixed = TryPrepareContainerMixedTerminal(context, *scratch, root,
                terminalFrontier, path.data(), selectionCount, terminalParentProgram, terminalAuthoredChild);
            if (mixed == ContainerMixedTerminalResult::Prepared) {
                operations.BindAttemptOrigin(*scratch);
                if (scratch->row != nullptr && operations.RecordStep(*scratch->row)) return true;
                (void)operations.Release(scratch);
                return false;
            }
            if (mixed == ContainerMixedTerminalResult::Failed) {
                rollbackPrepared();
                return false;
            }
        }
        const bool clippedTerminalMarker = frontierStatus == SharedInitialFrontierStatus::ZeroWork &&
            terminalFrontier.schedule.leafCount == 0 && terminalFrontier.schedule.hasZeroWorkCompletion;
        if ((frontierStatus != SharedInitialFrontierStatus::Ok || !terminalFrontier.hasSchedule) &&
            !clippedTerminalMarker) {
            context.result = frontierStatus == SharedInitialFrontierStatus::Capacity
                ? VN_NO_VOICE : VN_CAPABILITY_UNAVAILABLE;
            rollbackPrepared();
            return false;
        }
        const MaterializedScheduleSet& materialized = terminalFrontier.schedule;
        const harken::ContainerProgramViewV3* compositeProgram =
            terminalParentProgram;
        const harken::ContainerChildProgramViewV2* compositeChild =
            terminalAuthoredChild;
        std::uint32_t incomingOrdinal = 0;
        if (compositeProgram == nullptr || compositeChild == nullptr ||
            (compositeChild->playable.kind != harken::PlayableKindV1::Track &&
             compositeChild->playable.kind != harken::PlayableKindV1::Segment)) {
            context.result = VN_CAPABILITY_UNAVAILABLE;
            rollbackPrepared();
            return false;
        }
        if (!operations.CallPrepareImmediateActionNestedQueueCompositeTree(scratch, root,
                selectedOrdinals.data(), selectionCount,
                materialized)) {
            rollbackPrepared();
            return false;
        }
        const harken::EffectiveQueueState emptyQueue{};
        if (!PrepareContainerCompositeQueueChild(context, operations, scratch, root, *compositeProgram,
                *compositeChild, materialized, emptyQueue, emptyQueue,
                emptyQueue, {}, false, false, true, 0, 0, false)) {
            rollbackPrepared();
            return false;
        }
        if (!configureContainerLoopState(materialized.leafCount == 0 ? selectionCount - 1u : selectionCount)) {
            rollbackPrepared();
            return false;
        }
        return true;
    }
    if (current.kind != harken::PlayableKindV1::Sound) {
        context.result = VN_CAPABILITY_UNAVAILABLE;
        (void)operations.Release(scratch);
        return false;
    }
    if (nestedQueueProgram != nullptr && scratch->initialForestPublication && context.parentService.Valid()) {
        const auto* parent = engine.ResolvePlayableService(context.parentService);
        if (parent != nullptr && HasMusicScheduleAncestor(engine, *parent)) {
            ContainerMixedTerminalRequest request{};
            request.outerRoot = root;
            request.terminal = current;
            request.count = selectionCount;
            std::copy_n(selectedOrdinals.begin(), selectionCount, request.ordinals.begin());
            std::copy_n(path.begin(), selectionCount, request.path.begin());
            request.parentProgram = terminalParentProgram;
            request.authoredChild = terminalAuthoredChild;
            if (PrepareContainerMixedScheduleTerminal(context, *scratch, request) != ContainerMixedTerminalResult::Prepared) {
                rollbackPrepared();
                return false;
            }
            operations.BindAttemptOrigin(*scratch);
            return scratch->row != nullptr && operations.RecordStep(*scratch->row);
        }
    }
    if (!PrepareContainerSingleLeaf(context, operations, scratch, root,
            selectedOrdinals.data(), selectionCount,
            harken::PlayableKind::Container,
            (selectionCount == 1u || context.relativeSoundTreeBatch || scratch->storage.initialSelection.preparation.mode ==
                harken::EngineSelectionPreparationMode::PendingInitial) && nestedQueueProgram == nullptr &&
                !scratch->frontierInitialChild.Valid() &&
                (rootProgram->mode == harken::ContainerModeV1::Random ||
                 rootProgram->mode == harken::ContainerModeV1::Sequence))) {
        rollbackPrepared();
        return false;
    }
    if (!configureContainerLoopState(selectionCount - 1u)) {
        rollbackPrepared();
        return false;
    }
    if (scratch->frontierInitialChild.Valid()) return true;
    if (nestedQueueProgram != nullptr) {
        harken::PlayableInstanceHandle queueOwner = 0;
        std::uint64_t queueOwnerEpoch = 0;
        harken::PlayableRefV1 cursor = root;
        std::uint32_t instanceIndex = 0;
        for (std::uint32_t pathIndex = 0; pathIndex < selectionCount;
             ++pathIndex) {
            if (cursor.stableId == nestedQueueProgram->containerStableId &&
                cursor.expectedProgramSemanticFingerprint ==
                    nestedQueueProgram->programSemanticFingerprint) {
                if (instanceIndex == 0) {
                    queueOwner = scratch->instance.Handle();
                    queueOwnerEpoch = scratch->instance.ScheduleEpoch();
                } else {
                    const auto preparedIndex = (scratch->packLeaseOwned || scratch->packLeaseBorrowed)
                        ? instanceIndex - 1u : instanceIndex;
                    queueOwner = scratch->playableTreeExecutor
                        .PreparedInstanceHandle(preparedIndex);
                    queueOwnerEpoch = scratch->playableTreeExecutor
                        .PreparedInstanceEpoch(preparedIndex);
                }
                break;
            }
            const harken::ContainerProgramViewV3* cursorProgram = nullptr;
            const harken::ContainerChildProgramViewV2* cursorChild = nullptr;
            if (!resolveSharedChild(
                    cursor, selectedOrdinals[pathIndex], &cursorProgram,
                    &cursorChild)) break;
            ++instanceIndex;
            cursor = cursorChild->playable;
        }
        scratch->row->selectionCount = 1;
        scratch->row->selectedChildOrdinals[0] = nestedQueueCurrentOrdinal;
        if (queueOwner == 0 || queueOwnerEpoch == 0 ||
            !operations.CallPrepareImmediateActionQueueRoot(scratch, *nestedQueueProgram,
                nestedQueueInitial, nestedQueueResetInitial,
                nestedQueueHasContinuation, nestedQueueCurrentOrdinal,
                current, queueOwner, queueOwnerEpoch)) {
            rollbackPrepared();
            return false;
        }
        scratch->row->QueueRandomSeed() = nestedQueueSeed;
        scratch->row->queueRandomSeedValid = nestedQueueRandom;
    }
    return true;
}

template <typename World>
bool IsOrdinarySoundTree(const harken::PlayableExecutionAuthority& authority, const World& world,
    const harken::PlayableRefV1& root, std::uint32_t depth = 0, bool finite = false) noexcept {
    if (root.kind == harken::PlayableKindV1::Sound) return true;
    const harken::ContainerProgramViewV3* program = nullptr;
    if (depth >= harken::kSelectionPathNodeCapacity || root.kind != harken::PlayableKindV1::Container ||
        !ResolveSharedContainerProgram(authority, world, root, &program) || program == nullptr ||
        (program->mode != harken::ContainerModeV1::Random && program->mode != harken::ContainerModeV1::Sequence)) return false;
    if (finite && ReadPlayableLoopCount(world, program->containerStableId) == 0) return false;
    for (std::uint32_t index = 0; index < program->childCount; ++index)
        if (!IsOrdinarySoundTree(authority, world, program->children[index].playable, depth + 1u, finite)) return false;
    return true;
}

template <typename World>
bool IsMixedOrdinaryNativeTree(const harken::PlayableExecutionAuthority& authority, const World& world,
    const harken::PlayableRefV1& root) noexcept {
    const harken::ContainerProgramViewV3* program = nullptr;
    if (root.kind != harken::PlayableKindV1::Container ||
        !ResolveSharedContainerProgram(authority, world, root, &program) || program == nullptr ||
        (program->mode != harken::ContainerModeV1::Random && program->mode != harken::ContainerModeV1::Sequence)) return false;
    bool sound = false, native = false;
    for (std::uint32_t index = 0; index < program->childCount; ++index) {
        const auto& child = program->children[index].playable;
        if (child.kind == harken::PlayableKindV1::Sound) { sound = true; continue; }
        const harken::ContainerProgramViewV3* nested = nullptr;
        if (child.kind != harken::PlayableKindV1::Container ||
            !ResolveSharedContainerProgram(authority, world, child, &nested) || nested == nullptr ||
            (nested->mode != harken::ContainerModeV1::SequenceQueue && nested->mode != harken::ContainerModeV1::RandomQueue &&
             nested->mode != harken::ContainerModeV1::VariableControl)) return false;
        native = true;
    }
    return sound && native;
}

template<class AttachmentRange>
bool PreviewBusEffectAttachmentConflict(const harken::Engine& engine, const AttachmentRange& attachments) {
    for (const auto& attachment : attachments) {
        if (attachment.scopeKind != VN_TARGET_SCOPE_BUS_EFFECT_PARAM) continue;
        const auto ref = engine.buses.FindRef(attachment.objectId);
        if (engine.buses.PreviewEffectOwned(ref)) return true;
    }
    return false;
}

// Books a structurally unreachable apply refusal: staging proved every
// cause absent, so a nonzero result here is a bookkeeping defect. The
// record surfaces it; the caller propagates the code honestly.
template <typename EntryId>
void NotePackApplyDefect(harken::Engine& engine, EntryId entryId,
                         VnResult result) {
    harken::LogRecord record{};
    record.level = VN_LOG_ERROR;
    record.code = harken::kLogCodePackApplyDefect;
    if constexpr (std::is_same_v<EntryId, VnObjectId>) {
        record.objectId = entryId;
    } else {
        record.arg0 = entryId;
    }
    record.arg1 = static_cast<std::uint64_t>(
        static_cast<std::uint32_t>(harken::detail::NormalizeApiResult(result)));
    engine.logicLogRing.Push(record);
}

} // namespace harken_api
