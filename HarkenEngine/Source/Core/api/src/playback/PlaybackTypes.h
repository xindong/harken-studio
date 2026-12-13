#pragma once

#include "../Engine.h"
#include "../HarkenApiInternal.h"
#include "../PlayableRuntime.h"
#include "../playback/ChildHandoff.h"

namespace harken_api {

VnRuntimeFaultCategory RuntimeFaultForReserveRefusal(harken::ReserveRefusal refusal) noexcept;

struct ImmediateActionPlan;

template <typename AuthorityView>
bool ResolveSharedContainerProgram(
    const harken::PlayableExecutionAuthority& authority,
    const AuthorityView& view, const harken::PlayableRefV1& parent,
    const harken::ContainerProgramViewV3** programOut,
    harken::PlayableRefV1* canonicalParent = nullptr) noexcept;

template <typename AuthorityView>
bool ResolveSharedContainerChild(
    const harken::PlayableExecutionAuthority& authority,
    const AuthorityView& view, const harken::PlayableRefV1& parent,
    std::uint32_t childOrdinal,
    const harken::ContainerProgramViewV3** programOut,
    const harken::ContainerChildProgramViewV2** childOut,
    harken::PlayableRefV1* canonicalParent = nullptr,
    harken::PlayableRefV1* canonicalChild = nullptr) noexcept;

const harken::ContainerChildProgramViewV2* FindQueueChild(
    const harken::ContainerProgramViewV3& program,
    std::uint32_t stableChildOrdinal) noexcept;

bool AbortTimelineArm(harken::Engine& engine, harken::TimelineArmToken token,
    const harken::MonitorControlCause* cause = nullptr);

bool CancelPreparedTimelineVoiceStart(
    harken::Engine& engine,
    harken::EnginePreparedTimelineVoiceStart* prepared,
    const harken::UnpublishedGroupArmCancellationProof* jointCancellation = nullptr) noexcept;

bool CommitPreparedTimelineVoiceStart(
    harken::Engine& engine,
    harken::EnginePreparedTimelineVoiceStart* prepared,
    harken::LogicCommitSequence sequence,
    harken::TimelineArmTable::PreparedCommitProof* armProof = nullptr,
    bool ownerCancelsOnFailure = false,
    harken::VoiceLedger::PreparedCommitProof* ledgerProof = nullptr,
    harken::VoicePool::PreparedCommitProof* voiceProof = nullptr,
    std::array<harken::EffectPoolBank::PreparedCommitProof, harken::kTimelineMaxVoiceEffects>* effectProofs = nullptr) noexcept;

bool CancelPreparedAuthoredStop(
    harken::Engine& engine, harken::EnginePreparedAuthoredStop& prepared) noexcept;

bool CommitPreparedAuthoredStop(
    harken::Engine& engine, harken::EnginePreparedAuthoredStop& prepared,
    harken::LogicCommitSequence sequence) noexcept;

bool RollbackCommittedTimelineVoiceStart(
    harken::Engine& engine,
    harken::EnginePreparedTimelineVoiceStart* prepared,
    const harken::UnpublishedGroupArmCancellationProof* jointCancellation = nullptr) noexcept;

bool ResolveSharedQueueFrontier(
    harken::Engine& engine, const harken::ContainerProgramViewV3& program,
    const harken::RandomQueueSeedContext& seed, bool randomQueue,
    harken::EffectiveQueueState* initial,
    harken::EffectiveQueueState* resetInitial,
    harken::EffectiveQueueState* next,
    const harken::ContainerChildProgramViewV2** selected,
    harken::QueueSequenceStepStatus* step, bool initializeSequenceChild = false) noexcept;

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

struct QueueEmitterIdentity {
    std::uint32_t slot = UINT32_MAX;
    std::uint32_t generation = 0;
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

template <typename AuthorityView>
bool ResolveSharedContainerProgram(
    const harken::PlayableExecutionAuthority& authority,
    const AuthorityView& view, const harken::PlayableRefV1& parent,
    const harken::ContainerProgramViewV3** programOut,
    harken::PlayableRefV1* canonicalParent) noexcept {
    if (programOut == nullptr || parent.kind !=
        harken::PlayableKindV1::Container) {
        return false;
    }
    *programOut = nullptr;
    const auto resolvedParent =
        harken::ResolvePlayableExecutionEntry(authority, {parent});
    if (resolvedParent.status !=
            harken::PlayableExecutionResolveStatus::Ok ||
        resolvedParent.root.kind != harken::PlayableKindV1::Container) {
        return false;
    }
    const auto* program = [&]() noexcept
        -> const harken::ContainerProgramViewV3* {
        if constexpr (std::is_same_v<AuthorityView,
                                     harken::PackPlaybackView>) {
            return view.ResolveContainer(
                resolvedParent.root.stableId,
                resolvedParent.root.expectedProgramSemanticFingerprint).programView;
        } else {
            for (std::uint32_t index = 0; index < view.containerCount;
                 ++index) {
                const auto& candidate = view.containers[index];
                if (candidate.containerStableId ==
                        resolvedParent.root.stableId &&
                    candidate.programSemanticFingerprint ==
                        resolvedParent.root.expectedProgramSemanticFingerprint) {
                    return &candidate;
                }
            }
            return nullptr;
        }
    }();
    if (program == nullptr) return false;
    if (canonicalParent != nullptr) *canonicalParent = resolvedParent.root;
    *programOut = program;
    return true;
}

template <typename AuthorityView>
bool ResolveSharedContainerChild(
    const harken::PlayableExecutionAuthority& authority,
    const AuthorityView& view, const harken::PlayableRefV1& parent,
    std::uint32_t childOrdinal,
    const harken::ContainerProgramViewV3** programOut,
    const harken::ContainerChildProgramViewV2** childOut,
    harken::PlayableRefV1* canonicalParent,
    harken::PlayableRefV1* canonicalChild) noexcept {
    if (programOut == nullptr || childOut == nullptr) return false;
    if (!ResolveSharedContainerProgram(
            authority, view, parent, programOut, canonicalParent)) {
        return false;
    }
    const auto* program = *programOut;
    const auto* child = FindQueueChild(*program, childOrdinal);
    if (child == nullptr) return false;
    const auto resolvedChild =
        harken::ResolvePlayableExecutionEntry(authority,
                                              {child->playable});
    if (resolvedChild.status != harken::PlayableExecutionResolveStatus::Ok) {
        return false;
    }
    if (canonicalChild != nullptr) *canonicalChild = resolvedChild.root;
    *childOut = child;
    return true;
}

bool ResolveSharedContainerChild(
    const harken::PlayableExecutionAuthority& authority,
    const harken::ContainerProgramViewV3& program, std::uint32_t childOrdinal,
    const harken::ContainerChildProgramViewV2** childOut,
    harken::PlayableRefV1* canonicalChild = nullptr) noexcept;

harken::EngineActionPlayScratch* FindFrontierAttempt(harken::Engine& engine,
    harken::EngineFrontierAttemptToken token) noexcept;

bool SameCanonicalQueueState(const harken::EffectiveQueueState& a,
    const harken::EffectiveQueueState& b) noexcept;

harken::EngineActionPlayScratch* FindFrontierAttempt(harken::Engine& engine,
    harken::EngineFrontierAttemptToken token) noexcept;

using InitialSourceAdmission = harken::EngineActionPlayScratch::InitialSourceAdmission;

harken::EnginePlayableServiceReference PlayableServiceReference(
    const harken::EnginePlayableServiceRow&) noexcept;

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

bool ReleaseImmediateActionPlay(
    harken::Engine& engine, harken::EngineActionPlayScratch* scratch,
    const ImmediateActionPlan* plan,
    ImmediateActionReleaseWait* wait = nullptr) noexcept;

struct ContainerPreparationContext;

bool AdmitCommandBatch(const harken::Engine& engine, std::uint32_t count);

bool PrepareVoiceCommandBatch(harken::Engine& engine,
    harken::CommandQueue::BatchReservation* reservation,
    std::span<const harken::CommandRecord> commands,
    harken::CommandQueue::PreparedBatchDispositionReceipt* disposition = nullptr,
    bool prepareActivity = true) noexcept;

void PublishVoiceCommandBatch(harken::Engine& engine,
    harken::CommandQueue::BatchReservation* reservation,
    std::span<const harken::CommandRecord> commands) noexcept;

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

harken::PlayableStartStatus CaptureTimelineVoiceInstall(
    const harken::TimelineVoiceInstallInput& input,
    harken::CapturedTimelineVoiceInstall* out, bool preparedBacking = false) noexcept;

harken::PlayableStartStatus CaptureTimelineVoiceInstall(
    const harken::TimelineVoiceInstallDesc& source,
    harken::CapturedTimelineVoiceInstall* out, bool preparedBacking = false) noexcept;

harken::PlayableStartStatus CaptureTimelineVoiceInstall(
    const harken::CapturedTimelineVoiceInstall& source,
    harken::CapturedTimelineVoiceInstall* out, bool preparedBacking = false) noexcept;

template<class Source>
harken::PlayableStartStatus PrepareNativeVoiceCapture(
    harken::Engine& engine, harken::EngineActionPlayScratch& scratch, bool successor,
    std::uint32_t index, const Source& source,
    harken::EngineActionPlayScratch::NativeVoiceSide::CapturedInput** out) noexcept {
    if (out == nullptr) return harken::PlayableStartStatus::InvalidInput;
    *out = nullptr;
    auto& side = successor ? scratch.queueSuccessorVoiceStarts : scratch.voiceStarts;
    if (index >= side.size()) return harken::PlayableStartStatus::Capacity;
    const bool borrowed = successor ? scratch.successorNativeBorrowed : scratch.currentNativeBorrowed;
    if (!side.ConstructCaptures([&]() noexcept {
            return !borrowed && engine.AllowNativeBackingAllocation();
        })) return harken::PlayableStartStatus::Backpressure;
    auto captures = side.Captures();
    const auto status = CaptureTimelineVoiceInstall(source, &captures[index].voice, borrowed);
    if (status == harken::PlayableStartStatus::Accepted) *out = &captures[index];
    return status;
}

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

bool CancelPreparedTimelineVoiceStart(
    harken::Engine& engine,
    harken::EnginePreparedTimelineVoiceStart* prepared,
    const harken::UnpublishedGroupArmCancellationProof* jointCancellation) noexcept;

bool CommitPreparedTimelineVoiceStart(
    harken::Engine& engine,
    harken::EnginePreparedTimelineVoiceStart* prepared,
    harken::LogicCommitSequence sequence,
    harken::TimelineArmTable::PreparedCommitProof* armProof,
    bool ownerCancelsOnFailure,
    harken::VoiceLedger::PreparedCommitProof* ledgerProof,
    harken::VoicePool::PreparedCommitProof* voiceProof,
    std::array<harken::EffectPoolBank::PreparedCommitProof, harken::kTimelineMaxVoiceEffects>* effectProofs) noexcept;

bool RollbackCommittedTimelineVoiceStart(
    harken::Engine& engine,
    harken::EnginePreparedTimelineVoiceStart* prepared,
    const harken::UnpublishedGroupArmCancellationProof* jointCancellation) noexcept;

bool AbortTimelineArm(harken::Engine& engine, harken::TimelineArmToken token,
    const harken::MonitorControlCause* cause);

bool CancelPreparedAuthoredStop(
    harken::Engine& engine, harken::EnginePreparedAuthoredStop& prepared) noexcept;

bool PrepareInheritedAuthoredStopDecision(
    harken::Engine& engine, harken::PlayableInstanceHandle root, std::uint64_t onset,
    harken::DecisionToken decision, harken::EnginePreparedAuthoredStop& prepared) noexcept;

bool CommitPreparedAuthoredStop(
    harken::Engine& engine, harken::EnginePreparedAuthoredStop& prepared,
    harken::LogicCommitSequence sequence) noexcept;

harken::EngineQueueProgramBank* ReserveQueueProgramBank(harken::Engine& engine) noexcept;

harken::EngineQueueProgramBank* ReserveQueueProgramBank(harken::Engine& engine,
    harken::QueueScheduleShape shape) noexcept;

bool CancelQueueProgramBank(harken::Engine& engine,
    harken::EngineQueueProgramBank*& bank) noexcept;

enum class QueueUnplacedCreditStatus : std::uint8_t {
    Reserved, Invalid, Capacity
};

harken::ProgramView* FreezeQueueProgram(
    harken::Engine& engine, harken::EngineQueueProgramBank& bank, harken::ProgramView& source) noexcept;

struct NativeScheduleTransitionPreparation;

bool CanPublishNativeScheduleTransition(NativeScheduleTransitionPreparation&) noexcept;

bool PublishNativeScheduleTransition(NativeScheduleTransitionPreparation&) noexcept;

bool CancelNativeScheduleTransition(NativeScheduleTransitionPreparation&) noexcept;

void DelegateNativeScheduleTransitionCancellation(NativeScheduleTransitionPreparation&) noexcept;

bool NativeScheduleTransitionCancellationComplete(const NativeScheduleTransitionPreparation&) noexcept;

class PreparedTimelineStarts {
public:
    explicit PreparedTimelineStarts(harken::Engine& engine) noexcept
        : PreparedTimelineStarts(engine, engine.timelineStartScratch) {}
    PreparedTimelineStarts(harken::Engine& engine, harken::EngineTimelineStartScratch& storage) noexcept
        : engine_(engine), storage_(storage), queueEvents_(storage.queueEvents),
          starts_(storage.starts), transactions_(storage.transactions), extraCommands_(storage.extraCommands) {
        if (storage_.occupied) {
            permanentFailure_ = !storage_.retryCleanup.active;
            if (permanentFailure_) engine_.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
            return;
        }
        storage_.occupied = true;
        ownsScratch_ = true;
        for (auto& start : starts_) start = {};
        for (auto& transaction : transactions_) transaction = {};
    }
    ~PreparedTimelineStarts() {
        if (!ownsScratch_) return;
        if (!committed_) Cancel();
        if (nativeSchedule_ != nullptr && !NativeScheduleTransitionCancellationComplete(*nativeSchedule_)) return;
        storage_.occupied = false;
    }
    PreparedTimelineStarts(const PreparedTimelineStarts&) = delete;
    PreparedTimelineStarts& operator=(const PreparedTimelineStarts&) = delete;

