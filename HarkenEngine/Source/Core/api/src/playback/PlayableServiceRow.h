#pragma once

#include "../EnginePendingSelectionBatch.h"
#include "../EngineQueueScheduleStorage.h"
#include "../PackLogicStore.h"
#include "../PlayableRuntime.h"
#include "../PreparedSingleCurrentOriginBundle.h"
#include "../TopologySlotPlan.h"
#include "../schedule/ScheduleState.h"
#include "ExecutionAuthority.h"
#include "InstanceStorage.h"
#include "ServiceStorage.h"
#include "harken/core/ActionFiringTable.h"
#include "harken/core/CapturedTimelineVoiceInstall.h"
#include "harken/core/CommandQueue.h"
#include "harken/core/CompositeCompletionOwnerPool.h"
#include "harken/core/ContainerPlaybackTable.h"
#include "harken/core/CurrentSelection.h"
#include "harken/core/DecisionTable.h"
#include "harken/core/EngineConfig.h"
#include "harken/core/ImmediateActionLane.h"
#include "harken/core/LogicAllocCheckpoint.h"
#include "harken/core/MonitorRequest.h"
#include "harken/core/OccurrenceStatePool.h"
#include "harken/core/OriginalImmediateLaneConditionalProjection.h"
#include "harken/core/PackComposition.h"
#include "harken/core/PlayableInstanceTable.h"
#include "harken/core/PlayablePropertyCut.h"
#include "harken/core/PrivateSelectedQueueFutureCalendar.h"
#include "harken/core/ProgramGenerationRegistry.h"
#include "harken/core/QueueRuntime.h"
#include "harken/core/ScheduledTransactionPool.h"
#include "harken/core/TimelineArmTable.h"
#include "harken/core/TimelinePlanner.h"
#include "harken/core/TransitionInstancePool.h"
#include "harken/core/VariableControlRuntime.h"
#include "harken/core/VoiceLedger.h"
#include "harken/media/StreamManager.h"
#include "harken/param/BindingTable.h"
#include "harken/param/MeterProbe.h"
#include "harken/param/VariableService.h"
#include "harken/render/EffectPool.h"
#include "harken/render/MixerLoop.h"
#include "harken/render/OriginalSourceSubmission.h"
#include "harken/render/VoicePool.h"
#include "harken/render/VoiceTimelineSink.h"

