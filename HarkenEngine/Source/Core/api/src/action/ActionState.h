#pragma once

#include "../BusEffectSettings.h"
#include "../BusFilterSettings.h"
#include "../EngineFrontierOwnerLedger.h"
#include "../PackLogicStore.h"
#include "../PlayableRuntime.h"
#include "../PreparedSingleCurrentOriginBundle.h"
#include "../TopologySlotPlan.h"
#include "../control/VoiceState.h"
#include "../playback/InstanceStorage.h"
#include "../playback/PlayableServiceRow.h"
#include "../playback/ServiceStorage.h"
#include "../schedule/ScheduleState.h"
#include "../schedule/TimelineService.h"
#include "EntryState.h"
#include "harken/core/ActionCooldownTable.h"
#include "harken/core/ActionDeferredRecordTable.h"
#include "harken/core/ActionFiringTable.h"
#include "harken/core/ActionSeekTable.h"
#include "harken/core/ArmGroupTable.h"
#include "harken/core/AuthoredStopFence.h"
#include "harken/core/CommandQueue.h"
#include "harken/core/CompositeCompletionOwnerPool.h"
#include "harken/core/ContainerPlaybackTable.h"
#include "harken/core/CurrentSelection.h"
#include "harken/core/DecisionTable.h"
#include "harken/core/DeferredIntentPool.h"
#include "harken/core/ImmediateActionLane.h"
#include "harken/core/KnownCompletion.h"
#include "harken/core/MonitorRequest.h"
#include "harken/core/OriginalImmediateLaneConditionalProjection.h"
#include "harken/core/PackComposition.h"
#include "harken/core/PlayableInstanceTable.h"
#include "harken/core/PrivateSelectedQueueFutureCalendar.h"
#include "harken/core/QueueRuntime.h"
#include "harken/core/ScheduledTransactionPool.h"
#include "harken/core/SourceCursorMirror.h"
#include "harken/core/StreamSeekHandoffTable.h"
#include "harken/core/TimelineArmTable.h"
#include "harken/core/TransitionInstancePool.h"
#include "harken/core/VariableControlRuntime.h"
#include "harken/core/VariableSliceTable.h"
#include "harken/core/VoiceLedger.h"
#include "harken/media/VorbisDecoder.h"
#include "harken/param/BindingTable.h"
#include "harken/param/EffectParamTargetStore.h"
#include "harken/param/MeterProbe.h"
#include "harken/param/Spatializer.h"
#include "harken/param/VariableService.h"
#include "harken/render/BusTree.h"
#include "harken/render/EffectPool.h"
#include "harken/render/OriginalSourceSubmission.h"
#include "harken/render/VoicePool.h"