    harken::EnginePreparedTimelineVoiceStart* At(std::uint32_t index) noexcept {
        return ownsScratch_ && index < starts_.size() ? &starts_[index] : nullptr;
    }

    bool ReserveQueuePrograms(harken::EnginePlayableServiceRow& row,
        harken::QueueScheduleShape shape) noexcept {
        if (!ownsScratch_) return false;
        queueBank_ = ReserveQueueProgramBank(engine_, shape);
        if (queueBank_ != nullptr) {
            if (!row.queueMode || !row.QueueFiling().queueDecision.Valid()) return true;
            if (row.queueInstance.slot >= engine_.originalQueueLifetimeHolders.size() ||
                !queueBank_->continuationLane.Begin(engine_.queueInstances, row.queueInstance,
                    engine_.originalQueueLifetimeHolders[row.queueInstance.slot], engine_.decisions, row.QueueFiling().queueDecision,
                    engine_.immediateActionLane, engine_.timelinePool, shape.events)) return false;
            queueRow_ = &row;
            return true;
        }
        row.Invocation().actionTerminalResult = VN_BACKPRESSURE;
        row.Invocation().actionTerminalReason = harken::ActionTerminalReason::Capacity;
        return false;
    }

    harken::EngineQueueProgramBank* QueueBank() const noexcept { return queueBank_; }

    bool FinalizeQueuePlacement() noexcept {
        return queueRow_ != nullptr && queueBank_ != nullptr &&
            queueBank_->continuationLane.PreparePlacement(
                queueEvents_.data(), queueEventCount_);
    }

    bool PrepareQueueProgram(harken::ProgramView& program) noexcept {
        auto* frozen = queueBank_ == nullptr ? nullptr : FreezeQueueProgram(engine_, *queueBank_, program);
        return frozen != nullptr && PrepareProgram(*frozen);
    }

    bool PrepareDecision(harken::PlayableInstanceHandle root, std::uint64_t onset,
                         harken::DecisionToken decision) noexcept {
        if (!ownsScratch_) return false;
        return PrepareInheritedAuthoredStopDecision(engine_, root, onset, decision, decisionStop_);
    }

    bool PrepareDecisions(harken::PlayableInstanceHandle root, std::uint64_t onset,
                          const harken::PreparedDecisionReservation* decisions,
                          std::uint32_t count) noexcept {
        if (!ownsScratch_) return false;
        for (std::uint32_t index = 0; index < count; ++index) {
            if (!decisions[index].Valid()) {
                permanentFailure_ = true;
                return false;
            }
            if (!PrepareDecision(root, onset, decisions[index].Token())) return false;
        }
        return true;
    }

    bool PrepareControlArm(std::uint32_t slot, std::uint32_t generation,
                           std::uint64_t onset, std::uint64_t deadline,
                           harken::ProgramGeneration program,
                           const harken::TimelineSemanticTarget& target,
                           harken::ParentAudioGroupRef parent, std::uint16_t member,
                           harken::TimelineArmToken* out) noexcept {
        if (!ownsScratch_ || out == nullptr || controlCount_ == controls_.size() ||
            !engine_.timelineArms.PrepareGrouped(slot, generation, onset, deadline,
                program, target, parent, member, &controls_[controlCount_])) return false;
        *out = controls_[controlCount_++];
        return true;
    }

    bool PrepareArmGroup(harken::DecisionToken decision, const harken::TimelineArmToken* members,
                         std::uint16_t count, harken::ArmGroupToken* out) noexcept {
        if (!ownsScratch_ || out == nullptr || armGroup_.Valid() ||
            !engine_.armGroups.Prepare(decision, members, count, &armGroup_)) return false;
        *out = armGroup_;
        return true;
    }

    bool PrepareProgram(const harken::ProgramView& program) noexcept {
        failureCategory_ = VN_RUNTIME_FAULT_INTERNAL_STATE;
        if (!ownsScratch_) return false;
        if (transactionCount_ == transactions_.size()) {
            failureCategory_ = VN_RUNTIME_FAULT_CAPACITY;
            return false;
        }
        if (program.events == nullptr || program.eventCount == 0 || program.eventCount > 2u) {
            permanentFailure_ = true;
            return false;
        }
        std::array<harken::ScheduledEventInput, 2> events{};
        for (std::uint32_t index = 0; index < program.eventCount; ++index) {
            const auto& source = program.events[index];
            if (source.frameOffsetFromEntry < 0) {
                permanentFailure_ = true;
                return false;
            }
            const auto offset = static_cast<std::uint64_t>(source.frameOffsetFromEntry);
            if (offset > UINT64_MAX - program.entryAnchorFrame) {
                failureCategory_ = VN_RUNTIME_FAULT_GENERATION_EXHAUSTED;
                permanentFailure_ = true;
                return false;
            }
            auto& event = events[index];
            event.executeFrame = program.entryAnchorFrame + offset;
            event.logicCommitSequence = source.logicCommitSequence;
            event.executionOrdinal = source.executionOrdinal;
            event.eventIndex = source.eventIndex;
            event.transactionOrdinal = source.transactionOrdinal;
            event.subeventPhase = source.subeventPhase;
            event.payload = source.payload;
            event.authoredFadeOutCandidate = source.authoredFadeOutCandidate;
            event.frontier = source.frontier;
            event.armToken = source.armToken;
        }
        harken::TransactionRequest request{};
        request.transactionId = program.transactionId;
        request.transportEpoch = engine_.timelinePool.Epoch();
        request.ownerInstanceHandle = program.ownerInstance;
        request.ownerInstanceScheduleEpoch = program.ownerInstanceScheduleEpoch;
        request.occurrence = program.occurrence;
        request.program = program.runtimeProgram;
        request.armToken = program.armToken;
        request.events = events.data();
        request.eventCount = program.eventCount;
        if (queueRow_ != nullptr) {
            if (program.eventCount > queueEvents_.size() - queueEventCount_) {
                failureCategory_ = VN_RUNTIME_FAULT_CAPACITY;
                return false;
            }
            for (std::uint32_t index = 0; index < program.eventCount; ++index) {
                const auto& source = events[index];
                auto& event = queueEvents_[queueEventCount_++];
                event = {};
                event.timeDomain = harken::ImmediateLaneTimeDomain::FixedAbsoluteFrame;
                event.fixedFrame = source.executeFrame;
                event.event.executeFrame = source.executeFrame;
                event.event.logicCommitSequence = source.logicCommitSequence;
                event.event.executionOrdinal = source.executionOrdinal;
                event.event.eventIndex = source.eventIndex;
                event.event.transactionOrdinal = source.transactionOrdinal;
                event.event.subeventPhase = source.subeventPhase;
                event.event.rowSequence = queueEventCount_;
                event.event.payload = source.payload;
                event.event.authoredFadeOutCandidate = source.authoredFadeOutCandidate;
                event.event.transactionId = program.transactionId;
                event.event.program = program.runtimeProgram;
                event.event.armToken = source.armToken.Valid() ? source.armToken : program.armToken;
                event.event.frozenTxnValid = true;
                event.event.ownerInstanceHandle = program.ownerInstance;
                event.event.ownerInstanceScheduleEpoch = program.ownerInstanceScheduleEpoch;
            }
            return true;
        }
        const auto result = engine_.timelinePool.PrepareTransactionBatch(
                &request, 1, engine_.timelinePool.PublishCutoffFrame(),
                &transactions_[transactionCount_]);
        if (result != harken::ReserveRefusal::None) {
            failureCategory_ = RuntimeFaultForReserveRefusal(result);
            permanentFailure_ = !harken::IsTransientReserveRefusal(result) &&
                result != harken::ReserveRefusal::OutsideWindow;
            return false;
        }
        ++transactionCount_;
        return true;
    }

