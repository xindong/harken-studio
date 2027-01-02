#include "TrackPlayback.h"

#include <harken/Harken.h>
#if HARKEN_ENGINE_DEV
#include <harken/HarkenDevelopment.h>
#endif

#include "../CallbackByteSource.h"
#include "../Engine.h"
#include "../EngineNativeBackingEnvelope.h"
#include "../HarkenApiInternal.h"
#include "../PlayableRuntime.h"
#include "../PrivateVcPageCohortFaultForTest.h"
#include "../action/ActionStop.h"
#include "../action/DeferredExecution.h"
#include "../container/RandomSequencePlayback.h"
#include "../control/Audibility.h"
#include "../playback/ChildHandoff.h"
#include "../playback/CompletionRecords.h"
#include "../playback/FrontierOwnership.h"
#include "../playback/PlaybackCancellation.h"
#include "../playback/PlaybackPreparation.h"
#include "../playback/PlaybackRetirement.h"
#include "../playback/PreparationContracts.h"
#include "../playback/ServicePreparation.h"
#include "../playback/SharedStart.h"
#include "../playback/VoicePublication.h"
#include "../schedule/MaterializeSchedule.h"
#include "../schedule/MaterializedSchedule.h"
#include "../schedule/SchedulePublication.h"
#include "FrontierPath.h"
#include "MusicPlayback.h"
#include "MusicJournal.h"
#include "MusicPlanService.h"
#include "MusicRuntime.h"
#include "OrdinarySuccessor.h"
#include "QueueContinuation.h"
#include "QueuePlayback.h"

#include "harken/core/LogicAllocCheckpoint.h"
#include "harken/core/PlayablePropertyCut.h"
#include "harken/media/ExternalMediaRoot.h"
#include "harken/media/PackLogicImage.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cstddef>
#include <memory>
#include <new>
#include <tuple>
#include <utility>

