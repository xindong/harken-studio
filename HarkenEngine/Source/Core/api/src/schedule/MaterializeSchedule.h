#pragma once

#include "../Engine.h"
#include "../HarkenApiInternal.h"
#include "../action/ActionAdmissionPlan.h"
#include "../container/FrontierPath.h"
#include "../container/QueueContinuation.h"
#include "../container/TrackPlayback.h"
#include "../container/VariableControlPlayback.h"
#include "../playback/ChildHandoff.h"
#include "../playback/InitialFrontier.h"
#include "../playback/PreparationContracts.h"
#include "MaterializedSchedule.h"

namespace harken_api {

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

} // namespace harken_api