    bool PrepareGroup(const harken::ScheduleGroupSliceInput& group) noexcept {
        failureCategory_ = VN_RUNTIME_FAULT_INTERNAL_STATE;
        if (!ownsScratch_) return false;
        if (groupCount_ == groups_.size()) {
            failureCategory_ = VN_RUNTIME_FAULT_CAPACITY;
            return false;
        }
        if (queueRow_ != nullptr) return queueBank_->continuationLane.ReserveGroup(group, engine_.timelineArms);
        const auto result = engine_.timelinePool.PrepareScheduleGroupSlice(
                group, engine_.timelineArms, &groups_[groupCount_]);
        if (result != harken::ScheduleGroupReserveStatus::Committed) {
            if (result == harken::ScheduleGroupReserveStatus::PageGroupCapacity ||
                result == harken::ScheduleGroupReserveStatus::MemberCapacity)
                failureCategory_ = VN_RUNTIME_FAULT_CAPACITY;
            permanentFailure_ = result != harken::ScheduleGroupReserveStatus::OutsideWindow &&
                result != harken::ScheduleGroupReserveStatus::PageGroupCapacity &&
                result != harken::ScheduleGroupReserveStatus::MemberCapacity;
            return false;
        }
        groupFrames_[groupCount_] = group.executeFrame;
        groupSlices_[groupCount_] = group.sliceIndex;
        ++groupCount_;
        return true;
    }

    bool PrepareServiceFrontier(harken::EnginePlayableServiceRow& row,
        harken::DecisionToken decision, harken::LogicCommitSequence sequence,
        harken::TransitionInstanceToken transition = {}, harken::EngineSourceExit* sourceExit = nullptr) noexcept {
        if (!row.frontierLifetimeEntry.Valid()) return !row.queueMode || row.variableControlInstance.Valid();
        if (!ownsScratch_ || frontierRow_ != nullptr || groupCount_ == 0 ||
            !row.frontierLifetimePin.Valid() || !decision.Valid()) return false;
        frontierRow_ = &row;
        frontierDecision_ = decision;
        frontierTransition_ = transition;
        frontierSourceExit_ = sourceExit;
        const auto* program = engine_.decisions.PrepareFrontierControlProgram(decision, row.identity.generation);
        if (program == nullptr) return false;
        for (std::uint32_t index = 0; index < groupCount_; ++index) {
            harken::EventTemplate event{};
            event.logicCommitSequence = sequence;
            event.eventIndex = UINT32_MAX;
            event.transactionOrdinal = groupSlices_[index];
            event.subeventPhase = 20;
            harken::ProgramView control{};
            control.ownerInstance = row.ownerInstance;
            control.ownerInstanceScheduleEpoch = row.ownerEpoch;
            control.transactionId = sequence;
            control.entryAnchorFrame = groupFrames_[index];
            control.events = &event;
            control.eventCount = 1;
            control.runtimeProgram = {program->generation, program};
            frontierControlTransactions_[index] = transactionCount_;
            if (!PrepareProgram(control)) return false;
        }
        return true;
    }

    bool ReserveCommands() noexcept {
        if (!ownsScratch_) return false;
        if (commandsReserved_) return true;
        commandCount_ = extraCommandCount_;
        for (const auto& start : starts_) {
            if (!start.prepared) continue;
            if (!harken::ValidatePreparedTimelineVoiceStartRoutingV1(engine_, start) ||
                start.commandCount > engine_.playLedBatchScratch.size() - commandCount_) return false;
            commandCount_ += start.commandCount;
        }
        if (commandCount_ == 0) return true;
        commandsReserved_ = AdmitCommandBatch(engine_, commandCount_) &&
            engine_.commands.ReserveBatch(commandCount_, &commands_);
        if (!commandsReserved_) return false;
        std::copy_n(extraCommands_.begin(), extraCommandCount_, engine_.playLedBatchScratch.begin());
        std::uint32_t offset = extraCommandCount_;
        for (const auto& start : starts_) {
            if (!start.prepared) continue;
            std::copy_n(start.commands.begin(), start.commandCount,
                engine_.playLedBatchScratch.begin() + offset);
            offset += start.commandCount;
        }
        if (!PrepareVoiceCommandBatch(engine_, &commands_,
                {engine_.playLedBatchScratch.data(), commandCount_})) {
            engine_.commands.CancelReservedBatch(&commands_);
            commandsReserved_ = false;
            return false;
        }
        return true;
    }

    bool AddCommand(const harken::CommandRecord& command) noexcept {
        if (!ownsScratch_ || commandsReserved_ || extraCommandCount_ == extraCommands_.size()) return false;
        extraCommands_[extraCommandCount_++] = command;
        return true;
    }

    void SetNativeQueueConditional(const harken::FrontierQueueConditionalIdentity& identity) noexcept {
        frontierQueueConditional_ = identity;
    }

    bool PermanentFailure() const noexcept { return permanentFailure_; }
    VnRuntimeFaultCategory FailureCategory() const noexcept { return failureCategory_; }
    void PublishQueueOnInstallation() noexcept { automaticQueuePublication_ = true; }

    void AttachPreparedTree(harken::EngineActionPlayScratch& scratch, bool& published) noexcept {
        preparedTree_ = &scratch.playableTreeExecutor;
        preparedTreeOwners_ = &scratch;
        treePublished_ = &published;
    }

    void AttachNativeSchedule(NativeScheduleTransitionPreparation& native) noexcept {
        nativeSchedule_ = &native;
        DelegateNativeScheduleTransitionCancellation(native);
    }

    bool PrepareCommit(harken::LogicCommitSequence sequence,
                bool ownerCancelsStartsOnFailure = false) noexcept {
        if (privateCommitted_) return preparedSequence_ == sequence;
        if (!ownsScratch_ || committed_ || (commandCount_ != 0 && !commandsReserved_)) return false;
        for (std::uint32_t index = 0; index < transactionCount_; ++index) {
            if (!engine_.timelinePool.FreezePreparedTransactionBatch(transactions_[index], sequence)) return false;
        }
        if (preparedTree_ != nullptr && !preparedTree_->Commit(engine_.playableInstances, sequence)) return false;
        for (auto& start : starts_) {
            if (start.prepared && !CommitPreparedTimelineVoiceStart(
                    engine_, &start, sequence, nullptr, ownerCancelsStartsOnFailure)) {
                return false;
            }
        }
        for (; committedControlCount_ < controlCount_; ++committedControlCount_) {
            if (!engine_.timelineArms.CommitPrepared(controls_[committedControlCount_])) return false;
        }
        if (armGroup_.Valid()) {
            if (!engine_.armGroups.CommitPrepared(armGroup_)) return false;
            armGroupCommitted_ = true;
        }
        if (!CommitPreparedAuthoredStop(engine_, decisionStop_, sequence)) return false;
        if (queueRow_ != nullptr) {
            if (!queueBank_->continuationLane.Prepare(queueEvents_.data(), queueEventCount_,
                    engine_.timelineArms, queueRow_->QueueFiling().queueConditional)) return false;
            const auto lane = queueBank_->continuationLane.Handle();
            queueRow_->QueuePayload().queuePreparedPages = {lane.slot + 1u, lane.generation};
            if (automaticQueuePublication_) {
                if (!engine_.originalSourceSubmissions.PrepareContinuationPublication(starts_[0].arm,
                        engine_.preparedVoiceCommandBatchProof, engine_.armGroups, armGroup_,
                        queueBank_->continuationLane)) return false;
                harken::DecisionParticipantRef participant{harken::DecisionParticipantKind::QueueInstance,
                    queueRow_->queueInstance.slot, queueRow_->queueInstance.generation};
                harken::DecisionCommitPayload payload{};
                payload.participants = &participant;
                payload.participantCount = 1;
                payload.pages = queueRow_->QueuePayload().queuePreparedPages;
                payload.armGroup = armGroup_;
                if (!engine_.decisions.Commit(queueRow_->QueueFiling().queueDecision, payload)) return false;
                queueRow_->QueueFiling().queueDecisionCommitted = true;
            }
        }
        for (std::uint32_t index = 0; index < groupCount_; ++index) {
            if (!engine_.timelinePool.CommitPreparedScheduleGroupSlice(
                    &groups_[index], &committedGroups_[index], true)) return false;
        }
        privateCommitted_ = true;
        preparedSequence_ = sequence;
        return true;
    }

