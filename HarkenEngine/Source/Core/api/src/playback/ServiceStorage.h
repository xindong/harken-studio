#pragma once

#include "../BusEffectSettings.h"
#include "../EngineFrontierOwnerLedger.h"
#include "../PackLogicStore.h"
#include "../PlayableRuntime.h"
#include "../PreparedSingleCurrentOriginBundle.h"
#include "../TopologySlotPlan.h"
#include "InstanceStorage.h"
#include "harken/core/ActionCooldownTable.h"
#include "harken/core/ActionFiringTable.h"
#include "harken/core/CapturedTimelineVoiceInstall.h"
#include "harken/core/CommandQueue.h"
#include "harken/core/CurrentSelection.h"
#include "harken/core/DecisionTable.h"
#include "harken/core/EngineConfig.h"
#include "harken/core/ImmediateActionLane.h"
#include "harken/core/KnownCompletion.h"
#include "harken/core/MonitorRequest.h"
#include "harken/core/OriginalImmediateLaneConditionalProjection.h"
#include "harken/core/PackComposition.h"
#include "harken/core/PlayableInstanceTable.h"
#include "harken/core/PlayablePropertyCut.h"
#include "harken/core/PrivateSelectedQueueFutureCalendar.h"
#include "harken/core/QueueRuntime.h"
#include "harken/core/ScheduledTransactionPool.h"
#include "harken/core/StableSlotStorage.h"
#include "harken/core/TimelineArmTable.h"
#include "harken/core/TimelinePlanner.h"
#include "harken/core/TransitionInstancePool.h"
#include "harken/core/VariableControlRuntime.h"
#include "harken/param/BindingTable.h"
#include "harken/param/MeterProbe.h"
#include "harken/param/VariableService.h"
#include "harken/render/BuiltinEffects.h"
#include "harken/render/OriginalSourceSubmission.h"

namespace harken {
class EngineOriginalPackIdentityLease {
public:
    EngineOriginalPackIdentityLease() noexcept = default;
    EngineOriginalPackIdentityLease(const EngineOriginalPackIdentityLease&) = delete;
    EngineOriginalPackIdentityLease& operator=(const EngineOriginalPackIdentityLease&) = delete;
    EngineOriginalPackIdentityLease(EngineOriginalPackIdentityLease&& other) noexcept
        : receiver_(std::exchange(other.receiver_, nullptr)), native_(std::move(other.native_)) {}
    EngineOriginalPackIdentityLease& operator=(EngineOriginalPackIdentityLease&& other) noexcept {
        if (this != &other) {
            native_ = std::move(other.native_);
            receiver_ = std::exchange(other.receiver_, nullptr);
        }
        return *this;
    }
    bool Valid() const noexcept { return receiver_ != nullptr && native_.Valid(); }
    PackComposition::OriginalLeasePhase Phase() const noexcept { return native_.Phase(); }
    PackPartitionLease OriginalLease() const noexcept { return native_.OriginalLease(); }
    std::size_t OriginalRowIndex() const noexcept { return native_.Valid() ? native_.index_ : SIZE_MAX; }
private:
    friend struct Engine;
    Engine* receiver_ = nullptr;
    PackComposition::OriginalLeaseEpisode native_;
};

struct EngineActionPlayStorage;

struct EnginePlayableStartRow {
    HARKEN_MONITOR_FIELD MonitorRequestContext playbackRequest{};
    HARKEN_MONITOR_FIELD MonitorEmitterOrigin emitterOrigin{};
    VnObjectId projectId{};
    std::uint32_t slot = UINT32_MAX;
    std::uint64_t generation = 1;
    std::uint32_t serviceCount = 0;
    EnginePlayableServiceToken rootService{};
    bool quarantined = false;
    ActionFiringHandle deferredTreeOwner = 0;
    VnEmitterHandle invocationEmitter = 0;
    ActionFiringHandle actionFiring = 0;
    std::uint32_t actionExecutionOrdinal = UINT32_MAX;
    VnResult actionTerminalResult = VN_OK;
    ActionTerminalReason actionTerminalReason = ActionTerminalReason::None;
    PlayableRetirementObserver pendingStopRetirement{};
    std::uint64_t worldGeneration = 0;
    PackPartitionLease packLease{};
    PackPlaybackView packPlaybackView{};
    EngineOriginalPackIdentityLease originalPackLease;
    EngineActionPlayStorage* preparingStorage = nullptr;
    std::uint64_t preparingStorageGeneration = 0;
    PlayableInstanceHandle variableControlOuterRootInstance = 0;
    std::uint64_t variableControlOuterRootEpoch = 0;
    PlayableInstanceHandle schedulePublicRoot = 0;
    std::uint64_t schedulePublicRootEpoch = 0;
    std::uint64_t scheduleCallerSeed = 0;
};

struct EnginePlainInitialRetryRetirement {
    ImmediateLaneHandle lane{};
    EnginePlayableServiceReference root{};
    EnginePlayableServiceReference resource{};
    ActionFiringHandle cohort = 0;
    TimelineArmToken arm{};
    OccurrenceToken occurrence{};
    SourceTerminalToken source{};
    CompletionOwnerRef owner{};
    PlayableProgramKey program{};
};


struct EngineVariableTreeStorage {
    struct Instance {
        PlayableInstanceHandle handle = 0;
        std::uint64_t epoch = 0;
    };
    struct Controller {
        VariableControlInstanceToken instance{};
        EnginePlayableServiceReference service{};
        DecisionToken decision{};
        std::uint32_t selectedOrdinal = 0;
        std::uint32_t continuationOrdinal = 0;
        bool continuous = false;
    };
    std::vector<Instance> leaves;
    std::vector<PlayableInstanceHandle> nestedInstances;
    std::vector<Controller> controllers;
    std::vector<Instance> containers;
    std::vector<SelectionPathNodeV1> selectionPath;

