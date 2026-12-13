#pragma once

#include "../Engine.h"
#include "../HarkenApiInternal.h"
#include "../container/TraversalPlan.h"
#include "../playback/ChildHandoff.h"
#include "../playback/PreparationContracts.h"
#include "ImmediatePlan.h"

namespace harken_api {

bool PrepareInheritedAuthoredStop(
    harken::Engine& engine, harken::PlayableInstanceHandle root, std::uint64_t onset,
    harken::DecisionToken decision, harken::EnginePreparedTimelineVoiceStart& prepared,
    const harken::EngineActionQueueReplacementScratch* nativeReplacement = nullptr) noexcept;

bool PrepareInheritedAuthoredStop(
    harken::Engine& engine, harken::PlayableInstanceHandle root, std::uint64_t onset,
    harken::DecisionToken decision, harken::EnginePreparedTimelineVoiceStart& prepared,
    const harken::EngineActionQueueReplacementScratch* nativeReplacement) noexcept;

void RetireCommittedAuthoredStopResources(
    harken::Engine& engine, harken::EnginePreparedAuthoredStop& resources) noexcept;

void DisarmAuthoredStopDecision(
    harken::Engine& engine, harken::DecisionToken decision) noexcept;

bool PrepareQueueProgramColumns(harken::Engine& engine, harken::EngineQueueProgramBank& bank,
    harken::QueueScheduleShape shape) noexcept;

bool ResetQueueProgramBank(harken::Engine& engine,
    harken::EngineQueueProgramBank& bank) noexcept;

bool CancelAuthoredStopOperation(
    harken::Engine& engine, harken::EngineAuthoredStopRoot& root,
    bool detachObserver = false) noexcept;

bool ClearQueueCompletionOwner(
    harken::Engine& engine, VnVoiceHandle render,
    const harken::KnownCompletionPredicateV1& completion) noexcept;

void ServiceAuthoredStops(
    harken::Engine& engine, std::uint64_t observed, std::uint64_t* blockingFrame,
    std::uint64_t* requiredPublicationFrame) noexcept;

bool TryQueueTimelineDeclickStop(
    harken::Engine& engine,
    harken::EngineTimelineOccurrence& occurrence) noexcept;

bool TryReleaseOccurrenceAfterFence(
    harken::Engine& engine, harken::OccurrenceToken& token,
    std::uint64_t observedAudioSequence) noexcept;

void RetireTimelineOccurrence(harken::Engine& engine,
                              harken::EngineTimelineOccurrence& occurrence);

void CancelPlayableSelections(
    harken::Engine& engine,
    harken::EnginePlayableServiceRow& row) noexcept;

bool CommitPlayableSelections(
    harken::Engine& engine,
    harken::EnginePlayableServiceRow& row,
    const harken::TimelineArmObservation* startedSound = nullptr) noexcept;

bool CaptureDeferredActionStopRoots(
    ImmediateActionPlan& plan, std::uint32_t plannedStepIndex,
    std::uint32_t* outCount, std::unique_ptr<harken::Engine::DeferredTreeBacking>& futureTrees) noexcept;

bool AuthoredStopOwnsCompletionBinding(
    harken::Engine& engine, const harken::EnginePlayableServiceRow& row,
    VnVoiceHandle render, const harken::CompletionMutationBinding& binding) noexcept;

bool PrepareImmediateActionStop(
    ImmediateActionPlan& plan, std::uint32_t plannedStepIndex) noexcept;

} // namespace harken_api