    bool Commit(harken::LogicCommitSequence sequence,
                bool ownerCancelsStartsOnFailure = false) noexcept {
        failureCategory_ = VN_RUNTIME_FAULT_INTERNAL_STATE;
        if (committed_ || !PrepareCommit(sequence, ownerCancelsStartsOnFailure)) return false;
        if (!BindServiceFrontier()) return false;
        if (frontierSourceExit_ != nullptr &&
            (!engine_.decisions.AcquireFuturePin(frontierDecision_, &frontierSourceExit_->lifetime) ||
             !engine_.timelinePool.AcquireScheduleGroupReader(frontierGroups_[0], &frontierSourceExit_->reader) ||
             !engine_.decisions.CaptureFrontierSliceDependency(frontierSourceExit_->lifetime,
                 frontierSourceExit_->reader, engine_.timelinePool, frontierSourceExit_->control.source,
                 &frontierSourceExit_->control.dependency))) return false;
        if (frontierSourceExit_ != nullptr) frontierSourceExit_->targetAdmission = frontierGroups_[groupCount_ - 1u];
        for (std::uint32_t index = 0; index < transactionCount_; ++index) {
            if (!engine_.timelinePool.CommitPreparedTransactionBatch(
                    &transactions_[index], sequence, true)) {
                return false;
            }
        }
        // All rejectable owner commits precede the first consumer-visible head.
        if (preparedTreeOwners_ != nullptr) {
            auto& scratch = *preparedTreeOwners_;
            for (std::uint32_t index = 0; index < scratch.frontierServiceCount; ++index) {
                auto* service = engine_.ResolvePlayableService(scratch.storage.frontierServices[index].service);
                if (service == nullptr || !engine_.playablePartitions.Publish(service->partition, service->identity))
                    return false;
                service->actionPrepared = false;
            }
            if (scratch.frontierOwnerBatchRegistered &&
                !scratch.storage.ownerLedger.Transfer(scratch.storage.generation)) return false;
        }
        if (nativeSchedule_ != nullptr) {
            for (std::uint32_t index = 0; index < transactionCount_; ++index)
                if (!engine_.timelinePool.CanReleasePreparedTransactionPublication(transactions_[index])) return false;
            for (std::uint32_t index = 0; index < groupCount_; ++index)
                if (!engine_.timelinePool.CanReleaseCommittedScheduleGroupSliceOwnership(committedGroups_[index])) return false;
            if (!CanPublishNativeScheduleTransition(*nativeSchedule_)) return false;
        }
        committed_ = true;
        if (nativeSchedule_ != nullptr && !PublishNativeScheduleTransition(*nativeSchedule_)) {
            engine_.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
            return false;
        }
        if (treePublished_ != nullptr) *treePublished_ = true;
        if (commandsReserved_) {
            PublishVoiceCommandBatch(engine_, &commands_,
                {engine_.playLedBatchScratch.data(), commandCount_});
            commandsReserved_ = false;
        }
        for (std::uint32_t index = 0; index < transactionCount_; ++index) {
            if (!engine_.timelinePool.ReleasePreparedTransactionPublication(&transactions_[index])) {
                engine_.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
                return false;
            }
        }
        for (std::uint32_t index = 0; index < groupCount_; ++index) {
            if (!engine_.timelinePool.ReleaseCommittedScheduleGroupSliceOwnership(&committedGroups_[index])) {
                engine_.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
                return false;
            }
        }
        if (queueBank_ != nullptr) {
            queueBank_->groups[0] = armGroup_;
            queueBank_->published = true;
            if (automaticQueuePublication_ && !queueBank_->continuationLane.Publish()) {
                engine_.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
                return false;
            }
        }
        return true;
    }

    void RetainRetryCleanup(const harken::EngineImmediateRetryCleanup& cleanup) noexcept {
        storage_.retryCleanup = cleanup;
        storage_.retryCleanup.active = true;
        ownsScratch_ = false;
    }

    void Cancel(bool retainStartFailure = false, bool retainQueuePrograms = false) noexcept {
        if (!ownsScratch_ || committed_) return;
        for (const auto& start : starts_)
            if (start.arm.Valid()) engine_.originalSourceSubmissions.CancelUnpublishedContinuationPublication(start.arm);
        if (queueBank_ != nullptr && queueBank_->chain.original.Valid() &&
            !engine_.QueueConditionalEnded(queueBank_->chain.original)) {
            if (!engine_.queueInstances.RollbackUnpublishedConditional(queueBank_->chain.original,
                    queueBank_->continuationLane)) {
                engine_.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
                return;
            }
        }
        if (queueBank_ != nullptr) {
            queueBank_->chain.original.Release();
            (void)queueBank_->chain.sourceReader.Release(engine_.mixer.BlocksRendered());
        }
        if (queueBank_ != nullptr && !queueBank_->continuationLane.Retire(engine_.mixer.BlocksRendered())) {
            engine_.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
            return;
        }
        if (!ReleaseServiceFrontier()) {
            engine_.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
            return;
        }
        for (auto& transaction : transactions_) {
            if (transaction.Valid() &&
                !engine_.timelinePool.CancelPreparedTransactionBatch(&transaction)) {
                engine_.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
                if (nativeSchedule_ != nullptr) return;
            }
        }
        for (std::uint32_t index = groupCount_; index-- > 0;) {
            if (groups_[index].Valid() &&
                !engine_.timelinePool.CancelPreparedScheduleGroupSlice(&groups_[index])) {
                engine_.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
                if (nativeSchedule_ != nullptr) return;
            }
            if (committedGroups_[index].Valid() &&
                !engine_.timelinePool.RollbackCommittedScheduleGroupSlice(&committedGroups_[index])) {
                engine_.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
                if (nativeSchedule_ != nullptr) return;
            }
        }
        if (commandsReserved_) {
            engine_.commands.CancelReservedBatch(&commands_);
            commandsReserved_ = false;
        }
        // The exact transaction and group originals above have all returned.
        // Native Sources in other scratch owners can now cancel against the
        // same unpublished command reservation before the Decision is released.
        if (nativeSchedule_ != nullptr && !CancelNativeScheduleTransition(*nativeSchedule_)) return;
        for (auto& start : starts_) {
            if (start.prepared) {
                if (!CancelPreparedTimelineVoiceStart(engine_, &start) && !retainStartFailure)
                    engine_.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
            } else if (start.renderHandle != 0) {
                const bool released = RollbackCommittedTimelineVoiceStart(engine_, &start);
                if (!released && !retainStartFailure) engine_.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
                if (released || !retainStartFailure) start = {};
            }
        }
        if (!CancelPreparedAuthoredStop(engine_, decisionStop_)) engine_.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
        if (armGroup_.Valid()) {
            const bool cancelled = armGroupCommitted_
                ? engine_.armGroups.CancelBeforePublication(armGroup_)
                : engine_.armGroups.CancelPrepared(armGroup_);
            if (!cancelled) engine_.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
            if (cancelled && queueRow_ != nullptr &&
                queueRow_->QueueFiling().queueArmGroup.slot == armGroup_.slot &&
                queueRow_->QueueFiling().queueArmGroup.generation == armGroup_.generation) {
                queueRow_->QueueFiling().queueArmGroup = {};
            }
            armGroup_ = {};
        }
        for (std::uint32_t index = controlCount_; index-- > 0;) {
            if (index < committedControlCount_) {
                (void)AbortTimelineArm(engine_, controls_[index]);
            } else if (!engine_.timelineArms.CancelPrepared(controls_[index])) {
                engine_.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
            }
            controls_[index] = {};
        }
        controlCount_ = 0;
        committedControlCount_ = 0;
        if (retainQueuePrograms) return;
        // The stable Engine holder owns the factory baseline and reservation.
        // Unpublished cleanup rejects external loans before consuming those originals.
        assert(queueBank_ == nullptr || !engine_.OriginalQueueBankHasExternalOwners(*queueBank_));
        const bool bankCancelled = CancelQueueProgramBank(engine_, queueBank_);
        assert(bankCancelled);
        if (!bankCancelled) engine_.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
    }

private:
    bool BindServiceFrontier() noexcept {
        if (frontierRow_ == nullptr) return true;
        auto& row = *frontierRow_;
        const bool nativeQueue = row.queueMode && !row.variableControlInstance.Valid();
        harken::VariableControlActivationProof side{};
        harken::QueueInstanceSnapshot queue{};
        if (nativeQueue && !frontierQueueConditional_.Valid()) {
            if (!engine_.queueInstances.Capture(row.queueInstance, &queue) || queue.pendingVersion == 0 ||
                !row.QueueFiling().queueConditional.Valid()) return false;
        } else if (!nativeQueue && !engine_.variableControlInstances.ProveActivation(row.variableControlInstance, frontierDecision_, &side))
            return false;
        const auto owner = engine_.playableInstances.Classify(row.ownerInstance);
        const auto parent = engine_.playableInstances.Classify(owner.parent);
        const auto& entry = row.frontierLifetimeEntry;
        const harken::FrontierOwnerIdentity identity{row.ownerInstance, row.ownerEpoch,
            owner.parent, owner.parent == 0 ? 0 : parent.scheduleEpoch,
            entry.owner.invocation, entry.owner.invocationEpoch, row.identity.slot, row.identity.generation};
        auto& captures = engine_.timelineGroupCaptureScratch;
        const auto count = engine_.timelinePool.CaptureLiveScheduleGroups(captures.data(), captures.size());
        if (!owner.live || count > captures.size()) return false;
        for (std::uint32_t index = 0; index < groupCount_; ++index) {
            for (std::size_t captured = 0; captured < count; ++captured) {
                const auto& group = captures[captured].identity;
                if (group.decision.slot == frontierDecision_.slot &&
                    group.decision.generation == frontierDecision_.generation &&
                    group.sliceIndex == groupSlices_[index]) frontierGroups_[index] = group;
            }
            if (!frontierGroups_[index].Exact()) return false;
            harken::ConsumedEvent control{};
            if (!engine_.timelinePool.CapturePreparedTransactionEvent(
                    transactions_[frontierControlTransactions_[index]], 0, 0, &control)) return false;
            harken::FrontierGroupBinding binding{};
            binding.role = harken::FrontierGroupRole::Future;
            binding.entry = entry;
            binding.operation.kind = harken::FrontierOperationKind::Genuine;
            binding.operation.owner = identity;
            binding.operation.order = {control.executeFrame, control.logicCommitSequence, control.executionOrdinal,
                control.eventIndex, control.transactionOrdinal, control.subeventPhase, control.rowSequence};
            binding.operation.group = frontierGroups_[index];
            binding.operation.transport = engine_.timelinePool.Epoch();
            binding.operation.world = row.Invocation().worldGeneration;
            binding.operation.program = control.program.program;
            binding.operation.programGeneration = control.program.programGeneration;
            if (nativeQueue) binding.queueConditional = frontierQueueConditional_.Valid() ? frontierQueueConditional_ :
                harken::FrontierQueueConditionalIdentity{row.queueInstance.slot, row.queueInstance.generation,
                    queue.logicMirror.version, queue.pendingVersion, row.QueuePayload().queueCurrentOccurrence,
                    row.QueueFiling().queueSuccessorOccurrence};
            else binding.variableSide = {side.instance.slot, side.instance.generation, static_cast<std::uint8_t>(side.side),
                side.sideGeneration, side.bank.slot, side.bank.generation};
            if (frontierTransition_.Valid()) {
                harken::TransitionInstanceSnapshot transition{};
                if (!engine_.transitionInstances.Capture(frontierTransition_, &transition)) return false;
                binding.transition = {frontierTransition_.slot, frontierTransition_.generation, transition.audibleFrame};
            }
            if (frontierSourceExit_ != nullptr) {
                binding.sourceExit = &frontierSourceExit_->control;
                if (nativeQueue) binding.queuePageReceiver = &frontierSourceExit_->queueReceiver;
            }
            if (!engine_.timelinePool.BindScheduleGroupFrontier(frontierGroups_[index], binding)) return false;
            frontierBound_[index] = true;
            harken::SchedulePageGroupView group{};
            if (!engine_.timelinePool.ResolveScheduleGroupSliceProducer(frontierGroups_[index], &group) ||
                !(nativeQueue ? engine_.queueInstances.BindFrontierConditional(row.queueInstance, *group.frontier, engine_.timelinePool)
                    : engine_.variableControlInstances.BindFrontierSide(side.instance, *group.frontier, engine_.timelinePool)) ||
                !engine_.decisions.BindFrontierDecision(frontierDecision_, *group.frontier, engine_.timelinePool)) return false;
            if (frontierTransition_.Valid()) {
                if (!engine_.transitionInstances.BindFrontier(frontierTransition_, *group.frontier, engine_.timelinePool)) return false;
                frontierTransitionBound_ = true;
            }
            {
                for (std::uint32_t member = 0; member < group.memberCount; ++member) {
                    const auto admissionSlice = groupCount_ == 2 && member >= group.sourceControlCount ? 1u : 0u;
                    if (index != admissionSlice) continue;
                    const auto arm = group.members[member];
                    if (arm.slot >= engine_.initialFrontierArmPins.size()) return false;
                    auto& owned = engine_.initialFrontierArmPins[arm.slot];
                    if (owned.pin.Valid() || !engine_.timelineArms.PinFrontierReader(arm, &owned.pin)) return false;
                    owned.arm = arm;
                    owned.entry = entry;
                    if (!engine_.timelineArms.BindFrontierAdmission(arm, *group.frontier, *group.lease)) return false;
                }
            }
            std::uint32_t eventCount = 0;
            for (std::uint32_t transaction = 0; transaction < transactionCount_; ++transaction) {
                harken::ConsumedEvent event{};
                for (std::uint32_t ordinal = 0; ordinal < 2 && engine_.timelinePool.CapturePreparedTransactionEvent(
                         transactions_[transaction], 0, ordinal, &event); ++ordinal)
                    if (event.executeFrame == groupFrames_[index]) ++eventCount;
            }
            for (std::uint32_t transaction = 0; transaction < transactionCount_; ++transaction) {
                harken::ConsumedEvent event{};
                for (std::uint32_t ordinal = 0; ordinal < 2 && engine_.timelinePool.CapturePreparedTransactionEvent(
                         transactions_[transaction], 0, ordinal, &event); ++ordinal) {
                    const bool dependent = event.executeFrame != groupFrames_[index];
                    if (dependent) {
                        if (event.executeFrame <= groupFrames_[index] ||
                            std::find(groupFrames_.begin(), groupFrames_.begin() + groupCount_, event.executeFrame) !=
                                groupFrames_.begin() + groupCount_) continue;
                        bool ownsAdmission = false;
                        for (std::uint32_t member = 0; member < group.memberCount; ++member) {
                            const auto admissionSlice = groupCount_ == 2 && member >= group.sourceControlCount ? 1u : 0u;
                            const auto arm = group.members[member];
                            ownsAdmission = ownsAdmission || (index == admissionSlice &&
                                arm.slot == event.armToken.slot && arm.generation == event.armToken.generation &&
                                arm.renderSlot == event.armToken.renderSlot && arm.renderGeneration == event.armToken.renderGeneration);
                        }
                        if (!ownsAdmission) continue;
                    }
                    harken::FrontierEventBinding eventBinding{};
                    eventBinding.kind = dependent ? harken::FrontierOperationKind::Dependent : binding.operation.kind;
                    eventBinding.entry = entry;
                    eventBinding.owner = identity;
                    if (!dependent) eventBinding.group = frontierGroups_[index];
                    eventBinding.transport = binding.operation.transport;
                    eventBinding.world = binding.operation.world;
                    eventBinding.operationOrdinal = groupSlices_[index];
                    eventBinding.operationEventCount = eventCount;
                    if (dependent) {
                        eventBinding.operationEventCount = 0;
                        harken::ConsumedEvent sibling{};
                        for (std::uint32_t item = 0; item < 2 && engine_.timelinePool.CapturePreparedTransactionEvent(
                                 transactions_[transaction], 0, item, &sibling); ++item)
                            if (sibling.executeFrame == event.executeFrame &&
                                harken::Engine::SameOriginalSingleArm(sibling.armToken, event.armToken))
                                ++eventBinding.operationEventCount;
                    }
                    if (!engine_.timelinePool.BindPreparedTransactionEventFrontier(
                            transactions_[transaction], 0, ordinal, eventBinding)) return false;
                }
            }
        }
        return true;
    }

