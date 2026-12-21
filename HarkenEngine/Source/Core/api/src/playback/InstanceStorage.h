#pragma once

#include "../EngineQueueScheduleStorage.h"
#include "../MonitorEmitterRegistry.h"
#include "../PackLogicStore.h"
#include "../PlayableRuntime.h"
#include "../TraceSeam.h"
#include "harken/core/ActionCooldownTable.h"
#include "harken/core/ActionFiringTable.h"
#include "harken/core/CapturedTimelineVoiceInstall.h"
#include "harken/core/CommandQueue.h"
#include "harken/core/CompositeCompletionOwnerPool.h"
#include "harken/core/ContainerPlaybackTable.h"
#include "harken/core/CurrentSelection.h"
#include "harken/core/DecisionTable.h"
#include "harken/core/EngineConfig.h"
#include "harken/core/ImmediateActionLane.h"
#include "harken/core/KnownCompletion.h"
#include "harken/core/LogRing.h"
#include "harken/core/MonitorRequest.h"
#include "harken/core/NotificationQueue.h"
#include "harken/core/OccurrenceStatePool.h"
#include "harken/core/OriginalImmediateLaneConditionalProjection.h"
#include "harken/core/PlayableInstanceTable.h"
#include "harken/core/ProgramGenerationRegistry.h"
#include "harken/core/QueueContinuationLane.h"
#include "harken/core/QueueRuntime.h"
#include "harken/core/RuntimeWorkIndex.h"
#include "harken/core/ScheduledTransactionPool.h"
#include "harken/core/SourceCursorMirror.h"
#include "harken/core/StableSlotStorage.h"
#include "harken/core/TimelineArmTable.h"
#include "harken/core/TimelinePlanner.h"
#include "harken/core/TransitionInstancePool.h"
#include "harken/core/VariableControlRuntime.h"
#include "harken/core/VoiceLedger.h"
#include "harken/media/PackTable.h"
#include "harken/media/StreamManager.h"
#include "harken/param/BusTargetStore.h"
#include "harken/param/VariableService.h"
#include "harken/render/BuiltinEffects.h"
#include "harken/render/EffectPool.h"
#include "harken/render/MixerLoop.h"
#include "harken/render/OriginalSourceSubmission.h"
#include "harken/render/VoicePool.h"
#include "harken/render/VoiceTimelineSink.h"

