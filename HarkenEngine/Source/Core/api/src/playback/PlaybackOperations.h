#pragma once

#include "../Engine.h"
#include "../HarkenApiInternal.h"
#include "../PlayableRuntime.h"
#include "../playback/ChildHandoff.h"
#include "PlaybackTypes.h"

namespace harken_api {

harken::NaturalClipStartStatus LimitInheritedNaturalClipDuration(
    harken::Engine& engine, const harken::EnginePlayableServiceRow* service,
    harken::PlayableInstanceHandle instance, std::uint64_t onset,
    std::uint64_t* duration,
    const harken::EngineActionPlayScratch* privateScheduleOwner = nullptr) noexcept;

bool ValidatePreparedOccurrenceOwner(void* opaque) noexcept;

bool CommitPreparedOccurrenceOwner(void* opaque,
                                   std::uint64_t) noexcept;

harken::MonitorContentIdentity MonitorVariableControlContentFor(
    const harken::Engine& engine, const harken::EnginePlayableServiceRow& row,
    const harken::PlayableRefV1& content) noexcept;

QueueRootPlanStatus ResolveQueueEmitterIdentity(
    harken::ContainerModeV1 mode, harken::MemoryScopeV1 memoryScope,
    bool resumePosition, std::uint64_t emitter,
    QueueEmitterIdentity* out) noexcept;

bool PrepareSharedQueueFrontierPlan(
    harken::Engine& engine, const harken::ContainerProgramViewV3& program,
    const harken::RandomQueueSeedContext& seed, bool randomQueue,
    const harken::EffectiveQueueState& initial,
    QueueFrontierPlan* out, bool initializeSequenceChild = false) noexcept;

QueueRootPlanStatus ApplyQueueInitializationReset(const QueueRootPlanRequest& request,
    QueueRootPlan* out) noexcept;

bool CancelPreparedOccurrenceOwner(void* opaque) noexcept;

bool ValidatePreparedServiceOwner(harken::Engine* engine,
                                  const harken::EnginePlayableServiceRow* row) noexcept;

bool CommitPreparedServiceOwner(harken::Engine* engine,
                                harken::EnginePlayableServiceRow* row) noexcept;

void PublishPlayableServiceOwnership(harken::Engine& engine,
                                     harken::EnginePlayableServiceRow* row) noexcept;

bool CommitQueueInstanceOwner(harken::EngineQueueInstanceOwnerContext* context) noexcept;

bool CancelQueueInstanceOwner(harken::EngineQueueInstanceOwnerContext* context) noexcept;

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

bool ReleaseUnusedNativeEntrySeed(harken::EnginePlayableServiceRow& row,
    std::uint64_t completedAudioSequence) noexcept;

bool MatchesNativeEntryDependency(harken::Engine& engine,
    const harken::EngineNativeEntryDependency& owned,
    const harken::EnginePlayableServiceRow& child) noexcept;

bool SealNativeEntryPrivateOwner(harken::Engine& engine,
    harken::EngineActionPlayScratch& scratch) noexcept;

bool IsInitialNativeAdmissionDecision(harken::Engine& engine,
    harken::EngineActionPlayScratch& root, harken::DecisionToken decision) noexcept;

bool PrepareInitialSourcePages(harken::Engine& engine,
    harken::EngineActionPlayScratch& root) noexcept;

bool PrepareInitialSourceGroups(harken::Engine& engine,
    harken::EngineActionPlayScratch& root) noexcept;

bool ReleaseInitialSourceAdmissionOwners(harken::Engine& engine,
    harken::EngineActionPlayScratch& scratch) noexcept;

bool CancelPreparedActionResourceOwnerImpl(void* opaque, bool preserveCanonicalResources) noexcept;

bool CancelPreparedActionResourceOwner(void* opaque) noexcept;

bool ValidatePreparedActionFinalOwnerFault(void* opaque) noexcept;

bool CommitPreparedActionFinalOwnerFault(void* opaque,
                                         std::uint64_t) noexcept;

bool CancelPreparedActionFinalOwnerFault(void*) noexcept;

bool MatchesPendingScheduleEntryParent(harken::Engine& engine,
    const harken::EngineActionPlayScratch& scratch,
    const harken::EnginePlayableServiceRow& parent) noexcept;

bool ValidatePreparedDirectExposureOwner(void* opaque) noexcept;

bool CommitPreparedDirectExposureOwner(void* opaque, std::uint64_t) noexcept;

bool CancelNativeEntryForestAdmissions(harken::Engine& engine,
    harken::EngineActionPlayScratch& scratch) noexcept;

bool CancelPreparedDirectExposureOwner(void* opaque) noexcept;

bool MatchesPrivateInitialVcPageBatchProof(harken::Engine& engine,
    const harken::EngineActionPlayScratch& scratch, harken::LogicCommitSequence sequence) noexcept;

bool ValidatePrivateInitialVcPageBatch(harken::Engine& engine,
    const harken::EngineActionPlayScratch& scratch) noexcept;

void WakePlayableServiceTree(harken::Engine& engine,
    const harken::EnginePlayableServiceRow& root) noexcept;

void RecordPlayableControlTree(harken::Engine& engine,
    harken::PlayableInstanceHandle root, const harken::MonitorControlCause& cause) noexcept;

bool ServicePrivateImmediateEntryVoiceStops(harken::Engine& engine,
    harken::EnginePlayableServiceRow& row) noexcept;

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

bool PrepareQueueInitializationReset(const QueueActionInitialization& view,
    const harken::QueueInstanceCreateRequest& create, harken::PreparedQueueInstanceV1& prepared) noexcept;

harken::EngineActionPlayScratch* FindImmediateActionPlay(
    const ImmediateActionPlan& plan, std::uint32_t index) noexcept;

bool CommitInitialPlayableAttempt(
    harken::Engine& engine, harken::EngineActionPlayScratch& scratch,
    harken::LogicCommitSequence sequence,
    harken::PlayableInstanceHandle cohortRoot, bool refuseLate,
    bool* vcPageBatchCommitAttempted = nullptr, bool publishLinks = true) noexcept;

double WireRatioFromCents(double cents);

bool ReserveVoiceCommandTransport(harken::Engine& engine, std::uint32_t count,
    harken::CommandQueue::BatchReservation* reservation,
    const harken::EnginePreparedTimelineVoiceStart* single = nullptr) noexcept;

void PublishMonitorSelection(harken::Engine& engine,
    harken::EngineMonitorSelection& selection, harken::TimelineArmToken arm,
    VnVoiceHandle render, const harken::MonitorControlCause& cause) noexcept;

void PublishMonitorMemberSelection(harken::Engine& engine, std::size_t physicalSlot,
    const harken::MonitorControlCause& cause) noexcept;

harken::MonitorControlCause MonitorInitialSelectionCause(
    const harken::EnginePlayableServiceRow& row, bool initial) noexcept;

void PublishMonitorInitialSelections(harken::Engine& engine,
    harken::EngineActionPlayScratch& scratch, bool initial = true) noexcept;

void SetQueueProgramMemberFacts(harken::EnginePlayableMemberRecord& member,
    const harken::PlayableRefV1& leaf,
    const TimelineVoiceInstallResult& installed, std::uint64_t startFrame,
    harken::OccurrenceToken occurrence) noexcept;

void CaptureQueueProgramMember(harken::Engine& engine, harken::EnginePlayableMemberRecord& member,
    harken::CapturedTimelineVoiceInstall voice, const harken::PlayableRefV1& leaf,
    const TimelineVoiceInstallResult& installed, std::uint64_t startFrame,
    harken::OccurrenceToken occurrence) noexcept;

harken::EnginePlayableMemberRecord* RetainQueueProgramMemberAt(
    harken::Engine& engine, harken::EngineQueueProgramBank& bank,
    std::uint32_t index, harken::EnginePlayableServiceRow& row,
    std::size_t physicalSlot) noexcept;

bool ResolveLeafCompletionFacts(const harken::Engine& engine,
    const harken::CapturedTimelineVoiceInstall& voice, VnObjectId leaf,
    const harken::PackPartitionLease* lease,
    harken::KnownCompletionFactsV1& facts) noexcept;

bool ResolveQueueCompletionFacts(const harken::Engine& engine,
    const harken::EnginePlayableMemberRecord& member, const harken::PackPartitionLease* lease,
    harken::KnownCompletionFactsV1& facts) noexcept;

std::uint32_t CountVariableControlContinuousChildren(const harken::ContainerProgramViewV3& program) noexcept;

bool CaptureVariableControlChildWeight(
    const harken::EnginePlayableServiceRow& row, std::uint32_t ordinal,
    harken::WeightSegmentV1* weight) noexcept;

const harken::EngineScheduleAggregateChild* FindVariableScheduleBranch(
    const harken::EnginePlayableServiceRow& parent, const harken::EnginePlayableServiceRow& branch,
    const harken::EngineActionPlayScratch* privateOwner = nullptr) noexcept;

bool PrepareVariableAncestorWeights(harken::Engine& engine,
    const harken::EnginePlayableServiceRow& service, VnVoiceHandle render,
    const harken::EngineActionPlayScratch* privateOwner = nullptr) noexcept;

void RecordDecisionMemberTombstone(
    harken::Engine& engine, harken::TimelineArmToken token,
    const harken::TimelineArmObservation& member) noexcept;

bool CaptureRecordedMemberTombstone(harken::Engine& engine, harken::DecisionToken decision,
    harken::ArmGroupToken group, harken::TimelineArmToken token, std::uint64_t* sequence) noexcept;

bool DropTimelineArm(
    harken::Engine& engine, harken::TimelineArmToken token,
    std::uint64_t observedAudioSequence) noexcept;

bool IsPlayableServiceDescendant(
    harken::Engine& engine, const harken::EnginePlayableServiceRow& candidate,
    const harken::EnginePlayableServiceRow& owner) noexcept;

bool CompleteDeferredPlayableCancellation(harken::Engine& engine,
    harken::EnginePlayableServiceRow& row, std::uint64_t observed) noexcept;

void RequestPlayableArmCancellation(harken::Engine& engine, harken::TimelineArmToken arm) noexcept;

QueueCancellationLeaseStatus DropLiveScheduleGroupMemberArms(
    harken::Engine& engine, std::uint64_t observedAudioSequence,
    bool ownedOnly, harken::EnginePlayableServiceRow* owner,
    bool reclaimArms = true,
    harken::AudioSliceInvalidateReason reason = harken::AudioSliceInvalidateReason::Cancel,
    bool guardOnly = false) noexcept;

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

std::uint32_t FindAuthoredStopOperation(
    harken::Engine& engine, harken::PlayableInstanceHandle root) noexcept;

QueueUnplacedCreditStatus ReserveQueueUnplacedCredit(
    harken::Engine& engine, harken::EnginePlayableServiceRow& row,
    const harken::EngineQueueProgramBank* bank,
    std::uint32_t transactionCount,
    const std::uint64_t* groupFrames,
    std::uint32_t groupCount) noexcept;

bool PrepareQueueSourcePrograms(harken::EnginePlayableServiceRow& row,
    harken::EngineQueueProgramBank& bank, std::uint32_t firstProgram,
    std::uint32_t firstEvent, std::uint32_t programCount,
    std::uint32_t eventCount) noexcept;

bool FreezeQueueAggregate(harken::EngineQueueProgramBank& bank, harken::ProgramView& mirror,
                          std::uint32_t first, std::uint32_t count) noexcept;

bool BindQueueSuccessorPrograms(harken::EngineQueueFutureFilingLayout& future,
    harken::EngineQueueProgramBank& bank, std::uint32_t first, std::uint32_t count) noexcept;

harken::ProgramView* ResolveQueueSuccessorProgram(
    const harken::EngineQueueFutureFilingLayout& future, std::size_t index) noexcept;

harken::ProgramView* ResolveQueueCurrentProgram(
    const harken::EnginePlayableServiceRow& row, std::size_t index) noexcept;

bool CanonicalQueueBankHasReaders(const harken::Engine& engine,
    const harken::EngineQueueProgramBank& bank) noexcept;

bool ClearQueueCompletionOwner(
    harken::Engine& engine, VnVoiceHandle render,
    const harken::KnownCompletionPredicateV1& completion) noexcept;

bool TryReleaseOccurrenceAfterFence(
    harken::Engine& engine, harken::OccurrenceToken& token,
    std::uint64_t observedAudioSequence) noexcept;

void CancelPlayableSelections(
    harken::Engine& engine,
    harken::EnginePlayableServiceRow& row) noexcept;

bool CommitPlayableSelections(
    harken::Engine& engine,
    harken::EnginePlayableServiceRow& row,
    const harken::TimelineArmObservation* startedSound = nullptr) noexcept;

harken::EnginePlayableServiceRow* PrepareNestedPlayableService(
    harken::Engine& engine, harken::EnginePlayableServiceRow& parent,
    harken::PlayableInstanceHandle owner, std::uint64_t epoch,
    const harken::ContainerProgramViewV3& program) noexcept;

bool PrepareQueueInstanceOwner(harken::Engine& engine, harken::EngineQueueInstanceOwnerContext& context,
    harken::EnginePlayableServiceRow& service, const harken::ContainerProgramViewV3& program,
    const harken::EffectiveQueueState& initial, const harken::EffectiveQueueState& resetInitial,
    const harken::RandomQueueSeedContext& seed, bool hasSuccessor,
    harken::EngineActionPlayScratch* checkpointOwner = nullptr,
    QueueActionInitialization action = {}) noexcept;

void TransferFrontierLeafResource(harken::Engine& engine,
                                  harken::EnginePlayableServiceRow& parent,
                                  harken::EnginePlayableServiceRow& child) noexcept;

void ReplacePlayableMemberReferences(harken::Engine& engine,
    const harken::EnginePlayableMemberReference& old,
    const harken::EnginePlayableMemberReference& next,
    const harken::EnginePlayableServiceRow* aliasOwner = nullptr) noexcept;

harken::ProgramView* ResolveInitialMemberProgram(
    harken::Engine& engine, std::size_t logicalMemberSlot) noexcept;

bool TimelineArmHasStorageReaders(harken::Engine& engine,
    harken::TimelineArmToken arm) noexcept;

bool PlayableMemberStorageHasReaders(
    harken::Engine& engine, const harken::EnginePlayableServiceRow& row) noexcept;

bool CaptureOrdinaryUnpublishedStartProof(
    harken::Engine& engine, harken::EnginePlayableServiceRow& row) noexcept;

bool ServiceOrdinaryUnpublishedStartExit(
    harken::Engine& engine, harken::EnginePlayableServiceRow& row) noexcept;

const harken::TimelineEventPayload* FindInheritedScheduleTargetFade(
    harken::Engine& engine, const harken::EnginePlayableServiceRow& row,
    const harken::EngineActionPlayScratch* privateOwner = nullptr) noexcept;

harken::ProgramView* FreezeQueueProgramWithTargetFade(harken::Engine& engine,
    harken::EngineQueueProgramBank& bank, harken::ProgramView& schedule,
    const harken::TimelineEventPayload* targetFade) noexcept;

bool FreezeInitialOrdinaryProgram(harken::Engine& engine, harken::EnginePlayableServiceRow& row,
    harken::EnginePlayableServiceRow& resource, const TimelineVoiceInstallResult& installed,
    harken::PlayableInstanceHandle leaf, std::uint64_t epoch,
    const harken::TimelineEventPayload* targetFade = nullptr) noexcept;

bool BindSinglePlayableProgram(harken::Engine& engine, harken::EnginePlayableServiceRow& row,
    harken::EngineQueueProgramBank& bank, std::uint32_t index) noexcept;

const harken::ProgramView& FrozenInitialQueueProgram(
    const harken::EnginePlayableServiceRow& row, std::uint32_t index,
    const harken::ProgramView& mirror) noexcept;

void PublishInitialQueuePrograms(harken::EnginePlayableServiceRow& row) noexcept;

bool ReleaseServiceFutureBindings(harken::Engine& engine, harken::DecisionToken decision,
    std::uint64_t observed, harken::TransitionInstanceToken transition) noexcept;

bool ServiceDecisionRetirement(
    harken::Engine& engine, harken::EngineDecisionRetirement& record,
    std::uint64_t observed) noexcept;

bool TransferDecisionRetirement(
    harken::Engine& engine, harken::DecisionToken decision, bool cancelled,
    harken::ArmGroupToken group = {}, harken::TransitionInstanceToken transition = {},
    harken::EngineQueueProgramBank* programBank = nullptr,
    const harken::DecisionReserveRequest* canonicalRequest = nullptr,
    harken::VoiceReleaseObserver currentRelease = {}) noexcept;

bool ValidateFrontierQueueInitialDecision(void* opaque) noexcept;

bool CommitFrontierQueueInitialDecision(void* opaque, std::uint64_t ticket) noexcept;

harken::EngineScheduleAggregateChild* FindDirectScheduleAggregateChild(
    harken::EnginePlayableServiceRow&, harken::PlayableInstanceHandle, std::uint64_t,
    std::uint32_t = 0) noexcept;

void ReleaseVariableControlOccupancy(
    harken::Engine& engine, harken::EnginePlayableServiceRow& row,
    std::uint64_t observedAudioSequence) noexcept;

bool RetireNestedVariableControlDecision(
    harken::Engine& engine, harken::DecisionToken decision) noexcept;

bool CaptureScheduleSourceFailureOwner(harken::Engine& engine,
    const harken::EnginePlayableServiceRow& source,
    harken::EngineScheduleAggregateChild& child) noexcept;

bool RetireNestedVariableControlService(
    harken::Engine& engine, harken::EnginePlayableServiceReference& reference,
    bool allowPreparedBorrowedFrontierCancellation = false,
    const harken::EngineActionPlayScratch* privateVariableControlOwner = nullptr) noexcept;

bool ClearQueueSuccessorInstallationAfterNativeEnd(
    harken::Engine& engine, const harken::EnginePlayableServiceRow& row,
    std::uint64_t observedAudioSequence) noexcept;

void DetachQueueFollowingChain(harken::EnginePlayableServiceRow& row) noexcept;

bool ServiceRetiringQueueChain(harken::Engine& engine, harken::EnginePlayableServiceRow& row,
    std::uint64_t observed) noexcept;

bool QueueArrivalGroupParentMatches(
    const harken::EnginePlayableServiceRow& row,
    harken::DecisionToken parent) noexcept;

bool ReleaseQueueStopOccupancy(
    harken::Engine& engine,
    harken::EnginePlayableServiceRow& row,
    std::uint64_t observedAudioSequence) noexcept;

harken::PlayableInstanceHandle OrdinaryOutgoingSubtree(
    const harken::Engine& engine, const harken::EnginePlayableServiceRow& row,
    harken::PlayableInstanceHandle parent) noexcept;

void ServiceOrdinaryRetiringSources(harken::Engine& engine) noexcept;

bool CancelPreparedLoopMember(harken::Engine& engine, const harken::EnginePlayableServiceRow& row,
    harken::EnginePreparedLoopSound& next, bool onlyUnclaimed = false) noexcept;

void CancelUnheardPreparedLoopSound(harken::Engine& engine, harken::EnginePlayableServiceRow& row) noexcept;

bool RetirePreparedLoopMember(harken::Engine& engine, harken::EnginePlayableServiceRow& row,
    harken::EnginePreparedLoopSound& next, const harken::EnginePlayableMemberRecord& member,
    harken::PlayableTerminalKind terminalKind) noexcept;

bool RetirePlayableInstanceTree(harken::Engine& engine,
                                harken::PlayableInstanceHandle handle,
                                harken::PlayableTerminalKind terminalKind) noexcept;

harken::EnginePlayableServiceRow* FindScheduleAggregateService(
    harken::Engine& engine, harken::PlayableInstanceHandle instance) noexcept;

harken::EngineScheduleAggregateChild* FindDirectScheduleAggregateChild(
    harken::EnginePlayableServiceRow& aggregate,
    harken::PlayableInstanceHandle instance, std::uint64_t epoch,
    std::uint32_t stableLeafOrdinal) noexcept;

bool RecordScheduleAggregateOutcome(
    harken::EngineScheduleAggregateChild& child,
    const harken::PlayableTerminalOutcome& outcome,
    harken::PlayableControlReason reason) noexcept;

bool MatchesPrivateScheduleSuccessorCancellation(
    harken::Engine& engine, const harken::EnginePlayableServiceRow& row,
    const harken::EnginePlayableServiceRow& parent,
    const harken::EngineActionPlayScratch* scratch) noexcept;

bool RetirePlayableRoot(harken::Engine& engine,
                         harken::EnginePlayableServiceRow& row,
                         const harken::EngineActionPlayScratch* privateVariableControlOwner = nullptr) noexcept;

bool MusicSourceExitRetryPending(harken::Engine& engine, const harken::EnginePlayableServiceRow& row,
    std::uint64_t observed) noexcept;

void ServiceSourceExits(harken::Engine& engine, harken::EngineScheduleAggregateChild& child) noexcept;

bool PrepareMusicSourceFade(harken::Engine& engine, const harken::EnginePlayableServiceRow& source,
    const harken::EnginePlayableServiceRow& controller, std::uint64_t start, std::uint64_t end,
    const harken::CurveLUT& curve, bool fade, bool stop,
    std::unique_ptr<harken::EngineSourceExit>& out, std::uint64_t elapsedFrames = 0) noexcept;

harken::NaturalClipStartStatus LimitInheritedNaturalClipDuration(
    harken::Engine& engine, const harken::EnginePlayableServiceRow* service,
    harken::PlayableInstanceHandle instance, std::uint64_t onset,
    std::uint64_t* duration,
    const harken::EngineActionPlayScratch* privateScheduleOwner) noexcept;

void CatchUpTimelineWindow(
    harken::Engine& engine, std::uint64_t needFrame,
    const harken::EnginePlayableServiceRow* self = nullptr) noexcept;

void ReleaseAdmissionOccupancyAndRetire(
    harken::Engine& engine,
    harken::EnginePlayableServiceRow& row,
    std::uint64_t observedAudioSequence) noexcept;

void CatchUpTimelineWindow(
    harken::Engine& engine, std::uint64_t needFrame,
    const harken::EnginePlayableServiceRow* self) noexcept;

bool AcceptedVariableControlAlive(
    harken::Engine& engine, harken::EnginePlayableServiceRow& row) noexcept;

bool ReserveQueueDecision(
    harken::Engine& engine, harken::EnginePlayableServiceRow& row,
    harken::DecisionToken* outDecision,
    harken::LogicCommitSequence* outTicket,
    harken::TransitionInstanceToken transition = {},
    std::uint16_t sliceCount = 1,
    harken::LogicCommitSequence forcedTicket = 0) noexcept;

extern SharedInitialFrontier g_actionQueueFrontier;

extern SharedInitialFrontier g_actionNestedQueueFrontier;

extern SharedInitialFrontier g_actionTerminalFrontier;

std::unique_ptr<PreparedScheduleLeaves> AllocatePreparedScheduleLeaves(
    const harken::Engine& engine) noexcept;

bool BindVariableControlRetargetFrontierLeaf(harken::Engine& engine,
    harken::EnginePlayableServiceRow& control, harken::EnginePlayableServiceRow& owner,
    const MaterializedScheduleLeaf& source, const TimelineVoiceInstallResult& installed,
    const harken::ProgramView& schedule, std::size_t logicalSlot) noexcept;

bool ObserveRetargetNestedControllerEntry(harken::Engine& engine,
    const harken::EngineVariableTreeStorage::Controller* controllers, std::uint32_t count,
    const harken::DecisionCommittedSnapshot& decision, std::uint64_t onset,
    std::uint64_t observedAudioSequence, harken::PlayableInstanceHandle enteringRoot) noexcept;

harken::PlayableStartStatus BuildTimelineVoiceInstallFromCut(
    harken::Engine& engine, const harken::ResolvedPlayablePropertyCutViewV1& cut,
    harken::TimelineVoiceInstallDesc* out,
    const harken::PackPartitionLease* leaseOrNull = nullptr,
    bool allowDirectActionStream = false,
    harken::CapturedTimelineVoiceInstall* preparedCapture = nullptr) noexcept;

harken::PlayableStartStatus CaptureTimelineVoiceInstallFromCut(
    harken::Engine& engine, const harken::ResolvedPlayablePropertyCutViewV1& cut,
    const harken::PackPartitionLease* leaseOrNull, bool allowDirectActionStream,
    harken::TimelineSemanticTarget finalTarget,
    harken::CapturedTimelineVoiceInstall* out,
    std::uint64_t authoredDurationFrames = UINT64_MAX,
    std::uint64_t sourceOutputOffsetFrames = 0, bool timelineClip = false) noexcept;

bool MaterializeVariableControlDiscreteLeafSchedule(
    harken::Engine& engine,
    harken::EnginePlayableServiceRow& row,
    const harken::ContainerProgramViewV3& program,
    std::uint32_t childStableOrdinal,
    MaterializedScheduleSet* targetSchedule,
    std::uint32_t targetCapacity) noexcept;

harken::PlayableStartStatus PreflightScheduleLeafStarts(
    harken::Engine& engine, const PreparedScheduleLeafStart* leaves,
    std::uint32_t leafCount, std::uint64_t baseStartFrame,
    std::uint32_t leafCapacity = 0, bool useImmediateLane = false) noexcept;

harken::PlayableStartStatus PreflightCapturedScheduleLeafStarts(
    harken::Engine& engine, const MaterializedScheduleSet& materialized,
    std::span<const harken::CapturedTimelineVoiceInstall> captures,
    std::uint64_t baseStartFrame, bool useImmediateLane) noexcept;

bool ResetImmediateActionPlayScratch(harken::Engine& engine,
    harken::EngineActionPlayScratch* scratch) noexcept;

harken::EngineActionPlayScratch* AcquireFrontierAttempt(
    harken::Engine& engine, harken::EngineFrontierAttemptToken* token = nullptr,
    bool preferHighSlots = false, bool needsContainerState = true) noexcept;

bool BeginCancellingFrontierAttempt(harken::Engine& engine,
    harken::EngineActionPlayScratch& scratch) noexcept;

bool CanTransferFrontierQueueResponsibilities(harken::Engine& engine,
    const harken::EngineActionPlayScratch& scratch) noexcept;

bool TransferFrontierAttempt(harken::Engine& engine,
    harken::EngineActionPlayScratch& scratch) noexcept;

bool ResolveScheduleChildAttemptOwner(harken::EngineScheduleChildAttemptOwnerContext& context,
    harken::EngineActionPlayScratch** outParent, harken::EngineActionPlayScratch** outChild,
    harken::EnginePlayableServiceRow** outParentService,
    harken::EnginePlayableServiceRow** outEntry) noexcept;

bool CancelScheduleChildAttemptOwner(void* opaque) noexcept;

bool PublishCommittedScheduleChildLinks(harken::Engine& engine,
    harken::EngineActionPlayScratch& parent) noexcept;

bool CanTransferScheduleChildResponsibilities(harken::Engine& engine,
    harken::EngineActionPlayScratch& parent, std::size_t depth = 0) noexcept;

bool ReleaseCancelledFrontierServices(harken::Engine& engine,
    harken::EngineActionPlayScratch& scratch) noexcept;

bool ValidateQueueFutureAttemptOwner(void* opaque) noexcept;

bool PublishCommittedQueueFutureRootLinks(harken::Engine& engine,
    harken::EngineActionPlayScratch& parent) noexcept;

bool CommitQueueFutureAttemptOwner(
    void* opaque, std::uint64_t ticket) noexcept;

bool CancelQueueFutureAttemptOwner(void* opaque) noexcept;

bool BeginVariableControlPrivateRollback(harken::Engine& engine,
    harken::EngineActionPlayScratch& scratch) noexcept;

bool DetachVariableControlPrivateRollbackEdges(harken::Engine& engine,
    harken::EngineActionPlayScratch& scratch) noexcept;

bool ReleaseVariableControlRollbackNestedServices(harken::Engine& engine,
    harken::EngineActionPlayScratch& scratch) noexcept;

bool ReconcileRetiredVariableControlRollbackNestedServices(
    harken::Engine& engine, harken::EngineActionPlayScratch& scratch) noexcept;

bool FinishVariableControlPrivateRollback(harken::Engine& engine,
    harken::EngineActionPlayScratch& scratch, const ImmediateActionPlan* plan) noexcept;

bool CancelLedgerOwnedVariableControlInitial(harken::Engine& engine,
    harken::EngineActionPlayScratch& scratch, const ImmediateActionPlan* plan,
    ImmediateActionReleaseWait* wait) noexcept;

bool PrepareFrontierCoordinator(harken::Engine& engine,
    harken::EngineActionPlayScratch& scratch,
    const harken::FrontierOwnerIdentity& owner, std::uint64_t world,
    std::uint64_t fingerprint, std::uint64_t frame, harken::LogicCommitSequence ticket,
    bool immediateLane = false, VnRuntimeFaultCategory* failure = nullptr) noexcept;

bool ResolveNativeEntryPublicIdentity(harken::Engine& engine,
    const harken::EnginePlayableServiceRow& row,
    harken::PlayableInstanceHandle* instance, std::uint64_t* epoch) noexcept;

bool OwnsScheduledSelectionReadCut(const harken::EngineActionPlayScratch& scratch) noexcept;

bool PrepareQueueSignalEntryDependencies(harken::Engine& engine,
    harken::EngineActionPlayScratch& root) noexcept;

bool MatchesNativeEntryCoordinatorReservation(harken::Engine& engine,
    harken::EngineActionPlayScratch& root,
    const harken::DecisionReserveRequest& request) noexcept;

bool ValidateNativeEntryPrerequisite(harken::Engine& engine,
    const harken::EngineActionPlayScratch& scratch) noexcept;

bool BindPreparedFrontierCoordinator(harken::Engine& engine,
    harken::EngineActionPlayScratch& scratch, std::uint32_t entryEventCount) noexcept;

std::uint64_t HandoffPreparationLimit(const harken::Engine& engine, std::uint64_t start) noexcept;

bool PublishNaturalPlayableCompletion(
    harken::Engine& engine, harken::PlayableInstanceHandle instance,
    std::uint64_t outcomeOrdinal) noexcept;

bool ConsumeNaturalContainerChild(
    harken::Engine& engine, harken::PlayableInstanceHandle parent,
    harken::PlayableInstanceHandle child) noexcept;

bool ScheduleSourcePreparationHorizon(harken::Engine& engine, std::uint64_t* horizon) noexcept;

bool ServiceScheduleSourceCohorts(harken::Engine& engine, harken::EnginePlayableServiceRow& row,
    bool cancel, std::uint64_t* blockingFrame = nullptr) noexcept;

PendingScheduleEntryStatus PreparePendingScheduleVariableEntry(harken::Engine& engine,
    harken::EnginePlayableServiceRow& parent, harken::EngineScheduleAggregateChild& pending,
    harken::LogicCommitCoordinator::PreparedIssue* suppliedIssue = nullptr,
    harken::EngineActionPlayScratch* suppliedScratch = nullptr, bool prepareOnly = false,
    std::uint32_t executionOrdinal = 0, std::uint32_t* sharedSelectionCursor = nullptr) noexcept;

bool ServicePendingScheduleChild(harken::Engine& engine,
    harken::EnginePlayableServiceRow& parent, harken::EngineScheduleAggregateChild& child,
    std::uint64_t* blockingFrame) noexcept;

void RetireEmptyQueueBranch(harken::Engine& engine, const harken::EnginePlayableServiceRow& row,
    harken::PlayableInstanceHandle child, std::uint64_t outcomeOrdinal) noexcept;

bool RestoreDeferredQueueSourceObservation(
    harken::Engine& engine, harken::EnginePlayableServiceRow& row,
    harken::TimelineArmObservation* observation) noexcept;

void ReconcileVariableFutureInvalidation(harken::Engine& engine,
    harken::EnginePlayableServiceRow& row) noexcept;

harken::EngineImmediateEntryAttempt* FindImmediateEntryAttempt(
    harken::Engine& engine, harken::ActionFiringHandle root) noexcept;

bool ResolveImmediateInitialMemberSlots(
    harken::Engine& engine, const harken::EnginePlayableServiceRow& row,
    std::uint32_t leaf, std::size_t* logicalSlot,
    std::size_t* physicalSlot) noexcept;

bool ReleaseInitialQueueCoordinator(
    harken::Engine& engine,
    harken::EngineImmediateEntryAttempt& attempt) noexcept;

bool InitialVariableCohortMayPublishPending(harken::Engine& engine,
    const harken::FrontierEntryReceiptRef& entry) noexcept;

bool PendingVariableGroupOwnsNestedService(harken::Engine& engine,
    harken::EnginePlayableServiceRow& row, const harken::EngineImmediateEntryAttempt& attempt) noexcept;

int CommitNativeQueueFutureDecision(harken::Engine& engine, harken::EnginePlayableServiceRow& row,
    harken::EngineQueueFutureFilingLayout& filing, harken::PreparedGroupToken pages) noexcept;

bool IsCurrentVariableScheduleChild(harken::Engine& engine,
    harken::EnginePlayableServiceRow& parent,
    const harken::EnginePlayableServiceRow& pathChild) noexcept;

void ServiceInitialVariableControlSideArms(harken::Engine& engine,
    harken::EnginePlayableServiceRow& row, harken::VariableControlSide side,
    std::uint64_t observedAudioSequence, bool sourceWaiting,
    const harken::FrontierEntryReceiptRef& entry, bool commitGroup, bool publishArms,
    bool& ready, bool& failed) noexcept;

DirectPendingStartResult PreparePrivateInitialNativePlacement(harken::Engine& engine,
    harken::EngineActionPlayScratch& root) noexcept;

bool PublishPrivateInitialNativePlacement(harken::Engine& engine,
    harken::EngineActionPlayScratch& root, bool transferOwnership = true) noexcept;

harken::EngineActionPlayScratch* FindPendingPrivateInitialNativeRoot(harken::Engine& engine,
    const harken::EnginePlayableServiceRow& row) noexcept;

harken::EngineActionPlayScratch* FindPendingScheduleAnchorAttempt(harken::Engine& engine,
    const harken::EnginePlayableServiceRow& row) noexcept;

bool HasPendingScheduleAnchorAncestor(harken::Engine& engine,
    const harken::EnginePlayableServiceRow& row) noexcept;

bool RetirePendingScheduleAnchorSources(harken::Engine& engine,
    harken::EngineActionPlayScratch& root) noexcept;

bool CancelSourceStartLaneMembers(harken::Engine& engine, harken::EnginePlayableServiceRow& root,
    std::uint64_t onset) noexcept;

void ServiceSourceStartLanes(harken::Engine& engine, harken::EnginePlayableServiceRow& row,
    bool cancel = false) noexcept;

DirectPendingStartResult BindAcknowledgedDirectStart(harken::Engine& engine,
    harken::EnginePlayableServiceRow& row) noexcept;

bool HasSharedScheduleSourceSettlement(harken::Engine& engine,
    const harken::EnginePlayableServiceRow& row) noexcept;

bool SharedScheduleSourceCompletionPending(const harken::Engine& engine,
    const harken::EnginePlayableServiceRow& row, std::uint64_t sequence) noexcept;

void PublishSharedScheduleSources(harken::Engine& engine, std::uint64_t* blockingFrame) noexcept;

harken::VariableCallObservation ObserveVariableCall(
    const harken::Engine& engine);

bool EnsurePlayableTimelineWindowAtFrame(harken::Engine& engine,
    std::uint64_t needFrame, std::uint64_t* admittedFrame,
    bool actionRecheck) noexcept;

bool ActionQuantizeClockFromSegment(
    const harken::SegmentScheduleProgramViewV1& segment, std::int64_t sampleRate,
    harken::TempoSegment* outTempo, harken::ClockKernel* outClock,
    harken::MarkerIndex* outIndex) noexcept;

VnResult MapImmediateActionPlayStatus(
    harken::PlayableStartStatus status) noexcept;

harken::PlayableWorldViewV1 ImmediateActionPlayableWorld(
    const ImmediateActionPlan& plan) noexcept;

harken::SelectionAppendResultV1 AppendSharedSelectionPlay(
    harken::Engine& engine, const harken::SelectionMemoryKeyV1& key,
    const harken::ContainerProgramViewV3* program,
    std::uint64_t worldSemanticFingerprint, VnObjectId rootStableId,
    std::uint64_t callerSeed, std::uint64_t acceptedPostOrdinal,
    std::uint32_t pathCount, const harken::SelectionPathNodeV1* path,
    std::uint32_t occurrenceOrdinal, std::uint64_t ticket,
    std::uint32_t eventIndex, std::uint64_t executeFrame) noexcept;

bool CancelPlayableExecution(
    harken::Engine& engine, harken::EngineActionPlayScratch* scratch) noexcept;

bool PendingImmediateOffsetsFit(
    const harken::Engine& engine,
    const MaterializedScheduleSet& materialized) noexcept;

bool ResolveContainerInitialAdmission(ContainerPreparationContext& context,
    harken::EngineActionPlayScratch& scratch, harken::EnginePlayableServiceRow& resource,
    harken::ParentAudioGroupRef nativeGroup, std::uint16_t nativeMember,
    harken::ParentAudioGroupRef* outGroup, std::uint16_t* outMember, bool* queueRouted) noexcept;

bool BorrowInitialForestReadCut(ContainerPreparationContext& context,
    ScopedActionVariableReadCut& borrowed) noexcept;

ContainerPreparationContext MakeActionContainerPreparationContext(
    ImmediateActionPlan& plan, std::uint32_t stepIndex) noexcept;

bool CaptureScheduleTargetFade(harken::EngineScheduleAggregateChild& record,
    const harken::TimelineEventPayload* fade) noexcept;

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

ContainerMixedTerminalResult PrepareContainerMixedScheduleTerminal(ContainerPreparationContext& context,
    harken::EngineActionPlayScratch& scratch, const ContainerMixedTerminalRequest& selected) noexcept;

bool UsesInitialScheduleTerminal(const harken::EngineActionPlayScratch& scratch,
    const SharedInitialFrontier& frontier) noexcept;

bool DelegatesInitialQueueChild(const ContainerPreparationContext& context,
    const harken::EngineActionPlayScratch& scratch, const SharedInitialFrontier& frontier,
    const harken::ContainerProgramViewV3* program) noexcept;

ContainerMixedTerminalResult TryPrepareContainerMixedTerminal(ContainerPreparationContext& context,
    harken::EngineActionPlayScratch& scratch, const harken::PlayableRefV1& root,
    const SharedInitialFrontier& frontier, const harken::SelectionPathNodeV1* path,
    std::uint32_t pathCount, const harken::ContainerProgramViewV3* parentProgram,
    const harken::ContainerChildProgramViewV2* authoredChild, bool delegateContainer = false) noexcept;

bool ResolveScheduleVariableAncestor(harken::Engine& engine,
    const harken::EnginePlayableServiceRow& service, bool* found) noexcept;

bool PrepareScheduleContainerQueueResources(ContainerPreparationContext& context,
    harken::EngineActionPlayScratch& scratch) noexcept;

bool CollectInitialScheduleTransport(harken::Engine& engine,
    harken::EngineActionPlayScratch& root, std::uint32_t& commandCount,
    std::uint32_t& frameCount, bool& hasPagePlay) noexcept;

bool PrepareInitialScheduleOwners(harken::Engine& engine,
    harken::EngineActionPlayScratch& root, harken::LogicCommitSequence sequence) noexcept;

bool CanCommitQueueScheduleReadUses(harken::Engine& engine,
    harken::EngineActionPlayScratch& root) noexcept;

bool CommitInitialScheduleReadUses(harken::Engine& engine,
    harken::EngineActionPlayScratch& root) noexcept;

void PublishInitialScheduleMonitorSelections(harken::Engine& engine,
    harken::EngineActionPlayScratch& root) noexcept;

bool PrepareScheduleChildGraphProofs(harken::Engine& engine,
    harken::EngineActionPlayScratch& root) noexcept;

bool ReserveScheduleAttemptChildren(harken::EngineActionPlayScratch& scratch,
    std::size_t count) noexcept;

bool PrepareScheduleChildAttempt(ContainerPreparationContext& parentContext,
    harken::EngineActionPlayScratch& parent, ContainerPreparationContext& context,
    harken::EngineScheduleAggregateChild& record) noexcept;

bool PrepareMixedScheduleExecution(ContainerPreparationContext& context,
    harken::EngineActionPlayScratch& scratch) noexcept;

PendingScheduleEntryStatus PreparePendingScheduleVariableEntry(harken::Engine& engine,
    harken::EnginePlayableServiceRow& parent, harken::EngineScheduleAggregateChild& pending,
    harken::LogicCommitCoordinator::PreparedIssue* suppliedIssue,
    harken::EngineActionPlayScratch* suppliedScratch, bool prepareOnly,
    std::uint32_t executionOrdinal, std::uint32_t* sharedSelectionCursor) noexcept;

bool ServiceScheduleSourceCohorts(harken::Engine& engine, harken::EnginePlayableServiceRow& parent,
    bool cancel, std::uint64_t* blockingFrame) noexcept;

bool ReleaseQueueEntryDecisionOwner(harken::Engine& engine,
    harken::EngineInitialQueueEntryDecisionOwner& owner) noexcept;

bool ValidateQueueEntryDecisionOwner(harken::Engine& engine,
    const harken::EngineInitialQueueEntryDecisionOwner& owner,
    harken::ActionFiringHandle root) noexcept;

bool CommitQueueEntryDecisionOwner(harken::Engine& engine,
    harken::EngineInitialQueueEntryDecisionOwner& owner,
    harken::LogicCommitSequence sequence, std::uint64_t attemptGeneration) noexcept;

bool ReleaseInitialQueueEntryDecisionOwners(
    harken::Engine& engine, harken::ActionFiringHandle root) noexcept;

bool ReleaseInitialQueueEntryDecisionOwners(
    ImmediateActionPlan& plan) noexcept;

bool OriginalUnpublishedImmediateEntryStorageRetained(
    const harken::Engine& engine,
    const harken::EngineImmediateEntryAttempt& attempt,
    std::uint64_t completedAudioSequence) noexcept;

bool PrepareInitialAttemptProducer(harken::Engine& engine,
    harken::EngineActionPlayScratch& attempt, harken::LogicCommitSequence sequence,
    harken::LogicCommitCoordinator::PreparedIssue* actualIssue,
    harken::EngineImmediateEntryAttempt* cohortAttempt) noexcept;

bool PrepareOriginalInitialAttemptProducer(harken::Engine& engine,
    harken::EngineActionPlayScratch& attempt,
    harken::LogicCommitCoordinator::PreparedIssue& actualIssue,
    harken::EngineImmediateEntryAttempt* cohortAttempt) noexcept;

bool CommitInitialPlayableAttempt(
    harken::Engine& engine, harken::EngineActionPlayScratch& scratch,
    harken::LogicCommitSequence sequence,
    harken::PlayableInstanceHandle cohortRoot, bool refuseLate,
    bool* vcPageBatchCommitAttempted, bool publishLinks) noexcept;

} // namespace harken_api
