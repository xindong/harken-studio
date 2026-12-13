#pragma once

#include "../Engine.h"
#include "../HarkenApiInternal.h"
#include "../PlayableRuntime.h"
#include "../playback/ChildHandoff.h"
#include "../playback/PlaybackTypes.h"

namespace harken_api {

bool PrepareGenericQueueCurrent(
    harken::Engine& engine, harken::EngineActionPlayScratch& parent,
    harken::EngineFrontierQueueOwnerContext& queueOwner,
    bool prepareSignalOnlyCurrent, ImmediateActionPlan* initialPlan = nullptr) noexcept;

bool PrepareImmediateActionQueueInstance(
    harken::Engine& engine,
    harken::EngineActionPlayScratch* scratch,
    harken::EnginePlayableServiceRow& row,
    const harken::ContainerProgramViewV3& program,
    const harken::EffectiveQueueState& initial,
    const harken::EffectiveQueueState& resetInitial,
    bool hasContinuation,
    std::uint32_t currentChildOrdinal,
    const harken::PlayableRefV1& selectedPlayable,
    harken::PlayableInstanceHandle ownerInstance,
    std::uint64_t ownerScheduleEpoch,
    std::uint64_t worldGeneration,
    std::uint64_t emitter, bool signalOnlyNoOverlap, bool prepareTerminalOccurrence,
    QueueActionInitialization action) noexcept;

bool PrepareImmediateActionQueueRoot(
    ImmediateActionPlan& plan,
    std::uint32_t plannedStepIndex,
    harken::EngineActionPlayScratch* scratch,
    const harken::ContainerProgramViewV3& program,
    const harken::EffectiveQueueState& initial,
    const harken::EffectiveQueueState& resetInitial,
    bool hasContinuation,
    std::uint32_t currentChildOrdinal,
    const harken::PlayableRefV1& selectedPlayable,
    harken::PlayableInstanceHandle ownerInstance = 0,
    std::uint64_t ownerEpoch = 0) noexcept;

harken::EngineFrontierQueueCurrentOwnerContext* ResolveBorrowedInitialQueueCurrent(
    harken::Engine& engine, const harken::EngineInitialQueueEntryDecisionOwner& owner) noexcept;

harken::DecisionToken InitialQueueOwnerToken(harken::Engine& engine,
    const harken::EngineInitialQueueEntryDecisionOwner& owner) noexcept;

bool PrepareInitialQueueEntryDecision(
    ImmediateActionPlan& plan, harken::EngineActionPlayScratch& scratch,
    harken::EnginePlayableServiceRow& row, std::uint16_t sliceCount) noexcept;

bool InitialQueueOriginalScratchRetryRetained(harken::Engine& engine,
    const harken::EngineActionPlayScratch& scratch) noexcept;

bool InitialQueueOriginalAttemptRetryRetained(ImmediateActionPlan& plan,
    const harken::EngineImmediateEntryAttempt& attempt) noexcept;

bool RetireInitialQueueOriginalGroupPrefix(harken::Engine& engine,
    harken::EngineActionPlayScratch& scratch) noexcept;

bool AbortInitialQueueConditionalOriginals(ImmediateActionPlan& plan,
    bool* hadOriginal) noexcept;

bool ObserveDirectDelayedCurrentBeforeSource(
    const harken::Engine& engine, const PreparedScheduleLeafStart* leaves,
    std::uint32_t count, std::uint64_t base, bool hasZeroWork,
    std::uint64_t zeroWork, std::uint64_t* outComplete) noexcept;

bool PrepareQueueContinuation(
    QueuePreparationEntry& entry,
    harken::EngineActionPlayScratch* scratch,
    const harken::ContainerProgramViewV3& program,
    const harken::EffectiveQueueState& current,
    const harken::EffectiveQueueState& initialNext,
    harken::EnginePlayableServiceRow* actualQueue = nullptr,
    PreparedImmediateQueueSuccessorSelection* retainedSelection = nullptr) noexcept;

bool PrepareImmediateActionQueueContinuation(
    ImmediateActionPlan& plan,
    harken::EngineActionPlayScratch* scratch,
    const harken::ContainerProgramViewV3& program,
    const harken::EffectiveQueueState& current,
    const harken::EffectiveQueueState& initialNext,
    harken::EnginePlayableServiceRow* actualQueue = nullptr,
    PreparedImmediateQueueSuccessorSelection* retainedSelection = nullptr) noexcept;

bool PrepareOwnedQueueFuture(QueuePreparationEntry& entry, harken::EngineActionPlayScratch& parent,
    harken::EnginePlayableServiceRow& queue, harken::PreparedQueueInstanceV1& preparedQueue,
    const harken::ContainerProgramViewV3& program, const harken::EffectiveQueueState& initial,
    const harken::EffectiveQueueState& next, const QueueFutureCurrentView& current,
    PreparedImmediateQueueSuccessorSelection* selection = nullptr) noexcept;

bool BindPreparedQueueLeafCompletionProgress(harken::Engine& engine,
    harken::EnginePreparedTimelineVoiceStart& voice, harken::OccurrenceToken occurrence,
    const harken::KnownCompletionFactsV1& facts,
    const harken::KnownCompletionPredicateV1& predicate) noexcept;

bool PrepareGenericQueueCurrent(harken::Engine& engine,
    harken::EngineActionPlayScratch& parent,
    harken::EngineFrontierQueueOwnerContext& queueOwner,
    bool prepareSignalOnlyCurrent, ImmediateActionPlan* initialPlan) noexcept;

bool PrepareQueueFuturesCore(QueuePreparationEntry& entry,
    harken::EngineActionPlayScratch& parent) noexcept;

bool PrepareInitialNestedQueueActionResources(ImmediateActionPlan& plan,
    harken::EngineActionPlayScratch& scratch) noexcept;

bool PrepareImmediateActionNestedQueueCompositeTree(
    ImmediateActionPlan& plan, std::uint32_t plannedStepIndex,
    harken::EngineActionPlayScratch* scratch,
    const harken::PlayableRefV1& root,
    const std::uint32_t* selectedOrdinals, std::uint32_t selectionCount,
    const MaterializedScheduleSet& materialized) noexcept;

} // namespace harken_api