namespace harken {
enum class EngineTimelineOccurrencePhase : std::uint8_t {
    Unprepared = 0,
    AwaitingArmAck = 1,
    ReadyToFile = 2,
    AwaitingReserveRetry = 3,
    Filed = 4,
    Started = 5,
    Stopping = 6,
    Cancelling = 7,
    Terminal = 9,
};

enum class EnginePlayableStartPhase : std::uint8_t {
    Free = 0,
    AwaitingArmAck = 2,
    PendingImmediateEntry = 3,
    Filed = 5,
    Started = 6,
    Cancelling = 7,
};

struct EngineOrdinaryRetiringLeaf {
    bool occupied = false;
    std::uint32_t nextResource = UINT32_MAX;
    TimelineArmToken arm{};
    VnVoiceHandle render = 0;
    VoiceReleaseObserver releaseObserver{};
    OccurrenceToken occurrence{};
    KnownCompletionPredicateV1 completion{};
    std::uint64_t exitSeenAt = 0;
    bool exitSeen = false;
};

struct EngineQueueProgramBank;

struct EngineOrdinaryRetiringSource {
    struct QueueCurrent {
        EngineQueueProgramBank* bank = nullptr;
        DecisionToken decision{};
        KnownCompletionPredicateV1 completion{};
        VnVoiceHandle render = 0;
        OccurrenceToken retiringOccurrence{};
        CompletionOwnerRef retiringOwner{};
    };
    std::unique_ptr<QueueCurrent> queueCurrent;
    PlayableInstanceHandle root = 0;
    PlayableInstanceHandle subtree = 0;
    std::uint32_t firstLeafResource = UINT32_MAX;
    std::uint32_t leafCount = 0;
    OccurrenceToken parentOccurrence{};
    CompositeCompletionOwnerToken compositeOwner{};
    PlayableTerminalKind terminalKind = PlayableTerminalKind::NaturalCompletion;
    bool ownsScheduleResources = false;
    bool committed = false;
    bool resourcesReleased = false;
};

struct EngineQueueProgramBank;

// A finite Sound continuation retains its own filing facts while audio may
// advance beyond the serialized service mirror.
struct EngineQueueChainFuture {
    QueueInstanceTable::OriginalConditionalFutureReservation original;
    TimelineArmReaderPin sourceReader;
    EngineQueueProgramBank* following = nullptr;
    DecisionToken decision{}, successorDecision{};
    ConditionalQueueVersionToken conditional{};
    OccurrenceToken occurrence{};
    OccurrenceToken retiringPredecessor{};
    KnownCompletionPredicateV1 completion{};
    CompletionOwnerRef owner{};
    CompletionOwnerRef retiringPredecessorOwner{};
    TimelineArmToken arm{};
    ArmGroupToken group{};
    PreparedGroupToken pages{};
    EffectiveQueueState next{};
    PlayableRefV1 leaf{};
    VnVoiceHandle render = 0;
    LogicCommitSequence ticket = 0, successorTicket = 0;
    std::uint64_t transitionEnd = 0;
    std::uint32_t tail = 0;
    bool recorded = false, decisionCommitted = false, retirementTransferred = false;
    bool privateCleanupPending = false;
};

struct EnginePreparedLoopSound {
    CommittedTransactionRef transaction{};
    EngineQueueProgramBank* bank = nullptr;
    PlayableControlReason failure = PlayableControlReason::None;
    std::uint64_t streamFloor = 0;
    LogicCommitSequence streamTicket = 0;
    LogicCommitSequence pendingMediaTicket = 0;
    SelectionDeltaRefV1 selection{};
    PlayableInstanceHandle precedingChild = 0;
    std::uint64_t precedingEpoch = 0;
    std::uint32_t ordinal = 0;
};

struct EngineQueueProgramBankBody : EngineQueueScheduleColumns {
    EnginePreparedLoopSound followingLoopSound{};
    static constexpr std::size_t kProgramCapacity = 2u * kMaxKnownScheduleLeaves;
    static constexpr std::size_t kEventsPerProgram = 2u;
    static constexpr std::size_t kEventCapacity = kEventsPerProgram * kProgramCapacity;
    std::array<TimelineProgramView, 2> aggregateRuntimes{};
    std::array<ProgramView, 2> aggregateSchedules{};
    std::array<CurveLUT, 2> curves{};
    std::array<const CurveLUT*, 2> originalCurves{};
    std::array<ArmGroupToken, 2> groups{};
    TransitionInstanceToken transition{};
    PlayableInstanceHandle supersededRoot = 0;
    PlayableInstanceHandle logicalChild = 0;
    std::uint64_t supersededEpoch = 0;
    std::uint32_t programCount = 0;
    std::uint32_t eventCount = 0;
    std::uint32_t curveCount = 0;
    std::uint32_t aggregateCount = 0;
    bool occupied = false;
    bool published = false;
    bool heldByOwner = false;
};

// Lifetime issuance and return belong to the serialized logic producer.
// Bank storage stays at its original fixed Engine address for every loan.
struct EngineQueueProgramBank : EngineQueueProgramBankBody {
    QueueContinuationLane continuationLane;
    EngineQueueChainFuture chain;
    EngineQueueScheduleStorage::Loan scheduleStorageLoan;
    std::atomic<ProgramGeneration> cancelledStartGeneration{0};
    TimelineProgramReadFence readFence;
    class OriginalReservation {
    public:
        OriginalReservation() noexcept = default;
        ~OriginalReservation() { Release(); }
        OriginalReservation(const OriginalReservation&) = delete;
        OriginalReservation& operator=(const OriginalReservation&) = delete;
        OriginalReservation(OriginalReservation&& other) noexcept { Take(other); }
        OriginalReservation& operator=(OriginalReservation&& other) noexcept {
            if (this != &other) { Release(); Take(other); }
            return *this;
        }
        bool Valid() const noexcept { return owner_ != nullptr && owner_->Matches(*this); }
        std::uint64_t Generation() const noexcept { return Valid() ? generation_ : 0; }
        void Release() noexcept {
            if (owner_ != nullptr) {
                const bool valid = owner_->Matches(*this);
                assert(valid);
                if (valid) owner_->originalReservationMarker_ = 0;
            }
            owner_ = nullptr; generation_ = 0; marker_ = 0;
        }
    private:
        friend struct EngineQueueProgramBank;
        void Take(OriginalReservation& other) noexcept {
            owner_ = other.owner_; generation_ = other.generation_; marker_ = other.marker_;
            other.owner_ = nullptr; other.generation_ = 0; other.marker_ = 0;
        }
        EngineQueueProgramBank* owner_ = nullptr;
        std::uint64_t generation_ = 0;
        std::uint64_t marker_ = 0;
    };

    class OriginalLifetimePin {
    public:
        OriginalLifetimePin() noexcept = default;
        ~OriginalLifetimePin() { Release(); }
        OriginalLifetimePin(const OriginalLifetimePin&) = delete;
        OriginalLifetimePin& operator=(const OriginalLifetimePin&) = delete;
        OriginalLifetimePin(OriginalLifetimePin&& other) noexcept { Take(other); }
        OriginalLifetimePin& operator=(OriginalLifetimePin&& other) noexcept {
            if (this != &other) { Release(); Take(other); }
            return *this;
        }
        bool Valid() const noexcept { return owner_ != nullptr && owner_->Matches(*this); }
        std::uint64_t Generation() const noexcept { return Valid() ? generation_ : 0; }
        bool Borrow(OriginalLifetimePin* out) const noexcept {
            return Valid() && owner_->IssuePin(generation_, out);
        }
        void Release() noexcept {
            if (owner_ != nullptr) {
                const bool valid = owner_->Matches(*this);
                assert(valid);
                if (valid) --owner_->originalLifetimePinCount_;
            }
            owner_ = nullptr; generation_ = 0; marker_ = 0;
        }
    private:
        friend struct EngineQueueProgramBank;
        void Take(OriginalLifetimePin& other) noexcept {
            owner_ = other.owner_; generation_ = other.generation_; marker_ = other.marker_;
            other.owner_ = nullptr; other.generation_ = 0; other.marker_ = 0;
        }
        EngineQueueProgramBank* owner_ = nullptr;
        std::uint64_t generation_ = 0;
        std::uint64_t marker_ = 0;
    };

