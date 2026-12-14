#pragma once

#include "../BusEffectSettings.h"
#include "../EngineNativeVoiceSide.h"
#include "../EngineQueueScheduleStorage.h"
#include "../PackLogicStore.h"
#include "../PlayableRuntime.h"
#include "../PreparedSingleCurrentOriginBundle.h"
#include "../TopologySlotPlan.h"
#include "../action/ActionState.h"
#include "../action/EntryState.h"
#include "../schedule/ScheduleState.h"
#include "../schedule/TimelineService.h"
#include "InstanceStorage.h"
#include "PlayableServiceRow.h"
#include "ServiceStorage.h"
#include "harken/core/ActionCooldownTable.h"
#include "harken/core/ActionFiringTable.h"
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
#include "harken/core/PrivateSelectedQueueFutureCalendar.h"
#include "harken/core/QueueRuntime.h"
#include "harken/core/ScheduledTransactionPool.h"
#include "harken/core/StableSlotStorage.h"
#include "harken/core/TimelineArmTable.h"
#include "harken/core/TransitionInstancePool.h"
#include "harken/core/VariableControlRuntime.h"
#include "harken/core/VoiceLedger.h"
#include "harken/media/StreamManager.h"
#include "harken/param/BindingTable.h"
#include "harken/param/MeterProbe.h"
#include "harken/param/VariableService.h"
#include "harken/render/BuiltinEffects.h"
#include "harken/render/EffectPool.h"
#include "harken/render/MixerLoop.h"
#include "harken/render/OriginalSourceSubmission.h"
#include "harken/render/VoicePool.h"
#include "harken/render/VoiceTimelineSink.h"

