#pragma once

#include "../Engine.h"
#include "../HarkenApiInternal.h"
#include "../container/TraversalPlan.h"
#include "../playback/ChildHandoff.h"
#include "FrontierOwnership.h"

namespace harken_api {

bool CommitPreparedServiceOwner(harken::Engine* engine,
                                harken::EnginePlayableServiceRow* row) noexcept;

bool ValidateFrontierServiceOwner(void* opaque) noexcept;

bool CommitFrontierServiceOwner(void* opaque, std::uint64_t) noexcept;

bool CancelFrontierServiceOwner(void* opaque) noexcept;

void PublishPlayableServiceOwnership(harken::Engine& engine,
                                     harken::EnginePlayableServiceRow* row) noexcept;

bool ValidatePreparedQueueInstanceOwner(void* opaque) noexcept;

bool CommitPreparedQueueInstanceOwner(void* opaque,
                                      std::uint64_t ticket) noexcept;

bool CancelPreparedQueueInstanceOwner(void* opaque) noexcept;

bool CommitQueueInstanceOwner(harken::EngineQueueInstanceOwnerContext* context) noexcept;

bool CancelQueueInstanceOwner(harken::EngineQueueInstanceOwnerContext* context) noexcept;

bool ValidateFrontierQueueOwner(void* opaque) noexcept;

bool CommitFrontierQueueOwner(void* opaque, std::uint64_t) noexcept;

bool CancelFrontierQueueOwner(void* opaque) noexcept;

bool ValidatePreparedVariableControlOwner(void* opaque) noexcept;

bool CommitPreparedVariableControlOwner(void* opaque,
                                       std::uint64_t) noexcept;

bool CancelPreparedVariableControlOwner(void* opaque) noexcept;

bool ValidatePreparedCompositeOwner(void* opaque) noexcept;

bool CommitPreparedCompositeOwner(void* opaque,
                                  std::uint64_t) noexcept;

bool CancelPreparedCompositeOwner(void* opaque) noexcept;

bool ValidatePreparedTimelineVoiceOwner(void* opaque) noexcept;

bool CommitPreparedTimelineVoiceOwner(void* opaque,
                                      std::uint64_t sequence) noexcept;

bool CancelPreparedTimelineVoiceOwner(void* opaque) noexcept;

void ReleasePreparedTimelineVoiceProofs(harken::EngineActionPlayScratch& scratch) noexcept;

bool ValidatePreparedDecisionOwner(void* opaque) noexcept;

bool CommitPreparedDecisionOwner(void* opaque,
                                 std::uint64_t ticket) noexcept;

bool CancelPreparedDecisionOwner(void* opaque) noexcept;

bool SameCanonicalDecision(harken::DecisionToken a, harken::DecisionToken b) noexcept;

bool CommitRetargetQueueCurrent(harken::EngineRetargetQueueOwnerContext& queue, std::uint64_t ticket) noexcept;

bool CancelRetargetQueueCurrent(harken::EngineRetargetQueueOwnerContext& queue) noexcept;

bool CancelPreparedQueueCompletionBindings(harken::Engine& engine,
    harken::EngineActionPlayScratch& scratch) noexcept;

bool ValidatePreparedActionResourceOwner(void* opaque) noexcept;

bool CommitPreparedActionResourceOwner(
    void* opaque, std::uint64_t ticket) noexcept;

bool HasPendingNativeScheduleChildren(const harken::EnginePlayableServiceRow& row) noexcept;

bool ReleaseNativeEntryDependency(harken::EnginePlayableServiceRow& row,
    std::uint64_t completedAudioSequence) noexcept;

bool ReleaseUnusedNativeEntrySeed(harken::EnginePlayableServiceRow& row,
    std::uint64_t completedAudioSequence) noexcept;

bool MatchesNativeEntryDependency(harken::Engine& engine,
    const harken::EngineNativeEntryDependency& owned,
    const harken::EnginePlayableServiceRow& child) noexcept;

bool CloneNativeEntryDependency(harken::Engine& engine,
    const harken::EngineNativeEntryDependency& original,
    harken::EnginePlayableServiceRow& child) noexcept;

NativeEntryRetentionStatus RetainAppliedNativeEntryDependency(harken::Engine& engine,
    harken::EnginePlayableServiceRow& row) noexcept;

bool SealPrivateInitialForest(harken::Engine& engine,
    harken::EngineActionPlayScratch& root) noexcept;

bool SealNativeEntryPrivateOwner(harken::Engine& engine,
    harken::EngineActionPlayScratch& scratch) noexcept;

bool IsInitialNativeAdmissionDecision(harken::Engine& engine,
    harken::EngineActionPlayScratch& root, harken::DecisionToken decision) noexcept;

bool IsScheduleSourceNativeForest(harken::Engine& engine,
    const harken::EngineActionPlayScratch& root) noexcept;

bool MatchesInitialSourceAdmissionOwner(harken::Engine& engine,
    const harken::EngineActionPlayScratch& attempt, const InitialSourceAdmission& admission,
    const harken::EnginePlayableServiceRow& service) noexcept;

bool PrepareInitialSourceArmGroups(harken::Engine& engine,
    harken::EngineActionPlayScratch& root) noexcept;

bool PrepareInitialSourcePages(harken::Engine& engine,
    harken::EngineActionPlayScratch& root) noexcept;

bool PrepareInitialSourceGroups(harken::Engine& engine,
    harken::EngineActionPlayScratch& root) noexcept;

bool CanReleaseInitialSourceAdmissionOwners(harken::Engine& engine,
    const harken::EngineActionPlayScratch& scratch) noexcept;

bool ReleaseInitialSourceAdmissionOwners(harken::Engine& engine,
    harken::EngineActionPlayScratch& scratch) noexcept;

bool CancelPreparedActionResourceOwnerImpl(void* opaque, bool preserveCanonicalResources) noexcept;

bool CancelPreparedActionResourceOwner(void* opaque) noexcept;

#if defined(HARKEN_TEST_CORE_INJECTION)
bool ValidatePreparedActionFinalOwnerFault(void* opaque) noexcept;

bool CommitPreparedActionFinalOwnerFault(void* opaque,
                                         std::uint64_t) noexcept;

bool CancelPreparedActionFinalOwnerFault(void*) noexcept;
#endif

bool MatchesPendingScheduleEntryRecord(harken::Engine& engine,
    const harken::EnginePlayableServiceRow& parent,
    const harken::EngineScheduleAggregateChild& record, bool cancellingOriginal = false) noexcept;

bool MatchesPendingScheduleEntryParent(harken::Engine& engine,
    const harken::EngineActionPlayScratch& scratch,
    const harken::EnginePlayableServiceRow& parent) noexcept;

bool ValidatePreparedDirectExposureOwner(void* opaque) noexcept;

bool CommitPreparedDirectExposureOwner(void* opaque, std::uint64_t) noexcept;

bool CompletedPrivateVcArmRetirement(const harken::Engine& engine,
    const harken::EngineActionPlayScratch& scratch) noexcept;

bool CancelNativeEntryForestAdmissions(harken::Engine& engine,
    harken::EngineActionPlayScratch& scratch) noexcept;

bool CancelInitialQueueSignalAdmission(harken::Engine& engine,
    harken::EngineActionPlayScratch& scratch) noexcept;

bool CancelPreparedDirectExposureOwnerImpl(
    void* opaque, bool preserveCommittedCoordinator) noexcept;

bool CancelPreparedDirectExposureOwner(void* opaque) noexcept;

bool MatchesPrivateInitialVcPageBatchProof(harken::Engine& engine,
    const harken::EngineActionPlayScratch& scratch, harken::LogicCommitSequence sequence) noexcept;

bool ValidatePrivateInitialVcPageBatch(harken::Engine& engine,
    const harken::EngineActionPlayScratch& scratch) noexcept;

bool ValidatePrivateInitialVcPageTransfer(harken::Engine& engine,
    const harken::EngineActionPlayScratch& scratch) noexcept;

bool MatchesPrivateImmediateEntryReceiver(harken::Engine& engine,
    const harken::EnginePlayableServiceRow& row, bool requireAssociation = true) noexcept;

bool PrivateImmediateEntryStopPending(const harken::EnginePlayableServiceRow& row) noexcept;

bool MonitorSourceFinishedIndependently(harken::Engine& engine,
    harken::PlayableInstanceHandle instance) noexcept;

const harken::MonitorControlCause* MonitorCauseForInstance(harken::Engine& engine,
    harken::PlayableInstanceHandle instance, const harken::MonitorControlCause& cause) noexcept;

void WakePlayableServiceTree(harken::Engine& engine,
    const harken::EnginePlayableServiceRow& root) noexcept;

void RecordPlayableControlTree(harken::Engine& engine,
    harken::PlayableInstanceHandle root, const harken::MonitorControlCause& cause) noexcept;

void RecordServiceControlCause(harken::Engine& engine,
    harken::EnginePlayableServiceRow& row, const harken::MonitorControlCause& cause) noexcept;

bool CaptureServiceControlCause(harken::Engine& engine,
    const harken::EnginePlayableServiceRow& row, harken::MonitorControlCause* out) noexcept;

void RecordPreparedControlCause(harken::Engine& engine,
    harken::EngineActionPlayScratch& scratch, const harken::MonitorControlCause& cause) noexcept;

void MarkObservedPlayableVoiceTerminating(harken::Engine& engine, VnVoiceHandle render,
    const harken::MonitorControlCause& cause) noexcept;

bool ServicePrivateImmediateEntryVoiceStops(harken::Engine& engine,
    harken::EnginePlayableServiceRow& row) noexcept;

void MarkPrivateImmediateEntryPinsRetired(harken::Engine& engine,
    harken::ImmediateLaneHandle lane) noexcept;

bool ReceivePrivateImmediateEntryTerminals(harken::Engine& engine,
    const harken::EngineImmediateEntryAttempt& attempt, std::uint64_t completed) noexcept;

bool BuildPrivateInitialVcLaneEntryScope(harken::Engine& engine,
    const harken::EngineActionPlayScratch& scratch,
    harken::ImmediateLanePrivateVariableControlEntryScope* out) noexcept;

bool ValidatePrivateInitialVcLaneTransfer(harken::Engine& engine,
    const harken::EngineActionPlayScratch& scratch) noexcept;

bool ValidatePreparedVariableControlExposureOwner(void* opaque) noexcept;

bool CommitPreparedVariableControlExposureOwner(void* opaque, std::uint64_t) noexcept;

bool ReleaseInitialFrontierBindings(harken::Engine& engine,
    const harken::FrontierEntryReceiptRef& entry, std::uint64_t completedAudioSequence,
    const harken::EngineActionPlayScratch* prepared = nullptr,
    const harken::ScheduleUnpublishedRetirementToken* witnessed = nullptr) noexcept;

bool ValidatePrivateInitialVcLaneGroup(harken::Engine& engine,
    std::uint64_t root, const harken::ScheduleGroupSliceIdentity& identity,
    const harken::ScheduleGroupSliceInput& expected, bool cancelling = false) noexcept;

bool CancelPrivateInitialVcPageCohort(harken::Engine& engine,
    harken::EngineActionPlayScratch& scratch) noexcept;

bool WithdrawUnpublishedSourceLoansBeforeExposure(harken::Engine& engine,
    harken::EngineActionPlayScratch& scratch) noexcept;

bool CancelPreparedVariableControlExposureOwner(void* opaque) noexcept;

bool CancelInitialVariableControlArmGroups(harken::Engine& engine,
    harken::EngineActionPlayScratch& scratch) noexcept;

bool DecorateSelectionProducerRequest(harken::Engine& engine,
    harken::EngineActionPlayScratch& scratch, ContainerTraversalRequest& request) noexcept;

bool IssueInitialSelectionBatch(harken::Engine& engine,
    harken::EngineActionPlayScratch& scratch) noexcept;

bool RegisterInitialSelectionOwners(harken::Engine& engine,
    harken::EngineActionPlayScratch& scratch) noexcept;

bool RegisterCurrentFrontierVoiceOwners(harken::Engine& engine,
    harken::EngineActionPlayScratch& scratch) noexcept;

} // namespace harken_api