    EngineQueueProgramBank() noexcept = default;
    ~EngineQueueProgramBank() {
        assert(originalReservationMarker_ == 0 && originalLifetimePinCount_ == 0);
    }
    EngineQueueProgramBank(const EngineQueueProgramBank&) = delete;
    EngineQueueProgramBank& operator=(const EngineQueueProgramBank&) = delete;
    EngineQueueProgramBank(EngineQueueProgramBank&&) = delete;
    EngineQueueProgramBank& operator=(EngineQueueProgramBank&&) = delete;

    bool TryReserve(OriginalReservation* out = nullptr) noexcept {
        if (occupied || HasOriginalLifetimeOwners() || generation_ == UINT64_MAX ||
            (out != nullptr && out->owner_ != nullptr)) return false;
        ++generation_;
        occupied = true;
        if (out != nullptr) {
            originalReservationMarker_ = generation_;
            out->owner_ = this; out->generation_ = generation_; out->marker_ = generation_;
        }
        return true;
    }

    bool IssueLifetimePin(const OriginalReservation& original, OriginalLifetimePin* out) noexcept {
        return Matches(original) && IssuePin(original.generation_, out);
    }

    bool HasOriginalLifetimeOwners() const noexcept {
        return originalReservationMarker_ != 0 || originalLifetimePinCount_ != 0;
    }
    std::uint64_t Generation() const noexcept { return generation_; }

    bool HasOriginalOwnersOtherThan(const OriginalReservation& reservation,
        const OriginalLifetimePin& baseline) const noexcept {
        return !Matches(reservation) || !Matches(baseline) ||
            originalLifetimePinCount_ != 1u;
    }
    bool TryResetOriginalStorage(OriginalReservation& reservation,
        OriginalLifetimePin& baseline) noexcept {
        if (HasOriginalOwnersOtherThan(reservation, baseline) ||
            chain.retiringPredecessor.generation != 0) return false;
        // The serialized producer has already passed the actual reader/fence guards.
        baseline.Release();
        reservation.Release();
        const bool reset = TryResetStorage();
        assert(reset);
        return reset;
    }

    // Callers still own the actual program/observer/read-fence qualification.
    bool TryResetStorage() noexcept {
        if (followingLoopSound.bank != nullptr || HasOriginalLifetimeOwners() || continuationLane.Active() || chain.original.Valid() ||
            chain.following != nullptr || chain.sourceReader.Valid() ||
            chain.retiringPredecessor.generation != 0) return false;
        chain = {};
        followingLoopSound = {};
        for (const auto token : members) if (token.Valid()) return false;
        scheduleStorageLoan.Reset();
        programCount = 0; eventCount = 0; curveCount = 0; aggregateCount = 0;
        groups = {}; transition = {};
        supersededRoot = 0; logicalChild = 0; supersededEpoch = 0;
        cancelledStartGeneration.store(0, std::memory_order_relaxed);
        readFence.ResetAfterSafeRetirement();
        occupied = false; published = false; heldByOwner = false;
        return true;
    }

    bool TryCancelAlias(EngineQueueProgramBank*& alias) noexcept {
        if (alias != this) return false;
        if (!published && !TryResetStorage()) return false;
        alias = nullptr;
        return true;
    }

private:
    friend struct EngineQueueProgramBankTestAccess;
    bool Matches(const OriginalReservation& original) const noexcept {
        return original.owner_ == this && occupied && original.generation_ == generation_ &&
            original.marker_ != 0 && original.marker_ == originalReservationMarker_;
    }
    bool Matches(const OriginalLifetimePin& original) const noexcept {
        return original.owner_ == this && occupied && original.generation_ == generation_ &&
            original.marker_ != 0 && original.marker_ <= lastLifetimePinMarker_ &&
            originalLifetimePinCount_ != 0;
    }
    bool IssuePin(std::uint64_t generation, OriginalLifetimePin* out) noexcept {
        if (!occupied || generation != generation_ || out == nullptr || out->owner_ != nullptr ||
            originalLifetimePinCount_ == UINT32_MAX || lastLifetimePinMarker_ == UINT64_MAX)
            return false;
        ++originalLifetimePinCount_;
        out->owner_ = this; out->generation_ = generation_;
        out->marker_ = ++lastLifetimePinMarker_;
        return true;
    }
    std::uint64_t generation_ = 0;
    std::uint64_t originalReservationMarker_ = 0;
    std::uint64_t lastLifetimePinMarker_ = 0;
    std::uint32_t originalLifetimePinCount_ = 0;
};

struct EngineQueueProgramRange {
    std::uint32_t first = 0;
    std::uint32_t count = 0;