    bool ReleaseServiceFrontier() noexcept {
        if (frontierRow_ == nullptr) return true;
        if (frontierSourceExit_ != nullptr) {
            if (frontierSourceExit_->reader.Valid() && !frontierSourceExit_->reader.Release(0)) return false;
            if (frontierSourceExit_->lifetime.Valid() && !frontierSourceExit_->lifetime.Release()) return false;
        }
        for (std::uint32_t index = 0; index < groupCount_; ++index) {
            if (!frontierBound_[index]) continue;
            harken::SchedulePageGroupView group{};
            if (!engine_.timelinePool.ResolveScheduleGroupSliceProducer(frontierGroups_[index], &group)) return false;
            for (std::uint32_t member = 0; member < group.memberCount; ++member) {
                auto& owned = engine_.initialFrontierArmPins[group.members[member].slot];
                if (!owned.pin.Valid()) continue;
                if (!(owned.entry == frontierRow_->frontierLifetimeEntry) || !owned.pin.Release(0)) return false;
                owned.arm = {};
                owned.entry = {};
            }
            if (!engine_.timelinePool.DetachScheduleGroupFrontier(frontierGroups_[index], 0)) return false;
            frontierBound_[index] = false;
        }
        if (frontierTransitionBound_) {
            if (!engine_.transitionInstances.ReleaseFrontierBinding(frontierTransition_)) return false;
            frontierTransitionBound_ = false;
        }
        return !engine_.decisions.HasFrontierDecisionBinding(frontierDecision_) ||
            engine_.decisions.ReleaseFrontierDecisionBinding(frontierDecision_);
    }

    harken::Engine& engine_;
    harken::EngineTimelineStartScratch& storage_;
    harken::EnginePlayableServiceRow* queueRow_ = nullptr;
    decltype(harken::EngineTimelineStartScratch::queueEvents)& queueEvents_;
    std::uint32_t queueEventCount_ = 0;
    harken::PlayableTreeExecutor* preparedTree_ = nullptr;
    harken::EngineActionPlayScratch* preparedTreeOwners_ = nullptr;
    bool* treePublished_ = nullptr;
    NativeScheduleTransitionPreparation* nativeSchedule_ = nullptr;
    harken::EnginePlayableServiceRow* frontierRow_ = nullptr;
    harken::DecisionToken frontierDecision_{};
    harken::TransitionInstanceToken frontierTransition_{};
    harken::EngineSourceExit* frontierSourceExit_ = nullptr;
    harken::FrontierQueueConditionalIdentity frontierQueueConditional_{};
    bool frontierTransitionBound_ = false;
    std::array<std::uint64_t, 2> groupFrames_{};
    std::array<std::uint16_t, 2> groupSlices_{};
    std::array<std::uint32_t, 2> frontierControlTransactions_{};
    std::array<harken::ScheduleGroupSliceIdentity, 2> frontierGroups_{};
    std::array<bool, 2> frontierBound_{};
    harken::EngineQueueProgramBank* queueBank_ = nullptr;
    bool permanentFailure_ = false;
    VnRuntimeFaultCategory failureCategory_ = VN_RUNTIME_FAULT_INTERNAL_STATE;
    bool automaticQueuePublication_ = false;
    bool ownsScratch_ = false;
    decltype(harken::EngineTimelineStartScratch::starts)& starts_;
    harken::EnginePreparedAuthoredStop decisionStop_{};
    std::array<harken::TimelineArmToken, harken::kMaxKnownScheduleLeaves> controls_{};
    std::uint32_t controlCount_ = 0;
    std::uint32_t committedControlCount_ = 0;
    harken::ArmGroupToken armGroup_{};
    bool armGroupCommitted_ = false;
    decltype(harken::EngineTimelineStartScratch::transactions)& transactions_;
    std::array<harken::PreparedScheduleGroupSlice, 2> groups_{};
    std::array<harken::CommittedScheduleGroupSlice, 2> committedGroups_{};
    std::uint32_t transactionCount_ = 0;
    std::uint32_t groupCount_ = 0;
    harken::CommandQueue::BatchReservation commands_{};
    decltype(harken::EngineTimelineStartScratch::extraCommands)& extraCommands_;
    std::uint32_t extraCommandCount_ = 0;
    std::uint32_t commandCount_ = 0;
    bool commandsReserved_ = false;
    bool committed_ = false;
    bool privateCommitted_ = false;
    harken::LogicCommitSequence preparedSequence_ = 0;
};

struct PlayableStorageBases {
    std::size_t member = 0;
    std::size_t paired = 0;
    std::size_t currentEvent = 0;
    std::size_t initialProgram = 0;
    std::size_t endpoint = 0;
    std::size_t continuous = 0;
};

harken::EnginePlayableServiceReference PlayableServiceReference(
    const harken::EnginePlayableServiceRow& row) noexcept;

PlayableStorageBases StorageBasesForRow(
    const harken::Engine& engine,
    const harken::EnginePlayableServiceRow& row) noexcept;

struct QueueSignalEntryPublication {
    const harken::FrontierActivation* activation = nullptr;
    harken::SchedulePageGroupView group{};
    harken::DecisionCommittedSnapshot decision{};
    harken::ArmGroupSnapshot arms{};
};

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

const harken::ContainerChildProgramViewV2* FindQueueChild(
    const harken::ContainerProgramViewV3& program,
    std::uint32_t stableChildOrdinal) noexcept;

enum class QueueProgramResolveStatus : std::uint8_t {
    Ok = 0,
    WorldReplaced = 1,
    Invalid = 2,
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

bool CanContinueSameProgramQueueSource(
    const MaterializedScheduleSet& materialized) noexcept;

harken::NaturalClipStartStatus BoundScheduleToNaturalClip(
    harken::Engine& engine, const harken::EnginePlayableServiceRow& service,
    std::uint64_t baseStartFrame, MaterializedScheduleSet& schedule,
    const harken::EngineActionPlayScratch* privateScheduleOwner = nullptr) noexcept;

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

enum class QueueContinuationPrepareStatus : std::uint8_t {
    Prepared = 0,
    Deferred = 1,
    Failed = 2,
    NaturalEnd = 3,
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

bool PrefixNestedQueueSchedule(const harken::EnginePlayableServiceRow& row,
    MaterializedScheduleSet& materialized) noexcept;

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

struct ReleaseServicePreparation {
    void operator()(bool* inUse) const noexcept { *inUse = false; }
};

using ServicePreparationLease = std::unique_ptr<bool, ReleaseServicePreparation>;

ServicePreparationLease BorrowServicePreparation(harken::Engine& engine) noexcept;

using VariableControlRetargetTreeScratch =
    harken::VariableControlRetargetTreeScratch;

struct VariableControlRetargetDecisionGuard {
    harken::Engine* engine = nullptr;
    harken::DecisionToken* decision = nullptr;
    VariableControlRetargetTreeScratch* tree = nullptr;
    ~VariableControlRetargetDecisionGuard() noexcept {
        if (engine != nullptr && tree != nullptr) {
            for (std::uint32_t index = tree->selectionPlayCount;
                 index-- > 0;) {
                if (tree->selectionPlays[index].Valid()) {
                    (void)engine->selectionMemory.CancelPreparedPlay(
                        &tree->selectionPlays[index]);
                }
            }
            tree->selectionPlayCount = 0;
            if (tree->queueSuccessor.Valid()) {
                (void)engine->playableInstances.CancelPrepared(
                    &tree->queueSuccessor);
            }
        }
        if (engine != nullptr && decision != nullptr && decision->Valid()) {
            (void)engine->decisions.Cancel(*decision);
            (void)engine->decisions.ReclaimCancelled(*decision);
            *decision = {};
        }
    }
    void Release() noexcept {
        engine = nullptr;
        decision = nullptr;
        tree = nullptr;
    }
};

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

harken::EngineActionPlayScratch* FindFrontierAttempt(
    harken::Engine& engine, harken::EngineFrontierAttemptToken token) noexcept;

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

} // namespace harken_api

namespace harken {
class PreparedQueueProjection {
public:
    explicit PreparedQueueProjection(harken::Engine& engine) noexcept : engine_(engine) {
        if (!engine_.queueProjectionInUse) {
            engine_.queueProjectionInUse = true;
            engine_.queueProjectionCount = 0;
            owned_ = true;
        }
    }
    ~PreparedQueueProjection() {
        if (owned_) {
            engine_.queueProjectionCount = 0;
            engine_.queueProjectionInUse = false;
        }
    }
    PreparedQueueProjection(const PreparedQueueProjection&) = delete;
    PreparedQueueProjection& operator=(const PreparedQueueProjection&) = delete;