namespace harken {
struct EngineActionFiringPlanRow {
    ActionProgramHandleV1 action{};
    ActionFiringOwnerStamp owner{};
    EngineOriginalPackIdentityLease originalPackLease;
    bool ownerLeaseHeld = false;
    std::uint32_t parentIndex = UINT32_MAX;
    std::uint32_t depth = 0;
    PreparedActionFiring prepared{};
    ActionFiringHandle handle = 0;
};

struct EngineImmediateLaneDemandQuantum {
    ImmediateLaneTimeDomain domain = ImmediateLaneTimeDomain::RelativeToAnchor;
    std::uint64_t quantum = 0;
    bool operator==(const EngineImmediateLaneDemandQuantum&) const = default;
};

struct EngineActionStepPlanRow {
    std::array<float, 64> initialVcSelectionValues{};
    BankVersionToken initialVcSelectionBank{};
    std::uint64_t initialVcSelectionWorldGeneration = 0;
    std::uint64_t initialVcSelectionFingerprint = 0;
    std::uint64_t initialVcSelectionOverlayFrame = 0;
    LogicCommitSequence initialVcSelectionSequence = 0;
    std::uint32_t initialVcSelectionExecutionOrdinal = 0;
    std::uint32_t initialVcSelectionValueCount = 0;
    bool initialVcSelectionCached = false;
    bool initialVcSelectionPackAuthority = false;
    const ActionStepProgramViewV1* step = nullptr;
    const ContainerProgramViewV3* container = nullptr;
    std::uint32_t firingIndex = UINT32_MAX;
    std::uint32_t childFiringIndex = UINT32_MAX;
    std::uint32_t executionOrdinal = 0;
    std::uint32_t depth = 0;
    std::uint32_t fadeFrames = 0;
    std::uint64_t quantizeBaseFrame = 0;
    std::uint64_t deferredFrame = 0;
    std::uint64_t capturedFadeStartFrame = 0;
    ActionCooldownToken cooldownToken{};
    bool deferred = false;
    bool pendingMediaEntry = false;
    bool stopHasFarLeaves = false;
    std::uint32_t deferredSoundGroup = UINT32_MAX;
    bool deferredSoundFollower = false;
    std::uint32_t followingStopIndex = UINT32_MAX;
    std::uint32_t deferredPlayCaptures = 0;
    bool cooldownSuppressed = false;
    bool quantizeSuppressed = false;
    bool initialQueueResetApplied = false;
};

struct EngineActionDeferredScratch {
    std::uint32_t plannedStepIndex = UINT32_MAX;
    ActionFiringHandle pendingPlayFiring = 0;
    std::uint32_t pendingPlayStepIndex = UINT32_MAX;
    PlayableInstanceHandle rootPlayable = 0;
    std::uint64_t rootScheduleEpoch = 0;
    std::uint64_t silenceFrame = 0;
    std::uint64_t fadeStartFrame = 0;
    ActionDeferredRecordToken recordToken{};
    DeferredIntentToken poolToken{};
    ActionDeferredRecordTable::PreparedPairCommitProof pairCommitProof;
    PackPartitionLease targetPackLease{};
    EngineOriginalPackIdentityLease originalPackLease;
    bool ownershipHeld = false;
};

// Only a successful native firing factory commit receives this acquired duty.
class EngineOriginalActionFiringPackHolder {
private:
    friend struct Engine;
    EngineOriginalPackIdentityLease original_;
    ActionFiringHandle firing_ = 0;
    ActionFiringHandle root_ = 0;
    ActionFiringOwnerStamp owner_{};
    bool returned_ = false;
};

// This holder receives the same acquired duty only at actual pair consumption.
// Record snapshots and target leases remain copyable, non-owning identities.
class EngineOriginalDeferredPackHolder {
private:
    friend struct Engine;
    EngineOriginalPackIdentityLease original_;
    ActionDeferredRecordToken record_{};
    DeferredIntentToken pool_{};
    PackPartitionLease lease_{};
    bool transferred_ = false;
    ActionFiringHandle transferredActionFiring_ = 0;
    bool returned_ = false;
    bool heldCancellationOwned_ = false;
    bool claimFinalizationPending_ = false;
};


struct EnginePreparedAuthoredStop {
    std::uint32_t operationSlot = UINT32_MAX;
    std::uint32_t firstResource = UINT32_MAX;
    std::uint32_t resourceCount = 0;
    bool ownsOperation = false;
};

struct EngineAuthoredStopRoot {
    EnginePreparedAuthoredStop retainedPreparation{};
    std::uint64_t generation = 0;
    std::optional<AuthoredStopOperation> operation;
    DelayedPlayableCancellation cancellation{};
    HARKEN_MONITOR_FIELD MonitorControlCause controlCause{};
    std::uint64_t fadeStartFrame = 0;
    std::uint32_t firstResource = UINT32_MAX;
    std::uint32_t resourceCount = 0;
    bool committed = false;
    bool applied = false;
    bool cancellationPending = false;
    bool detachObserverPending = false;
};

struct EngineAuthoredStopResource {
    std::uint64_t generation = 0;
    std::uint32_t operationSlot = UINT32_MAX;
    std::uint32_t nextResource = UINT32_MAX;
    struct VoiceIdentity {
        VnVoiceHandle renderHandle = 0;
        TimelineSemanticTarget target{};
        VoiceReleaseObserver releaseObserver{};
    } installation;
    TimelineArmToken arm{};
    std::array<TimelineEventPayload, 2> payloads{};
    std::array<ScheduledEventInput, 2> events{};
    TimelineProgramView runtime{};
    std::optional<AuthoredStopFenceDescriptor> fence;
    PreparedTransactionBatch transactions{};
    CommandQueue::OriginalBatchRange originalControlHeader{};
    // The same native factory owns this baseline; it is not a Catalog grant.
    // Declared after the range so it also returns first in member destruction.
    CommandQueue::OriginalControlOriginPin originalControlOrigin{};
    EnginePlayableServiceToken originalPlainService{};
    EnginePlayablePartitionToken originalPlainPartition{};
    std::uint64_t originalPlainInvocation = 0;
    PlayableInstanceHandle originalPlainOwner = 0;
    std::uint64_t originalPlainOwnerEpoch = 0;
    TimelineArmToken originalPlainSource{};
    const OriginalSourceSubmissionRegistry::Record* originalPlainSubmission = nullptr;
    ImmediateLaneHandle originalPlainLane{};
    ActionFiringHandle originalPlainCohort = 0;
    std::uint32_t originalPlainAttemptSlot = UINT32_MAX;
    std::uint64_t originalPlainAttemptGeneration = 0;
    std::uint32_t originalPlainEventCapacity = 0;
    QueueInstanceToken nativeQueueReplacement{};
    std::uint64_t nativeReplacementDomain = 0;
    OriginalImmediateLaneAttemptLifetimePin nativeStopLaneOwner;
    std::uint32_t nativeStopOwnerSlot = UINT32_MAX;
    std::uint64_t nativeStopOwnerGeneration = 0;
    TimelineArmTable::PreparedCommitProof nativeControlCommit;
    LogicCommitSequence nativeStopSequence = 0;
    bool nativeStopPublished = false;
    bool nativeStopLayoutPrepared = false, nativeStopPinsInstalled = false, nativeStopPlaced = false;
    bool originalPlainSelected = false;
    bool originalPlainBound = false;
    bool originalPlainArmPublished = false;
    bool originalPlainReferencesReturned = false;
    std::uint64_t dispatchFrame = 0;
    std::uint64_t retirementAudioSequence = 0;
    bool prepared = false;
    bool committed = false;
    bool retiring = false;
    bool retirementObserved = false;

