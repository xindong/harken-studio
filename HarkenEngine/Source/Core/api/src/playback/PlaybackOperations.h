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

QueueRootPlanStatus PrepareSharedQueueRootPlan(
    harken::Engine& engine, const harken::ContainerProgramViewV3& program,
    const QueueRootPlanRequest& request, QueueRootPlan* out) noexcept;

bool ResolveSharedContainerChild(
    const harken::PlayableExecutionAuthority& authority,
    const harken::ContainerProgramViewV3& program, std::uint32_t childOrdinal,
    const harken::ContainerChildProgramViewV2** childOut,
    harken::PlayableRefV1* canonicalChild = nullptr) noexcept;

bool CancelPreparedOccurrenceOwner(void* opaque) noexcept;

bool ValidatePreparedCompositeOwner(void* opaque) noexcept;

bool CommitPreparedCompositeOwner(void* opaque,
                                  std::uint64_t) noexcept;

bool CancelPreparedCompositeOwner(void* opaque) noexcept;

bool ValidatePreparedTimelineVoiceOwner(void* opaque) noexcept;

bool CommitPreparedTimelineVoiceOwner(void* opaque,
                                      std::uint64_t sequence) noexcept;

bool CancelPreparedTimelineVoiceOwner(void* opaque) noexcept;

bool ValidateFrontierQueueCurrentOwner(void* opaque) noexcept;

bool CommitFrontierQueueCurrentOwner(void* opaque, std::uint64_t ticket) noexcept;

bool CancelFrontierQueueBindings(void* opaque) noexcept;

bool ValidateFrontierQueueBindings(void* opaque) noexcept;

bool CommitFrontierQueueBindings(void* opaque, std::uint64_t) noexcept;

bool CancelFrontierQueueCurrentOwner(void* opaque) noexcept;

bool HasMusicScheduleAncestor(harken::Engine& engine, const harken::EnginePlayableServiceRow& row) noexcept;

bool CollectVariableScheduleInitialArms(harken::Engine& engine,
    harken::EngineActionPlayScratch& parent) noexcept;

harken::EngineActionPlayScratch* ScheduleSourceNativeForestOwner(harken::Engine& engine,
    const harken::EngineActionPlayScratch& scratch) noexcept;

harken::EngineActionPlayScratch* InitialNativePlacementOwner(harken::Engine& engine,
    const harken::EngineActionPlayScratch& scratch) noexcept;

bool ResolveInitialSourceAdmission(harken::Engine& engine,
    harken::EngineActionPlayScratch& scratch, harken::EnginePlayableServiceRow& resource,
    harken::ParentAudioGroupRef* group, std::uint16_t* member, bool* routed) noexcept;

bool ValidatePreparedDirectSelectionOwner(void* opaque) noexcept;

bool CommitPreparedDirectSelectionOwner(void* opaque, std::uint64_t) noexcept;

bool CancelPreparedDirectSelectionOwner(void* opaque) noexcept;

bool ValidatePreparedDirectExposureOwner(void* opaque) noexcept;

bool CommitPreparedDirectExposureOwner(void* opaque, std::uint64_t) noexcept;

bool CancelPreparedDirectExposureOwner(void* opaque) noexcept;

harken::EngineActionPlayScratch* ResolveSelectionProducer(harken::Engine& engine,
    harken::EngineActionPlayScratch& scratch) noexcept;

bool AdmitCommandBatch(const harken::Engine& engine, std::uint32_t count);

bool AtomicBatchFitsCapacities(const harken::Engine& engine,
                               std::uint32_t count);

bool PrepareVoiceCommandBatch(harken::Engine& engine,
    harken::CommandQueue::BatchReservation* reservation,
    std::span<const harken::CommandRecord> commands,
    harken::CommandQueue::PreparedBatchDispositionReceipt* disposition = nullptr,
    bool prepareActivity = true) noexcept;

void PublishVoiceCommandBatch(harken::Engine& engine,
    harken::CommandQueue::BatchReservation* reservation,
    std::span<const harken::CommandRecord> commands) noexcept;

void PublishMonitorInitialSelections(harken::Engine& engine,
    harken::EngineActionPlayScratch& scratch, bool initial = true) noexcept;

void CaptureQueueProgramMember(harken::Engine& engine, harken::EnginePlayableMemberRecord& member,
    harken::CapturedTimelineVoiceInstall voice, const harken::PlayableRefV1& leaf,
    const TimelineVoiceInstallResult& installed, std::uint64_t startFrame,
    harken::OccurrenceToken occurrence) noexcept;

harken::PlayableStartStatus CaptureTimelineVoiceInstall(
    const harken::TimelineVoiceInstallInput& input,
    harken::CapturedTimelineVoiceInstall* out, bool preparedBacking = false) noexcept;

harken::PlayableStartStatus CaptureTimelineVoiceInstall(
    const harken::TimelineVoiceInstallDesc& source,
    harken::CapturedTimelineVoiceInstall* out, bool preparedBacking = false) noexcept;