namespace harken {
// Control-side ownership ends as soon as every arm on this boundary
// publishes or cancels. Identity includes the invocation, not just the slot.
struct EngineFixedSoundStart {
    std::vector<EnginePlayableServiceReference> members;
    std::vector<TimelineArmToken> arms;
    std::uint64_t waitingSequence = UINT64_MAX;
    PlayableControlReason failure = PlayableControlReason::None;
};

struct EnginePlayableServiceRow {
    using UnpublishedVariableGroupCancellation =
        EngineServiceFeatureArrays::UnpublishedVariableGroupCancellation;
    // Keep common lifecycle observations together, ahead of container-specific state.
    EnginePlayableServiceToken identity{};
    EnginePlayablePartitionToken partition{};
    PlayableInstanceHandle ownerInstance = 0;
    PlayableInstanceHandle rootInstance = 0;
    TimelineArmToken arm{};
    EnginePlayableStartPhase phase = EnginePlayableStartPhase::Free;
    PlayableControlLifecycle controlLifecycle = PlayableControlLifecycle::Preparing;
    PlayableControlReason controlReason = PlayableControlReason::None;
    std::uint8_t pendingCancellationIntent = 0;
    bool partitionRetiring = false;
    bool pendingImmediateEntry = false;
    bool pendingDirectStartBinding = false;
    std::vector<std::unique_ptr<EngineSourceStartLane>> sourceStartLanes;
private:
    std::unique_ptr<EngineServiceFeatureArrays> featureArrays_;
public:
    VnVoiceHandle renderHandle = 0;
    std::uint64_t lastAppliedBlockSequence = 0;
    PlayableRefV1 root{};
    PlayableRefV1 leaf{};
    VariableControlInstanceToken variableControlInstance{};
    std::uint32_t scheduleStorageBase = 0;
    std::uint32_t scheduleLeafCount = 0;
    std::vector<EngineMemberProgramToken> memberPrograms;
    std::vector<EnginePlayableMemberToken> members;
    std::unique_ptr<EngineScheduleAggregateState> scheduleAggregate;
    EngineScheduleSourceCohort* scheduleSourceCohort = nullptr;
    EngineScheduleCohortSource* scheduleCohortSource = nullptr;
    EnginePlayableServiceReference sourceCohortFailureOwner{};
    EnginePlayableServiceReference scheduleSourceSyncOwner{};
    std::unique_ptr<EngineScheduleAggregateChild> scheduleTerminalChild;
    std::unique_ptr<EngineOrdinaryChildHandoff> ordinaryChildHandoff;
    std::unique_ptr<std::vector<EngineScheduleAggregateChild>> scheduleVariableChildren;
    std::uint32_t memberRelationHead = UINT32_MAX;
    std::uint32_t memberRelationCount = 0;
    std::uint32_t childLiveCount = 0;
    std::uint32_t childAudibleRetiringCount = 0;
    std::uint32_t pendingFutureCount = 0;
    bool pendingImmediateRetry = false;
    bool pendingFixedSoundPrebuffer = false;
    std::shared_ptr<EngineFixedSoundStart> fixedSoundStart;
    std::uint64_t pendingDirectEntryFrame = 0;
    bool zeroWorkMarker = false;
    bool hasZeroWorkCompletion = false;
    bool variableControlDeferredCancellation = false;
    bool queueMode = false;
    bool queueTimingPending = false;
    bool ordinaryLifecycleOwned = false;
    bool selectionCommitted = false;
    bool terminalObserved = false;
    FrontierEntryReceiptRef frontierEntry{};
    FrontierEntryReceiptRef frontierLifetimeEntry{};
    DecisionFuturePin frontierLifetimePin{};
    std::unique_ptr<EngineNativeEntryDependency> nativeEntryDependency;
    EnginePlayableServiceReference frontierChildService{};
    ArmGroupToken frontierCoordinatorGroup{};
    AcceptedQueueSignalAdvanceV1 frontierAcceptedSignal{};
    TimelineArmReaderPin frontierArmPin{};
    EnginePlayableServiceReference parentService{};
    std::uint32_t parentChildOrdinal = 0;
    std::uint64_t ownerEpoch = 0;
    bool quarantined = false;
    EnginePlayableStartRow* invocation = nullptr;
    std::uint64_t invocationGeneration = 0;
    std::uint32_t privateVariableControlRollbackSlot = UINT32_MAX;
    std::uint64_t privateVariableControlRollbackGeneration = 0;
    std::uint32_t publishedDeferredStoppingSlot = UINT32_MAX;
    std::uint64_t publishedDeferredStoppingGeneration = 0;
    std::uint32_t privateOrdinaryDeferredRollbackSlot = UINT32_MAX;
    std::uint64_t privateOrdinaryDeferredRollbackGeneration = 0;
    PlayableInstanceHandle activeLeafInstance = 0;
    bool actionPrepared = false;
    LogicCommitSequence ticket = 0;
    CommittedTransactionRef ordinaryStartTransaction{};
    // A frozen Start can outlive the Stop command, but never its service row.
    std::atomic<ProgramGeneration> cancelledStartGeneration{0};
    bool ordinaryStartPageRemoved = false;
    bool ordinaryStartCancelFault = false;
    bool playableNotificationDone = false;
    bool ordinaryStartCancelProof = false;
    EnginePlayableServiceToken ordinaryStartProofService{};
    EnginePlayablePartitionToken ordinaryStartProofPartition{};
    std::uint64_t ordinaryStartProofInvocationGeneration = 0;
    TimelineArmToken ordinaryStartProofArm{};
    TimelineTransactionProgramRef ordinaryStartProofProgram{};
    std::uint64_t startFrame = 0;
    ImmediateLaneTimeDomain pendingImmediateTimeDomain =
        ImmediateLaneTimeDomain::RelativeToAnchor;
    std::uint64_t pendingImmediateFixedEntryFrame = 0;
    ImmediateLaneHandle immediateLane{};
    EnginePlainInitialRetryRetirement plainInitialRetryRetirement{};
    struct PrivateImmediateEntryReceiver {
        ImmediateLaneHandle lane{};
        ActionFiringHandle root = 0;
        std::uint32_t ordinal = UINT32_MAX;
        FrontierEntryReceiptRef entry{};
        EnginePlayableServiceToken service{};
        EnginePlayablePartitionToken partition{};
        std::uint64_t invocationGeneration = 0;
        std::vector<ImmediateLanePrivateEntryResultCell> results;
        ImmediateLanePrivateEntryResultView shape{};
        ImmediateLanePrivateEntryResultView terminal{};
        bool stopAccepted = false;
        bool projectionReceived = false;
        bool commonPinsRetired = false;
        bool Valid() const noexcept {
            return lane.Valid() && root != 0 && ordinal != UINT32_MAX && entry.Valid() &&
                service.Valid() && partition.Valid() && invocationGeneration != 0;
        }
    } privateImmediateEntry{};
    bool pendingImmediateRetryStopIssued = false;
private:
    friend struct Engine;
    bool cohortLinked_ = false;
    ActionFiringHandle pendingImmediateCohortRoot_ = 0;
    std::uint32_t cohortPrevious_ = UINT32_MAX;
    std::uint32_t cohortNext_ = UINT32_MAX;
public:
    ActionFiringHandle PendingImmediateCohortRoot() const noexcept {
        return pendingImmediateCohortRoot_;
    }
    // A nested Post owns its Play step, but shares the outer Post's lane.
    bool BelongsToImmediateCohort(ActionFiringHandle firing) const noexcept {
        return InvocationValid() && Invocation().actionFiring != 0 &&
            firing != 0 && pendingImmediateCohortRoot_ == firing;
    }
    std::uint64_t zeroWorkCompletionFrame = 0;
    EngineServiceArrayView<SelectionDeltaRefV1, kSelectionPathNodeCapacity> selectionDeltas{};
    EngineServiceArrayView<std::uint32_t, kSelectionPathNodeCapacity> selectedChildOrdinals{};
    std::uint32_t selectionCount = 0;
    std::unique_ptr<EnginePendingSelectionBatch> onsetSelection;
    std::uint32_t selectionDeltaCount = 0;
    SelectionSeedProbeCopyV1 selectionSeedProbe{};
    std::uint64_t variableControlAcceptedEpoch = 0;
    DecisionToken variableControlDiscreteDecision{};
    LogicCommitSequence variableControlDiscreteTicket = 0;
    BankVersionToken variableControlDiscreteBank{};
    ArmGroupToken variableControlDiscreteArmGroup{};
    PreparedGroupToken variableControlDiscretePages{};
    bool variableControlDiscreteDecisionCommitted = false;
    bool variableControlDiscreteCleanupStarted = false;
    DecisionToken variableControlContinuousDecision{};
    LogicCommitSequence variableControlContinuousTicket = 0;
    BankVersionToken variableControlContinuousBank{};
    ArmGroupToken variableControlContinuousArmGroup{};
    PreparedGroupToken variableControlContinuousPages{};
    bool variableControlContinuousDecisionCommitted = false;
    bool variableControlContinuousCleanupStarted = false;
    std::uint32_t variableControlDiscreteMemberCount = 0;
    std::uint32_t variableControlInitialDiscreteMemberCount = 0;
    std::uint32_t variableControlDiscreteCurrentChildOrdinal = 0;
    EngineVariableInitialArms variableControlInitialArms;
    // One child instance per published VariableControl member.  The root
    // remains the owner of the VariableControl decision state; these handles
    // own the playable voice/schedule lifetime and are retired with the tree.
    EngineServiceArrayView<PlayableInstanceHandle, kMaxKnownScheduleLeaves + 64u> variableControlChildInstances{};
    EngineServiceArrayView<PlayableKind, kMaxKnownScheduleLeaves + 64u> variableControlChildKinds{};
    EngineServiceArrayView<std::uint64_t, kMaxKnownScheduleLeaves + 64u> variableControlChildEpochs{};
    // Nested child handles remain indexed after the top-level row members so
    // lifecycle cleanup and diagnostics can enumerate the full subtree.
    std::uint32_t variableControlNestedChildCount = 0;
    bool variableControlIndependentFrontier = false;
    // Internal owners for nested VariableControl containers. These tokens are
    // intentionally private to the start row and are released with its tree.
    std::vector<EngineVariableTreeStorage::Controller> variableControlControllers;
    std::uint32_t variableControlNestedVariableControlCount = 0;
    std::vector<EngineVariableTreeStorage::Instance> variableControlContainers;
    std::uint32_t variableControlNestedContainerCount = 0;
    EngineServiceArrayView<PlayableInstanceHandle, kMaxKnownScheduleLeaves> variableControlLeafInstances{};
    EngineServiceArrayView<std::uint64_t, kMaxKnownScheduleLeaves> variableControlLeafEpochs{};
    // The nested Queue owns its cursor and occurrences on the exact
    // Container instance that represents the Queue program. This is not
    // necessarily the first nested Container in a deep VariableControl path.
    std::uint32_t variableControlNestedQueueOwnerIndex = UINT32_MAX;
    PlayableInstanceHandle variableControlNestedQueueOwnerInstance = 0;
    std::uint64_t variableControlNestedQueueOwnerEpoch = 0;
    PlayableInstanceHandle variableControlNestedQueueSuccessorInstance = 0;
    std::uint64_t variableControlNestedQueueSuccessorEpoch = 0;
    std::uint32_t variableControlNestedQueueSuccessorOrdinal = 0;
    std::uint32_t variableControlChildCount = 0;
    std::uint32_t variableControlContinuousMemberOffset = 0;
    std::uint32_t variableControlDiscreteTransitionOffset = 0;
    std::uint32_t variableControlContinuousMemberCount = 0;
    std::uint32_t variableControlInitialContinuousMemberCount = 0;
    bool variableControlWorldUsesCurrentAuthority = false;
    VnEmitterHandle variableControlEmitter = 0;
    std::uint64_t variableControlDiscreteNextEvaluationFrame = 0;
    std::uint64_t variableControlDiscreteZeroWorkCompletionFrame = 0;
    bool variableControlDiscreteHasZeroWorkCompletion = false;
    std::uint64_t variableControlContinuousZeroWorkCompletionFrame = 0;
    bool variableControlContinuousHasZeroWorkCompletion = false;
    EngineServiceArrayView<std::uint32_t, 64> variableControlContinuousLogicalOrdinals{};
    EngineServiceArrayView<std::uint64_t, 64> variableControlContinuousLogicalCompletionFrames{};
    EngineServiceArrayView<bool, 64> variableControlContinuousLogicalCompleted{};
    std::uint32_t variableControlContinuousLogicalCount = 0;
    std::uint32_t variableControlChildWeightCount = 0;
    bool variableControlDiscreteRetargetHasZeroWorkCompletion = false;
    bool variableControlDiscreteRetargetPrepared = false;
    bool variableControlDiscreteRetargetDecisionCommitted = false;
    bool variableControlDiscreteRetargetApplied = false;
    bool variableControlDiscreteRetargetCleanupStarted = false;
    bool variableControlDiscreteRetargetSourceExited = false;
    bool variableControlDiscreteRetargetEntering = false;
    bool variableControlDiscreteRetargetReplacement = false;
    bool variableControlDiscreteRetargetSuperseded = false;
    bool variableControlDiscreteDeferredSupersede = false;
    bool variableControlDiscreteSilent = false;
    bool variableControlRetargetHasZeroWorkCompletion = false;
    using VariableControlRetargetMember = EngineVariableServicePayload::VariableControlRetargetMember;
    // Delayed members can have a different envelope onset from their controlling child.
    bool variableControlRetargetPrepared = false;
    bool variableControlRetargetDecisionCommitted = false;
    bool variableControlRetargetApplied = false;
    bool variableControlRetargetCleanupStarted = false;
    bool variableControlRetargetExitsIssued = false;
    bool variableControlRetargetMembershipFinalized = false;
    bool variableControlMembershipExitObserved = false;
    bool variableControlRetargetSuperseded = false;
    bool variableControlDeferredSupersede = false;
    ScheduleGroupSliceIdentity variableControlDeferredCancellationSlice{};
    std::uint32_t variableControlDeferredCancellationReasonBit = 0;
    HARKEN_MONITOR_FIELD MonitorControlCause pendingControlCause{};
    PlayableInstanceHandle pendingControlTarget = 0;
    std::uint64_t pendingControlTargetEpoch = 0;
    std::uint32_t pendingCancellationFadeMs = 0;
    bool pendingRegisteredStopCapture = false;
    bool queueWorldUsesCurrentAuthority = false;
    bool queueResumePosition = false;
    QueueInstanceToken queueInstance{};
    QueueInstanceToken queueParentInstance{};
    bool queueParentRandomSeedValid = false;
    bool queueParentResumePosition = false;
    bool queueNestedParentPending = false;
    bool queueRandomSeedValid = false;
    DecisionToken initialQueueEntryDecision{};
    DecisionToken queueSuccessorDecision{};
    DecisionToken queueArrivalDecision{};
    bool queueCompositeMirrorsCleared = false;
    bool queueCurrentProgramBorrowed = false;

