#pragma once

#include "../Engine.h"
#include "../HarkenApiInternal.h"
#include "../container/TraversalPlan.h"
#include "../playback/ChildHandoff.h"
#include "../playback/PreparationContracts.h"
#include "ImmediatePlan.h"

namespace harken_api {

bool CommitInitialPlayableAttempt(
    harken::Engine& engine, harken::EngineActionPlayScratch& scratch,
    harken::LogicCommitSequence sequence,
    harken::PlayableInstanceHandle cohortRoot, bool refuseLate,
    bool* vcPageBatchCommitAttempted = nullptr, bool publishLinks = true) noexcept;

bool StageInitialQueueSuccessorStartMirrors(harken::Engine& engine,
    const harken::EnginePlayableServiceRow& row,
    const harken::EngineImmediateEntryAttempt& attempt,
    std::size_t queueProgramCount, bool vcOrigin) noexcept;

bool CapturePendingPrivateVcLaneEntryMapping(harken::Engine& engine,
    harken::EnginePlayableServiceRow& row, harken::EngineActionPlayScratch& scratch,
    harken::EngineImmediateEntryAttempt& attempt) noexcept;

bool PublishPendingVariableControlInitialArms(harken::Engine& engine,
    harken::EnginePlayableServiceRow& row, std::uint32_t& publishIndex,
    bool& successorMirrorExposed) noexcept;

bool PublishPendingVariableControlRoot(harken::Engine& engine,
    harken::EngineActionPlayScratch& scratch,
    harken::EngineImmediateEntryAttempt& attempt) noexcept;

bool TransferPendingVariableQueueRows(harken::Engine& engine,
    const harken::EngineImmediateEntryAttempt& attempt, std::uint64_t anchor,
    std::size_t queueMemberCount) noexcept;

[[maybe_unused]] bool CollectInitialQueueTimingMembers(
    harken::Engine& engine,
    const harken::EngineImmediateEntryAttempt& attempt,
    std::uint64_t finalEntryFrame, std::size_t* outCount,
    std::size_t* outProgramCount,
    std::size_t* outEventCount,
    std::size_t* outLeafCount,
    std::size_t* outGroupCount,
    std::size_t* outHolderCount) noexcept;

void DischargeInitialQueueTimingGates(harken::Engine& engine) noexcept;

void MarkOriginalPlainLaneRetired(harken::Engine& engine,
    harken::EngineImmediateEntryAttempt& attempt) noexcept;

void RetireNativeQueueResetStopLanes(harken::Engine& engine, std::uint64_t completed) noexcept;

bool PublishNativeQueueResetStops(harken::Engine& engine,
    harken::Engine::OriginalQueueReplacementHolder& holder,
    const harken::EnginePlayableServiceRow& row, std::uint64_t completed) noexcept;

bool ReturnOriginalPlainStopReference(harken::Engine& engine,
    harken::EngineAuthoredStopResource& resource, std::uint64_t completed) noexcept;

bool ReturnOriginalPlainSourceReferences(harken::Engine& engine,
    harken::EnginePlayableServiceRow& row, std::uint64_t completed,
    std::uint8_t requestIntent, std::uint32_t requestFadeMs,
    const harken::MonitorControlCause& cause) noexcept;

bool OriginalPlainSourceBackingHeld(const harken::Engine& engine,
    const harken::EnginePlayableServiceRow& row) noexcept;

bool ServiceOriginalPlainReceipt(harken::Engine& engine,
    harken::EngineImmediateEntryAttempt& attempt, std::uint64_t completed) noexcept;

void ServiceOriginalPlainEntry(harken::Engine& engine,
    harken::EngineImmediateEntryAttempt& attempt) noexcept;

bool IsIndependentRelativeSound(const harken::EnginePlayableServiceRow& row) noexcept;

#if defined(_WIN32) && defined(HARKEN_WINDOWS_GAME_LOW_LATENCY)
bool OnlyWaitingRelativeSounds(harken::Engine& engine) noexcept;
#endif

bool PreparePrivateInitialVcPageCohorts(ImmediateActionPlan& plan) noexcept;

bool PrepareInitialAttemptProducer(harken::Engine& engine,
    harken::EngineActionPlayScratch& attempt, harken::LogicCommitSequence sequence,
    harken::LogicCommitCoordinator::PreparedIssue* actualIssue,
    harken::EngineImmediateEntryAttempt* cohortAttempt) noexcept;

bool PrepareOriginalInitialAttemptProducer(harken::Engine& engine,
    harken::EngineActionPlayScratch& attempt,
    harken::LogicCommitCoordinator::PreparedIssue& actualIssue,
    harken::EngineImmediateEntryAttempt* cohortAttempt) noexcept;

bool PrepareDeferredInitialScheduleProducers(ImmediateActionPlan& plan) noexcept;

bool PrepareOriginalSingleCurrentProducers(ImmediateActionPlan& plan,
    harken::LogicCommitCoordinator::PreparedIssue& actualIssue) noexcept;

bool MatchesPendingInitialVariableLeafMembers(harken::Engine& engine,
    const harken::EngineActionPlayScratch& scratch) noexcept;

bool PrepareFixedInitialSelectionInputs(ImmediateActionPlan& plan, bool requireAccepted) noexcept;

bool PreparePendingInitialVariableGroups(ImmediateActionPlan& plan) noexcept;

bool FreezePendingInitialSelectionCensus(ImmediateActionPlan& plan) noexcept;

bool CommitInitialPlayableAttempt(
    harken::Engine& engine, harken::EngineActionPlayScratch& scratch,
    harken::LogicCommitSequence sequence,
    harken::PlayableInstanceHandle cohortRoot, bool refuseLate,
    bool* vcPageBatchCommitAttempted, bool publishLinks) noexcept;

bool PrepareQueueMusicSelectionCohort(ImmediateActionPlan& plan, bool accepted, bool checkHeads = true) noexcept;

void CommitImmediateActionPlays(
    void* opaque, std::uint32_t count,
    harken::LogicCommitSequence sequence) noexcept;

bool ReserveImmediateActionCommandHead(void* opaque, std::uint32_t count) noexcept;

void ReleaseImmediateActionCommandHead(void* opaque, std::uint32_t) noexcept;

void CommitImmediateActionCommandHead(void* opaque, std::uint32_t count,
                                     harken::LogicCommitSequence sequence) noexcept;

bool ReserveImmediateActionVariables(void* opaque,
                                     std::uint32_t count) noexcept;

void ReleaseImmediateActionVariables(void* opaque,
                                     std::uint32_t count) noexcept;

void CommitImmediateActionVariables(
    void* opaque, std::uint32_t count,
    harken::LogicCommitSequence sequence) noexcept;

} // namespace harken_api