    std::span<ProgramView> Resolve(EngineQueueProgramBank* bank) const noexcept {
        if (bank == nullptr || !bank->occupied || bank->programCount > bank->schedules.size() ||
            first > bank->programCount || count > bank->programCount - first) return {};
        return std::span{bank->schedules}.subspan(first, count);
    }
};

struct EngineMonitorSelection {
#if HARKEN_ENGINE_DEV
    VoiceLedger::MonitorSelection observation{};
    TimelineArmToken arm{};
#endif
};

struct VariableControlMemberCompletion {
    PlayableInstanceHandle leafInstance = 0;
    std::uint64_t leafEpoch = 0;
    SourceTerminalToken source{};
    bool resourcesRetired = false;
    SourceTerminalPayload completedSource{};
    std::uint64_t sourceCompletionSequence = 0;
    std::uint64_t sourceReleaseSequence = 0;
    VnVoiceHandle sourceRender = 0;
    TimelineArmToken sourceStartArm{};
    std::uint64_t sourceStartedBlockSequence = 0;
    std::uint64_t sourceActualStartFrame = UINT64_MAX;
    std::uint64_t sourceArmTombstoneSequence = 0;
};

struct EnginePlayableServiceToken {
    std::uint32_t slot = UINT32_MAX;
    std::uint64_t generation = 0;
    bool Valid() const noexcept { return slot != UINT32_MAX && generation != 0; }
    bool operator==(const EnginePlayableServiceToken&) const noexcept = default;
};

struct EngineInitialQueueTimingMember {
    EnginePlayableServiceToken service{};
    EngineQueueProgramBank* successorBank = nullptr;
    UnplacedBatchCredit credit{};
    std::uint64_t oldEntryFrame = 0;
    std::uint64_t newEntryFrame = 0;
    std::uint64_t newCompletionFrame = 0;
    std::uint64_t newZeroWorkCompletionFrame = 0;
    std::uint64_t oldSuccessorZeroWorkCompletionFrame = 0;
    std::uint64_t newSuccessorZeroWorkCompletionFrame = 0;
    bool successorHasZeroWorkCompletion = false;
    std::uint64_t newTransitionEndFrame = 0;
    TransitionInstanceToken privateTimingTransition{};
    std::uint64_t oldTransitionAudibleFrame = 0;
    std::uint64_t oldTransitionLockBlock = 0;
    std::uint64_t newTransitionAudibleFrame = 0;
    std::uint64_t newTransitionLockBlock = 0;
    std::array<std::uint64_t, 3> newGroupFrames{};
    std::uint32_t groupCount = 0;
    std::uint32_t transactionCount = 0;
    std::size_t firstProgram = 0;
    std::size_t firstGroup = 0;
    std::uint32_t currentLeafCount = 0;
    std::uint32_t successorLeafCount = 0;
    KnownCompletionPredicateV1 currentCompletion{};
    KnownCompletionPredicateV1 successorCompletion{};
    bool currentCompletionBound = false;
    bool successorCompletionBound = false;
    QueueInstanceToken queue{};
    ConditionalQueueVersionToken conditional{};
    DecisionToken decision{};
    OccurrenceToken currentOccurrence{};
    std::uint64_t conditionalLogicalStartFrame = 0;
    std::uint64_t conditionalLogicalCompletionFrame = 0;
};

struct EngineInitialQueueTimingEvent {
    const EventTemplate* frozen = nullptr;
    const TimelineEventPayload* payload = nullptr;
    EnginePlayableServiceToken holder{};
    std::size_t programIndex = 0;
    std::uint64_t relativeFrame = 0;
    std::uint64_t newExecuteFrame = 0;
    std::uint64_t newEnvelopeStartFrame = 0;
    std::uint64_t newEnvelopeEndFrame = 0;
};

struct EngineInitialQueueStartMirror {
    std::uint32_t startEventOffset = UINT32_MAX;
    std::uint32_t successorProgramIndex = UINT32_MAX;
    std::uint8_t successorMirrorPlane = 0;
    std::uint32_t successorBankAggregate = UINT32_MAX;
    std::uint64_t oldPhysicalStartFrame = 0;
    std::uint64_t oldCopiedAnchorFrame = 0;
    std::uint64_t newCopiedAnchorFrame = 0;
    std::uint64_t oldAggregateAnchorFrame = 0;
    std::uint64_t newAggregateAnchorFrame = 0;
    std::uint64_t oldBankAggregateAnchorFrame = 0;
    std::uint64_t newBankAggregateAnchorFrame = 0;
    KnownCompletionPredicateV1 oldPhysicalCompletion{};
    KnownCompletionPredicateV1 newPhysicalCompletion{};
    bool physicalCompletionBound = false;
    bool retainedOriginalSuccessor = false;
};

struct EngineInitialQueueTimingProgram {
    const ProgramView* frozen = nullptr;
    std::uint64_t newEntryFrame = 0;
    std::uint64_t newArmStartFrame = 0;
    std::uint64_t newArmDeadline = 0;
    TimelineArmToken arm{};
    std::size_t firstEvent = 0;
    std::uint32_t eventCount = 0;
    EngineInitialQueueStartMirror startMirror{};
};

struct EngineFrontierQueueCurrentOwnerContext;
struct EngineFrontierQueueInitialDecisionContext;

struct EngineInitialQueueEntryDecisionOwner {
    ActionFiringHandle root = 0;
    EnginePlayableServiceToken service{};
    PlayableInstanceHandle owner = 0;
    std::uint64_t ownerEpoch = 0;
    std::uint64_t invocationGeneration = 0;
    PreparedDecisionReservation reservation{};
    EngineFrontierQueueCurrentOwnerContext* borrowedCurrent = nullptr;
    DecisionToken committed{};
    bool transferred = false;
};

struct EnginePlayablePartitionToken {
    std::uint32_t slot = UINT32_MAX;
    std::uint64_t generation = 0;
    bool Valid() const noexcept { return slot != UINT32_MAX && generation != 0; }
};

struct EnginePlayableServiceReference {
    EnginePlayableServiceToken token{};
    PlayableInstanceHandle owner = 0;
    std::uint64_t epoch = 0;
    std::uint64_t invocationGeneration = 0;
    bool Valid() const noexcept {
        return token.Valid() && owner != 0 && epoch != 0 && invocationGeneration != 0;
    }
};

struct EnginePlayableMemberReference {
    EnginePlayableServiceReference service{};
    std::uint64_t partitionGeneration = 0;
    std::uint32_t memberOffset = UINT32_MAX;
    PlayableInstanceHandle leaf = 0;
    std::uint64_t leafEpoch = 0;
    std::uint32_t authoredChildOrdinal = 0;
};

// Installed relations retain the target generation; owner facts belong to that service.
struct EnginePlayableMemberRelation {
    EnginePlayableServiceToken service{};
    PlayableInstanceHandle leaf = 0;
    std::uint64_t leafEpoch = 0;
    std::uint32_t logicalOffset = 0;
    std::uint32_t memberOffset = UINT32_MAX;
    std::uint32_t authoredChildOrdinal = 0;
    std::uint32_t next = UINT32_MAX;
};

struct EngineMemberProgramToken {
    std::uint32_t slot = UINT32_MAX;
    std::uint64_t generation = 0;
    bool Valid() const noexcept { return slot != UINT32_MAX && generation != 0; }
    bool operator==(const EngineMemberProgramToken&) const noexcept = default;
};

struct EngineMemberProgramRecord {
    std::array<TimelineEventPayload, 2> payloads{};
    std::array<EventTemplate, 2> events{};
    TimelineProgramView runtime{};
    ProgramView schedule{};
    EnginePlayableMemberReference member{};
    EnginePlayableMemberToken memberToken{};
    TimelineProgramReadFence readFence;
    std::uint64_t generation = 0;
    bool directoryOwned = false;
    bool occupied = false;
};

struct EngineControlProgramRecord {
    TimelineEventPayload payload{};
    EventTemplate event{};
    TimelineProgramView runtime{};
    ProgramView schedule{};
    EnginePlayableServiceToken service{};
    bool reserved = false;
};

struct EnginePlayableMemberRecord {
    CapturedTimelineVoiceInstall voice{};
    PlayableRefV1 leaf{};
    TimelineArmToken arm{};
    HARKEN_MONITOR_FIELD EngineMonitorSelection monitorSelection{};
    VnVoiceHandle render = 0;
    VoiceReleaseObserver release{};
    VariableControlMemberCompletion completion{};
    OccurrenceToken occurrence{};
    KnownCompletionPredicateV1 nativeCompletion{};
    std::uint64_t startFrame = 0;
    std::uint32_t postSourceTailFrames = 0;
    EnginePlayableServiceToken service{};
    std::uint64_t partitionGeneration = 0;
    std::uint64_t generation = 0;
    std::uint32_t physicalSlot = UINT32_MAX;
    std::uint32_t programOwners = 0;
    std::uint8_t dynamic = 0;
    bool primaryOwned = false;
    bool retirePrimary = false;
    bool occupied = false;
};

struct EngineQueueDeferredSourceObservation {
    EnginePlayableMemberReference member{};
    TimelineArmToken arm{};
    TimelineArmObservation observation{};
    EnginePlayableServiceReference service{};
};

namespace detail { struct EnginePlayablePartitionTestAccess; struct EngineOriginalServiceStorageTestAccess; }

class EnginePlayablePartitionPool {
    struct Slot;
public:
    class ReservationInput {
    public:
        ReservationInput() noexcept = default;
        ReservationInput(const ReservationInput&) noexcept = default;
        ReservationInput(ReservationInput&& other) noexcept : ReservationInput(other) {}
        ReservationInput& operator=(const ReservationInput& other) noexcept;
        ReservationInput& operator=(ReservationInput&& other) noexcept { return *this = other; }
        bool Reset() noexcept;
        bool Valid() const noexcept { return pool_ != nullptr && token_.Valid() && owner_.Valid(); }
        EnginePlayablePartitionPool* Pool() const noexcept { return pool_; }
        EnginePlayablePartitionToken Token() const noexcept { return token_; }
        EnginePlayableServiceToken Owner() const noexcept { return owner_; }
    private:
        friend class EnginePlayablePartitionPool;
        EnginePlayablePartitionPool* pool_ = nullptr;
        EnginePlayablePartitionToken token_{};
        EnginePlayableServiceToken owner_{};
    };
    class OriginalStoragePin {
    public:
        OriginalStoragePin() noexcept = default;
        ~OriginalStoragePin() { Return(); }
        OriginalStoragePin(const OriginalStoragePin&) = delete;
        OriginalStoragePin& operator=(const OriginalStoragePin&) = delete;
        OriginalStoragePin(OriginalStoragePin&& other) noexcept { *this = std::move(other); }
        OriginalStoragePin& operator=(OriginalStoragePin&& other) noexcept;
        bool Valid() const noexcept;
        void Return() noexcept;
    private:
        friend class EnginePlayablePartitionPool;
        EnginePlayablePartitionPool* pool_ = nullptr;
        Slot* slot_ = nullptr;
        EnginePlayablePartitionToken token_{};
        EnginePlayableServiceToken owner_{};
        std::uint64_t marker_ = 0;
        bool baseline_ = false;
    };
    class PreparedCommitProof {
    public:
        PreparedCommitProof() noexcept = default;
        ~PreparedCommitProof() { Release(); }
        PreparedCommitProof(const PreparedCommitProof&) = delete;
        PreparedCommitProof& operator=(const PreparedCommitProof&) = delete;
        PreparedCommitProof(PreparedCommitProof&& other) noexcept { *this = std::move(other); }
        PreparedCommitProof& operator=(PreparedCommitProof&& other) noexcept;
        bool Valid() const noexcept;
        bool Associated(const ReservationInput& original) const noexcept;
        void Release() noexcept;
    private:
        friend class EnginePlayablePartitionPool;
        EnginePlayablePartitionPool* pool_ = nullptr;
        Slot* slot_ = nullptr;
        EnginePlayablePartitionToken token_{};
        EnginePlayableServiceToken owner_{};
    };