    bool Resolve(const harken::PlayableWorldViewV1& world,
                 const harken::PackPlaybackView* pack, std::uint64_t worldGeneration,
                 const harken::EnginePlayableServiceRow& row,
                 const harken::ContainerProgramViewV3& program,
                 const harken::RandomQueueSeedContext& seed,
                 const harken::EffectiveQueueState& current,
                 harken::EffectiveQueueState* next, bool allowElision = true) noexcept;

    const harken::EffectiveQueueState& Previous() const noexcept { return previous_; }
    const ResolvedQueueResetProjection& Resolved() const noexcept { return resolved_; }

private:
    harken::Engine& engine_;
    harken::EffectiveQueueState previous_{};
    ResolvedQueueResetProjection resolved_;
    bool owned_ = false;
};
} // namespace harken

namespace harken_api {

using harken::PreparedQueueProjection;

struct QueueTransitionSourceSet {
    std::array<VnVoiceHandle, harken::kMaxKnownScheduleLeaves> renderHandles{};
    std::array<harken::TimelineSemanticTarget,
               harken::kMaxKnownScheduleLeaves> targets{};
    std::uint32_t count = 0;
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

enum class QueueChildObservation { Playback, ArrangementBoundary };

struct NativeScheduleTransitionPreparation {
    harken::Engine* engine = nullptr;
    harken::EnginePlayableServiceRow* parent = nullptr;
    harken::EngineActionPlayScratch* scratch = nullptr;
    harken::EngineFrontierAttemptToken attempt{};
    harken::LogicCommitCoordinator::PreparedIssue issue;
    harken::LogicCommitCoordinator::PreparedIssue* borrowedIssue = nullptr;
    const harken::ActionFiringTable::PreparedChildIdentity* borrowedChild = nullptr;
    harken::ActionDeferredRecordTable::ClaimedResetOrder borrowedReset;
    harken::ActionFiringHandle deferredParent = 0;
    std::uint32_t* selectionEventCursor = nullptr;
    std::uint32_t readExecutionOrdinal = 0;
    harken::LogicCommitCoordinator::PreparedIssue& Issue() noexcept {
        return borrowedIssue != nullptr ? *borrowedIssue : issue;
    }
    bool Borrowed() const noexcept { return borrowedIssue != nullptr || borrowedChild != nullptr || borrowedReset.Valid(); }
    harken::LogicCommitSequence Sequence() noexcept {
        return borrowedReset.Valid() ? borrowedReset.Sequence() :
            borrowedChild != nullptr ? borrowedChild->Sequence() : Issue().Sequence();
    }
    bool HasPreparationAuthority() noexcept {
        return engine != nullptr && (borrowedReset.Valid() || (borrowedChild != nullptr
            ? engine->actionFirings.IsPreparedChildActive(*borrowedChild)
            : engine->logicCommits.IsOriginalPreparedIssueFor(Issue())));
    }
    harken::TransitionInstanceToken* transition = nullptr;
    VariableControlRetargetDecisionGuard* decisionGuard = nullptr;
    harken::Engine::NativeBackingReturnPlan backing;
    std::array<harken::EnginePlayableMemberReference, harken::kMaxKnownScheduleLeaves> members{};
    std::optional<std::array<TimelineVoiceInstallResult, harken::kMaxKnownScheduleLeaves>> installed;
    std::array<harken::TransactionOccurrenceRef, harken::kMaxKnownScheduleLeaves> occurrences{};
    std::vector<harken::CommandRecord> preparedCommands;
    std::uint32_t count = 0;
    std::uint32_t commands = 0;
    bool published = false;
    bool publicationPrepared = false;
    bool cancellationDelegated = false;
    bool Cancel() noexcept;
    ~NativeScheduleTransitionPreparation();
};

bool CancelNativeScheduleTransition(NativeScheduleTransitionPreparation& native) noexcept;

void DelegateNativeScheduleTransitionCancellation(NativeScheduleTransitionPreparation& native) noexcept;

bool NativeScheduleTransitionCancellationComplete(const NativeScheduleTransitionPreparation& native) noexcept;

bool ReleaseImmediateActionPlay(
    harken::Engine& engine, harken::EngineActionPlayScratch* scratch,
    const ImmediateActionPlan* plan,
    ImmediateActionReleaseWait* wait) noexcept;

bool ReleaseImmediateActionPlay(
    harken::Engine& engine,
    harken::EngineActionPlayScratch* scratch) noexcept;

struct ScopedActionVariableReadCut {
    harken::VariableServiceV1& variables;
    harken::VariableReadCutRef ref{};
    bool borrowed = false;
    ~ScopedActionVariableReadCut() {
        if (!ref.Valid() || borrowed) return;
        const bool released = variables.ReleaseReadCut(ref);
        assert(released);
        (void)released;
    }
};

struct QueueRootPreparationContext {
    harken::Engine* engine;
    VnResult& result;
    VnEmitterHandle emitter;
    VnActionFiringHandle rootHandle;
    std::uint64_t admittedImmediateFrame;
    bool signalOnlyNoOverlap = false;
    bool directRoot = false;
    QueueActionInitialization action{};
};

harken::QueueInstanceToken QueuePreparationInstance(const harken::EngineActionPlayScratch& scratch) noexcept;

bool PrepareQueueConditionalWithOriginal(
    harken::Engine& engine, harken::EngineActionPlayScratch& scratch,
    harken::EnginePlayableServiceRow& row,
    const harken::ConditionalQueuePrepareRequest& request) noexcept;

// Borrow the actual entry issuer; preparation cores do not own its lifetime.
struct ScheduleQueuePreparation {
    harken::Engine* engine = nullptr;
    harken::EngineActionPlayScratch* attempt = nullptr;
    harken::EnginePlayableServiceRow* parent = nullptr;
    VnActionFiringHandle root = 0;
    std::uint64_t entryFrame = 0;
    VnResult* result = nullptr;
    bool* capacityRefused = nullptr;
    const harken::EngineActionPlayScratch* privateScheduleOwner = nullptr;
};

class QueuePreparationEntry {
public:
    explicit QueuePreparationEntry(ScheduleQueuePreparation& schedule) noexcept : schedule_(&schedule) {}
    explicit QueuePreparationEntry(ImmediateActionPlan& plan) noexcept : initial_(&plan) {}
    QueuePreparationEntry(harken::Engine& engine, harken::EngineActionPlayScratch& parent,
        const harken::EngineImmediateEntryAttempt& attempt, VnResult& result,
        bool& programCapacityRefused) noexcept : replacementEngine_(&engine), replacement_(&parent),
        replacementAttempt_(&attempt), replacementResult_(&result),
        replacementProgramCapacityRefused_(&programCapacityRefused) {}
    harken::Engine* EnginePtr() const noexcept { return schedule_ != nullptr ? schedule_->engine : initial_ != nullptr ? initial_->engine : replacementEngine_; }
    const harken::EngineActionPlayScratch* PrivateScheduleOwner() const noexcept {
        return schedule_ != nullptr ? schedule_->privateScheduleOwner : nullptr;
    }
    VnActionFiringHandle RootHandle() const noexcept {
        return schedule_ != nullptr ? schedule_->root : initial_ != nullptr ? initial_->rootHandle : replacementAttempt_->root;
    }
    std::uint64_t EntryFrame() const noexcept {
        return schedule_ != nullptr ? schedule_->entryFrame : initial_ != nullptr ? initial_->admittedImmediateFrame : replacement_->pendingVariableReplacementAnchorFrame;
    }
    VnResult& Result() noexcept { return schedule_ != nullptr ? *schedule_->result : initial_ != nullptr ? initial_->result : *replacementResult_; }
    void MarkProgramCapacityRefused() noexcept {
        if (schedule_ != nullptr) *schedule_->capacityRefused = true;
        else if (initial_ != nullptr) initial_->queueProgramCapacityRefused = true;
        else *replacementProgramCapacityRefused_ = true;
    }

