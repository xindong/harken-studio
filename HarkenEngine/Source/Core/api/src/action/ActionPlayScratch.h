#pragma once

#include "../BusEffectSettings.h"
#include "../EngineFrontierOwnerLedger.h"
#include "../EngineNativeVoiceSide.h"
#include "../PackLogicStore.h"
#include "../PlayableRuntime.h"
#include "../PreparedSingleCurrentOriginBundle.h"
#include "../TopologySlotPlan.h"
#include "../playback/FrontierState.h"
#include "../playback/InstanceStorage.h"
#include "../playback/PlayableServiceRow.h"
#include "../playback/ServiceStorage.h"
#include "../schedule/ScheduleState.h"
#include "../schedule/TimelineService.h"
#include "ActionPlayStorage.h"
#include "ActionState.h"
#include "EntryState.h"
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
#include "harken/core/DeferredIntentPool.h"
#include "harken/core/EngineConfig.h"
#include "harken/core/ImmediateActionLane.h"
#include "harken/core/MonitorRequest.h"
#include "harken/core/OccurrenceStatePool.h"
#include "harken/core/OriginalImmediateLaneConditionalProjection.h"
#include "harken/core/PackComposition.h"
#include "harken/core/PlayableInstanceTable.h"
#include "harken/core/PlayablePropertyCut.h"
#include "harken/core/PrivateSelectedQueueFutureCalendar.h"
#include "harken/core/QueueContinuationLane.h"
#include "harken/core/QueueRuntime.h"
#include "harken/core/RuntimeWorkIndex.h"
#include "harken/core/ScheduledTransactionPool.h"
#include "harken/core/StableSlotStorage.h"
#include "harken/core/TimelineArmTable.h"
#include "harken/core/TimelinePlanner.h"
#include "harken/core/TransitionInstancePool.h"
#include "harken/core/VariableControlRuntime.h"
#include "harken/core/VoiceLedger.h"
#include "harken/media/StreamManager.h"
#include "harken/param/BindingTable.h"
#include "harken/param/MeterProbe.h"
#include "harken/param/ParamSystem.h"
#include "harken/param/VariableService.h"
#include "harken/render/BuiltinEffects.h"
#include "harken/render/BusTree.h"
#include "harken/render/EffectPool.h"
#include "harken/render/OriginalSourceSubmission.h"
#include "harken/render/VoicePool.h"

namespace harken {
struct EngineActionPlayScratch {
    // All page/lane groups are covered by this scratch's single exposure owner.
    static constexpr std::uint32_t kFrontierExposureOwnerCapacity = 1;
    explicit EngineActionPlayScratch(EngineActionPlayStorage& persistent) noexcept
        : storage(persistent),
          pendingVariableReplacementTops(persistent.pendingVariableReplacementTops),
          pendingVariableReplacementTopology(persistent),
          pendingVariableReplacementLeaves(persistent.pendingVariableReplacementLeaves),
          playableTreeExecutor(*persistent.playableTreeExecutor),
          variableControlOuterPathChildren(persistent.variableControlOuterPathChildren),
          variableControlOuterPathContainerRows(persistent.variableControlOuterPathContainerRows),
          variableControlNestedPrefixOrdinals(persistent.variableControlNestedPrefixOrdinals),
          variableControlNestedPrefixPath(persistent.variableControlNestedPrefixPath),
          variableControlChildren(persistent.variableControlChildren),
          variableControlChildKinds(persistent.variableControlChildKinds),
          variableControlLeafChildren(persistent.variableControlLeafChildren),
          variableControlContainerRows(persistent.variableControlContainerRows),
          variableControlNestedParentIndices(persistent.variableControlNestedParentIndices),
          variableControlNestedPathOrdinals(persistent.variableControlNestedPathOrdinals),
          variableControlNestedModes(persistent.variableControlNestedModes),
          variableControlNestedVariableControls(persistent.variableControlNestedVariableControls),
          variableControlNestedServices(persistent.variableControlNestedServices),
          variableControlNestedDecisions(persistent.variableControlNestedDecisions),
          variableControlNestedSelectedChildOrdinals(persistent.variableControlNestedSelectedChildOrdinals),
          variableControlNestedContinuationOrdinals(persistent.variableControlNestedContinuationOrdinals),
          variableControlLeafHandles(persistent.variableControlLeafHandles),
          variableControlLeafEpochs(persistent.variableControlLeafEpochs),
          variableControlInitialCommittedSlices(persistent.initialControlSlices),
          variableControlNestedDecisionOwnerContexts(persistent.variableControlNestedDecisionOwnerContexts),
          variableControlNestedOwnerContexts(persistent.variableControlNestedOwnerContexts) {
        std::fill(pendingVariableReplacementTops.begin(), pendingVariableReplacementTops.end(),
            PendingVariableReplacementTop{});
        std::fill(pendingVariableReplacementLeaves.begin(), pendingVariableReplacementLeaves.end(),
            PendingVariableReplacementLeaf{});
        privateInitialVcPageCohort.laneMemberManifests = persistent.privateInitialVcLaneMembers;
        if (persistent.containerStoragePrepared) PrepareQueueScratchArrays();
    }
    ~EngineActionPlayScratch() {
        // Retain the column storage, but end prepared ownership with this scratch.
        // Fresh cells keep the original defaults and stable addresses for reuse.
        const auto reset = []<class T>(std::vector<T>& column) noexcept {
            for (auto it = column.rbegin(); it != column.rend(); ++it)
                std::destroy_at(std::addressof(*it));
            for (auto& value : column) std::construct_at(std::addressof(value));
        };
        // Owners release their proofs before the reservations they reference.
        reset(variableControlNestedOwnerContexts);
        reset(variableControlNestedDecisionOwnerContexts);
        reset(variableControlLeafEpochs);
        reset(variableControlLeafHandles);
        reset(variableControlNestedContinuationOrdinals);
        reset(variableControlNestedSelectedChildOrdinals);
        reset(variableControlNestedDecisions);
        reset(variableControlNestedServices);
        reset(variableControlNestedVariableControls);
        reset(variableControlNestedPrefixPath);
        reset(variableControlNestedPrefixOrdinals);
        reset(variableControlOuterPathContainerRows);
        reset(variableControlOuterPathChildren);
    }
    EngineActionPlayStorage& storage;
    HARKEN_MONITOR_FIELD MonitorControlCause cancellationCause{};
    bool cancellationCauseAccepted = false;
    std::uint32_t frontierServiceCount = 0;
    std::uint32_t frontierQueueCount = 0;
    std::uint32_t queueFutureAttemptCount = 0;
    std::uint32_t frontierPolicyCount = 0;
    bool frontierSelectedQueue = false;
    std::uint32_t initialFrontierSideCount = 0;
    EnginePlayableServiceReference frontierInitialChild{};
    EnginePlayableServiceReference frontierResourceService{};