    explicit EnginePlayablePartitionPool(std::uint32_t memberStride = 1) noexcept
        : maxAddressableRows_(UINT32_MAX / std::max(1u, memberStride)) {}
    bool PrepareStorage(std::uint32_t count) noexcept {
        return count <= maxAddressableRows_ && slots_.ConstructThrough(count);
    }
    ~EnginePlayablePartitionPool() {
        for (const auto& slot : slots_) assert(slot.originalStorageLoans == 0);
    }
    EnginePlayablePartitionPool(const EnginePlayablePartitionPool&) = delete;
    EnginePlayablePartitionPool& operator=(const EnginePlayablePartitionPool&) = delete;
    EnginePlayablePartitionPool(EnginePlayablePartitionPool&&) = delete;
    EnginePlayablePartitionPool& operator=(EnginePlayablePartitionPool&&) = delete;

    EnginePlayablePartitionToken Reserve(EnginePlayableServiceToken owner,
        ReservationInput* output = nullptr, OriginalStoragePin* original = nullptr) noexcept {
        if (!owner.Valid() || (output != nullptr && output->Valid()) ||
            (original != nullptr && (original->pool_ != nullptr ||
                                    nextOriginalStorageMarker_ == UINT64_MAX))) return {};
        for (const auto& slot : slots_) {
            if (slot.occupied && slot.owner == owner) return {};
        }
        const auto count = slots_.size();
        auto index = next_;
        for (std::uint32_t visited = 0; visited < count; ++visited) {
            const auto& candidate = slots_[index];
            if (!candidate.occupied && !candidate.quarantined) break;
            index = (index + 1u) % count;
            if (visited + 1u == count) index = count;
        }
        if (index == count && (count == UINT32_MAX || !PrepareStorage(count + 1u))) return {};
        auto& slot = slots_[index];
        slot.owner = owner;
        slot.occupied = true;
        slot.committed = false;
        slot.published = false;
        slot.retiring = false;
        slot.retirementSequence = 0;
        slot.commitHeld = false;
        slot.preparingCommitOwned = true;
        slot.originalOwner = owner;
        assert(slot.originalStorageLoans == 0);
        slot.originalStorageMarker = original == nullptr ? 0 : ++nextOriginalStorageMarker_;
        slot.originalStorageLoans = original == nullptr ? 0 : 1;
        next_ = (index + 1u) % slots_.size();
        const EnginePlayablePartitionToken token{static_cast<std::uint32_t>(index), slot.generation};
        if (output != nullptr) {
            output->pool_ = this;
            output->token_ = token;
            output->owner_ = owner;
        }
        if (original != nullptr) {
            original->pool_ = this;
            original->slot_ = &slot;
            original->token_ = token;
            original->owner_ = owner;
            original->marker_ = slot.originalStorageMarker;
            original->baseline_ = true;
        }
        return token;
    }

