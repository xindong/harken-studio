#pragma once

#include "../Engine.h"
#include "../HarkenApiInternal.h"
#include "../action/ImmediatePlan.h"
#include "../playback/PreparationContracts.h"
#include "../schedule/LeafPreparation.h"
#include "QueueSuccessorPlan.h"
#include "TraversalPlan.h"

namespace harken_api {

bool PrepareGenericQueueCurrent(
    harken::Engine& engine, harken::EngineActionPlayScratch& parent,
    harken::EngineFrontierQueueOwnerContext& queueOwner,
    bool prepareSignalOnlyCurrent, ImmediateActionPlan* initialPlan = nullptr) noexcept;

// Compares addresses only, so it stays valid for entries whose record is gone.
bool BorrowsInitialQueueCurrentFrom(const harken::EngineInitialQueueEntryDecisionOwner& owner,
    const harken::EngineActionPlayStorage& storage) noexcept;

harken::EngineFrontierQueueCurrentOwnerContext* ResolveBorrowedInitialQueueCurrent(
    harken::Engine& engine, const harken::EngineInitialQueueEntryDecisionOwner& owner) noexcept;

harken::DecisionToken InitialQueueOwnerToken(harken::Engine& engine,
    const harken::EngineInitialQueueEntryDecisionOwner& owner) noexcept;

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

} // namespace harken_api
