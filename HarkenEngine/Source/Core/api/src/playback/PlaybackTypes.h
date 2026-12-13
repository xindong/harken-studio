#pragma once

#include "../Engine.h"
#include "../HarkenApiInternal.h"
#include "../PlayableRuntime.h"
#include "../playback/ChildHandoff.h"

namespace harken_api {

struct ImmediateActionPlan;

struct QueueFrontierPlan {
    harken::EffectiveQueueState initial{};
    harken::EffectiveQueueState resetInitial{};
    harken::EffectiveQueueState next{};
    const harken::ContainerChildProgramViewV2* selected = nullptr;
    harken::QueueSequenceStepStatus status =
        harken::QueueSequenceStepStatus::Invalid;
};

enum class QueueRootPlanStatus : std::uint8_t {
    Ok,
    Capacity,
    CapabilityUnavailable,
    EmitterRequired,
    RuntimeRecreateRequired,
};

struct ImmediateActionPlan;

struct QueueActionInitialization {
    ImmediateActionPlan* plan = nullptr;
    std::uint32_t executionOrdinal = 0;
    std::uint64_t frame = 0;
};

struct QueueRootPlanRequest {
    std::uint64_t worldGeneration = 0;
    std::uint64_t worldSemanticFingerprint = 0;
    VnObjectId rootStableId{};
    VnEmitterHandle emitter = 0;
    std::uint64_t callerSeed = 0;
    std::uint64_t acceptedPostOrdinal = 0;
    QueueActionInitialization action{};
};

struct QueueRootPlan {
    VnRuntimeFaultCategory failureCategory = VN_RUNTIME_FAULT_INTERNAL_STATE;
    QueueFrontierPlan frontier{};
    harken::QueueCheckpointKey checkpointKey{};
    harken::RandomQueueSeedContext randomSeed{};
    bool randomQueue = false;
    bool checkpointLoaded = false;
};

struct ImmediateActionPlan {
    harken::MonitorRequestContext playbackRequest{};
    harken::MonitorEmitterOrigin emitterOrigin{};
    harken::Engine* engine = nullptr;
    const harken::PackComposition::PublishedView* pinnedPublished = nullptr;
    const harken::PackPartitionLease* postedActionLease = nullptr;
    harken::PackPartitionLease targetPackLease{};
    VnEmitterHandle emitter = 0;
    std::uint64_t callerSeed = 0;
    VnObjectId rootActionStableId{};
    std::uint64_t rootActionProgramSemanticFingerprint = 0;
    harken::LogicCommitSequence materializationSequence = 0;
    std::uint64_t delayOriginFrame = 0;
    std::uint64_t admittedImmediateFrame = 0;
    bool pageWindowAdmitted = false;
    bool multiVariableControlImmediateLane = false;
    bool multiVariableControlPendingSelection = false;
    bool originalPlainSoundRoute = false;
    bool initialSoundSequenceQueueRoute = false;
    std::uint32_t relativeVariableRoots = 0;
    bool relativeSoundTreeBatch = false;
    std::uint32_t firingCount = 0;
    std::uint32_t stepCount = 0;
    std::uint32_t playCount = 0;
    std::uint32_t preparedPlayCount = 0;
    std::uint32_t stopCount = 0;
    std::uint32_t stopCaptureCount = 0;
    std::uint32_t playCommandCount = 0;
    std::uint32_t playFrameCount = 0;
    harken::CommandQueue::BatchReservation playCommands{};
    harken::CommandQueue::PreparedBatchDispositionReceipt playCommandsDisposition;
    bool playCommandsReserved = false;
    bool playCommandsCancelledUnpublished = false;
    bool prepareActivityAfterSources = false;
    std::optional<harken::PreparedBusCommandBatch> busWake;
    std::uint32_t variableWriteCount = 0;
    std::uint32_t deferredCount = 0;
    std::uint32_t deferredPreparedCount = 0;
    std::uint32_t cooldownCount = 0;
    std::uint32_t selectionResetCount = 0;
    bool nativeFixedSelection = false;
    bool nativeMusicSelection = false;
    bool fixedSelectionCommitReady = false;
    bool queueMusicSelectionCohort = false;
    bool nativeMusicResetPlaysFirst = false;
    std::uint32_t queueMusicSelectionCursor = 0;
    std::vector<harken::EnginePendingSelectionBatch*> queueMusicSelectionOwners;
    std::vector<harken::PendingSelectionBatchCommitV1> queueMusicSelectionInputs;
    std::uint32_t queueResetCount = 0;
    std::uint32_t queueReplacementCount = 0;
    harken::QueueInstanceTable::PreparedCatalogResetScope nativeResetScope;
    harken::LogicCommitCoordinator::PreparedIssue originalSingleIssue;
    harken::LogicCommitCoordinator::ConsumedIssue consumedIssue;
    harken::ActionFiringTable::PreparedChildIdentity deferredChildIdentity;
    harken::ActionDeferredRecordTable::ClaimedResetOrder claimedResetOrder;
    bool claimedResetNoOp = false;
    harken::ActionFiringTable::ChildActivationReceipt deferredChildActivation;
    std::uint64_t deferredOwnerCancellationEpoch = 0;
    bool nativeResetBatchPrepared = false;
    bool continuationResetPrepared = false;
    std::uint32_t queueReplacementCommandCount = 0;
    harken::CommandQueue::BatchReservation queueReplacementCommands{};
    bool queueReplacementCommandsReserved = false;
    bool queueProgramCapacityRefused = false;
    VnActionFiringHandle rootHandle = 0;
    bool materializingDeferred = false;
    bool deferredContainerOwnerRequested = false;
    harken::DeferredIntentToken deferredPoolToken{};
    harken::ActionDeferredRecordToken deferredRecordToken{};
    harken::ActionFiringHandle deferredFiring = 0;
    std::uint32_t deferredStepIndex = 0;
    harken::PlayableInstanceHandle deferredStopRoot = 0;
    std::uint64_t deferredStopScheduleEpoch = 0;
    bool deferredStopRootCaptured = false;
    bool playCommitSucceeded = false;
    bool queueReplacementCommitSucceeded = true;
    bool commandHeadCommitSucceeded = false;
    bool privatePageBatchCommitAttempted = false;
    harken::EngineImmediateEntryAttempt* reservedCohortAttempt = nullptr;
    harken::StableStoragePreparation privateLaneEntryBacking;
    harken::ActionFiringHandle deferredParentFiring = 0;
    harken::ActionDeferredRecordToken originalDeferredPostRecord{};
    bool originalActionFiringFactoryCommitted = false;
    bool originalActionFiringCommitSucceeded = true;
    VnResult result = VN_DEVICE_ERROR;
};

enum class ImmediateActionReleaseWait : std::uint8_t {
    None, OriginalQueueSuccessor, OriginalPackStorage, DeferredContainerCleanup
};

struct ContainerPreparationContext;

struct TimelineVoiceInstallResult {
    harken::EngineMonitorSelection monitorSelection{};
    VnResult status = VN_INVALID_ARG;
    VnVoiceHandle renderHandle = 0;
    harken::SourceTerminalToken sourceTerminal{};
    harken::VoiceReleaseObserver releaseObserver{};
    harken::TimelineArmToken armToken{};
    std::uint32_t postSourceTailFrames = 0;
    harken::CompletionPredictability completionPredictability =
        harken::CompletionPredictability::SignalOnly;
    harken::KnownCompletionPredicateV1 completionPredicate{};
    bool emptySource = false;
};

VnResult ValidateTimelineVoiceInstallInputShape(
    const harken::TimelineVoiceInstallInput& input) noexcept;

VnResult ValidateLegacyTimelineVoiceInstallCounts(
    const harken::TimelineVoiceInstallDesc& source) noexcept;

template<class Destination, class Source>
Destination CopyTimelineVoiceInstallFacts(const Source& source) noexcept {
    Destination facts{};
    facts.monitorContent = source.monitorContent;
    facts.monitorOccurrence = source.monitorOccurrence;
    facts.capturedMedia = source.capturedMedia;
    facts.streamed = source.streamed;
    facts.streamFileIndex = source.streamFileIndex;
    facts.streamSampleRate = source.streamSampleRate;
    facts.streamChannelCount = source.streamChannelCount;
    facts.streamFlags = source.streamFlags;
    facts.streamFrameCount = source.streamFrameCount;
    facts.streamContentRevision = source.streamContentRevision;
    facts.streamSourceGeneration = source.streamSourceGeneration;
    facts.streamPreparation = source.streamPreparation;
    facts.streamLoopStartFrame = source.streamLoopStartFrame;
    facts.streamLoopEndFrame = source.streamLoopEndFrame;
    facts.timelineResync = source.timelineResync;
    facts.soundId = source.soundId;
    facts.outputBusId = source.outputBusId;
    facts.sourceStartFrame = source.sourceStartFrame;
    facts.sourcePhase = source.sourcePhase;
    facts.sourceOutputOffsetFrames = source.sourceOutputOffsetFrames;
    facts.authoredDurationFrames = source.authoredDurationFrames;
    facts.volumeDb = source.volumeDb;
    facts.outputBusVolumeDb = source.outputBusVolumeDb;
    facts.pitchRatio = source.pitchRatio;
    facts.pan = source.pan;
    facts.spread = source.spread;
    facts.spatializationMix = source.spatializationMix;
    facts.attenuationDistanceScaling = source.attenuationDistanceScaling;
    facts.attenuationId = source.attenuationId;
    facts.loopCount = source.loopCount;
    facts.spatialized = source.spatialized;
    facts.attenuationResolved = source.attenuationResolved;
    facts.target = source.target;
    return facts;
}

class LegacyTimelineVoiceInstallProjection final {
public:
    explicit LegacyTimelineVoiceInstallProjection(
        const harken::TimelineVoiceInstallDesc& source) noexcept {
        status_ = ValidateLegacyTimelineVoiceInstallCounts(source);
        if (status_ != VN_OK) return;
        facts_ = CopyTimelineVoiceInstallFacts<harken::TimelineVoiceInstallFacts>(source);
        input_ = {&facts_, source.bindings.first(source.bindingCount),
            {source.playbackPath.rows, source.playbackPath.rowCount},
            source.sends.first(source.sendCount), {source.effects, source.effectCount}};
    }