namespace harken {
struct EngineTimelineStartScratch {
    StableRowStorage<EnginePreparedTimelineVoiceStart> starts;
    // Both complete leaf sides plus one coordinator program per frontier slice.
    StableRowStorage<PreparedTransactionBatch> transactions;
    StableRowStorage<CommandRecord> extraCommands;
    StableRowStorage<ImmediateLaneEvent> queueEvents;
    bool occupied = false;
    EngineImmediateRetryCleanup retryCleanup{};
};

inline constexpr std::size_t kMaxActionSelectionOwnerTokens =
    kSelectionPathNodeCapacity;
inline constexpr std::size_t kMaxActionDecisionOwnerTokens = 2u;
inline constexpr std::size_t kMaxActionOccurrenceOwnerTokens =
    2u * (1u + kMaxKnownScheduleLeaves);
inline constexpr std::size_t kMaxActionCompositeOwnerTokens = 2u;
inline constexpr std::size_t kMaxActionVoiceOwnerTokens =
    2u * kMaxKnownScheduleLeaves;
inline constexpr std::size_t kMaxActionQueueInstanceOwnerTokens = 2u;
inline constexpr std::size_t kMaxActionVariableControlOwnerTokens =
    kMaxKnownScheduleLeaves + 64u;
inline constexpr std::size_t kMaxActionPlayableTreeOwnerTokens =
    kMaxActionSelectionOwnerTokens + kMaxActionDecisionOwnerTokens +
    kMaxActionOccurrenceOwnerTokens + kMaxActionCompositeOwnerTokens +
    kMaxActionVoiceOwnerTokens + kMaxActionQueueInstanceOwnerTokens +
    (2u * kMaxActionVariableControlOwnerTokens) + 1u;
inline constexpr std::size_t kActionFinalOwnerFaultTokenCount = 1u;

static_assert(
    kMaxActionPlayableTreeOwnerTokens + kActionFinalOwnerFaultTokenCount <=
    PlayableTreeExecutor::kOwnerTokenCapacity,
    "PlayableTreeExecutor owner capacity must cover the largest Action tree");

enum class EngineFrontierAttemptPhase : std::uint8_t {
    Free, Preparing, PrivateCommitted, Published, PublishedStopping,
    PublishedGroupReclaim, CancelPending, Quarantined,
    PendingVariableChildren, PendingVariableChildrenSourcesCommitting,
    PendingVariableChildrenSourcesPrivateCommitted, PendingVariableChildrenCancelPending
};

// Keep allocator-owning objects alive across per-invocation metadata resets.
struct EngineFrontierServiceOwnerContext {
    Engine* engine = nullptr;
    EnginePlayableServiceReference service{};
};

enum class EngineInitialQueueDecisionProgress : std::uint8_t {
    Prepared, PrivateOpen, Retiring, Disposed, Transferred
};

struct EngineFrontierQueueInitialDecisionContext {
    EngineFrontierQueueCurrentOwnerContext* current = nullptr;
    EngineFrontierAttemptToken parent{};
    std::uint32_t queueIndex = UINT32_MAX;
};

// Stable native factory output, separate from scratch/row reuse. A context
// alias must still match its original full Composite token and native owner.
class EngineOriginalOccurrencePreparation {
public:
    EngineOriginalOccurrencePreparation() noexcept = default;
    EngineOriginalOccurrencePreparation(const EngineOriginalOccurrencePreparation&) = delete;
    EngineOriginalOccurrencePreparation& operator=(const EngineOriginalOccurrencePreparation&) = delete;
    EngineOriginalOccurrencePreparation(EngineOriginalOccurrencePreparation&&) noexcept = default;
    EngineOriginalOccurrencePreparation& operator=(EngineOriginalOccurrencePreparation&&) noexcept = default;
    const OccurrenceStatePool::OriginalStoragePin& OriginalStorage() const noexcept { return original_; }
    OccurrenceToken OriginalToken() const noexcept { return token_; }
private:
    friend struct Engine;
    Engine* receiver_ = nullptr;
    OccurrenceToken token_{};
    OccurrenceStatePool::OriginalStoragePin original_;
};

class EngineOriginalCompositeCompletionPreparation {
public:
    EngineOriginalCompositeCompletionPreparation() noexcept = default;
    EngineOriginalCompositeCompletionPreparation(const EngineOriginalCompositeCompletionPreparation&) = delete;
    EngineOriginalCompositeCompletionPreparation& operator=(const EngineOriginalCompositeCompletionPreparation&) = delete;
    EngineOriginalCompositeCompletionPreparation(EngineOriginalCompositeCompletionPreparation&&) noexcept = default;
    EngineOriginalCompositeCompletionPreparation& operator=(EngineOriginalCompositeCompletionPreparation&&) noexcept = default;
    const CompositeCompletionOwnerPool::OriginalLifetimePin& OriginalOwner() const noexcept { return original_; }
    CompositeCompletionOwnerToken OriginalToken() const noexcept { return token_; }
private:
    friend struct Engine;
    Engine* receiver_ = nullptr;
    CompositeCompletionOwnerToken token_{};
    CompositeCompletionOwnerPool::OriginalLifetimePin original_;
};

struct EngineFrontierQueueCurrentOwnerContext {
    Engine* engine = nullptr;
    EnginePlayableServiceReference service{};
    EngineOriginalCompositeCompletionPreparation* originalComposite = nullptr;
    PreparedDecisionReservation decision{};
    DecisionTable::PreparedTicketCommitProof originalSingleDecisionCommitProof{};
    bool decisionCommitted = false;
    bool canonicalInitial = false;
    bool initialDecisionRegistered = false;
    bool initialReservationRefused = false;
    DecisionToken canonicalDecision{};
    DecisionReserveRequest canonicalRequest{};
    LogicCommitSequence canonicalTicket = 0;
    EngineInitialQueueDecisionProgress canonicalProgress = EngineInitialQueueDecisionProgress::Prepared;
    EngineFrontierQueueInitialDecisionContext initialDecisionContext{};
    EnginePlayablePartitionToken canonicalPartition{};
    ActionFiringHandle canonicalRoot = 0;
    EffectiveQueueState canonicalCurrent{};
    EffectiveQueueState canonicalNext{};
    PlayableProgramKey canonicalSourceProgram{};
    PlayableProgramKey canonicalTargetProgram{};
    TimelineSemanticTarget canonicalSourceTarget{};
    VnVoiceHandle canonicalSourceRender = 0;
    std::uint64_t canonicalSourceStart = 0;
    std::uint64_t canonicalCompletion = 0;
    std::uint64_t canonicalSourcePhase = 0;
    std::uint64_t canonicalTargetEntry = 0;
    std::uint32_t canonicalRuleOrdinal = UINT32_MAX;
    TransitionFadeV1 canonicalSourceFade{};
    TransitionFadeV1 canonicalTargetFade{};
    ArmGroupToken canonicalResourceGroup{};
    TransitionInstanceToken canonicalResourceTransition{};
    EngineQueueProgramBank* canonicalResourceBank = nullptr;
    bool canonicalResourceExited = false;
    bool canonicalGroupExited = false;
    bool canonicalTransitionExited = false;
    bool canonicalResourcesAdopted = false;
    bool canonicalDecisionExited = false;
    bool sourceCompletionExited = false;
    OccurrenceToken occurrence{};
    bool occurrencePrepared = false;
    CompletionOwnerRef owner{};
    bool ownerPinned = false;
    std::array<EnginePreparedTimelineVoiceStart*, kMaxKnownScheduleLeaves> voices{};
    std::array<OccurrenceToken, kMaxKnownScheduleLeaves> leafOccurrences{};
    std::array<bool, kMaxKnownScheduleLeaves> leafPrepared{};
    CompositeCompletionOwnerToken composite{};
    bool compositePrepared = false;
    std::uint32_t leafCount = 0;
    std::uint32_t mutationCount = 0;
};

struct EngineFrontierQueueBindingOwnerContext {
    EngineFrontierQueueCurrentOwnerContext* current = nullptr;
};

struct EngineFrontierQueueEntryDecisionOwnerContext {
    Engine* engine = nullptr;
    EngineFrontierAttemptToken parent{};
    std::uint32_t queueIndex = UINT32_MAX;
    ActionFiringHandle root = 0;
    std::uint64_t attemptGeneration = 0;
    EngineInitialQueueEntryDecisionOwner owner{};
    bool registered = false;
};

struct EngineQueueInstanceOwnerContext {
    Engine* engine = nullptr;
    EnginePlayableServiceReference service{};
    PreparedQueueInstanceV1 prepared{};
    bool committed = false;
};

struct EngineFrontierQueueOwnerContext : EngineQueueInstanceOwnerContext {
    const ContainerProgramViewV3* program = nullptr;
    EffectiveQueueState initial{};
    EffectiveQueueState next{};
    bool hasSuccessor = false;
    EngineFrontierQueueCurrentOwnerContext current{};
    EngineFrontierQueueBindingOwnerContext binding{};
    EngineFrontierQueueEntryDecisionOwnerContext entryDecision{};
};

// Audible retarget leaves belong to PreparedTimelineStarts. Only a zero-work
// current needs its own decision and occurrence in the subtree preparation.
struct EngineRetargetQueueOwnerContext : EngineQueueInstanceOwnerContext {
    struct Current {
        PreparedDecisionReservation decision{};
        OccurrenceToken occurrence{};
        bool active = false;
        bool decisionCommitted = false;
        bool occurrencePrepared = false;
    } current;
};

// Directory growth never moves a record or its embedded callback identities.
class EngineQueueRoleDirectory {
public:
    EngineQueueRoleDirectory() noexcept = default;
    EngineQueueRoleDirectory(const EngineQueueRoleDirectory&) = delete;
    EngineQueueRoleDirectory& operator=(const EngineQueueRoleDirectory&) = delete;
    EngineQueueRoleDirectory(EngineQueueRoleDirectory&& other) noexcept { records_.swap(other.records_); }
    EngineQueueRoleDirectory& operator=(EngineQueueRoleDirectory&& other) noexcept {
        if (this != &other) {
            EngineQueueRoleDirectory incoming(std::move(other));
            records_.swap(incoming.records_);
        }
        return *this;
    }

