#pragma once

#include "../BusEffectSettings.h"
#include "../EngineFrontierOwnerLedger.h"
#include "../EnginePendingSelectionBatch.h"
#include "../PackLogicStore.h"
#include "../PlayableRuntime.h"
#include "../PreparedSingleCurrentOriginBundle.h"
#include "../TopologySlotPlan.h"
#include "../playback/InstanceStorage.h"
#include "../playback/PlayableServiceRow.h"
#include "../playback/ServiceStorage.h"
#include "../schedule/ScheduleState.h"
#include "harken/core/ActionCooldownTable.h"
#include "harken/core/ActionFiringTable.h"
#include "harken/core/ArmGroupTable.h"
#include "harken/core/AuthoredStopFence.h"
#include "harken/core/CapturedTimelineVoiceInstall.h"
#include "harken/core/CommandQueue.h"
#include "harken/core/CompositeCompletionOwnerPool.h"
#include "harken/core/ContainerPlaybackTable.h"
#include "harken/core/CurrentSelection.h"
#include "harken/core/DecisionTable.h"
#include "harken/core/EngineConfig.h"
#include "harken/core/ImmediateActionLane.h"
#include "harken/core/KnownCompletion.h"
#include "harken/core/LogicAllocCheckpoint.h"
#include "harken/core/MonitorRequest.h"
#include "harken/core/OccurrenceStatePool.h"
#include "harken/core/OriginalImmediateLaneConditionalProjection.h"
#include "harken/core/PackComposition.h"
#include "harken/core/PlayableInstanceTable.h"
#include "harken/core/PrivateOriginalQueueGroupClockProof.h"
#include "harken/core/PrivateSelectedQueueFutureCalendar.h"
#include "harken/core/ProgramGenerationRegistry.h"
#include "harken/core/QueueContinuationLane.h"
#include "harken/core/QueueRuntime.h"
#include "harken/core/RuntimeWorkIndex.h"
#include "harken/core/ScheduledTransactionPool.h"
#include "harken/core/TimelineArmTable.h"
#include "harken/core/TimelinePlanner.h"
#include "harken/core/TransitionInstancePool.h"
#include "harken/core/VariableControlRuntime.h"
#include "harken/core/VoiceLedger.h"
#include "harken/media/StreamManager.h"
#include "harken/param/BindingTable.h"
#include "harken/param/EffectParamTargetStore.h"
#include "harken/param/MeterProbe.h"
#include "harken/param/ParamSystem.h"
#include "harken/param/VariableService.h"
#include "harken/render/EffectPool.h"
#include "harken/render/MixerLoop.h"
#include "harken/render/OriginalSourceSubmission.h"
#include "harken/render/VoicePool.h"
#include "harken/render/VoiceTimelineSink.h"