    LegacyTimelineVoiceInstallProjection(const LegacyTimelineVoiceInstallProjection&) = delete;
    LegacyTimelineVoiceInstallProjection& operator=(const LegacyTimelineVoiceInstallProjection&) = delete;
    LegacyTimelineVoiceInstallProjection(LegacyTimelineVoiceInstallProjection&&) = delete;
    LegacyTimelineVoiceInstallProjection& operator=(LegacyTimelineVoiceInstallProjection&&) = delete;

    VnResult Status() const noexcept { return status_; }
    const harken::TimelineVoiceInstallInput& Input() const & noexcept {
        assert(status_ == VN_OK);
        return input_;
    }
    const harken::TimelineVoiceInstallInput& Input() const && = delete;

private:
    harken::TimelineVoiceInstallFacts facts_{};
    harken::TimelineVoiceInstallInput input_{};
    VnResult status_ = VN_INVALID_CONFIG;
};

// A call-scoped legacy projection keeps its facts alive for every borrowed input.
class RetainedTimelineVoiceInstallBorrow final {
public:
    RetainedTimelineVoiceInstallBorrow(
        const harken::CapturedTimelineVoiceInstall* captured,
        const harken::TimelineVoiceInstallDesc* legacy) noexcept {
        if (captured != nullptr) {
            if (!captured->Valid()) return;
            input_ = captured->Input();
            status_ = ValidateTimelineVoiceInstallInputShape(input_);
        } else if (legacy != nullptr) {
            legacy_.emplace(*legacy);
            status_ = legacy_->Status();
            if (status_ == VN_OK) input_ = legacy_->Input();
        }
    }