namespace harken_api {

bool CanContinueSameProgramQueueSource(
    const MaterializedScheduleSet& materialized) noexcept {
    return materialized.leafCount == 1 &&
           !materialized.hasZeroWorkCompletion &&
           materialized.leaves[0].startOffsetFrames == 0 &&
           materialized.leaves[0].endOffsetFrames == UINT64_MAX;
}

void RecordZeroWorkCompletion(MaterializedScheduleCompletion* out,
                              std::uint64_t completionOffsetFrames) noexcept {
    if (out == nullptr) return;
    if (!out->hasZeroWorkCompletion ||
        completionOffsetFrames > out->zeroWorkCompletionOffsetFrames) {
        out->zeroWorkCompletionOffsetFrames = completionOffsetFrames;
        out->hasZeroWorkCompletion = true;
    }
}

void LimitInitialScheduleToClipEnd(MaterializedScheduleSet& schedule,
    std::uint64_t endOffset) noexcept {
    if (endOffset == UINT64_MAX) return;
    bool removed = false;
    std::uint32_t kept = 0;
    for (std::uint32_t index = 0; index < schedule.leafCount; ++index) {
        auto leaf = schedule.leaves[index];
        if (leaf.startOffsetFrames >= endOffset) { removed = true; continue; }
        leaf.endOffsetFrames = std::min(leaf.endOffsetFrames, endOffset);
        schedule.leaves[kept++] = leaf;
    }
    schedule.leafCount = kept;
    if (schedule.hasZeroWorkCompletion)
        schedule.zeroWorkCompletionOffsetFrames = std::min(schedule.zeroWorkCompletionOffsetFrames, endOffset);
    if (removed) RecordZeroWorkCompletion(&schedule, endOffset);
}

bool ResolveZeroWorkCompletionFrame(
    const MaterializedScheduleCompletion& materialized, std::uint64_t baseStartFrame,
    std::uint64_t* out) noexcept {
    if (out == nullptr) return false;
    *out = 0;
    if (!materialized.hasZeroWorkCompletion) return true;
    if (materialized.zeroWorkCompletionOffsetFrames >
        UINT64_MAX - baseStartFrame) {
        return false;
    }
    *out = baseStartFrame + materialized.zeroWorkCompletionOffsetFrames;
    return true;
}

harken::NaturalClipStartStatus BoundScheduleToNaturalClip(
    harken::Engine& engine, const harken::EnginePlayableServiceRow& service,
    std::uint64_t baseStartFrame, MaterializedScheduleSet& schedule,
    const harken::EngineActionPlayScratch* privateScheduleOwner) noexcept {
    harken::EngineNaturalClipDeadline deadline{};
    if (!CaptureInheritedNaturalClipDeadline(engine, &service, service.ownerInstance, &deadline, privateScheduleOwner))
        return harken::NaturalClipStartStatus::Invalid;
    if (deadline.Empty()) return harken::NaturalClipStartStatus::Unbounded;
    if (baseStartFrame >= deadline.frame) return harken::NaturalClipStartStatus::Ended;
    if (schedule.leafCount > schedule.leaves.size()) return harken::NaturalClipStartStatus::Invalid;
    const auto limit = deadline.frame - baseStartFrame;
    for (std::uint32_t index = 0; index < schedule.leafCount; ++index) {
        const auto& leaf = schedule.leaves[index];
        if (leaf.endOffsetFrames != UINT64_MAX && leaf.endOffsetFrames < leaf.startOffsetFrames)
            return harken::NaturalClipStartStatus::Invalid;
    }
    bool clippedAway = false;
    std::uint32_t kept = 0;
    for (std::uint32_t index = 0; index < schedule.leafCount; ++index) {
        auto leaf = schedule.leaves[index];
        if (leaf.startOffsetFrames >= limit) { clippedAway = true; continue; }
        leaf.endOffsetFrames = std::min(leaf.endOffsetFrames, limit);
        schedule.leaves[kept++] = leaf;
    }
    schedule.leafCount = kept;
    if (schedule.hasZeroWorkCompletion)
        schedule.zeroWorkCompletionOffsetFrames = std::min(schedule.zeroWorkCompletionOffsetFrames, limit);
    if (clippedAway) RecordZeroWorkCompletion(&schedule, limit);
    return harken::NaturalClipStartStatus::WithinClip;
}

void RefreshVariableControlZeroWorkCompletion(
    harken::EnginePlayableServiceRow& row) noexcept {
    row.variableControlContinuousHasZeroWorkCompletion = false;
    row.variableControlContinuousZeroWorkCompletionFrame = 0;
    for (std::uint32_t index = 0;
         index < row.variableControlContinuousLogicalCount; ++index) {
        if (row.variableControlContinuousLogicalCompleted[index]) continue;
        row.variableControlContinuousHasZeroWorkCompletion = true;
        row.variableControlContinuousZeroWorkCompletionFrame = std::max(
            row.variableControlContinuousZeroWorkCompletionFrame,
            row.variableControlContinuousLogicalCompletionFrames[index]);
    }
    row.hasZeroWorkCompletion =
        row.variableControlDiscreteHasZeroWorkCompletion ||
        row.variableControlContinuousHasZeroWorkCompletion;
    row.zeroWorkCompletionFrame = 0;
    if (row.variableControlDiscreteHasZeroWorkCompletion) {
        row.zeroWorkCompletionFrame =
            row.variableControlDiscreteZeroWorkCompletionFrame;
    }
    if (row.variableControlContinuousHasZeroWorkCompletion) {
        row.zeroWorkCompletionFrame = std::max(
            row.zeroWorkCompletionFrame,
            row.variableControlContinuousZeroWorkCompletionFrame);
    }
}

bool CheckedScheduleDifference(std::int64_t value, std::int64_t entry,
                               std::int64_t* out) noexcept {
    if (out == nullptr || value < entry ||
        (entry < 0 && value > INT64_MAX + entry)) {
        return false;
    }
    *out = value - entry;
    return true;
}

bool CheckedScheduleAdd(std::int64_t left, std::int64_t right,
                        std::int64_t* out) noexcept {
    if (out == nullptr || right < 0 || left > INT64_MAX - right) {
        return false;
    }
    *out = left + right;
    return true;
}

bool SameScheduleKey(const harken::TrackSegmentScheduleKeyV1& key,
                     const harken::PlayableRefV1& playable,
                     std::uint64_t fingerprint) noexcept {
    return key.kind == playable.kind &&
           key.stableId == playable.stableId &&
           key.scheduleSemanticFingerprint == fingerprint;
}

bool ResolveScheduleFingerprint(
    const harken::PlayableWorldViewV1& world,
    const harken::PlayableRefV1& playable,
    std::uint64_t* out) noexcept {
    if (out == nullptr) return false;
    if (playable.kind == harken::PlayableKindV1::Track) {
        const auto track =
            FindTrackSchedule(world, playable);
        if (track == nullptr) return false;
        *out = track->scheduleSemanticFingerprint;
        return true;
    }
    if (playable.kind == harken::PlayableKindV1::Segment) {
        const auto segment =
            FindSegmentSchedule(world, playable);
        if (segment == nullptr) return false;
        *out = segment->scheduleSemanticFingerprint;
        return true;
    }
    return false;
}

bool ResolveScheduleFingerprint(
    const harken::PackPlaybackView& world,
    const harken::PlayableRefV1& playable,
    std::uint64_t* out) noexcept {
    if (out == nullptr) return false;
    if (playable.kind == harken::PlayableKindV1::Track) {
        const auto track =
            FindTrackSchedule(world, playable);
        if (track == nullptr) return false;
        *out = track->scheduleSemanticFingerprint;
        return true;
    }
    if (playable.kind == harken::PlayableKindV1::Segment) {
        const auto segment =
            FindSegmentSchedule(world, playable);
        if (segment == nullptr) return false;
        *out = segment->scheduleSemanticFingerprint;
        return true;
    }
    return false;
}

bool SchedulePathLess(const MaterializedScheduleLeaf& a,
                      const MaterializedScheduleLeaf& b) noexcept {
    if (a.startOffsetFrames != b.startOffsetFrames) {
        return a.startOffsetFrames < b.startOffsetFrames;
    }
    const std::uint32_t count =
        std::min(a.selectionCount, b.selectionCount);
    for (std::uint32_t index = 0; index < count; ++index) {
        const auto leftKey = std::tie(
            a.pathTrackIds[index], a.selectedOrdinals[index]);
        const auto rightKey = std::tie(
            b.pathTrackIds[index], b.selectedOrdinals[index]);
        if (leftKey < rightKey) return true;
        if (rightKey < leftKey) return false;
    }
    return a.selectionCount < b.selectionCount;
}

bool HasNativeMusicBody(const harken::SegmentScheduleProgramViewV1& segment, std::uint32_t playCount) noexcept {
    return segment.bounds.nominalEnd > segment.bounds.nominalStart || playCount != 1;
}

std::uint32_t MaterializedScheduleTerminalCount(const MaterializedScheduleSet& schedule) noexcept {
    return schedule.leafCount;
}

std::uint32_t MaterializedScheduleTerminalCount(
    const harken::EngineScheduleAggregateState& schedule) noexcept {
    return static_cast<std::uint32_t>(schedule.children.size());
}

void RecordZeroWorkCompletion(harken::EngineScheduleAggregateState* out,
                             std::uint64_t completionOffsetFrames) noexcept {
    if (out == nullptr) return;
    if (!out->hasZeroWorkCompletion ||
        completionOffsetFrames > out->zeroWorkCompletionOffsetFrames) {
        out->zeroWorkCompletionOffsetFrames = completionOffsetFrames;
        out->hasZeroWorkCompletion = true;
    }
}

ScheduleMaterializeStatus AppendMixedScheduleTerminal(
    harken::EngineScheduleAggregateState& out,
    const harken::PlayableRefV1& propertyRoot,
    const harken::PlayableRefV1& content,
    std::uint64_t startOffsetFrames, std::uint64_t endOffsetFrames,
    const std::array<std::uint32_t, harken::kSelectionPathNodeCapacity>& ordinals,
    const std::array<VnObjectId, harken::kSelectionPathNodeCapacity>& trackIds,
    const std::array<harken::SelectionPathNodeV1, harken::kSelectionPathNodeCapacity>& typedPath,
    std::uint32_t count, std::uint32_t maxTerminals) noexcept {
    if ((count == 0 && content.kind != harken::PlayableKindV1::Track) || count > ordinals.size() ||
        propertyRoot.stableId == VnObjectId{} ||
        (content.kind != harken::PlayableKindV1::Sound &&
         content.kind != harken::PlayableKindV1::Container &&
         content.kind != harken::PlayableKindV1::Segment &&
         content.kind != harken::PlayableKindV1::Track))
        return ScheduleMaterializeStatus::Invalid;
    if (out.children.size() >= maxTerminals)
        return ScheduleMaterializeStatus::Capacity;
    try {
        harken::detail::CheckedGrow(out.children, out.children.size() + 1u,
            harken::detail::LogicAllocSite::ActionPlayContainerStorage);
        harken::EngineScheduleAggregateChild child{};
        child.content = content;
        child.startOffsetFrames = startOffsetFrames;
        child.endOffsetFrames = endOffsetFrames;
        child.stableLeafOrdinal = static_cast<std::uint32_t>(out.children.size()) + 1u;
        auto& properties = child.properties;
        properties.propertyRoot = propertyRoot;
        harken::detail::CheckedGrow(properties.ordinals, count,
            harken::detail::LogicAllocSite::ActionPlayContainerStorage);
        properties.ordinals.assign(ordinals.begin(), ordinals.begin() + count);
        harken::detail::CheckedGrow(properties.trackIds, count,
            harken::detail::LogicAllocSite::ActionPlayContainerStorage);
        properties.trackIds.assign(trackIds.begin(), trackIds.begin() + count);
        harken::detail::CheckedGrow(properties.typedPrefix, count,
            harken::detail::LogicAllocSite::ActionPlayContainerStorage);
        properties.typedPrefix.assign(typedPath.begin(), typedPath.begin() + count);
        out.children.push_back(std::move(child));
    } catch (const std::bad_alloc&) { harken::detail::RecordCurrentLogicAllocFailure(harken::detail::LogicAllocSite::EngineStorage);
        return ScheduleMaterializeStatus::Capacity;
    }
    return ScheduleMaterializeStatus::Ok;
}

template<class World>
ScheduleMaterializeStatus MaterializeScheduleInto(
    const World& world,
    const harken::PlayableRefV1& root,
    std::uint64_t sampleRate,
    std::uint32_t maxKnownScheduleLeaves,
    std::uint32_t maxTrackSegmentScheduleDepth,
    MaterializedScheduleSet* out) noexcept {
    if (out == nullptr || maxKnownScheduleLeaves == 0 ||
        maxKnownScheduleLeaves > out->leaves.size() ||
        maxTrackSegmentScheduleDepth == 0 ||
        maxTrackSegmentScheduleDepth >
            harken::kSelectionPathNodeCapacity) {
        return ScheduleMaterializeStatus::Invalid;
    }
    MaterializedScheduleSet candidate{};
    std::array<std::uint32_t, harken::kSelectionPathNodeCapacity>
        selectedOrdinals{};
    std::array<VnObjectId, harken::kSelectionPathNodeCapacity> pathTrackIds{};
    const ScheduleMaterializeStatus status = MaterializeScheduleNode(
        world, root, harken::ScheduleTimeKindV1::AbsoluteNanoseconds, 0, 0,
        0, UINT64_MAX, sampleRate, 1, maxKnownScheduleLeaves,
        maxTrackSegmentScheduleDepth, selectedOrdinals, pathTrackIds, 0,
        &candidate);
    if (status == ScheduleMaterializeStatus::ZeroWork ||
        (status == ScheduleMaterializeStatus::Ok &&
         candidate.leafCount == 0)) {
        *out = candidate;
        return ScheduleMaterializeStatus::ZeroWork;
    }
    if (status != ScheduleMaterializeStatus::Ok) return status;
    std::sort(candidate.leaves.begin(),
              candidate.leaves.begin() + candidate.leafCount,
              SchedulePathLess);
    for (std::uint32_t index = 0; index < candidate.leafCount; ++index) {
        candidate.leaves[index].stableLeafOrdinal = index + 1u;
    }
    *out = candidate;
    return ScheduleMaterializeStatus::Ok;
}

ScheduleMaterializeStatus MaterializeSchedule(
    const harken::PlayableWorldViewV1& world,
    const harken::PlayableRefV1& root,
    std::uint64_t sampleRate,
    MaterializedScheduleSet* out) noexcept {
    return MaterializeScheduleInto(
        world, root, sampleRate, world.maxKnownScheduleLeaves,
        world.maxTrackSegmentScheduleDepth, out);
}

ScheduleMaterializeStatus MaterializeSchedule(
    const harken::PackPlaybackView& world,
    const harken::PlayableRefV1& root,
    std::uint64_t sampleRate,
    std::uint32_t maxKnownScheduleLeaves,
    std::uint32_t maxTrackSegmentScheduleDepth,
    MaterializedScheduleSet* out) noexcept {
    return MaterializeScheduleInto(
        world, root, sampleRate, maxKnownScheduleLeaves,
        maxTrackSegmentScheduleDepth, out);
}

bool MixedSchedulePathLess(const harken::EngineScheduleAggregateChild& a,
                           const harken::EngineScheduleAggregateChild& b) noexcept {
    if (a.startOffsetFrames != b.startOffsetFrames)
        return a.startOffsetFrames < b.startOffsetFrames;
    const auto count = std::min(a.properties.ordinals.size(), b.properties.ordinals.size());
    for (std::size_t index = 0; index < count; ++index) {
        const auto left = std::tie(a.properties.trackIds[index], a.properties.ordinals[index]);
        const auto right = std::tie(b.properties.trackIds[index], b.properties.ordinals[index]);
        if (left < right) return true;
        if (right < left) return false;
    }
    if (a.properties.ordinals.size() != b.properties.ordinals.size())
        return a.properties.ordinals.size() < b.properties.ordinals.size();
    return a.stableLeafOrdinal < b.stableLeafOrdinal;
}

template<class World>
ScheduleMaterializeStatus AppendTrackSchedulePass(harken::Engine& engine, const World& world,
    harken::EnginePlayableServiceRow& row) noexcept {
    auto& repeat = *row.scheduleAggregate->trackRepeat;
    if (repeat.finalPassMaterialized) return ScheduleMaterializeStatus::Ok;
    if (repeat.nextPassOffsetFrames >= repeat.inheritedEndOffsetFrames) {
        repeat.finalPassMaterialized = true;
        return ScheduleMaterializeStatus::Ok;
    }
    if (repeat.nextIteration > UINT32_MAX) return ScheduleMaterializeStatus::Invalid;
    const auto& prefix = repeat.prefix;
    std::array<std::uint32_t, harken::kSelectionPathNodeCapacity> ordinals{};
    std::array<VnObjectId, harken::kSelectionPathNodeCapacity> tracks{};
    std::array<harken::SelectionPathNodeV1, harken::kSelectionPathNodeCapacity> path{};
    if (prefix.ordinals.size() > ordinals.size() || prefix.ordinals.size() != prefix.trackIds.size() ||
        prefix.ordinals.size() != prefix.typedPrefix.size()) return ScheduleMaterializeStatus::Invalid;
    std::copy(prefix.ordinals.begin(), prefix.ordinals.end(), ordinals.begin());
    std::copy(prefix.trackIds.begin(), prefix.trackIds.end(), tracks.begin());
    std::copy(prefix.typedPrefix.begin(), prefix.typedPrefix.end(), path.begin());
    harken::EngineScheduleAggregateState prepared;
    const auto status = MaterializeScheduleNode(world, row.root, repeat.timeKind, repeat.microsPerQuarter, repeat.entryPosition,
        repeat.nextPassOffsetFrames, repeat.inheritedEndOffsetFrames, engine.config.mixRate.SampleRate(), 1,
        engine.config.maxKnownScheduleLeaves, harken::WorldCapacitySummaryV1{}.maxTrackSegmentScheduleDepth,
        ordinals, tracks, static_cast<std::uint32_t>(prefix.ordinals.size()), &prepared, &path, &prefix.propertyRoot);
    if (status != ScheduleMaterializeStatus::Ok && status != ScheduleMaterializeStatus::ZeroWork) return status;
    const auto completion = prepared.hasZeroWorkCompletion
        ? prepared.zeroWorkCompletionOffsetFrames : repeat.nextPassOffsetFrames;
    if (completion > UINT64_MAX - row.startFrame) return ScheduleMaterializeStatus::Invalid;
    try {
        std::sort(prepared.children.begin(), prepared.children.end(), MixedSchedulePathLess);
        for (std::size_t index = 0; index < prepared.children.size(); ++index) {
            auto& child = prepared.children[index];
            child.stableLeafOrdinal = static_cast<std::uint32_t>(index) + 1u;
            child.loopIteration = static_cast<std::uint32_t>(repeat.nextIteration);
            child.pendingEntry = true;
        }
        auto batch = std::make_unique<harken::EngineMusicScheduleBatch>();
        batch->children = std::move(prepared.children);
        batch->iteration = repeat.nextIteration;
        repeat.batches.push_back(std::move(batch));
        ++repeat.nextIteration;
        repeat.finalPassMaterialized = (repeat.playCount != 0 && repeat.nextIteration >= repeat.playCount) ||
            (repeat.batches.back()->children.empty() && completion <= repeat.nextPassOffsetFrames);
        repeat.finalEndOffsetFrames = completion;
        return ScheduleMaterializeStatus::Ok;
    } catch (const std::bad_alloc&) { harken::detail::RecordCurrentLogicAllocFailure(harken::detail::LogicAllocSite::EngineStorage); return ScheduleMaterializeStatus::Capacity; }
}

template<class World>
ScheduleMaterializeStatus AppendMusicSchedulePass(harken::Engine& engine, const World& world,
    harken::EnginePlayableServiceRow& row, std::uint64_t prepareThrough) noexcept {
    auto& aggregate = *row.scheduleAggregate;
    auto& music = *aggregate.music;
    if (music.finalPassMaterialized) return ScheduleMaterializeStatus::Ok;
    if (music.nextPassOffsetFrames >= music.inheritedEndOffsetFrames) {
        music.finalPassMaterialized = true;
        return ScheduleMaterializeStatus::Ok;
    }
    if (prepareThrough <= row.startFrame || prepareThrough - row.startFrame > UINT64_MAX - music.sourceOffsetFrames)
        return ScheduleMaterializeStatus::Invalid;
    const auto horizon = harken::ResolveMusicPlaybackPosition(music.timeline, music.clock,
        music.sourceOffsetFrames + (prepareThrough - row.startFrame - 1u));
    if (horizon.status != harken::MusicTimelineStatus::Ok || horizon.iteration > UINT32_MAX ||
        music.nextIteration > UINT32_MAX) return ScheduleMaterializeStatus::Invalid;
    const auto last = std::max(music.nextIteration, horizon.iteration);
    const auto finalIteration = music.timeline.playCount == 0 ? UINT64_MAX : music.timeline.playCount - 1u;
    auto iteration = finalIteration <= last ? finalIteration : UINT64_MAX;
    const auto lastBody = finalIteration == 0 ? 0 : std::min(last, finalIteration - 1u);
    if (music.nextIteration <= lastBody && music.nextIteration < finalIteration) {
        const auto segment = FindSegmentSchedule(world, row.root);
        if (segment == nullptr) return ScheduleMaterializeStatus::Invalid;
        for (std::uint32_t trackIndex = 0; trackIndex < segment->trackRefCount; ++trackIndex) {
            const auto track = FindTrackSchedule(world, segment->trackRefs[trackIndex].trackDefinition);
            if (track == nullptr) return ScheduleMaterializeStatus::Invalid;
            for (std::uint32_t index = 0; index < track->placementCount; ++index) {
                const auto& placement = track->placements[index];
                auto end = music.timeline.exit;
                if (placement.authoredDuration > 0 &&
                    !CheckedScheduleAdd(placement.authoredStart, placement.authoredDuration, &end))
                    return ScheduleMaterializeStatus::Invalid;
                end = std::min(end, music.timeline.exit);
                const auto start = std::max(placement.authoredStart, music.timeline.entry);
                if (end <= start) continue;
                std::uint64_t candidate = 0;
                const auto found = harken::FindMusicPlaybackClipIteration(music.timeline, music.clock, start, end,
                    static_cast<std::uint32_t>(music.nextIteration), static_cast<std::uint32_t>(lastBody), &candidate);
                if (found == harken::MusicTimelineStatus::Ok) iteration = std::min(iteration, candidate);
                else if (found != harken::MusicTimelineStatus::NoCandidate) return ScheduleMaterializeStatus::Invalid;
            }
        }
    }
    if (iteration == UINT64_MAX) {
        const auto next = last + 1u;
        std::uint64_t nextFrame = 0;
        if (harken::MusicPlaybackFrame(music.timeline, music.clock, music.timeline.entry, next, &nextFrame) !=
                harken::MusicTimelineStatus::Ok || nextFrame < music.sourceOffsetFrames)
            return ScheduleMaterializeStatus::Invalid;
        music.nextIteration = next;
        music.nextPassOffsetFrames = nextFrame - music.sourceOffsetFrames;
        return ScheduleMaterializeStatus::Ok;
    }
    const auto& prefix = music.prefix;
    std::array<std::uint32_t, harken::kSelectionPathNodeCapacity> ordinals{};
    std::array<VnObjectId, harken::kSelectionPathNodeCapacity> trackIds{};
    std::array<harken::SelectionPathNodeV1, harken::kSelectionPathNodeCapacity> typedPath{};
    if (prefix.ordinals.size() > ordinals.size() || prefix.ordinals.size() != prefix.trackIds.size() ||
        prefix.ordinals.size() != prefix.typedPrefix.size()) return ScheduleMaterializeStatus::Invalid;
    std::copy(prefix.ordinals.begin(), prefix.ordinals.end(), ordinals.begin());
    std::copy(prefix.trackIds.begin(), prefix.trackIds.end(), trackIds.begin());
    std::copy(prefix.typedPrefix.begin(), prefix.typedPrefix.end(), typedPath.begin());
    harken::EngineScheduleAggregateState prepared;
    const auto block = static_cast<std::uint64_t>(engine.config.blockFrames);
    const auto completed = engine.mixer.BlocksRendered();
    if (block == 0 || completed >= UINT64_MAX / block) return ScheduleMaterializeStatus::Invalid;
    const auto safeFirst = std::max(engine.timelinePool.PublishCutoffFrame(), (completed + 1u) * block);
    const auto startFloor = safeFirst > row.startFrame ? safeFirst - row.startFrame : 0;
    try {
        const auto status = MaterializeScheduleNode(world, row.root,
            harken::ScheduleTimeKindV1::AbsoluteNanoseconds, 0, 0, 0,
            music.inheritedEndOffsetFrames, engine.config.mixRate.SampleRate(), 1,
            engine.config.maxKnownScheduleLeaves, harken::WorldCapacitySummaryV1{}.maxTrackSegmentScheduleDepth,
            ordinals, trackIds, static_cast<std::uint32_t>(prefix.ordinals.size()), &prepared,
            &typedPath, &prefix.propertyRoot, &music, iteration, startFloor);
        if (status != ScheduleMaterializeStatus::Ok && status != ScheduleMaterializeStatus::ZeroWork) return status;
        const bool final = music.timeline.playCount != 0 && iteration + 1u == music.timeline.playCount;
        if (iteration == UINT64_MAX) return ScheduleMaterializeStatus::Invalid;
        auto nextIteration = iteration + 1u;
        std::uint64_t nextFrame = 0;
        if (!final && (
            harken::MusicPlaybackFrame(music.timeline, music.clock, music.timeline.entry,
                nextIteration, &nextFrame) != harken::MusicTimelineStatus::Ok))
            return ScheduleMaterializeStatus::Invalid;
        if (!final) {
            if (nextFrame < music.sourceOffsetFrames) return ScheduleMaterializeStatus::Invalid;
            nextFrame -= music.sourceOffsetFrames;
        }
        std::sort(prepared.children.begin(), prepared.children.end(), MixedSchedulePathLess);
        for (std::size_t index = 0; index < prepared.children.size(); ++index) {
            auto& child = prepared.children[index];
            child.stableLeafOrdinal = static_cast<std::uint32_t>(index) + 1u;
            child.pendingEntry = true;
        }
        auto batch = std::make_unique<harken::EngineMusicScheduleBatch>();
        batch->children = std::move(prepared.children);
        batch->iteration = iteration;
        music.batches.push_back(std::move(batch));
        music.finalPassMaterialized = final || nextFrame >= music.inheritedEndOffsetFrames;
        music.nextIteration = nextIteration;
        music.nextPassOffsetFrames = nextFrame;
        return ScheduleMaterializeStatus::Ok;
    } catch (const std::bad_alloc&) { harken::detail::RecordCurrentLogicAllocFailure(harken::detail::LogicAllocSite::EngineStorage); return ScheduleMaterializeStatus::Capacity; }
}

bool ResolveScheduleAggregateChildFrames(const harken::EngineScheduleAggregateChild& child,
    std::uint64_t baseStartFrame, std::uint64_t* startFrame, std::uint64_t* endFrame) noexcept {
    if (startFrame == nullptr || endFrame == nullptr ||
        child.startOffsetFrames >= UINT64_MAX - baseStartFrame ||
        (child.endOffsetFrames != UINT64_MAX &&
         (child.endOffsetFrames <= child.startOffsetFrames ||
          child.endOffsetFrames >= UINT64_MAX - baseStartFrame))) return false;
    *startFrame = baseStartFrame + child.startOffsetFrames;
    *endFrame = child.endOffsetFrames == UINT64_MAX
        ? UINT64_MAX : baseStartFrame + child.endOffsetFrames;
    return true;
}

// A successor may reuse a slot that this pass has already visited. Keep
// its onset page writable until its source acknowledges the install.
// Arms published directly on installation and grouped starts have their
// own fences.
bool WaitForHandoffSource(harken::Engine& engine, const harken::EnginePlayableServiceRow& child,
                          std::uint64_t* blockingFrame) noexcept {
    if (child.phase != harken::EnginePlayableStartPhase::AwaitingArmAck) return false;
    const auto* arm = engine.timelineArms.Resolve(child.arm);
    if (!arm || arm->parentGroup.Valid() || arm->finalSourcePublicationIssued) return false;
    // An acknowledgement visible at this pass's audio fence is sufficient.
    // Waiting for the child's next visit could miss a sparse update window.
    const auto ack = arm->armedCompletionSequence.load(std::memory_order_acquire);
    if (ack && ack <= engine.scheduleSourceObservedAudioSequence) return false;
    if (blockingFrame) *blockingFrame = std::min(*blockingFrame, child.startFrame);
    return true;
}

std::uint64_t TrackRepeatPreparationLimit(const harken::Engine& engine) noexcept {
    if (engine.controlUpdateQuanta > engine.timelinePool.PublishLeadQuanta()) return ControlPreparationLimit(engine);
    const auto first = QueueEarliestContinuationFrame(engine);
    const auto runway = static_cast<std::uint64_t>(engine.config.blockFrames) *
        std::max(1u, static_cast<unsigned>(engine.timelinePool.PublishLeadQuanta()));
    return std::min(engine.timelinePool.WindowEndFrame(), first > UINT64_MAX - runway ? UINT64_MAX : first + runway);
}

bool ResolveTrackMemberEnd(harken::Engine& engine, const harken::EnginePlayableServiceRow& parent,
    const harken::EngineScheduleAggregateChild& child, std::uint64_t* endOffset) noexcept {
    // A caller with direct voice access, or a preview of a project, can change the
    // rate outside the scheduler. Wait for the source to report its actual end then.
    const bool projectPreview = parent.Invocation().packLease.leaseToken == 0 &&
        harken::TokenIsPaired(engine.lastPairedProjectGenerationToken);
    if (engine.callerOwnsTimeline || projectPreview) return false;
    auto* service = engine.ResolvePlayableService(child.service);
    std::uint64_t end = 0;
    if (!service || service->phase == harken::EnginePlayableStartPhase::Cancelling ||
        engine.ResolvePlayableService(service->parentService) != &parent ||
        !ResolvePreparedChildEnd(engine, *service, end, 0) || end < parent.startFrame) return false;
    *endOffset = std::min(child.endOffsetFrames, end - parent.startFrame);
    return *endOffset > child.startOffsetFrames;
}

// A fixed successor's install frame can precede its musical decision frame.
// If admission failed, leave the already committed prefix to the same clock
// and failure path as a fixed entry rejected during media preparation.
static bool WaitForMusicPrefix(harken::Engine& engine, harken::EngineMusicTree& tree,
    const harken::EngineMusicLeaf& leaf, std::uint64_t frame) noexcept {
    if (tree.failed || leaf.admissionResult == VN_OK) return false;
    const auto& need = leaf.planned.need;
    harken::music::MediaDeadline deadline;
    if (harken::music::CheckMediaDeadline(tree.plan, need.attempt, deadline, need.leaf.id) != VN_OK ||
        deadline.liveTarget || deadline.canDefer)
        return false;
    if (deadline.decisionBy < tree.failureAt) {
        tree.failureAt = deadline.decisionBy;
        tree.failureResult = leaf.admissionResult;
        tree.through = std::min(tree.through, tree.failureAt);
        tree.needsAudio = true;
        music_log::LeafFailure(*engine.musicSession, tree, tree.plan, need, frame, leaf.admissionResult,
                               leaf.missedAdmission ? music_log::Cause::Plan : music_log::Cause::MediaFailure);
    }
    return tree.failureAt > tree.transport.ToLogicalFrame(frame);
}

bool ServiceScheduleAggregate(
    harken::Engine& engine, harken::EnginePlayableServiceRow& row,
    std::uint64_t observedAudioSequence, std::uint64_t* blockingFrame,
    std::uint64_t* requiredPublicationFrame) noexcept {
    if (row.scheduleAggregate == nullptr) return false;
    auto& aggregate = *row.scheduleAggregate;
    if (!aggregate.committed) return true;
    if (row.selectionDeltaCount && !row.selectionCommitted && !aggregate.cancellationRequested &&
        row.phase != harken::EnginePlayableStartPhase::Cancelling &&
        (row.root.kind == harken::PlayableKindV1::Track || row.root.kind == harken::PlayableKindV1::Segment) &&
        observedAudioSequence > row.startFrame / engine.config.blockFrames) {
        const auto* parent = engine.ResolvePlayableService(row.parentService);
        if (parent && IsOrdinaryContainerStart(*parent) && !CommitPlayableSelections(engine, row)) return true;
    }
    // A successful handoff can share the last audio-read block. Keep the
    // original seed until its strict-greater fence permits release.
    (void)ReleaseUnusedNativeEntrySeed(row, observedAudioSequence);
    const auto owner = engine.playableInstances.Classify(row.ownerInstance);
    if (!owner.live || (owner.kind != harken::PlayableKind::Track &&
        owner.kind != harken::PlayableKind::Segment &&
        !(owner.kind == harken::PlayableKind::Container && aggregate.musicTree) &&
        !(owner.kind == harken::PlayableKind::Container && aggregate.ordinary != nullptr &&
          (aggregate.ordinary->mode == static_cast<std::uint8_t>(harken::ContainerModeV1::Random) ||
           aggregate.ordinary->mode == static_cast<std::uint8_t>(harken::ContainerModeV1::Sequence))))) {
        engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
        return true;
    }
    bool candidate = owner.live && owner.kind == harken::PlayableKind::Segment &&
        owner.scheduleEpoch == row.ownerEpoch && row.rootInstance == row.ownerInstance &&
        row.root.kind == harken::PlayableKindV1::Segment && !row.parentService.Valid() &&
        row.phase == harken::EnginePlayableStartPhase::Started &&
        row.controlLifecycle == harken::PlayableControlLifecycle::Active &&
        row.controlReason == harken::PlayableControlReason::None &&
        !row.ordinaryLifecycleOwned && !row.queueMode && !row.variableControlInstance.Valid() &&
        !row.queueArrivalDecision.Valid() && !row.frontierChildService.Valid() &&
        !row.pendingImmediateEntry && !row.pendingImmediateRetry && !row.terminalObserved &&
        HasNoPendingStartedSoundWork(row) &&
        row.nativeEntryDependency == nullptr && row.scheduleTerminalChild == nullptr &&
        row.scheduleVariableChildren == nullptr && aggregate.committed &&
        aggregate.music != nullptr && aggregate.ordinary == nullptr &&
        aggregate.trackRepeat == nullptr && !aggregate.cancellationRequested &&
        !aggregate.parentNotified && aggregate.failureReason == harken::PlayableControlReason::None;
    unsigned activeSounds = 0;
    bool borrowerObserved = false;
    const auto isDirty = [&](const auto& service) noexcept {
        auto cursor = service.identity.slot;
        const auto found = engine.playableServiceWork.Next(harken::RuntimeActivitySet::Dirty,
            &cursor, [&](std::uint32_t slot) noexcept {
                return engine.CapturePlayableServiceWorkIdentity(slot);
            });
        return found.Valid() && found.slot == service.identity.slot;
    };
    const auto inspectServicedChild = [&](const auto& child) noexcept {
        if (child.pendingEntry || !child.lifecycleOwned || !child.sourceExits.empty() ||
            !child.QueueCompletionReleased()) return false;
        if (child.logicalComplete) {
            if (!child.resourcesReleased || !child.naturalClipDeadline.Empty() ||
                child.outcome.kind != harken::PlayableTerminalKind::NaturalCompletion) return false;
            return true;
        }
        const auto* service = engine.ResolvePlayableService(child.service);
        if (child.resourcesReleased || child.reason != harken::PlayableControlReason::None ||
            child.content.kind != harken::PlayableKindV1::Sound || service == nullptr ||
            engine.ResolvePlayableService(service->parentService) != &row ||
            !IsStartedSingleSound(*service) || !HasNoPendingStartedSoundWork(*service) ||
            !service->selectionCommitted || service->lastAppliedBlockSequence == 0 ||
            service->scheduleAggregate != nullptr || service->scheduleTerminalChild != nullptr ||
            service->scheduleVariableChildren != nullptr || service->nativeEntryDependency != nullptr ||
            isDirty(*service) || !CanSuspendStartedScheduleSound(engine, *service)) return false;
        ++activeSounds;
        return true;
    };
    const auto frame = engine.config.blockFrames == 0 ||
        observedAudioSequence > UINT64_MAX / engine.config.blockFrames
        ? UINT64_MAX : observedAudioSequence * engine.config.blockFrames;
    // Mixed children can select new work while later siblings are already prepared.
    // Advance their pages with audio so those selections retain an unpublished horizon.
    if (requiredPublicationFrame != nullptr)
        *requiredPublicationFrame = std::max(*requiredPublicationFrame,
            RollingPlayablePublicationFrame(engine, observedAudioSequence, UINT64_MAX));
    const bool cancelling = row.phase == harken::EnginePlayableStartPhase::Cancelling;
    // A music successor can be refused after the root was admitted. Keep
    // its first concrete failure through the ordinary cancellation drain.
    const auto failMusic = [&](VnResult result) {
        if (result == VN_OK) return;
        aggregate.failureReason = harken::PlayableControlReason::StartRefused;
        using Reason = harken::ActionTerminalReason;
        auto& invocation = row.Invocation();
        if (invocation.actionTerminalReason != Reason::None) return;
        invocation.actionTerminalResult = result;
        switch (result) {
        case VN_BACKPRESSURE:
            invocation.actionTerminalReason = Reason::Deadline;
            break;
        case VN_BAD_STREAM_FILE:
        case VN_CONTENT_NOT_LOADED:
            invocation.actionTerminalReason = Reason::MediaNotReady;
            break;
        default:
            invocation.actionTerminalReason = harken::ActionDeferredTerminalReason(result);
        }
    };
    if (aggregate.musicTree) failMusic(AdvanceMusicTree(engine, row, frame, cancelling));
    if (!aggregate.sourceCohorts.empty()) (void)ServiceScheduleSourceCohorts(engine, row, cancelling, blockingFrame);
    if (!cancelling && aggregate.music != nullptr) {
        auto& music = *aggregate.music;
        // Materialize before the full admission lead crosses the next onset.
        const auto earliest = QueueEarliestContinuationFrame(engine);
        const auto block = static_cast<std::uint64_t>(engine.config.blockFrames);
        const auto prepareThrough = earliest > UINT64_MAX - block ? UINT64_MAX : earliest + block;
        while (!music.finalPassMaterialized && music.nextPassOffsetFrames <= UINT64_MAX - row.startFrame &&
            row.startFrame + music.nextPassOffsetFrames < prepareThrough) {
            // Materialization has no read-cut or audio side effect. Each child
            // checks its actual fixed onset against the live publication frontier.
            const auto status = row.Invocation().packLease.leaseToken != 0
                ? AppendMusicSchedulePass(engine, row.Invocation().packPlaybackView, row, prepareThrough)
                : AppendMusicSchedulePass(engine, engine.variables.CurrentPlayableWorld(), row, prepareThrough);
            if (status == ScheduleMaterializeStatus::Ok) continue;
            if (blockingFrame != nullptr)
                *blockingFrame = std::min(*blockingFrame, row.startFrame + music.nextPassOffsetFrames);
            if (status != ScheduleMaterializeStatus::Capacity)
                aggregate.failureReason = harken::PlayableControlReason::StartRefused;
            break;
        }
        if (!music.finalPassMaterialized && music.nextPassOffsetFrames > UINT64_MAX - row.startFrame)
            aggregate.failureReason = harken::PlayableControlReason::StartRefused;
    }
    if (!cancelling && aggregate.failureReason == harken::PlayableControlReason::None &&
        aggregate.trackRepeat != nullptr && !aggregate.trackRepeat->finalPassMaterialized) {
        auto& repeat = *aggregate.trackRepeat;
        while (!repeat.finalPassMaterialized && aggregate.failureReason == harken::PlayableControlReason::None) {
            const auto before = repeat.nextIteration;
            bool known = true;
            bool predicted = false;
            bool natural = true;
            auto endOffset = repeat.finalEndOffsetFrames;
            auto* members = &aggregate.children;
            if (repeat.nextIteration > 1) {
                const auto current = std::find_if(repeat.batches.rbegin(), repeat.batches.rend(), [&](const auto& batch) {
                    return batch->iteration + 1u == repeat.nextIteration;
                });
                if (current == repeat.batches.rend()) {
                    engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
                    return true;
                }
                members = &(*current)->children;
            }
            if (!std::all_of(members->begin(), members->end(), [&](auto& child) noexcept {
                if (child.replacedBeforeOnset || child.loopIteration + UINT64_C(1) != repeat.nextIteration) return true;
                if (child.pendingEntry && !ServicePendingScheduleChild(engine, row, child, blockingFrame)) {
                    engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
                    return false;
                }
                if (child.pendingEntry) { known = false; return true; }
                if (!ServiceScheduleChildRecord(engine, row, child)) return false;
                if (child.logicalComplete) {
                    natural = natural && child.outcome.kind == harken::PlayableTerminalKind::NaturalCompletion;
                } else if (child.endOffsetFrames > repeat.finalEndOffsetFrames) {
                    std::uint64_t end = 0;
                    if (ResolveTrackMemberEnd(engine, row, child, &end)) {
                        endOffset = std::max(endOffset, end);
                        predicted = true;
                    } else known = false;
                }
                return true;
            })) return true;
            if (endOffset > UINT64_MAX - row.startFrame)
                aggregate.failureReason = harken::PlayableControlReason::StartRefused;
            else if (known && natural && (!predicted || endOffset < repeat.inheritedEndOffsetFrames) &&
                row.startFrame + endOffset < std::max(TrackRepeatPreparationLimit(engine), HandoffPreparationLimit(engine, row.startFrame)) &&
                (!predicted || (members->size() == 1 ? HasUnclaimedRender(engine) :
                    AvailableUnclaimedRenders(engine) >= members->size()))) {
                const auto next = std::max(row.startFrame + endOffset, QueueEarliestContinuationFrame(engine));
                if (next < row.startFrame) aggregate.failureReason = harken::PlayableControlReason::StartRefused;
                else {
                    repeat.nextPassOffsetFrames = next - row.startFrame;
                    const auto status = row.Invocation().packLease.leaseToken != 0
                        ? AppendTrackSchedulePass(engine, row.Invocation().packPlaybackView, row)
                        : AppendTrackSchedulePass(engine, engine.variables.CurrentPlayableWorld(), row);
                    if (status != ScheduleMaterializeStatus::Ok && status != ScheduleMaterializeStatus::Capacity)
                        aggregate.failureReason = harken::PlayableControlReason::StartRefused;
                }
            }
            if (repeat.nextIteration == before) break;
        }
    }
    if (!cancelling && aggregate.failureReason == harken::PlayableControlReason::None &&
        aggregate.ordinary != nullptr && !row.scheduleSourceSyncOwner.Valid()) {
        const auto through = OrdinaryLoopPreparationLimit(engine, row);
        if (!FillMusicOrdinaryFrontiers(engine, row, through, blockingFrame, 0))
            aggregate.failureReason = harken::PlayableControlReason::StartRefused;
    }
    bool allLogical = true;
    bool allNatural = true;
    bool allReleased = true;
    row.childLiveCount = 0;
    row.childAudibleRetiringCount = 0;
    bool hasChildren = false;
    if (!aggregate.VisitChildren([&](auto& child) noexcept {
        hasChildren = true;
        if (!cancelling && aggregate.ordinary != nullptr && aggregate.ordinary->unpublished == &child) {
            allLogical = allNatural = allReleased = false;
            ++row.childLiveCount;
            return true;
        }
        if (!ServicePendingScheduleChild(engine, row, child, blockingFrame)) {
            engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
            return false;
        }
        if (child.pendingEntry) {
            candidate = false;
            allLogical = allNatural = allReleased = false;
            ++row.childLiveCount;
            return true;
        }
        if (!ServiceScheduleChildRecord(engine, row, child)) return false;
        if (child.musicLeaf && child.logicalComplete && MusicExitExpected(*child.musicLeaf) &&
            child.outcome.kind == harken::PlayableTerminalKind::RequestedStop)
            child.replacedBeforeOnset = true;
        // The child already owns its schedule. Make its onset consumable
        // even if the game skips the control update at this boundary.
        if (!cancelling && requiredPublicationFrame && !child.replacedBeforeOnset && !child.logicalComplete &&
            child.startOffsetFrames <= UINT64_MAX - row.startFrame) {
            const auto onset = row.startFrame + child.startOffsetFrames;
            const bool selected = aggregate.ordinary && aggregate.ordinary->selectAtSoundOnset && child.loopIteration != 0;
            const auto* service = engine.ResolvePlayableService(child.service);
            const bool waiting = aggregate.trackRepeat && child.content.kind == harken::PlayableKindV1::Sound &&
                service && WaitForHandoffSource(engine, *service, blockingFrame);
            if (!waiting && onset > *requiredPublicationFrame &&
                (selected || onset < HandoffPreparationLimit(engine, row.startFrame))) {
                if (service && ((aggregate.trackRepeat && child.content.kind == harken::PlayableKindV1::Sound) ||
                    service->phase == harken::EnginePlayableStartPhase::Filed ||
                    service->phase == harken::EnginePlayableStartPhase::Started))
                    *requiredPublicationFrame = onset;
            }
        }
        if (candidate) candidate = inspectServicedChild(child);
        allLogical = allLogical && child.logicalComplete;
        allNatural = allNatural && child.logicalComplete && (child.replacedBeforeOnset ||
            child.outcome.kind == harken::PlayableTerminalKind::NaturalCompletion);
        allReleased = allReleased && child.resourcesReleased && child.naturalClipDeadline.Empty() && child.sourceExits.empty() && child.QueueCompletionReleased();
        if (!child.logicalComplete) ++row.childLiveCount;
        else if (!child.resourcesReleased) ++row.childAudibleRetiringCount;
        aggregate.completionOrdinal = std::max(aggregate.completionOrdinal,
            child.outcome.naturalCompletionOrdinal);
        if (!cancelling && !child.replacedBeforeOnset &&
            ((child.reason != harken::PlayableControlReason::None && child.reason != harken::PlayableControlReason::Natural) ||
             (child.logicalComplete && child.outcome.kind != harken::PlayableTerminalKind::NaturalCompletion))) {
            const auto failure = child.reason == harken::PlayableControlReason::None ||
                child.reason == harken::PlayableControlReason::Natural ||
                child.reason == harken::PlayableControlReason::StopRequested
                ? harken::PlayableControlReason::StartRefused : child.reason;
            if (child.sourceCohort != nullptr) child.sourceCohort->failure = failure;
            const auto* sourceOwner = engine.ResolvePlayableService(child.sourceCohortFailureOwner);
            const bool localSource = failure == harken::PlayableControlReason::StartRefused &&
                sourceOwner != nullptr && IsPlayableServiceDescendant(engine, row, *sourceOwner);
            if (localSource) row.sourceCohortFailureOwner = child.sourceCohortFailureOwner;
            else if (child.sourceCohort == nullptr) {
                if (aggregate.musicTree && child.musicLeaf && failure == harken::PlayableControlReason::StartRefused &&
                    WaitForMusicPrefix(engine, *aggregate.musicTree->tree, *child.musicLeaf, frame)) return true;
                aggregate.failureReason = failure;
                if (child.musicLeaf && failure == harken::PlayableControlReason::StartRefused)
                    failMusic(child.musicLeaf->admissionResult != VN_OK ? child.musicLeaf->admissionResult :
                        static_cast<VnResult>(child.outcome.resultCode));
            }
        }
        return true;
    })) return true;
    if (aggregate.musicTree && !cancelling && aggregate.failureReason == harken::PlayableControlReason::None)
        failMusic(PublishMusicTree(engine, row, frame));
    const auto reclaimBatches = [&](auto& batches) {
        // Only successor batches are reclaimable here. Initial attempt owners
        // may still borrow the original children until their forest transfers.
        std::erase_if(batches, [&](const auto& batch) noexcept {
            if (aggregate.trackRepeat != nullptr && !aggregate.trackRepeat->finalPassMaterialized &&
                batch->iteration + UINT64_C(1) == aggregate.trackRepeat->nextIteration) return false;
            for (const auto& child : batch->children) {
                if (child.musicLeaf || child.sourceCohort != nullptr || child.pendingEntry || !child.logicalComplete || !child.resourcesReleased ||
                    !child.naturalClipDeadline.Empty() || !child.sourceExits.empty()) return false;
                for (const auto& attempt : engine.actionPlayScratch) {
                    if (attempt.pendingScheduleChild == &child) { borrowerObserved = true; return false; }
                    if (attempt.storage.scheduleChildren == nullptr) continue;
                    for (const auto& owner : attempt.storage.scheduleChildren->owners)
                        if (owner.record == &child) { borrowerObserved = true; return false; }
                }
            }
            return true;
        });
    };
    if (aggregate.musicTree) reclaimBatches(aggregate.musicTree->batches);
    if (aggregate.music != nullptr) reclaimBatches(aggregate.music->batches);
    if (aggregate.trackRepeat != nullptr) reclaimBatches(aggregate.trackRepeat->batches);
    if (aggregate.ordinary != nullptr) {
        // Only successor batches are reclaimable here. Initial attempt owners
        // may still borrow the original children until their forest transfers.
        std::erase_if(aggregate.ordinary->batches, [&](const auto& batch) noexcept {
            for (const auto& child : batch->children) {
                if (&child == aggregate.ordinary->unpublished ||
                    (aggregate.ordinary->awaitingChildEnd && &child == aggregate.ordinary->tail)) return false;
                if (child.sourceCohort != nullptr || child.pendingEntry || !child.logicalComplete || !child.resourcesReleased ||
                    !child.naturalClipDeadline.Empty() || !child.sourceExits.empty()) return false;
                for (const auto& attempt : engine.actionPlayScratch) {
                    if (attempt.pendingScheduleChild == &child) { borrowerObserved = true; return false; }
                    if (attempt.storage.scheduleChildren == nullptr) continue;
                    for (const auto& owner : attempt.storage.scheduleChildren->owners)
                        if (owner.record == &child) { borrowerObserved = true; return false; }
                }
            }
            return true;
        });
    }
    if (aggregate.failureReason != harken::PlayableControlReason::None &&
        !aggregate.cancellationRequested) {
        row.sourceCohortFailureOwner = {};
        row.controlReason = aggregate.failureReason;
        row.controlLifecycle = harken::PlayableControlLifecycle::FailingSourceActive;
        if (harken::StopPlayable(engine, row.rootInstance, 0) != harken::PlayableControlStatus::Ok)
            return true;
        aggregate.cancellationRequested = true;
    }
    const auto workIdentity = engine.CapturePlayableServiceWorkIdentity(row.identity.slot);
    const bool suspend = candidate && activeSounds != 0 && !borrowerObserved &&
        !engine.runtimeRecreateRequired && !aggregate.cancellationRequested &&
        aggregate.failureReason == harken::PlayableControlReason::None &&
        row.phase == harken::EnginePlayableStartPhase::Started;
    // Registration survives wake-up. Only actual service can discharge the
    // next pass obligation; a Dirty bit alone must not freeze its timeline page.
    if (engine.scheduleAggregateDue.Prepared(workIdentity) ||
        (suspend && engine.scheduleAggregateDue.PrepareOwner(workIdentity))) {
        const auto* music = aggregate.music.get();
        const bool pendingPass = row.phase != harken::EnginePlayableStartPhase::Cancelling &&
            music != nullptr && !music->finalPassMaterialized &&
            music->nextPassOffsetFrames <= UINT64_MAX - row.startFrame;
        bool recorded = true;
        if (pendingPass) {
            const harken::RuntimeDueTime<harken::RuntimeFrameClock> next{
                row.startFrame + music->nextPassOffsetFrames};
            recorded = engine.scheduleAggregateDue.Contains(workIdentity)
                ? engine.scheduleAggregateDue.Retime(workIdentity, next)
                : engine.scheduleAggregateDue.Insert(workIdentity, next);
        } else if (engine.scheduleAggregateDue.Contains(workIdentity)) {
            recorded = engine.scheduleAggregateDue.Erase(workIdentity);
        }
        if (!recorded) engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
        else if (suspend) engine.SetPlayableServiceNeedsWork(row, false);
    }
    if (row.phase == harken::EnginePlayableStartPhase::Cancelling) {
        if (allLogical) {
            (void)engine.playableInstances.AdvanceLifecycle(row.rootInstance,
                harken::PlayableLifecycle::LogicalComplete);
        }
        if (allReleased) ReleaseAdmissionOccupancyAndRetire(engine, row, observedAudioSequence);
        return true;
    }
    if (row.lastAppliedBlockSequence != 0 &&
        row.controlLifecycle == harken::PlayableControlLifecycle::Preparing) {
        row.phase = harken::EnginePlayableStartPhase::Started;
        row.controlLifecycle = harken::PlayableControlLifecycle::Active;
    }
    const bool localSourceFailure = allLogical && !allNatural &&
        (row.sourceCohortFailureOwner.Valid() ||
         std::any_of(aggregate.sourceCohorts.begin(), aggregate.sourceCohorts.end(),
            [](const auto& cohort) { return cohort->failure != harken::PlayableControlReason::None; }));
    if (localSourceFailure) {
        row.controlReason = harken::PlayableControlReason::StartRefused;
        row.controlLifecycle = harken::PlayableControlLifecycle::FailingSourceActive;
        if (harken::StopPlayable(engine, row.rootInstance, 0) == harken::PlayableControlStatus::Ok)
            aggregate.cancellationRequested = true;
        return true;
    }
    if (aggregate.music != nullptr) {
        const auto& music = *aggregate.music;
        if (!music.finalPassMaterialized || music.finalEndOffsetFrames > UINT64_MAX - row.startFrame ||
            frame < row.startFrame + music.finalEndOffsetFrames) return true;
    }
    if (aggregate.trackRepeat != nullptr) {
        const auto& repeat = *aggregate.trackRepeat;
        if (!repeat.finalPassMaterialized || repeat.finalEndOffsetFrames > UINT64_MAX - row.startFrame ||
            frame < row.startFrame + repeat.finalEndOffsetFrames) return true;
    }
    if (aggregate.ordinary != nullptr) {
        const auto& ordinary = *aggregate.ordinary;
        if (!ordinary.exhausted || ordinary.nextOffsetFrames > UINT64_MAX - row.startFrame ||
            frame < row.startFrame + ordinary.nextOffsetFrames) return true;
    }
    if (aggregate.musicTree) {
        if (!MusicTreeFinished(row, frame)) return true;
        aggregate.completionOrdinal = std::max({UINT64_C(1), aggregate.completionOrdinal, observedAudioSequence});
    }
    if (!aggregate.musicTree && !hasChildren && !row.hasZeroWorkCompletion) {
        engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
        return true;
    }
    if (row.hasZeroWorkCompletion && frame < row.zeroWorkCompletionFrame) {
        if (requiredPublicationFrame != nullptr)
            *requiredPublicationFrame = std::max(*requiredPublicationFrame,
                RollingPlayablePublicationFrame(engine, observedAudioSequence, row.zeroWorkCompletionFrame));
        return true;
    }
    if (row.hasZeroWorkCompletion) {
        const auto block = static_cast<std::uint64_t>(engine.config.blockFrames);
        const auto ordinal = row.zeroWorkCompletionFrame / block + (row.zeroWorkCompletionFrame % block != 0);
        aggregate.completionOrdinal = std::max({UINT64_C(1), aggregate.completionOrdinal, ordinal});
    }
    if (allLogical && allNatural) {
        if (!PublishNaturalPlayableCompletion(engine, row.rootInstance, aggregate.completionOrdinal)) {
            engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
            return true;
        }
        row.phase = harken::EnginePlayableStartPhase::Started;
        row.controlLifecycle = harken::PlayableControlLifecycle::LogicalComplete;
        row.controlReason = harken::PlayableControlReason::Natural;
        row.pendingFutureCount = 0;
        if (!aggregate.parentNotified) {
            if (owner.parent != 0 && !ConsumeNaturalContainerChild(engine, owner.parent, row.rootInstance)) {
                engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
                return true;
            }
            aggregate.parentNotified = true;
        }
        if (allReleased) ReleaseAdmissionOccupancyAndRetire(engine, row, observedAudioSequence);
    }
    return true;
}

bool ResolvePreparedMemberEnd(harken::Engine& engine, const harken::EnginePlayableServiceRow& row,
    const harken::EnginePlayableMemberRecord* member, std::uint64_t& end) noexcept {
    const auto* voice = member ? &member->voice : engine.ResolvePlayableServiceVoice(row);
    if (!voice || !row.InvocationValid()) return false;
    const auto render = member ? member->render : row.renderHandle;
    const auto slot = static_cast<std::uint32_t>(render);
    const auto& lease = row.Invocation().packLease;
    harken::KnownCompletionFactsV1 facts{};
    const auto leaf = member ? member->leaf.stableId : row.leaf.stableId;
    if (!ResolveLeafCompletionFacts(engine, *voice, leaf, lease.leaseToken ? &lease : nullptr, facts)) return false;
    std::uint64_t duration = 0;
    auto start = member ? member->startFrame : row.startFrame;
    if (harken::ResolveKnownCompletionDuration(facts, &duration) != harken::CompletionPredictability::KnownFinite ||
        !duration) return false;
    if (slot < engine.timelineVoiceInstallIdentities.size()) {
        const auto& installed = engine.timelineVoiceInstallIdentities[slot];
        if (render && installed.renderHandle == render) {
            if (!member || row.queueMode) start = installed.onsetFrame;
        }
    }
    if (duration > UINT64_MAX - start) return false;
    end = start + duration;
    return true;
}

static bool ResolveChildEnd(harken::Engine& engine, harken::EnginePlayableServiceRow& row,
    std::uint64_t& end, std::size_t depth, bool projected, std::uint64_t signalLimit) noexcept {
    if (depth >= harken::kSelectionPathNodeCapacity || !row.InvocationValid() ||
        row.controlReason != harken::PlayableControlReason::None || row.pendingCancellationIntent ||
        // Immediate entry may still rebase the child and all of its members.
        row.pendingImmediateEntry) return false;
    const auto childEnd = [&](const harken::EnginePlayableServiceReference& reference, std::uint64_t& frame, bool future = false) noexcept {
        auto* child = engine.ResolvePlayableService(reference);
        return child && engine.ResolvePlayableService(child->parentService) == &row &&
            ResolveChildEnd(engine, *child, frame, depth + 1u, projected || future, signalLimit);
    };
    if (row.scheduleAggregate) {
        const auto& schedule = *row.scheduleAggregate;
        if ((schedule.music && !schedule.music->finalPassMaterialized) ||
            (schedule.trackRepeat && !schedule.trackRepeat->finalPassMaterialized) ||
            (schedule.ordinary && !schedule.ordinary->exhausted)) return false;
        end = row.hasZeroWorkCompletion ? row.zeroWorkCompletionFrame : row.startFrame;
        return schedule.VisitChildren([&](const auto& item) noexcept {
            if (item.logicalComplete) return true;
            std::uint64_t frame = 0;
            if (!childEnd(item.service, frame)) return false;
            if (item.endOffsetFrames <= UINT64_MAX - row.startFrame)
                frame = std::min(frame, row.startFrame + item.endOffsetFrames);
            end = std::max(end, frame);
            return true;
        });
    }
    if (row.queueMode) {
        if (!row.HasFeatureArrays()) return false;
        const auto& payload = row.QueuePayload();
        // A pending outer signal holds its selected exit against Reset.
        // Other callers can only follow versions already past the cutoff.
        if (payload.nativeTransitionPending && !payload.nativeTransitionApplied) {
            const harken::EngineQueueFutureFilingLayout* filing = &row.QueueFiling();
            const auto floor = QueueEarliestContinuationFrame(engine);
            const auto block = engine.config.blockFrames;
            harken::QueueInstanceSnapshot state{};
            if (row.queueAbortRequested || !block || !row.scheduleVariableChildren ||
                !engine.queueInstances.Capture(row.queueInstance, &state) ||
                state.pendingVersion != filing->queueConditional.version ||
                (state.pendingActivation != harken::ConditionalQueueActivation::Waiting &&
                 state.pendingActivation != harken::ConditionalQueueActivation::Activated)) return false;
            for (std::size_t i = 0; i < row.scheduleVariableChildren->size(); ++i) {
                if ((!signalLimit && filing->queueTransitionEndFrame >= floor) ||
                    !engine.queueInstances.ProvePendingConditionalIdentity(row.queueInstance,
                        filing->queueConditional, filing->queueDecision)) return false;
                const auto* target = PendingNativeQueueTarget(engine, row, filing->queueConditional.version);
                if (!target || target->logicalComplete || target->resourcesReleased) return false;
                if (!filing->queueSuccessorSignalOnlyNoOverlap) {
                    return childEnd(target->service, end, true) && end > filing->queueTransitionEndFrame &&
                        (end / block <= floor / block || end < signalLimit) &&
                        (filing->queueDecisionCommitted ||
                         ((projected || signalLimit || end / block == filing->queueTransitionEndFrame / block) &&
                          engine.decisions.IsOpen(filing->queueDecision)));
                }
                const auto* next = PendingNativeQueueExit(engine, row, *target);
                if (!next || next->queueChain.next.version <= filing->queueConditional.version) return false;
                filing = next->queueFollowingFiling.get();
            }
            return false;
        }
        if (row.queueContinuationPrepared && payload.preparedTerminalRender) {
            const auto& filing = row.QueueFiling();
            auto* bank = filing.queueSuccessorProgramBank;
            auto arm = filing.queueSuccessorArm;
            auto render = payload.queueSuccessorRenderHandle;
            auto index = filing.queueSuccessorPrograms.first;
            auto version = filing.queueConditional.version;
            if (render != payload.preparedTerminalRender) {
                if (!bank || !bank->chain.recorded || bank->chain.render != render ||
                    !engine.queueInstances.ProvePendingConditionalIdentity(row.queueInstance,
                        filing.queueConditional, filing.queueDecision)) return false;
                while (render != payload.preparedTerminalRender) {
                    bank = bank->chain.following;
                    if (!bank || !bank->chain.recorded || bank->chain.privateCleanupPending ||
                        bank->chain.conditional.version <= version ||
                        !engine.queueInstances.ProvePendingConditionalIdentity(row.queueInstance,
                            bank->chain.conditional, bank->chain.decision)) return false;
                    version = bank->chain.conditional.version;
                    render = bank->chain.render;
                    arm = bank->chain.arm;
                    index = 0;
                }
            }
            const auto* last = engine.FindQueueProgramMember(bank, index);
            if (last && last->render == render && arm.Valid() && harken::Engine::SameOriginalSingleArm(last->arm, arm))
                return ResolvePreparedMemberEnd(engine, row, last, end);
        }
        if (!payload.stagedSignals.empty() || row.frontierAcceptedSignal.Valid()) {
            const bool last = payload.stagedSignals.empty() ? !row.QueueFiling().queueSuccessorSignalOnlyNoOverlap
                : !payload.stagedSignals.back().hasSuccessor;
            if (const auto* target = LastQueueSignalChild(row)) {
                const auto start = payload.stagedSignals.empty() ? row.frontierAcceptedSignal.order.executeFrame
                    : payload.stagedSignals.back().accepted.order.executeFrame;
                return last && !row.queueAbortRequested && !target->logicalComplete && !target->resourcesReleased &&
                    childEnd(target->service, end) && end > start;
            }
        }
        if (!row.queueNaturalEnd || row.queueContinuationPrepared) return false;
        const auto frame = row.QueuePayload().queueCompletionFrame;
        if (frame > row.startFrame) {
            end = frame;
            return true;
        }
        if (row.frontierChildService.Valid()) return childEnd(row.frontierChildService, end);
        if (row.scheduleLeafCount > 1) return ResolveOrdinaryMembersEnd(engine, row, end);
        const auto* current = payload.queueCurrentPrograms.count ?
            engine.FindQueueProgramMember(payload.queueCurrentProgramBank, payload.queueCurrentPrograms.first) : nullptr;
        if (!current) current = engine.FindLogicalPlayableMember(row.scheduleStorageBase);
        if (current && (current->render != row.renderHandle || !harken::Engine::SameOriginalSingleArm(current->arm, row.arm))) return false;
        return ResolvePreparedMemberEnd(engine, row, current, end);
    }
    if (row.variableControlInstance.Valid()) {
        // A pending control can read a different value when it starts.
        if (projected || row.variableControlDiscreteRetargetPrepared || row.variableControlRetargetPrepared ||
            !row.scheduleLeafCount) return false;
        end = row.hasZeroWorkCompletion ? row.zeroWorkCompletionFrame : row.startFrame;
        for (unsigned i = 0; i < row.scheduleLeafCount; ++i) {
            // A selection installed by the enclosing schedule may reference a
            // member in a different partition. Validate that binding and its epoch.
            const bool continuous = row.variableControlIndependentFrontier && i >= row.variableControlDiscreteMemberCount;
            const auto index = continuous
                ? row.variableControlContinuousMemberOffset + i - row.variableControlDiscreteMemberCount : i;
            if (index >= engine.playableStorage.memberStride || row.scheduleStorageBase >= engine.PlayableMemberCount() ||
                index >= engine.PlayableMemberCount() - row.scheduleStorageBase) return false;
            const auto* member = engine.FindLogicalPlayableMember(row.scheduleStorageBase + index);
            std::uint64_t frame = 0;
            if (!member || !ResolvePreparedMemberEnd(engine, row, member, frame)) return false;
            end = std::max(end, frame);
        }
        // A member can be an alias to the currently sounding clip. Respect
        // the entire selected branch, including its still-pending entries.
        if (row.scheduleVariableChildren) {
            for (const auto& item : *row.scheduleVariableChildren) {
                if (item.logicalComplete) continue;
                std::uint64_t frame = 0;
                if (!childEnd(item.service, frame)) return false;
                end = std::max(end, frame);
            }
        }
        if (!row.variableControlDiscreteNextEvaluationFrame || row.variableControlDiscreteNextEvaluationFrame >= end)
            return true;
        // The discrete evaluator reserves a decision and a publication before
        // the new selection can take effect. Once that earliest possible
        // change falls past this branch, its natural end is stable.
        const auto block = static_cast<std::uint64_t>(engine.config.blockFrames);
        const auto lead = std::max<std::uint64_t>(4u, engine.timelinePool.PublishLeadQuanta() + 2ull);
        const auto rendered = engine.mixer.BlocksRendered();
        if (!block) return false;
        if (end <= engine.timelinePool.PublishCutoffFrame() ||
            rendered > UINT64_MAX - lead || (end - 1u) / block < rendered + lead) return true;
        const auto* program = ResolveVariableControlProgram(engine, row);
        const auto earliest = std::max((rendered + lead) * block, row.variableControlDiscreteNextEvaluationFrame);
        std::uint64_t decision = 0;
        return program && harken::ResolveVariableControlCadenceFrame(row.startFrame,
            program->evaluationPeriodFrames, earliest, &decision) && decision >= end;
    }
    if (IsOrdinaryContainerStart(row)) {
        PrepareOrdinarySoundMembers(engine, row);
        harken::ContainerPlaybackRow play{};
        if (!engine.containerPlayback.Capture(row.ownerInstance, &play) || !play.activeChild ||
            play.expectedScheduleEpoch != row.ownerEpoch || play.loopLimit <= play.completedSelections) return false;
        const auto remaining = play.loopLimit - play.completedSelections;
        if (remaining > 1 && !row.ordinaryChildHandoff && row.frontierChildService.Valid())
            PrepareOrdinaryNativeHandoff(engine, row, depth);
        // A speculative sibling is still revocable. Only expose the end of
        // a complete chain in the next publication window.
        if (const auto* future = row.ordinaryChildHandoff.get(); future && remaining > 1 &&
            // Music owns its crop and stop boundary until the last child is active.
            !HasMusicScheduleAncestor(engine, row) && future->withdrawFrom == SIZE_MAX && !future->entry.pendingEntry &&
            future->published.size() == remaining - 1 && future->predecessor == play.activeChild &&
            future->predecessorEpoch == play.activeChildEpoch)
            return childEnd(future->published.back(), end, true) &&
                end / engine.config.blockFrames <= QueueEarliestContinuationFrame(engine) / engine.config.blockFrames;
        if (row.frontierChildService.Valid())
            return remaining == 1 && childEnd(row.frontierChildService, end);
        if (!row.HasFeatureArrays()) return false;
        if (remaining == 1 && row.scheduleLeafCount > 1)
            return ResolveOrdinaryMembersEnd(engine, row, end);
        const auto* member = engine.FindPlayableMember(row, 0);
        auto* next = &row.PreparedLoopSound();
        for (unsigned i = 1; i < remaining; ++i) {
            if (!next->bank) return false;
            member = engine.FindQueueProgramMember(next->bank, 0);
            if (!member) return false;
            next = &next->bank->followingLoopSound;
        }
        return ResolvePreparedMemberEnd(engine, row, member, end);
    }
    return ResolvePreparedMemberEnd(engine, row, engine.FindPlayableMember(row, 0), end);
}

bool ResolvePreparedChildEnd(harken::Engine& engine, harken::EnginePlayableServiceRow& row,
    std::uint64_t& end, std::size_t depth, bool projected) noexcept {
    return ResolveChildEnd(engine, row, end, depth, projected, 0);
}

bool HasAcceptedQueueAncestor(harken::Engine& engine, const harken::EnginePlayableServiceRow& row) noexcept {
    for (auto* parent = engine.ResolvePlayableService(row.parentService); parent;
            parent = engine.ResolvePlayableService(parent->parentService)) {
        if (parent->queueMode && parent->HasFeatureArrays() &&
            (parent->frontierAcceptedSignal.Valid() || !parent->QueuePayload().stagedSignals.empty())) return true;
    }
    return false;
}

bool ResolveQueueSignalSourceEnd(harken::Engine& engine, harken::EnginePlayableServiceRow& queue,
    harken::EnginePlayableServiceRow& source, std::uint64_t& end) noexcept {
    auto limit = ControlPreparationLimit(engine);
    // A linked entry can apply and await its read fence for one more block.
    // Reserve its successor before that settlement occupies the next turn.
    if (queue.frontierAcceptedSignal.Valid() || !queue.QueuePayload().stagedSignals.empty() ||
        HasAcceptedQueueAncestor(engine, queue)) {
        const auto block = engine.config.blockFrames;
        limit = std::min(engine.timelinePool.WindowEndFrame(), limit > UINT64_MAX - block ? UINT64_MAX : limit + block);
    }
    return ResolveChildEnd(engine, source, end, 0, false, limit) && end > source.startFrame &&
        end >= QueueEarliestContinuationFrame(engine) && end < limit;
}

bool ServiceStartedScheduleSoundWithoutPendingWork(harken::Engine& engine,
    harken::EnginePlayableServiceRow& row) noexcept {
    if (!row.parentService.Valid() || !IsStartedSingleSound(row) ||
        !HasNoPendingStartedSoundWork(row) || row.scheduleAggregate != nullptr ||
        row.scheduleTerminalChild != nullptr || row.scheduleVariableChildren != nullptr ||
        row.nativeEntryDependency != nullptr) return false;
    const auto root = engine.playableInstances.Classify(row.rootInstance);
    if (!root.live) return false;
    const auto leaf = row.activeLeafInstance == row.rootInstance
        ? root : engine.playableInstances.Classify(row.activeLeafInstance);
    if (!leaf.live || leaf.terminalOutcome.kind != harken::PlayableTerminalKind::None) return false;
    auto* parent = engine.ResolvePlayableService(row.parentService);
    if (parent == nullptr || parent->scheduleAggregate == nullptr) return false;
    const auto* child = FindDirectScheduleAggregateChild(*parent, row.ownerInstance, row.ownerEpoch,
        row.parentChildOrdinal);
    if (child == nullptr || !child->lifecycleOwned || child->resourcesReleased ||
        !harken::Engine::SameSelectionServiceReference(child->service, PlayableServiceReference(row))) return false;
    auto ancestor = row.parentService;
    for (std::size_t depth = 0; ancestor.Valid() && depth < engine.playableServices.size(); ++depth) {
        const auto* current = engine.ResolvePlayableService(ancestor);
        if (current == nullptr || current->invocation != row.invocation ||
            current->invocationGeneration != row.invocationGeneration || current->pendingCancellationIntent != 0 ||
            current->controlLifecycle != harken::PlayableControlLifecycle::Active ||
            current->phase == harken::EnginePlayableStartPhase::Cancelling) return false;
        ancestor = current->parentService;
    }
    if (ancestor.Valid() || !harken::Engine::SameSelectionServiceReference(ancestor, {}) ||
        WaitingForQueueChildPromotion(engine, row)) return false;
    if (row.scheduleLeafCount == 0) return ServiceStartedSingleSound(engine, row);
    std::size_t slot = 0;
    if (!engine.ResolvePlayableMemberSlot(row.scheduleStorageBase, &slot)) return false;
    const auto& record = engine.ReadPlayableMember(slot);
    if (record.dynamic != 0) return false;
    return ServiceStartedSingleSound(engine, row, &record);
}

// Called only after the existing stable Sound path succeeded. Parents keep
// their original per-Update publication, clip and materialization responsibilities.
bool CanSuspendStartedScheduleSound(harken::Engine& engine,
    const harken::EnginePlayableServiceRow& row) noexcept {
    auto ancestor = row.parentService;
    if (!ancestor.Valid()) return false;
    const auto* pathChild = &row;
    for (std::size_t depth = 0; ancestor.Valid() && depth < engine.playableServices.size(); ++depth) {
        auto* parent = engine.ResolvePlayableService(ancestor);
        if (parent == nullptr || parent->invocation != row.invocation ||
            parent->invocationGeneration != row.invocationGeneration ||
            parent->phase != harken::EnginePlayableStartPhase::Started ||
            parent->controlLifecycle != harken::PlayableControlLifecycle::Active ||
            parent->controlReason != harken::PlayableControlReason::None ||
            !HasNoPendingStartedSoundWork(*parent) || parent->nativeEntryDependency != nullptr)
            return false;
        if (parent->queueMode) {
            const auto* current = parent->scheduleTerminalChild.get();
            const auto owner = engine.playableInstances.Classify(parent->ownerInstance);
            const auto child = engine.playableInstances.Classify(pathChild->ownerInstance);
            harken::ContainerPlaybackRow playback{};
            if (parent->root.kind != harken::PlayableKindV1::Container ||
                !parent->ordinaryLifecycleOwned || parent->scheduleAggregate != nullptr ||
                !parent->HasFeatureArrays() || !IsNativeScheduleContainerWrapper(engine, *parent) ||
                parent->queueContinuationPrepared || parent->QueuePayload().queueCurrentScheduleLeafCount != 0 ||
                parent->queueAbortRequested || parent->queueCleanupStarted || parent->terminalObserved ||
                current == nullptr || !current->lifecycleOwned || current->logicalComplete ||
                current->resourcesReleased || current->pendingEntry || current->queueRetiringOccurrence.generation != 0 ||
                !harken::Engine::SameSelectionServiceReference(current->service, PlayableServiceReference(*pathChild)) ||
                !owner.live || owner.scheduleEpoch != parent->ownerEpoch ||
                !child.live || child.scheduleEpoch != pathChild->ownerEpoch || child.parent != parent->ownerInstance ||
                !engine.containerPlayback.Capture(parent->ownerInstance, &playback) ||
                playback.expectedScheduleEpoch != parent->ownerEpoch ||
                playback.activeChild != pathChild->ownerInstance || playback.activeChildEpoch != pathChild->ownerEpoch)
                return false;
        } else if (parent->variableControlInstance.Valid()) {
            if (!IsCurrentVariableScheduleChild(engine, *parent, *pathChild)) return false;
        } else if ((parent->root.kind != harken::PlayableKindV1::Track &&
                    parent->root.kind != harken::PlayableKindV1::Segment) ||
                   parent->scheduleAggregate == nullptr || !parent->scheduleAggregate->committed ||
                   parent->scheduleAggregate->ordinary != nullptr || parent->ordinaryLifecycleOwned) {
            return false;
        }
        pathChild = parent;
        ancestor = parent->parentService;
    }
    if (ancestor.Valid() || !harken::Engine::SameSelectionServiceReference(ancestor, {})) return false;
    std::size_t slot = 0;
    if (!engine.ResolvePlayableMemberSlot(row.scheduleStorageBase, &slot)) return false;
    const auto& member = engine.ReadPlayableMember(slot).completion;
    const auto* source = engine.sourceTerminals.Resolve(member.source);
    // Arm-only fallback is not enough: this exact Source must provide the wake.
    return source != nullptr && source->leaf == row.activeLeafInstance &&
        source->acceptedEpoch == row.ownerEpoch && source->controller == row.rootInstance &&
        engine.ResolveSourceResourceOwner(source->resourceOwner) == &row;
}

} // namespace harken_api