namespace harken {
struct EngineTimelineOccurrence {
    ProgramView schedule{};
    std::vector<EventTemplate> events;
    CapturedTimelineVoiceInstall voice;
    PlayableInstanceHandle ownerInstance = 0;
    OccurrenceToken occurrenceToken{};
    PlayableProgramKey completionProgram{};
    CompletionPredictability completionPredictability =
        CompletionPredictability::SignalOnly;
    KnownCompletionPredicateV1 completionPredicate{};
    TimelineArmToken arm{};
    EngineTimelineOccurrencePhase phase =
        EngineTimelineOccurrencePhase::Unprepared;
    std::uint32_t prepareCount = 0;
#if defined(HARKEN_TEST_CORE_INJECTION)
    bool forceReserveRetryForTest = false;
#endif
};

#if defined(HARKEN_TEST_CORE_INJECTION)
enum class TimelinePhysicalAdmissionFault : std::uint8_t {
    None = 0,
    DirectVirtual = 1,
    Parked = 2,
    PendingSteal = 3,
};
#endif

struct EngineTimelineProgramSet {
    VoiceLedger::BackingPreparation ledgerBacking;
    HARKEN_MONITOR_FIELD VoiceLedger::MonitorSelectionBacking monitorBacking;
    TimelineProgramSet programs;
    std::vector<EngineTimelineOccurrence> occurrences;
    ProgramGeneration generation = 0;
    std::uint64_t supersededAtAudioSequence = 0;
};

struct Engine;

struct EngineQueueContinuationRecord {
    PreparedDecisionReservation coordinatorReservation{};
    DecisionToken coordinator{};
    ArmGroupToken coordinatorArmGroup{};
    bool coordinatorArmGroupPrepared = false;
    bool abortRetireCommittedCoordinator = false;
    ScheduleGroupSliceIdentity primaryGroup{};
    ScheduleGroupSliceIdentity prerequisiteMember{};
    ScheduleGroupSliceIdentity conditionalMember{};
    ScheduleGroupSliceIdentity targetMember{};
    TransitionInstanceToken sourceTransitionBinding{};
    ScheduleGroupReaderPin prerequisiteMemberPin{};
    FrontierActivationDescriptor descriptor{};
    EnginePlayableServiceToken service{};
    QueueInstanceToken queue{};
    ConditionalQueueVersionToken version{};
    DecisionToken memberDecision{};
    DecisionToken initialDecision{};
    PlayableInstanceHandle ownerInstance = 0;
    std::uint64_t ownerEpoch = 0;
    ActionFiringHandle root = 0;
    std::uint64_t attemptGeneration = 0;
    std::uint64_t generation = 0;
    std::uint32_t next = UINT32_MAX;
    bool failed = false;
    bool occupied = false;
};

struct EngineQueueFutureRecord {
    PreparedDecisionReservation coordinatorReservation{};
    DecisionToken coordinator{};
    ArmGroupToken coordinatorArmGroup{};
    bool coordinatorArmGroupPrepared = false;
    ScheduleGroupSliceIdentity primaryGroup{};
    ScheduleGroupSliceIdentity prerequisiteMember{};
    ScheduleGroupSliceIdentity sourceMember{};
    ScheduleGroupSliceIdentity targetMember{};
    ScheduleGroupReaderPin prerequisiteMemberPin{};
    DecisionFuturePin parentPin{};
    FrontierEntryReceiptRef parentEntry{};
    FrontierActivationDescriptor descriptor{};
    EnginePlayableServiceToken service{};
    QueueInstanceToken queue{};
    DecisionToken memberDecision{};
    DecisionToken initialDecision{};
    TransitionInstanceToken sourceTransitionBinding{};
    FrontierEntryReceiptRef bindingArmPinEntry{};
    std::uint8_t exitedFutureBindings = 0;
    PlayableInstanceHandle ownerInstance = 0;
    std::uint64_t ownerEpoch = 0;
    ActionFiringHandle root = 0;
    std::uint64_t attemptGeneration = 0;
    std::uint64_t generation = 0;
    std::uint32_t next = UINT32_MAX;
    bool occupied = false;
};

// Synchronous aliases to the actual record; this view owns no lifetime or publication rights.
struct EngineQueueLaneRecordView {
    explicit EngineQueueLaneRecordView(EngineQueueContinuationRecord& record) noexcept
        : EngineQueueLaneRecordView(record, record.conditionalMember) { continuation = &record; }
    explicit EngineQueueLaneRecordView(EngineQueueFutureRecord& record) noexcept
        : EngineQueueLaneRecordView(record, record.sourceMember) { future = &record; }
    PreparedDecisionReservation& coordinatorReservation;
    DecisionToken& coordinator;
    ArmGroupToken& coordinatorArmGroup;
    bool& coordinatorArmGroupPrepared;
    ScheduleGroupSliceIdentity& primaryGroup;
    ScheduleGroupSliceIdentity& prerequisiteMember;
    ScheduleGroupSliceIdentity& conditionalMember;
    ScheduleGroupSliceIdentity& targetMember;
    TransitionInstanceToken& sourceTransitionBinding;
    ScheduleGroupReaderPin& prerequisiteMemberPin;
    FrontierActivationDescriptor& descriptor;
    EnginePlayableServiceToken& service;
    QueueInstanceToken& queue;
    DecisionToken& memberDecision;
    DecisionToken& initialDecision;
    PlayableInstanceHandle& ownerInstance;
    std::uint64_t& ownerEpoch;
    ActionFiringHandle& root;
    std::uint64_t& attemptGeneration;
    std::uint64_t& generation;
    std::uint32_t& next;
    bool& occupied;
    EngineQueueContinuationRecord* continuation = nullptr;
    EngineQueueFutureRecord* future = nullptr;
private:
    template<class Record>
    EngineQueueLaneRecordView(Record& record, ScheduleGroupSliceIdentity& source) noexcept
        : coordinatorReservation(record.coordinatorReservation), coordinator(record.coordinator),
          coordinatorArmGroup(record.coordinatorArmGroup), coordinatorArmGroupPrepared(record.coordinatorArmGroupPrepared),
          primaryGroup(record.primaryGroup), prerequisiteMember(record.prerequisiteMember), conditionalMember(source),
          targetMember(record.targetMember), sourceTransitionBinding(record.sourceTransitionBinding),
          prerequisiteMemberPin(record.prerequisiteMemberPin), descriptor(record.descriptor), service(record.service),
          queue(record.queue), memberDecision(record.memberDecision), initialDecision(record.initialDecision),
          ownerInstance(record.ownerInstance), ownerEpoch(record.ownerEpoch), root(record.root),
          attemptGeneration(record.attemptGeneration), generation(record.generation), next(record.next), occupied(record.occupied) {}
};

enum class InitialQueuePrivateCleanupPhase : std::uint8_t {
    None, Prove, Members, LanePins, RootReaders, Bindings, Coordinators,
    StopQueued, VoiceReceipt, Activations, Finished
};

struct EnginePrivateInitialQueueVoice {
    VnVoiceHandle render = 0;
    PlayableInstanceHandle rootInstance = 0;
    PlayableInstanceHandle leafInstance = 0;
    TimelineArmToken startArm{};
    VoiceReleaseObserver release{};
    SourceTerminalToken source{};
    EnginePlayableServiceToken service{};
    std::uint64_t serviceEpoch = 0;
    std::uint64_t capturedAudioSequence = 0;
    std::uint64_t stopQueuedAudioSequence = 0;
    bool stopQueued = false;
    bool armCancelRequested = false;
    bool rootReaderReleased = false;
    bool rootArmComplete = false;
};

struct EngineTimelineVoiceInstallIdentity {
    VnVoiceHandle renderHandle = 0;
    PlayableInstanceHandle rootInstance = 0;
    TimelineSemanticTarget target{};
    VoiceReleaseObserver releaseObserver{};
    std::uint64_t onsetFrame = 0;
    TimelineArmToken startArm{};
    std::uint32_t busIndex = 0;
    std::uint32_t busGeneration = 0;
    VoiceSendConfigs voiceSends{};
    std::uint64_t sourceFrameCount = 0;
    std::uint64_t loopStartFrame = 0;
    std::uint64_t loopEndFrame = 0;
    std::uint64_t exitMarkerSourceFrame = 0;
    std::uint64_t sourceStartFrame = 0;
    ExactSourcePhase sourcePhase{};
    std::uint32_t sourceLoopCount = 1;
    double initialSourceRatio = 1.0;
    bool hasExitMarker = false;
    StreamManager::PreparedStream stream{};
    std::uint64_t pendingAuthoredDurationFrames = UINT64_MAX;
    bool streamed = false;
    VariableTimelineReadUseRef initialVariableReadUse{};
};

struct EnginePlainImmediateSource {
    EnginePlayableServiceToken service{};
    EnginePlayablePartitionToken partition{};
    std::uint64_t invocationGeneration = 0;
    PlayableInstanceHandle owner = 0;
    std::uint64_t ownerEpoch = 0;
    ProgramView* schedule = nullptr;
    const OriginalSourceSubmissionRegistry::Record* submission = nullptr;
    EngineTimelineVoiceInstallIdentity installation{};
    ImmediateLaneEvent original{};
    TimelineArmReaderPin bindingReader{};
    std::uint64_t chosenOnset = 0;
    bool bound = false;
    bool armPublished = false;
    bool referencesReturned = false;
};

struct EnginePlainImmediateStopRef {
    std::uint32_t slot = UINT32_MAX;
    std::uint64_t generation = 0;
};

// Same-call native coordination receipt for two distinct prepared roots.
// It grants no Current, Source, group lifetime or catalog mutation capability.
class InitialSoundQueueCohortReceipt {
public:
    InitialSoundQueueCohortReceipt() noexcept = default;
    InitialSoundQueueCohortReceipt(const InitialSoundQueueCohortReceipt&) = delete;
    InitialSoundQueueCohortReceipt& operator=(const InitialSoundQueueCohortReceipt&) = delete;
private:
    friend struct Engine;
    struct Participant {
        EnginePlayableServiceToken service{};
        EnginePlayablePartitionToken partition{};
        std::uint64_t invocationGeneration = 0;
        FrontierOwnerIdentity owner{};
    } sound_{}, queue_{};
    std::array<OriginalQueueFutureGroupRegistration*, 2> primaries_{};
    const Engine* receiver_ = nullptr;
    ActionFiringHandle root_ = 0;
    std::uint64_t generation_ = 0;
};

// An enduring factory certificate, never a copied Current or late lookup.
// This fixed record owns no second standing native loan. Its original Lane
// baseline and every real foreign Lane loan protect this exact attempt storage.
class OriginalPreparedInitialSingleQueueOrigin;
class OriginalInitialC0FactoryRecord {
public:
    OriginalInitialC0FactoryRecord() noexcept = default;
    OriginalInitialC0FactoryRecord(const OriginalInitialC0FactoryRecord&) = delete;
    OriginalInitialC0FactoryRecord& operator=(const OriginalInitialC0FactoryRecord&) = delete;
    OriginalInitialC0FactoryRecord(OriginalInitialC0FactoryRecord&&) = delete;
    OriginalInitialC0FactoryRecord& operator=(OriginalInitialC0FactoryRecord&&) = delete;
private:
    friend struct Engine;
    friend class OriginalPreparedInitialSingleQueueOrigin;
    enum class Phase : std::uint8_t { Empty, Staging, Prepared, Bound };
    struct BoundGeometry {
        FrontierEntryReceiptRef entry{};
        std::uint64_t anchor = 0, initial = 0, source = 0, ack = 0;
    } binding_{};
    Phase phase_ = Phase::Empty;
    const Engine* receiver_ = nullptr;
    ActionFiringHandle root_ = 0;
    std::uint64_t attemptGeneration_ = 0, marker_ = 0;
    ImmediateLaneHandle lane_{};
    std::array<OriginalQueueFutureGroupRegistration*, 4> originals_{};
    std::array<ScheduleGroupSliceIdentity, 4> groups_{};
    std::array<ScheduleGroupSliceInput, 4> reservedInputs_{};
    std::uint64_t provisionalAnchor_ = 0;
    QueueInstanceToken queue_{};
    FrontierQueueInitialIdentity initial_{};
    FrontierQueueConditionalIdentity conditional_{};
    LogicCommitSequence issueSequence_ = 0;
    WorldGeneration world_ = 0;
    TransportEpoch transport_ = 0;
    FrontierOwnerIdentity admissionOwner_{}, queueOwner_{};
    EnginePlayableServiceToken service_{};
    EnginePlayablePartitionToken partition_{};
    std::uint64_t invocationGeneration_ = 0;
    PlayableInstanceHandle queueRoot_ = 0;
    PreparedSingleCurrentOriginBundle* current_ = nullptr;
    EngineQueueProgramBank* bank_ = nullptr;
    std::uint64_t bankGeneration_ = 0;
    TimelineArmToken sourceArm_{};
    VnVoiceHandle sourceIdentity_ = 0;
    CompletionOwnerRef completionOwner_{};
    KnownCompletionPredicateV1 predicate_{};
    DecisionToken currentDecision_{};
    OccurrenceToken currentOccurrence_{};
    TimelineTransactionProgramRef sourceRuntimeProgram_{};
    ProgramGeneration sourceProgramGeneration_ = 0;
    TimelineSemanticTarget sourceTarget_{};
    ImmediateLaneTimeDomain sourceDomain_ = ImmediateLaneTimeDomain::RelativeToAnchor;
    std::uint64_t sourceOffset_ = 0, sourceFixedBase_ = 0;
    void ClearCertificateAfterNativeDisposition() noexcept {
        phase_ = Phase::Empty; receiver_ = nullptr; root_ = 0;
        attemptGeneration_ = 0; marker_ = 0; lane_ = {};
        originals_ = {}; groups_ = {}; reservedInputs_ = {}; provisionalAnchor_ = 0;
        queue_ = {}; initial_ = {}; conditional_ = {}; issueSequence_ = 0; world_ = 0; transport_ = 0;
        admissionOwner_ = {}; queueOwner_ = {}; service_ = {}; partition_ = {};
        invocationGeneration_ = 0; queueRoot_ = 0; current_ = nullptr;
        bank_ = nullptr; bankGeneration_ = 0; sourceArm_ = {}; sourceIdentity_ = 0;
        completionOwner_ = {}; predicate_ = {}; currentDecision_ = {}; currentOccurrence_ = {};
        sourceRuntimeProgram_ = {}; sourceProgramGeneration_ = 0; sourceTarget_ = {};
        sourceDomain_ = ImmediateLaneTimeDomain::RelativeToAnchor;
        sourceOffset_ = 0; sourceFixedBase_ = 0; binding_ = {};
    }
};

// Serialized logic-producer structural loan. Borrow cannot bind a clock,
// withdraw C1, select a future, read PCM or mutate the retained Current.
class OriginalPreparedInitialSingleQueueOrigin {
public:
    OriginalPreparedInitialSingleQueueOrigin() noexcept = default;
    OriginalPreparedInitialSingleQueueOrigin(const OriginalPreparedInitialSingleQueueOrigin&) = delete;
    OriginalPreparedInitialSingleQueueOrigin& operator=(const OriginalPreparedInitialSingleQueueOrigin&) = delete;
    OriginalPreparedInitialSingleQueueOrigin(OriginalPreparedInitialSingleQueueOrigin&& other) noexcept { Take(other); }
    OriginalPreparedInitialSingleQueueOrigin& operator=(OriginalPreparedInitialSingleQueueOrigin&& other) noexcept {
        if (this != &other) { Return(); Take(other); }
        return *this;
    }
    ~OriginalPreparedInitialSingleQueueOrigin() { Return(); }
    bool Valid() const noexcept {
        return record_ != nullptr && receiver_ != nullptr && marker_ != 0 &&
            record_->receiver_ == receiver_ && record_->marker_ == marker_ &&
            record_->root_ == root_ && record_->attemptGeneration_ == generation_ &&
            record_->lane_.slot == laneIdentity_.slot && record_->lane_.generation == laneIdentity_.generation &&
            laneReceiver_ != nullptr && laneReceiver_->IsOriginalAttemptLifetimePinFor(lane_, laneIdentity_, root_) &&
            pool_ != nullptr && groups_[0].Valid() && groups_[1].Valid() &&
            groups_[0].Identity() == record_->groups_[0] && groups_[1].Identity() == record_->groups_[1] &&
            queueReceiver_ != nullptr && queueReceiver_->IsOriginalLifetimePinFor(parent_, record_->queue_) &&
            bank_.Valid() && bank_.Generation() == record_->bankGeneration_ &&
            current_.Valid() && current_.HasOriginalPlayableRetention();
    }
    bool Borrow(OriginalPreparedInitialSingleQueueOrigin* out) const noexcept {
        if (out == nullptr || out == this || out->record_ != nullptr || !Valid()) return false;
        OriginalPreparedInitialSingleQueueOrigin loan;
        if (!lane_.Borrow(&loan.lane_) || !groups_[0].Borrow(&loan.groups_[0]) ||
            !groups_[1].Borrow(&loan.groups_[1]) || !parent_.Borrow(&loan.parent_) ||
            !bank_.Borrow(&loan.bank_) || !current_.Borrow(&loan.current_)) return false;
        loan.CopyCertificate(*this);
        *out = std::move(loan);
        return true;
    }
    bool ObserveInstalledCurrent() const noexcept { return Valid() && current_.ObserveInstalled(); }
    bool CaptureInitialBinding(FrontierEntryReceiptRef* entry, std::array<std::uint64_t, 4>* frames) const noexcept {
        if (entry == nullptr || frames == nullptr || !Valid() ||
            record_->phase_ != OriginalInitialC0FactoryRecord::Phase::Bound) return false;
        *entry = record_->binding_.entry;
        *frames = {record_->binding_.anchor, record_->binding_.initial, record_->binding_.source, record_->binding_.ack};
        return true;
    }
    void Return() noexcept {
        // Drop all pointer/certificate access before returning the final native
        // Lane loan which permits the actual fixed attempt to be retired/reused.
        record_ = nullptr; receiver_ = nullptr; marker_ = 0; root_ = 0; generation_ = 0;
        laneIdentity_ = {}; laneReceiver_ = nullptr; pool_ = nullptr; queueReceiver_ = nullptr;
        current_.Release(); bank_.Release(); parent_.Release();
        groups_[1].Release(); groups_[0].Release(); lane_.Return();
    }
private:
    friend struct Engine;
    void CopyCertificate(const OriginalPreparedInitialSingleQueueOrigin& other) noexcept {
        record_ = other.record_; receiver_ = other.receiver_; marker_ = other.marker_;
        root_ = other.root_; generation_ = other.generation_; laneIdentity_ = other.laneIdentity_;
        laneReceiver_ = other.laneReceiver_; pool_ = other.pool_; queueReceiver_ = other.queueReceiver_;
    }
    void Take(OriginalPreparedInitialSingleQueueOrigin& other) noexcept {
        CopyCertificate(other);
        lane_ = std::move(other.lane_); groups_ = std::move(other.groups_);
        parent_ = std::move(other.parent_); bank_ = std::move(other.bank_); current_ = std::move(other.current_);
        other.record_ = nullptr; other.receiver_ = nullptr; other.marker_ = 0;
        other.root_ = 0; other.generation_ = 0; other.laneIdentity_ = {};
        other.laneReceiver_ = nullptr; other.pool_ = nullptr; other.queueReceiver_ = nullptr;
    }
    const OriginalInitialC0FactoryRecord* record_ = nullptr;
    const Engine* receiver_ = nullptr;
    ImmediateActionLane* laneReceiver_ = nullptr;
    ScheduledTransactionPool* pool_ = nullptr;
    QueueInstanceTable* queueReceiver_ = nullptr;
    std::uint64_t marker_ = 0, root_ = 0, generation_ = 0;
    ImmediateLaneHandle laneIdentity_{};
    OriginalImmediateLaneAttemptLifetimePin lane_{};
    std::array<OriginalQueueFutureGroupLifetimePin, 2> groups_{};
    QueueInstanceTable::OriginalLifetimePin parent_{};
    EngineQueueProgramBank::OriginalLifetimePin bank_{};
    PreparedSingleCurrentOriginBundle current_{};
};

struct EngineInitialSelectionProducer {
    EngineFrontierAttemptToken token{};
    EnginePlayableServiceReference service{};
    SelectionPendingBatchIdentityV1 identity{};
    ActionFiringHandle firing = 0;
    std::uint64_t executeFrame = 0;
    std::uint32_t executionOrdinal = 0;
    bool variableControl = false;
    bool returned = false;
};

struct EngineSelectionPublicationCell {
    EnginePendingSelectionBatch* owner = nullptr;
    EngineActionPlayStorage* cutStorage = nullptr;
    VariableReadCutRef cut{};
};

struct EngineImmediateEntryStorageDemand {
    std::uint32_t selectionProducers = 0;
    std::uint32_t plainSources = 0;
    std::uint32_t plainStops = 0;
    std::uint32_t privateVoices = 0;
    bool queueCoordinators = false;
};

struct EngineImmediateQueueCoordinators {
    PreparedDecisionReservation initialQueueCoordinatorReservation{};
    DecisionToken initialQueueCoordinator{};
    ArmGroupToken initialQueueCoordinatorArmGroup{};
    bool initialQueueCoordinatorArmGroupPrepared = false;
    ScheduleGroupSliceIdentity initialQueuePrimaryGroup{};
    FrontierActivationDescriptor initialQueueDescriptor{};
    PreparedDecisionReservation queueContinuationCoordinatorReservation{};
    DecisionToken queueContinuationCoordinator{};
    ArmGroupToken queueContinuationCoordinatorArmGroup{};
    bool queueContinuationCoordinatorArmGroupPrepared = false;
    ScheduleGroupSliceIdentity queueContinuationPrimaryGroup{};
    FrontierActivationDescriptor queueContinuationDescriptor{};
};

struct EngineImmediateEntryAttempt {
    ImmediateLaneHandle lane{};
    // Only the same native Reserve can fill this fixed baseline. It is not
    // an audio admission gate and is consumed only by genuine final Retire.
    OriginalImmediateLaneAttemptLifetimePin originalLaneLifetime;
    ActionFiringHandle originalLaneFactoryRoot = 0;
    std::uint64_t originalLaneFactoryAttemptGeneration = 0;
    ImmediateLaneDemand originalLaneDemand{};
    std::unique_ptr<OriginalInitialC0FactoryRecord> originalC0Factory;
    ImmediateEntryAttemptGate gate{};