    explicit RetainedTimelineVoiceInstallBorrow(
        const harken::Engine& engine,
        const harken::EnginePlayableServiceRow& row,
        const harken::CapturedTimelineVoiceInstall* member = nullptr,
        std::uint32_t scheduleIndex = 0) noexcept
        : RetainedTimelineVoiceInstallBorrow(
              row.usesCapturedScheduleVoices && member != nullptr ? nullptr
                  : member != nullptr ? member : engine.ResolvePlayableServiceVoice(row, scheduleIndex),
              nullptr) {}

    RetainedTimelineVoiceInstallBorrow(const RetainedTimelineVoiceInstallBorrow&) = delete;
    RetainedTimelineVoiceInstallBorrow& operator=(const RetainedTimelineVoiceInstallBorrow&) = delete;
    RetainedTimelineVoiceInstallBorrow(RetainedTimelineVoiceInstallBorrow&&) = delete;
    RetainedTimelineVoiceInstallBorrow& operator=(RetainedTimelineVoiceInstallBorrow&&) = delete;

    VnResult Status() const noexcept { return status_; }
    const harken::TimelineVoiceInstallInput& Input() const & noexcept {
        assert(status_ == VN_OK);
        return input_;
    }
    const harken::TimelineVoiceInstallInput& Input() const && = delete;

private:
    std::optional<LegacyTimelineVoiceInstallProjection> legacy_;
    harken::TimelineVoiceInstallInput input_{};
    VnResult status_ = VN_DEVICE_ERROR;
};

enum class TimelineVoiceInstallPublication : std::uint8_t {
    Default,
    OnInstallation
};

struct PlayableStorageBases {
    std::size_t member = 0;
    std::size_t paired = 0;
    std::size_t currentEvent = 0;
    std::size_t initialProgram = 0;
    std::size_t endpoint = 0;
    std::size_t continuous = 0;
};

PlayableStorageBases StorageBasesForRow(
    const harken::Engine& engine,
    const harken::EnginePlayableServiceRow& row) noexcept;

enum class PlayableStartResetResult : std::uint8_t {
    Released,
    Deferred,
    Fault,
};

void ReleaseOrdinaryTicketStorage(harken::Engine& engine,
                                  std::uint32_t slot) noexcept;

struct OrdinaryRetirementReservation {
    harken::Engine& engine;
    std::uint32_t slot = UINT32_MAX;
    bool transfersCurrent = true;