    template<class AllowAllocation>
    EngineFrontierQueueOwnerContext* Acquire(std::uint32_t index, std::uint32_t limit,
        bool allowGrowth, AllowAllocation&& allowAllocation) noexcept {
        if (index >= limit) return nullptr;
        if (index < records_.size()) return records_[index].get();
        if (!allowGrowth || index != records_.size()) return nullptr;
        try {
            if (records_.size() == records_.capacity()) {
                if (!allowAllocation()) return nullptr;
                const auto next = std::min<std::size_t>(limit,
                    records_.empty() ? 1u : records_.size() * 2u);
                records_.reserve(next);
            }
            if (!allowAllocation()) return nullptr;
            std::unique_ptr<EngineFrontierQueueOwnerContext> record(
                new (std::nothrow) EngineFrontierQueueOwnerContext{});
            if (!record) detail::RecordLogicAllocFailure(detail::LogicAllocSite::FrontierOwnerLedgerStorage);
            if (record == nullptr) return nullptr;
            auto* result = record.get();
            records_.push_back(std::move(record));
            return result;
        } catch (const std::bad_alloc&) { harken::detail::RecordCurrentLogicAllocFailure(harken::detail::LogicAllocSite::EngineStorage);
            return nullptr;
        } catch (const std::length_error&) {
            return nullptr;
        }
    }