    struct PreparedAuthorityOwnerContext {
        Engine* engine = nullptr;
        std::uint64_t worldGeneration = 0;
        PackPartitionLease packLease{};
        bool pack = false;
        bool frozen = false;
        EnginePlayableServiceRow* service = nullptr;
        EngineFrontierOwnerLedger* dependencies = nullptr;
    } authorityOwnerContext{};
    bool authorityOwnerRegistered = false;
    bool frontierOwnerBatchRegistered = false;
    bool frontierOwnerLedgerComplete = false;
    struct PrivateInitialVcPageCohort {
        enum class Backing : std::uint8_t { None, Page, ImmediateLane };
        Backing backing = Backing::None;
        std::uint64_t cohortRoot = 0;
        std::array<ScheduleGroupSliceIdentity, 2> laneSides{};
        ScheduleGroupSliceIdentity lanePrimary{};
        std::array<PreparedPrivateImmediateLaneGroup, 3> laneOriginals{};
        std::array<PrivateImmediateLaneGroupTransferProof, 3> laneTransferProofs{};
        std::span<ImmediateLaneMemberManifest> laneMemberManifests{};
        std::uint32_t laneMemberCount = 0;
        std::uint32_t laneOwnedGroupCount = 0;
        bool laneAcceptedOriginals = false;
        std::uint32_t laneArmPreparationCount = 0;
        ImmediateLaneHandle originalLane{};
        ImmediateLaneDemand originalLaneDemand{};
        bool laneTransferRequired = false;
        bool laneMembersDeclared = false;
        std::uint32_t laneFirstMemberOrdinal = UINT32_MAX;
        std::uint32_t laneEntryOrdinal = UINT32_MAX;
        FrontierEntryReceiptRef laneEntry{};
        EngineFrontierAttemptToken rootProducerNext{};
        std::uint64_t rootProducerGeneration = 0;
        EnginePlayablePartitionToken rootProducerPartition{};
        std::uint64_t rootProducerInvocationGeneration = 0;
        bool rootActivationDischarged = false;
        bool rootSideDecisionsInvalidated = false;
        bool rootExposureReleased = false;
        bool pageTransferRequired = false;
        PreparedPageGroupTransferScope pageTransferScope{};
        std::array<PreparedPageGroupTransferProof, 3> pageTransferProofs{};
        std::array<ScheduleGroupSliceIdentity, 3> pageProspectiveIdentities{};
        std::array<ScheduleGroupSliceIdentity, 2> pageConsumedSideIdentities{};
        void ReleasePageTransferProofs() noexcept {
            pageBatchTransferProof.Release();
            for (auto& proof : pageTransferProofs) proof.Release();
        }
        bool PageTransferHeld(const PreparedScheduleGroupSlice& primary) const noexcept {
            if (pageBatchTransferProof.Valid()) return true;
            if (primary.Held()) return true;
            for (const auto& original : sides) if (original.Held()) return true;
            for (const auto& proof : pageTransferProofs) if (proof.Valid()) return true;
            return false;
        }
        bool pageBatchSelected = false;
        bool pageBatchBindingsStarted = false;
        bool pageBatchConsumed = false;
        std::uint64_t pageBatchCancelledAttemptGeneration = 0;
        PreparedPageBatchTransferProof pageBatchTransferProof{};
        std::array<FrontierEventBinding, 5> pageBatchPlannedBindings{};
        WorldGeneration pageBatchWorld = 0;
        TransportEpoch pageBatchTransport = 0;
        std::array<ConsumedEvent, 5> pageBatchOriginalEvents{};
        void ReleaseLaneTransferProofs() noexcept {
            for (auto& proof : laneTransferProofs) proof.Release();
        }
        bool LaneTransferHeld() const noexcept {
            for (const auto& original : laneOriginals) if (original.Held()) return true;
            for (const auto& proof : laneTransferProofs) if (proof.Valid()) return true;
            return false;
        }
        LogicCommitSequence sequence = 0;
        std::uint64_t frame = 0;
        std::uint64_t attemptGeneration = 0;
        DecisionReserveRequest coordinatorRequest{};
        DecisionToken coordinator{};
        ArmGroupToken coordinatorGroup{};
        std::array<PreparedScheduleGroupSlice, 2> sides{};
        std::array<ScheduleGroupSliceInput, 2> descriptors{};
        std::array<TimelineArmToken, 2> members{};
    } privateInitialVcPageCohort{};
    std::uint32_t frontierCurrentVoiceOwnerCount = 0;
    struct PreparedVariableControlExposureOwnerContext {
        Engine* engine = nullptr;
        EngineActionPlayScratch* scratch = nullptr;
        EnginePlayableServiceRow* row = nullptr;
    } variableControlExposureOwnerContext{};
    struct PreparedTimelineVoiceOwnerContext {
        PreparedTimelineVoiceOwnerContext() noexcept = default;
        PreparedTimelineVoiceOwnerContext(Engine* e, EnginePreparedTimelineVoiceStart* t, bool c) noexcept : engine(e), token(t), committed(c) {}
        Engine* engine = nullptr;
        EnginePreparedTimelineVoiceStart* token = nullptr;
        bool committed = false;
        TimelineArmTable::PreparedCommitProof armCommitProof{};
        VoiceLedger::PreparedCommitProof ledgerCommitProof{};
        VoicePool::PreparedCommitProof voiceCommitProof{};
        std::array<EffectPoolBank::PreparedCommitProof, kTimelineMaxVoiceEffects> effectCommitProofs{};
        bool HasEffectCommitProofs() const noexcept {
            for (const auto& proof : effectCommitProofs) if (proof.Valid()) return true;
            return false;
        }
        bool EffectsProved() const noexcept {
            if (token == nullptr || token->effectCount > effectCommitProofs.size()) return false;
            for (std::uint32_t i = 0; i < token->effectCount; ++i)
                if (!effectCommitProofs[i].Valid()) return false;
            return true;
        }
        bool preparedCommitProofsRequired = false;
        void ReleaseCommitProofs() noexcept {
            armCommitProof.Release();
            ledgerCommitProof.Release();
            voiceCommitProof.Release();
            for (auto& proof : effectCommitProofs) proof.Release();
        }
    };
    using NativeVoiceSide = EngineNativeVoiceSide<
        EnginePreparedTimelineVoiceStart, PreparedTimelineVoiceOwnerContext>;