    // Serialized producer cleanup only. Real header disposition precedes own
    // Return; foreign origins keep Reset busy and preserve the native scope.
    // Header completion does not assert Scheduled Stop or physical Source End.
    bool ReturnOriginalControlHeaderAfterDisposition() noexcept {
        const auto state = originalControlHeader.State();
        if (state == CommandQueue::OriginalRangeState::Prepared ||
            state == CommandQueue::OriginalRangeState::Published) return false;
        originalControlOrigin.Release();
        return originalControlHeader.ResetAfterDisposition();
    }
};

enum class EngineDecisionOwnershipPhase : std::uint8_t {
    Retiring,
    ActiveArrival,
    ActiveSource,
};

struct EngineDecisionRetirement {
    DecisionToken decision{};
    ArmGroupToken group{};
    TransitionInstanceToken transition{};
    std::uint64_t retirementAudioSequence = 0;
    PlayableInstanceHandle rootInstance = 0;
    std::uint64_t rootScheduleEpoch = 0;
    EngineQueueProgramBank* programBank = nullptr;
    bool cancelled = false;
    bool canonicalQueue = false;
    EngineDecisionOwnershipPhase phase = EngineDecisionOwnershipPhase::Retiring;
    VoiceReleaseObserver currentRelease{};
};

static_assert(sizeof(EngineDecisionRetirement) <= 80u);

class EngineOriginalQueueSourcePreparation {
public:
    EngineOriginalQueueSourcePreparation() noexcept = default;
    EngineOriginalQueueSourcePreparation(const EngineOriginalQueueSourcePreparation&) = delete;
    EngineOriginalQueueSourcePreparation& operator=(const EngineOriginalQueueSourcePreparation&) = delete;
    EngineOriginalQueueSourcePreparation(EngineOriginalQueueSourcePreparation&&) = delete;
    EngineOriginalQueueSourcePreparation& operator=(EngineOriginalQueueSourcePreparation&&) = delete;
    const PreparedSingleCurrentOriginBundle::SourcePin& OriginalSource() const noexcept { return source_; }
    const PreparedSingleCurrentOriginBundle::BodyPin& OriginalBody() const noexcept { return body_; }
    TimelineArmToken OriginalArm() const noexcept { return arm_; }
    const VoiceLedger::OriginalCompositeCompletionMutationOwner& OriginalCompositeLedger() const noexcept {
        return compositeLedgerOriginal_;
    }
    const VoiceLedger::PreparedCommitInput& OriginalCompositeLedgerInput() const noexcept {
        return compositeLedgerInput_;
    }
    VnVoiceHandle OriginalSourceIdentity() const noexcept { return sourceIdentity_; }
private:
    friend struct Engine;
    Engine* receiver_ = nullptr;
    TimelineArmToken arm_{};
    VnVoiceHandle sourceIdentity_ = 0;
    VoiceReleaseObserver physicalRelease_{};
    PreparedSingleCurrentOriginBundle::SourcePin source_;
    PreparedSingleCurrentOriginBundle::BodyPin body_;
    bool returned_ = false;
    VoiceLedger::PreparedCommitInput compositeLedgerInput_{};
    VoiceLedger::PreparedCommitProof compositeLedgerCommit_;
    VoiceLedger::OriginalCompositeCompletionMutationOwner compositeLedgerOriginal_;
    void ReturnAfterJoinedTerm() noexcept {
        compositeLedgerCommit_.Release();
        compositeLedgerOriginal_.Release();
        Return();
    }
    void Return() noexcept {
        body_.Release();
        source_.Release();
        returned_ = true;
    }
};

struct EnginePreparedTimelineVoiceStart {
    HARKEN_MONITOR_FIELD EngineMonitorSelection monitorSelection{};
    static constexpr std::uint32_t kMaxCommandCount =
        3u + 2u * kTimelineMaxVoiceEffects + 2u +
        kBuiltinTargetCount + kSpatialDrivenTargetsPerVoice;