    std::size_t StorageBytes() const noexcept {
        return leaves.capacity() * sizeof(Instance) + nestedInstances.capacity() * sizeof(PlayableInstanceHandle) +
            controllers.capacity() * sizeof(Controller) + containers.capacity() * sizeof(Instance) +
            selectionPath.capacity() * sizeof(SelectionPathNodeV1);
    }
};

struct EngineVariableMemberWeights {
    struct ChildWeight {
        std::uint32_t ordinal = 0;
        WeightSegmentV1 current{};
        WeightSegmentV1 pending{};
    };
    using Values = std::vector<WeightSegmentV1>;
    using ChildValues = std::vector<ChildWeight>;
    std::shared_ptr<Values> storage;
    std::shared_ptr<ChildValues> childStorage;

    std::size_t size() const noexcept { return storage ? storage->size() : 0; }
    bool empty() const noexcept { return size() == 0; }
    WeightSegmentV1& operator[](std::size_t index) noexcept { return (*storage)[index]; }
    const WeightSegmentV1& operator[](std::size_t index) const noexcept { return (*storage)[index]; }
    std::span<ChildWeight> Children() noexcept {
        return childStorage ? std::span<ChildWeight>{*childStorage} : std::span<ChildWeight>{};
    }
    std::span<const ChildWeight> Children() const noexcept {
        return childStorage ? std::span<const ChildWeight>{*childStorage} : std::span<const ChildWeight>{};
    }
    std::size_t MemberStorageBytes() const noexcept {
        return storage ? sizeof(Values) + storage->capacity() * sizeof(WeightSegmentV1) : 0;
    }
    std::size_t ChildStorageBytes() const noexcept {
        return childStorage ? sizeof(ChildValues) + childStorage->capacity() * sizeof(ChildWeight) : 0;
    }
    std::size_t StorageBytes() const noexcept { return MemberStorageBytes() + ChildStorageBytes(); }
};

struct EngineVariableInitialArms {
    using Values = std::vector<TimelineArmToken>;
    std::shared_ptr<Values> storage;
    std::uint32_t continuousOffset = 0;