    bool PrepareDecision(harken::EngineActionPlayScratch& scratch,
        harken::EnginePlayableServiceRow& row, std::uint16_t slices) noexcept;
    bool PrepareConditional(harken::EngineActionPlayScratch& scratch,
        harken::EnginePlayableServiceRow& row,
        const harken::ConditionalQueuePrepareRequest& request) noexcept {
        if (schedule_ != nullptr) return MatchesSchedule(scratch, row) && !row.queueTimingPending &&
            PrepareQueueConditionalWithOriginal(*EnginePtr(), scratch, row, request);
        if (initial_ != nullptr) return PrepareQueueConditionalWithOriginal(*EnginePtr(), scratch, row, request);
        auto* queue = ReplacementQueue(scratch, row);
        const auto token = QueuePreparationInstance(scratch);
        if (queue == nullptr || !row.queueTimingPending || token.slot != queue->prepared.Token().slot ||
            token.generation != queue->prepared.Token().generation) return false;
        return replacementEngine_->PrepareOriginalQueueConditional(token, request, &scratch.queueConditional);
    }
    bool ValidateCurrentComposite(const harken::EngineActionPlayScratch& scratch,
        const harken::EnginePlayableServiceRow& row, bool* sameOnset) noexcept;
    bool MatchesDirectDelayedCurrent(harken::EngineActionPlayScratch& scratch,
        const harken::EnginePlayableServiceRow& row) noexcept;
    bool ReleasePrefix(harken::EngineActionPlayScratch* scratch) noexcept {
        return ReleaseImmediateActionPlay(*EnginePtr(), scratch, initial_);
    }
    bool PrepareCurrent(harken::EngineActionPlayScratch& parent,
        harken::EngineFrontierQueueOwnerContext& queue, bool signalOnly) noexcept;
    bool PrepareAncestorWeights(const harken::EngineActionPlayScratch& scratch,
        const harken::EnginePlayableServiceRow& row, VnVoiceHandle render) noexcept;
private:
    harken::EngineFrontierQueueOwnerContext* ReplacementQueue(
        const harken::EngineActionPlayScratch& scratch, const harken::EnginePlayableServiceRow& row) noexcept;
    bool MatchesSchedule(const harken::EngineActionPlayScratch& scratch,
        const harken::EnginePlayableServiceRow& row) const noexcept {
        if (schedule_ == nullptr || schedule_->engine == nullptr || schedule_->attempt == nullptr ||
            !row.InvocationValid() || scratch.storage.generation == 0) return false;
        if (schedule_->parent == nullptr) {
            const auto& root = *schedule_->attempt;
            if (!root.directExecution || root.row == nullptr || !root.row->InvocationValid() ||
                row.invocation != root.row->invocation || row.invocationGeneration != root.row->invocationGeneration ||
                (!schedule_->engine->HasOriginalWorldNoPackPreparation(root.storage) &&
                 !(root.packLeaseOwned && root.storage.originalPackLease.Valid() &&
                   schedule_->engine->packComposition.ValidateLease(root.packLease) == VN_OK))) return false;
        } else if (!schedule_->parent->InvocationValid() || row.invocation != schedule_->parent->invocation ||
            row.invocationGeneration != schedule_->parent->invocationGeneration) return false;
        if (schedule_->attempt != &scratch) {
            if (!scratch.queueFutureExecution ||
                FindFrontierAttempt(*schedule_->engine, scratch.queueFutureParent) != schedule_->attempt) return false;
            const auto slot = schedule_->engine->actionPlayScratch.IndexOf(scratch);
            bool owned = false;
            for (std::uint32_t index = 0; index < schedule_->attempt->queueFutureAttemptCount; ++index) {
                const auto token = schedule_->attempt->storage.queueFutureAttempts[index];
                owned |= token.slot == slot && token.generation == scratch.storage.generation;
            }
            if (!owned) return false;
        }
        const auto* current = &row;
        for (std::uint32_t depth = 0; depth < harken::kSelectionPathNodeCapacity; ++depth) {
            if (current == schedule_->parent || (schedule_->parent == nullptr &&
                (current == schedule_->attempt->row || (schedule_->attempt->variableControlOuterRoot.Valid() &&
                 current->ownerInstance == schedule_->attempt->variableControlOuterRoot.Handle() &&
                 current->ownerEpoch == schedule_->attempt->variableControlOuterRoot.ScheduleEpoch())))) return true;
            current = schedule_->engine->ResolvePlayableService(current->parentService);
            if (current == nullptr) return false;
        }
        return false;
    }
    ScheduleQueuePreparation* schedule_ = nullptr;
    ImmediateActionPlan* initial_ = nullptr;
    harken::Engine* replacementEngine_ = nullptr;
    harken::EngineActionPlayScratch* replacement_ = nullptr;
    const harken::EngineImmediateEntryAttempt* replacementAttempt_ = nullptr;
    VnResult* replacementResult_ = nullptr;
    bool* replacementProgramCapacityRefused_ = nullptr;
};

bool ResolveImmediateQueueDirectSoundLeaf(
    harken::Engine& engine,
    const harken::EngineActionPlayScratch& scratch,
    const harken::EnginePlayableServiceRow& row,
    const harken::PlayableWorldViewV1& world,
    const harken::ContainerChildProgramViewV2& selected,
    bool actualChild,
    MaterializedScheduleLeaf& leaf) noexcept;

class PreparedImmediateQueueSuccessorSelection {
public:
    explicit PreparedImmediateQueueSuccessorSelection(harken::Engine& engine) noexcept
        : projection(engine), engine_(&engine) {}
    PreparedImmediateQueueSuccessorSelection(const PreparedImmediateQueueSuccessorSelection&) = delete;
    PreparedImmediateQueueSuccessorSelection& operator=(const PreparedImmediateQueueSuccessorSelection&) = delete;

    bool Resolve(harken::Engine& engine, harken::EngineActionPlayScratch* scratch,
        harken::EnginePlayableServiceRow& row,
        const harken::ContainerProgramViewV3& program,
        const harken::EffectiveQueueState& current,
        const harken::EffectiveQueueState& initialNext, bool actualChild, VnResult& result,
        const harken::EngineActionPlayScratch* privateScheduleOwner = nullptr) noexcept {
        if (&engine != engine_ || scratch == nullptr || scratch->row == nullptr ||
            selected != nullptr || preparation || !row.InvocationValid()) return false;
        packQueue = scratch->packLeaseOwned || scratch->packLeaseBorrowed;
        const bool useCurrent = row.Invocation().actionFiring != 0 ||
            row.queueWorldUsesCurrentAuthority;
        world =
            packQueue ? harken::PlayableWorldViewV1{}
                      : useCurrent ? engine.variables.CurrentPlayableWorld() : row.QueueWorld();
        queueWorldGeneration =
            packQueue ? scratch->packLease.compositeGeneration : world.generation;
        const auto authority = packQueue
            ? harken::PlayableExecutionAuthority::Pack(scratch->packPlaybackView)
            : useCurrent ? harken::PlayableExecutionAuthority::Current(world)
                : harken::PlayableExecutionAuthority::Frozen(world);

        next = initialNext;
        if (!projection.Resolve(world, packQueue ? &scratch->packPlaybackView : nullptr,
                queueWorldGeneration, row, program, row.QueueRandomSeed(), current, &next)) return false;
        nextState = next;
        const bool randomQueue =
            program.mode == harken::ContainerModeV1::RandomQueue;
        if (!ResolveSharedQueueFrontier(
                engine, program, row.QueueRandomSeed(), randomQueue, &nextState,
                &resetAfterNext, &afterNext, &selected, &afterNextStatus)) {
            return false;
        }
        successorHasContinuation =
            afterNextStatus == harken::QueueSequenceStepStatus::Successor;
        if (selected == nullptr ||
            !ResolveSharedContainerChild(
                authority, program, nextState.currentChildOrdinal, &selected)) {
            return false;
        }
        if (actualChild) scratch->variableControlNestedQueueSuccessorOrdinal = nextState.currentChildOrdinal;
        preparation = BorrowServicePreparation(engine);
        if (!preparation) {
            result = VN_BACKPRESSURE;
            return false;
        }
        const auto selectedKind = selected->playable.kind;
        const auto timingHintKind = selected->timingHint.kind;
        if (selectedKind == harken::PlayableKindV1::Sound &&
            (timingHintKind == harken::ChildTimingHintKindV2::InlineSound ||
             timingHintKind == harken::ChildTimingHintKindV2::Unknown)) {
            if (scratch->queueFutureCanonicalCurrent != nullptr) {
                const auto& canonical = *scratch->queueFutureCanonicalCurrent;
                const harken::PlayableProgramKey actual{harken::PlayableKindV1::Sound, selected->playable.stableId,
                    world.generation, selected->playable.expectedProgramSemanticFingerprint};
                if (!harken::SamePlayableProgramKey(actual, canonical.canonicalTargetProgram)) return false;
                const auto* canonicalService = engine.ResolvePlayableService(canonical.service);
                if (canonical.engine != &engine || canonicalService != &row ||
                    !canonicalService->QueueRuntimeViews().canonicalInitialQueueTargetVoice.Valid()) return false;
                capturedTarget = &canonicalService->QueueRuntimeViews().canonicalInitialQueueTargetVoice;
                materialized.leaves[0].leaf = selected->playable;
            } else if (!ResolveImmediateQueueDirectSoundLeaf(engine, *scratch, row, world,
                    *selected, actualChild, materialized.leaves[0])) return false;
            materialized.leafCount = 1;
            materialized.leaves[0].stableLeafOrdinal =
                selected->stableChildOrdinal;
            leafCount = 1;
        } else if (((selectedKind == harken::PlayableKindV1::Track ||
                     selectedKind == harken::PlayableKindV1::Segment) &&
                    timingHintKind ==
                        harken::ChildTimingHintKindV2::ScheduleReference) ||
                   (selectedKind == harken::PlayableKindV1::Container &&
                    timingHintKind == harken::ChildTimingHintKindV2::Unknown)) {
            std::uint64_t scheduleFingerprint = 0;
            const ScheduleMaterializeStatus status =
                packQueue
                    ? MaterializeContainerChildSchedule(
                          scratch->packPlaybackView, program,
                          selected->stableChildOrdinal,
                          engine.config.mixRate.SampleRate(),
                          engine.config.maxKnownScheduleLeaves,
                          harken::WorldCapacitySummaryV1{}
                              .maxTrackSegmentScheduleDepth,
                          &materialized)
                    : MaterializeContainerChildSchedule(
                          world, program, selected->stableChildOrdinal,
                          engine.config.mixRate.SampleRate(), &materialized);
            bool fingerprintOk = true;
            if (selectedKind == harken::PlayableKindV1::Track ||
                selectedKind == harken::PlayableKindV1::Segment) {
                fingerprintOk =
                    packQueue
                        ? ResolveScheduleFingerprint(scratch->packPlaybackView,
                                                     selected->playable,
                                                     &scheduleFingerprint)
                        : ResolveScheduleFingerprint(world, selected->playable,
                                                     &scheduleFingerprint);
                fingerprintOk = fingerprintOk &&
                    SameScheduleKey(selected->timingHint.payload.schedule,
                                    selected->playable, scheduleFingerprint);
            }
            dynamicSchedule = status == ScheduleMaterializeStatus::Dynamic;
            if (!fingerprintOk || (!dynamicSchedule &&
                ((status != ScheduleMaterializeStatus::Ok &&
                  status != ScheduleMaterializeStatus::ZeroWork) ||
                 (materialized.leafCount == 0 && !materialized.hasZeroWorkCompletion) ||
                 materialized.leafCount > harken::kMaxKnownScheduleLeaves))) return false;
            if (!dynamicSchedule) {
                if (actualChild && !PrefixNestedQueueSchedule(row, materialized)) return false;
                leafCount = materialized.leafCount;
            }
        } else {
            return false;
        }

        sourceContinuationShape = !dynamicSchedule && CanContinueSameProgramQueueSource(materialized);

        // Clip offsets remain relative to this successor's actual entry.
        // Prune before any voice/member/owner census or immutable capture.
        if (!dynamicSchedule) {
            const auto clipStatus = BoundScheduleToNaturalClip(engine, row,
                row.QueuePayload().queueCompletionFrame, materialized, privateScheduleOwner);
            if (clipStatus == harken::NaturalClipStartStatus::Invalid) return false;
            naturalClipEnded = clipStatus == harken::NaturalClipStartStatus::Ended;
            if (naturalClipEnded) {
                materialized.leafCount = 0;
                materialized.hasZeroWorkCompletion = false;
            }
            leafCount = materialized.leafCount;
        }

        scratch_ = scratch;
        row_ = &row;
        program_ = &program;
        service_ = PlayableServiceReference(row);
        root_ = row.rootInstance;
        invocation_ = row.invocation;
        queue_ = row.queueInstance;
        current_ = current;
        initialNext_ = initialNext;
        return true;
    }