    struct PreparedSelectionOwnerContext {
        SelectionMemoryTableV1* table = nullptr;
        PreparedSelectionPlayV1* token = nullptr;
        bool committed = false;
    };
    struct PreparedPendingSelectionOwnerContext {
        EngineActionPlayStorage* storage = nullptr;
        std::uint64_t generation = 0;
        SelectionMemoryTableV1* table = nullptr;
        static bool Validate(void* opaque) noexcept {
            const auto* context = static_cast<PreparedPendingSelectionOwnerContext*>(opaque);
            return context != nullptr && context->storage != nullptr && context->generation != 0 &&
                context->storage->generation == context->generation &&
                context->storage->initialSelection.BoundFor(context->generation) &&
                context->storage->initialSelectionBatch.MatchesOwner(
                    context->table, context->storage->initialSelection.identity);
        }
        static bool Commit(void* opaque, std::uint64_t ticket) noexcept {
            auto* context = static_cast<PreparedPendingSelectionOwnerContext*>(opaque);
            return Validate(opaque) && context->storage->initialSelectionBatch.Accept(ticket);
        }
        static bool Cancel(void* opaque) noexcept {
            auto* context = static_cast<PreparedPendingSelectionOwnerContext*>(opaque);
            return context != nullptr && context->storage != nullptr && context->generation != 0 &&
                context->storage->generation == context->generation &&
                (context->storage->initialSelectionBatch.Empty() ||
                 (context->storage->initialSelectionBatch.MatchesOwner(
                      context->table, context->storage->initialSelection.identity) &&
                  context->storage->initialSelectionBatch.Cancel()));
        }
    } pendingSelectionOwnerContext{};
    struct PreparedDirectSelectionOwnerContext {
        SelectionMemoryTableV1* table = nullptr;
        SelectionDeltaRefV1 delta{};
    };
    struct PreparedDirectExposureOwnerContext {
        Engine* engine = nullptr;
        EngineActionPlayScratch* scratch = nullptr;
    } directExposureOwnerContext{};
    std::array<PreparedDirectSelectionOwnerContext, kSelectionPathNodeCapacity>
        directSelectionOwnerContexts{};
    std::uint32_t directSelectionOwnerCount = 0;
    CommandQueue::BatchReservation directCommandReservation{};
    bool directCommandsReserved = false;
    EnginePlayableServiceReference pendingVariableReplacementService{};
    EngineFrontierAttemptToken pendingVariableReplacementProducer{};
    struct PendingVariableCohortClose {
        OriginalPendingVariableProducerRetention::Pin loan;
        const EngineImmediateEntryAttempt* attempt = nullptr;
        std::uint64_t generation = 0;
        EngineActionPlayStorage* nextStorage = nullptr;
        bool groupReturned = false;
    } pendingVariableCohortClose;
    std::uint64_t pendingVariableReplacementEntryGeneration = 0;
    VariableReadCutRef pendingVariableReplacementCut{};
    std::uint32_t pendingVariableReplacementCommandCount = 0;
    using PendingVariableReplacementTop = EnginePendingVariableReplacementTop;
    std::vector<PendingVariableReplacementTop>& pendingVariableReplacementTops;
    std::uint32_t pendingVariableReplacementTopCount = 0;
    class PendingVariableReplacementTopology {
        friend struct Engine;
        using Node = EnginePendingVariableReplacementTopologyNode;
        std::vector<Node>& nodes;
        std::vector<std::uint32_t>& leafNodes;
        std::vector<std::uint32_t>& leafTops;
        std::uint32_t nodeCount = 0;
        bool sealed = false;
        EngineFrontierAttemptToken futureParent{}, futurePreparation{};
        EnginePlayableServiceReference futureService{};
        EnginePlayablePartitionToken futurePartition{};
        QueueInstanceToken futureQueue{};
        PlayableInstanceHandle futureRoot = 0;
    public:
        explicit PendingVariableReplacementTopology(EngineActionPlayStorage& persistent) noexcept
            : nodes(persistent.pendingVariableReplacementNodes),
              leafNodes(persistent.pendingVariableReplacementLeafNodes),
              leafTops(persistent.pendingVariableReplacementLeafTops) {
            for (auto& node : nodes) node = Node{};
            std::fill(leafNodes.begin(), leafNodes.end(), 0u);
            std::fill(leafTops.begin(), leafTops.end(), 0u);
        }
        PendingVariableReplacementTopology(const PendingVariableReplacementTopology&) = delete;
        PendingVariableReplacementTopology& operator=(const PendingVariableReplacementTopology&) = delete;
        ~PendingVariableReplacementTopology() {
            // Scratch reset releases every original at the former inline-array lifetime boundary.
            for (auto& node : nodes) node.original.Release();
        }
        void ReturnOriginalLifetimes() noexcept {
            for (std::uint32_t index = 0; index < nodeCount; ++index) nodes[index].original.Release();
        }
    } pendingVariableReplacementTopology;
    struct PendingVariableReplacementControl {
        EnginePlayableServiceReference service{};
        VariableControlInstanceToken instance{};
        VariableControlSide side = VariableControlSide::Discrete;
        DecisionToken decision{};
        BankVersionToken bank{};
        DecisionReserveRequest input{};
        VariableControlInstanceTable::OriginalInitialSideReceipt original;
        std::uint32_t preparationIndex = UINT32_MAX;
        ArmGroupToken armGroup{};
        std::uint16_t nativeMemberCount = 0;
    };
    static constexpr std::size_t kPendingVariableReplacementControlCapacity =
        2u * (kMaxActionVariableControlOwnerTokens + 1u);
    std::vector<PendingVariableReplacementControl> pendingVariableReplacementControls;
    std::uint32_t pendingVariableReplacementControlCount = 0;
    using PendingVariableReplacementLeaf = EnginePendingVariableReplacementLeaf;
    std::vector<PendingVariableReplacementLeaf>& pendingVariableReplacementLeaves;
    std::uint32_t pendingVariableReplacementLeafCount = 0;
    std::uint64_t pendingVariableReplacementAnchorFrame = 0;
    ImmediateLaneHandle pendingVariableReplacementLane{};
    ImmediateLaneDemand pendingVariableReplacementDemand{};
    std::uint32_t pendingVariableReplacementPlacedEventCount = 0;
    static constexpr std::size_t kPendingVariableReplacementQueueCapacity = 2u * kMaxKnownScheduleLeaves;
    static constexpr std::size_t kPendingVariableReplacementGroupCapacity =
        kPendingVariableReplacementControlCapacity + 1u + 4u * kPendingVariableReplacementQueueCapacity;
    std::vector<ScheduleGroupSliceIdentity> pendingVariableReplacementGroups;
    struct PendingVariableReplacementQueueLane {
        std::uint32_t queueIndex = UINT32_MAX;
        std::uint32_t recordIndex = UINT32_MAX;
        std::uint64_t recordGeneration = 0;
        std::uint32_t groupOffset = UINT32_MAX;
        std::uint32_t groupCount = 0;
        bool continuation = false;
        bool natural = false;
        std::array<bool, 4> groupBound{};
        std::array<bool, 2> decisionBound{};
        std::array<bool, 2> decisionCommitted{};
        bool activationPrepared = false;
        bool coordinatorCommitted = false;
    };
    std::vector<PendingVariableReplacementQueueLane> pendingVariableReplacementQueueLanes;
    std::uint32_t pendingVariableReplacementQueueLaneCount = 0;
    PreparedDecisionReservation pendingVariableReplacementCoordinator;
    DecisionFuturePin pendingVariableReplacementPublicationPin;
    std::array<OriginalDecisionLifetimePin, 2> pendingVariableReplacementSideLifetimes;
    struct PendingVariableReplacementEntry {
        DecisionToken coordinator{};
        DecisionReserveRequest coordinatorInput{};
        OriginalDecisionLifetimePin* coordinatorBaseline = nullptr;
        LogicCommitSequence ticket = 0;
        ArmGroupToken coordinatorGroup{};
        bool ticketIssued = false;
        bool activationPrepared = false;
        bool coordinatorCommitted = false;
        bool entryReadUsePrepared = false;
        bool primaryBound = false;
        std::array<ArmGroupToken, kPendingVariableReplacementControlCapacity> sideGroups{};
        std::array<bool, kPendingVariableReplacementControlCapacity> sideCommitted{};
        std::array<bool, kPendingVariableReplacementControlCapacity> groupBound{};
        std::array<bool, kPendingVariableReplacementControlCapacity> sideBound{};
        std::array<bool, kPendingVariableReplacementControlCapacity> decisionBound{};
        std::array<bool, kMaxKnownScheduleLeaves> armPinned{};
        std::array<bool, kMaxKnownScheduleLeaves> admissionBound{};
    } pendingVariableReplacementEntry{};
    bool directExecution = false;
    bool initialMediaWaitAllowed = false;
    bool continuationExecution = false;
    bool initialNativePlacementPending = false;
    bool initialNativeSourcesPublished = false;
    bool initialNativeSourcesRetired = false;
    bool initialForestPublication = false;
    bool initialForestCancellationSealed = false;
    bool nativeEntryDomain = false;
    bool nativeEntryCoordinatorReserved = false;
    std::uint32_t initialFrontierParticipantCount = 0;
    EngineFrontierAttemptToken queueSignalEntryOwner{};
    EngineFrontierAttemptToken initialNativeForestOwner{};
    ParentAudioGroupRef initialExternalAdmission{};
    EngineScheduleChildAttemptOwnerContext* scheduleParentOwner = nullptr;
    EnginePlayableServiceReference nativeEntrySeedService{};
    bool nativeEntryForestRoot = false;
    EngineFrontierAttemptToken initialReadCutOwner{};
    bool queueFutureExecution = false;
    PreparedQueueInstanceV1* queueFuturePreparedQueue = nullptr;
    EngineQueueProgramBank* queueFutureProgramBank = nullptr;
    DecisionToken queueFutureCurrentDecision{};
    EngineFrontierQueueCurrentOwnerContext* queueFutureCanonicalCurrent = nullptr;
    EngineFrontierAttemptToken queueFutureParent{};
    EngineServiceArrayView<std::size_t, kMaxKnownScheduleLeaves> queueFutureMemberSlots{};
    EngineServiceArrayView<EnginePlayableMemberReference, kMaxKnownScheduleLeaves> queueFuturePriorMemberReferences{};
    std::size_t queueFutureMemberBase = 0;
    std::uint32_t queueFutureMemberCount = 0;
    EnginePlayableServiceReference continuationService{};
    EnginePlayablePartitionToken continuationPartition{};
    TimelineExecutionOrder continuationOrder{};
    std::uint64_t continuationTransportEpoch = 0;
    ContainerPlaybackRow continuationParentSnapshot{};
    EngineFrontierAttemptToken continuationScheduleAttempt{};
    std::unique_ptr<EngineScheduleAggregateChild> continuationScheduleChild;
    EngineScheduleAggregateChild* pendingScheduleChild = nullptr;
    OccurrenceToken pendingScheduleOccurrence{};
    bool pendingScheduleOccurrencePrepared = false;
    PlayableInstanceHandle continuationChildRoot = 0;
    bool continuationParentLinked = false;
    DecisionToken frontierCoordinator{};
    bool frontierCoordinatorCancelled = false;
    ArmGroupToken frontierCoordinatorGroup{};
    PreparedScheduleGroupSlice frontierPreparedPrimary{};
    CommittedScheduleGroupSlice frontierPrimary{};
    FrontierActivationDescriptor frontierDescriptor{};
    PreparedQueueSignalAdvanceV1 frontierSignal{};
    struct InitialQueueSignalAdmission {
        explicit InitialQueueSignalAdmission(std::size_t capacity)
            : members(capacity), cancellationArms(capacity), voices(capacity),
              owners(capacity), sources(capacity) {}
        EnginePlayableServiceReference service{};
        DecisionToken decision{};
        ArmGroupToken armGroup{};
        PreparedScheduleGroupSlice prepared{};
        CommittedScheduleGroupSlice committed{};
        ScheduleGroupSliceIdentity group{};
        bool decisionCommitted = false;
        bool decisionCancelled = false;
        bool signalBound = false;
        bool staged = false;
        std::uint32_t memberCount = 0;
        std::vector<TimelineArmToken> members;
        std::array<UnpublishedGroupCancellationHold, 1> cancellationGroups;
        std::vector<UnpublishedArmCancellationHold> cancellationArms;
        std::vector<EnginePreparedTimelineVoiceStart*> voices;
        std::vector<PreparedTimelineVoiceOwnerContext*> owners;
        std::vector<const TimelineArmTable::OriginalUnpublishedSourceDisposition*> sources;
    };
    std::unique_ptr<InitialQueueSignalAdmission> initialQueueSignalAdmission;
    struct InitialSourceAdmission {
        enum class Kind : std::uint8_t { QueueEntry, ScheduleSource };
        explicit InitialSourceAdmission(std::size_t capacity, Kind admissionKind)
            : kind(admissionKind), members(capacity),
              participants(admissionKind == Kind::ScheduleSource ? capacity : 0u),
              cancellationArms(capacity), voices(capacity),
              owners(capacity), sources(capacity) {}
        Kind kind = Kind::QueueEntry;
        EnginePlayableServiceReference service{};
        std::uint64_t entryFrame = 0;
        DecisionToken decision{};
        ArmGroupToken armGroup{};
        PreparedScheduleGroupSlice prepared{};
        CommittedScheduleGroupSlice committed{};
        ScheduleGroupSliceIdentity group{};
        bool decisionCommitted = false;
        bool decisionCancelled = false;
        bool initialBound = false;
        std::uint32_t memberCount = 0;
        std::vector<TimelineArmToken> members;
        std::vector<DecisionParticipantRef> participants;
        std::array<UnpublishedGroupCancellationHold, 1> cancellationGroups;
        std::vector<UnpublishedArmCancellationHold> cancellationArms;
        std::vector<EnginePreparedTimelineVoiceStart*> voices;
        std::vector<PreparedTimelineVoiceOwnerContext*> owners;
        std::vector<const TimelineArmTable::OriginalUnpublishedSourceDisposition*> sources;
    };
    std::vector<std::unique_ptr<InitialSourceAdmission>> initialSourceAdmissions;
    TimelineArmReaderPin frontierArmPin{};
    EngineQueueProgramBank* frontierProgramBank = nullptr;
    using PreparedDecisionOwnerContext = EnginePreparedDecisionOwnerContext;
    struct PreparedActionResourceOwnerContext {
        Engine* engine = nullptr;
        EngineActionPlayScratch* scratch = nullptr;
        EnginePlayableServiceRow* row = nullptr;
        std::uint32_t sourceArmsCommitted = 0;
        std::uint32_t groupSlicesCommitted = 0;
        bool transitionCommitted = false;
        bool armGroupCommitted = false;
        bool queueInitialLaneArmGroupCommitted = false;
        bool conditionalCommitted = false;
        bool transactionsCommitted = false;
        PreparedQueueInstanceV1* preparedQueue = nullptr;
        QueueInstanceToken conditionalQueue{};
        ConditionalQueueVersionToken conditionalVersion{};
        DecisionToken conditionalDecision{};
    };
    struct PreparedOccurrenceOwnerContext {
        OccurrenceStatePool* pool = nullptr;
        OccurrenceToken* token = nullptr;
        bool* prepared = nullptr;
        CompletionOwnerRef* completionOwner = nullptr;
        std::uint64_t observedCompletionBlockSequence = 0;
    };
    struct QueueScratchArrays {
        QueueScratchArrays() noexcept {}
        std::array<std::size_t, kMaxKnownScheduleLeaves> queueFutureMemberSlots{};
        std::array<EnginePlayableMemberReference, kMaxKnownScheduleLeaves> queueFuturePriorMemberReferences{};
        std::array<OccurrenceToken, kMaxKnownScheduleLeaves> queueCurrentLeafOccurrences{};
        std::array<OccurrenceToken, kMaxKnownScheduleLeaves> queueSuccessorLeafOccurrences{};
        std::array<PreparedOccurrenceOwnerContext, kMaxKnownScheduleLeaves> queueCurrentLeafOccurrenceOwnerContexts{};
        std::array<PreparedOccurrenceOwnerContext, kMaxKnownScheduleLeaves> queueSuccessorLeafOccurrenceOwnerContexts{};
        std::array<CommandRecord, kMaxKnownScheduleLeaves> queueSourceCommands{};
        std::array<TimelineArmTable::PreparedCommitInput, kMaxKnownScheduleLeaves> queueSourceArmPreparations{};
    };
    void PrepareQueueScratchArrays() noexcept {
        assert(storage.containerStoragePrepared);
        if (queueScratchArrays_.has_value()) return;
        auto& arrays = queueScratchArrays_.emplace();
        queueFutureMemberSlots.Bind(arrays.queueFutureMemberSlots);
        queueFuturePriorMemberReferences.Bind(arrays.queueFuturePriorMemberReferences);
        queueCurrentLeafOccurrences.Bind(arrays.queueCurrentLeafOccurrences);
        queueSuccessorLeafOccurrences.Bind(arrays.queueSuccessorLeafOccurrences);
        queueCurrentLeafOccurrenceOwnerContexts.Bind(arrays.queueCurrentLeafOccurrenceOwnerContexts);
        queueSuccessorLeafOccurrenceOwnerContexts.Bind(arrays.queueSuccessorLeafOccurrenceOwnerContexts);
        queueSourceCommands.Bind(arrays.queueSourceCommands);
        queueSourceArmPreparations.Bind(arrays.queueSourceArmPreparations);
    }
private:
    // Keep stable inline capacity without constructing unused Queue records.
    std::optional<QueueScratchArrays> queueScratchArrays_;
public:
    struct PreparedQueueInstanceOwnerContext {
        QueueInstanceTable* table = nullptr;
        PreparedQueueInstanceV1* prepared = nullptr;
        QueueInstanceToken* output = nullptr;
#if defined(HARKEN_TEST_CORE_INJECTION)
        std::uint32_t* cancelAttemptsForTest = nullptr;
#endif
        bool committed = false;
        Engine* engine = nullptr;
        EnginePlayableServiceRow* service = nullptr;
        PreparedActionResourceOwnerContext* resources = nullptr;
    };
    using PreparedVariableControlOwnerContext = EnginePreparedVariableControlOwnerContext;
    struct PreparedCompositeOwnerContext {
        CompositeCompletionOwnerPool* pool = nullptr;
        CompositeCompletionOwnerToken* token = nullptr;
        OccurrenceStatePool* occurrences = nullptr;
        bool* preparedFlag = nullptr;
        bool committed = false;
    };

