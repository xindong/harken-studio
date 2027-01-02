#pragma once

#include "../Engine.h"
#include "../HarkenApiInternal.h"
#include "../playback/ChildHandoff.h"
#include "../schedule/MaterializedSchedule.h"

namespace harken_api {

bool CheckedScheduleDifference(std::int64_t value, std::int64_t entry,
                               std::int64_t* out) noexcept;

bool CheckedScheduleAdd(std::int64_t left, std::int64_t right,
                        std::int64_t* out) noexcept;

bool HasNativeMusicBody(const harken::SegmentScheduleProgramViewV1& segment, std::uint32_t playCount) noexcept;

std::uint32_t MaterializedScheduleTerminalCount(const MaterializedScheduleSet& schedule) noexcept;

std::uint32_t MaterializedScheduleTerminalCount(
    const harken::EngineScheduleAggregateState& schedule) noexcept;

ScheduleMaterializeStatus AppendMixedScheduleTerminal(
    harken::EngineScheduleAggregateState& out,
    const harken::PlayableRefV1& propertyRoot,
    const harken::PlayableRefV1& content,
    std::uint64_t startOffsetFrames, std::uint64_t endOffsetFrames,
    const std::array<std::uint32_t, harken::kSelectionPathNodeCapacity>& ordinals,
    const std::array<VnObjectId, harken::kSelectionPathNodeCapacity>& trackIds,
    const std::array<harken::SelectionPathNodeV1, harken::kSelectionPathNodeCapacity>& typedPath,
    std::uint32_t count, std::uint32_t maxTerminals) noexcept;

bool MixedSchedulePathLess(const harken::EngineScheduleAggregateChild& a,
                           const harken::EngineScheduleAggregateChild& b) noexcept;

bool ResolveScheduleAggregateChildFrames(const harken::EngineScheduleAggregateChild& child,
    std::uint64_t baseStartFrame, std::uint64_t* startFrame, std::uint64_t* endFrame) noexcept;

bool WaitForHandoffSource(harken::Engine& engine, const harken::EnginePlayableServiceRow& child,
                          std::uint64_t* blockingFrame) noexcept;

std::uint64_t TrackRepeatPreparationLimit(const harken::Engine& engine) noexcept;

bool ResolvePreparedChildEnd(harken::Engine& engine, harken::EnginePlayableServiceRow& row,
    std::uint64_t& end, std::size_t depth, bool projected = false) noexcept;

bool ServiceScheduleAggregate(
    harken::Engine& engine, harken::EnginePlayableServiceRow& row,
    std::uint64_t observedAudioSequence, std::uint64_t* blockingFrame,
    std::uint64_t* requiredPublicationFrame) noexcept;

bool ResolvePreparedMemberEnd(harken::Engine& engine, const harken::EnginePlayableServiceRow& row,
    const harken::EnginePlayableMemberRecord* member, std::uint64_t& end) noexcept;

bool HasAcceptedQueueAncestor(harken::Engine& engine, const harken::EnginePlayableServiceRow& row) noexcept;

bool ResolveQueueSignalSourceEnd(harken::Engine& engine, harken::EnginePlayableServiceRow& queue,
    harken::EnginePlayableServiceRow& source, std::uint64_t& end) noexcept;

bool ServiceStartedScheduleSoundWithoutPendingWork(harken::Engine& engine,
    harken::EnginePlayableServiceRow& row) noexcept;

bool CanSuspendStartedScheduleSound(harken::Engine& engine,
    const harken::EnginePlayableServiceRow& row) noexcept;

} // namespace harken_api