    template<class AllowAllocation>
    bool Construct(std::uint32_t count, AllowAllocation&& allowAllocation) noexcept {
        if (!Empty()) return false;
        if (count == 0) return true;
        try {
            if (!allowAllocation()) return false;
            records_.reserve(count);
            for (std::uint32_t i = 0; i < count; ++i)
                if (Acquire(i, count, true, allowAllocation) == nullptr) return false;
            return true;
        } catch (const std::bad_alloc&) { harken::detail::RecordCurrentLogicAllocFailure(harken::detail::LogicAllocSite::EngineStorage);
            return false;
        } catch (const std::length_error&) {
            return false;
        }
    }
    void ClearAfterSafeReset() noexcept {
        for (auto& record : records_) {
            std::destroy_at(record.get());
            std::construct_at(record.get());
        }
    }
    void ReleaseAfterSafeReset() noexcept { EngineQueueRoleDirectory empty; records_.swap(empty.records_); }
    bool Empty() const noexcept { return records_.empty() && records_.capacity() == 0; }
    std::size_t StorageBytes() const noexcept {
        return records_.capacity() * sizeof(std::unique_ptr<EngineFrontierQueueOwnerContext>) +
            records_.size() * sizeof(EngineFrontierQueueOwnerContext);
    }
    std::size_t size() const noexcept { return records_.size(); }
    std::size_t capacity() const noexcept { return records_.capacity(); }
    EngineFrontierQueueOwnerContext& operator[](std::size_t index) noexcept { return *records_[index]; }
    const EngineFrontierQueueOwnerContext& operator[](std::size_t index) const noexcept { return *records_[index]; }
    std::uint32_t IndexOf(const EngineFrontierQueueOwnerContext& context) const noexcept {
        for (std::uint32_t i = 0; i < records_.size(); ++i)
            if (records_[i].get() == &context) return i;
        return UINT32_MAX;
    }
private:
    std::vector<std::unique_ptr<EngineFrontierQueueOwnerContext>> records_;
};

struct EngineQueueFutureAttemptOwnerContext {
    Engine* engine = nullptr;
    EngineFrontierAttemptToken parent{};
    EngineFrontierAttemptToken child{};
    bool committed = false;
    bool rootLinkDeferred = false;
    const PlayableInstanceTable::PreparedParentLinksProof* originalParentLinks = nullptr;
};

struct EngineFrontierWorkItem {
    PlayableRefV1 authored{};
    PlayableInstanceHandle parent = 0;
    std::uint64_t parentEpoch = 0;
    PlayableInstanceHandle instance = 0;
    std::uint64_t instanceEpoch = 0;
    EnginePlayableServiceReference service{};
    std::uint32_t parentIndex = UINT32_MAX;
    std::uint32_t depth = 0;
    std::uint32_t selectedOrdinal = 0;
    std::uint32_t occurrenceOrdinal = 0;
    BankVersionToken controlBank{};
    float controlWeight = 1.0f;
    bool continuousMember = false;
};

struct EngineFrontierExpansionScratch {
    GrowingRowStorage<EngineFrontierWorkItem> nodes;
    std::uint32_t count = 0;
    bool occupied = false;
};

struct EngineInitialFrontierSide {
    EnginePlayableServiceReference service{};
    DecisionToken decision{};
    ArmGroupToken armGroup{};
    ScheduleGroupSliceIdentity group{};
};

struct EngineInitialFrontierArmPin {
    TimelineArmToken arm{};
    FrontierEntryReceiptRef entry{};
    TimelineArmReaderPin pin{};
};

struct EnginePreparedDecisionOwnerContext {
    DecisionTable* table = nullptr;
    PreparedDecisionReservation* reservation = nullptr;
    DecisionToken* output = nullptr;
    LogicCommitSequence* committedTicket = nullptr;
    bool committed = false;
    DecisionTable::PreparedTicketCommitProof ticketCommitProof{};
    bool ticketCommitProofRequired = false;
};

struct EnginePreparedScheduleLeafStart {
    TimelineVoiceInstallDesc voice{};
    PlayableRefV1 leaf{};
    std::uint64_t startOffsetFrames = 0;
    std::uint64_t endOffsetFrames = UINT64_MAX;
    std::uint32_t occurrenceOrdinal = 0;
    std::uint32_t frontierPolicyIndex = UINT32_MAX;
    WeightSegmentV1 variableWeight{};
    bool hasVariableWeight = false;
};

// Issued only by the actual service preparation; loans retain its producer storage.
class OriginalPendingVariableProducerRetention {
public:
    class Pin {
    public:
        Pin() noexcept = default;
        Pin(const Pin&) = delete;
        Pin& operator=(const Pin&) = delete;
        Pin(Pin&& other) noexcept { *this = std::move(other); }
        Pin& operator=(Pin&& other) noexcept {
            if (this != &other) {
                Return();
                original_ = std::exchange(other.original_, nullptr);
                marker_ = std::exchange(other.marker_, 0);
            }
            return *this;
        }
        ~Pin() { Return(); }
        bool Valid() const noexcept {
            return original_ != nullptr && marker_ != 0 &&
                original_->marker_ == marker_ && original_->engine_ != nullptr &&
                original_->loanCount_ != 0;
        }
        void Return() noexcept {
            if (original_ == nullptr) return;
            const bool matches = Valid();
            assert(matches);
            if (!matches) return;
            --original_->loanCount_;
            original_ = nullptr;
            marker_ = 0;
        }
    private:
        friend struct Engine;
        OriginalPendingVariableProducerRetention* original_ = nullptr;
        std::uint64_t marker_ = 0;
    };
    OriginalPendingVariableProducerRetention() noexcept = default;
    OriginalPendingVariableProducerRetention(const OriginalPendingVariableProducerRetention&) = delete;
    OriginalPendingVariableProducerRetention& operator=(const OriginalPendingVariableProducerRetention&) = delete;
    OriginalPendingVariableProducerRetention(OriginalPendingVariableProducerRetention&& other) noexcept {
        assert(other.engine_ == nullptr && other.loanCount_ == 0);
    }
    bool ReclaimReady() const noexcept { return loanCount_ == 0; }
    bool Empty() const noexcept { return engine_ == nullptr; }
    bool ForgetAfterOwnLoansReturned() noexcept {
        if (!ReclaimReady()) return false;
        engine_ = nullptr;
        storage_ = nullptr;
        storageGeneration_ = 0;
        service_ = nullptr;
        invocation_ = nullptr;
        reference_ = {};
        marker_ = 0;
        return true;
    }
private:
    friend struct Engine;
    Engine* engine_ = nullptr;
    EngineActionPlayStorage* storage_ = nullptr;
    std::uint64_t storageGeneration_ = 0;
    EnginePlayableServiceRow* service_ = nullptr;
    EnginePlayableStartRow* invocation_ = nullptr;
    EnginePlayableServiceReference reference_{};
    std::uint64_t marker_ = 0;
    std::uint32_t loanCount_ = 0;
};

// A same-Reserve association for disposal, without a Pack or Current loan.
class OriginalPreparingInvocationStorage {
public:
    OriginalPreparingInvocationStorage() noexcept = default;
    OriginalPreparingInvocationStorage(const OriginalPreparingInvocationStorage&) = delete;
    OriginalPreparingInvocationStorage& operator=(const OriginalPreparingInvocationStorage&) = delete;
    OriginalPreparingInvocationStorage(OriginalPreparingInvocationStorage&&) noexcept = default;
    OriginalPreparingInvocationStorage& operator=(OriginalPreparingInvocationStorage&&) noexcept = default;
    void ClearObservedWait() noexcept { blocked_ = {}; }
    void ForgetAfterScratchExit() noexcept {
        engine_ = nullptr;
        attempt_ = nullptr;
        attemptGeneration_ = 0;
        invocation_ = nullptr;
        invocationGeneration_ = 0;
        ended_ = false;
        blocked_ = {};
    }
private:
    friend struct Engine;
    Engine* engine_ = nullptr;
    EngineActionPlayStorage* attempt_ = nullptr;
    std::uint64_t attemptGeneration_ = 0;
    EnginePlayableStartRow* invocation_ = nullptr;
    std::uint64_t invocationGeneration_ = 0;
    bool ended_ = false;
    EnginePlayableServiceReference blocked_{};
};

// Same current-world target branch receipt, without a World or Current loan.
class OriginalWorldNoPackPreparation {
public:
    OriginalWorldNoPackPreparation() noexcept = default;
    OriginalWorldNoPackPreparation(const OriginalWorldNoPackPreparation&) = delete;
    OriginalWorldNoPackPreparation& operator=(const OriginalWorldNoPackPreparation&) = delete;
    OriginalWorldNoPackPreparation(OriginalWorldNoPackPreparation&&) noexcept = default;
    OriginalWorldNoPackPreparation& operator=(OriginalWorldNoPackPreparation&&) noexcept = default;
    void ForgetAfterScratchExit() noexcept {
        receiver_ = nullptr;
        storage_ = nullptr;
        storageGeneration_ = 0;
        worldGeneration_ = 0;
        project_ = {};
        worldFingerprint_ = 0;
        target_ = {};
    }
private:
    friend struct Engine;
    Engine* receiver_ = nullptr;
    EngineActionPlayStorage* storage_ = nullptr;
    std::uint64_t storageGeneration_ = 0;
    std::uint64_t worldGeneration_ = 0;
    VnObjectId project_{};
    std::uint64_t worldFingerprint_ = 0;
    ActionObjectRefV1 target_{};
};

struct EngineScheduleChildAttemptOwnerContext {
    Engine* engine = nullptr;
    EngineFrontierAttemptToken parent{};
    EngineFrontierAttemptToken child{};
    // The original private group must retire before any nested child Source.
    EngineFrontierAttemptToken queueSignalAdmissionOwner{};
    EnginePlayableServiceReference parentService{};
    EngineScheduleAggregateChild* record = nullptr;
    OccurrenceToken occurrence{};
    bool occurrencePrepared = false;
    bool committed = false;
    bool rootLinkDeferred = false;
    const PlayableInstanceTable::PreparedParentLinksProof* originalParentLinks = nullptr;
};

struct EngineScheduleAttemptChildren {
    // The exact initial clip count is reserved before the first child is prepared.
    std::vector<EngineScheduleChildAttemptOwnerContext> owners;
    std::uint32_t count = 0;
    std::uint32_t selectionEventNext = 0;
};

struct EnginePendingVariableReplacementTop {
    PlayableRefV1 root{};
    std::uint32_t frontierPolicyIndex = UINT32_MAX;
    std::uint32_t authoredChildOrdinal = 0;
    WeightSegmentV1 weight{};
    VariableControlSide side = VariableControlSide::Discrete;
    std::uint64_t logicalCompletionOffset = 0;
    bool hasLogicalCompletion = false;
};

struct EnginePendingVariableReplacementLeaf {
    PlayableRefV1 leaf{};
    std::uint32_t authoredChildOrdinal = 0;
    WeightSegmentV1 weight{};
    VariableControlSide side = VariableControlSide::Discrete;
    std::uint16_t memberOrdinal = 0;
    std::uint32_t controlIndex = UINT32_MAX;
    std::uint32_t controlChildOrdinal = 0;
    std::uint32_t frontierPolicyIndex = UINT32_MAX;
    std::uint16_t nativeMemberOrdinal = 0;
    std::uint64_t authoredOffset = 0;
    EnginePlayableMemberReference storageReference{};
    TimelineSemanticTarget target{};
    LogicCommitSequence sequence = 0;
    TimelineTransactionProgramRef program{};
};

struct EnginePendingVariableReplacementTopologyNode {
    PlayableInstanceHandle handle = 0;
    PlayableInstanceHandle parent = 0;
    std::uint64_t epoch = 0;
    PlayableKind kind = PlayableKind::Sound;
    PlayableInstanceTable::OriginalLifetimePin original;
};

struct EnginePreparedVariableControlOwnerContext {
    EnginePreparedVariableControlOwnerContext() noexcept = default;
    EnginePreparedVariableControlOwnerContext(const EnginePreparedVariableControlOwnerContext&) = delete;
    EnginePreparedVariableControlOwnerContext& operator=(const EnginePreparedVariableControlOwnerContext&) = delete;
    EnginePreparedVariableControlOwnerContext(EnginePreparedVariableControlOwnerContext&& other) noexcept {
        *this = std::move(other);
    }
    EnginePreparedVariableControlOwnerContext& operator=(EnginePreparedVariableControlOwnerContext&& other) noexcept {
        if (this == &other || serviceProofRequired_ || other.serviceProofRequired_ ||
            serviceCommitProof.Valid() || other.serviceCommitProof.Valid()) return *this;
        table = other.table;
        prepared = other.prepared;
        output = other.output;
        discreteDecision = other.discreteDecision;
        continuousDecision = other.continuousDecision;
        activationDecision = other.activationDecision;
        activationBank = other.activationBank;
        activationSide = other.activationSide;
        row = other.row;
        nestedIndex = other.nestedIndex;
        nestedCount = other.nestedCount;
        activate = other.activate;
        committed = other.committed;
        activated = other.activated;
        engine = other.engine;
        service = other.service;
        commitProof = std::move(other.commitProof);
        commitProofRequired = other.commitProofRequired;
        originalServiceInput_ = other.originalServiceInput_;
        originalServiceEngine_ = other.originalServiceEngine_;
        originalService_ = other.originalService_;
        originalServiceReference_ = other.originalServiceReference_;
        originalInvocation_ = other.originalInvocation_;
        other.originalServiceInput_.Reset();
        other.originalServiceEngine_ = nullptr;
        other.originalService_ = nullptr;
        other.originalServiceReference_ = {};
        other.originalInvocation_ = nullptr;
        return *this;
    }
    bool CanPrepareOriginalService() const noexcept {
        return !serviceProofRequired_ && !serviceCommitProof.Valid() &&
            !originalServiceInput_.Valid() && originalService_ == nullptr;
    }
    EnginePlayablePartitionToken ReserveOriginalService(EnginePlayablePartitionPool& pool,
        Engine* originalEngine, EnginePlayableServiceRow& originalRow,
        EnginePlayablePartitionPool::OriginalStoragePin* originalStorage = nullptr) noexcept {
        if (!CanPrepareOriginalService()) return {};
        const auto token = pool.Reserve(originalRow.identity, &originalServiceInput_, originalStorage);
        if (token.Valid()) {
            originalServiceEngine_ = originalEngine;
            originalService_ = &originalRow;
        }
        return token;
    }
    void DiscardUnassociatedServiceReservation() noexcept {
        assert(!originalServiceReference_.Valid() && !serviceProofRequired_);
        const bool reset = originalServiceInput_.Reset();
        assert(reset);
        (void)reset;
        originalServiceEngine_ = nullptr;
        originalService_ = nullptr;
    }
    bool RecordOriginalServiceAssociation() noexcept {
        if (originalService_ == nullptr || !originalServiceInput_.Valid() ||
            originalServiceReference_.Valid() || serviceProofRequired_ ||
            !originalService_->InvocationValid() || originalService_->ownerInstance == 0 ||
            originalService_->ownerEpoch == 0) return false;
        originalServiceReference_ = {originalService_->identity, originalService_->ownerInstance,
            originalService_->ownerEpoch, originalService_->invocationGeneration};
        originalInvocation_ = originalService_->invocation;
        return true;
    }
    bool OriginalServiceAssociationMatches(Engine* expectedEngine,
        const EnginePlayableServiceRow* expectedService) const noexcept {
        return originalServiceEngine_ == expectedEngine && expectedService != nullptr &&
            originalService_ == expectedService && originalServiceInput_.Valid() &&
            originalServiceReference_.Valid() &&
            expectedService->identity == originalServiceInput_.Owner() &&
            expectedService->identity == originalServiceReference_.token &&
            expectedService->partition.slot == originalServiceInput_.Token().slot &&
            expectedService->partition.generation == originalServiceInput_.Token().generation &&
            expectedService->ownerInstance == originalServiceReference_.owner &&
            expectedService->ownerEpoch == originalServiceReference_.epoch &&
            expectedService->invocationGeneration == originalServiceReference_.invocationGeneration &&
            expectedService->invocation == originalInvocation_ && expectedService->InvocationValid() &&
            originalServiceInput_.Pool()->Owns(originalServiceInput_.Token(), originalServiceInput_.Owner());
    }
    bool ServiceCommitProofRequired() const noexcept { return serviceProofRequired_; }
    void SelectServiceCommitProof() noexcept { serviceProofRequired_ = true; }
    const EnginePlayablePartitionPool::ReservationInput& OriginalServiceInput() const noexcept {
        return originalServiceInput_;
    }
    const EnginePlayableServiceRow* OriginalService() const noexcept { return originalService_; }
    VariableControlInstanceTable* table = nullptr;
    PreparedVariableControlInstance* prepared = nullptr;
    VariableControlInstanceToken* output = nullptr;
    DecisionToken* discreteDecision = nullptr;
    DecisionToken* continuousDecision = nullptr;
    DecisionToken* activationDecision = nullptr;
    BankVersionToken* activationBank = nullptr;
    VariableControlSide activationSide = VariableControlSide::Discrete;
    EnginePlayableServiceRow* row = nullptr;
    std::uint32_t nestedIndex = UINT32_MAX;
    std::uint32_t* nestedCount = nullptr;
    bool activate = false;
    bool committed = false;
    bool activated = false;
    Engine* engine = nullptr;
    EnginePlayableServiceRow* service = nullptr;
    VariableControlInstanceTable::PreparedCommitProof commitProof{};
    bool commitProofRequired = false;
    EnginePlayablePartitionPool::PreparedCommitProof serviceCommitProof{};
private:
    EnginePlayablePartitionPool::ReservationInput originalServiceInput_{};
    Engine* originalServiceEngine_ = nullptr;
    EnginePlayableServiceRow* originalService_ = nullptr;
    EnginePlayableServiceReference originalServiceReference_{};
    EnginePlayableStartRow* originalInvocation_ = nullptr;
    bool serviceProofRequired_ = false;
};
} // namespace harken