    EnginePlayableServiceRow* row = nullptr;
    PlayableTreeExecutor& playableTreeExecutor;
    PreparedPlayableInstance instance{};
    PreparedVariableControlInstance variableControlInstance{};
    PreparedContainerPlaybackRow variableControlControllerRow{};
    PreparedPlayableInstance variableControlOuterRoot{};
    PreparedContainerPlaybackRow variableControlOuterContainerRow{};
    std::vector<PreparedPlayableInstance>& variableControlOuterPathChildren;
    std::vector<PreparedContainerPlaybackRow>& variableControlOuterPathContainerRows;
    std::uint32_t variableControlOuterPathChildCount = 0;
    std::uint32_t variableControlOuterPathContainerRowCount = 0;
    std::vector<std::uint32_t>& variableControlNestedPrefixOrdinals;
    std::vector<SelectionPathNodeV1>& variableControlNestedPrefixPath;
    std::uint32_t variableControlNestedPrefixCount = 0;
    PlayableInstanceHandle variableControlParentInstance = 0;
    bool variableControlExternalRootOwned = false;
    std::uint64_t variableControlParentEpoch = 0;
    bool variableControlNested = false;
    // The outer path reservations are owned by playableTreeExecutor once
    // nested VariableControl preparation has completed.
    bool variableControlOuterTreeTokensAdopted = false;
    PlayableRootMetadata variableControlOuterRootMetadata{};
    std::vector<PreparedPlayableInstance>& variableControlChildren;
    std::vector<PlayableKind>& variableControlChildKinds;
    std::vector<PreparedPlayableInstance>& variableControlLeafChildren;
    std::vector<PreparedContainerPlaybackRow>& variableControlContainerRows;
    std::vector<std::uint16_t>& variableControlNestedParentIndices;
    std::vector<std::uint32_t>& variableControlNestedPathOrdinals;
    std::vector<std::uint8_t>& variableControlNestedModes;
    std::vector<PreparedVariableControlInstance>& variableControlNestedVariableControls;
    std::vector<EnginePlayableServiceReference>& variableControlNestedServices;
    std::uint32_t variableControlNestedVariableControlCount = 0;
    std::vector<PreparedDecisionReservation>& variableControlNestedDecisions;
    std::array<bool, kMaxKnownScheduleLeaves + 64u>
        variableControlNestedDecisionContinuous{};
    std::vector<std::uint32_t>& variableControlNestedSelectedChildOrdinals;
    std::vector<std::uint32_t>& variableControlNestedContinuationOrdinals;
    std::uint32_t variableControlNestedQueueOwnerIndex = UINT32_MAX;
    std::vector<PlayableInstanceHandle>& variableControlLeafHandles;
    std::vector<std::uint64_t>& variableControlLeafEpochs;
    PreparedPlayableInstance variableControlNestedQueueSuccessor{};
    std::uint32_t variableControlNestedQueueSuccessorOrdinal = 0;
    std::uint32_t variableControlLeafChildCount = 0;
    std::uint32_t variableControlContainerRowCount = 0;
    std::uint32_t variableControlNestedFrontierCount = 0;
    std::uint32_t variableControlChildCount = 0;
    PreparedDecisionReservation variableControlDiscreteDecision{};
    PreparedDecisionReservation variableControlContinuousDecision{};
    std::vector<CommittedScheduleGroupSlice>& variableControlInitialCommittedSlices;
    std::uint32_t variableControlInitialCommittedSliceCount = 0;
    PreparedQueueInstanceV1 queueInstance{};
    // Parent Queue token for an Action that enters a nested Queue. The
    // nested Queue remains the active row queue until it naturally retires.
    PreparedQueueInstanceV1 queueParentInstance{};
    QueueInstanceToken queueInstanceCommitted{};
    QueueInstanceToken queueParentInstanceCommitted{};
    PreparedDecisionReservation queueDecision{};
    PreparedDecisionReservation queueSuccessorDecision{};
    OccurrenceToken queueCurrentOccurrence{};
    EngineServiceArrayView<OccurrenceToken, kMaxKnownScheduleLeaves>
        queueCurrentLeafOccurrences{};
    std::array<bool, kMaxKnownScheduleLeaves>
        queueCurrentLeafOccurrencesPrepared{};
    CompositeCompletionOwnerToken queueCurrentCompositeOwner{};
    CompletionOwnerRef queueCurrentOwner{};
    EngineOriginalCompositeCompletionPreparation* queueCurrentOriginalComposite = nullptr;
    EngineOriginalCompositeCompletionPreparation* queueSuccessorOriginalComposite = nullptr;
    OccurrenceToken queueSuccessorOccurrence{};
    CompletionOwnerRef queueSuccessorOwner{};
    NativeVoiceSide queueSuccessorVoiceStarts;
    EngineServiceArrayView<OccurrenceToken, kMaxKnownScheduleLeaves>
        queueSuccessorLeafOccurrences{};
    std::array<bool, kMaxKnownScheduleLeaves>
        queueSuccessorLeafOccurrencesPrepared{};
    PreparedOccurrenceOwnerContext queueCurrentOccurrenceOwnerContext{};
    PreparedOccurrenceOwnerContext pendingScheduleOccurrenceOwnerContext{};
    EngineServiceArrayView<PreparedOccurrenceOwnerContext, kMaxKnownScheduleLeaves>
        queueCurrentLeafOccurrenceOwnerContexts{};
    PreparedOccurrenceOwnerContext queueSuccessorOccurrenceOwnerContext{};
    EngineServiceArrayView<PreparedOccurrenceOwnerContext, kMaxKnownScheduleLeaves>
        queueSuccessorLeafOccurrenceOwnerContexts{};
    CompositeCompletionOwnerToken queueSuccessorCompositeOwner{};
    PreparedTransactionBatch queueTransactions{};
    PreparedTransactionBatch queueCurrentStartTransactions{};
    std::vector<PreparedDeferredPost> queueCurrentDeferredStarts;
    std::array<PreparedScheduleGroupSlice, 2> queueGroupSlices{};
    std::array<CommittedScheduleGroupSlice, 2> queueCommittedGroupSlices{};
    PreparedQueueConditionalV1 queueConditional{};
    // Same-call native output alias, never reconstructed from a Queue snapshot.
    QueueInstanceTable::OriginalConditionalFutureReservation* initialOriginalConditional = nullptr;
    ConditionalQueueVersionToken initialOriginalConditionalVersion{};
    QueueInstanceToken initialOriginalConditionalQueue{};
    std::uint64_t initialOriginalGroupRoot = 0;