    bool BorrowOriginalStorage(const OriginalStoragePin& original,
        OriginalStoragePin* output) noexcept {
        if (output == nullptr || output->pool_ != nullptr || original.pool_ != this ||
            !original.Valid() || original.slot_->originalStorageLoans == UINT32_MAX) return false;
        ++original.slot_->originalStorageLoans;
        output->pool_ = this;
        output->slot_ = original.slot_;
        output->token_ = original.token_;
        output->owner_ = original.owner_;
        output->marker_ = original.marker_;
        output->baseline_ = false;
        return true;
    }

    bool OriginalStorageIssuerExhausted() const noexcept { return nextOriginalStorageMarker_ == UINT64_MAX; }

    bool OriginalStorageReclaimReady(const OriginalStoragePin& own) const noexcept {
        return own.pool_ == this && own.baseline_ && own.Valid() &&
            own.slot_->originalStorageLoans == 1;
    }

    bool OriginalStorageMatches(const OriginalStoragePin& actual,
        EnginePlayablePartitionToken token, EnginePlayableServiceToken owner) const noexcept {
        return actual.pool_ == this && actual.Valid() && actual.token_.slot == token.slot &&
            actual.token_.generation == token.generation && actual.owner_ == owner;
    }

    bool Owns(EnginePlayablePartitionToken token,
              EnginePlayableServiceToken owner) const noexcept {
        return token.Valid() && token.slot < slots_.size() &&
            slots_[token.slot].occupied && slots_[token.slot].generation == token.generation &&
            slots_[token.slot].owner == owner;
    }