    void ClearQueueSourcePrograms() noexcept {
        if (!HasFeatureArrays()) return;
        auto& views = QueueRuntimeViews();
        views.queueSourcePayloads = {};
        views.queueSourceEvents = {};
        views.queueSourceRuntimePrograms = {};
        views.queueSourceSchedules = {};
        views.queueSourceRuntimeProgram = {};
        QueueFiling().queueSourceSchedule = {};
    }
    bool queueArrivalUsesSuccessorStorage = false;
    bool queueTimingFinalized = false;
    bool queueFirstContinuationLane = false;
    std::uint64_t queueInitialCohortEntryFrame = 0;
    bool queueContinuationPrepared = false;
    bool queueArrivalCleanupStarted = false;
    bool queueArrivalDecisionCancelled = false;
    bool queueSuccessorArmTombstoned = false;
    bool queueNaturalEnd = false;
    bool queueSignalOnlyNoOverlap = false;
    bool queueDeferredNeedsFullPreparation = false;
    PlayableExecutionAuthorityKind containerLoopAuthorityKind =
        PlayableExecutionAuthorityKind::FrozenWorld;
    OccurrenceToken containerLoopOccurrence{};
    CompositeCompletionOwnerToken containerLoopCompositeOwner{};
    bool containerLoopOwnsScheduleResources = false;
    bool ordinaryFinalSourceTransferred = false;
    EngineServiceArrayView<PlayableInstanceHandle, kSelectionPathNodeCapacity> containerInstances{};
    std::uint32_t containerInstanceCount = 0;
    EngineServiceArrayView<SelectionPathNodeV1, kSelectionPathNodeCapacity> selectionPath{};
    std::uint32_t containerLoopIteration = 0;
    bool queueFinalSourceTombstoned = false;
    bool queueAbortRequested = false;
    bool queueCleanupStarted = false;
    bool usesCapturedVoice = false;
    bool usesCapturedScheduleVoices = false;
    CapturedTimelineVoiceInstall capturedVoice{};
    std::vector<CapturedTimelineVoiceInstall> capturedScheduleVoices{};
    TimelineEventPayload payload{};
    TimelineProgramView runtimeProgram{};
    EventTemplate event{};
    ProgramView schedule{};
    VoiceReleaseObserver releaseObserver{};
    HARKEN_MONITOR_FIELD EngineMonitorSelection monitorSelection{};
    std::uint32_t prepareCount = 0;