harken::PlayableStartStatus CaptureTimelineVoiceInstall(
    const harken::CapturedTimelineVoiceInstall& source,
    harken::CapturedTimelineVoiceInstall* out, bool preparedBacking = false) noexcept;

VnResult TimelineVoiceStartCommandBudget(
    const harken::TimelineVoiceInstallInput& input, std::uint32_t* out) noexcept;

VnResult TimelineVoiceStartCommandBudget(
    const harken::TimelineVoiceInstallDesc& install, std::uint32_t* out) noexcept;

bool InitialSourceInputEligible(const harken::TimelineVoiceInstallInput& input) noexcept;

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

std::uint32_t FindAuthoredStopOperation(
    harken::Engine& engine, harken::PlayableInstanceHandle root) noexcept;

harken::EngineQueueProgramBank* ReserveQueueProgramBank(harken::Engine& engine) noexcept;

harken::EngineQueueProgramBank* ReserveQueueProgramBank(harken::Engine& engine,
    harken::QueueScheduleShape shape) noexcept;

harken::ProgramView* FreezeQueueProgram(
    harken::Engine& engine, harken::EngineQueueProgramBank& bank, harken::ProgramView& source) noexcept;

bool FreezeQueueAggregate(harken::EngineQueueProgramBank& bank, harken::ProgramView& mirror,
                          std::uint32_t first, std::uint32_t count) noexcept;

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

harken::EnginePlayableServiceReference PlayableServiceReference(
    const harken::EnginePlayableServiceRow& row) noexcept;

harken::EnginePlayableServiceRow* PrepareFrontierPathService(
    harken::Engine& engine, harken::EngineActionPlayScratch& scratch,
    harken::EnginePlayableServiceRow& parent, harken::PlayableInstanceHandle owner,
    std::uint64_t epoch, const harken::ContainerProgramViewV3& program) noexcept;

void SetPendingImmediateEntryWork(harken::Engine& engine,
    const harken::EnginePlayableServiceRow& row, bool pending) noexcept;

bool PrepareFrontierQueueMode(harken::Engine& engine, harken::EngineActionPlayScratch& scratch,
    harken::EnginePlayableServiceRow& service, const harken::ContainerProgramViewV3& program,
    const harken::EffectiveQueueState& initial, const harken::EffectiveQueueState& resetInitial,
    const harken::EffectiveQueueState& next,
    const harken::RandomQueueSeedContext& seed, bool hasSuccessor,
    QueueActionInitialization action = {}) noexcept;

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

bool BindSinglePlayableProgram(harken::Engine& engine, harken::EnginePlayableServiceRow& row,
    harken::EngineQueueProgramBank& bank, std::uint32_t index) noexcept;

bool FreezeInitialQueuePrograms(harken::Engine& engine, harken::EnginePlayableServiceRow& row) noexcept;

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

const harken::ContainerChildProgramViewV2* FindQueueChild(
    const harken::ContainerProgramViewV3& program,
    std::uint32_t stableChildOrdinal) noexcept;

harken::TrackProgramHandleV1 FindTrackSchedule(
    const harken::PlayableWorldViewV1& world,
    const harken::PlayableRefV1& root) noexcept;

harken::SegmentProgramHandleV1 FindSegmentSchedule(
    const harken::PlayableWorldViewV1& world,
    const harken::PlayableRefV1& root) noexcept;

harken::TrackProgramHandleV1 FindTrackSchedule(
    const harken::PackPlaybackView& world,
    const harken::PlayableRefV1& root) noexcept;

harken::SegmentProgramHandleV1 FindSegmentSchedule(
    const harken::PackPlaybackView& world,
    const harken::PlayableRefV1& root) noexcept;

void RecordZeroWorkCompletion(MaterializedScheduleCompletion* out,
                              std::uint64_t completionOffsetFrames) noexcept;

void LimitInitialScheduleToClipEnd(MaterializedScheduleSet& schedule,
    std::uint64_t endOffset) noexcept;

bool ResolveZeroWorkCompletionFrame(
    const MaterializedScheduleCompletion& materialized, std::uint64_t baseStartFrame,
    std::uint64_t* out) noexcept;

harken::NaturalClipStartStatus BoundScheduleToNaturalClip(
    harken::Engine& engine, const harken::EnginePlayableServiceRow& service,
    std::uint64_t baseStartFrame, MaterializedScheduleSet& schedule,
    const harken::EngineActionPlayScratch* privateScheduleOwner = nullptr) noexcept;

void RefreshVariableControlZeroWorkCompletion(
    harken::EnginePlayableServiceRow& row) noexcept;

bool SameScheduleKey(const harken::TrackSegmentScheduleKeyV1& key,
                     const harken::PlayableRefV1& playable,
                     std::uint64_t fingerprint) noexcept;

bool ResolveScheduleFingerprint(
    const harken::PlayableWorldViewV1& world,
    const harken::PlayableRefV1& playable,
    std::uint64_t* out) noexcept;