    bool ValidateLeaves() const noexcept {
        if (!preparation || scratch_ == nullptr || row_ == nullptr || program_ == nullptr)
            return false;
        if (capturedTarget != nullptr) return capturedTarget->Valid();
        for (std::uint32_t index = 0; index < leafCount; ++index) {
            PreparedScheduleLeafStart leaf{};
            if (BuildLeaf(index, &leaf) != harken::PlayableStartStatus::Accepted) return false;
        }
        return true;
    }

    bool CaptureSources(VnResult& result) const noexcept {
        if (!preparation || scratch_ == nullptr || row_ == nullptr || program_ == nullptr)
            return false;
        if (!engine_->PrepareNativeVoiceSide(*scratch_, true, leafCount)) {
            result = VN_BACKPRESSURE;
            return false;
        }
        for (std::uint32_t index = 0; index < leafCount; ++index) {
            harken::EngineActionPlayScratch::NativeVoiceSide::CapturedInput* captured = nullptr;
            if (capturedTarget != nullptr) {
                if (!capturedTarget->Valid()) return false;
                auto input = capturedTarget->Input();
                auto facts = *input.facts;
                const auto& leaf = materialized.leaves[index];
                const auto duration = leaf.endOffsetFrames == UINT64_MAX ? UINT64_MAX :
                    leaf.endOffsetFrames - leaf.startOffsetFrames;
                facts.authoredDurationFrames = std::min(facts.authoredDurationFrames, duration);
                if (facts.authoredDurationFrames == input.facts->authoredDurationFrames) {
                    if (PrepareNativeVoiceCapture(*engine_, *scratch_, true, index, *capturedTarget,
                            &captured) != harken::PlayableStartStatus::Accepted) return false;
                } else {
                    // Preserve the canonical read/property snapshot; only the
                    // new private Source's authored boundary changes.
                    input.facts = &facts;
                    if (PrepareNativeVoiceCapture(*engine_, *scratch_, true, index, input,
                            &captured) != harken::PlayableStartStatus::Accepted) return false;
                }
            } else {
                PreparedScheduleLeafStart leaf{};
                if (BuildLeaf(index, &leaf) != harken::PlayableStartStatus::Accepted ||
                    PrepareNativeVoiceCapture(*engine_, *scratch_, true, index, leaf.voice, &captured) !=
                        harken::PlayableStartStatus::Accepted) return false;
            }
        }
        return true;
    }

    bool Matches(const harken::Engine& engine, harken::EngineActionPlayScratch* scratch,
        const harken::EnginePlayableServiceRow& row,
        const harken::ContainerProgramViewV3& program,
        const harken::EffectiveQueueState& current,
        const harken::EffectiveQueueState& initialNext) const noexcept {
        return &engine == engine_ && scratch == scratch_ && &row == row_ &&
            &program == program_ && preparation && selected != nullptr &&
            row.identity == service_.token && row.ownerInstance == service_.owner &&
            row.ownerEpoch == service_.epoch &&
            row.invocationGeneration == service_.invocationGeneration &&
            row.rootInstance == root_ && row.invocation == invocation_ &&
            row.queueInstance.slot == queue_.slot && row.queueInstance.generation == queue_.generation &&
            SameCanonicalQueueState(current, current_) &&
            SameCanonicalQueueState(initialNext, initialNext_);
    }

    bool RebindToFuture(harken::Engine& engine, harken::EngineActionPlayScratch& parent,
        harken::EngineActionPlayScratch& future, harken::EnginePlayableServiceRow& row,
        const harken::ContainerProgramViewV3& program,
        const harken::EffectiveQueueState& current,
        const harken::EffectiveQueueState& initialNext) noexcept {
        if (!Matches(engine, &parent, row, program, current, initialNext) ||
            parent.row != &row || future.row != &row ||
            future.queueFuturePreparedQueue != &parent.queueInstance ||
            engine.NativeBackingParentFor(future) != &parent ||
            capturedTarget != nullptr || future.queueFutureCanonicalCurrent != nullptr ||
            parent.queueSuccessorVoiceStartCount != 0 || future.queueSuccessorVoiceStartCount != 0)
            return false;
        // Retain the selected state and projection; only the Future's capture owner changes.
        if (selected->playable.kind == harken::PlayableKindV1::Sound) {
            if (leafCount != 1u || !ResolveImmediateQueueDirectSoundLeaf(engine, future, row,
                    world, *selected, true, materialized.leaves[0])) return false;
        } else if (!PrefixNestedQueueSchedule(row, materialized)) return false;
        future.variableControlNestedQueueSuccessorOrdinal = nextState.currentChildOrdinal;
        scratch_ = &future;
        return true;
    }

    bool naturalClipEnded = false;
    bool sourceContinuationShape = false;
    bool dynamicSchedule = false;
    PreparedQueueProjection projection;
    ServicePreparationLease preparation{};
    harken::PlayableWorldViewV1 world{};
    std::uint64_t queueWorldGeneration = 0;
    bool packQueue = false;
    harken::EffectiveQueueState next{};
    harken::EffectiveQueueState nextState{};
    harken::EffectiveQueueState afterNext{};
    harken::EffectiveQueueState resetAfterNext{};
    const harken::ContainerChildProgramViewV2* selected = nullptr;
    harken::QueueSequenceStepStatus afterNextStatus = harken::QueueSequenceStepStatus::Invalid;
    bool successorHasContinuation = false;
    MaterializedScheduleSet materialized{};
    std::uint32_t leafCount = 0;
    const harken::CapturedTimelineVoiceInstall* capturedTarget = nullptr;

private:
    harken::PlayableStartStatus BuildLeaf(std::uint32_t index,
        PreparedScheduleLeafStart* out) const noexcept {
        if (index >= leafCount || out == nullptr) return harken::PlayableStartStatus::InvalidInput;
        const auto status = packQueue
            ? BuildScheduleLeafStart(*engine_, scratch_->packPlaybackView, row_->root,
                materialized.leaves[index], scratch_->packLease, out, true)
            : BuildScheduleLeafStart(*engine_, world, row_->root, materialized.leaves[index], out, true);
        if (status != harken::PlayableStartStatus::Accepted) return status;
        out->voice.target.programSemanticFingerprint = program_->programSemanticFingerprint;
        out->voice.target.subjectId = out->leaf.stableId;
        out->voice.target.occurrenceOrdinal = out->occurrenceOrdinal;
        return status;
    }

    harken::Engine* engine_ = nullptr;
    harken::EngineActionPlayScratch* scratch_ = nullptr;
    harken::EnginePlayableServiceRow* row_ = nullptr;
    const harken::ContainerProgramViewV3* program_ = nullptr;
    harken::EnginePlayableServiceReference service_{};
    harken::PlayableInstanceHandle root_ = 0;
    harken::EnginePlayableStartRow* invocation_ = nullptr;
    harken::QueueInstanceToken queue_{};
    harken::EffectiveQueueState current_{};
    harken::EffectiveQueueState initialNext_{};
};

struct QueueFutureCurrentView {
    harken::DecisionToken decision{};
    harken::EngineFrontierQueueCurrentOwnerContext* canonical = nullptr;
    harken::OccurrenceToken occurrence{};
    harken::CompletionOwnerRef owner{};
    harken::CompositeCompletionOwnerToken composite{};
};

bool SameCanonicalQueueState(const harken::EffectiveQueueState& a,
    const harken::EffectiveQueueState& b) noexcept;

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

enum class SingleLeafTree { Prepare, Reuse, StaticQueuePath };

bool CanPublishNativeScheduleTransition(NativeScheduleTransitionPreparation& native) noexcept;

bool PublishNativeScheduleTransition(NativeScheduleTransitionPreparation& native) noexcept;

} // namespace harken_api

namespace harken {
TimelineArmOperationDisposition WithdrawOrdinarySelection(Engine& engine,
    const EngineOrdinaryChildHandoff& handoff, std::size_t first) noexcept;
} // namespace harken