    std::size_t size() const noexcept { return storage ? storage->size() : 0; }
    std::span<TimelineArmToken> ValuesView() noexcept {
        return storage ? std::span<TimelineArmToken>{*storage} : std::span<TimelineArmToken>{};
    }
    std::span<const TimelineArmToken> ValuesView() const noexcept {
        return storage ? std::span<const TimelineArmToken>{*storage} : std::span<const TimelineArmToken>{};
    }
    auto Discrete() noexcept { return ValuesView().first(continuousOffset); }
    auto Discrete() const noexcept { return ValuesView().first(continuousOffset); }
    auto Continuous() noexcept { return ValuesView().subspan(continuousOffset); }
    auto Continuous() const noexcept { return ValuesView().subspan(continuousOffset); }
    std::size_t StorageBytes() const noexcept {
        return storage ? sizeof(Values) + storage->capacity() * sizeof(TimelineArmToken) : 0;
    }
};

// Views never allocate or acquire ownership. Native owners bind their own backing.
template<class T, std::size_t N>
class EngineServiceArrayView {
public:
    using Array = std::array<T, N>;
    EngineServiceArrayView() noexcept = default;
    EngineServiceArrayView(const EngineServiceArrayView&) = delete;
    EngineServiceArrayView(EngineServiceArrayView&&) = delete;
    EngineServiceArrayView& operator=(const Array& values) noexcept {
        assert(values_ != nullptr);
        *values_ = values;
        return *this;
    }
    EngineServiceArrayView& operator=(const EngineServiceArrayView& other) noexcept {
        if (other.values_ == nullptr) Clear();
        else *this = *other.values_;
        return *this;
    }
    std::size_t size() const noexcept { return values_ == nullptr ? 0u : N; }
    static constexpr std::size_t Capacity() noexcept { return N; }
    T* data() noexcept { return values_ == nullptr ? nullptr : values_->data(); }
    const T* data() const noexcept { return values_ == nullptr ? nullptr : values_->data(); }
    T* begin() noexcept { return data(); }
    const T* begin() const noexcept { return data(); }
    T* end() noexcept { return values_ == nullptr ? nullptr : data() + N; }
    const T* end() const noexcept { return values_ == nullptr ? nullptr : data() + N; }
    T& operator[](std::size_t index) noexcept {
        assert(values_ != nullptr && index < N);
        return (*values_)[index];
    }
    const T& operator[](std::size_t index) const noexcept {
        assert(values_ != nullptr && index < N);
        return (*values_)[index];
    }
    void Clear() noexcept { if (values_ != nullptr) values_->fill(T{}); }
    void fill(const T& value) noexcept {
        assert(values_ != nullptr);
        values_->fill(value);
    }
    const Array& Snapshot() const noexcept {
        static const Array empty{};
        return values_ == nullptr ? empty : *values_;
    }
    operator const Array&() const noexcept { return Snapshot(); }
private:
    friend struct EnginePlayableServiceRow;
    friend struct EngineOwnedQueueFutureFiling;
    friend struct EngineActionPlayScratch;
    void Bind(Array& values) noexcept { values_ = &values; }
    Array* values_ = nullptr;
};

// Future filing data is separate from the playable service's Current owners.
// A retained copy is scheduling data, never a native publication/apply right.
struct EngineQueueFutureFilingLayout {
    HARKEN_MONITOR_FIELD EngineMonitorSelection queueMonitorSelection{};
    DecisionToken queueDecision{};
    ConditionalQueueVersionToken queueConditional{};
    std::uint8_t queueSuccessorProgramPlane = 1;
    EngineQueueProgramBank* queueSuccessorProgramBank = nullptr;
    EngineQueueProgramRange queueSuccessorPrograms{};
    std::uint32_t queueSuccessorScheduleBase = 0;
    std::uint32_t queueSuccessorScheduleLeafCount = 0;
    KnownCompletionPredicateV1 queueSuccessorCompletion{};
    bool queueSuccessorSignalOnlyNoOverlap = false;
    CompositeCompletionOwnerToken queueSuccessorCompositeOwner{};
    bool queueSuccessorHasZeroWorkCompletion = false;
    std::uint64_t queueSuccessorZeroWorkCompletionFrame = 0;
    OccurrenceToken queueSuccessorOccurrence{};
    TimelineArmToken queueSuccessorArm{};
    ArmGroupToken queueArmGroup{};
    TransitionInstanceToken queueTransition{};
    std::uint64_t queueTransitionEndFrame = 0;
    EngineServiceArrayView<TimelineArmToken, 2u * kMaxKnownScheduleLeaves>
        queueTransitionGroupArms{};
    std::uint32_t queueTransitionGroupArmCount = 0;
    std::uint32_t queueSourceControlArmCount = 0;
    ProgramView queueSourceSchedule{};
    ProgramView queueSuccessorSchedule{};
    bool queueSameProgramKey = false;
    bool queueDecisionCommitted = false;
};

struct EngineOwnedQueueFutureFiling : EngineQueueFutureFilingLayout {
    EngineOwnedQueueFutureFiling() noexcept {
        queueTransitionGroupArms.Bind(arms_);
    }
    explicit EngineOwnedQueueFutureFiling(const EngineQueueFutureFilingLayout& other) noexcept
        : EngineOwnedQueueFutureFiling() {
        EngineQueueFutureFilingLayout::operator=(other);
    }
    EngineOwnedQueueFutureFiling(const EngineOwnedQueueFutureFiling& other) noexcept
        : EngineOwnedQueueFutureFiling(static_cast<const EngineQueueFutureFilingLayout&>(other)) {}
    EngineOwnedQueueFutureFiling(EngineOwnedQueueFutureFiling&& other) noexcept
        : EngineOwnedQueueFutureFiling(static_cast<const EngineQueueFutureFilingLayout&>(other)) {}
    EngineOwnedQueueFutureFiling& operator=(const EngineQueueFutureFilingLayout& other) noexcept {
        EngineQueueFutureFilingLayout::operator=(other);
        return *this;
    }
    EngineOwnedQueueFutureFiling& operator=(const EngineOwnedQueueFutureFiling& other) noexcept {
        return *this = static_cast<const EngineQueueFutureFilingLayout&>(other);
    }
    EngineOwnedQueueFutureFiling& operator=(EngineOwnedQueueFutureFiling&& other) noexcept {
        return *this = static_cast<const EngineQueueFutureFilingLayout&>(other);
    }
private:
    std::array<TimelineArmToken, 2u * kMaxKnownScheduleLeaves> arms_{};
};

struct EngineDiscreteRetargetStorage {
    std::vector<TimelineArmToken> groupArms;
    std::vector<TimelineEventPayload> payloads;
    std::vector<TimelineEventPayload> enteringPayloads;
    std::vector<TimelineProgramView> runtimePrograms;
    std::vector<TimelineProgramView> enteringRuntimePrograms;
    std::vector<EventTemplate> events;
    std::vector<EventTemplate> enteringEvents;
    std::vector<ProgramView> schedules;
    std::vector<ProgramView> enteringSchedules;
};

struct EngineQueueRuntimeViews {
    std::span<TimelineEventPayload> queueSourcePayloads{};
    std::span<EventTemplate> queueSourceEvents{};
    TimelineProgramView queueSourceRuntimeProgram{};
    std::span<TimelineProgramView> queueSourceRuntimePrograms{};
    std::span<ProgramView> queueSourceSchedules{};
    TimelineProgramView queueSuccessorRuntimeProgram{};
    // The service owns one frozen target, shared by its preparing frontier.
    CapturedTimelineVoiceInstall canonicalInitialQueueTargetVoice{};
};

struct EngineVariableServicePayload {
    struct VariableControlRetargetMember {
        EnginePlayableMemberReference reference{};
        WeightSegmentV1 pendingWeight{};
        TimelineArmToken arm{};
    };
    BankVersionToken variableControlDiscreteMissedBank{};
    PlayableInstanceHandle variableControlDiscreteMissedSource = 0;
    std::uint32_t variableControlDiscreteMissedOrdinal = 0;
    DecisionToken variableControlDiscreteRetargetDecision{};
    TransitionInstanceToken variableControlDiscreteRetargetTransition{};
    LogicCommitSequence variableControlDiscreteRetargetTicket = 0;
    BankVersionToken variableControlDiscreteRetargetBank{};
    TimelineArmToken variableControlDiscreteRetargetArm{};
    TimelineArmToken variableControlDiscreteRetargetEnteringArm{};
    std::uint32_t variableControlDiscreteRetargetGroupMemberCount = 0;
    std::uint32_t variableControlDiscreteRetargetSourceMemberCount = 0;
    std::uint32_t variableControlDiscreteRetargetTargetMemberCount = 0;
    std::uint32_t variableControlDiscreteRetargetDesiredChildOrdinal = 0;
    PlayableInstanceHandle variableControlDiscreteRetargetIncomingChild = 0;
    std::uint64_t variableControlDiscreteRetargetIncomingChildEpoch = 0;
    std::uint32_t variableControlDiscreteRetargetIncomingLeafCount = 0;
    std::uint32_t variableControlDiscreteRetargetIncomingNestedCount = 0;
    std::uint32_t variableControlDiscreteRetargetIncomingNestedVariableControlCount = 0;
    std::uint32_t variableControlDiscreteRetargetIncomingContainerCount = 0;
    PlayableInstanceHandle variableControlDiscreteRetargetIncomingQueueSuccessorInstance = 0;
    std::uint64_t variableControlDiscreteRetargetIncomingQueueSuccessorEpoch = 0;
    std::uint32_t variableControlDiscreteRetargetIncomingQueueSuccessorOrdinal = 0;
    PlayableInstanceHandle variableControlDiscreteRetargetIncomingQueueOwnerInstance = 0;
    std::uint64_t variableControlDiscreteRetargetIncomingQueueOwnerEpoch = 0;
    std::uint32_t variableControlDiscreteRetargetIncomingQueueOwnerIndex = UINT32_MAX;
    std::uint32_t variableControlDiscreteRetargetIncomingSelectionCount = 0;
    ArmGroupToken variableControlDiscreteRetargetArmGroup{};
    PreparedGroupToken variableControlDiscreteRetargetPages{};
    std::uint64_t variableControlDiscreteRetargetFrame = 0;
    std::uint64_t variableControlDiscreteRetargetEndFrame = 0;
    std::uint64_t variableControlDiscreteRetargetZeroWorkCompletionFrame = 0;
    std::uint64_t variableControlDiscretePendingDesiredOrdinal = 0;
    std::uint64_t variableControlDiscretePendingDesiredFrame = 0;
    BankVersionToken variableControlDiscreteDeferredSupersedeBank{};
    std::uint64_t variableControlNextEvaluationFrame = 0;
    DecisionToken variableControlRetargetDecision{};
    LogicCommitSequence variableControlRetargetTicket = 0;
    BankVersionToken variableControlRetargetBank{};
    ArmGroupToken variableControlRetargetArmGroup{};
    PreparedGroupToken variableControlRetargetPages{};
    std::uint64_t variableControlRetargetFrame = 0;
    std::uint64_t variableControlRetargetEnvelopeEndFrame = 0;
    std::uint64_t variableControlRetargetZeroWorkCompletionFrame = 0;
    EngineServiceArrayView<std::uint32_t, 64> variableControlRetargetLogicalOrdinals{};
    EngineServiceArrayView<std::uint64_t, 64> variableControlRetargetLogicalCompletionFrames{};
    EngineServiceArrayView<bool, 64> variableControlRetargetLogicalCompleted{};
    std::uint32_t variableControlRetargetLogicalCount = 0;
    std::vector<VariableControlRetargetMember> variableControlRetargetMembers;
    EngineVariableMemberWeights variableControlMemberWeights;
    BankVersionToken variableControlDeferredSupersedeBank{};
};

// A short queue can cross several entry boundaries in one audio callback.
// Each published entry retains its own receipt until logic observes it in order.
struct EngineQueueSignalEntry {
    FrontierEntryReceiptRef entry{};
    ArmGroupToken coordinatorGroup{};
    AcceptedQueueSignalAdvanceV1 accepted{};
    EffectiveQueueState next{};
    bool hasSuccessor = false;
};

struct EngineQueueServicePayload {
    std::vector<EngineQueueSignalEntry> stagedSignals;
    bool nativeTransitionPending = false;
    bool nativeTransitionApplied = false;
    bool inheritedTransitionLifetime = false;
    EngineQueueProgramBank* queuePreparingFollowing = nullptr;
    EngineQueueProgramBank* queueRetiringChain = nullptr;
    OccurrenceToken queueLookaheadRollbackOccurrence{};
    VnObjectId queueContainerStableId{};
    std::uint64_t queueProgramSemanticFingerprint = 0;
    VnObjectId queueParentContainerStableId{};
    std::uint64_t queueParentProgramSemanticFingerprint = 0;
    std::uint64_t initialQueueEntryAttemptGeneration = 0;
    OccurrenceToken queueCurrentOccurrence{};
    KnownCompletionPredicateV1 queueCurrentCompletion{};
    CompositeCompletionOwnerToken queueCurrentCompositeOwner{};
    std::uint8_t queueCurrentProgramPlane = 0;
    EngineQueueProgramBank* queueCurrentProgramBank = nullptr;
    EngineQueueProgramRange queueCurrentPrograms{};
    std::uint32_t queueCurrentScheduleBase = 0;
    std::uint32_t queueCurrentScheduleLeafCount = 0;
    EngineServiceArrayView<std::uint16_t, kMaxKnownScheduleLeaves> queueInitialCurrentMemberIndices{};
    EngineServiceArrayView<TimelineArmToken, kMaxKnownScheduleLeaves> queueInitialCurrentDelayedArms{};
    std::uint32_t queueInitialCurrentMemberLeafCount = 0;
    std::uint16_t queueInitialCurrentDelayedCount = 0;
    CompletionOwnerRef queueSuccessorOwner{};
    OccurrenceToken queueRetiringOccurrence{};
    OccurrenceToken queueAbortedSuccessorOccurrence{};
    CompletionOwnerRef queueRetiringOwner{};
    TimelineArmToken queueSourceArm{};
    ArmGroupToken queueInitialLaneArmGroup{};
    TimelineArmToken queueArrivalArm{};
    TimelineArmToken queueArrivalSourceArm{};
    std::uint32_t queueArrivalSourceControlArmCount = 0;
    std::uint32_t queueArrivalTransitionGroupArmCount = 0;
    TransitionInstanceToken queueArrivalTransition{};
    ArmGroupToken queueArrivalArmGroup{};
    std::uint32_t queueArrivalScheduleBase = 0;
    std::uint32_t queueArrivalScheduleLeafCount = 0;
    PreparedGroupToken queuePreparedPages{};
    UnplacedBatchCredit queueUnplacedCredit{};
    UnplacedBatchCredit queueUnplacedDemandCredit{};
    UnplacedBatchCreditRequest queueUnplacedDemand{};
    std::array<std::uint64_t, 3> queueUnplacedGroupFrames{};
    std::uint32_t queueUnplacedGroupCount = 0;
    std::uint32_t queueUnplacedTransactionCount = 0;
    EngineFrontierQueueCurrentOwnerContext* privateInitialQueueCurrent = nullptr;
    DecisionToken canonicalInitialQueueDecision{};
    VnVoiceHandle queueSuccessorRenderHandle = 0;
    LogicCommitSequence queueTicket = 0;
    LogicCommitSequence queueSuccessorTicket = 0;
    std::uint64_t queueCompletionFrame = 0;
    std::uint32_t queueCurrentTailFrames = 0;
    std::uint32_t queueSuccessorTailFrames = 0;
    VoiceReleaseObserver queueArrivalCurrentRelease{};
    VnVoiceHandle preparedTerminalRender = 0;
};

struct EngineServiceFeatureArrays {
    EnginePreparedLoopSound preparedLoopSound{};
    EngineQueueRuntimeViews queueRuntimeViews;
    EngineDiscreteRetargetStorage discreteRetarget;
    EngineQueueFutureFilingLayout queueFiling{};
    struct UnpublishedVariableGroupCancellation {
        EnginePlayableServiceToken service{};
        EnginePlayablePartitionToken partition{};
        VariableControlInstanceToken instance{};
        VariableControlSide side = VariableControlSide::Discrete;
        DecisionToken decision{};
        ArmGroupToken group{};
        PlayableInstanceHandle rootInstance = 0;
        PlayableInstanceHandle serviceRootInstance = 0;
        PlayableInstanceHandle ownerInstance = 0;
        std::uint64_t ownerEpoch = 0;
        std::uint64_t invocationGeneration = 0;
        std::uint64_t world = 0;
        ActionFiringHandle firing = 0;
        std::uint32_t memberCount = 0;
    };
    PlayableRefV1 variableControlPropertyRoot{};
    ScheduleGroupSliceIdentity initialLaneDiscreteGroup{};
    ScheduleGroupSliceIdentity initialLaneContinuousGroup{};
    UnpublishedVariableGroupCancellation variableControlDiscreteGroupCancellation{};
    UnpublishedVariableGroupCancellation variableControlContinuousGroupCancellation{};
    EngineVariableTreeStorage variableControlRetargetIncoming;
    ScheduleGroupSliceIdentity variableControlDiscreteRetargetSlice{};
    ScheduleGroupSliceIdentity variableControlRetargetSlice{};
    ScheduleGroupSliceIdentity variableControlDiscreteDeferredSupersedeSlice{};
    ScheduleGroupSliceIdentity variableControlDeferredSupersedeSlice{};
    QueueCheckpointKey queueParentCheckpointKey{};
    QueueCheckpointKey queueCheckpointKey{};
    RandomQueueSeedContext queueParentRandomSeed{};
    RandomQueueSeedContext queueRandomSeed{};
    EngineQueueDeferredSourceObservation queueDeferredSource{};
    PlayableRefV1 queueSuccessorLeaf{};
    DecisionReserveRequest canonicalInitialQueueRequest{};
    std::array<SelectionDeltaRefV1, kSelectionPathNodeCapacity> selectionDeltas{};
    std::array<std::uint32_t, kSelectionPathNodeCapacity> selectedChildOrdinals{};
    std::array<PlayableInstanceHandle, kMaxKnownScheduleLeaves + 64u> variableControlChildInstances{};
    std::array<PlayableKind, kMaxKnownScheduleLeaves + 64u> variableControlChildKinds{};
    std::array<std::uint64_t, kMaxKnownScheduleLeaves + 64u> variableControlChildEpochs{};
    std::array<PlayableInstanceHandle, kMaxKnownScheduleLeaves> variableControlLeafInstances{};
    std::array<std::uint64_t, kMaxKnownScheduleLeaves> variableControlLeafEpochs{};
    std::array<std::uint32_t, 64> variableControlContinuousLogicalOrdinals{};
    std::array<std::uint64_t, 64> variableControlContinuousLogicalCompletionFrames{};
    std::array<bool, 64> variableControlContinuousLogicalCompleted{};
    std::array<std::uint32_t, 64> variableControlRetargetLogicalOrdinals{};
    std::array<std::uint64_t, 64> variableControlRetargetLogicalCompletionFrames{};
    std::array<bool, 64> variableControlRetargetLogicalCompleted{};
    std::array<std::uint16_t, kMaxKnownScheduleLeaves> queueInitialCurrentMemberIndices{};
    std::array<TimelineArmToken, kMaxKnownScheduleLeaves> queueInitialCurrentDelayedArms{};
    std::array<TimelineArmToken, 2u * kMaxKnownScheduleLeaves> queueTransitionGroupArms{};
    EffectiveQueueState queueParentInitialState{};
    EffectiveQueueState queueParentResetInitialState{};
    EffectiveQueueState queueNextState{};
    std::array<PlayableInstanceHandle, kSelectionPathNodeCapacity> containerInstances{};
    std::array<SelectionPathNodeV1, kSelectionPathNodeCapacity> selectionPath{};
    CurveLUT transitionSourceFadeCurve{};
    CurveLUT transitionTargetFadeCurve{};
    PlayableWorldViewV1 variableControlWorld{};
    PlayableWorldViewV1 queueWorld{};
    PlayableWorldViewV1 containerLoopWorld{};
    TimelineProgramView variableControlDiscreteRetargetRuntimeProgram{};
    TimelineProgramView variableControlDiscreteRetargetEnteringRuntimeProgram{};
    ProgramView variableControlDiscreteRetargetSchedule{};
    ProgramView variableControlDiscreteRetargetEnteringSchedule{};
    EngineVariableServicePayload variablePayload{};
    EngineQueueServicePayload queuePayload{};
};
} // namespace harken