    ~OrdinaryRetirementReservation() {
        if (slot != UINT32_MAX) ReleaseOrdinaryTicketStorage(engine, slot);
    }

    bool Prepare(const harken::EnginePlayableServiceRow& row,
                 harken::PlayableInstanceHandle subtree,
                 harken::PlayableTerminalKind terminalKind =
                     harken::PlayableTerminalKind::NaturalCompletion,
                 const harken::EnginePlayableMemberRecord* preparedSound = nullptr) noexcept {
        transfersCurrent = preparedSound == nullptr;
        if (subtree == 0) return false;
        for (std::uint32_t index = 0;
             index < engine.ordinaryRetiringSources.size(); ++index) {
            if (engine.ordinaryRetiringSources[index].root == 0) {
                slot = index;
                break;
            }
        }
        if (slot == UINT32_MAX) {
            const auto next = engine.ordinaryRetiringSources.size();
            if (next == UINT32_MAX || !engine.ordinaryRetiringSources.ConstructThrough(next + 1u)) return false;
            slot = next;
        }
        auto& source = engine.ordinaryRetiringSources[slot];
        source.root = row.rootInstance;
        source.subtree = subtree;
        source.terminalKind = terminalKind;
        if (transfersCurrent) {
            source.parentOccurrence = row.containerLoopOccurrence;
            source.compositeOwner = row.containerLoopCompositeOwner;
            source.ownsScheduleResources = row.containerLoopOwnsScheduleResources;
        }
        const bool logicalOnly = row.scheduleLeafCount == 0 &&
            row.renderHandle == 0 && !row.arm.Valid() &&
            !row.releaseObserver.Valid();
        if (transfersCurrent && logicalOnly) return true;
        const auto bases = StorageBasesForRow(engine, row);
        const auto count = transfersCurrent ? std::max(1u, row.scheduleLeafCount) : 1u;
        const bool members = transfersCurrent && row.scheduleLeafCount != 0;
        if (members &&
            (row.scheduleStorageBase + count >
                 engine.PlayableMemberCount() ||
             bases.endpoint + count > engine.PlayableEndpointCount() ||
             bases.paired + count > engine.PlayablePairedCount())) {
            return false;
        }
        std::uint32_t previous = UINT32_MAX;
        for (std::uint32_t index = 0; index < count; ++index) {
            std::uint32_t resource = 0;
            for (; resource < engine.ordinaryRetiringLeaves.size(); ++resource) {
                if (!engine.ordinaryRetiringLeaves[resource].occupied) break;
            }
            if (resource == UINT32_MAX || !engine.ordinaryRetiringLeaves.ConstructThrough(resource + 1u)) return false;
            auto& leaf = engine.ordinaryRetiringLeaves[resource];
            leaf.occupied = true;
            if (previous == UINT32_MAX) source.firstLeafResource = resource;
            else engine.ordinaryRetiringLeaves[previous].nextResource = resource;
            previous = resource;
            ++source.leafCount;
            const auto member = row.scheduleStorageBase + index;
            const auto* record = members ? &engine.ReadPlayableMember(member) : preparedSound;
            leaf.arm = record != nullptr ? record->arm : row.arm;
            leaf.render = record != nullptr ? record->render : row.renderHandle;
            leaf.releaseObserver = record != nullptr ? record->release : row.releaseObserver;
            if (!leaf.releaseObserver.Valid()) return false;
            if (source.ownsScheduleResources) {
                leaf.occurrence = engine.ReadLogicalPlayableMember(member).occurrence;
                leaf.completion = engine.ReadLogicalPlayableMember(member).nativeCompletion;
            }
        }
        return true;
    }

