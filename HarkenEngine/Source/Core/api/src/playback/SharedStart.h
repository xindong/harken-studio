#pragma once

#include "../Engine.h"
#include "../HarkenApiInternal.h"
#include "../action/ImmediatePlan.h"
#include "../container/PreparationContext.h"
#include "../playback/ChildHandoff.h"
#include "../schedule/NativeTransition.h"

namespace harken_api {

bool RegisterSharedScheduleSourceCensus(harken::Engine& engine,
    harken::EnginePlayableServiceRow& row, std::uint64_t nativeEntryFrame = 0) noexcept;

bool CommitPreparedScheduleAggregate(
    harken::Engine& engine, harken::EngineActionPlayScratch& scratch,
    harken::LogicCommitSequence sequence, bool publishLinks = true) noexcept;

bool ServiceScheduleSourceCohorts(harken::Engine& engine, harken::EnginePlayableServiceRow& row,
    bool cancel, std::uint64_t* blockingFrame = nullptr) noexcept;

PendingScheduleEntryStatus PreparePendingScheduleVariableEntry(harken::Engine& engine,
    harken::EnginePlayableServiceRow& parent, harken::EngineScheduleAggregateChild& pending,
    harken::LogicCommitCoordinator::PreparedIssue* suppliedIssue = nullptr,
    harken::EngineActionPlayScratch* suppliedScratch = nullptr, bool prepareOnly = false,
    std::uint32_t executionOrdinal = 0, std::uint32_t* sharedSelectionCursor = nullptr) noexcept;

bool HasSharedScheduleSourceSettlement(harken::Engine& engine,
    const harken::EnginePlayableServiceRow& row) noexcept;

bool SharedScheduleSourceCompletionPending(const harken::Engine& engine,
    const harken::EnginePlayableServiceRow& row, std::uint64_t sequence) noexcept;

void PublishSharedScheduleSources(harken::Engine& engine, std::uint64_t* blockingFrame) noexcept;

void WakeRetiringRootSounds(harken::Engine& engine) noexcept;

bool CaptureScheduleTargetFade(harken::EngineScheduleAggregateChild& record,
    const harken::TimelineEventPayload* fade) noexcept;

bool RegisterSharedScheduleSourceCensus(harken::Engine& engine,
    harken::EnginePlayableServiceRow& row, std::uint64_t nativeEntryFrame) noexcept;

bool ResolveSharedScheduleInitialBoundary(harken::Engine& engine,
    harken::EngineFrontierAttemptToken forest, const harken::EnginePlayableServiceRow& row,
    std::uint64_t* initialFrame) noexcept;

bool ReplaceScheduleSourceMember(ContainerPreparationContext& context,
    const harken::EngineActionPlayScratch& scratch, harken::EnginePlayableServiceRow& parent,
    harken::EngineScheduleAggregateChild& replacement) noexcept;

void BindScheduleChildPreparation(ContainerPreparationContext& context,
    const harken::EnginePlayableServiceRow& parent,
    harken::EngineScheduleAggregateChild& record) noexcept;

ContainerPreparationContext MakeScheduleContinuationPreparationContext(
    harken::Engine& engine, const harken::PlayableWorldViewV1& world,
    const harken::LogicCommitCoordinator::PreparedIssue& issue,
    const harken::ActionFiringTable::PreparedChildIdentity& childIdentity,
    VnResult& result, bool& queueCapacity,
    const harken::EnginePlayableServiceRow& parent,
    harken::EngineScheduleAggregateChild& record, std::uint64_t startFrame) noexcept;

bool CanCommitQueueScheduleReadUses(harken::Engine& engine,
    harken::EngineActionPlayScratch& root) noexcept;

bool CanCommitInitialScheduleReadUses(harken::Engine& engine,
    harken::EngineActionPlayScratch& root) noexcept;

bool CommitInitialScheduleReadUses(harken::Engine& engine,
    harken::EngineActionPlayScratch& root) noexcept;

void PublishInitialScheduleMonitorSelections(harken::Engine& engine,
    harken::EngineActionPlayScratch& root) noexcept;

bool PrepareScheduleChildGraphProofs(harken::Engine& engine,
    harken::EngineActionPlayScratch& root) noexcept;

bool CommitPreparedScheduleAggregate(harken::Engine& engine,
    harken::EngineActionPlayScratch& scratch, harken::LogicCommitSequence sequence,
    bool publishLinks) noexcept;

bool ReserveScheduleAttemptChildren(harken::EngineActionPlayScratch& scratch,
    std::size_t count) noexcept;

bool PrepareScheduleChildAttempt(ContainerPreparationContext& parentContext,
    harken::EngineActionPlayScratch& parent, ContainerPreparationContext& context,
    harken::EngineScheduleAggregateChild& record) noexcept;

bool PrepareScheduleSourceCohortMetadata(ContainerPreparationContext& context,
    harken::EnginePlayableServiceRow& row, bool pack) noexcept;

bool PrepareTrackRepeat(harken::EngineActionPlayScratch& scratch) noexcept;

PendingScheduleEntryStatus PreparePendingScheduleVariableEntry(harken::Engine& engine,
    harken::EnginePlayableServiceRow& parent, harken::EngineScheduleAggregateChild& pending,
    harken::LogicCommitCoordinator::PreparedIssue* suppliedIssue,
    harken::EngineActionPlayScratch* suppliedScratch, bool prepareOnly,
    std::uint32_t executionOrdinal, std::uint32_t* sharedSelectionCursor) noexcept;

bool ServiceScheduleSourceCohorts(harken::Engine& engine, harken::EnginePlayableServiceRow& parent,
    bool cancel, std::uint64_t* blockingFrame) noexcept;

} // namespace harken_api
