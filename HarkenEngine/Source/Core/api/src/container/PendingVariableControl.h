#pragma once

#include "../Engine.h"
#include "../HarkenApiInternal.h"
#include "../PlayableRuntime.h"
#include "../playback/ChildHandoff.h"
#include "../playback/PlaybackTypes.h"

namespace harken_api {

bool CapturePendingVariableQueueTimingOrdinal(const harken::EnginePlayableServiceRow& holder,
    std::uint64_t due, std::uint32_t* ordinal) noexcept;

bool AppendPendingVariableControlLaneEvents(harken::Engine& engine,
    harken::EnginePlayableServiceRow& row,
    harken::EngineActionPlayScratch& scratch,
    harken::EngineImmediateEntryAttempt& attempt,
    std::uint64_t earliestFrame,
    std::size_t queueMemberCount,
    std::size_t queueProgramCount,
    std::size_t queueEventCount,
    std::size_t queueGroupCount,
    std::uint32_t& eventCount) noexcept;

harken::EngineActionPlayScratch* ResolveRegisteredPrivateVcQueueProducer(
    harken::Engine& engine, const harken::EngineImmediateEntryAttempt& attempt,
    const harken::EnginePlayableServiceRow& holder) noexcept;

bool PendingVariableGroupHasDeterministicTreeDomain(harken::Engine& engine,
    const harken::EngineActionPlayScratch& producer,
    const harken::EngineImmediateEntryAttempt& attempt,
    const harken::Engine::OriginalPendingVariableGroupHolder& group) noexcept;

PendingVariableGroupSelectionResult ServicePendingVariableGroupSelectionReplacement(harken::Engine& engine,
    harken::EngineActionPlayScratch& producer, harken::EngineImmediateEntryAttempt& attempt) noexcept;

PendingVariableGroupSelectionResult ServiceRegisteredPendingVariableGroupSelectionReplacement(
    harken::Engine& engine, harken::EngineImmediateEntryAttempt& attempt) noexcept;

bool FilePendingVariableControlLane(harken::Engine& engine,
    harken::EnginePlayableServiceRow& row,
    harken::EngineActionPlayScratch& scratch,
    harken::EngineImmediateEntryAttempt& attempt,
    std::uint64_t earliestFrame,
    std::uint64_t* outAnchor,
    std::size_t queueMemberCount,
    std::size_t queueProgramCount,
    std::size_t queueEventCount,
    std::size_t queueGroupCount,
    bool* outWaiting) noexcept;

bool FileRegisteredPrivateVcRoot(harken::Engine& engine,
    harken::EngineImmediateEntryAttempt& attempt, std::uint64_t earliestFrame,
    std::uint64_t* outAnchor, bool* outWaiting, bool captureForStop = false) noexcept;

void ApplyInitialQueueSuccessorStartMirrors(harken::Engine& engine,
    const harken::EngineImmediateEntryAttempt& attempt,
    std::size_t queueProgramCount, bool restore) noexcept;

bool ShiftVariableControlDerivedTiming(harken::EnginePlayableServiceRow& service,
    std::uint64_t shift, bool moveForward, bool apply) noexcept;

bool CapturePendingPrivateVcArmPreparations(harken::Engine& engine,
    harken::EngineActionPlayScratch& producer, const harken::EngineImmediateEntryAttempt& attempt) noexcept;

bool ProvePendingVariableReplacementPublication(harken::Engine& engine,
    harken::EngineImmediateEntryAttempt& attempt,
    harken::EngineActionPlayScratch* const* children, std::uint32_t count,
    PendingPrivateVcRootPublicationProof& proof) noexcept;

void ApplyPendingPrivateVcRootGroupPublication(PendingPrivateVcRootPublicationProof& proof) noexcept;

void ApplyPendingPrivateVcRootLanePublication(PendingPrivateVcRootPublicationProof& proof) noexcept;

bool BindPendingVariableControlLane(harken::Engine& engine,
    harken::EnginePlayableServiceRow& row,
    harken::EngineActionPlayScratch& scratch,
    harken::EngineImmediateEntryAttempt& attempt,
    std::uint64_t anchor,
    std::size_t queueMemberCount,
    std::size_t queueProgramCount,
    std::size_t queueGroupCount) noexcept;

bool ReanchorInitialQueueFrame(std::uint64_t oldFrame,
                               std::uint64_t oldEntryFrame,
                               std::uint64_t newEntryFrame,
                               std::uint64_t* outFrame) noexcept;

harken::EnginePlayableServiceRow* ResolveInitialQueueTimingEntry(
    harken::Engine& engine, harken::EnginePlayableServiceRow& member,
    const harken::EngineImmediateEntryAttempt* attempt) noexcept;

bool MatchesPrivateCommittedInitialQueueTimingMember(harken::Engine& engine,
    const harken::EnginePlayableServiceRow& member,
    const harken::EngineImmediateEntryAttempt& attempt) noexcept;

} // namespace harken_api