    EnginePlayableServiceToken CaptureOwner(std::uint32_t partitionSlot) const noexcept {
        return partitionSlot < slots_.size() && slots_[partitionSlot].occupied
            ? slots_[partitionSlot].owner : EnginePlayableServiceToken{};
    }

    bool Commit(EnginePlayablePartitionToken token,
                EnginePlayableServiceToken owner) noexcept {
        if (!Owns(token, owner) || slots_[token.slot].retiring || slots_[token.slot].commitHeld) return false;
        slots_[token.slot].committed = true;
        slots_[token.slot].preparingCommitOwned = false;
        return true;
    }

    bool CommitProofHeld(EnginePlayablePartitionToken token,
                         EnginePlayableServiceToken owner) const noexcept {
        return Owns(token, owner) && slots_[token.slot].commitHeld;
    }

    bool ProvePreparedCommit(const ReservationInput& original, PreparedCommitProof* output) noexcept {
        if (output == nullptr || output->Valid() || original.pool_ != this ||
            !Owns(original.token_, original.owner_)) return false;
        auto& slot = slots_[original.token_.slot];
        if (slot.quarantined || slot.committed || slot.published || slot.retiring ||
            slot.retirementSequence != 0 || slot.commitHeld || !slot.preparingCommitOwned ||
            slot.originalOwner != original.owner_) return false;
        slot.commitHeld = true;
        output->pool_ = this;
        output->slot_ = &slot;
        output->token_ = original.token_;
        output->owner_ = original.owner_;
        return true;
    }

    static void ConsumePreparedCommit(PreparedCommitProof&& proof) noexcept {
        assert(proof.Valid());
        proof.slot_->committed = true;
        proof.slot_->preparingCommitOwned = false;
        proof.Release();
    }

    bool Cancel(EnginePlayablePartitionToken token,
                EnginePlayableServiceToken owner) noexcept {
        if (!Owns(token, owner) || slots_[token.slot].committed || slots_[token.slot].commitHeld ||
            slots_[token.slot].originalStorageLoans != 0) return false;
        Recycle(token.slot);
        return true;
    }

    bool RollbackCommit(EnginePlayablePartitionToken token,
                        EnginePlayableServiceToken owner) noexcept {
        if (!Owns(token, owner) || slots_[token.slot].published || slots_[token.slot].commitHeld) return false;
        slots_[token.slot].committed = false;
        return true;
    }

    bool Publish(EnginePlayablePartitionToken token,
                 EnginePlayableServiceToken owner) noexcept {
        if (!Owns(token, owner) || !slots_[token.slot].committed || slots_[token.slot].commitHeld) return false;
        slots_[token.slot].published = true;
        return true;
    }

    bool Published(EnginePlayablePartitionToken token,
                   EnginePlayableServiceToken owner) const noexcept {
        return Owns(token, owner) && slots_[token.slot].published;
    }

    bool PrivateCommitted(EnginePlayablePartitionToken token,
                          EnginePlayableServiceToken owner) const noexcept {
        return Owns(token, owner) && slots_[token.slot].committed &&
            !slots_[token.slot].published && !slots_[token.slot].retiring &&
            !slots_[token.slot].commitHeld && !slots_[token.slot].preparingCommitOwned;
    }

    bool BeginRetirement(EnginePlayablePartitionToken token,
                         EnginePlayableServiceToken owner,
                         std::uint64_t completedSequence) noexcept {
        if (!Owns(token, owner) || !slots_[token.slot].committed || slots_[token.slot].commitHeld) return false;
        auto& slot = slots_[token.slot];
        if (!slot.retiring) {
            slot.retiring = true;
            slot.retirementSequence = completedSequence;
        }
        return true;
    }

    bool CanRelease(EnginePlayablePartitionToken token,
                    EnginePlayableServiceToken owner,
                    std::uint64_t completedSequence) const noexcept {
        return Owns(token, owner) && !slots_[token.slot].commitHeld && (!slots_[token.slot].committed ||
            (slots_[token.slot].retiring &&
             completedSequence > slots_[token.slot].retirementSequence));
    }

    bool DeferRetirement(EnginePlayablePartitionToken token,
                         EnginePlayableServiceToken owner,
                         std::uint64_t completedSequence) noexcept {
        if (!Owns(token, owner) || !slots_[token.slot].retiring || slots_[token.slot].commitHeld) return false;
        slots_[token.slot].retirementSequence = completedSequence;
        return true;
    }

    bool Release(EnginePlayablePartitionToken token,
                 EnginePlayableServiceToken owner,
                 std::uint64_t completedSequence) noexcept {
        if (!CanRelease(token, owner, completedSequence) ||
            slots_[token.slot].originalStorageLoans != 0) return false;
        Recycle(token.slot);
        return true;
    }