    const EngineImmediateQueueCoordinators& QueueCoordinators() const noexcept {
        static constexpr EngineImmediateQueueCoordinators empty{};
        return queueCoordinators_ == nullptr ? empty : *queueCoordinators_;
    }
    EngineImmediateQueueCoordinators& PreparedQueueCoordinators() noexcept {
        assert(queueCoordinators_ != nullptr);
        return *queueCoordinators_;
    }
    void ClearQueuePrimaryGroups() noexcept {
        if (queueCoordinators_ == nullptr) return;
        queueCoordinators_->initialQueuePrimaryGroup = {};
        queueCoordinators_->queueContinuationPrimaryGroup = {};
    }
    bool HasQueueCoordinators() const noexcept { return queueCoordinators_ != nullptr; }
    EnginePlayableServiceToken queueContinuationService{};
    QueueInstanceToken queueContinuationQueue{};
    ConditionalQueueVersionToken queueContinuationVersion{};
    DecisionToken queueContinuationMemberDecision{};
    bool queueContinuationFailed = false;
    ActionTerminalReason laneFailureReason = ActionTerminalReason::None;
    std::uint32_t queueContinuationHead = UINT32_MAX;
    std::uint32_t queueContinuationCount = 0;
    std::uint32_t queueFutureHead = UINT32_MAX;
    std::uint32_t queueFutureCount = 0;
    std::uint32_t producerSlot = UINT32_MAX;
    std::uint64_t producerGeneration = 0;
    EngineFrontierAttemptToken privateVcProducerHead{};
    std::uint32_t privateVcProducerCount = 0;
    bool privateVcPoolPublished = false;
    // These cells locate the unique batch retained by its ordinary/VC holder.
    // Their identity survives Lane retirement until every original owner exits.
    std::vector<EngineInitialSelectionProducer> selectionProducers;
    std::vector<PendingSelectionBatchCommitV1> selectionCommitInputs;
    std::vector<EngineSelectionPublicationCell> selectionPublicationCells;
    ActionFiringHandle selectionCensusRoot = 0;
    std::uint64_t selectionCensusGeneration = 0;
    std::uint32_t selectionProducerCount = 0;
    std::uint64_t generation = 0;
    ActionFiringHandle root = 0;
    EnginePlayableServiceToken initialService{};
    std::uint64_t initialInvocationGeneration = 0;
    InitialSoundQueueCohortReceipt soundQueueCohort{};
    std::uint64_t initialEntryFrame = 0;
    bool initialMediaWaitAllowed = false;
    bool hasTimedPlaySibling = false;
    std::uint64_t entryQuantum = 0;
    std::uint64_t lastQuantum = 0;
    std::uint32_t entryEventCount = 0;
    PreparedTransactionBatch entryTransactions{};
    PreparedTransactionBatch futureTransactions{};
    bool producerAbortPending = false;
    bool producerAbortFullyPrivate = false;
    bool producerAbortRetiredSources = false;
    bool producerAbortPartialArmPublished = false;
    bool partialInitialActivationRemoved = false;
    bool producerAbortVoicesCaptured = false;
    bool producerAbortPrivateTailReady = false;
    bool producerAbortMembersMarked = false;
    bool producerAbortClosing = false;
    bool producerAbortPendingVariableStop = false;
    bool producerExposureReleased = false;
    bool producerFailureCapacity = false;
    bool producerAbortMirrorPreActivation = false;
    bool producerAbortMirrorProved = false;
    bool producerAbortMirrorHoldersReleased = false;
    bool producerAbortMirrorGroupsCancelled = false;
    InitialQueuePrivateCleanupPhase privateCleanupPhase =
        InitialQueuePrivateCleanupPhase::None;
    bool privateInitialBindingsReleased = false;
    bool privateContinuationBindingsReleased = false;
    bool privateInitialCoordinatorRolledBack = false;
    bool privateContinuationCoordinatorRolledBack = false;
    bool privateInitialActivationCancelled = false;
    bool privateContinuationActivationCancelled = false;
    std::vector<EnginePlainImmediateSource> plainSources;
    std::vector<EnginePlainImmediateStopRef> plainStops;
    PrivateReservedPlainLayoutCommitProof plainLayout{};
    std::uint32_t plainSourceCount = 0;
    std::uint32_t plainStopCount = 0;
    std::uint64_t plainAnchor = 0;
    std::uint64_t plainFirstDue = 0;
    bool plainSelected = false;
    bool plainGeometryChosen = false;
    bool plainLayoutConsumed = false;
    bool plainArmsPinned = false;
    bool plainPublished = false;
    bool plainAbortPending = false;
    HARKEN_MONITOR_FIELD MonitorControlCause plainCancellationCause{};
    std::uint8_t plainCancellationIntent = 0;
    std::uint32_t plainCancellationFadeMs = 0;
    bool plainReferencesReturned = false;
    std::vector<EnginePrivateInitialQueueVoice> privateVoices;
    std::uint32_t privateVoiceCount = 0;
    bool active = false;
private:
    friend struct Engine;
    // Prepared before Lane reservation; retain both records at stable addresses
    // through cancellation, receipt readers and reuse of this attempt.
    std::unique_ptr<EngineImmediateQueueCoordinators> queueCoordinators_;
};
bool ResumePendingPlayableCancellation(Engine&, EnginePlayableServiceRow&) noexcept;

struct PlayableStorageLayout {
    explicit PlayableStorageLayout(const EngineConfig& config)
        : knownLeaves(config.maxKnownScheduleLeaves),
          liveRows(config.maxVariableControlLiveRows),
          memberStride(CheckedStride(2u, knownLeaves, 1u, liveRows)),
          pairedStride(CheckedStride(2u, knownLeaves)),
          currentEventStride(std::max(
              CheckedStride(2u, knownLeaves),
              CheckedStride(1u, knownLeaves, 1u, liveRows))),
          initialProgramStride(
              CheckedStride(1u, knownLeaves, 1u, liveRows)),
          endpointStride(knownLeaves),
          continuousStride(liveRows) {}