    std::uint32_t ledgerSlot = UINT32_MAX;
    VnVoiceHandle renderHandle = 0;
    SourceTerminalToken sourceTerminal{};
    VoiceReleaseObserver releaseObserver{};
    TimelineArmToken arm{};
    EnginePreparedAuthoredStop inheritedStop{};
    VariableTimelineReadUseRef initialVariableReadUse{};
    TimelineArmTable::PreparedCommitInput armPreparation{};
    VoiceLedger::PreparedCommitInput ledgerPreparation{};
    VoicePool::PreparedCommitInput voicePreparation{};
    EngineOriginalQueueSourcePreparation* originalQueueSource = nullptr;
    EngineScheduleCohortSource* fixedGroupSource = nullptr;
    bool inheritedStopCommitted = false;
    std::array<EffectInstanceRef, kTimelineMaxVoiceEffects> effects{};
    std::array<EffectObjectIdentity, kTimelineMaxVoiceEffects> effectIdentities{};
    std::uint32_t effectCount = 0;
    std::array<CommandRecord, kMaxCommandCount> commands{};
    std::uint32_t commandCount = 0;
    std::uint32_t postSourceTailFrames = 0;
    CompletionPredictability completionPredictability =
        CompletionPredictability::SignalOnly;
    KnownCompletionPredicateV1 completionPredicate{};
    OccurrenceToken progressOccurrence{};
    bool completionProgressBound = false;
    bool prepared = false;
    // Internal ownership bookkeeping makes partial cancellation resumable.
    bool voiceOwnershipHeld = false;
    bool ledgerOwnershipHeld = false;
    bool armOwnershipHeld = false;
    std::array<bool, kTimelineMaxVoiceEffects> effectOwnershipHeld{};
};

struct EngineActionSeekPreparation {
    bool streamed = false;
    std::uint32_t streamFileIndex = 0;
    std::uint64_t streamContentRevision = 0;
    std::uint64_t expectedOldRingToken = 0;
    std::uint64_t sourceFrameCount = 0;
    std::uint32_t sourceSampleRate = 0;
};

struct EnginePreparedRoutingMigrationV1 {
    enum class Store : std::uint8_t { ActionCurrent, ActionFuture, Replacement, Timeline };
    struct Row {
        Store store = Store::ActionCurrent;
        std::uint32_t outer = 0;
        std::uint32_t index = 0;
        std::uint64_t storageGeneration = 0;
        EnginePlayableServiceRow* service = nullptr;
        EnginePlayableServiceToken serviceIdentity{};
        PlayableInstanceHandle serviceOwner = 0;
        std::uint64_t serviceEpoch = 0;
        bool changed = false;
        EnginePreparedTimelineVoiceStart* address = nullptr;
        VnVoiceHandle handle = 0;
        std::uint32_t ledgerSlot = UINT32_MAX;
        TimelineArmToken arm{};
        std::uint32_t commandCount = 0;
        VoicePool::PreparedRoutingV1 before{};
        VoicePool::PreparedRoutingV1 after{};
        EngineTimelineVoiceInstallIdentity identityBefore{};
        EngineTimelineVoiceInstallIdentity identityAfter{};
        std::vector<std::uint8_t> expectedCommands;
        std::vector<CommandRecord> nextCommands;
    };
    Engine* owner = nullptr;
    std::weak_ptr<ProjectGenerationReservationDomainV1> domain;
    std::uint64_t domainEpoch = 0;
    std::uint64_t graphRevision = 0;
    std::vector<Row> rows;
    std::vector<VoiceSendMirrorMigrationV1> sendMirrors;
};

struct EngineImmediateRetryCleanup {
    EnginePlayableServiceReference service{};
    ActionFiringHandle cohort = 0;
    OccurrenceToken occurrence{};
    CompletionOwnerRef owner{};
    PlayableProgramKey program{};
    SourceTerminalToken source{};
    VoiceReleaseObserver release{};
    VnVoiceHandle render = 0;
    std::uint32_t ledgerSlot = UINT32_MAX;
    bool active = false;
    bool mutationBound = false;
    bool newPinGranted = false;
    bool ownerWithdrawn = false;
    bool sourceReleased = false;
};
} // namespace harken