    bool InvocationValid() const noexcept {
        return invocation != nullptr && invocationGeneration != 0 &&
            invocation->serviceCount != 0 &&
            invocation->generation == invocationGeneration;
    }
    // This invocation has exactly one service and cannot own descendants.
    bool IsStandaloneSound() const noexcept {
        return root.kind == PlayableKindV1::Sound && !parentService.Valid() &&
            rootInstance != 0 && ownerInstance == rootInstance && InvocationValid() &&
            invocation->serviceCount == 1 && invocation->rootService == identity &&
            !invocation->variableControlOuterRootInstance && !invocation->schedulePublicRoot;
    }
    EnginePlayableStartRow& Invocation() noexcept {
        assert(InvocationValid());
        return *invocation;
    }
    const EnginePlayableStartRow& Invocation() const noexcept {
        assert(InvocationValid());
        return *invocation;
    }

    EngineVariableServicePayload& VariablePayload() noexcept {
        assert(featureArrays_ != nullptr);
        return featureArrays_->variablePayload;
    }
    const EngineVariableServicePayload& VariablePayload() const noexcept {
        assert(featureArrays_ != nullptr);
        return featureArrays_->variablePayload;
    }
    EngineQueueServicePayload& QueuePayload() noexcept {
        assert(featureArrays_ != nullptr);
        return featureArrays_->queuePayload;
    }
    const EngineQueueServicePayload& QueuePayload() const noexcept {
        assert(featureArrays_ != nullptr);
        return featureArrays_->queuePayload;
    }
    bool HasFixedQueueStart() const noexcept {
        return queueMode && !sourceStartLanes.empty() && !sourceStartLanes.front()->sourceArm.Valid();
    }
    bool HasFeatureArrays() const noexcept { return featureArrays_ != nullptr; }
    EngineQueueRuntimeViews& QueueRuntimeViews() noexcept {
        assert(featureArrays_ != nullptr);
        return featureArrays_->queueRuntimeViews;
    }
    const EngineQueueRuntimeViews& QueueRuntimeViews() const noexcept {
        assert(featureArrays_ != nullptr);
        return featureArrays_->queueRuntimeViews;
    }
    EnginePreparedLoopSound& PreparedLoopSound() noexcept {
        assert(featureArrays_ != nullptr);
        return featureArrays_->preparedLoopSound;
    }
    const EnginePreparedLoopSound& PreparedLoopSound() const noexcept {
        assert(featureArrays_ != nullptr);
        return featureArrays_->preparedLoopSound;
    }
    EngineQueueFutureFilingLayout& QueueFiling() noexcept {
        assert(featureArrays_ != nullptr);
        return featureArrays_->queueFiling;
    }
    const EngineQueueFutureFilingLayout& QueueFiling() const noexcept {
        assert(featureArrays_ != nullptr);
        return featureArrays_->queueFiling;
    }
    PlayableRefV1& VariableControlPropertyRoot() noexcept {
        assert(featureArrays_ != nullptr);
        return featureArrays_->variableControlPropertyRoot;
    }
    const PlayableRefV1& VariableControlPropertyRoot() const noexcept {
        assert(featureArrays_ != nullptr);
        return featureArrays_->variableControlPropertyRoot;
    }
    ScheduleGroupSliceIdentity& InitialLaneDiscreteGroup() noexcept {
        assert(featureArrays_ != nullptr);
        return featureArrays_->initialLaneDiscreteGroup;
    }
    const ScheduleGroupSliceIdentity& InitialLaneDiscreteGroup() const noexcept {
        assert(featureArrays_ != nullptr);
        return featureArrays_->initialLaneDiscreteGroup;
    }
    ScheduleGroupSliceIdentity& InitialLaneContinuousGroup() noexcept {
        assert(featureArrays_ != nullptr);
        return featureArrays_->initialLaneContinuousGroup;
    }
    const ScheduleGroupSliceIdentity& InitialLaneContinuousGroup() const noexcept {
        assert(featureArrays_ != nullptr);
        return featureArrays_->initialLaneContinuousGroup;
    }
    UnpublishedVariableGroupCancellation& VariableControlDiscreteGroupCancellation() noexcept {
        assert(featureArrays_ != nullptr);
        return featureArrays_->variableControlDiscreteGroupCancellation;
    }
    const UnpublishedVariableGroupCancellation& VariableControlDiscreteGroupCancellation() const noexcept {
        assert(featureArrays_ != nullptr);
        return featureArrays_->variableControlDiscreteGroupCancellation;
    }
    UnpublishedVariableGroupCancellation& VariableControlContinuousGroupCancellation() noexcept {
        assert(featureArrays_ != nullptr);
        return featureArrays_->variableControlContinuousGroupCancellation;
    }
    const UnpublishedVariableGroupCancellation& VariableControlContinuousGroupCancellation() const noexcept {
        assert(featureArrays_ != nullptr);
        return featureArrays_->variableControlContinuousGroupCancellation;
    }
    EngineVariableTreeStorage& VariableControlRetargetIncoming() noexcept {
        assert(featureArrays_ != nullptr);
        return featureArrays_->variableControlRetargetIncoming;
    }
    const EngineVariableTreeStorage& VariableControlRetargetIncoming() const noexcept {
        assert(featureArrays_ != nullptr);
        return featureArrays_->variableControlRetargetIncoming;
    }
    ScheduleGroupSliceIdentity& VariableControlDiscreteRetargetSlice() noexcept {
        assert(featureArrays_ != nullptr);
        return featureArrays_->variableControlDiscreteRetargetSlice;
    }
    const ScheduleGroupSliceIdentity& VariableControlDiscreteRetargetSlice() const noexcept {
        assert(featureArrays_ != nullptr);
        return featureArrays_->variableControlDiscreteRetargetSlice;
    }
    ScheduleGroupSliceIdentity& VariableControlRetargetSlice() noexcept {
        assert(featureArrays_ != nullptr);
        return featureArrays_->variableControlRetargetSlice;
    }
    const ScheduleGroupSliceIdentity& VariableControlRetargetSlice() const noexcept {
        assert(featureArrays_ != nullptr);
        return featureArrays_->variableControlRetargetSlice;
    }
    ScheduleGroupSliceIdentity& VariableControlDiscreteDeferredSupersedeSlice() noexcept {
        assert(featureArrays_ != nullptr);
        return featureArrays_->variableControlDiscreteDeferredSupersedeSlice;
    }
    const ScheduleGroupSliceIdentity& VariableControlDiscreteDeferredSupersedeSlice() const noexcept {
        assert(featureArrays_ != nullptr);
        return featureArrays_->variableControlDiscreteDeferredSupersedeSlice;
    }
    ScheduleGroupSliceIdentity& VariableControlDeferredSupersedeSlice() noexcept {
        assert(featureArrays_ != nullptr);
        return featureArrays_->variableControlDeferredSupersedeSlice;
    }
    const ScheduleGroupSliceIdentity& VariableControlDeferredSupersedeSlice() const noexcept {
        assert(featureArrays_ != nullptr);
        return featureArrays_->variableControlDeferredSupersedeSlice;
    }
    QueueCheckpointKey& QueueParentCheckpointKey() noexcept {
        assert(featureArrays_ != nullptr);
        return featureArrays_->queueParentCheckpointKey;
    }
    const QueueCheckpointKey& QueueParentCheckpointKey() const noexcept {
        assert(featureArrays_ != nullptr);
        return featureArrays_->queueParentCheckpointKey;
    }
    harken::QueueCheckpointKey& QueueCheckpointKey() noexcept {
        assert(featureArrays_ != nullptr);
        return featureArrays_->queueCheckpointKey;
    }
    const harken::QueueCheckpointKey& QueueCheckpointKey() const noexcept {
        assert(featureArrays_ != nullptr);
        return featureArrays_->queueCheckpointKey;
    }
    RandomQueueSeedContext& QueueParentRandomSeed() noexcept {
        assert(featureArrays_ != nullptr);
        return featureArrays_->queueParentRandomSeed;
    }
    const RandomQueueSeedContext& QueueParentRandomSeed() const noexcept {
        assert(featureArrays_ != nullptr);
        return featureArrays_->queueParentRandomSeed;
    }
    RandomQueueSeedContext& QueueRandomSeed() noexcept {
        assert(featureArrays_ != nullptr);
        return featureArrays_->queueRandomSeed;
    }
    const RandomQueueSeedContext& QueueRandomSeed() const noexcept {
        assert(featureArrays_ != nullptr);
        return featureArrays_->queueRandomSeed;
    }
    EngineQueueDeferredSourceObservation& QueueDeferredSource() noexcept {
        assert(featureArrays_ != nullptr);
        return featureArrays_->queueDeferredSource;
    }
    const EngineQueueDeferredSourceObservation& QueueDeferredSource() const noexcept {
        assert(featureArrays_ != nullptr);
        return featureArrays_->queueDeferredSource;
    }
    PlayableRefV1& QueueSuccessorLeaf() noexcept {
        assert(featureArrays_ != nullptr);
        return featureArrays_->queueSuccessorLeaf;
    }
    const PlayableRefV1& QueueSuccessorLeaf() const noexcept {
        assert(featureArrays_ != nullptr);
        return featureArrays_->queueSuccessorLeaf;
    }
    DecisionReserveRequest& CanonicalInitialQueueRequest() noexcept {
        assert(featureArrays_ != nullptr);
        return featureArrays_->canonicalInitialQueueRequest;
    }
    const DecisionReserveRequest& CanonicalInitialQueueRequest() const noexcept {
        assert(featureArrays_ != nullptr);
        return featureArrays_->canonicalInitialQueueRequest;
    }
    CurveLUT& TransitionSourceFadeCurve() noexcept {
        assert(featureArrays_ != nullptr);
        return featureArrays_->transitionSourceFadeCurve;
    }
    CurveLUT& TransitionTargetFadeCurve() noexcept {
        assert(featureArrays_ != nullptr);
        return featureArrays_->transitionTargetFadeCurve;
    }
    EffectiveQueueState& QueueParentInitialState() noexcept {
        assert(featureArrays_ != nullptr);
        return featureArrays_->queueParentInitialState;
    }
    const EffectiveQueueState& QueueParentInitialState() const noexcept {
        assert(featureArrays_ != nullptr);
        return featureArrays_->queueParentInitialState;
    }
    EffectiveQueueState& QueueParentResetInitialState() noexcept {
        assert(featureArrays_ != nullptr);
        return featureArrays_->queueParentResetInitialState;
    }
    const EffectiveQueueState& QueueParentResetInitialState() const noexcept {
        assert(featureArrays_ != nullptr);
        return featureArrays_->queueParentResetInitialState;
    }
    EffectiveQueueState& QueueNextState() noexcept {
        assert(featureArrays_ != nullptr);
        return featureArrays_->queueNextState;
    }
    const EffectiveQueueState& QueueNextState() const noexcept {
        assert(featureArrays_ != nullptr);
        return featureArrays_->queueNextState;
    }
    PlayableWorldViewV1& VariableControlWorld() noexcept {
        assert(featureArrays_ != nullptr);
        return featureArrays_->variableControlWorld;
    }
    const PlayableWorldViewV1& VariableControlWorld() const noexcept {
        assert(featureArrays_ != nullptr);
        return featureArrays_->variableControlWorld;
    }
    PlayableWorldViewV1& QueueWorld() noexcept {
        assert(featureArrays_ != nullptr);
        return featureArrays_->queueWorld;
    }
    const PlayableWorldViewV1& QueueWorld() const noexcept {
        assert(featureArrays_ != nullptr);
        return featureArrays_->queueWorld;
    }
    PlayableWorldViewV1& ContainerLoopWorld() noexcept {
        assert(featureArrays_ != nullptr);
        return featureArrays_->containerLoopWorld;
    }
    const PlayableWorldViewV1& ContainerLoopWorld() const noexcept {
        assert(featureArrays_ != nullptr);
        return featureArrays_->containerLoopWorld;
    }
    TimelineProgramView& VariableControlDiscreteRetargetRuntimeProgram() noexcept {
        assert(featureArrays_ != nullptr);
        return featureArrays_->variableControlDiscreteRetargetRuntimeProgram;
    }
    const TimelineProgramView& VariableControlDiscreteRetargetRuntimeProgram() const noexcept {
        assert(featureArrays_ != nullptr);
        return featureArrays_->variableControlDiscreteRetargetRuntimeProgram;
    }
    TimelineProgramView& VariableControlDiscreteRetargetEnteringRuntimeProgram() noexcept {
        assert(featureArrays_ != nullptr);
        return featureArrays_->variableControlDiscreteRetargetEnteringRuntimeProgram;
    }
    const TimelineProgramView& VariableControlDiscreteRetargetEnteringRuntimeProgram() const noexcept {
        assert(featureArrays_ != nullptr);
        return featureArrays_->variableControlDiscreteRetargetEnteringRuntimeProgram;
    }
    ProgramView& VariableControlDiscreteRetargetSchedule() noexcept {
        assert(featureArrays_ != nullptr);
        return featureArrays_->variableControlDiscreteRetargetSchedule;
    }
    const ProgramView& VariableControlDiscreteRetargetSchedule() const noexcept {
        assert(featureArrays_ != nullptr);
        return featureArrays_->variableControlDiscreteRetargetSchedule;
    }
    ProgramView& VariableControlDiscreteRetargetEnteringSchedule() noexcept {
        assert(featureArrays_ != nullptr);
        return featureArrays_->variableControlDiscreteRetargetEnteringSchedule;
    }
    const ProgramView& VariableControlDiscreteRetargetEnteringSchedule() const noexcept {
        assert(featureArrays_ != nullptr);
        return featureArrays_->variableControlDiscreteRetargetEnteringSchedule;
    }
    EngineDiscreteRetargetStorage& DiscreteRetargetStorage() noexcept {
        assert(featureArrays_ != nullptr);
        return featureArrays_->discreteRetarget;
    }
    const EngineDiscreteRetargetStorage& DiscreteRetargetStorage() const noexcept {
        assert(featureArrays_ != nullptr);
        return featureArrays_->discreteRetarget;
    }
    std::size_t FeatureArrayStorageBytes() const noexcept {
        return featureArrays_ == nullptr ? 0u : sizeof(EngineServiceFeatureArrays);
    }
    bool PrepareFeatureArrays() noexcept {
        if (featureArrays_ != nullptr) return true;
        if (memguard::IsAudioTagged()) return false;
        try {
            detail::LogicAllocCheckpoint(detail::LogicAllocSite::PlayableServiceFeatures);
            featureArrays_ = std::make_unique<EngineServiceFeatureArrays>();
        } catch (...) { harken::detail::RecordCurrentLogicAllocFailure(harken::detail::LogicAllocSite::EngineStorage); return false; }
        BindFeatureArrays();
        return true;
    }
    void ClearFeatureArrays() noexcept {
        selectionDeltas.Clear();
        selectedChildOrdinals.Clear();
        variableControlChildInstances.Clear();
        variableControlChildKinds.Clear();
        variableControlChildEpochs.Clear();
        variableControlLeafInstances.Clear();
        variableControlLeafEpochs.Clear();
        variableControlContinuousLogicalOrdinals.Clear();
        variableControlContinuousLogicalCompletionFrames.Clear();
        variableControlContinuousLogicalCompleted.Clear();
        containerInstances.Clear();
        selectionPath.Clear();
        if (featureArrays_ != nullptr) {
            featureArrays_->preparedLoopSound = {};
            featureArrays_->queueFiling = EngineQueueFutureFilingLayout{};
            featureArrays_->variableControlPropertyRoot = {};
            featureArrays_->initialLaneDiscreteGroup = {};
            featureArrays_->initialLaneContinuousGroup = {};
            featureArrays_->variableControlDiscreteGroupCancellation = {};
            featureArrays_->variableControlContinuousGroupCancellation = {};
            featureArrays_->variableControlRetargetIncoming = {};
            featureArrays_->variableControlDiscreteRetargetSlice = {};
            featureArrays_->variableControlRetargetSlice = {};
            featureArrays_->variableControlDiscreteDeferredSupersedeSlice = {};
            featureArrays_->variableControlDeferredSupersedeSlice = {};
            featureArrays_->queueParentCheckpointKey = {};
            featureArrays_->queueCheckpointKey = {};
            featureArrays_->queueParentRandomSeed = {};
            featureArrays_->queueRandomSeed = {};
            featureArrays_->queueDeferredSource = {};
            featureArrays_->queueSuccessorLeaf = {};
            featureArrays_->canonicalInitialQueueRequest = {};
            featureArrays_->transitionSourceFadeCurve = {};
            featureArrays_->transitionTargetFadeCurve = {};
            featureArrays_->queueParentInitialState = {};
            featureArrays_->queueParentResetInitialState = {};
            featureArrays_->queueNextState = {};
            featureArrays_->variableControlWorld = {};
            featureArrays_->queueWorld = {};
            featureArrays_->containerLoopWorld = {};
            featureArrays_->variableControlDiscreteRetargetRuntimeProgram = {};
            featureArrays_->variableControlDiscreteRetargetEnteringRuntimeProgram = {};
            featureArrays_->variableControlDiscreteRetargetSchedule = {};
            featureArrays_->variableControlDiscreteRetargetEnteringSchedule = {};
            featureArrays_->variablePayload = {};
            featureArrays_->queuePayload = {};
        }
    }
    void BindFeatureArrays() noexcept {
        if (featureArrays_ == nullptr) return;
        selectionDeltas.Bind(featureArrays_->selectionDeltas);
        selectedChildOrdinals.Bind(featureArrays_->selectedChildOrdinals);
        variableControlChildInstances.Bind(featureArrays_->variableControlChildInstances);
        variableControlChildKinds.Bind(featureArrays_->variableControlChildKinds);
        variableControlChildEpochs.Bind(featureArrays_->variableControlChildEpochs);
        variableControlLeafInstances.Bind(featureArrays_->variableControlLeafInstances);
        variableControlLeafEpochs.Bind(featureArrays_->variableControlLeafEpochs);
        variableControlContinuousLogicalOrdinals.Bind(featureArrays_->variableControlContinuousLogicalOrdinals);
        variableControlContinuousLogicalCompletionFrames.Bind(featureArrays_->variableControlContinuousLogicalCompletionFrames);
        variableControlContinuousLogicalCompleted.Bind(featureArrays_->variableControlContinuousLogicalCompleted);
        VariablePayload().variableControlRetargetLogicalOrdinals.Bind(featureArrays_->variableControlRetargetLogicalOrdinals);
        VariablePayload().variableControlRetargetLogicalCompletionFrames.Bind(featureArrays_->variableControlRetargetLogicalCompletionFrames);
        VariablePayload().variableControlRetargetLogicalCompleted.Bind(featureArrays_->variableControlRetargetLogicalCompleted);
        QueuePayload().queueInitialCurrentMemberIndices.Bind(featureArrays_->queueInitialCurrentMemberIndices);
        QueuePayload().queueInitialCurrentDelayedArms.Bind(featureArrays_->queueInitialCurrentDelayedArms);
        QueueFiling().queueTransitionGroupArms.Bind(featureArrays_->queueTransitionGroupArms);
        containerInstances.Bind(featureArrays_->containerInstances);
        selectionPath.Bind(featureArrays_->selectionPath);
    }