bool ResolveScheduleFingerprint(
    const harken::PackPlaybackView& world,
    const harken::PlayableRefV1& playable,
    std::uint64_t* out) noexcept;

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

ScheduleMaterializeStatus MaterializeContainerChildSchedule(
    const harken::PlayableWorldViewV1& world,
    const harken::ContainerProgramViewV3& program,
    std::uint32_t childStableOrdinal, std::uint64_t sampleRate,
    MaterializedScheduleSet* out) noexcept;

ScheduleMaterializeStatus MaterializeContainerChildSchedule(
    const harken::PackPlaybackView& world,
    const harken::ContainerProgramViewV3& program,
    std::uint32_t childStableOrdinal, std::uint64_t sampleRate,
    std::uint32_t maxKnownScheduleLeaves,
    std::uint32_t maxTrackSegmentScheduleDepth,
    MaterializedScheduleSet* out) noexcept;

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

harken::PlayableStartStatus BuildScheduleLeafStart(
    harken::Engine& engine, const harken::PlayableWorldViewV1& world,
    const harken::PlayableRefV1& root,
    const MaterializedScheduleLeaf& materialized,
    PreparedScheduleLeafStart* out, bool allowRegisteredStream = false,
    harken::CapturedTimelineVoiceInstall* preparedCapture = nullptr) noexcept;

harken::PlayableStartStatus BuildScheduleLeafStart(
    harken::Engine& engine, const harken::PackPlaybackView& world,
    const harken::PlayableRefV1& root,
    const MaterializedScheduleLeaf& materialized,
    const harken::PackPartitionLease& packLease,
    PreparedScheduleLeafStart* out, bool allowRegisteredStream = false,
    harken::CapturedTimelineVoiceInstall* preparedCapture = nullptr) noexcept;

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

harken::PlayableStartStatus BuildScheduleLeafStart(
    harken::Engine& engine,
    const harken::PlayableWorldViewV1& world,
    const harken::PlayableRefV1& root,
    const MaterializedScheduleLeaf& materialized,
    PreparedScheduleLeafStart* out, bool allowRegisteredStream,
    harken::CapturedTimelineVoiceInstall* preparedCapture) noexcept;

harken::PlayableStartStatus BuildScheduleLeafStart(
    harken::Engine& engine,
    const harken::PackPlaybackView& world,
    const harken::PlayableRefV1& root,
    const MaterializedScheduleLeaf& materialized,
    const harken::PackPartitionLease& packLease,
    PreparedScheduleLeafStart* out, bool allowRegisteredStream,
    harken::CapturedTimelineVoiceInstall* preparedCapture) noexcept;

harken::PlayableStartStatus PreflightScheduleLeafStarts(
    harken::Engine& engine, const PreparedScheduleLeafStart* leaves,
    std::uint32_t leafCount, std::uint64_t baseStartFrame,
    std::uint32_t leafCapacity = 0, bool useImmediateLane = false) noexcept;

harken::EngineActionPlayScratch* AcquireFrontierAttempt(
    harken::Engine& engine, harken::EngineFrontierAttemptToken* token = nullptr,
    bool preferHighSlots = false, bool needsContainerState = true) noexcept;

bool TransferFrontierAttempt(harken::Engine& engine,
    harken::EngineActionPlayScratch& scratch) noexcept;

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

std::uint64_t QueueEarliestContinuationFrame(
    const harken::Engine& engine) noexcept;

std::uint64_t HandoffPreparationLimit(const harken::Engine& engine, std::uint64_t start) noexcept;

bool PublishNaturalPlayableCompletion(
    harken::Engine& engine, harken::PlayableInstanceHandle instance,
    std::uint64_t outcomeOrdinal) noexcept;

bool ConsumeNaturalContainerChild(
    harken::Engine& engine, harken::PlayableInstanceHandle parent,
    harken::PlayableInstanceHandle child) noexcept;

bool ScheduleSourcePreparationHorizon(harken::Engine& engine, std::uint64_t* horizon) noexcept;

bool ServicePendingScheduleChild(harken::Engine& engine,
    harken::EnginePlayableServiceRow& parent, harken::EngineScheduleAggregateChild& child,
    std::uint64_t* blockingFrame) noexcept;

const harken::ContainerProgramViewV3* ResolveVariableControlProgram(
    harken::Engine& engine,
    const harken::EnginePlayableServiceRow& row) noexcept;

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

QueueRootPlanStatus PrepareContainerMusicQueueRootPlan(harken::Engine& engine,
    const harken::ContainerProgramViewV3& program, const QueueRootPlanRequest& request,
    ContainerPreparationContext* context, harken::EngineActionPlayScratch* scratch,
    std::span<const std::uint32_t> localPrefix, QueueRootPlan* out,
    const harken::EngineScheduleAggregateChild* plannedChild) noexcept;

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

} // namespace harken_api