    void Commit(harken::EnginePlayableServiceRow& row) noexcept {
        auto& source = engine.ordinaryRetiringSources[slot];
        source.committed = true;
        ++engine.ordinaryRetiringSourceCount;
        // The actual tree retains every old tail, including earlier tickets
        // beneath an exhausted inner Container. No second tree is introduced.
        auto node = source.subtree;
        for (std::uint32_t step = 0;
             node != 0 && step < engine.playableInstances.Capacity(); ++step) {
            (void)engine.playableInstances.SetTerminalOutcome(
                node, {source.terminalKind, VN_OK, 0});
            (void)engine.playableInstances.AdvanceLifecycle(
                node, harken::PlayableLifecycle::LogicalComplete);
            (void)engine.playableInstances.AdvanceLifecycle(
                node, harken::PlayableLifecycle::AudibleRetiring);
            const auto child = engine.playableInstances.FirstChild(node);
            if (child != 0) { node = child; continue; }
            while (node != source.subtree &&
                   engine.playableInstances.NextSibling(node) == 0) {
                node = engine.playableInstances.Classify(node).parent;
            }
            if (node == source.subtree) break;
            node = engine.playableInstances.NextSibling(node);
        }
        if (transfersCurrent) {
            row.containerLoopOwnsScheduleResources = false;
            row.containerLoopOccurrence = {};
            row.containerLoopCompositeOwner = {};
        }
        slot = UINT32_MAX;
    }
};

struct OrdinarySuccessorPath {
    harken::PlayableRefV1 root{};
    std::array<std::uint32_t, harken::kSelectionPathNodeCapacity> ordinals{};
    std::array<VnObjectId, harken::kSelectionPathNodeCapacity> tracks{};
    std::array<harken::SelectionPathNodeV1, harken::kSelectionPathNodeCapacity> nodes{};
    std::uint32_t count = 0;
    const harken::SelectionSeedProbeCopyV1* seed = nullptr;
};

enum class ScheduleMaterializeStatus : std::uint8_t {
    Ok = 0,
    ZeroWork = 1,
    Capacity = 2,
    Invalid = 3,
    Dynamic = 4,
};

struct MaterializedScheduleLeaf {
    harken::PlayableRefV1 leaf{};
    std::uint64_t sourceOutputOffsetFrames = 0;
    std::uint64_t startOffsetFrames = 0;
    std::uint64_t endOffsetFrames = UINT64_MAX;
    std::array<std::uint32_t, harken::kSelectionPathNodeCapacity>
        selectedOrdinals{};
    std::array<VnObjectId, harken::kSelectionPathNodeCapacity>
        pathTrackIds{};
    std::uint32_t selectionCount = 0;
    std::uint32_t stableLeafOrdinal = 0;
    std::uint32_t frontierPolicyIndex = UINT32_MAX;
};

struct MaterializedScheduleCompletion {
    std::uint64_t zeroWorkCompletionOffsetFrames = 0;
    bool hasZeroWorkCompletion = false;
};

struct MaterializedScheduleSet : MaterializedScheduleCompletion {
    std::array<MaterializedScheduleLeaf, 64> leaves{};
    std::uint32_t leafCount = 0;
};

struct SharedVariableControlDecisionPlan {
    std::array<VnVariableId, 64> variableIds{};
    std::array<VnVariableId, 64> uniqueVariableIds{};
    std::array<harken::ContinuousGridWeight, 64> weights{};
    harken::DiscreteGridSelection discrete{};
    std::uint32_t variableCount = 0;
    std::uint32_t uniqueVariableCount = 0;
    std::uint32_t weightCount = 0;
    bool discreteMatched = false;
};

enum class SharedInitialFrontierStatus : std::uint8_t {
    Ok,
    ZeroWork,
    Capacity,
    Invalid,
    CapabilityUnavailable,
    EmitterRequired,
    RuntimeRecreateRequired,
};

struct SharedInitialFrontierRequest {
    QueueRootPlanRequest queue{};
    const std::uint32_t* selectionPrefix = nullptr;
    std::uint32_t selectionPrefixCount = 0;
    std::uint64_t sampleRate = 0;
    std::uint32_t maxKnownScheduleLeaves = 0;
    std::uint32_t maxTrackSegmentScheduleDepth = 0;
    std::uint64_t scheduleEndOffsetFrames = UINT64_MAX;
    ContainerPreparationContext* musicContext = nullptr;
    harken::EngineActionPlayScratch* musicScratch = nullptr;
};

struct SharedInitialFrontier {
    SharedInitialFrontierStatus status =
        SharedInitialFrontierStatus::CapabilityUnavailable;
    QueueRootPlan queue{};
    const harken::ContainerChildProgramViewV2* authoredChild = nullptr;
    harken::PlayableRefV1 current{};
    MaterializedScheduleSet schedule{};
    std::array<std::uint32_t, harken::kSelectionPathNodeCapacity>
        selectedOrdinals{};
    std::uint32_t selectionCount = 0;
    bool queueSelected = false;
    bool hasSchedule = false;
    bool dynamicSchedule = false;
    bool signalOnlyNoOverlap = false;
};

using PreparedScheduleLeafStart = harken::EnginePreparedScheduleLeafStart;

using PreparedScheduleLeaves =
    std::array<PreparedScheduleLeafStart, harken::kMaxKnownScheduleLeaves>;

struct PreparedVariableControlLeafBinding {
    struct Member {
        harken::EnginePlayableServiceRow* owner = nullptr;
        std::uint32_t ordinal = 0;
        bool discrete = false;
    };
    std::array<Member, harken::kSelectionPathNodeCapacity> members{};
    std::uint32_t memberCount = 0;
    std::array<harken::VariableWeightControlBinding, harken::kSelectionPathNodeCapacity> weights{};
    std::uint32_t weightCount = 0;
};

struct ScheduleLeafStartBorrow {
    explicit ScheduleLeafStartBorrow(const PreparedScheduleLeafStart& leaf) noexcept
        : startOffsetFrames(leaf.startOffsetFrames), endOffsetFrames(leaf.endOffsetFrames),
          hasVariableWeight(leaf.hasVariableWeight), voice(nullptr, &leaf.voice) {}