    std::uint64_t initialOriginalGroupAttemptGeneration = 0;
    EnginePlayableServiceToken initialOriginalScratchService{};
    std::uint64_t initialOriginalScratchInvocationGeneration = 0;
    EnginePlayableServiceToken initialOriginalCohortService{};
    std::uint64_t initialOriginalCohortInvocationGeneration = 0;
    bool initialOriginalGroupsDisposed = false;
    ArmGroupToken queueArmGroup{};
    ArmGroupToken queueInitialLaneArmGroup{};
    TransitionInstanceToken queueTransition{};
    EngineServiceArrayView<CommandRecord, kMaxKnownScheduleLeaves>
        queueSourceCommands{};
    EngineServiceArrayView<TimelineArmTable::PreparedCommitInput, kMaxKnownScheduleLeaves>
        queueSourceArmPreparations{};
    const ContainerProgramViewV3* queueProgram = nullptr;
    std::uint32_t queueCurrentLeafOccurrenceCount = 0;
    std::uint32_t queueCompletionMutationCount = 0;
    bool queueCurrentOccurrencePrepared = false;
    bool queueCurrentCompositeOwnerPrepared = false;
    PreparedCompositeOwnerContext queueCurrentCompositeOwnerContext{};
    bool queueCompletionOwnerPinned = false;
    std::uint32_t queueSuccessorVoiceStartCount = 0;
    std::uint32_t queueSuccessorLeafOccurrenceCount = 0;
    std::uint32_t queueSuccessorCompletionMutationCount = 0;
    std::uint32_t queueGroupSliceCount = 0;
    std::uint32_t queueSourceControlArmCount = 0;
    std::uint32_t queueSourceCommandCount = 0;
    bool queueSuccessorOccurrencePrepared = false;
    bool queueSuccessorCompletionOwnerPinned = false;
    bool queueSuccessorCompositeOwnerPrepared = false;
    PreparedCompositeOwnerContext queueSuccessorCompositeOwnerContext{};
    PreparedQueueInstanceOwnerContext queueInstanceOwnerContext{};
    PreparedQueueInstanceOwnerContext queueParentInstanceOwnerContext{};
    bool queueArmGroupPrepared = false;
    bool queueInitialLaneArmGroupPrepared = false;
    bool queueTransitionPrepared = false;
    bool queueHasContinuation = false;
    EffectiveQueueState queueInitialState{};
    EffectiveQueueState queueInitialNextState{};
    bool queueInitialResourcesPrepared = false;
    std::array<PreparedSelectionPlayV1, kSelectionPathNodeCapacity>
        selectionPlays{};
    std::array<PreparedSelectionOwnerContext, kSelectionPathNodeCapacity>
        selectionOwnerContexts{};
    PreparedDecisionOwnerContext queueDecisionOwnerContext{};
    PreparedDecisionOwnerContext queueSuccessorDecisionOwnerContext{};
    PreparedDecisionOwnerContext variableControlDiscreteDecisionOwnerContext{};
    PreparedDecisionOwnerContext variableControlContinuousDecisionOwnerContext{};
    std::vector<PreparedDecisionOwnerContext>& variableControlNestedDecisionOwnerContexts;
    PreparedVariableControlOwnerContext variableControlOwnerContext{};
    std::vector<PreparedVariableControlOwnerContext>& variableControlNestedOwnerContexts;
    PreparedActionResourceOwnerContext actionResourceOwnerContext{};
    std::uint32_t selectionPlayCount = 0;
    NativeVoiceSide voiceStarts;
    bool currentNativeBorrowed = false;
    bool successorNativeBorrowed = false;
    bool queueRolesBorrowed = false;
    QueueCheckpointTable::BackingPreparation queueCheckpointBacking;
    std::uint32_t voiceStartCount = 0;
    std::uint32_t initialCommandBase = 0;
    std::uint32_t initialCommandCount = 0;
    std::uint32_t plannedStepIndex = UINT32_MAX;
    PackPartitionLease packLease{};
    PackPlaybackView packPlaybackView{};
    enum class PackLeaseProvenance : std::uint8_t {
        None,
        ScratchAcquired,
        DeferredRecordBorrowed,
        RowOwned,
    };
    PackLeaseProvenance packLeaseProvenance = PackLeaseProvenance::None;
    PackLeaseProvenance packLeaseOrigin = PackLeaseProvenance::None;
    bool packLeaseOwned = false;
    bool packLeaseBorrowed = false;
    bool variableControl = false;
    bool variableControlTreeTokensAdopted = false;
    // Remains set after a VariableControl play commits so a later sibling
    // failure can still select the VC-specific rollback path.
    bool variableControlCommitted = false;
    bool plainStartCancelled = false;
    bool prepared = false;