    std::size_t MemberBase(std::size_t rowIndex) const noexcept {
        return rowIndex * memberStride;
    }
    std::size_t PairedBase(std::size_t rowIndex) const noexcept {
        return rowIndex * pairedStride;
    }
    std::size_t CurrentEventBase(std::size_t rowIndex) const noexcept {
        return rowIndex * currentEventStride;
    }
    std::size_t InitialProgramBase(std::size_t rowIndex) const noexcept {
        return rowIndex * initialProgramStride;
    }
    std::size_t EndpointBase(std::size_t rowIndex) const noexcept {
        return rowIndex * endpointStride;
    }
    std::size_t ContinuousBase(std::size_t rowIndex) const noexcept {
        return rowIndex * continuousStride;
    }
    std::size_t PackedDiscreteTransitionOffset(
        std::size_t memberOffset) const noexcept {
        return knownLeaves +
            (memberOffset - (knownLeaves + liveRows));
    }

    const std::uint32_t knownLeaves;
    const std::uint32_t liveRows;
    const std::uint32_t memberStride;
    const std::uint32_t pairedStride;
    const std::uint32_t currentEventStride;
    const std::uint32_t initialProgramStride;
    const std::uint32_t endpointStride;
    const std::uint32_t continuousStride;

private:
    static std::uint32_t CheckedStride(
        std::uint32_t firstScale, std::uint32_t first,
        std::uint32_t secondScale = 0,
        std::uint32_t second = 0) {
        const std::uint64_t value =
            static_cast<std::uint64_t>(firstScale) * first +
            static_cast<std::uint64_t>(secondScale) * second;
        if (value > std::numeric_limits<std::uint32_t>::max()) {
            throw harken::detail::LogicPreparationFailure{};
        }
        return static_cast<std::uint32_t>(value);
    }

};
} // namespace harken
