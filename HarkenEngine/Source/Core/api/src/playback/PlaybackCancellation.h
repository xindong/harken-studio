#pragma once

#include "../Engine.h"
#include "../HarkenApiInternal.h"
#include "../action/ImmediatePlan.h"
#include "../container/TraversalPlan.h"
#include "../playback/ChildHandoff.h"
#include "PreparationContracts.h"
#include "VoiceInstallPlan.h"

namespace harken_api {

void RecordDecisionMemberTombstone(
    harken::Engine& engine, harken::TimelineArmToken token,
    const harken::TimelineArmObservation& member) noexcept;

bool CaptureRecordedMemberTombstone(harken::Engine& engine, harken::DecisionToken decision,
    harken::ArmGroupToken group, harken::TimelineArmToken token, std::uint64_t* sequence) noexcept;

bool DropTimelineArm(
    harken::Engine& engine, harken::TimelineArmToken token,
    std::uint64_t observedAudioSequence,
    const harken::EnginePlayableServiceRow* owner = nullptr) noexcept;

bool IsPlayableServiceDescendant(
    harken::Engine& engine, const harken::EnginePlayableServiceRow& candidate,
    const harken::EnginePlayableServiceRow& owner) noexcept;

bool MatchesPrivateVcProducerService(harken::Engine& engine,
    const harken::EnginePlayableServiceRow& candidate,
    const harken::EnginePlayableServiceRow& producer) noexcept;

bool CompleteDeferredPlayableCancellation(harken::Engine& engine,
    harken::EnginePlayableServiceRow& row, std::uint64_t observed) noexcept;

bool QueueChainOwnsRender(const harken::EnginePlayableServiceRow& row, VnVoiceHandle render,
    const harken::CompletionMutationBinding* binding = nullptr) noexcept;

void RequestPlayableArmCancellation(harken::Engine& engine, harken::TimelineArmToken arm) noexcept;

QueueCancellationLeaseStatus DropLiveScheduleGroupMemberArms(
    harken::Engine& engine, std::uint64_t observedAudioSequence,
    bool ownedOnly, harken::EnginePlayableServiceRow* owner,
    bool reclaimArms = true,
    harken::AudioSliceInvalidateReason reason = harken::AudioSliceInvalidateReason::Cancel,
    bool guardOnly = false) noexcept;

bool CanAbortQueueSourceArm(
    harken::Engine& engine,
    const harken::EnginePlayableServiceRow& row) noexcept;

QueueCancellationLeaseStatus GuardQueueCancellationSlices(
    harken::Engine& engine,
    const harken::EnginePlayableServiceRow& row,
    harken::AudioSliceInvalidateReason reason,
    bool apply) noexcept;

bool AbortQueueSourceArm(
    harken::Engine& engine,
    const harken::EnginePlayableServiceRow& row) noexcept;

bool IsTimelyTimelineArmAck(harken::ArmState state,
                            std::uint64_t completionSequence,
                            std::uint64_t observedAudioSequence,
                            std::uint64_t startQuantum) noexcept;

bool IsActionTimelineArmPublicationFresh(
    harken::ActionFiringHandle actionFiring, std::uint64_t startFrame,
    std::uint64_t blockFrames,
    std::uint64_t observedAudioSequence) noexcept;

harken::PlayableInstanceHandle AuthoredStopPublicRoot(
    harken::Engine& engine, harken::PlayableInstanceHandle instance) noexcept;

std::uint32_t FindAuthoredStopOperation(
    harken::Engine& engine, harken::PlayableInstanceHandle root) noexcept;

void ResetAuthoredStopResource(harken::EngineAuthoredStopResource& resource) noexcept;

harken::TimelineArmTable::PendingAuthoredControlInput OriginalPlainControlInput(
    harken::Engine& engine, const harken::EngineAuthoredStopResource& resource) noexcept;

bool CaptureOriginalPlainStopSource(harken::Engine& engine,
    harken::EngineAuthoredStopResource& resource,
    const harken::EngineActionPlayScratch& prepared) noexcept;

bool CaptureNativeQueueResetStopSource(harken::Engine& engine,
    harken::EngineAuthoredStopResource& resource,
    const harken::EngineActionQueueReplacementScratch& prepared) noexcept;

bool ValidateQueueFutureAttemptOwner(void* opaque) noexcept;

bool PublishCommittedQueueFutureRootLinks(harken::Engine& engine,
    harken::EngineActionPlayScratch& parent) noexcept;

bool CommitQueueFutureAttemptOwner(
    void* opaque, std::uint64_t ticket) noexcept;

bool CancelQueueFutureAttemptOwner(void* opaque) noexcept;

bool SameVariableControlRollbackService(
    const harken::EnginePlayableServiceReference& left,
    const harken::EnginePlayableServiceReference& right) noexcept;

bool BeginVariableControlPrivateRollback(harken::Engine& engine,
    harken::EngineActionPlayScratch& scratch) noexcept;

bool DetachVariableControlPrivateRollbackEdges(harken::Engine& engine,
    harken::EngineActionPlayScratch& scratch) noexcept;

void ForgetReleasedVariableControlRollbackChild(
    harken::EngineActionPlayScratch& scratch,
    const harken::EnginePlayableServiceReference& child) noexcept;

bool ReleaseVariableControlRollbackNestedServices(harken::Engine& engine,
    harken::EngineActionPlayScratch& scratch) noexcept;

bool ReconcileRetiredVariableControlRollbackNestedServices(
    harken::Engine& engine, harken::EngineActionPlayScratch& scratch) noexcept;

bool FinishDeferredContainerRollbackOwner(
    harken::Engine& engine, harken::EngineActionPlayScratch& scratch) noexcept;

bool FinishVariableControlPrivateRollback(harken::Engine& engine,
    harken::EngineActionPlayScratch& scratch, const ImmediateActionPlan* plan) noexcept;

bool RetirePrivateUnboundInitialVariableControlArms(
    harken::Engine& engine, harken::EngineActionPlayScratch& scratch) noexcept;

bool PreparePrivateInitialVariableControlArmRetirement(
    harken::Engine& engine, harken::EngineActionPlayScratch& scratch) noexcept;

bool FinishPrivateInitialVariableControlArmRetirement(
    harken::Engine& engine, harken::EngineActionPlayScratch& scratch) noexcept;

bool CancelLedgerOwnedVariableControlInitial(harken::Engine& engine,
    harken::EngineActionPlayScratch& scratch, const ImmediateActionPlan* plan,
    ImmediateActionReleaseWait* wait) noexcept;

bool CaptureRetiredPendingVariableAbortVoices(harken::Engine& engine,
    harken::EngineImmediateEntryAttempt& attempt, harken::EngineActionPlayScratch& producer,
    const harken::Engine::OriginalPendingVariableGroupHolder* preflight = nullptr) noexcept;

std::optional<harken::EngineQueueLaneRecordView> BorrowQueueLaneRecord(
    harken::Engine& engine, bool continuation, std::uint32_t index) noexcept;

bool ProveUnboundInitialVariableQueueRecord(
    harken::Engine& engine, const harken::EngineImmediateEntryAttempt& attempt,
    const harken::EngineActionPlayScratch& producer,
    const harken::EngineQueueLaneRecordView& record, bool continuation) noexcept;

bool ProveUnboundInitialVariableControlAbort(
    harken::Engine& engine, const harken::EngineImmediateEntryAttempt& attempt,
    harken::EngineActionPlayScratch& producer,
    const harken::Engine::OriginalPendingVariableGroupHolder* retiredPreflight = nullptr) noexcept;

void MarkAbortingVariableControlMembers(harken::Engine& engine,
    harken::EngineImmediateEntryAttempt& attempt,
    bool preserveCancellation = false) noexcept;

bool ReleaseQueueFutureFrontierBindings(harken::Engine& engine,
    harken::EngineQueueFutureRecord& record,
    std::uint64_t observedAudioSequence) noexcept;

bool CaptureRegisteredPrivateVcAbortVoices(harken::Engine& engine,
    harken::EngineImmediateEntryAttempt& attempt) noexcept;

bool ServiceAbortingRegisteredPrivateVcRoot(harken::Engine& engine,
    harken::EngineImmediateEntryAttempt& attempt, std::uint64_t completed) noexcept;

bool ServiceAbortingVariableControlProducer(harken::Engine& engine,
    harken::EngineImmediateEntryAttempt& attempt,
    std::uint64_t observedAudioSequence) noexcept;

bool HasPublishedLaneValidationRefusal(
    harken::Engine& engine, const harken::EngineImmediateEntryAttempt& attempt,
    std::uint64_t observedAudioSequence) noexcept;

} // namespace harken_api