    // A deferred Container may select a VC below its authored root. Only
    // actual VC ownership requires the private rollback protocol. An earlier
    // media wait must still be able to release the ordinary attempt.
    void BeginVariableControlOwnership() noexcept {
        variableControl = true;
        auto& owner = storage.deferredContainerOwner;
        if (packLeaseOrigin == PackLeaseProvenance::DeferredRecordBorrowed &&
            owner.attemptGeneration != 0 && owner.attemptGeneration == storage.generation)
            owner.active = true;
    }

    auto VoiceOwnerContextSides() noexcept {
        return std::array{voiceStarts.Owners(), queueSuccessorVoiceStarts.Owners()};
    }

    auto VoiceOwnerContextSides() const noexcept {
        return std::array{voiceStarts.Owners(), queueSuccessorVoiceStarts.Owners()};
    }

    bool VoiceOwnerCommitProofsHeld() const noexcept {
        for (const auto side : VoiceOwnerContextSides()) {
            for (const auto& owner : side) {
                if (owner.armCommitProof.Valid() || owner.ledgerCommitProof.Valid() ||
                    owner.voiceCommitProof.Valid() || owner.HasEffectCommitProofs()) return true;
            }
        }
        return false;
    }

    void ResetVariableControlSelection() noexcept {
        for (std::uint32_t index = 0;
             index < selectionPlayCount && index < selectionPlays.size();
             ++index) {
            selectionPlays[index] = {};
        }
        selectionPlayCount = 0;
    }
};

static_assert(std::is_nothrow_default_constructible_v<EngineActionPlayScratch::QueueScratchArrays>);
static_assert(std::is_trivially_destructible_v<EngineActionPlayScratch::QueueScratchArrays>);
} // namespace harken
