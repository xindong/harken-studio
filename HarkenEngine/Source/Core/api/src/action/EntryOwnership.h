#pragma once

#include "../Engine.h"
#include "../HarkenApiInternal.h"
#include "../playback/ChildHandoff.h"

namespace harken_api {

bool CanResetImmediateActionPlayScratchUnchangedResources(
    const harken::EngineActionPlayScratch* scratch) noexcept;

bool PrepareImmediateActionPlayScratchReset(harken::Engine& engine,
    harken::EngineActionPlayScratch* scratch, harken::Engine::NativeBackingReturnPlan* plan) noexcept;

void CommitImmediateActionPlayScratchReset(harken::Engine& engine,
    harken::EngineActionPlayScratch* scratch, const harken::Engine::NativeBackingReturnPlan& plan) noexcept;

bool ResetImmediateActionPlayScratch(harken::Engine& engine,
    harken::EngineActionPlayScratch* scratch) noexcept;

harken::EngineActionPlayScratch* AcquireFrontierAttempt(
    harken::Engine& engine, harken::EngineFrontierAttemptToken* token = nullptr,
    bool preferHighSlots = false, bool needsContainerState = true) noexcept;

harken::EngineActionPlayScratch* AcquireDeferredMusicAttempt(
    harken::Engine& engine, harken::EngineFrontierAttemptToken& token,
    bool leaf, VnResult& failure) noexcept;

bool MatchesPrivateImmediateVcProducerChain(harken::Engine& engine,
    const harken::EngineImmediateEntryAttempt& attempt, bool issued) noexcept;

void ClearPrivateImmediateVcProducerChain(harken::EngineImmediateEntryAttempt& attempt) noexcept;

bool BeginCancellingFrontierAttempt(harken::Engine& engine,
    harken::EngineActionPlayScratch& scratch) noexcept;

bool IsEmptySameProgramQueueFuture(const harken::EngineActionPlayScratch& scratch) noexcept;

bool CanTransferFrontierQueueResponsibilitiesAfterLinks(harken::Engine& engine,
    const harken::EngineActionPlayScratch& scratch, bool privateLinks) noexcept;

bool CanTransferFrontierQueueResponsibilities(harken::Engine& engine,
    const harken::EngineActionPlayScratch& scratch) noexcept;

bool TransferFrontierQueueFutureResponsibilities(harken::Engine& engine,
    harken::EngineActionPlayScratch& scratch) noexcept;

void TransferFrontierQueueCurrentResponsibilities(harken::Engine& engine,
    harken::EngineActionPlayScratch& scratch) noexcept;

bool TransferFrontierAttempt(harken::Engine& engine,
    harken::EngineActionPlayScratch& scratch) noexcept;

bool ResolveScheduleChildAttemptOwner(harken::EngineScheduleChildAttemptOwnerContext& context,
    harken::EngineActionPlayScratch** outParent, harken::EngineActionPlayScratch** outChild,
    harken::EnginePlayableServiceRow** outParentService,
    harken::EnginePlayableServiceRow** outEntry) noexcept;

bool ValidateScheduleChildAttemptOwner(void* opaque) noexcept;

bool CancelScheduleChildAttemptOwner(void* opaque) noexcept;

bool CommitScheduleChildAttemptOwner(void* opaque, std::uint64_t sequence) noexcept;

bool PublishCommittedScheduleChildLinks(harken::Engine& engine,
    harken::EngineActionPlayScratch& parent) noexcept;

bool CanTransferScheduleChildResponsibilitiesAfterLinks(harken::Engine& engine,
    harken::EngineActionPlayScratch& parent, bool privateLinks, std::size_t depth) noexcept;

bool CanTransferScheduleChildResponsibilities(harken::Engine& engine,
    harken::EngineActionPlayScratch& parent, std::size_t depth = 0) noexcept;

bool ReleaseCancelledFrontierServices(harken::Engine& engine,
    harken::EngineActionPlayScratch& scratch) noexcept;

void ReconcileVariableFutureInvalidation(harken::Engine& engine,
    harken::EnginePlayableServiceRow& row) noexcept;

harken::EngineImmediateEntryAttempt* FindImmediateEntryAttempt(
    harken::Engine& engine, harken::ActionFiringHandle root) noexcept;

bool IsInitialRootQueueTimingOnlyCurrent(
    const harken::EnginePlayableServiceRow& row) noexcept;

bool CaptureInitialRootQueueCurrentMutation(harken::Engine& engine,
    const harken::EnginePlayableServiceRow& row, harken::CompletionMutationBinding* out,
    harken::PlayableInstanceHandle* outLeaf = nullptr) noexcept;

bool ValidateInitialRootQueueCurrent(
    harken::Engine& engine, const harken::EnginePlayableServiceRow& row) noexcept;

bool HasSingleInitialQueueCurrent(
    const harken::EnginePlayableServiceRow& row) noexcept;

bool IsInitialQueueTimingOnlyCurrent(
    const harken::EnginePlayableServiceRow& row) noexcept;

bool ResolveImmediateInitialMemberSlots(
    harken::Engine& engine, const harken::EnginePlayableServiceRow& row,
    std::uint32_t leaf, std::size_t* logicalSlot,
    std::size_t* physicalSlot) noexcept;

void PublishMonitorPendingInitialSelections(harken::Engine& engine,
    harken::EngineActionPlayScratch& producer) noexcept;

void PublishMonitorPendingCensusSelections(harken::Engine& engine,
    const harken::EngineImmediateEntryAttempt& attempt) noexcept;

harken::EngineImmediateEntryAttempt* AcquireImmediateEntryAttempt(
    harken::Engine& engine, harken::ActionFiringHandle root,
    harken::EngineImmediateEntryStorageDemand storageDemand = {}) noexcept;

harken::EngineQueueContinuationRecord* AcquireQueueContinuationRecord(
    harken::Engine& engine, harken::EngineImmediateEntryAttempt& attempt,
    const harken::EnginePlayableServiceRow& holder) noexcept;

harken::EngineQueueFutureRecord* AcquireQueueFutureRecord(
    harken::Engine& engine, harken::EngineImmediateEntryAttempt& attempt,
    const harken::EnginePlayableServiceRow& holder) noexcept;

bool ReleaseQueueContinuationReaderPins(
    harken::Engine& engine, harken::EngineImmediateEntryAttempt& attempt,
    std::uint64_t completedAudioSequence) noexcept;

bool ReleaseQueueFutureReaderPins(
    harken::Engine& engine, harken::EngineImmediateEntryAttempt& attempt,
    std::uint64_t completedAudioSequence) noexcept;

bool MarkQueueContinuationGroupsCancelled(
    harken::Engine& engine,
    harken::EngineImmediateEntryAttempt& attempt) noexcept;

bool MarkQueueFutureGroupsCancelled(
    harken::Engine& engine, harken::EngineImmediateEntryAttempt& attempt) noexcept;

bool ReleaseQueueContinuationHeadRecord(
    harken::Engine& engine, harken::EngineImmediateEntryAttempt& attempt) noexcept;

bool ReleaseQueueContinuationRecords(
    harken::Engine& engine, harken::EngineImmediateEntryAttempt& attempt) noexcept;

bool ReleaseQueueFutureHeadRecord(
    harken::Engine& engine, harken::EngineImmediateEntryAttempt& attempt) noexcept;

bool ReleaseQueueFutureRecords(
    harken::Engine& engine, harken::EngineImmediateEntryAttempt& attempt) noexcept;

bool ReleaseInitialQueueCoordinator(
    harken::Engine& engine,
    harken::EngineImmediateEntryAttempt& attempt) noexcept;

bool PrivateStoppedRootQueueCoordinatorReady(
    harken::Engine& engine, const harken::EngineImmediateEntryAttempt& attempt) noexcept;

bool FailedRootQueueCoordinatorOwned(
    harken::Engine& engine, const harken::EngineImmediateEntryAttempt& attempt,
    std::uint64_t observedAudioSequence) noexcept;

bool ReleaseInitialQueueFrontierBindings(
    harken::Engine& engine,
    harken::EngineImmediateEntryAttempt& attempt,
    std::uint64_t observedAudioSequence) noexcept;

bool ReleasePreHandoffCommittedInitialQueue(
    harken::Engine& engine, harken::EngineImmediateEntryAttempt& attempt,
    std::uint64_t observedAudioSequence) noexcept;

bool InitialQueueNativeManifestOwnerMatches(const harken::Engine& engine,
    const harken::EngineImmediateEntryAttempt& attempt,
    const harken::FrontierGroupBinding& binding,
    const harken::FrontierActivationDescriptor& descriptor) noexcept;

bool ServicePrivateInitialQueuePinGroupCleanup(
    harken::Engine& engine, harken::EngineImmediateEntryAttempt& attempt) noexcept;

bool HasPlainInitialQueueCurrentLane(
    const harken::EngineImmediateEntryAttempt& attempt,
    const harken::EnginePlayableServiceRow& root) noexcept;

bool ProvePlainInitialQueueCurrentStart(
    harken::Engine& engine, const harken::EngineImmediateEntryAttempt& attempt,
    const harken::EnginePlayableServiceRow& root,
    const harken::EnginePlayableServiceRow& current,
    std::uint64_t observedAudioSequence, bool* started) noexcept;

bool HasFixedImmediateSoundCohort(harken::Engine& engine,
    harken::ActionFiringHandle root) noexcept;

bool ResolvePendingImmediateLeafFrame(const harken::EnginePlayableServiceRow& row,
    const harken::ProgramView& program, std::uint64_t anchor,
    std::uint64_t* outBase, std::uint64_t* outDue,
    bool* outArithmeticOverflow = nullptr) noexcept;

} // namespace harken_api