    void Reset() noexcept {
        const auto serviceIdentity = identity;
        const bool exhausted = quarantined;
        assert(!cohortLinked_);
        assert(sourceStartLanes.empty());
        assert(memberRelationHead == UINT32_MAX && memberRelationCount == 0);
        assert(std::none_of(memberPrograms.begin(), memberPrograms.end(),
            [](const auto& token) noexcept { return token.Valid(); }));
        auto programDirectory = std::move(memberPrograms);
        assert(std::none_of(members.begin(), members.end(),
            [](const auto& token) noexcept { return token.Valid(); }));
        auto memberDirectory = std::move(members);
        ClearFeatureArrays();
        if (featureArrays_ != nullptr) {
            featureArrays_->discreteRetarget = {};
            featureArrays_->queueRuntimeViews = {};
        }
        auto featureArrays = std::move(featureArrays_);
        // Reinitialize the stable row in place; a full temporary overflows the
        // producer stack when nested preparation rolls back at capacity.
        std::destroy_at(this);
        std::construct_at(this);
        identity = serviceIdentity;
        quarantined = exhausted;
        memberPrograms = std::move(programDirectory);
        members = std::move(memberDirectory);
        featureArrays_ = std::move(featureArrays);
        BindFeatureArrays();
    }
};
} // namespace harken