    std::uint32_t OccupiedCount() const noexcept {
        return static_cast<std::uint32_t>(std::count_if(slots_.begin(), slots_.end(),
            [](const Slot& slot) { return slot.occupied; }));
    }

    std::uint32_t Capacity() const noexcept { return static_cast<std::uint32_t>(slots_.size()); }
    std::size_t StorageBytes() const noexcept { return slots_.RequestedBytes(); }

private:
    friend struct detail::EnginePlayablePartitionTestAccess;
    struct Slot {
        EnginePlayableServiceToken owner{};
        EnginePlayableServiceToken originalOwner{};
        std::uint64_t generation = 1;
        std::uint64_t retirementSequence = 0;
        bool occupied = false;
        bool committed = false;
        bool published = false;
        bool retiring = false;
        bool quarantined = false;
        bool commitHeld = false;
        bool preparingCommitOwned = false;
        std::uint64_t originalStorageMarker = 0;
        std::uint32_t originalStorageLoans = 0;
    };
    void Recycle(std::uint32_t index) noexcept {
        auto& slot = slots_[index];
        assert(slot.originalStorageLoans == 0);
        slot.originalStorageMarker = 0;
        slot.owner = {};
        slot.occupied = false;
        slot.committed = false;
        slot.published = false;
        slot.retiring = false;
        slot.retirementSequence = 0;
        slot.originalOwner = {};
        slot.commitHeld = false;
        slot.preparingCommitOwned = false;
        if (slot.generation == UINT64_MAX) slot.quarantined = true;
        else ++slot.generation;
    }
    const std::uint32_t maxAddressableRows_;
    GrowingRowStorage<Slot> slots_;
    std::size_t next_ = 0;
    std::uint64_t nextOriginalStorageMarker_ = 0;
};

inline EnginePlayablePartitionPool::ReservationInput&
EnginePlayablePartitionPool::ReservationInput::operator=(const ReservationInput& other) noexcept {
    if (this == &other || (pool_ != nullptr && pool_->CommitProofHeld(token_, owner_))) return *this;
    pool_ = other.pool_;
    token_ = other.token_;
    owner_ = other.owner_;
    return *this;
}

inline bool EnginePlayablePartitionPool::ReservationInput::Reset() noexcept {
    if (pool_ != nullptr && pool_->CommitProofHeld(token_, owner_)) return false;
    pool_ = nullptr;
    token_ = {};
    owner_ = {};
    return true;
}

inline EnginePlayablePartitionPool::PreparedCommitProof&
EnginePlayablePartitionPool::PreparedCommitProof::operator=(PreparedCommitProof&& other) noexcept {
    if (this == &other) return *this;
    Release();
    pool_ = other.pool_;
    slot_ = other.slot_;
    token_ = other.token_;
    owner_ = other.owner_;
    other.pool_ = nullptr;
    other.slot_ = nullptr;
    other.token_ = {};
    other.owner_ = {};
    return *this;
}

inline bool EnginePlayablePartitionPool::PreparedCommitProof::Valid() const noexcept {
    return pool_ != nullptr && slot_ != nullptr && slot_->commitHeld && pool_->Owns(token_, owner_);
}

inline bool EnginePlayablePartitionPool::PreparedCommitProof::Associated(
    const ReservationInput& original) const noexcept {
    return Valid() && pool_ == original.Pool() && token_.slot == original.Token().slot &&
        token_.generation == original.Token().generation && owner_ == original.Owner();
}

inline void EnginePlayablePartitionPool::PreparedCommitProof::Release() noexcept {
    if (slot_ != nullptr) slot_->commitHeld = false;
    pool_ = nullptr;
    slot_ = nullptr;
    token_ = {};
    owner_ = {};
}

inline EnginePlayablePartitionPool::OriginalStoragePin&
EnginePlayablePartitionPool::OriginalStoragePin::operator=(OriginalStoragePin&& other) noexcept {
    if (this == &other) return *this;
    Return();
    pool_ = other.pool_;
    slot_ = other.slot_;
    token_ = other.token_;
    owner_ = other.owner_;
    marker_ = other.marker_;
    baseline_ = other.baseline_;
    other.pool_ = nullptr;
    other.slot_ = nullptr;
    other.token_ = {};
    other.owner_ = {};
    other.marker_ = 0;
    other.baseline_ = false;
    return *this;
}

inline bool EnginePlayablePartitionPool::OriginalStoragePin::Valid() const noexcept {
    return pool_ != nullptr && slot_ != nullptr && marker_ != 0 &&
        pool_->Owns(token_, owner_) && slot_ == &pool_->slots_[token_.slot] &&
        slot_->originalOwner == owner_ && slot_->originalStorageMarker == marker_ &&
        slot_->originalStorageLoans != 0;
}

inline void EnginePlayablePartitionPool::OriginalStoragePin::Return() noexcept {
    if (pool_ != nullptr) {
        assert(Valid());
        if (Valid()) --slot_->originalStorageLoans;
    }
    pool_ = nullptr;
    slot_ = nullptr;
    token_ = {};
    owner_ = {};
    marker_ = 0;
    baseline_ = false;
}
} // namespace harken
