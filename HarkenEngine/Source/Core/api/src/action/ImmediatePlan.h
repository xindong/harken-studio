#pragma once

#include "../Engine.h"
#include "../HarkenApiInternal.h"
#include "../container/TraversalPlan.h"
#include "../playback/PreparationContracts.h"

namespace harken::music { struct SelectionHistory; }

namespace harken_api {

struct InitialMusicAudio;

struct ImmediateActionPlan {
    harken::MonitorRequestContext playbackRequest{};
    harken::MonitorEmitterOrigin emitterOrigin{};
    harken::Engine* engine = nullptr;
    const harken::PackComposition::PublishedView* pinnedPublished = nullptr;
    const harken::PackPartitionLease* postedActionLease = nullptr;
    harken::PackPartitionLease targetPackLease{};
    std::shared_ptr<const harken::PackMediaRange> hotLease;
    harken::ActionDeferredRecordToken coldEntry{};
    std::shared_ptr<InitialMusicAudio> initialMusic;
    std::shared_ptr<harken::music::SelectionHistory> musicHistory;
    std::vector<std::shared_ptr<const harken::PackMediaRange>> additionalHotLeases;
    VnEmitterHandle emitter = 0;
    std::uint64_t callerSeed = 0;
    harken::LogicCommitSequence postDrawSequence = 0;
    std::optional<std::int64_t> startPosition;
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
    std::uint32_t musicResetCount = 0;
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
    bool deferredPackLeaseRefused = false;
    VnActionFiringHandle rootHandle = 0;
    bool materializingDeferred = false;
    bool materializingSoundGroup = false;
    const harken::DeferredPlayInputs* deferredPlayInputs = nullptr;
    struct PendingStopTarget {
        std::uint32_t stopIndex;
        harken::ActionDeferredRecordToken play;
        std::uint32_t step;
        std::shared_ptr<const harken::DeferredPlayInputs> inputs{};
    };
    std::vector<PendingStopTarget> pendingStopTargets;
    std::vector<std::shared_ptr<const harken::DeferredSoundGroup>> soundGroups;
    std::shared_ptr<const std::vector<VnObjectId>> independentSounds;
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

    // Only a single deferred Play can borrow its record's lease. A deferred
    // PostAction transfers that lease to the child firing. For grouped Sounds the
    // record keeps its own pin. Each play in either case acquires its own lease
    // through the captured firing's exact resource closure.
    bool BorrowsDeferredPlayLease() const noexcept {
        return materializingDeferred && deferredParentFiring == 0 && !materializingSoundGroup;
    }

    VnResult AcquirePackLease(VnObjectId target, harken::PackLeaseSlice slice,
        harken::PackIdentityLookup* lookup, harken::EngineOriginalPackIdentityLease* original,
        const harken::PackPartitionLease& caller) noexcept;
};

enum class ImmediateActionReleaseWait : std::uint8_t {
    None, OriginalQueueSuccessor, OriginalPackStorage, DeferredContainerCleanup
};

bool ReleaseImmediateActionPlay(
    harken::Engine& engine, harken::EngineActionPlayScratch* scratch,
    const ImmediateActionPlan* plan,
    ImmediateActionReleaseWait* wait = nullptr) noexcept;

bool ReleaseImmediateActionPlayableLease(
    harken::Engine& engine, harken::EngineActionPlayScratch* scratch,
    bool releasePackLease) noexcept;

bool ReleaseImmediateActionPlayableLease(
    harken::Engine& engine, harken::EngineActionPlayScratch* scratch,
    const ImmediateActionPlan* plan) noexcept;

bool ReleaseImmediateActionPlayableLease(
    harken::Engine& engine,
    harken::EngineActionPlayScratch* scratch) noexcept;

struct ContainerPreparationContext;

bool PrepareVariableInitialNativeForest(ContainerPreparationContext&,
    harken::EngineActionPlayScratch&) noexcept;

bool PrepareVariableScheduleBranches(ContainerPreparationContext&,
    harken::EngineActionPlayScratch&, const harken::ContainerProgramViewV3&,
    std::span<const std::uint8_t>, std::span<const std::uint32_t>,
    std::uint64_t, std::uint64_t, harken::VariablePlaybackOrder, bool) noexcept;

bool BindVariableScheduleMembers(harken::Engine&, harken::EngineActionPlayScratch&) noexcept;

bool PrepareOriginalSingleNonVariableOwners(harken::Engine&, harken::EngineActionPlayScratch&, harken::LogicCommitSequence) noexcept;

} // namespace harken_api
