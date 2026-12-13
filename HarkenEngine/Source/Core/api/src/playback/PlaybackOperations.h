#pragma once

#include "../Engine.h"
#include "../HarkenApiInternal.h"
#include "../PlayableRuntime.h"
#include "../playback/ChildHandoff.h"
#include "PlaybackTypes.h"

namespace harken_api {

harken::SelectionMemoryStatusV1 PrepareSharedSelectionPlay(
    harken::Engine& engine, const harken::SelectionMemoryKeyV1& key,
    const harken::ContainerProgramViewV3* program,
    std::uint64_t worldSemanticFingerprint, VnObjectId rootStableId,
    std::uint64_t callerSeed, std::uint64_t acceptedPostOrdinal,
    std::uint32_t pathCount, const harken::SelectionPathNodeV1* path,
    std::uint32_t occurrenceOrdinal, std::uint64_t ticket,
    std::uint32_t eventIndex, std::uint64_t executeFrame,
    harken::PreparedSelectionPlayV1* prepared,
    std::uint32_t* selectedChildOrdinal,
    std::uint32_t loopIteration = 0,
    const harken::EngineSelectionPreparation& preparation = {},
    std::uint32_t operationIndex = 0) noexcept;

bool CaptureInheritedNaturalClipDeadline(
    harken::Engine& engine, const harken::EnginePlayableServiceRow* service,
    harken::PlayableInstanceHandle instance, harken::EngineNaturalClipDeadline* out,
    const harken::EngineActionPlayScratch* privateScheduleOwner = nullptr) noexcept;

harken::NaturalClipStartStatus LimitInheritedNaturalClipDuration(
    harken::Engine& engine, const harken::EnginePlayableServiceRow* service,
    harken::PlayableInstanceHandle instance, std::uint64_t onset,
    std::uint64_t* duration,
    const harken::EngineActionPlayScratch* privateScheduleOwner = nullptr) noexcept;

bool ValidatePreparedSelectionOwner(void* opaque) noexcept;

bool CommitPreparedSelectionOwner(void* opaque,
                                  std::uint64_t ticket) noexcept;

bool CancelPreparedSelectionOwner(void* opaque) noexcept;

bool ValidatePreparedOccurrenceOwner(void* opaque) noexcept;

bool CommitPreparedOccurrenceOwner(void* opaque,
                                   std::uint64_t) noexcept;

harken::MonitorContentIdentity MonitorContentFor(
    const harken::PlayableWorldViewV1& view, const harken::PlayableRefV1& content) noexcept;

harken::MonitorContentIdentity MonitorContentFor(
    const harken::PackPlaybackView& view, const harken::PlayableRefV1& content) noexcept;

void ObservePreparedContent(harken::Engine& engine,
    harken::PlayableTreeExecutor& tree, harken::PlayableInstanceHandle instance,
    const harken::MonitorContentIdentity& identity) noexcept;

void ObservePreparedContent(harken::Engine& engine,
    const harken::PreparedPlayableInstance& instance,
    const harken::MonitorContentIdentity& identity) noexcept;

harken::SelectionPathNodeV1 MakeContainerSelectionPathNode(
    VnObjectId containerStableId,
    std::uint32_t childOrdinal) noexcept;

QueueRootPlanStatus ResolveQueueEmitterIdentity(
    harken::ContainerModeV1 mode, harken::MemoryScopeV1 memoryScope,
    bool resumePosition, std::uint64_t emitter,
    QueueEmitterIdentity* out) noexcept;

QueueRootPlanStatus PrepareSharedQueueRootPlan(
    harken::Engine& engine, const harken::ContainerProgramViewV3& program,
    const QueueRootPlanRequest& request, QueueRootPlan* out) noexcept;

bool CancelPreparedOccurrenceOwner(void* opaque) noexcept;

bool ValidatePreparedCompositeOwner(void* opaque) noexcept;

bool CommitPreparedCompositeOwner(void* opaque,
                                  std::uint64_t) noexcept;

bool CancelPreparedCompositeOwner(void* opaque) noexcept;

bool ValidatePreparedTimelineVoiceOwner(void* opaque) noexcept;

bool CommitPreparedTimelineVoiceOwner(void* opaque,
                                      std::uint64_t sequence) noexcept;

bool CancelPreparedTimelineVoiceOwner(void* opaque) noexcept;

bool ValidatePreparedDecisionOwner(void* opaque) noexcept;

bool CommitPreparedDecisionOwner(void* opaque,
                                 std::uint64_t ticket) noexcept;

bool CancelPreparedDecisionOwner(void* opaque) noexcept;

bool SameCanonicalDecision(harken::DecisionToken a, harken::DecisionToken b) noexcept;

bool ValidateFrontierQueueCurrentOwner(void* opaque) noexcept;

bool CommitFrontierQueueCurrentOwner(void* opaque, std::uint64_t ticket) noexcept;

bool CancelFrontierQueueBindings(void* opaque) noexcept;

bool ValidateFrontierQueueBindings(void* opaque) noexcept;

bool CommitFrontierQueueBindings(void* opaque, std::uint64_t) noexcept;

bool CancelFrontierQueueCurrentOwner(void* opaque) noexcept;

bool ValidatePreparedActionResourceOwner(void* opaque) noexcept;

bool CommitPreparedActionResourceOwner(
    void* opaque, std::uint64_t ticket) noexcept;

bool HasMusicScheduleAncestor(harken::Engine& engine, const harken::EnginePlayableServiceRow& row) noexcept;

bool ReleaseUnusedNativeEntrySeed(harken::EnginePlayableServiceRow& row,
    std::uint64_t completedAudioSequence) noexcept;

bool MatchesNativeEntryDependency(harken::Engine& engine,
    const harken::EngineNativeEntryDependency& owned,
    const harken::EnginePlayableServiceRow& child) noexcept;

bool CollectVariableScheduleInitialArms(harken::Engine& engine,
    harken::EngineActionPlayScratch& parent) noexcept;

harken::EngineActionPlayScratch* ScheduleSourceNativeForestOwner(harken::Engine& engine,
    const harken::EngineActionPlayScratch& scratch) noexcept;

harken::EngineActionPlayScratch* ResolveInitialNativeQueueForest(harken::Engine& engine,
    const harken::EngineActionPlayScratch& scratch) noexcept;

bool ReserveInitialSourceAdmission(harken::Engine& engine,
    harken::EngineActionPlayScratch& scratch, harken::EnginePlayableServiceRow& service,
    std::uint64_t entryFrame,
    InitialSourceAdmission::Kind kind = InitialSourceAdmission::Kind::QueueEntry) noexcept;

harken::EngineActionPlayScratch* InitialNativePlacementOwner(harken::Engine& engine,
    const harken::EngineActionPlayScratch& scratch) noexcept;

bool ResolveInitialSourceAdmission(harken::Engine& engine,
    harken::EngineActionPlayScratch& scratch, harken::EnginePlayableServiceRow& resource,
    harken::ParentAudioGroupRef* group, std::uint16_t* member, bool* routed) noexcept;

bool CancelPreparedActionResourceOwnerImpl(void* opaque, bool preserveCanonicalResources) noexcept;

bool CancelPreparedActionResourceOwner(void* opaque) noexcept;

bool ValidatePreparedActionFinalOwnerFault(void* opaque) noexcept;

bool CommitPreparedActionFinalOwnerFault(void* opaque,
                                         std::uint64_t) noexcept;

bool CancelPreparedActionFinalOwnerFault(void*) noexcept;

bool ValidatePreparedDirectSelectionOwner(void* opaque) noexcept;

bool CommitPreparedDirectSelectionOwner(void* opaque, std::uint64_t) noexcept;

bool CancelPreparedDirectSelectionOwner(void* opaque) noexcept;

bool ValidatePreparedDirectExposureOwner(void* opaque) noexcept;

bool CommitPreparedDirectExposureOwner(void* opaque, std::uint64_t) noexcept;

bool CancelPreparedDirectExposureOwner(void* opaque) noexcept;

bool ReleaseInitialFrontierBindings(harken::Engine& engine,
    const harken::FrontierEntryReceiptRef& entry, std::uint64_t completedAudioSequence,
    const harken::EngineActionPlayScratch* prepared = nullptr,
    const harken::ScheduleUnpublishedRetirementToken* witnessed = nullptr) noexcept;

harken::EngineActionPlayScratch* ResolveSelectionProducer(harken::Engine& engine,
    harken::EngineActionPlayScratch& scratch) noexcept;

bool RegisterCurrentFrontierVoiceOwners(harken::Engine& engine,
    harken::EngineActionPlayScratch& scratch) noexcept;

bool PrepareQueueInitializationReset(const QueueActionInitialization& view,
    const harken::QueueInstanceCreateRequest& create, harken::PreparedQueueInstanceV1& prepared) noexcept;

harken::EngineActionPlayScratch* FindImmediateActionPlay(
    const ImmediateActionPlan& plan, std::uint32_t index) noexcept;

bool AtomicBatchFitsCapacities(const harken::Engine& engine,
                               std::uint32_t count);

void PublishMonitorSelection(harken::Engine& engine,
    harken::EngineMonitorSelection& selection, harken::TimelineArmToken arm,
    VnVoiceHandle render, const harken::MonitorControlCause& cause) noexcept;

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

VnResult TimelineVoiceStartCommandBudget(
    const harken::TimelineVoiceInstallInput& input, std::uint32_t* out) noexcept;

VnResult TimelineVoiceStartCommandBudget(
    const harken::TimelineVoiceInstallDesc& install, std::uint32_t* out) noexcept;

bool InitialSourceInputEligible(const harken::TimelineVoiceInstallInput& input) noexcept;

harken::KnownCompletionFactsV1 CompletionFactsForVoice(
    const harken::Engine& engine, const harken::TimelineVoiceInstallInput& input,
    const harken::PCMView& media) noexcept;

bool ResolveLeafCompletionFacts(const harken::Engine& engine,
    const harken::CapturedTimelineVoiceInstall& voice, VnObjectId leaf,
    const harken::PackPartitionLease* lease,
    harken::KnownCompletionFactsV1& facts) noexcept;

bool ResolveQueueCompletionFacts(const harken::Engine& engine,
    const harken::EnginePlayableMemberRecord& member, const harken::PackPartitionLease* lease,
    harken::KnownCompletionFactsV1& facts) noexcept;

VnResult PreflightTimelineVoiceStart(
    const harken::Engine& engine,
    const harken::TimelineVoiceInstallInput& input) noexcept;

VnResult PreflightTimelineVoiceStart(
    const harken::Engine& engine,
    const harken::TimelineVoiceInstallDesc& install) noexcept;

bool AddVariableControlChildWeight(harken::EnginePlayableServiceRow& row,
    std::uint32_t ordinal, float gain, const harken::ContainerProgramViewV3& program,
    std::uint64_t onset, harken::BankVersionToken bank) noexcept;

bool CaptureVariableBranchWeight(const harken::EnginePlayableServiceRow& parent,
    const harken::EnginePlayableServiceRow& branch, harken::WeightSegmentV1* weight,
    const harken::EngineActionPlayScratch* privateOwner = nullptr) noexcept;

bool PrepareVariableAncestorWeights(harken::Engine& engine,
    const harken::EnginePlayableServiceRow& service, VnVoiceHandle render,
    const harken::EngineActionPlayScratch* privateOwner = nullptr) noexcept;

TimelineVoiceInstallResult InstallTimelineVoiceStart(
    harken::Engine& engine, const harken::TimelineVoiceInstallInput& input,
    harken::ProgramGeneration programGeneration, std::uint64_t startFrame,
    harken::PlayableInstanceHandle parentInstance,
    harken::PlayableInstanceHandle playableRoot,
    const harken::OccurrenceToken* progressOccurrence,
    const harken::PlayableProgramKey* completionProgram,
    harken::ParentAudioGroupRef parentGroup = {},
    std::uint16_t groupMemberIndex = UINT16_MAX,
    const harken::WeightSegmentV1* variableWeight = nullptr,
    harken::EnginePreparedTimelineVoiceStart* preparedOut = nullptr,
    harken::EnginePreparedTimelineVoiceStart* committedOut = nullptr,
    harken::EnginePlayableServiceRow* resourceService = nullptr,
    const harken::EnginePlayableServiceRow* variableWeightService = nullptr,
    bool pendingImmediateStart = false,
    bool retainOriginalSingleSource = false,
    bool retainOriginalQueueSource = false,
    bool deferInheritedStop = false,
    harken::VariableReadCutRef* initialVariableCut = nullptr,
    harken::VariablePlaybackOrder initialVariableOrder = {},
    bool shareInitialVariableCut = false,
    std::uint64_t initialVariableAuthoredOffset = 0,
    const harken::MonitorControlCause* selectionCause = nullptr,
    TimelineVoiceInstallPublication publication = TimelineVoiceInstallPublication::Default,
    const harken::EnginePlayableServiceRow* directSoundPreparationOwner = nullptr,
    const harken::EngineActionPlayScratch* privateScheduleOwner = nullptr,
    harken::EngineScheduleCohortSource* fixedGroupSource = nullptr,
    const harken::EngineActionPlayScratch* pendingNativeOwner = nullptr);

TimelineVoiceInstallResult InstallTimelineVoiceStart(
    harken::Engine& engine, const harken::TimelineVoiceInstallDesc& install,
    harken::ProgramGeneration programGeneration, std::uint64_t startFrame,
    harken::PlayableInstanceHandle parentInstance,
    harken::PlayableInstanceHandle playableRoot,
    const harken::OccurrenceToken* progressOccurrence,
    const harken::PlayableProgramKey* completionProgram,
    harken::ParentAudioGroupRef parentGroup = {},
    std::uint16_t groupMemberIndex = UINT16_MAX,
    const harken::WeightSegmentV1* variableWeight = nullptr,
    harken::EnginePreparedTimelineVoiceStart* preparedOut = nullptr,
    harken::EnginePreparedTimelineVoiceStart* committedOut = nullptr,
    harken::EnginePlayableServiceRow* resourceService = nullptr,
    const harken::EnginePlayableServiceRow* variableWeightService = nullptr,
    bool pendingImmediateStart = false,
    bool retainOriginalSingleSource = false,
    bool retainOriginalQueueSource = false,
    bool deferInheritedStop = false,
    harken::VariableReadCutRef* initialVariableCut = nullptr,
    harken::VariablePlaybackOrder initialVariableOrder = {},
    bool shareInitialVariableCut = false,
    std::uint64_t initialVariableAuthoredOffset = 0,
    const harken::MonitorControlCause* selectionCause = nullptr,
    TimelineVoiceInstallPublication publication = TimelineVoiceInstallPublication::Default,
    const harken::EngineActionPlayScratch* privateScheduleOwner = nullptr);

bool IsPlayableServiceDescendant(
    harken::Engine& engine, const harken::EnginePlayableServiceRow& candidate,
    const harken::EnginePlayableServiceRow& owner) noexcept;

bool CompleteDeferredPlayableCancellation(harken::Engine& engine,
    harken::EnginePlayableServiceRow& row, std::uint64_t observed) noexcept;

void RequestPlayableArmCancellation(harken::Engine& engine, harken::TimelineArmToken arm) noexcept;

bool AbortQueueSourceArm(
    harken::Engine& engine,
    const harken::EnginePlayableServiceRow& row) noexcept;

bool IsTimelyTimelineArmAck(harken::ArmState state,
                            std::uint64_t completionSequence,
                            std::uint64_t observedAudioSequence,
                            std::uint64_t startQuantum) noexcept;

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

bool PreparePlayableServiceRow(
    harken::Engine& engine, harken::EnginePlayableServiceRow& row,
    harken::PlayableInstanceHandle owner, std::uint64_t epoch,
    harken::EnginePlayableStartRow* invocationOwner = nullptr,
    harken::EngineActionPlayScratch::PreparedVariableControlOwnerContext* originalContext = nullptr,
    harken::EngineActionPlayStorage* preparingStorage = nullptr,
    const harken::EnginePlayableServiceRow* preparingParent = nullptr,
    bool requireFeatureArrays = true) noexcept;

harken::PlayableRootMetadata PreparedServiceMetadata(harken::PlayableRootMetadata metadata,
    const harken::EnginePlayableServiceRow* parent) noexcept;

harken::EnginePlayableServiceRow* PrepareFrontierPathService(
    harken::Engine& engine, harken::EngineActionPlayScratch& scratch,
    harken::EnginePlayableServiceRow& parent, harken::PlayableInstanceHandle owner,
    std::uint64_t epoch, const harken::ContainerProgramViewV3& program) noexcept;

void SetPendingImmediateEntryWork(harken::Engine& engine,
    const harken::EnginePlayableServiceRow& row, bool pending) noexcept;

void SetQueueTimingPending(harken::Engine& engine, harken::EnginePlayableServiceRow& row, bool pending) noexcept;

bool PrepareFrontierQueueMode(harken::Engine& engine, harken::EngineActionPlayScratch& scratch,
    harken::EnginePlayableServiceRow& service, const harken::ContainerProgramViewV3& program,
    const harken::EffectiveQueueState& initial, const harken::EffectiveQueueState& resetInitial,
    const harken::EffectiveQueueState& next,
    const harken::RandomQueueSeedContext& seed, bool hasSuccessor,
    QueueActionInitialization action = {}) noexcept;

void TransferFrontierLeafResource(harken::Engine& engine,
                                  harken::EnginePlayableServiceRow& parent,
                                  harken::EnginePlayableServiceRow& child) noexcept;

bool PreparePlayableMemberStorage(
    harken::Engine& engine, harken::EnginePlayableServiceRow& owner,
    std::size_t logicalSlot, harken::PlayableInstanceHandle leaf,
    std::uint64_t epoch, std::size_t* physicalSlot,
    harken::EnginePlayableMemberReference* privateReference = nullptr,
    bool memberOnly = false) noexcept;

void ReplacePlayableMemberReferences(harken::Engine& engine,
    const harken::EnginePlayableMemberReference& old,
    const harken::EnginePlayableMemberReference& next,
    const harken::EnginePlayableServiceRow* aliasOwner = nullptr) noexcept;

bool TimelineArmHasStorageReaders(harken::Engine& engine,
    harken::TimelineArmToken arm) noexcept;

bool PlayableMemberStorageHasReaders(
    harken::Engine& engine, const harken::EnginePlayableServiceRow& row) noexcept;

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

bool FreezeInitialQueuePrograms(harken::Engine& engine, harken::EnginePlayableServiceRow& row) noexcept;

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

PlayableStartResetResult ResetPlayableStartRow(
    harken::Engine& engine, harken::EnginePlayableServiceRow& row,
    const harken::EngineActionPlayScratch* privateVariableControlOwner = nullptr) noexcept;

PlayableStartResetResult ResetPlayableStartRow(
    harken::Engine& engine,
    harken::EnginePlayableServiceRow& row,
    const harken::EngineActionPlayScratch* privateVariableControlOwner) noexcept;

void DetachQueueFollowingChain(harken::EnginePlayableServiceRow& row) noexcept;

bool ServiceRetiringQueueChain(harken::Engine& engine, harken::EnginePlayableServiceRow& row,
    std::uint64_t observed) noexcept;

harken::PlayableInstanceHandle OrdinaryOutgoingSubtree(
    const harken::Engine& engine, const harken::EnginePlayableServiceRow& row,
    harken::PlayableInstanceHandle parent) noexcept;

void ServiceOrdinaryRetiringSources(harken::Engine& engine) noexcept;

bool CancelPreparedLoopMember(harken::Engine& engine, const harken::EnginePlayableServiceRow& row,
    harken::EnginePreparedLoopSound& next, bool onlyUnclaimed = false) noexcept;

bool RetirePreparedLoopMember(harken::Engine& engine, harken::EnginePlayableServiceRow& row,
    harken::EnginePreparedLoopSound& next, const harken::EnginePlayableMemberRecord& member,
    harken::PlayableTerminalKind terminalKind) noexcept;

harken::EnginePlayableServiceRow* FindScheduleAggregateService(
    harken::Engine& engine, harken::PlayableInstanceHandle instance) noexcept;

harken::EngineScheduleAggregateChild* FindDirectScheduleAggregateChild(
    harken::EnginePlayableServiceRow& aggregate,
    harken::PlayableInstanceHandle instance, std::uint64_t epoch,
    std::uint32_t stableLeafOrdinal) noexcept;

bool CaptureInheritedNaturalClipDeadline(
    harken::Engine& engine, const harken::EnginePlayableServiceRow* service,
    harken::PlayableInstanceHandle instance, harken::EngineNaturalClipDeadline* out,
    const harken::EngineActionPlayScratch* privateScheduleOwner) noexcept;

harken::NaturalClipStartStatus LimitInheritedNaturalClipDuration(
    harken::Engine& engine, const harken::EnginePlayableServiceRow* service,
    harken::PlayableInstanceHandle instance, std::uint64_t onset,
    std::uint64_t* duration,
    const harken::EngineActionPlayScratch* privateScheduleOwner) noexcept;

void CatchUpTimelineWindow(
    harken::Engine& engine, std::uint64_t needFrame,
    const harken::EnginePlayableServiceRow* self = nullptr) noexcept;

void CatchUpTimelineWindow(
    harken::Engine& engine, std::uint64_t needFrame,
    const harken::EnginePlayableServiceRow* self) noexcept;

bool ReserveQueueDecision(
    harken::Engine& engine, harken::EnginePlayableServiceRow& row,
    harken::DecisionToken* outDecision,
    harken::LogicCommitSequence* outTicket,
    harken::TransitionInstanceToken transition = {},
    std::uint16_t sliceCount = 1,
    harken::LogicCommitSequence forcedTicket = 0) noexcept;

void RecordZeroWorkCompletion(MaterializedScheduleCompletion* out,
                              std::uint64_t completionOffsetFrames) noexcept;

void LimitInitialScheduleToClipEnd(MaterializedScheduleSet& schedule,
    std::uint64_t endOffset) noexcept;

bool ResolveZeroWorkCompletionFrame(
    const MaterializedScheduleCompletion& materialized, std::uint64_t baseStartFrame,
    std::uint64_t* out) noexcept;

void RefreshVariableControlZeroWorkCompletion(
    harken::EnginePlayableServiceRow& row) noexcept;

bool SchedulePathLess(const MaterializedScheduleLeaf& a,
                      const MaterializedScheduleLeaf& b) noexcept;

void RecordZeroWorkCompletion(harken::EngineScheduleAggregateState* out,
                             std::uint64_t completionOffsetFrames) noexcept;

ScheduleMaterializeStatus MaterializeSchedule(
    const harken::PlayableWorldViewV1& world,
    const harken::PlayableRefV1& root,
    std::uint64_t sampleRate,
    MaterializedScheduleSet* out) noexcept;

ScheduleMaterializeStatus MaterializeSchedule(
    const harken::PackPlaybackView& world,
    const harken::PlayableRefV1& root,
    std::uint64_t sampleRate,
    std::uint32_t maxKnownScheduleLeaves,
    std::uint32_t maxTrackSegmentScheduleDepth,
    MaterializedScheduleSet* out) noexcept;

harken::GridEvaluationStatus CollectSharedVariableControlInputs(
    const harken::ContainerProgramViewV3& program,
    SharedVariableControlDecisionPlan* out) noexcept;

QueueRootPlanStatus PrepareContainerMusicQueueRootPlan(harken::Engine& engine,
    const harken::ContainerProgramViewV3& program, const QueueRootPlanRequest& request,
    ContainerPreparationContext* context, harken::EngineActionPlayScratch* scratch,
    std::span<const std::uint32_t> localPrefix, QueueRootPlan* out,
    const harken::EngineScheduleAggregateChild* plannedChild = nullptr) noexcept;

extern SharedInitialFrontier g_actionMaterialization;

extern MaterializedScheduleSet g_queueShapeProbe;

ScheduleMaterializeStatus MaterializeVariableControlSoundChildSchedule(
    const harken::ContainerProgramViewV3& program,
    std::uint32_t childStableOrdinal,
    MaterializedScheduleSet* out) noexcept;

ScheduleMaterializeStatus MaterializeVariableControlSoundChildSchedule(
    const harken::PackPlaybackView& world,
    const harken::ContainerProgramViewV3& program,
    std::uint32_t childStableOrdinal, std::uint64_t sampleRate,
    MaterializedScheduleSet* out) noexcept;

const harken::ContainerProgramViewV3* FindVariableControlNestedContainer(
    const harken::PlayableWorldViewV1& world,
    const harken::PlayableRefV1& ref) noexcept;

const harken::ContainerProgramViewV3* FindVariableControlNestedContainer(
    const harken::PackPlaybackView& world,
    const harken::PlayableRefV1& ref) noexcept;

VnObjectId PlayableWorldProjectId(const harken::PlayableWorldViewV1& world) noexcept;

VnObjectId PlayableWorldProjectId(const harken::PackPlaybackView& world) noexcept;

std::uint64_t VariableControlWorldGeneration(
    const harken::PlayableWorldViewV1& world,
    const harken::PackPartitionLease*) noexcept;

std::uint64_t VariableControlWorldGeneration(
    const harken::PackPlaybackView& world,
    const harken::PackPartitionLease* packLease) noexcept;

void BindVariableControlWorldAuthority(
    harken::Engine& engine,
    harken::EnginePlayableServiceRow& row,
    const harken::PlayableWorldViewV1& world) noexcept;

void BindVariableControlWorldAuthority(
    harken::Engine&,
    harken::EnginePlayableServiceRow& row,
    const harken::PackPlaybackView&) noexcept;

ScheduleMaterializeStatus MaterializeVariableControlDiscreteSchedule(
    const harken::PlayableWorldViewV1& world,
    const harken::ContainerProgramViewV3& program,
    std::uint32_t childStableOrdinal,
    std::uint64_t sampleRate,
    MaterializedScheduleSet* out) noexcept;

ScheduleMaterializeStatus MaterializeVariableControlDiscreteSchedule(
    const harken::PackPlaybackView& world,
    const harken::ContainerProgramViewV3& program,
    std::uint32_t childStableOrdinal,
    std::uint64_t sampleRate,
    MaterializedScheduleSet* out) noexcept;

std::unique_ptr<PreparedScheduleLeaves> AllocatePreparedScheduleLeaves(
    const harken::Engine& engine) noexcept;

bool ResolveVariableControlLeafBinding(harken::Engine& engine,
    const std::vector<harken::EngineFrontierWorkItem>& policies, std::uint32_t policyCount,
    std::uint32_t childPolicy, std::uint64_t onset,
    PreparedVariableControlLeafBinding* out,
    const harken::PackPlaybackView* preparingPack = nullptr) noexcept;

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

harken::PlayableStartStatus PreflightScheduleLeafStarts(
    harken::Engine& engine, const PreparedScheduleLeafStart* leaves,
    std::uint32_t leafCount, std::uint64_t baseStartFrame,
    std::uint32_t leafCapacity = 0, bool useImmediateLane = false) noexcept;

bool ResetImmediateActionPlayScratch(harken::Engine& engine,
    harken::EngineActionPlayScratch* scratch) noexcept;

harken::EngineActionPlayScratch* AcquireFrontierAttempt(
    harken::Engine& engine, harken::EngineFrontierAttemptToken* token = nullptr,
    bool preferHighSlots = false, bool needsContainerState = true) noexcept;

bool BeginCancellingFrontierAttempt(harken::Engine& engine,
    harken::EngineActionPlayScratch& scratch) noexcept;

bool TransferFrontierAttempt(harken::Engine& engine,
    harken::EngineActionPlayScratch& scratch) noexcept;

bool ResolveScheduleChildAttemptOwner(harken::EngineScheduleChildAttemptOwnerContext& context,
    harken::EngineActionPlayScratch** outParent, harken::EngineActionPlayScratch** outChild,
    harken::EnginePlayableServiceRow** outParentService,
    harken::EnginePlayableServiceRow** outEntry) noexcept;

bool ReleaseCancelledFrontierServices(harken::Engine& engine,
    harken::EngineActionPlayScratch& scratch) noexcept;

bool ValidateQueueFutureAttemptOwner(void* opaque) noexcept;

bool CommitQueueFutureAttemptOwner(
    void* opaque, std::uint64_t ticket) noexcept;

bool CancelQueueFutureAttemptOwner(void* opaque) noexcept;

bool PrepareNestedVariableControlInitialResources(
    harken::Engine& engine,
    harken::EngineActionPlayScratch& scratch,
    harken::EnginePlayableServiceRow& parentService,
    harken::PlayableInstanceHandle owner,
    const harken::ContainerProgramViewV3* nestedProgram,
    std::uint64_t worldGeneration,
    harken::BankVersionToken fallbackBank,
    harken::BankVersionToken ownBank = {}) noexcept;

bool ConfigureNestedVariableControlInitialPolicy(
    harken::EnginePlayableServiceRow& service,
    const harken::EnginePlayableServiceRow& propertyRoot,
    harken::EngineActionPlayScratch& scratch, std::uint32_t policyIndex,
    const harken::ContainerProgramViewV3& program, VnEmitterHandle emitter,
    std::uint64_t startFrame, harken::LogicCommitSequence ticket) noexcept;

harken::PlayableStartResult CommitVariableControlInitialStart(
    harken::Engine& engine, harken::EngineActionPlayScratch* scratch,
    harken::LogicCommitSequence provisionalTicket, bool ticketAlreadyIssued) noexcept;

harken::QueueSequenceStepStatus ResolveQueueStep(
    harken::Engine& engine, const harken::ContainerProgramViewV3& program,
    const harken::RandomQueueSeedContext& randomSeed,
    const harken::EffectiveQueueState& current,
    harken::EffectiveQueueState* outNext) noexcept;

bool PrepareFrontierCoordinator(harken::Engine& engine,
    harken::EngineActionPlayScratch& scratch,
    const harken::FrontierOwnerIdentity& owner, std::uint64_t world,
    std::uint64_t fingerprint, std::uint64_t frame, harken::LogicCommitSequence ticket,
    bool immediateLane = false, VnRuntimeFaultCategory* failure = nullptr) noexcept;

bool ResolveNativeEntryPublicIdentity(harken::Engine& engine,
    const harken::EnginePlayableServiceRow& row,
    harken::PlayableInstanceHandle* instance, std::uint64_t* epoch) noexcept;

bool BindPreparedFrontierCoordinator(harken::Engine& engine,
    harken::EngineActionPlayScratch& scratch, std::uint32_t entryEventCount) noexcept;

std::uint64_t HandoffPreparationLimit(const harken::Engine& engine, std::uint64_t start) noexcept;

bool PublishNaturalPlayableCompletion(
    harken::Engine& engine, harken::PlayableInstanceHandle instance,
    std::uint64_t outcomeOrdinal) noexcept;

bool ConsumeNaturalContainerChild(
    harken::Engine& engine, harken::PlayableInstanceHandle parent,
    harken::PlayableInstanceHandle child) noexcept;

std::uint64_t RollingPlayablePublicationFrame(const harken::Engine& engine,
    std::uint64_t observedAudioSequence, std::uint64_t requestedFrame) noexcept;

bool ScheduleSourcePreparationHorizon(harken::Engine& engine, std::uint64_t* horizon) noexcept;

bool ServicePendingScheduleChild(harken::Engine& engine,
    harken::EnginePlayableServiceRow& parent, harken::EngineScheduleAggregateChild& child,
    std::uint64_t* blockingFrame) noexcept;

bool CaptureRetiredQueueSourceProof(const harken::Engine& engine,
    const harken::EnginePlayableServiceRow& row, harken::RetiredQueueSourceProof* proof) noexcept;

bool RestoreDeferredQueueSourceObservation(
    harken::Engine& engine, harken::EnginePlayableServiceRow& row,
    harken::TimelineArmObservation* observation) noexcept;

harken::EngineImmediateEntryAttempt* FindImmediateEntryAttempt(
    harken::Engine& engine, harken::ActionFiringHandle root) noexcept;

bool ReleaseInitialQueueCoordinator(
    harken::Engine& engine,
    harken::EngineImmediateEntryAttempt& attempt) noexcept;

int CommitNativeQueueFutureDecision(harken::Engine& engine, harken::EnginePlayableServiceRow& row,
    harken::EngineQueueFutureFilingLayout& filing, harken::PreparedGroupToken pages) noexcept;

VnResult MapImmediateActionPlayStatus(
    harken::PlayableStartStatus status) noexcept;

harken::PlayableWorldViewV1 ImmediateActionPlayableWorld(
    const ImmediateActionPlan& plan) noexcept;

bool PreparePlayableExecution(
    harken::Engine& engine, harken::EngineActionPlayScratch* scratch,
    harken::PlayableKind kind, const harken::MonitorRequestContext& playbackRequest,
    const harken::MonitorEmitterOrigin& emitterOrigin) noexcept;

bool PrepareSharedPlayablePath(
    harken::Engine& engine, harken::PlayableTreeExecutor& executor,
    harken::PlayableInstanceHandle rootInstance,
    std::uint64_t rootScheduleEpoch,
    const std::array<harken::PlayableRefV1,
                     harken::kSelectionPathNodeCapacity>& containers,
    const std::array<const harken::ContainerProgramViewV3*,
                     harken::kSelectionPathNodeCapacity>& programs,
    const std::array<harken::PlayableKind,
                     harken::kSelectionPathNodeCapacity>& childKinds,
    const std::array<std::uint32_t,
                     harken::kSelectionPathNodeCapacity>& loopLimits,
    std::uint32_t containerCount,
    const std::array<harken::MonitorContentIdentity,
                     harken::kSelectionPathNodeCapacity>& childIdentities) noexcept;

harken::SelectionMemoryStatusV1 PrepareSharedSelectionPlay(
    harken::Engine& engine, const harken::SelectionMemoryKeyV1& key,
    const harken::ContainerProgramViewV3* program,
    std::uint64_t worldSemanticFingerprint, VnObjectId rootStableId,
    std::uint64_t callerSeed, std::uint64_t acceptedPostOrdinal,
    std::uint32_t pathCount, const harken::SelectionPathNodeV1* path,
    std::uint32_t occurrenceOrdinal, std::uint64_t ticket,
    std::uint32_t eventIndex, std::uint64_t executeFrame,
    harken::PreparedSelectionPlayV1* prepared,
    std::uint32_t* selectedChildOrdinal,
    std::uint32_t loopIteration,
    const harken::EngineSelectionPreparation& preparation,
    std::uint32_t operationIndex) noexcept;

bool ValidatePlayableExecution(
    const harken::EngineActionPlayScratch* scratch) noexcept;

bool CancelPlayableExecution(
    harken::Engine& engine, harken::EngineActionPlayScratch* scratch) noexcept;

bool PendingImmediateOffsetsFit(
    const harken::Engine& engine,
    const MaterializedScheduleSet& materialized) noexcept;

QueueRootPlanStatus PrepareContainerMusicQueueRootPlan(harken::Engine& engine,
    const harken::ContainerProgramViewV3& program, const QueueRootPlanRequest& request,
    ContainerPreparationContext* context, harken::EngineActionPlayScratch* scratch,
    std::span<const std::uint32_t> localPrefix, QueueRootPlan* out,
    const harken::EngineScheduleAggregateChild* plannedChild) noexcept;

bool ResolveContainerInitialAdmission(ContainerPreparationContext& context,
    harken::EngineActionPlayScratch& scratch, harken::EnginePlayableServiceRow& resource,
    harken::ParentAudioGroupRef nativeGroup, std::uint16_t nativeMember,
    harken::ParentAudioGroupRef* outGroup, std::uint16_t* outMember, bool* queueRouted) noexcept;

bool BorrowInitialForestReadCut(ContainerPreparationContext& context,
    ScopedActionVariableReadCut& borrowed) noexcept;

bool ResolveScheduleVariableAncestor(harken::Engine& engine,
    const harken::EnginePlayableServiceRow& service, bool* found) noexcept;

bool PrepareVariableInitialNativeForest(ContainerPreparationContext& context,
    harken::EngineActionPlayScratch& scratch) noexcept;

bool PrepareVariableScheduleBranches(ContainerPreparationContext& context,
    harken::EngineActionPlayScratch& scratch,
    const harken::ContainerProgramViewV3& program,
    std::span<const std::uint8_t> dynamic,
    std::span<const std::uint32_t> ordinals,
    std::uint64_t startFrame, std::uint64_t endFrame,
    harken::VariablePlaybackOrder originalOrder, bool haveDiscrete) noexcept;

bool BindVariableScheduleMembers(harken::Engine& engine,
    harken::EngineActionPlayScratch& parent) noexcept;

bool PrepareFollowingNativeQueueMusicTransition(harken::Engine& engine,
    harken::EnginePlayableServiceRow& row, harken::EngineSourceExit& predecessor,
    const harken::ContainerProgramViewV3& program, const harken::PlayableWorldViewV1& world,
    harken::EnginePlayableServiceRow& source) noexcept;

QueueContinuationPrepareStatus PrepareQueueScheduleSuccessor(
    harken::Engine& engine, const harken::PlayableWorldViewV1& world,
    const harken::ContainerProgramViewV3& program,
    harken::EnginePlayableServiceRow& parent, harken::EngineActionPlayScratch& scratch,
    harken::LogicCommitCoordinator::PreparedIssue& issue,
    const harken::ContainerChildProgramViewV2& child,
    const harken::EffectiveQueueState& current, const harken::EffectiveQueueState& next,
    harken::QueueSequenceStepStatus afterNextStatus, const harken::QueueExecutionOrderV1& order,
    std::uint64_t resetIntent, std::span<const std::uint32_t> selectedOrdinals,
    std::span<const harken::SelectionPathNodeV1> selectedPath,
    const harken::TimelineEventPayload* targetFade, bool fromEntry,
    OrdinaryRetirementReservation* retiring, bool staged) noexcept;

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

} // namespace harken_api