    ScheduleLeafStartBorrow(const MaterializedScheduleLeaf& leaf,
        const harken::CapturedTimelineVoiceInstall& captured) noexcept
        : ScheduleLeafStartBorrow(leaf.startOffsetFrames, leaf.endOffsetFrames, false, captured) {}

    ScheduleLeafStartBorrow(std::uint64_t startOffset, std::uint64_t endOffset,
        bool variableWeight, const harken::CapturedTimelineVoiceInstall& captured) noexcept
        : startOffsetFrames(startOffset), endOffsetFrames(endOffset),
          hasVariableWeight(variableWeight), voice(&captured, nullptr) {}

    std::uint64_t startOffsetFrames = 0;
    std::uint64_t endOffsetFrames = UINT64_MAX;
    bool hasVariableWeight = false;
    RetainedTimelineVoiceInstallBorrow voice;
};

bool CancelDirectFrontierAttempt(harken::Engine& engine,
    harken::EngineActionPlayScratch& scratch) noexcept;

bool CancelPreparedVariableControlInitial(harken::Engine& engine,
    harken::EngineActionPlayScratch* scratch, const ImmediateActionPlan* plan = nullptr,
    ImmediateActionReleaseWait* wait = nullptr) noexcept;

struct UnpublishedFrontierAttemptScope {
    harken::Engine& engine;
    harken::EngineActionPlayScratch& scratch;
    ~UnpublishedFrontierAttemptScope() {
        if (scratch.storage.phase != harken::EngineFrontierAttemptPhase::Free &&
            scratch.storage.phase != harken::EngineFrontierAttemptPhase::Published &&
            scratch.storage.phase != harken::EngineFrontierAttemptPhase::PublishedGroupReclaim &&
            scratch.storage.phase != harken::EngineFrontierAttemptPhase::CancelPending)
            (void)(scratch.variableControl
                ? CancelPreparedVariableControlInitial(engine, &scratch, nullptr)
                : CancelDirectFrontierAttempt(engine, scratch));
    }
};

bool CancelPreparedVariableControlInitial(
    harken::Engine& engine,
    harken::EngineActionPlayScratch* scratch,
    const ImmediateActionPlan* plan,
    ImmediateActionReleaseWait* wait) noexcept;

struct ScheduleContainerInitialContext {
    harken::EnginePlayableServiceRow* parent = nullptr;
    harken::PlayableRefV1 propertyRoot{};
    std::span<const std::uint32_t> ordinals{};
    std::span<const VnObjectId> trackIds{};
    std::uint64_t startFrame = 0;
    std::uint64_t endFrame = UINT64_MAX;
    harken::EngineScheduleAggregateChild* child = nullptr;
    std::uint32_t parentChildOrdinal = 0;
    std::uint64_t sourceOffsetFrames = 0;
    harken::PreparedPlayableInstance* preparedRoot = nullptr;
    std::uint8_t* preparedRootOwnedFlag = nullptr;
};

struct PreparedFrontierPath {
    std::array<harken::SelectionPathNodeV1, harken::kSelectionPathNodeCapacity> path{};
    std::array<std::uint32_t, harken::kSelectionPathNodeCapacity> ordinals{};
    std::array<harken::PlayableInstanceHandle, harken::kSelectionPathNodeCapacity> containers{};
    std::uint32_t selectionCount = 0;
    std::uint32_t firstNewDepth = 0;
    harken::PlayableInstanceHandle terminalParent = 0;
    std::uint64_t terminalParentEpoch = 0;
    harken::PlayableRefV1 terminal{};
    const harken::ContainerChildProgramViewV2* terminalChild = nullptr;
    harken::EnginePlayableServiceReference rootService{};
    harken::EnginePlayableServiceReference resourceService{};
    std::uint32_t adoptedSelectionCount = 0;
};

// Runtime inputs for one initial Container subtree. Action indexing and result
// publication belong to the adapter. Issue references are real native proofs.
struct ContainerPreparationEntry {
    std::array<float, 64> initialVcSelectionValues{};
    harken::BankVersionToken initialVcSelectionBank{};
    std::uint64_t initialVcSelectionWorldGeneration = 0;
    std::uint64_t initialVcSelectionFingerprint = 0;
    harken::LogicCommitSequence initialVcSelectionSequence = 0;
    std::uint32_t initialVcSelectionExecutionOrdinal = 0;
    std::uint32_t initialVcSelectionValueCount = 0;
    bool initialVcSelectionCached = false;
    bool initialVcSelectionPackAuthority = false;
    std::uint64_t deferredFrame = 0;
    std::uint32_t executionOrdinal = 0;
    bool deferred = false;
};

struct ContainerPreparationContext;

enum class ContainerMixedTerminalResult : std::uint8_t { NotHandled, Prepared, Failed };

struct ContainerMixedTerminalRequest {
    harken::PlayableRefV1 outerRoot{};
    harken::PlayableRefV1 terminal{};
    std::array<std::uint32_t, harken::kSelectionPathNodeCapacity> ordinals{};
    std::array<harken::SelectionPathNodeV1, harken::kSelectionPathNodeCapacity> path{};
    std::uint32_t count = 0;
    const harken::ContainerProgramViewV3* parentProgram = nullptr;
    const harken::ContainerChildProgramViewV2* authoredChild = nullptr;
    QueueRootPlan queue{};
    bool queueSelected = false;
    bool pendingNativeEntry = false;
    bool sharedSelectedTerminal = false;
};

using ContainerMixedTerminalPrepare = ContainerMixedTerminalResult (*)(
    ContainerPreparationContext&, harken::EngineActionPlayScratch&,
    const ContainerMixedTerminalRequest&) noexcept;

struct ContainerPreparationContext {
    const harken::LogicCommitCoordinator::PreparedIssue& originalSingleIssue;
    const harken::ActionFiringTable::PreparedChildIdentity& deferredChildIdentity;
    VnResult& result;
    bool& queueProgramCapacityRefused;
    harken::Engine* engine = nullptr;
    QueueActionInitialization actionQueueInitialization{};
    harken::PlayableWorldViewV1 world{};
    harken::PlayableExecutionAuthorityKind worldAuthority =
        harken::PlayableExecutionAuthorityKind::CurrentWorld;
    harken::PlayableStartStatus* directFailure = nullptr;
    harken::PlayableRefV1 root{};
    ContainerPreparationEntry entry{};
    harken::PlayableInstanceHandle parentInstance = 0;
    std::uint64_t parentEpoch = 0;
    harken::EnginePlayableServiceReference parentService{};
    std::uint32_t parentChildOrdinal = 0;
    harken::PreparedPlayableInstance* preparedScheduleRoot = nullptr;
    std::uint8_t* preparedScheduleRootOwnedFlag = nullptr;
    harken::PlayableRefV1 propertyRoot{};
    std::span<const harken::SelectionPathNodeV1> typedPrefix{};
    std::uint64_t ordinaryAcceptedPost = 0;
    bool projectOrdinarySelection = false;
    std::span<const std::uint32_t> prefixOrdinals{};
    std::span<const VnObjectId> prefixTrackIds{};
    const harken::TimelineEventPayload* scheduleTargetFade = nullptr;
    std::shared_ptr<harken::EngineScheduleTargetFade> musicQueueIncomingFade;
    std::uint64_t startFrame = 0;
    std::uint64_t endFrame = UINT64_MAX;
    std::uint64_t sourceOffsetFrames = 0;
    bool musicQueueExhausted = false;
    bool musicFromEntry = false;
    std::optional<std::uint64_t> originalReadFrame{};
    std::uint32_t selectionEventBegin = UINT32_MAX;
    std::uint32_t* initialSelectionEventCursor = nullptr;
    harken::EngineScheduleAggregateChild* scheduleChild = nullptr;
    harken::EngineActionPlayStorage* initialForestReadCutOwner = nullptr;
    harken::EngineFrontierAttemptToken queueSignalEntryOwner{};
    harken::EngineFrontierAttemptToken initialNativeForestOwner{};
    harken::EngineFrontierAttemptToken selectionProducer{};
    const harken::EngineActionPlayScratch* privateScheduleOwner = nullptr;
    ContainerMixedTerminalPrepare prepareMixedTerminal = nullptr;
    harken::ParentAudioGroupRef initialAdmissionGroup{};
    std::uint32_t* initialAdmissionMemberCursor = nullptr;
    bool directRoot = false;
    harken::EngineScheduleSourceCohort* scheduleSourceCohort = nullptr;
    harken::EngineScheduleCohortSource* fixedGroupSource = nullptr;
    bool initialMediaWaitAllowed = false;
    bool directQueueSignalOnlyNoOverlap = false;
    bool allowImmediateLane = true;
    harken::PlayableExecutionAuthority WorldAuthority() const noexcept {
        return worldAuthority == harken::PlayableExecutionAuthorityKind::FrozenWorld
            ? harken::PlayableExecutionAuthority::Frozen(world)
            : harken::PlayableExecutionAuthority::Current(world);
    }
    std::uint64_t ReadFrame(std::uint64_t originalFallback) const noexcept {
        // Action roots choose their existing immediate or fixed read frame.
        // Only native descendants and direct schedule roots inherit a cut.
        if (!directRoot && !parentService.Valid()) return originalFallback;
        return originalReadFrame.value_or(originalFallback);
    }
    std::uint64_t AuthoredOffset(std::uint64_t onset, std::uint64_t fallback) const noexcept {
        return originalReadFrame.has_value() && onset >= *originalReadFrame
            ? onset - *originalReadFrame : fallback;
    }
    harken::MonitorRequestContext playbackRequest{};
    harken::MonitorEmitterOrigin emitterOrigin{};
    harken::PackPartitionLease targetPackLease{};
    VnEmitterHandle emitter = 0;
    std::uint64_t callerSeed = 0;
    std::uint64_t admittedImmediateFrame = 0;
    harken::LogicCommitSequence materializationSequence = 0;
    harken::ActionDeferredRecordTable::ClaimedResetOrder claimedResetOrder;
    harken::LogicCommitSequence preparedDeferredSequence = 0;
    VnObjectId preparedDeferredRoot{};
    VnActionFiringHandle actionFiring = 0;
    VnActionFiringHandle rootHandle = 0;
    VnActionFiringHandle deferredParentFiring = 0;
    std::uint32_t playCount = 0, stopCount = 0, variableWriteCount = 0;
    std::uint32_t deferredCount = 0, selectionResetCount = 0;
    std::uint32_t queueResetCount = 0, queueReplacementCount = 0;
    bool materializingDeferred = false, nativeFixedSelection = false;
    bool multiVariableControlImmediateLane = false;
    bool multiVariableControlPendingSelection = false;
    bool initialSoundSequenceQueueRoute = false;
    bool mixedBlendStarts = false;
    bool relativeSoundTreeBatch = false, originalPlainSoundRoute = false;
    bool initialVcUsesImmediateLane = false;
    bool hasRelativeSoundMember = false;
    bool containerBatchCompatible = true, soundBatchCompatible = true;
    bool mixedSoundBatchCompatible = true;
};

} // namespace harken_api

namespace harken {
TimelineArmOperationDisposition WithdrawOrdinarySelection(Engine& engine,
    const EngineOrdinaryChildHandoff& handoff, std::size_t first) noexcept;
} // namespace harken
