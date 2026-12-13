#pragma once

#include "../Engine.h"
#include "../HarkenApiInternal.h"
#include "../PlayableRuntime.h"
#include "../playback/ChildHandoff.h"

namespace harken_api {

VnRuntimeFaultCategory RuntimeFaultForReserveRefusal(harken::ReserveRefusal refusal) noexcept;

struct ImmediateActionPlan;

bool PrepareSharedPlayablePath(
    harken::Engine& engine, harken::PlayableTreeExecutor& executor,
    harken::PlayableInstanceHandle rootInstance,
    std::uint64_t rootScheduleEpoch,
    const std::array<harken::PlayableRefV1,
                     harken::kSelectionPathNodeCapacity>& containers,
    const std::array<const harken::ContainerProgramViewV3*,
                     harken::kSelectionPathNodeCapacity>& programs,
    const std::array<harken::PlayableKind,
                     harken::kSelectionPathNodeCapacity>& childKinds,
    const std::array<std::uint32_t,
                     harken::kSelectionPathNodeCapacity>& loopLimits,
    std::uint32_t containerCount,
    const std::array<harken::MonitorContentIdentity,
                     harken::kSelectionPathNodeCapacity>& childIdentities) noexcept;

harken::SelectionMemoryStatusV1 PrepareSharedSelectionPlay(
    harken::Engine& engine, const harken::SelectionMemoryKeyV1& key,
    const harken::ContainerProgramViewV3* program,
    std::uint64_t worldSemanticFingerprint, VnObjectId rootStableId,
    std::uint64_t callerSeed, std::uint64_t acceptedPostOrdinal,
    std::uint32_t pathCount, const harken::SelectionPathNodeV1* path,
    std::uint32_t occurrenceOrdinal, std::uint64_t ticket,
    std::uint32_t eventIndex, std::uint64_t executeFrame,
    harken::PreparedSelectionPlayV1* prepared,
    std::uint32_t* selectedChildOrdinal,
    std::uint32_t loopIteration = 0,
    const harken::EngineSelectionPreparation& preparation = {},
    std::uint32_t operationIndex = 0) noexcept;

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

using harken::PackedMonitorEffectHandle;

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

bool CaptureInheritedNaturalClipDeadline(
    harken::Engine& engine, const harken::EnginePlayableServiceRow* service,
    harken::PlayableInstanceHandle instance, harken::EngineNaturalClipDeadline* out,
    const harken::EngineActionPlayScratch* privateScheduleOwner = nullptr) noexcept;

bool CancelPreparedAuthoredStop(
    harken::Engine& engine, harken::EnginePreparedAuthoredStop& prepared) noexcept;

bool CommitPreparedAuthoredStop(
    harken::Engine& engine, harken::EnginePreparedAuthoredStop& prepared,
    harken::LogicCommitSequence sequence) noexcept;

bool RollbackCommittedTimelineVoiceStart(
    harken::Engine& engine,
    harken::EnginePreparedTimelineVoiceStart* prepared,
    const harken::UnpublishedGroupArmCancellationProof* jointCancellation = nullptr) noexcept;

bool ValidatePreparedSelectionOwner(void* opaque) noexcept;

bool CommitPreparedSelectionOwner(void* opaque,
                                  std::uint64_t ticket) noexcept;

bool CancelPreparedSelectionOwner(void* opaque) noexcept;

harken::MonitorContentIdentity MonitorContentFor(
    const harken::PlayableWorldViewV1& view, const harken::PlayableRefV1& content) noexcept;

harken::MonitorContentIdentity MonitorContentFor(
    const harken::PackPlaybackView& view, const harken::PlayableRefV1& content) noexcept;

void ObservePreparedContent(harken::Engine& engine,
    harken::PlayableTreeExecutor& tree, harken::PlayableInstanceHandle instance,
    const harken::MonitorContentIdentity& identity) noexcept;

void ObservePreparedContent(harken::Engine& engine,
    const harken::PreparedPlayableInstance& instance,
    const harken::MonitorContentIdentity& identity) noexcept;

template <typename AuthorityView, typename LoopLimitFn>
bool PrepareSharedPlayableFrontier(
    harken::Engine& engine, harken::PlayableTreeExecutor& executor,
    const harken::PlayableExecutionAuthority& authority,
    const AuthorityView& view, harken::PlayableRefV1 root,
    const std::uint32_t* selectedOrdinals, std::uint32_t selectedCount,
    harken::PlayableInstanceHandle rootInstance,
    std::uint64_t rootScheduleEpoch, LoopLimitFn&& loopLimitFor,
    std::uint32_t* outContainerCount = nullptr,
    harken::PlayableKind* outLastChildKind = nullptr) noexcept {
    if (rootInstance == 0 || rootScheduleEpoch == 0 ||
        selectedCount > harken::kSelectionPathNodeCapacity ||
        (selectedCount != 0 && selectedOrdinals == nullptr)) {
        return false;
    }
    std::array<harken::PlayableRefV1,
               harken::kSelectionPathNodeCapacity> containers{};
    std::array<const harken::ContainerProgramViewV3*,
               harken::kSelectionPathNodeCapacity> programs{};
    std::array<harken::PlayableKind,
               harken::kSelectionPathNodeCapacity> childKinds{};
    std::array<std::uint32_t,
               harken::kSelectionPathNodeCapacity> loopLimits{};
    std::array<harken::MonitorContentIdentity, harken::kSelectionPathNodeCapacity> childIdentities{};
    std::uint32_t containerCount = 0;
    harken::PlayableRefV1 current = root;
    for (std::uint32_t index = 0;
         index < selectedCount &&
         current.kind == harken::PlayableKindV1::Container; ++index) {
        if (containerCount >= containers.size()) return false;
        const harken::ContainerProgramViewV3* program = nullptr;
        const harken::ContainerChildProgramViewV2* child = nullptr;
        harken::PlayableRefV1 canonicalParent{};
        harken::PlayableRefV1 canonicalChild{};
        if (!ResolveSharedContainerChild(
                authority, view, current, selectedOrdinals[index], &program,
                &child, &canonicalParent, &canonicalChild) ||
            program == nullptr || child == nullptr) {
            return false;
        }
        if (child->playable.kind != harken::PlayableKindV1::Container &&
            child->playable.kind != harken::PlayableKindV1::Track &&
            child->playable.kind != harken::PlayableKindV1::Segment &&
            child->playable.kind != harken::PlayableKindV1::Sound) {
            return false;
        }
        containers[containerCount] = canonicalParent;
        childIdentities[containerCount] = MonitorContentFor(view, canonicalChild);
        programs[containerCount] = program;
        childKinds[containerCount] =
            child->playable.kind == harken::PlayableKindV1::Container
                ? harken::PlayableKind::Container
                : child->playable.kind == harken::PlayableKindV1::Track
                    ? harken::PlayableKind::Track
                    : child->playable.kind == harken::PlayableKindV1::Segment
                        ? harken::PlayableKind::Segment
                        : harken::PlayableKind::Sound;
        loopLimits[containerCount] =
            static_cast<std::uint32_t>(loopLimitFor(canonicalParent.stableId));
        if (outLastChildKind != nullptr) {
            *outLastChildKind = childKinds[containerCount];
        }
        ++containerCount;
        current = canonicalChild;
    }
    if (outContainerCount != nullptr) *outContainerCount = containerCount;
    ObservePreparedContent(engine, executor, rootInstance, MonitorContentFor(view, root));
    if (containerCount == 0) return true;
    return PrepareSharedPlayablePath(
        engine, executor, rootInstance, rootScheduleEpoch, containers,
        programs, childKinds, loopLimits, containerCount, childIdentities);
}

enum class ContainerTraversalMode : std::uint8_t {
    Selection,
    Queue,
    VariableControl,
};

enum class ContainerTraversalOwnership : std::uint8_t {
    DirectDelta,
    PreparedToken,
};

enum class ContainerTraversalStatus : std::uint8_t {
    Ok,
    UnknownProgram,
    UnsupportedMode,
    EmitterRequired,
    InvalidMemoryScope,
    SelectionFailed,
    ChildResolutionFailed,
};

struct ContainerTraversalRequest {
    std::uint64_t worldGeneration = 0;
    std::uint64_t worldSemanticFingerprint = 0;
    VnObjectId rootStableId{};
    VnEmitterHandle emitter = 0;
    std::uint64_t callerSeed = 0;
    std::uint64_t acceptedPostOrdinal = 0;
    std::uint32_t pathCount = 0;
    const harken::SelectionPathNodeV1* path = nullptr;
    std::uint32_t occurrenceOrdinal = 0;
    std::uint64_t ticket = 0;
    std::uint32_t eventIndex = 0;
    std::uint64_t executeFrame = 0;
    std::uint32_t loopIteration = 0;
    ContainerTraversalOwnership ownership =
        ContainerTraversalOwnership::DirectDelta;
    harken::SelectionDeltaRefV1* delta = nullptr;
    harken::PreparedSelectionPlayV1* prepared = nullptr;
    harken::EngineSelectionPreparation preparation{};
    std::uint32_t* materializedOrdinal = nullptr;
    std::uint32_t operationIndex = 0;
};

struct ContainerTraversalStep {
    ContainerTraversalMode mode = ContainerTraversalMode::Selection;
    ContainerTraversalStatus status = ContainerTraversalStatus::UnknownProgram;
    harken::SelectionMemoryStatusV1 selectionStatus =
        harken::SelectionMemoryStatusV1::InvalidInput;
    const harken::ContainerProgramViewV3* program = nullptr;
    const harken::ContainerChildProgramViewV2* child = nullptr;
    harken::PlayableRefV1 canonicalParent{};
    harken::PlayableRefV1 canonicalChild{};
    harken::SelectionPathNodeV1 pathNode{};
    std::uint32_t selectedChildOrdinal = 0;
};

harken::SelectionPathNodeV1 MakeContainerSelectionPathNode(
    VnObjectId containerStableId,
    std::uint32_t childOrdinal) noexcept;

enum class ContainerTraversalDirective : std::uint8_t {
    Advance,
    Stop,
    Fail,
};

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

QueueRootPlanStatus PrepareSharedQueueRootPlan(
    harken::Engine& engine, const harken::ContainerProgramViewV3& program,
    const QueueRootPlanRequest& request, QueueRootPlan* out) noexcept;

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

template <typename AuthorityView>
bool ResolveSharedContainerStep(
    const harken::PlayableExecutionAuthority& authority,
    const AuthorityView& view, const harken::PlayableRefV1& parent,
    std::uint32_t childOrdinal,
    const harken::ContainerProgramViewV3** programOut,
    const harken::ContainerChildProgramViewV2** childOut,
    harken::PlayableRefV1* canonicalParent,
    harken::PlayableRefV1* canonicalChild) noexcept {
    return ResolveSharedContainerChild(
        authority, view, parent, childOrdinal, programOut, childOut,
        canonicalParent, canonicalChild);
}

bool ResolveSharedContainerChild(
    const harken::PlayableExecutionAuthority& authority,
    const harken::ContainerProgramViewV3& program, std::uint32_t childOrdinal,
    const harken::ContainerChildProgramViewV2** childOut,
    harken::PlayableRefV1* canonicalChild = nullptr) noexcept;

harken::EngineActionPlayScratch* FindFrontierAttempt(harken::Engine& engine,
    harken::EngineFrontierAttemptToken token) noexcept;

bool ValidatePreparedAuthorityOwner(void* opaque) noexcept;

bool CommitPreparedAuthorityOwner(void* opaque, std::uint64_t) noexcept;

bool CancelPreparedAuthorityOwner(void* opaque) noexcept;

bool SameCanonicalQueueState(const harken::EffectiveQueueState& a,
    const harken::EffectiveQueueState& b) noexcept;

harken::EngineActionPlayScratch* FindFrontierAttempt(harken::Engine& engine,
    harken::EngineFrontierAttemptToken token) noexcept;

bool ValidateFrontierQueueCurrentOwner(void* opaque) noexcept;

bool CommitFrontierQueueCurrentOwner(void* opaque, std::uint64_t ticket) noexcept;

bool CancelFrontierQueueBindings(void* opaque) noexcept;

bool ValidateFrontierQueueBindings(void* opaque) noexcept;

bool CommitFrontierQueueBindings(void* opaque, std::uint64_t) noexcept;

bool CancelFrontierQueueCurrentOwner(void* opaque) noexcept;

bool HasMusicScheduleAncestor(harken::Engine& engine, const harken::EnginePlayableServiceRow& row) noexcept;

enum class NativeEntryRetentionStatus : std::uint8_t { Ready, Waiting, Failed };

bool IsInitialQueueRootForest(harken::Engine&, const harken::EngineActionPlayScratch&) noexcept;

bool CollectVariableScheduleInitialArms(harken::Engine& engine,
    harken::EngineActionPlayScratch& parent) noexcept;

using InitialSourceAdmission = harken::EngineActionPlayScratch::InitialSourceAdmission;

harken::EnginePlayableServiceReference PlayableServiceReference(
    const harken::EnginePlayableServiceRow&) noexcept;

bool FreezeInitialQueuePrograms(harken::Engine&, harken::EnginePlayableServiceRow&) noexcept;

InitialSourceAdmission* FindInitialSourceAdmission(
    harken::EngineActionPlayScratch& scratch,
    const harken::EnginePlayableServiceReference& service) noexcept;

bool IsInitialQueueRootForest(harken::Engine& engine,
    const harken::EngineActionPlayScratch& root) noexcept;

harken::EngineActionPlayScratch* ScheduleSourceNativeForestOwner(harken::Engine& engine,
    const harken::EngineActionPlayScratch& scratch) noexcept;

harken::EngineActionPlayScratch* ResolveInitialNativeQueueForest(harken::Engine& engine,
    const harken::EngineActionPlayScratch& scratch) noexcept;

bool ReserveInitialSourceAdmission(harken::Engine& engine,
    harken::EngineActionPlayScratch& scratch, harken::EnginePlayableServiceRow& service,
    std::uint64_t entryFrame,
    InitialSourceAdmission::Kind kind = InitialSourceAdmission::Kind::QueueEntry) noexcept;

harken::EngineActionPlayScratch* InitialNativePlacementOwner(harken::Engine& engine,
    const harken::EngineActionPlayScratch& scratch) noexcept;

bool ResolveInitialSourceAdmission(harken::Engine& engine,
    harken::EngineActionPlayScratch& scratch, harken::EnginePlayableServiceRow& resource,
    harken::ParentAudioGroupRef* group, std::uint16_t* member, bool* routed) noexcept;

bool ValidatePreparedDirectSelectionOwner(void* opaque) noexcept;

bool CommitPreparedDirectSelectionOwner(void* opaque, std::uint64_t) noexcept;

bool CancelPreparedDirectSelectionOwner(void* opaque) noexcept;

bool ResolveInitialSourceAdmission(harken::Engine&, harken::EngineActionPlayScratch&,
    harken::EnginePlayableServiceRow&, harken::ParentAudioGroupRef*, std::uint16_t*, bool*) noexcept;

template <typename Context>
bool RegisterFrontierPreparedOwner(harken::EngineActionPlayScratch& scratch, Context* context,
    harken::PlayableTreeExecutor::OwnerValidateFn validate,
    harken::PlayableTreeExecutor::OwnerCommitFn commit,
    harken::PlayableTreeExecutor::OwnerCancelFn cancel) noexcept {
    using Scratch = harken::EngineActionPlayScratch;
    using Kind = harken::FrontierOwnerKind;
    using Commit = harken::FrontierOwnerCommitPhase;
    using Cancel = harken::FrontierOwnerCancelPhase;
    Kind kind{};
    Commit commitPhase{};
    Cancel cancelPhase{};
    if constexpr (std::is_same_v<Context, harken::EngineFrontierServiceOwnerContext>) {
        kind = Kind::Service; commitPhase = Commit::Mode; cancelPhase = Cancel::Mode;
    } else if constexpr (std::is_same_v<Context, harken::EngineFrontierQueueCurrentOwnerContext>) {
        kind = Kind::Occurrence; commitPhase = Commit::Completion; cancelPhase = Cancel::Completion;
    } else if constexpr (std::is_same_v<Context, harken::EngineFrontierQueueInitialDecisionContext>) {
        kind = Kind::Decision; commitPhase = Commit::Resource; cancelPhase = Cancel::InitialDecision;
    } else if constexpr (std::is_same_v<Context, harken::EngineFrontierQueueEntryDecisionOwnerContext>) {
        kind = Kind::Decision; commitPhase = Commit::Resource; cancelPhase = Cancel::Exposure;
    } else if constexpr (std::is_same_v<Context, harken::EngineFrontierQueueBindingOwnerContext>) {
        kind = Kind::Timeline; commitPhase = Commit::Resource; cancelPhase = Cancel::Exposure;
    } else if constexpr (std::is_same_v<Context, harken::EngineFrontierQueueOwnerContext>) {
        kind = Kind::Mode; commitPhase = Commit::Mode; cancelPhase = Cancel::Mode;
    } else if constexpr (std::is_same_v<Context, Scratch::PreparedSelectionOwnerContext>) {
        kind = Kind::Selection; commitPhase = Commit::Selection; cancelPhase = Cancel::Selection;
    } else if constexpr (std::is_same_v<Context, Scratch::PreparedPendingSelectionOwnerContext>) {
        kind = Kind::Selection; commitPhase = Commit::Selection; cancelPhase = Cancel::Selection;
    } else if constexpr (std::is_same_v<Context, Scratch::PreparedDirectSelectionOwnerContext>) {
        kind = Kind::Selection; commitPhase = Commit::Selection; cancelPhase = Cancel::Selection;
    } else if constexpr (std::is_same_v<Context, Scratch::PreparedDecisionOwnerContext>) {
        kind = Kind::Decision; commitPhase = Commit::Decision; cancelPhase = Cancel::Mode;
    } else if constexpr (std::is_same_v<Context, Scratch::PreparedOccurrenceOwnerContext>) {
        kind = Kind::Occurrence; commitPhase = Commit::Completion; cancelPhase = Cancel::Completion;
    } else if constexpr (std::is_same_v<Context, Scratch::PreparedCompositeOwnerContext>) {
        kind = Kind::Composite; commitPhase = Commit::Completion; cancelPhase = Cancel::Completion;
    } else if constexpr (std::is_same_v<Context, Scratch::PreparedTimelineVoiceOwnerContext>) {
        kind = Kind::Voice; commitPhase = Commit::Voice; cancelPhase = Cancel::Voice;
    } else if constexpr (std::is_same_v<Context, Scratch::PreparedActionResourceOwnerContext>) {
        kind = Kind::Timeline; commitPhase = Commit::Resource; cancelPhase = Cancel::Exposure;
    } else if constexpr (std::is_same_v<Context, Scratch::PreparedVariableControlExposureOwnerContext>) {
        kind = Kind::Group; commitPhase = Commit::Resource; cancelPhase = Cancel::FrontierBinding;
    } else if constexpr (std::is_same_v<Context, Scratch::PreparedDirectExposureOwnerContext>) {
        kind = Kind::Timeline; commitPhase = Commit::Resource; cancelPhase = Cancel::Exposure;
    } else if constexpr (std::is_same_v<Context, harken::EngineQueueFutureAttemptOwnerContext> ||
                         std::is_same_v<Context, harken::EngineScheduleChildAttemptOwnerContext>) {
        kind = Kind::Timeline; commitPhase = Commit::Resource; cancelPhase = Cancel::Exposure;
    } else {
        static_assert(std::is_same_v<Context, Scratch::PreparedQueueInstanceOwnerContext> ||
            std::is_same_v<Context, Scratch::PreparedVariableControlOwnerContext>);
        kind = Kind::Mode; commitPhase = Commit::Mode; cancelPhase = Cancel::Mode;
    }
    auto& storage = scratch.storage;
    auto& ledger = storage.ownerLedger;
    // Prepare only the next actual owner for lightweight attempts. Ledger
    // entries do not own the stable callback contexts and are not borrowed.
    if (!ledger.PrepareNextOwner(storage.generation)) return false;
    if (!scratch.frontierOwnerBatchRegistered) {
        if (!scratch.playableTreeExecutor.EnablePreparedOwnerRollbackRetention() ||
            !scratch.playableTreeExecutor.AdoptPreparedOwnerToken(&storage.ownerBatch,
                harken::EngineFrontierOwnerBatch::Validate,
                harken::EngineFrontierOwnerBatch::Commit,
                harken::EngineFrontierOwnerBatch::Cancel)) return false;
        scratch.frontierOwnerBatchRegistered = true;
        scratch.authorityOwnerContext.dependencies = &ledger;
    }
    const harken::FrontierOwnerRef identity = [&]() noexcept {
        if constexpr (std::is_same_v<Context, harken::EngineQueueFutureAttemptOwnerContext> ||
                      std::is_same_v<Context, harken::EngineScheduleChildAttemptOwnerContext>) {
            return harken::FrontierOwnerRef{kind, context->child.slot,
                                           context->child.generation};
        }
        return harken::FrontierOwnerRef{kind, ledger.NextContextSlot(kind),
                                       storage.generation};
    }();
    return ledger.Add(storage.generation, identity, context,
        commitPhase, cancelPhase, validate, commit, cancel);
}

harken::EngineActionPlayScratch* ResolveSelectionProducer(harken::Engine& engine,
    harken::EngineActionPlayScratch& scratch) noexcept;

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

class AdmittedCommandWriter;

struct PreparedFilterSection {
    bool enabled = false;
    float cutoffHz = 0.0f;
    harken::BiquadCoeffs coeffs{};
};

bool AdmitCommandBatch(const harken::Engine& engine, std::uint32_t count);

bool AtomicBatchFitsCapacities(const harken::Engine& engine,
                               std::uint32_t count);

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

VnResult TimelineVoiceStartCommandBudget(
    const harken::TimelineVoiceInstallInput& input, std::uint32_t* out) noexcept;

VnResult TimelineVoiceStartCommandBudget(
    const harken::TimelineVoiceInstallDesc& install, std::uint32_t* out) noexcept;

bool InitialSourceInputEligible(const harken::TimelineVoiceInstallInput& input) noexcept;

harken::KnownCompletionFactsV1 CompletionFactsForVoice(
    const harken::Engine& engine, const harken::TimelineVoiceInstallInput& input,
    const harken::PCMView& media) noexcept;

VnResult PreflightTimelineVoiceStart(
    const harken::Engine& engine,
    const harken::TimelineVoiceInstallInput& input) noexcept;

VnResult PreflightTimelineVoiceStart(
    const harken::Engine& engine,
    const harken::TimelineVoiceInstallDesc& install) noexcept;

bool AddVariableControlChildWeight(harken::EnginePlayableServiceRow& row,
    std::uint32_t ordinal, float gain, const harken::ContainerProgramViewV3& program,
    std::uint64_t onset, harken::BankVersionToken bank) noexcept;

bool CaptureVariableBranchWeight(const harken::EnginePlayableServiceRow& parent,
    const harken::EnginePlayableServiceRow& branch, harken::WeightSegmentV1* weight,
    const harken::EngineActionPlayScratch* privateOwner = nullptr) noexcept;

enum class TimelineVoiceInstallPublication : std::uint8_t {
    Default,
    OnInstallation
};

TimelineVoiceInstallResult InstallTimelineVoiceStart(
    harken::Engine& engine, const harken::TimelineVoiceInstallInput& input,
    harken::ProgramGeneration programGeneration, std::uint64_t startFrame,
    harken::PlayableInstanceHandle parentInstance,
    harken::PlayableInstanceHandle playableRoot,
    const harken::OccurrenceToken* progressOccurrence,
    const harken::PlayableProgramKey* completionProgram,
    harken::ParentAudioGroupRef parentGroup = {},
    std::uint16_t groupMemberIndex = UINT16_MAX,
    const harken::WeightSegmentV1* variableWeight = nullptr,
    harken::EnginePreparedTimelineVoiceStart* preparedOut = nullptr,
    harken::EnginePreparedTimelineVoiceStart* committedOut = nullptr,
    harken::EnginePlayableServiceRow* resourceService = nullptr,
    const harken::EnginePlayableServiceRow* variableWeightService = nullptr,
    bool pendingImmediateStart = false,
    bool retainOriginalSingleSource = false,
    bool retainOriginalQueueSource = false,
    bool deferInheritedStop = false,
    harken::VariableReadCutRef* initialVariableCut = nullptr,
    harken::VariablePlaybackOrder initialVariableOrder = {},
    bool shareInitialVariableCut = false,
    std::uint64_t initialVariableAuthoredOffset = 0,
    const harken::MonitorControlCause* selectionCause = nullptr,
    TimelineVoiceInstallPublication publication = TimelineVoiceInstallPublication::Default,
    const harken::EnginePlayableServiceRow* directSoundPreparationOwner = nullptr,
    const harken::EngineActionPlayScratch* privateScheduleOwner = nullptr,
    harken::EngineScheduleCohortSource* fixedGroupSource = nullptr,
    const harken::EngineActionPlayScratch* pendingNativeOwner = nullptr);

TimelineVoiceInstallResult InstallTimelineVoiceStart(
    harken::Engine& engine, const harken::TimelineVoiceInstallDesc& install,
    harken::ProgramGeneration programGeneration, std::uint64_t startFrame,
    harken::PlayableInstanceHandle parentInstance,
    harken::PlayableInstanceHandle playableRoot,
    const harken::OccurrenceToken* progressOccurrence,
    const harken::PlayableProgramKey* completionProgram,
    harken::ParentAudioGroupRef parentGroup = {},
    std::uint16_t groupMemberIndex = UINT16_MAX,
    const harken::WeightSegmentV1* variableWeight = nullptr,
    harken::EnginePreparedTimelineVoiceStart* preparedOut = nullptr,
    harken::EnginePreparedTimelineVoiceStart* committedOut = nullptr,
    harken::EnginePlayableServiceRow* resourceService = nullptr,
    const harken::EnginePlayableServiceRow* variableWeightService = nullptr,
    bool pendingImmediateStart = false,
    bool retainOriginalSingleSource = false,
    bool retainOriginalQueueSource = false,
    bool deferInheritedStop = false,
    harken::VariableReadCutRef* initialVariableCut = nullptr,
    harken::VariablePlaybackOrder initialVariableOrder = {},
    bool shareInitialVariableCut = false,
    std::uint64_t initialVariableAuthoredOffset = 0,
    const harken::MonitorControlCause* selectionCause = nullptr,
    TimelineVoiceInstallPublication publication = TimelineVoiceInstallPublication::Default,
    const harken::EngineActionPlayScratch* privateScheduleOwner = nullptr);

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

enum class QueueCancellationLeaseStatus : std::uint8_t {
    Clear,
    Deferred,
    Failed,
};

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

bool PreparePlayableServiceRow(
    harken::Engine& engine, harken::EnginePlayableServiceRow& row,
    harken::PlayableInstanceHandle owner, std::uint64_t epoch,
    harken::EnginePlayableStartRow* invocationOwner = nullptr,
    harken::EngineActionPlayScratch::PreparedVariableControlOwnerContext* originalContext = nullptr,
    harken::EngineActionPlayStorage* preparingStorage = nullptr,
    const harken::EnginePlayableServiceRow* preparingParent = nullptr,
    bool requireFeatureArrays = true) noexcept;

harken::PlayableRootMetadata PreparedServiceMetadata(harken::PlayableRootMetadata metadata,
    const harken::EnginePlayableServiceRow* parent) noexcept;

harken::EnginePlayableServiceReference PlayableServiceReference(
    const harken::EnginePlayableServiceRow& row) noexcept;

harken::EnginePlayableServiceRow* PrepareFrontierPathService(
    harken::Engine& engine, harken::EngineActionPlayScratch& scratch,
    harken::EnginePlayableServiceRow& parent, harken::PlayableInstanceHandle owner,
    std::uint64_t epoch, const harken::ContainerProgramViewV3& program) noexcept;

void SetPendingImmediateEntryWork(harken::Engine& engine,
    const harken::EnginePlayableServiceRow& row, bool pending) noexcept;

void SetQueueTimingPending(harken::Engine& engine, harken::EnginePlayableServiceRow& row, bool pending) noexcept;

bool PrepareFrontierQueueMode(harken::Engine& engine, harken::EngineActionPlayScratch& scratch,
    harken::EnginePlayableServiceRow& service, const harken::ContainerProgramViewV3& program,
    const harken::EffectiveQueueState& initial, const harken::EffectiveQueueState& resetInitial,
    const harken::EffectiveQueueState& next,
    const harken::RandomQueueSeedContext& seed, bool hasSuccessor,
    QueueActionInitialization action = {}) noexcept;

template <typename... PreparedRanges>
harken::EnginePlayableServiceRow* ResolvePreparedResourceService(
    harken::Engine& engine, harken::EnginePlayableServiceRow& parent,
    harken::PlayableInstanceHandle leaf, const PreparedRanges&... preparedRanges) noexcept {
    for (std::uint32_t depth = 0; leaf != 0 && depth < engine.playableInstances.Capacity(); ++depth) {
        const auto live = engine.playableInstances.Classify(leaf);
        auto epoch = live.scheduleEpoch;
        auto next = live.parent;
        const auto findPrepared = [&](const auto& prepared) {
            const auto found = std::find_if(prepared.begin(), prepared.end(), [leaf](const auto& candidate) {
                return candidate.Valid() && candidate.Handle() == leaf;
            });
            if (found != prepared.end()) {
                next = found->Parent();
                epoch = found->ScheduleEpoch();
            }
        };
        (findPrepared(preparedRanges), ...);
        const auto service = std::find_if(engine.playableServices.begin(), engine.playableServices.end(),
            [leaf](const auto& candidate) {
                return candidate.ownerInstance == leaf && candidate.partition.Valid();
            });
        if (service != engine.playableServices.end()) {
            auto* resolved = engine.ResolvePlayableService(service->identity, leaf, epoch);
            return resolved != nullptr && &resolved->Invocation() == &parent.Invocation() ? resolved : nullptr;
        }
        leaf = next;
    }
    return nullptr;
}

bool PreparePlayableMemberStorage(
    harken::Engine& engine, harken::EnginePlayableServiceRow& owner,
    std::size_t logicalSlot, harken::PlayableInstanceHandle leaf,
    std::uint64_t epoch, std::size_t* physicalSlot,
    harken::EnginePlayableMemberReference* privateReference = nullptr,
    bool memberOnly = false) noexcept;

PlayableStorageBases StorageBasesForRow(
    const harken::Engine& engine,
    const harken::EnginePlayableServiceRow& row) noexcept;

bool FreezeInitialQueuePrograms(harken::Engine& engine, harken::EnginePlayableServiceRow& row) noexcept;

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

PlayableStartResetResult ResetPlayableStartRow(
    harken::Engine& engine, harken::EnginePlayableServiceRow& row,
    const harken::EngineActionPlayScratch* privateVariableControlOwner = nullptr) noexcept;

PlayableStartResetResult ResetPlayableStartRow(
    harken::Engine& engine,
    harken::EnginePlayableServiceRow& row,
    const harken::EngineActionPlayScratch* privateVariableControlOwner) noexcept;

struct QueueStopRetirementIdentity {
    harken::DecisionToken initialDecision{};
    harken::ArmGroupToken initialGroup{};
    bool canonicalInitial = false;
    bool initialCommitted = false;
    bool initialTransferred = false;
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

bool BuildOrdinarySuccessorPath(harken::Engine& engine,
    const harken::EnginePlayableServiceRow& row, const std::uint32_t* ordinals,
    const harken::SelectionPathNodeV1* nodes, std::uint32_t count,
    OrdinarySuccessorPath& out) noexcept;

bool CaptureInheritedNaturalClipDeadline(
    harken::Engine& engine, const harken::EnginePlayableServiceRow* service,
    harken::PlayableInstanceHandle instance, harken::EngineNaturalClipDeadline* out,
    const harken::EngineActionPlayScratch* privateScheduleOwner) noexcept;

harken::PlayableInstanceHandle PublicPlayableInstance(
    const harken::EnginePlayableServiceRow& row) noexcept;

const harken::ContainerChildProgramViewV2* FindQueueChild(
    const harken::ContainerProgramViewV3& program,
    std::uint32_t stableChildOrdinal) noexcept;

enum class QueueProgramResolveStatus : std::uint8_t {
    Ok = 0,
    WorldReplaced = 1,
    Invalid = 2,
};

harken::TrackProgramHandleV1 FindTrackSchedule(
    const harken::PlayableWorldViewV1& world,
    const harken::PlayableRefV1& root) noexcept;

harken::SegmentProgramHandleV1 FindSegmentSchedule(
    const harken::PlayableWorldViewV1& world,
    const harken::PlayableRefV1& root) noexcept;

harken::TrackProgramHandleV1 FindTrackSchedule(
    const harken::PackPlaybackView& world,
    const harken::PlayableRefV1& root) noexcept;

harken::SegmentProgramHandleV1 FindSegmentSchedule(
    const harken::PackPlaybackView& world,
    const harken::PlayableRefV1& root) noexcept;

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

void RecordZeroWorkCompletion(MaterializedScheduleCompletion* out,
                              std::uint64_t completionOffsetFrames) noexcept;

void LimitInitialScheduleToClipEnd(MaterializedScheduleSet& schedule,
    std::uint64_t endOffset) noexcept;

bool ResolveZeroWorkCompletionFrame(
    const MaterializedScheduleCompletion& materialized, std::uint64_t baseStartFrame,
    std::uint64_t* out) noexcept;

harken::NaturalClipStartStatus BoundScheduleToNaturalClip(
    harken::Engine& engine, const harken::EnginePlayableServiceRow& service,
    std::uint64_t baseStartFrame, MaterializedScheduleSet& schedule,
    const harken::EngineActionPlayScratch* privateScheduleOwner = nullptr) noexcept;

void RefreshVariableControlZeroWorkCompletion(
    harken::EnginePlayableServiceRow& row) noexcept;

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

bool SchedulePathLess(const MaterializedScheduleLeaf& a,
                      const MaterializedScheduleLeaf& b) noexcept;

const harken::ContainerProgramViewV3* FindVariableControlNestedContainer(
    const harken::PlayableWorldViewV1& world,
    const harken::PlayableRefV1& ref) noexcept;

const harken::ContainerProgramViewV3* FindVariableControlNestedContainer(
    const harken::PackPlaybackView& world,
    const harken::PlayableRefV1& ref) noexcept;

std::uint32_t ReadPlayableLoopCount(
    const harken::PlayableWorldViewV1& world,
    VnObjectId stableId) noexcept;

std::uint32_t ReadPlayableLoopCount(
    const harken::PackPlaybackView& world,
    VnObjectId stableId,
    harken::playableproperties::ContentPropertyKindV1 kind =
        harken::playableproperties::ContentPropertyKindV1::Container) noexcept;

void RecordZeroWorkCompletion(harken::EngineScheduleAggregateState* out,
                             std::uint64_t completionOffsetFrames) noexcept;

enum class QueueContinuationPrepareStatus : std::uint8_t {
    Prepared = 0,
    Deferred = 1,
    Failed = 2,
    NaturalEnd = 3,
};

QueueContinuationPrepareStatus PrepareQueueContinuation(
    harken::Engine& engine, const harken::PlayableWorldViewV1& world,
    const harken::ContainerProgramViewV3& program,
    harken::EnginePlayableServiceRow& row,
    harken::RetiredQueueSourceProof retiredSource) noexcept;

QueueContinuationPrepareStatus PrepareQueueContinuation(
    harken::Engine& engine, const harken::PlayableWorldViewV1& world,
    const harken::ContainerProgramViewV3& program,
    harken::EnginePlayableServiceRow& row,
    harken::RetiredQueueSourceProof retiredSource) noexcept;

bool PrepareImmediateActionQueueInstance(
    harken::Engine& engine,
    harken::EngineActionPlayScratch* scratch,
    harken::EnginePlayableServiceRow& row,
    const harken::ContainerProgramViewV3& program,
    const harken::EffectiveQueueState& initial,
    const harken::EffectiveQueueState& resetInitial,
    bool hasContinuation,
    std::uint32_t currentChildOrdinal,
    const harken::PlayableRefV1& selectedPlayable,
    harken::PlayableInstanceHandle ownerInstance,
    std::uint64_t ownerScheduleEpoch,
    std::uint64_t worldGeneration,
    std::uint64_t emitter, bool signalOnlyNoOverlap, bool prepareTerminalOccurrence,
    QueueActionInitialization action) noexcept;

ScheduleMaterializeStatus MaterializeSchedule(
    const harken::PlayableWorldViewV1& world,
    const harken::PlayableRefV1& root,
    std::uint64_t sampleRate,
    MaterializedScheduleSet* out) noexcept;

ScheduleMaterializeStatus MaterializeSchedule(
    const harken::PackPlaybackView& world,
    const harken::PlayableRefV1& root,
    std::uint64_t sampleRate,
    std::uint32_t maxKnownScheduleLeaves,
    std::uint32_t maxTrackSegmentScheduleDepth,
    MaterializedScheduleSet* out) noexcept;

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

harken::GridEvaluationStatus CollectSharedVariableControlInputs(
    const harken::ContainerProgramViewV3& program,
    SharedVariableControlDecisionPlan* out) noexcept;

template <typename WorldView>
harken::GridEvaluationStatus PrepareSharedVariableControlDecision(
    harken::Engine& engine, const WorldView& world,
    const harken::ContainerProgramViewV3& program,
    const float* values, std::uint32_t valueCount,
    SharedVariableControlDecisionPlan* out) noexcept {
    if (CollectSharedVariableControlInputs(program, out) !=
        harken::GridEvaluationStatus::Ok) {
        return harken::GridEvaluationStatus::Invalid;
    }
    if (values == nullptr || valueCount != out->variableCount) {
        return harken::GridEvaluationStatus::Invalid;
    }
    const bool discretePresent = program.discreteRowCount != 0;
    const bool continuousPresent = program.continuousRowCount != 0;
    if (discretePresent) {
        const auto status = harken::EvaluateDiscreteGrid(
            program, values, program.discreteAxisCount, &out->discrete);
        if (status != harken::GridEvaluationStatus::Ok) return status;
        out->discreteMatched = out->discrete.matched;
    }
    if (continuousPresent) {
        const auto status = harken::EvaluateContinuousGrid(
            program, values + program.discreteAxisCount,
            program.continuousAxisCount, out->weights.data(),
            std::min<std::uint32_t>(
                static_cast<std::uint32_t>(out->weights.size()),
                engine.config.maxVariableControlActiveRows),
            &out->weightCount);
        if (status != harken::GridEvaluationStatus::Ok) return status;
    }
    const auto validateChild = [&](std::uint32_t ordinal) noexcept {
        const auto* child = FindQueueChild(program, ordinal);
        if (child == nullptr) return false;
        if (child->playable.kind == harken::PlayableKindV1::Sound ||
            child->playable.kind == harken::PlayableKindV1::Container) {
            return true;
        }
        if (child->playable.kind != harken::PlayableKindV1::Track &&
            child->playable.kind != harken::PlayableKindV1::Segment) {
            return false;
        }
        std::uint64_t fingerprint = 0;
        return ResolveScheduleFingerprint(world, child->playable,
                                          &fingerprint) &&
               fingerprint != 0;
    };
    if (out->discreteMatched &&
        !validateChild(out->discrete.childStableOrdinal)) {
        return harken::GridEvaluationStatus::Invalid;
    }
    for (std::uint32_t index = 0; index < out->weightCount; ++index) {
        if (!std::isfinite(out->weights[index].weight) ||
            out->weights[index].weight < 0.0f ||
            !validateChild(out->weights[index].childStableOrdinal)) {
            return harken::GridEvaluationStatus::Invalid;
        }
    }
    return harken::GridEvaluationStatus::Ok;
}

template <typename WorldView, typename Scratch>
bool PrepareVariableControlFrontierSelection(
    harken::Engine& engine, const WorldView& world,
    const harken::PlayableStartRequest& request,
    const harken::ContainerProgramViewV3& rootProgram,
    std::uint32_t rootOrdinal, std::uint64_t ticket,
    Scratch& scratch, std::uint32_t eventBase,
    MaterializedScheduleSet& result,
    const harken::VariableReadCutReader* initialVariables = nullptr,
    bool continuousRoot = false) noexcept {
    auto& workspace = engine.frontierExpansion;
    if (workspace.occupied) return false;
    workspace.occupied = true;
    workspace.count = 0;
    struct ReleaseWorkspace {
        harken::EngineFrontierExpansionScratch& workspace;
        ~ReleaseWorkspace() { workspace.count = 0; workspace.occupied = false; }
    } release{workspace};
    const auto authority = [&]() {
        if constexpr (std::is_same_v<WorldView, harken::PackPlaybackView>)
            return harken::PlayableExecutionAuthority::Pack(world);
        else return harken::PlayableExecutionAuthority::Current(world);
    }();
    const auto generation = [&]() {
        if constexpr (std::is_same_v<WorldView, harken::PackPlaybackView>) return world.CompositeGeneration();
        else return world.generation;
    }();
    const auto fingerprint = [&]() {
        if constexpr (std::is_same_v<WorldView, harken::PackPlaybackView>) return world.WorldSemanticFingerprint();
        else return world.identity.runtimeSemanticFingerprint;
    }();
    VnObjectId selectionRoot = request.root.stableId;
    std::uint64_t selectionCallerSeed = request.callerSeed;
    std::uint64_t selectionExecuteFrame = 0;
    const harken::SelectionPathNodeV1* selectionPrefix = nullptr;
    std::uint32_t selectionPrefixCount = 0;
    harken::EngineSelectionPreparation selectionPreparation{};
    if constexpr (std::is_same_v<Scratch, harken::EngineActionPlayScratch>) {
        const auto& context = scratch.storage.initialSelection;
        if (context.attemptGeneration != 0) {
            if (!context.BoundFor(scratch.storage.generation) || !context.prefixSealed ||
                context.identity.world != generation || context.identity.worldSemanticFingerprint != fingerprint ||
                context.identity.ticket != ticket || context.identity.eventBegin != eventBase ||
                context.identity.callerSeed != request.callerSeed) return false;
            selectionRoot = context.identity.rootStableId;
            selectionCallerSeed = context.identity.callerSeed;
            selectionExecuteFrame = context.executeFrame;
            selectionPrefix = context.prefix.data();
            selectionPrefixCount = context.prefixCount;
            selectionPreparation = context.preparation;
        }
    }
    const auto append = [&](std::uint32_t parent, const harken::ContainerProgramViewV3& program,
                            std::uint32_t ordinal, bool continuous, float weight) {
        const auto* child = FindQueueChild(program, ordinal);
        if (child == nullptr || workspace.count == UINT32_MAX ||
            !workspace.nodes.ConstructThrough(workspace.count + 1u)) return false;
        auto& next = workspace.nodes[workspace.count++];
        next = {};
        next.authored = child->playable;
        next.parentIndex = parent;
        next.depth = parent == UINT32_MAX ? 1u : workspace.nodes[parent].depth + 1u;
        next.occurrenceOrdinal = ordinal;
        next.continuousMember = continuous;
        next.controlWeight = weight;
        return next.depth <= harken::kSelectionPathNodeCapacity;
    };
    if (!append(UINT32_MAX, rootProgram, rootOrdinal, continuousRoot, 1.0f)) return false;
    const auto policyBase = scratch.frontierPolicyCount;
    for (std::uint32_t index = 0; index < workspace.count; ++index) {
        auto& node = workspace.nodes[index];
        std::array<std::uint32_t, harken::kSelectionPathNodeCapacity> ordinals{};
        std::array<harken::SelectionPathNodeV1, harken::kSelectionPathNodeCapacity> path{};
        auto cursor = index;
        for (std::uint32_t depth = node.depth; depth != 0; --depth) {
            if (cursor == UINT32_MAX || cursor >= workspace.count) return false;
            const auto& ancestor = workspace.nodes[cursor];
            ordinals[depth - 1u] = ancestor.occurrenceOrdinal;
            const auto parentId = ancestor.parentIndex == UINT32_MAX ? rootProgram.containerStableId
                : workspace.nodes[ancestor.parentIndex].authored.stableId;
            path[depth - 1u] = MakeContainerSelectionPathNode(parentId, ancestor.occurrenceOrdinal);
            cursor = ancestor.parentIndex;
        }
        if (node.authored.kind != harken::PlayableKindV1::Container) {
            MaterializedScheduleSet materialized{};
            if (node.authored.kind == harken::PlayableKindV1::Sound) {
                materialized.leafCount = 1;
                materialized.leaves[0].leaf = node.authored;
            } else {
                const auto status = [&]() {
                    if constexpr (std::is_same_v<WorldView, harken::PackPlaybackView>)
                        return MaterializeSchedule(world, node.authored, engine.config.mixRate.SampleRate(),
                            engine.config.maxKnownScheduleLeaves, harken::kSelectionPathNodeCapacity, &materialized);
                    else return MaterializeSchedule(world, node.authored, engine.config.mixRate.SampleRate(), &materialized);
                }();
                if (status != ScheduleMaterializeStatus::Ok &&
                    status != ScheduleMaterializeStatus::ZeroWork) {
                    return false;
                }
            }
            if (materialized.hasZeroWorkCompletion) {
                RecordZeroWorkCompletion(
                    &result, materialized.zeroWorkCompletionOffsetFrames);
            }
            if (materialized.leafCount > result.leaves.size() - result.leafCount) return false;
            for (std::uint32_t leafIndex = 0; leafIndex < materialized.leafCount; ++leafIndex) {
                auto leaf = materialized.leaves[leafIndex];
                if (leaf.selectionCount > leaf.selectedOrdinals.size() - node.depth) return false;
                std::move_backward(leaf.selectedOrdinals.begin(),
                    leaf.selectedOrdinals.begin() + leaf.selectionCount,
                    leaf.selectedOrdinals.begin() + leaf.selectionCount + node.depth);
                std::move_backward(leaf.pathTrackIds.begin(),
                    leaf.pathTrackIds.begin() + leaf.selectionCount,
                    leaf.pathTrackIds.begin() + leaf.selectionCount + node.depth);
                std::fill_n(leaf.pathTrackIds.begin(), node.depth, VnObjectId{});
                std::copy_n(ordinals.begin(), node.depth, leaf.selectedOrdinals.begin());
                leaf.selectionCount += node.depth;
                leaf.frontierPolicyIndex = policyBase + index;
                result.leaves[result.leafCount++] = leaf;
            }
            continue;
        }
        const harken::ContainerProgramViewV3* program = nullptr;
        if (node.depth >= harken::kSelectionPathNodeCapacity ||
            !ResolveSharedContainerProgram(authority, world, node.authored, &program) || program == nullptr) return false;
        if (program->mode == harken::ContainerModeV1::VariableControl) {
            SharedVariableControlDecisionPlan decision{};
            std::array<float, 64> values{};
            if (CollectSharedVariableControlInputs(*program, &decision) != harken::GridEvaluationStatus::Ok)
                return false;
            if (initialVariables != nullptr) {
                if (!engine.variables.CaptureCurrentBank(request.emitter, nullptr, 0, nullptr, &node.controlBank))
                    return false;
                for (std::uint32_t input = 0; input < decision.variableCount; ++input)
                    if (initialVariables->Read(decision.variableIds[input], &values[input]) !=
                        harken::VariableReadCutValueStatus::Value) return false;
            } else if (engine.variables.HasPendingBankWrite(request.emitter, decision.uniqueVariableIds.data(),
                    decision.uniqueVariableCount) ||
                !engine.variables.CaptureCurrentBank(request.emitter, decision.variableIds.data(),
                    decision.variableCount, values.data(), &node.controlBank)) return false;
            if (PrepareSharedVariableControlDecision(engine, world, *program, values.data(),
                    decision.variableCount, &decision) != harken::GridEvaluationStatus::Ok) return false;
            if (decision.discreteMatched &&
                !append(index, *program, decision.discrete.childStableOrdinal, false, 1.0f)) return false;
            for (std::uint32_t member = 0; member < decision.weightCount; ++member)
                if (!append(index, *program, decision.weights[member].childStableOrdinal,
                        true, decision.weights[member].weight)) return false;
            continue;
        }
        if (program->mode == harken::ContainerModeV1::SequenceQueue ||
            program->mode == harken::ContainerModeV1::RandomQueue) {
            scratch.frontierSelectedQueue = true;
            QueueRootPlan plan{};
            const QueueRootPlanRequest input{generation, fingerprint, request.root.stableId,
                request.emitter, request.callerSeed, ticket};
            if (PrepareSharedQueueRootPlan(engine, *program, input, &plan) != QueueRootPlanStatus::Ok) return false;
            node.selectedOrdinal = plan.frontier.initial.currentChildOrdinal;
        } else {
            if ((program->mode != harken::ContainerModeV1::Random && program->mode != harken::ContainerModeV1::Sequence) ||
                scratch.selectionPlayCount >= scratch.selectionPlays.size()) return false;
            harken::SelectionMemoryKeyV1 key{};
            key.world = generation;
            key.containerStableId = program->containerStableId;
            key.programSemanticFingerprint = program->programSemanticFingerprint;
            key.memoryScope = program->memoryScope;
            if (program->memoryScope == harken::MemoryScopeV1::Emitter) {
                if (request.emitter == 0) return false;
                key.emitterSlot = static_cast<std::uint32_t>(request.emitter);
                key.emitterGeneration = static_cast<std::uint32_t>(request.emitter >> 32);
            } else if (program->memoryScope == harken::MemoryScopeV1::Global) key.emitterSlot = UINT32_MAX;
            else return false;
            // Seed provenance spans the outer path; topology remains local to this frontier.
            std::array<harken::SelectionPathNodeV1, harken::kSelectionPathNodeCapacity> fullPath{};
            if (selectionPrefixCount > fullPath.size() - node.depth) return false;
            if (selectionPrefixCount != 0)
                std::copy_n(selectionPrefix, selectionPrefixCount, fullPath.begin());
            std::copy_n(path.begin(), node.depth, fullPath.begin() + selectionPrefixCount);
            harken::EngineActionPlayScratch* producer = nullptr;
            if constexpr (std::is_same_v<Scratch, harken::EngineActionPlayScratch>) {
                if (scratch.storage.selectionProducer.Valid() || scratch.storage.musicSelection.enabled) {
                    producer = ResolveSelectionProducer(engine, scratch);
                    if (producer == nullptr || !producer->storage.initialSelectionBatch.Empty()) return false;
                }
            }
            if (producer != nullptr) {
                auto& choices = producer->storage.musicSelection;
                const auto& domain = producer->storage.initialSelection;
                if (!choices.PrepareNext() || PrepareSharedSelectionPlay(engine, key, program,
                        domain.identity.worldSemanticFingerprint, domain.identity.rootStableId,
                        domain.identity.callerSeed, domain.identity.acceptedPostOrdinal,
                        selectionPrefixCount + node.depth, fullPath.data(), node.occurrenceOrdinal,
                        domain.identity.ticket, domain.identity.eventBegin, selectionExecuteFrame,
                        &choices.prepared[choices.count], &node.selectedOrdinal, 0, domain.preparation, choices.count) !=
                        harken::SelectionMemoryStatusV1::Ok) return false;
                choices.ordinals[choices.count] = node.selectedOrdinal;
                choices.frames[choices.count++] = selectionExecuteFrame;
            } else {
                if (PrepareSharedSelectionPlay(engine, key, program, fingerprint, selectionRoot,
                        selectionCallerSeed, ticket, selectionPrefixCount + node.depth, fullPath.data(), node.occurrenceOrdinal,
                        ticket, eventBase + scratch.selectionPlayCount, selectionExecuteFrame,
                        &scratch.selectionPlays[scratch.selectionPlayCount], &node.selectedOrdinal, 0,
                        selectionPreparation) != harken::SelectionMemoryStatusV1::Ok) return false;
                if constexpr (std::is_same_v<Scratch, harken::EngineActionPlayScratch>)
                    scratch.storage.initialSelection.materializedOrdinals[scratch.selectionPlayCount] = node.selectedOrdinal;
                ++scratch.selectionPlayCount;
            }
        }
        if (!append(index, *program, node.selectedOrdinal, false, 1.0f)) return false;
    }
    if (workspace.count > UINT32_MAX - policyBase) return false;
    auto& policies = scratch.storage.frontierPolicies;
    const auto required = policyBase + workspace.count;
    if (required > policies.size()) {
        if (engine.actionPlayScratch.PreparedUseActive() || harken::memguard::IsAudioTagged()) return false;
        try {
            harken::detail::CheckedGrow(policies, required, harken::detail::LogicAllocSite::ActionPlayContainerStorage);
            policies.resize(required);
        } catch (...) {
            harken::detail::RecordCurrentLogicAllocFailure(harken::detail::LogicAllocSite::ActionPlayContainerStorage);
            return false;
        }
    }
    for (std::uint32_t index = 0; index < workspace.count; ++index) {
        auto node = workspace.nodes[index];
        if (node.parentIndex != UINT32_MAX) node.parentIndex += policyBase;
        scratch.storage.frontierPolicies[policyBase + index] = node;
    }
    scratch.frontierPolicyCount += workspace.count;
    std::sort(result.leaves.begin(), result.leaves.begin() + result.leafCount, SchedulePathLess);
    return true;
}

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

QueueRootPlanStatus PrepareContainerMusicQueueRootPlan(harken::Engine& engine,
    const harken::ContainerProgramViewV3& program, const QueueRootPlanRequest& request,
    ContainerPreparationContext* context, harken::EngineActionPlayScratch* scratch,
    std::span<const std::uint32_t> localPrefix, QueueRootPlan* out,
    const harken::EngineScheduleAggregateChild* plannedChild = nullptr) noexcept;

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

extern SharedInitialFrontier g_actionMaterialization;

extern MaterializedScheduleSet g_queueShapeProbe;

template <typename AuthorityView>
SharedInitialFrontierStatus MaterializeSharedInitialFrontierSchedule(
    const AuthorityView& view, const harken::PlayableRefV1& current,
    const harken::ContainerProgramViewV3* queueProgram,
    std::uint32_t queueChildOrdinal,
    const SharedInitialFrontierRequest& request,
    MaterializedScheduleSet* out, bool* dynamic = nullptr) noexcept {
    if (dynamic != nullptr) *dynamic = false;
    ScheduleMaterializeStatus status = ScheduleMaterializeStatus::Invalid;
    if (queueProgram != nullptr) {
        if constexpr (std::is_same_v<AuthorityView,
                                     harken::PackPlaybackView>) {
            status = MaterializeContainerChildSchedule(
                view, *queueProgram, queueChildOrdinal, request.sampleRate,
                request.maxKnownScheduleLeaves,
                request.maxTrackSegmentScheduleDepth, out);
        } else {
            status = MaterializeContainerChildSchedule(
                view, *queueProgram, queueChildOrdinal, request.sampleRate,
                out);
        }
    } else if constexpr (std::is_same_v<AuthorityView,
                                        harken::PackPlaybackView>) {
        status = MaterializeSchedule(
            view, current, request.sampleRate,
            request.maxKnownScheduleLeaves,
            request.maxTrackSegmentScheduleDepth, out);
    } else {
        status = MaterializeSchedule(view, current, request.sampleRate, out);
    }
    if (dynamic != nullptr) *dynamic = status == ScheduleMaterializeStatus::Dynamic;
    if (status == ScheduleMaterializeStatus::Capacity) {
        return SharedInitialFrontierStatus::Capacity;
    }
    if (status == ScheduleMaterializeStatus::Invalid) {
        return SharedInitialFrontierStatus::Invalid;
    }
    if ((status == ScheduleMaterializeStatus::Ok || status == ScheduleMaterializeStatus::ZeroWork) && out != nullptr) {
        LimitInitialScheduleToClipEnd(*out, request.scheduleEndOffsetFrames);
        if (out->leafCount == 0 && out->hasZeroWorkCompletion) return SharedInitialFrontierStatus::ZeroWork;
    }
    if (status == ScheduleMaterializeStatus::ZeroWork) {
        return SharedInitialFrontierStatus::ZeroWork;
    }
    if (status != ScheduleMaterializeStatus::Ok || out == nullptr ||
        out->leafCount == 0 ||
        out->leafCount > request.maxKnownScheduleLeaves) {
        return SharedInitialFrontierStatus::CapabilityUnavailable;
    }
    return SharedInitialFrontierStatus::Ok;
}

template <typename AuthorityView>
SharedInitialFrontierStatus PrepareSharedInitialFrontier(
    harken::Engine& engine, const AuthorityView& view,
    const harken::PlayableRefV1& current,
    const harken::ContainerProgramViewV3* queueProgram,
    const harken::ContainerChildProgramViewV2* authoredChild,
    const SharedInitialFrontierRequest& request,
    SharedInitialFrontier* out) noexcept {
    if (out == nullptr || request.sampleRate == 0 ||
        request.maxKnownScheduleLeaves == 0 ||
        request.maxKnownScheduleLeaves > harken::kMaxKnownScheduleLeaves ||
        request.maxTrackSegmentScheduleDepth == 0 ||
        request.maxTrackSegmentScheduleDepth >
            harken::kSelectionPathNodeCapacity ||
        request.selectionPrefixCount > harken::kSelectionPathNodeCapacity ||
        (request.selectionPrefixCount != 0 &&
         request.selectionPrefix == nullptr)) {
        return SharedInitialFrontierStatus::CapabilityUnavailable;
    }
    std::memset(out, 0, sizeof(*out));
    out->status = SharedInitialFrontierStatus::CapabilityUnavailable;
    out->current = current;
    out->authoredChild = authoredChild;
    out->selectionCount = request.selectionPrefixCount;
    if (request.selectionPrefixCount != 0) {
        std::copy_n(request.selectionPrefix, request.selectionPrefixCount,
                    out->selectedOrdinals.begin());
    }

    if (queueProgram != nullptr) {
        const QueueRootPlanStatus queueStatus = PrepareContainerMusicQueueRootPlan(
            engine, *queueProgram, request.queue, request.musicContext, request.musicScratch,
            {request.selectionPrefix, request.selectionPrefixCount}, &out->queue);
        if (queueStatus != QueueRootPlanStatus::Ok) {
            out->status = queueStatus == QueueRootPlanStatus::Capacity
                ? SharedInitialFrontierStatus::Capacity
                : queueStatus == QueueRootPlanStatus::EmitterRequired
                    ? SharedInitialFrontierStatus::EmitterRequired
                    : queueStatus ==
                              QueueRootPlanStatus::RuntimeRecreateRequired
                          ? SharedInitialFrontierStatus::
                                RuntimeRecreateRequired
                          : SharedInitialFrontierStatus::
                                CapabilityUnavailable;
            return out->status;
        }
        out->authoredChild = out->queue.frontier.selected;
        if (out->authoredChild == nullptr ||
            out->selectionCount >= out->selectedOrdinals.size()) {
            out->status = out->authoredChild == nullptr
                ? SharedInitialFrontierStatus::CapabilityUnavailable
                : SharedInitialFrontierStatus::Capacity;
            return out->status;
        }
        out->queueSelected = true;
        out->current = out->authoredChild->playable;
        out->selectedOrdinals[out->selectionCount++] =
            out->authoredChild->stableChildOrdinal;
    }
    if (out->authoredChild != nullptr) {
        const auto& timingHint = out->authoredChild->timingHint;
        if (timingHint.kind ==
            harken::ChildTimingHintKindV2::ScheduleReference) {
            std::uint64_t scheduleFingerprint = 0;
            if ((out->current.kind != harken::PlayableKindV1::Track &&
                 out->current.kind != harken::PlayableKindV1::Segment) ||
                !ResolveScheduleFingerprint(
                    view, out->current, &scheduleFingerprint) ||
                !SameScheduleKey(timingHint.payload.schedule, out->current,
                                 scheduleFingerprint)) {
                out->status =
                    SharedInitialFrontierStatus::CapabilityUnavailable;
                return out->status;
            }
        } else if (timingHint.kind ==
                   harken::ChildTimingHintKindV2::InlineSound) {
            if (out->current.kind != harken::PlayableKindV1::Sound) {
                out->status =
                    SharedInitialFrontierStatus::CapabilityUnavailable;
                return out->status;
            }
        } else if (timingHint.kind ==
                   harken::ChildTimingHintKindV2::Unknown) {
            if (queueProgram != nullptr) {
                if (queueProgram->queueSplice ==
                    harken::QueueSpliceV1::MarkerAligned) {
                    out->status =
                        SharedInitialFrontierStatus::CapabilityUnavailable;
                    return out->status;
                }
                out->signalOnlyNoOverlap = true;
            }
        } else {
            out->status = SharedInitialFrontierStatus::CapabilityUnavailable;
            return out->status;
        }
    }

    if (out->current.kind == harken::PlayableKindV1::Track ||
        out->current.kind == harken::PlayableKindV1::Segment) {
        out->status = MaterializeSharedInitialFrontierSchedule(
            view, out->current, queueProgram,
            out->queueSelected ? out->authoredChild->stableChildOrdinal : 0,
            request, &out->schedule, &out->dynamicSchedule);
        if (out->status == SharedInitialFrontierStatus::ZeroWork && out->schedule.hasZeroWorkCompletion)
            out->hasSchedule = true;
        if (out->status != SharedInitialFrontierStatus::Ok) {
            return out->status;
        }
        const std::uint32_t materializedPrefixCount =
            queueProgram != nullptr ? request.selectionPrefixCount
                                    : out->selectionCount;
        for (std::uint32_t index = 0; index < out->schedule.leafCount;
             ++index) {
            auto& leaf = out->schedule.leaves[index];
            if (materializedPrefixCount + leaf.selectionCount >
                leaf.selectedOrdinals.size()) {
                out->status = SharedInitialFrontierStatus::Capacity;
                return out->status;
            }
            std::move_backward(
                leaf.selectedOrdinals.begin(),
                leaf.selectedOrdinals.begin() + leaf.selectionCount,
                leaf.selectedOrdinals.begin() + leaf.selectionCount +
                    materializedPrefixCount);
            std::move_backward(
                leaf.pathTrackIds.begin(),
                leaf.pathTrackIds.begin() + leaf.selectionCount,
                leaf.pathTrackIds.begin() + leaf.selectionCount +
                    materializedPrefixCount);
            std::fill_n(leaf.pathTrackIds.begin(), materializedPrefixCount, VnObjectId{});
            if (materializedPrefixCount != 0) {
                std::copy_n(request.selectionPrefix,
                            materializedPrefixCount,
                            leaf.selectedOrdinals.begin());
            }
            leaf.selectionCount += materializedPrefixCount;
        }
        out->hasSchedule = true;
    } else if (out->current.kind != harken::PlayableKindV1::Sound &&
               out->current.kind != harken::PlayableKindV1::Container) {
        out->status = SharedInitialFrontierStatus::CapabilityUnavailable;
        return out->status;
    }
    out->status = SharedInitialFrontierStatus::Ok;
    return out->status;
}

ScheduleMaterializeStatus MaterializeVariableControlSoundChildSchedule(
    const harken::ContainerProgramViewV3& program,
    std::uint32_t childStableOrdinal,
    MaterializedScheduleSet* out) noexcept;

ScheduleMaterializeStatus MaterializeVariableControlSoundChildSchedule(
    const harken::PackPlaybackView& world,
    const harken::ContainerProgramViewV3& program,
    std::uint32_t childStableOrdinal, std::uint64_t sampleRate,
    MaterializedScheduleSet* out) noexcept;

const harken::ContainerProgramViewV3* FindVariableControlNestedContainer(
    const harken::PlayableWorldViewV1& world,
    const harken::PlayableRefV1& ref) noexcept;

const harken::ContainerProgramViewV3* FindVariableControlNestedContainer(
    const harken::PackPlaybackView& world,
    const harken::PlayableRefV1& ref) noexcept;

VnObjectId PlayableWorldProjectId(const harken::PlayableWorldViewV1& world) noexcept;

VnObjectId PlayableWorldProjectId(const harken::PackPlaybackView& world) noexcept;

std::uint64_t VariableControlWorldGeneration(
    const harken::PlayableWorldViewV1& world,
    const harken::PackPartitionLease*) noexcept;

std::uint64_t VariableControlWorldGeneration(
    const harken::PackPlaybackView& world,
    const harken::PackPartitionLease* packLease) noexcept;

void BindVariableControlWorldAuthority(
    harken::Engine& engine,
    harken::EnginePlayableServiceRow& row,
    const harken::PlayableWorldViewV1& world) noexcept;

void BindVariableControlWorldAuthority(
    harken::Engine&,
    harken::EnginePlayableServiceRow& row,
    const harken::PackPlaybackView&) noexcept;

ScheduleMaterializeStatus MaterializeVariableControlDiscreteSchedule(
    const harken::PlayableWorldViewV1& world,
    const harken::ContainerProgramViewV3& program,
    std::uint32_t childStableOrdinal,
    std::uint64_t sampleRate,
    MaterializedScheduleSet* out) noexcept;

ScheduleMaterializeStatus MaterializeVariableControlDiscreteSchedule(
    const harken::PackPlaybackView& world,
    const harken::ContainerProgramViewV3& program,
    std::uint32_t childStableOrdinal,
    std::uint64_t sampleRate,
    MaterializedScheduleSet* out) noexcept;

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

struct VariableControlRetargetTreeResetGuard {
    VariableControlRetargetTreeScratch* tree = nullptr;
    ~VariableControlRetargetTreeResetGuard() noexcept {
        if (tree != nullptr) tree->Reset();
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

bool ResolveVariableControlLeafBinding(harken::Engine& engine,
    const std::vector<harken::EngineFrontierWorkItem>& policies, std::uint32_t policyCount,
    std::uint32_t childPolicy, std::uint64_t onset,
    PreparedVariableControlLeafBinding* out,
    const harken::PackPlaybackView* preparingPack = nullptr) noexcept;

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

template<class BorrowLeaf, class EffectsFor>
harken::PlayableStartStatus PreflightScheduleLeafStartsImpl(
    harken::Engine& engine, const BorrowLeaf& borrowLeaf, const EffectsFor& effectsFor,
    std::uint32_t leafCount,
    std::uint64_t baseStartFrame,
    std::uint32_t leafCapacity,
    bool useImmediateLane) noexcept {
    if (leafCapacity == 0) {
        leafCapacity = engine.config.maxKnownScheduleLeaves;
    }
    if (leafCount == 0 ||
        leafCount > 2u * harken::kMaxKnownScheduleLeaves ||
        leafCount > leafCapacity ||
        leafCount > engine.ledger.AvailableEntryCount() ||
        leafCount > engine.voices.AvailableSlotCount() ||
        !engine.timelineArms.PrepareAvailable(leafCount)) {
        return harken::PlayableStartStatus::Capacity;
    }
    std::uint32_t commandCount = 0;
    std::uint32_t currentFrameCount = 0;
    std::uint32_t futureFrameCount = 0;
    std::array<std::uint64_t, 2u * harken::kMaxKnownScheduleLeaves>
        transactionFrames{};
    bool initialTransportEligible = leafCount == 1u;
    for (std::uint32_t index = 0; index < leafCount; ++index) {
        const auto leaf = borrowLeaf(index);
        if (leaf.startOffsetFrames > UINT64_MAX - baseStartFrame ||
            leaf.startOffsetFrames > INT64_MAX) {
            return harken::PlayableStartStatus::CapabilityUnavailable;
        }
        if (leaf.endOffsetFrames != UINT64_MAX &&
            leaf.endOffsetFrames > UINT64_MAX - baseStartFrame) {
            return harken::PlayableStartStatus::CapabilityUnavailable;
        }
        const std::uint64_t frame =
            baseStartFrame + leaf.startOffsetFrames;
        if (frame < engine.timelinePool.WindowEndFrame()) {
            transactionFrames[currentFrameCount++] = frame;
        } else {
            ++futureFrameCount;
        }
        if (leaf.voice.Status() != VN_OK) return harken::PlayableStartStatus::InvalidInput;
        const VnResult physical =
            PreflightTimelineVoiceStart(engine, leaf.voice.Input());
        if (physical != VN_OK) {
            return physical == VN_NO_VOICE
                       ? harken::PlayableStartStatus::Capacity
                       : physical == VN_BACKPRESSURE
                             ? harken::PlayableStartStatus::Backpressure
                             : harken::PlayableStartStatus::InvalidInput;
        }
        std::uint32_t demand = 0;
        if (TimelineVoiceStartCommandBudget(leaf.voice.Input(), &demand) != VN_OK) {
            return harken::PlayableStartStatus::InvalidInput;
        }
        demand += static_cast<std::uint32_t>(leaf.hasVariableWeight);
        initialTransportEligible = initialTransportEligible && !leaf.hasVariableWeight &&
            InitialSourceInputEligible(leaf.voice.Input());
        if (demand > UINT32_MAX - commandCount) {
            return harken::PlayableStartStatus::Capacity;
        }
        commandCount += demand;
    }

    if (!useImmediateLane && !engine.timelineDeferred.PrepareAvailable(futureFrameCount))
        return harken::PlayableStartStatus::OutOfMemory;
    if ((!useImmediateLane && currentFrameCount != 0 &&
         engine.timelinePool.PreflightSingleEventTransactionBatch(
             transactionFrames.data(), currentFrameCount,
             engine.timelinePool.PublishCutoffFrame()) !=
             harken::ReserveRefusal::None) ||
        !AtomicBatchFitsCapacities(engine, commandCount) ||
        (!(initialTransportEligible && engine.commands.HasInitialSourceRoom()) &&
         !AdmitCommandBatch(engine, commandCount))) {
        return harken::PlayableStartStatus::Backpressure;
    }
    for (std::uint32_t index = 0; index < leafCount; ++index) {
        const auto effects = effectsFor(index);
        for (std::size_t effect = 0; effect < effects.size(); ++effect) {
            const std::uint32_t type = effects[effect].type;
            std::uint32_t demand = 0;
            for (std::uint32_t priorLeaf = 0;
                 priorLeaf <= index; ++priorLeaf) {
                const auto allPriorEffects = effectsFor(priorLeaf);
                const auto priorEffects = allPriorEffects.first(
                    priorLeaf == index ? effect + 1u : allPriorEffects.size());
                for (const auto& priorEffect : priorEffects) {
                    if (priorEffect.type == type) {
                        ++demand;
                    }
                }
            }
            if (!engine.effectBank.EnsureAvailable(type, demand)) {
                return harken::PlayableStartStatus::Backpressure;
            }
        }
    }
    return harken::PlayableStartStatus::Accepted;
}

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

template <typename WorldView>
bool PrepareVariableControlChildFrontier(harken::Engine& engine, const WorldView& world,
    const harken::PlayableStartRequest& request, const harken::ContainerProgramViewV3& controlProgram,
    harken::EngineActionPlayScratch& scratch,
    harken::EnginePlayableServiceRow& row, const MaterializedScheduleLeaf& pathLeaf,
    harken::PlayableInstanceHandle leaf, std::uint64_t ticket, std::uint64_t startFrame) noexcept;

template <typename WorldView>
bool ResolveVariableControlOuterPropertyRoot(const WorldView& world,
    const harken::EngineActionPlayScratch& scratch, harken::PlayableRefV1& cursor) noexcept {
    cursor = {};
    cursor.kind = harken::PlayableKindV1::Container;
    cursor.stableId = scratch.variableControlOuterRootMetadata.definitionStableId;
    cursor.expectedProgramSemanticFingerprint = scratch.variableControlOuterRootMetadata.programSemanticFingerprint;
    const auto* rootProperty = [&]() -> const harken::PlayablePropertyProgramViewV1* {
        if constexpr (std::is_same_v<WorldView, harken::PackPlaybackView>) {
            return world.ResolveProperty(harken::playableproperties::ContentPropertyKindV1::Container,
                cursor.stableId);
        } else {
            for (std::uint32_t index = 0; index < world.propertyCount; ++index) {
                const auto& property = world.properties[index];
                if (property.stableId == cursor.stableId &&
                    property.programSemanticFingerprint == cursor.expectedProgramSemanticFingerprint &&
                    property.contentPropertyKind == harken::playableproperties::ContentPropertyKindV1::Container)
                    return &property;
            }
            return nullptr;
        }
    }();
    if (rootProperty == nullptr || rootProperty->programSemanticFingerprint != cursor.expectedProgramSemanticFingerprint) return false;
    cursor.contentRevision = rootProperty->contentRevision;
    cursor.routeStableId = rootProperty->routeStableId;
    cursor.compatibilityFingerprint = rootProperty->compatibilityFingerprint;
    return true;
}

template <typename WorldView>
bool PrepareVariableControlOuterFrontier(harken::Engine& engine, const WorldView& world,
    const harken::PlayableStartRequest& request, harken::EngineActionPlayScratch& scratch,
    harken::EnginePlayableServiceRow& control, std::uint64_t ticket,
    const harken::EnginePlayableServiceRow* scheduleParent = nullptr) noexcept {
    if (!scratch.variableControlNested || scratch.variableControlNestedPrefixCount == 0) return true;
    const auto authority = [&]() {
        if constexpr (std::is_same_v<WorldView, harken::PackPlaybackView>) return harken::PlayableExecutionAuthority::Pack(world);
        else return harken::PlayableExecutionAuthority::Current(world);
    }();
    const auto fingerprint = [&]() {
        if constexpr (std::is_same_v<WorldView, harken::PackPlaybackView>) return world.WorldSemanticFingerprint();
        else return world.identity.runtimeSemanticFingerprint;
    }();
    harken::PlayableRefV1 cursor{};
    if (!ResolveVariableControlOuterPropertyRoot(world, scratch, cursor)) return false;
    auto* previous = &control;
    harken::EnginePlayableServiceRow* first = nullptr;
    for (std::uint32_t depth = 0; depth < scratch.variableControlNestedPrefixCount; ++depth) {
        const harken::ContainerProgramViewV3* program = nullptr;
        const harken::ContainerChildProgramViewV2* child = nullptr;
        const auto ordinal = scratch.variableControlNestedPrefixOrdinals[depth];
        if (!ResolveSharedContainerStep(authority, world, cursor, ordinal, &program, &child, nullptr, nullptr) ||
            program == nullptr || child == nullptr) return false;
        const auto& token = depth == 0 ? scratch.variableControlOuterRoot
            : scratch.variableControlOuterPathChildren[depth - 1u];
        auto* service = PrepareFrontierPathService(engine, scratch, *previous,
            token.Handle(), token.ScheduleEpoch(), *program);
        if (service == nullptr) return false;
        if (first == nullptr) {
            first = service;
            service->parentService = scheduleParent == nullptr
                ? decltype(service->parentService){} : PlayableServiceReference(*scheduleParent);
            service->root = cursor;
            service->selectionCount = 0;
            service->containerInstanceCount = 0;
        } else previous->frontierChildService = PlayableServiceReference(*service);
        service->phase = harken::EnginePlayableStartPhase::AwaitingArmAck;
        service->controlLifecycle = harken::PlayableControlLifecycle::Preparing;
        service->selectionPath[depth] = MakeContainerSelectionPathNode(program->containerStableId, ordinal);
        service->selectedChildOrdinals[depth] = ordinal;
        service->selectionCount = depth + 1u;
        service->containerInstances[depth] = token.Handle();
        service->containerInstanceCount = depth + 1u;
        service->activeLeafInstance = depth + 1u == scratch.variableControlNestedPrefixCount ? control.ownerInstance
            : scratch.variableControlOuterPathChildren[depth].Handle();
        if (program->mode == harken::ContainerModeV1::SequenceQueue || program->mode == harken::ContainerModeV1::RandomQueue) {
            QueueRootPlan plan{};
            const QueueRootPlanRequest input{control.Invocation().worldGeneration, fingerprint,
                first->root.stableId, request.emitter, request.callerSeed, ticket};
            if (PrepareSharedQueueRootPlan(engine, *program, input, &plan) != QueueRootPlanStatus::Ok ||
                plan.frontier.initial.currentChildOrdinal != ordinal ||
                !PrepareFrontierQueueMode(engine, scratch, *service, *program, plan.frontier.initial,
                    plan.frontier.resetInitial, plan.frontier.next, plan.randomSeed,
                    plan.frontier.status == harken::QueueSequenceStepStatus::Successor)) return false;
        }
        previous = service;
        cursor = child->playable;
    }
    previous->frontierChildService = PlayableServiceReference(control);
    control.parentService = PlayableServiceReference(*previous);
    return true;
}

bool PrepareNestedVariableControlInitialResources(
    harken::Engine& engine,
    harken::EngineActionPlayScratch& scratch,
    harken::EnginePlayableServiceRow& parentService,
    harken::PlayableInstanceHandle owner,
    const harken::ContainerProgramViewV3* nestedProgram,
    std::uint64_t worldGeneration,
    harken::BankVersionToken fallbackBank,
    harken::BankVersionToken ownBank = {}) noexcept;

bool ConfigureNestedVariableControlInitialPolicy(
    harken::EnginePlayableServiceRow& service,
    const harken::EnginePlayableServiceRow& propertyRoot,
    harken::EngineActionPlayScratch& scratch, std::uint32_t policyIndex,
    const harken::ContainerProgramViewV3& program, VnEmitterHandle emitter,
    std::uint64_t startFrame, harken::LogicCommitSequence ticket) noexcept;

template <typename ResolveProgram>
bool PopulateNestedVariableControlInitialChildren(harken::Engine& engine,
    harken::EngineActionPlayScratch& scratch, std::uint64_t startFrame,
    const ResolveProgram& resolveProgram) noexcept {
    for (std::uint32_t policyIndex = 0; policyIndex < scratch.frontierPolicyCount; ++policyIndex) {
        const auto& node = scratch.storage.frontierPolicies[policyIndex];
        if (node.parentIndex == UINT32_MAX) continue;
        if (node.parentIndex >= policyIndex) return false;
        const auto& parentNode = scratch.storage.frontierPolicies[node.parentIndex];
        if (!parentNode.controlBank.Valid()) continue;
        auto* controller = engine.ResolvePlayableService(parentNode.service);
        if (controller == nullptr ||
            controller->variableControlChildCount >= controller->variableControlChildInstances.size()) return false;
        const auto slot = controller->variableControlChildCount++;
        controller->variableControlChildInstances[slot] = node.instance;
        controller->variableControlChildEpochs[slot] = node.instanceEpoch;
        controller->variableControlChildKinds[slot] = node.authored.kind == harken::PlayableKindV1::Container
            ? harken::PlayableKind::Container : node.authored.kind == harken::PlayableKindV1::Track
            ? harken::PlayableKind::Track : node.authored.kind == harken::PlayableKindV1::Segment
            ? harken::PlayableKind::Segment : harken::PlayableKind::Sound;
        if (node.continuousMember) {
            const auto* program = resolveProgram(parentNode.authored);
            if (program == nullptr || !AddVariableControlChildWeight(*controller,
                    node.occurrenceOrdinal, node.controlWeight, *program, startFrame, parentNode.controlBank)) return false;
        } else controller->variableControlDiscreteCurrentChildOrdinal = node.occurrenceOrdinal;
    }
    return true;
}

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

template <typename World>
bool ContainsCompositeSelection(const harken::Engine&, const harken::PlayableExecutionAuthority&, const World&,
    const harken::ContainerProgramViewV3&, std::uint32_t depth = 0) noexcept;

template <typename WorldView>
bool VariableControlHasDynamicScheduleChildren(harken::Engine& engine,
    const WorldView& world, const harken::ContainerProgramViewV3& program) noexcept {
    if constexpr (std::is_same_v<WorldView, harken::PackPlaybackView>)
        return ContainsCompositeSelection(engine, harken::PlayableExecutionAuthority::Pack(world), world, program);
    else return ContainsCompositeSelection(engine, harken::PlayableExecutionAuthority::Current(world), world, program);
}

template <typename WorldView>
harken::PlayableStartResult PrepareVariableControlInitialImpl(
    harken::Engine& engine,
    const WorldView& world,
    const harken::PackPartitionLease* packLease,
    const harken::PlayableStartRequest& request,
    const harken::ContainerProgramViewV3& program,
    const harken::DiscreteGridSelection* discrete,
    const harken::ContinuousGridWeight* continuous,
    std::uint32_t continuousCount,
    harken::BankVersionToken bank,
    harken::EnginePlayableServiceRow& row,
    harken::LogicCommitSequence provisionalTicket,
    const harken::PlayableRootMetadata& rootMetadata,
    harken::EngineActionPlayScratch* scratch,
    std::uint64_t admittedStartFrame,
    harken::EnginePlayableServiceRow* continuationParent = nullptr,
    const std::uint32_t* continuationPath = nullptr, std::uint32_t continuationPathCount = 0,
    bool pendingImmediateLane = false,
    harken::VariableReadCutRef* initialVariableCut = nullptr,
    harken::VariablePlaybackOrder initialVariableOrder = {},
    const harken::SelectionPathNodeV1* continuationNodes = nullptr,
    const harken::PlayableInstanceHandle* continuationInstances = nullptr,
    const ScheduleContainerInitialContext* schedule = nullptr,
    ContainerPreparationContext* schedulePreparation = nullptr,
    const harken::EngineActionPlayScratch* privateScheduleOwner = nullptr) noexcept {
    harken::PlayableStartResult result{};
    if (schedule != nullptr && (schedule->parent == nullptr ||
        !schedule->parent->InvocationValid() || continuationParent != nullptr ||
        scratch == nullptr ||
        schedule->ordinals.size() != schedule->trackIds.size() ||
        schedule->ordinals.size() > harken::kSelectionPathNodeCapacity ||
        schedule->propertyRoot.stableId == VnObjectId{})) {
        result.status = harken::PlayableStartStatus::InvalidInput;
        return result;
    }
    const bool discreteSidePresent = program.discreteRowCount != 0;
    const bool continuousSidePresent = program.continuousRowCount != 0;
    const bool haveDiscrete = discrete != nullptr && discrete->matched;
    const auto capturedReader = initialVariableCut != nullptr && initialVariableCut->Valid()
        ? engine.variables.ReadCutReader(*initialVariableCut) : harken::VariableReadCutReader{};
    const auto* initialVariables = capturedReader.read != nullptr ? &capturedReader : nullptr;
    if (scratch == nullptr || scratch->prepared || !bank.Valid() ||
        (!discreteSidePresent && !continuousSidePresent) ||
        continuousCount > program.maxActiveRows ||
        program.maxActiveRows >
            engine.config.maxVariableControlActiveRows ||
        program.maxLiveRows > engine.config.maxVariableControlLiveRows) {
        result.status = continuousCount > program.maxActiveRows ||
                                program.maxActiveRows >
                                    engine.config.
                                        maxVariableControlActiveRows ||
                                program.maxLiveRows >
                                    engine.config.maxVariableControlLiveRows
            ? harken::PlayableStartStatus::Capacity
            : harken::PlayableStartStatus::InvalidInput;
        return result;
    }

    // Preparation runs on the control thread. Recursive Track/VC children must
    // own separate temporary frontiers without stacking full leaf/path arrays.
    struct MaterializationWorkspace {
        MaterializedScheduleSet discrete;
        MaterializedScheduleSet current;
        std::array<MaterializedScheduleLeaf, harken::kMaxKnownScheduleLeaves> continuous;
    };
    auto materialization = engine.forcePreparedScheduleAllocationFailureForTest
        ? std::unique_ptr<MaterializationWorkspace>{}
        : std::unique_ptr<MaterializationWorkspace>(new (std::nothrow) MaterializationWorkspace{});
    if (!materialization) {
        if (!engine.forcePreparedScheduleAllocationFailureForTest)
            harken::detail::RecordLogicAllocFailure(harken::detail::LogicAllocSite::CapturedScheduleVoices);
        result.status = harken::PlayableStartStatus::Capacity;
        return result;
    }

    if (schedule != nullptr && !scratch->variableControlNested) {
        scratch->variableControlParentInstance = schedule->parent->ownerInstance;
        scratch->variableControlParentEpoch = schedule->parent->ownerEpoch;
        scratch->variableControlExternalRootOwned = true;
    }
    // Own only selections acquired here until the complete VC rollback takes
    // over. Outer continuation trees retain their existing cancellation owner.
    struct EarlySelectionGuard {
        harken::Engine& engine;
        harken::EngineActionPlayScratch& scratch;
        std::uint32_t initialCount;
        std::uint64_t generation;
        bool transferred = false;
        ~EarlySelectionGuard() {
            if (transferred || scratch.storage.generation != generation ||
                scratch.storage.phase == harken::EngineFrontierAttemptPhase::Free) return;
            while (scratch.selectionPlayCount > initialCount) {
                auto& selection = scratch.selectionPlays[scratch.selectionPlayCount - 1u];
                if (selection.Valid() && engine.selectionMemory.CancelPreparedPlay(&selection) !=
                        harken::SelectionMemoryStatusV1::Ok) {
                    scratch.storage.phase = harken::EngineFrontierAttemptPhase::Quarantined;
                    engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
                    return;
                }
                --scratch.selectionPlayCount;
            }
        }
    } earlySelections{engine, *scratch, scratch->selectionPlayCount, scratch->storage.generation};
    harken::PlayableRefV1 propertyRoot = request.root;
    const std::uint32_t* propertyPrefix = continuationPath;
    std::uint32_t propertyPrefixCount = continuationPathCount;
    if (continuationParent != nullptr) propertyRoot = continuationParent->root;
    else if (scratch->variableControlNested) {
        if (!ResolveVariableControlOuterPropertyRoot(world, *scratch, propertyRoot)) {
            result.status = harken::PlayableStartStatus::InvalidInput;
            return result;
        }
        propertyPrefix = scratch->variableControlNestedPrefixOrdinals.data();
        propertyPrefixCount = scratch->variableControlNestedPrefixCount;
    }
    if (propertyPrefixCount > row.selectedChildOrdinals.Capacity() ||
        (propertyPrefixCount != 0 && (propertyPrefix == nullptr ||
            (continuationParent != nullptr && (continuationNodes == nullptr || continuationInstances == nullptr))))) {
        result.status = harken::PlayableStartStatus::InvalidInput;
        return result;
    }
    const std::uint64_t cutoff = engine.timelinePool.PublishCutoffFrame();
    const std::uint64_t observedFrame =
        engine.mixer.BlocksRendered() >
                UINT64_MAX / engine.config.blockFrames
            ? UINT64_MAX
            : engine.mixer.BlocksRendered() * engine.config.blockFrames;
    const std::uint64_t leadQuanta = std::max<std::uint64_t>(
        1u, engine.timelinePool.PublishLeadQuanta());
    const std::uint64_t leadFrames =
        leadQuanta > UINT64_MAX / engine.config.blockFrames
            ? UINT64_MAX
            : leadQuanta * engine.config.blockFrames;
    const std::uint64_t futureFrame =
        observedFrame > UINT64_MAX - leadFrames
            ? UINT64_MAX
            : observedFrame + leadFrames;
    const std::uint64_t startFrame = admittedStartFrame != 0
        ? admittedStartFrame : std::max(cutoff, futureFrame);
    std::uint64_t initialEndFrame = schedule == nullptr ? UINT64_MAX : schedule->endFrame;
    if (continuationParent != nullptr) {
        harken::EngineNaturalClipDeadline inherited{};
        if (!CaptureInheritedNaturalClipDeadline(engine, continuationParent,
                continuationParent->ownerInstance, &inherited)) {
            result.status = harken::PlayableStartStatus::InvalidInput;
            return result;
        }
        if (!inherited.Empty()) initialEndFrame = std::min(initialEndFrame, inherited.frame);
    }
    const std::uint64_t initialEndOffset = initialEndFrame == UINT64_MAX ? UINT64_MAX
        : initialEndFrame > startFrame ? initialEndFrame - startFrame : 0;
    std::array<std::uint8_t, 65> dynamicScheduleChildren{};
    std::array<std::uint32_t, 65> dynamicScheduleOrdinals{};
    auto& discreteSchedule = materialization->discrete;
    MaterializedScheduleCompletion logicalCompletion{};
    std::array<std::uint64_t, 64> continuousLogicalOffsets{};
    std::array<bool, 64> continuousHasLogicalCompletion{};
    const bool nativeSelectionDomain = schedulePreparation != nullptr &&
        scratch->storage.initialSelection.attemptGeneration != 0;
    const std::uint64_t selectionEventBase64 = schedule != nullptr || nativeSelectionDomain
        ? scratch->storage.initialSelection.identity.eventBegin
        : rootMetadata.actionFiring == 0 ? 0 :
            static_cast<std::uint64_t>(rootMetadata.actionExecutionOrdinal) * scratch->selectionPlays.size();
    if (selectionEventBase64 > UINT32_MAX - scratch->selectionPlays.size()) {
        result.status = harken::PlayableStartStatus::Capacity;
        return result;
    }
    auto selectionEventBase = static_cast<std::uint32_t>(selectionEventBase64);
    if (scratch->storage.initialSelection.attemptGeneration != 0) {
        const auto& context = scratch->storage.initialSelection;
        if (!context.BoundFor(scratch->storage.generation) || !context.prefixSealed ||
            context.identity.ticket != provisionalTicket || context.identity.eventBegin != selectionEventBase) {
            result.status = harken::PlayableStartStatus::InvalidInput;
            return result;
        }
        selectionEventBase = context.identity.eventBegin;
    }
    const auto isNestedContainer = [&](std::uint32_t ordinal) {
        const auto* child = FindQueueChild(program, ordinal);
        return child != nullptr && child->playable.kind == harken::PlayableKindV1::Container;
    };
    const bool sharedNestedPaths = static_cast<std::uint32_t>(haveDiscrete) + continuousCount > 1u ||
        (haveDiscrete && isNestedContainer(discrete->childStableOrdinal)) ||
        (continuousCount != 0 && std::any_of(continuous, continuous + continuousCount,
            [&](const auto& selected) { return isNestedContainer(selected.childStableOrdinal); }));
    const bool croppedNativeChildren = schedule != nullptr && schedule->sourceOffsetFrames != 0 &&
        schedulePreparation != nullptr && !pendingImmediateLane;
    const auto nativeContainerPathSupported = [&](auto&& self,
        const harken::PlayableRefV1& ref, std::uint32_t depth) noexcept -> bool {
        const auto* nested = FindVariableControlNestedContainer(world, ref);
        if (depth >= harken::kSelectionPathNodeCapacity || nested == nullptr) return false;
        if (nested->mode == harken::ContainerModeV1::VariableControl) return true;
        if (nested->mode == harken::ContainerModeV1::SequenceQueue ||
            nested->mode == harken::ContainerModeV1::RandomQueue) {
            if ((schedule != nullptr && schedule->parent &&
                (((schedule->parent->queueMode || scratch->queueSignalEntryOwner.Valid()) &&
                  schedule->parent->Invocation().actionFiring != 0) ||
                 (schedule->parent->scheduleAggregate && std::any_of(nested->children,
                     nested->children + nested->childCount, [](const auto& item) {
                         return item.playable.kind == harken::PlayableKindV1::Container;
                     })))) ||
                VariableControlHasDynamicScheduleChildren(engine, world, *nested)) return true;
        }
        if (schedule != nullptr && HasMusicScheduleAncestor(engine, *schedule->parent) &&
            (nested->mode == harken::ContainerModeV1::SequenceQueue ||
             nested->mode == harken::ContainerModeV1::RandomQueue)) return true;
        if (nested->mode != harken::ContainerModeV1::Random && nested->mode != harken::ContainerModeV1::Sequence)
            return false;
        if (ReadPlayableLoopCount(world, nested->containerStableId) != 1 &&
            (depth != 0 || std::any_of(nested->children, nested->children + nested->childCount,
                [](const auto& child) { return child.playable.kind != harken::PlayableKindV1::Sound; }))) return false;
        for (std::uint32_t index = 0; index < nested->childCount; ++index) {
            const auto& child = nested->children[index].playable;
            if (child.kind == harken::PlayableKindV1::Container && !self(self, child, depth + 1u)) return false;
        }
        return true;
    };
    const auto needsRollingSchedule = [&](const MaterializedScheduleSet& set) noexcept {
        const auto horizon = engine.timelinePool.WindowEndFrame();
        return std::any_of(set.leaves.begin(), set.leaves.begin() + set.leafCount, [&](const auto& leaf) {
            return leaf.startOffsetFrames && (admittedStartFrame >= horizon || leaf.startOffsetFrames >= horizon - admittedStartFrame);
        });
    };
    const auto nativeContainerSupported = [&](const harken::PlayableRefV1& ref) noexcept {
        // Queue paths retain their existing zero-offset frontier transaction
        // until clip-local positioning can preserve its current/retiring owners.
        return nativeContainerPathSupported(nativeContainerPathSupported, ref, 0);
    };
    if (haveDiscrete) {
        const auto* selected =
            FindQueueChild(program, discrete->childStableOrdinal);
        const bool nestedContainer =
            selected != nullptr &&
            selected->playable.kind == harken::PlayableKindV1::Container;
        if (croppedNativeChildren && nestedContainer && !nativeContainerSupported(selected->playable)) {
            result.status = harken::PlayableStartStatus::CapabilityUnavailable;
            return result;
        }
        const auto hasComposite = [&]() noexcept {
            const auto* nested = nestedContainer ? FindVariableControlNestedContainer(world, selected->playable) : nullptr;
            if (nested == nullptr) return false;
            if constexpr (std::is_same_v<WorldView, harken::PackPlaybackView>)
                return ContainsCompositeSelection(engine, harken::PlayableExecutionAuthority::Pack(world), world, *nested);
            else return ContainsCompositeSelection(engine, harken::PlayableExecutionAuthority::Current(world), world, *nested);
        };
        const bool nativeContainer = nestedContainer && schedulePreparation != nullptr &&
            (schedule != nullptr || hasComposite()) && !pendingImmediateLane && nativeContainerSupported(selected->playable);
        const bool preparedNested = nestedContainer && !croppedNativeChildren && !nativeContainer &&
            PrepareVariableControlFrontierSelection(
                engine, world, request, program, discrete->childStableOrdinal,
                provisionalTicket, *scratch, selectionEventBase, discreteSchedule, initialVariables);
        const ScheduleMaterializeStatus status = croppedNativeChildren || nativeContainer
            ? ScheduleMaterializeStatus::Dynamic : nestedContainer
            ? (preparedNested ? ScheduleMaterializeStatus::Ok
                              : ScheduleMaterializeStatus::Dynamic)
            : MaterializeVariableControlDiscreteSchedule(
                  world, program, discrete->childStableOrdinal,
                  engine.config.mixRate.SampleRate(), &discreteSchedule);
        const bool dynamicSchedule = (status == ScheduleMaterializeStatus::Dynamic ||
            (status == ScheduleMaterializeStatus::Ok && !nestedContainer && needsRollingSchedule(discreteSchedule))) &&
            schedulePreparation != nullptr && !pendingImmediateLane && selected != nullptr &&
            (selected->playable.kind == harken::PlayableKindV1::Sound ||
             selected->playable.kind == harken::PlayableKindV1::Track ||
             selected->playable.kind == harken::PlayableKindV1::Segment ||
             (nativeContainer && selected->playable.kind == harken::PlayableKindV1::Container));
        if (dynamicSchedule) {
            discreteSchedule.leafCount = 0;
            discreteSchedule.hasZeroWorkCompletion = false;
            discreteSchedule.zeroWorkCompletionOffsetFrames = 0;
            dynamicScheduleChildren[0] = 1;
            dynamicScheduleOrdinals[0] = discrete->childStableOrdinal;
        }
        if (!dynamicSchedule && status != ScheduleMaterializeStatus::Ok &&
            status != ScheduleMaterializeStatus::ZeroWork) {
            result.status = status == ScheduleMaterializeStatus::Capacity
                ? harken::PlayableStartStatus::Capacity
                : harken::PlayableStartStatus::CapabilityUnavailable;
            return result;
        }
        if (initialEndOffset != UINT64_MAX)
            LimitInitialScheduleToClipEnd(discreteSchedule, initialEndOffset);
        if (discreteSchedule.hasZeroWorkCompletion) {
            RecordZeroWorkCompletion(
                &logicalCompletion,
                discreteSchedule.zeroWorkCompletionOffsetFrames);
        }
    }
    const std::uint32_t discreteCount = discreteSchedule.leafCount;
    // Continuous rows own one top-level child each, but a Track/Segment child
    // contributes every materialized Sound leaf to the VariableControl side.
    // Keep the top-level row count separate from the flattened member count so
    // lifecycle ownership and weight matching retain the authored row shape.
    // Keep only the flattened continuous frontier. Materializing one full
    // schedule set per authored row creates a multi-megabyte stack frame
    // because each set reserves the complete leaf/path capacity.
    auto& continuousLeaves = materialization->continuous;
    std::array<std::uint32_t, 64> continuousLeafOffsets{};
    std::array<std::uint32_t, 64> continuousLeafCounts{};
    std::array<std::uint32_t, harken::kMaxKnownScheduleLeaves>
        leafChildIndices{};
    std::uint32_t continuousLeafCount = 0;
    for (std::uint32_t rowIndex = 0; rowIndex < continuousCount;
         ++rowIndex) {
        const auto* selected = FindQueueChild(
            program, continuous[rowIndex].childStableOrdinal);
        if (selected == nullptr) {
            result.status = harken::PlayableStartStatus::InvalidInput;
            return result;
        }
        auto& materialized = materialization->current;
        materialized.leafCount = 0;
        materialized.hasZeroWorkCompletion = false;
        materialized.zeroWorkCompletionOffsetFrames = 0;
        for (auto& leaf : materialized.leaves) leaf = {};
        ScheduleMaterializeStatus status = ScheduleMaterializeStatus::Invalid;
        const bool nativeContainer = selected->playable.kind == harken::PlayableKindV1::Container &&
            (schedule != nullptr || VariableControlHasDynamicScheduleChildren(engine, world, program)) &&
            schedulePreparation != nullptr && !pendingImmediateLane && nativeContainerSupported(selected->playable);
        if (croppedNativeChildren || nativeContainer) {
            if (selected->playable.kind == harken::PlayableKindV1::Container &&
                !nativeContainerSupported(selected->playable)) {
                result.status = harken::PlayableStartStatus::CapabilityUnavailable;
                return result;
            }
            status = ScheduleMaterializeStatus::Dynamic;
        } else if (selected->playable.kind == harken::PlayableKindV1::Sound) {
            status = MaterializeVariableControlSoundChildSchedule(
                program, continuous[rowIndex].childStableOrdinal,
                &materialized);
        } else if (selected->playable.kind ==
                   harken::PlayableKindV1::Container) {
            status = PrepareVariableControlFrontierSelection(
                         engine, world, request, program, continuous[rowIndex].childStableOrdinal,
                         provisionalTicket, *scratch, selectionEventBase, materialized, initialVariables, true)
                         ? ScheduleMaterializeStatus::Ok
                         : ScheduleMaterializeStatus::Dynamic;
        } else {
            if constexpr (std::is_same_v<WorldView, harken::PackPlaybackView>) {
                status = MaterializeContainerChildSchedule(
                    world, program, continuous[rowIndex].childStableOrdinal,
                    engine.config.mixRate.SampleRate(),
                    engine.config.maxKnownScheduleLeaves,
                    harken::kSelectionPathNodeCapacity,
                    &materialized);
            } else {
                status = MaterializeContainerChildSchedule(
                    world, program, continuous[rowIndex].childStableOrdinal,
                    engine.config.mixRate.SampleRate(),
                    &materialized);
            }
        }
        if (initialEndOffset != UINT64_MAX &&
            (status == ScheduleMaterializeStatus::Ok || status == ScheduleMaterializeStatus::ZeroWork))
            LimitInitialScheduleToClipEnd(materialized, initialEndOffset);
        const bool dynamicSchedule = (status == ScheduleMaterializeStatus::Dynamic ||
            (status == ScheduleMaterializeStatus::Ok && selected->playable.kind != harken::PlayableKindV1::Container &&
             needsRollingSchedule(materialized))) &&
            schedulePreparation != nullptr && !pendingImmediateLane &&
            (selected->playable.kind == harken::PlayableKindV1::Sound ||
             selected->playable.kind == harken::PlayableKindV1::Track ||
             selected->playable.kind == harken::PlayableKindV1::Segment ||
             (nativeContainer && selected->playable.kind == harken::PlayableKindV1::Container));
        if (dynamicSchedule) {
            materialized.leafCount = 0;
            materialized.hasZeroWorkCompletion = false;
            materialized.zeroWorkCompletionOffsetFrames = 0;
            const auto top = static_cast<std::uint32_t>(haveDiscrete) + rowIndex;
            dynamicScheduleChildren[top] = 1;
            dynamicScheduleOrdinals[top] = continuous[rowIndex].childStableOrdinal;
        }
        if ((!dynamicSchedule && status != ScheduleMaterializeStatus::Ok &&
             status != ScheduleMaterializeStatus::ZeroWork) ||
            (materialized.leafCount == 0 && !dynamicSchedule &&
             !materialized.hasZeroWorkCompletion &&
             !(sharedNestedPaths &&
               selected->playable.kind == harken::PlayableKindV1::Container)) ||
            continuousLeafCount >
                harken::kMaxKnownScheduleLeaves -
                    materialized.leafCount ||
            continuousLeafCount + materialized.leafCount >
                harken::kMaxKnownScheduleLeaves) {
            result.status = status == ScheduleMaterializeStatus::Capacity ||
                                    continuousLeafCount +
                                            materialized.leafCount >
                                        engine.config
                                            .maxVariableControlLiveRows
                                ? harken::PlayableStartStatus::Capacity
                                : harken::PlayableStartStatus::CapabilityUnavailable;
            return result;
        }
        if (materialized.hasZeroWorkCompletion) {
            RecordZeroWorkCompletion(
                &logicalCompletion,
                materialized.zeroWorkCompletionOffsetFrames);
            continuousHasLogicalCompletion[rowIndex] = true;
            continuousLogicalOffsets[rowIndex] =
                materialized.zeroWorkCompletionOffsetFrames;
        }
        continuousLeafOffsets[rowIndex] = continuousLeafCount;
        continuousLeafCounts[rowIndex] = materialized.leafCount;
        std::copy_n(materialized.leaves.begin(), materialized.leafCount,
                    continuousLeaves.begin() + continuousLeafCount);
        for (std::uint32_t leaf = 0; leaf < materialized.leafCount; ++leaf) {
            leafChildIndices[discreteCount + continuousLeafCount + leaf] =
                static_cast<std::uint32_t>(haveDiscrete) + rowIndex;
        }
        continuousLeafCount += materialized.leafCount;
    }
    const std::uint32_t memberCount = discreteCount + continuousLeafCount;
    if (memberCount > harken::kMaxKnownScheduleLeaves) {
        result.status = harken::PlayableStartStatus::Capacity;
        return result;
    }
    if (!engine.PrepareNativeVoiceSide(*scratch, false, memberCount)) {
        result.status = harken::PlayableStartStatus::Backpressure;
        return result;
    }
    // Materialized composite children may contribute several leaves, but one
    // VariableControl decision still owns one selected playable subtree.
    const std::uint32_t childCount =
        static_cast<std::uint32_t>(haveDiscrete) + continuousCount;
    // Count the selected children and their materialized paths before any
    // child token address is handed to an owner or to the tree executor.
    std::uint64_t treeRows = childCount + static_cast<std::uint64_t>(scratch->frontierPolicyCount);
    for (std::uint32_t index = 0; index < memberCount; ++index) {
        const auto& leaf = index < discreteCount ? discreteSchedule.leaves[index]
            : continuousLeaves[index - discreteCount];
        if (leaf.frontierPolicyIndex != UINT32_MAX || leaf.selectionCount == 0) continue;
        const auto* selected = FindQueueChild(program, leaf.selectedOrdinals[0]);
        if (selected != nullptr && selected->playable.kind == harken::PlayableKindV1::Container)
            treeRows += leaf.selectionCount;
    }
    treeRows += memberCount + 1u;
    if (treeRows > UINT32_MAX ||
        (engine.actionPlayScratch.PreparedUseActive() &&
            (!scratch->storage.FitsControlTree(static_cast<std::uint32_t>(treeRows)) ||
             scratch->storage.ownerLedger.DomainCapacity(harken::FrontierOwnerKind::Voice) < memberCount)) ||
        !scratch->storage.ownerLedger.PrepareDomain(harken::FrontierOwnerKind::Voice, memberCount) ||
        !scratch->storage.PrepareControlChildren(static_cast<std::uint32_t>(treeRows)) ||
        !scratch->playableTreeExecutor.PrepareReservationCount(static_cast<std::uint32_t>(treeRows)) ||
        !scratch->storage.ownerLedger.PrepareDomain(harken::FrontierOwnerKind::Mode,
            static_cast<std::uint32_t>(treeRows))) {
        result.status = harken::PlayableStartStatus::Backpressure;
        return result;
    }
    for (std::uint32_t index = 0; index < memberCount; ++index) {
        MaterializedScheduleLeaf materialized{};
        std::uint32_t continuousRowIndex = UINT32_MAX;
        if (index < discreteCount) {
            materialized = discreteSchedule.leaves[index];
        } else {
            const std::uint32_t childIndex = leafChildIndices[index];
            continuousRowIndex = childIndex -
                static_cast<std::uint32_t>(haveDiscrete);
            const std::uint32_t offset =
                continuousLeafOffsets[continuousRowIndex];
            const std::uint32_t leafIndex =
                index - discreteCount - offset;
            if (leafIndex >= continuousLeafCounts[continuousRowIndex]) {
                result.status = harken::PlayableStartStatus::InvalidInput;
                return result;
            }
            materialized = continuousLeaves[offset + leafIndex];
        }
        if (propertyPrefixCount != 0) {
            if (propertyPrefix == nullptr || propertyPrefixCount >
                    materialized.selectedOrdinals.size() - materialized.selectionCount) {
                result.status = harken::PlayableStartStatus::Capacity;
                return result;
            }
            std::move_backward(materialized.selectedOrdinals.begin(),
                materialized.selectedOrdinals.begin() + materialized.selectionCount,
                materialized.selectedOrdinals.begin() + materialized.selectionCount + propertyPrefixCount);
            std::move_backward(materialized.pathTrackIds.begin(),
                materialized.pathTrackIds.begin() + materialized.selectionCount,
                materialized.pathTrackIds.begin() + materialized.selectionCount + propertyPrefixCount);
            std::fill_n(materialized.pathTrackIds.begin(), propertyPrefixCount, VnObjectId{});
            std::copy_n(propertyPrefix, propertyPrefixCount, materialized.selectedOrdinals.begin());
            materialized.selectionCount += propertyPrefixCount;
        }
        if (schedule != nullptr && schedule->endFrame != UINT64_MAX) {
            const auto available = schedule->endFrame > schedule->startFrame
                ? schedule->endFrame - schedule->startFrame : 0;
            if (materialized.startOffsetFrames >= available) {
                result.status = harken::PlayableStartStatus::InvalidInput;
                return result;
            }
            materialized.endOffsetFrames = std::min(materialized.endOffsetFrames, available);
        }
        const auto leafPropertyRoot = schedule == nullptr ? propertyRoot : schedule->propertyRoot;
        if (schedule != nullptr && !schedule->ordinals.empty()) {
            const auto prefixCount = schedule->ordinals.size();
            if (prefixCount > materialized.selectedOrdinals.size() - materialized.selectionCount) {
                result.status = harken::PlayableStartStatus::Capacity;
                return result;
            }
            std::move_backward(materialized.selectedOrdinals.begin(),
                materialized.selectedOrdinals.begin() + materialized.selectionCount,
                materialized.selectedOrdinals.begin() + materialized.selectionCount + prefixCount);
            std::move_backward(materialized.pathTrackIds.begin(),
                materialized.pathTrackIds.begin() + materialized.selectionCount,
                materialized.pathTrackIds.begin() + materialized.selectionCount + prefixCount);
            std::copy(schedule->ordinals.begin(), schedule->ordinals.end(), materialized.selectedOrdinals.begin());
            std::copy(schedule->trackIds.begin(), schedule->trackIds.end(), materialized.pathTrackIds.begin());
            materialized.selectionCount += static_cast<std::uint32_t>(prefixCount);
        }
        PreparedScheduleLeafStart source{};
        harken::PlayableStartStatus status = harken::PlayableStartStatus::InvalidInput;
        if constexpr (std::is_same_v<WorldView, harken::PackPlaybackView>) {
            if (packLease == nullptr) {
                result.status = harken::PlayableStartStatus::InvalidInput;
                return result;
            }
            status = BuildScheduleLeafStart(
                engine, world, leafPropertyRoot, materialized, *packLease,
                &source, true);
        } else {
            status = BuildScheduleLeafStart(
                engine, world, leafPropertyRoot, materialized, &source, true);
        }
        if (status != harken::PlayableStartStatus::Accepted) {
            result.status = status;
            return result;
        }
        if (index >= discreteCount) {
            const float weight = continuous[continuousRowIndex].weight;
            if (!std::isfinite(weight) || weight < 0.0f) {
                result.status = harken::PlayableStartStatus::InvalidInput;
                return result;
            }
            // All leaves from one authored continuous row participate in the
            // same weight group during retarget matching.
            source.occurrenceOrdinal =
                continuous[continuousRowIndex].childStableOrdinal;
        }
        source.voice.target.programSemanticFingerprint = program.programSemanticFingerprint;
        source.voice.target.subjectId = source.leaf.stableId;
        source.voice.target.occurrenceOrdinal = source.occurrenceOrdinal;
        harken::EngineActionPlayScratch::NativeVoiceSide::CapturedInput* captured = nullptr;
        result.status = PrepareNativeVoiceCapture(engine, *scratch, false, index, source.voice, &captured);
        if (result.status != harken::PlayableStartStatus::Accepted) return result;
    }

    std::uint64_t zeroWorkCompletionFrame = 0;
    std::uint64_t discreteZeroWorkCompletionFrame = 0;
    if (!ResolveZeroWorkCompletionFrame(
            logicalCompletion, startFrame, &zeroWorkCompletionFrame) ||
        !ResolveZeroWorkCompletionFrame(
            discreteSchedule, startFrame,
            &discreteZeroWorkCompletionFrame)) {
        result.status = harken::PlayableStartStatus::CapabilityUnavailable;
        return result;
    }
    const std::uint32_t initialEnvelopeFrames =
        program.envelopeFrames == 0 ? 2u : program.envelopeFrames;
    const bool hasCadencedSide = (continuousSidePresent && program.continuousAxisCount != 0 && program.continuousTiming == 1) ||
        (discreteSidePresent && program.discreteTiming == 1);
    if (hasCadencedSide &&
        (initialEnvelopeFrames < 2u ||
         startFrame > UINT64_MAX - initialEnvelopeFrames ||
         program.evaluationPeriodFrames == 0 ||
         startFrame > UINT64_MAX - program.evaluationPeriodFrames)) {
        result.status = harken::PlayableStartStatus::InvalidInput;
        return result;
    }
    const bool laneEntry = pendingImmediateLane;
    const std::uint32_t groupCount =
        static_cast<std::uint32_t>(haveDiscrete) +
        static_cast<std::uint32_t>(continuousCount != 0);
    if (memberCount != 0) {
        if (!laneEntry && engine.timelinePool.PreflightSingleEventTransactions(
                startFrame, memberCount + groupCount + 1u,
                engine.timelinePool.PublishCutoffFrame()) !=
            harken::ReserveRefusal::None) {
            result.status = harken::PlayableStartStatus::Backpressure;
            return result;
        }
        const auto captures = scratch->voiceStarts.Captures();
        result.status = PreflightScheduleLeafStartsImpl(engine,
            [&](std::uint32_t index) {
                const auto& leaf = index < discreteCount ? discreteSchedule.leaves[index]
                    : continuousLeaves[index - discreteCount];
                return ScheduleLeafStartBorrow{leaf.startOffsetFrames, leaf.endOffsetFrames,
                    index >= discreteCount, captures[index].voice};
            }, [&](std::uint32_t index) { return captures[index].voice.Input().effects; },
            memberCount, startFrame,
            engine.config.maxKnownScheduleLeaves +
                engine.config.maxVariableControlActiveRows,
            laneEntry);
        if (result.status != harken::PlayableStartStatus::Accepted) {
            return result;
        }
    }
    if (!engine.armGroups.PrepareAvailable(groupCount)) {
        result.status = harken::PlayableStartStatus::Capacity;
        return result;
    }
    if (!laneEntry && groupCount != 0 &&
        engine.timelinePool.PreflightScheduleGroupSlices(
            startFrame, groupCount) !=
            harken::ScheduleGroupReserveStatus::Committed) {
        result.status = harken::PlayableStartStatus::Backpressure;
        return result;
    }

    const bool executorOwnsRoot = (scratch->variableControlParentInstance == 0 || scratch->variableControlExternalRootOwned);
    auto* borrowedRoot = schedule == nullptr ? nullptr : schedule->preparedRoot;
    auto& preparedRoot = borrowedRoot != nullptr ? *borrowedRoot : scratch->instance;
    const auto parentInstance = scratch->variableControlNested ? scratch->variableControlParentInstance :
        schedule != nullptr ? schedule->parent->ownerInstance : scratch->variableControlParentInstance;
    if (borrowedRoot != nullptr && (!executorOwnsRoot || schedule->preparedRootOwnedFlag == nullptr ||
            *schedule->preparedRootOwnedFlag != 0 || !preparedRoot.Valid() ||
            preparedRoot.Parent() != parentInstance || !engine.playableInstances.IsPrepared(preparedRoot.Handle()))) {
        result.status = harken::PlayableStartStatus::InvalidInput;
        return result;
    }

    const auto cancelPreparedRoot = [&]() noexcept {
        if (scratch->variableControlControllerRow.Valid() &&
            !engine.containerPlayback.Cancel(&scratch->variableControlControllerRow)) return false;
        if (executorOwnsRoot) return scratch->playableTreeExecutor.Cancel(engine.playableInstances);
        return engine.playableInstances.CancelPrepared(&preparedRoot);
    };
    if (borrowedRoot == nullptr && !engine.playableInstances.PrepareAcquire(
            harken::PlayableKind::Container, parentInstance, &preparedRoot,
            request.playbackRequest, request.emitterOrigin)) {
        result.status = harken::PlayableStartStatus::Capacity;
        return result;
    }
    if (executorOwnsRoot) {
        if (!scratch->playableTreeExecutor.AdoptPreparedInstance(engine.playableInstances, &preparedRoot)) {
            if (borrowedRoot == nullptr) (void)engine.playableInstances.CancelPrepared(&preparedRoot);
            result.status = harken::PlayableStartStatus::Capacity;
            return result;
        }
        if (borrowedRoot != nullptr) {
            scratch->storage.schedulePreparedRoot = borrowedRoot;
            *schedule->preparedRootOwnedFlag = 1;
        }
    }
    auto* serviceParent = schedule == nullptr ? continuationParent : schedule->parent;
    const auto serviceMetadata = PreparedServiceMetadata(rootMetadata, serviceParent);
    if (!(executorOwnsRoot ? scratch->playableTreeExecutor.SetPreparedRootMetadata(engine.playableInstances, serviceMetadata)
                         : engine.playableInstances.SetPreparedRootMetadata(preparedRoot, serviceMetadata))) {
        (void)cancelPreparedRoot();
        result.status = harken::PlayableStartStatus::Capacity;
        return result;
    }
    ObservePreparedContent(engine, preparedRoot, MonitorContentFor(world, request.root));
    const harken::PlayableInstanceHandle instance = preparedRoot.Handle();
    if (!engine.containerPlayback.Prepare(engine.playableInstances,
            instance, preparedRoot.ScheduleEpoch(), program.containerStableId,
            program.programSemanticFingerprint, static_cast<std::uint8_t>(program.mode),
            1u, &scratch->variableControlControllerRow)) {
        (void)cancelPreparedRoot();
        result.status = harken::PlayableStartStatus::Capacity;
        return result;
    }
    if (childCount > scratch->variableControlChildren.size()) {
        (void)cancelPreparedRoot();
        result.status = harken::PlayableStartStatus::Capacity;
        return result;
    }
    if (!PreparePlayableServiceRow(engine, row, instance, preparedRoot.ScheduleEpoch(),
            serviceParent == nullptr ? nullptr : &serviceParent->Invocation(),
            &scratch->variableControlOwnerContext, &scratch->storage, serviceParent)) {
        (void)cancelPreparedRoot();
        result.status = harken::PlayableStartStatus::Capacity;
        return result;
    }
    scratch->row = &row;
    scratch->variableControl = true;
    earlySelections.transferred = true;
    row.root = request.root;
    if (serviceParent != nullptr) {
        row.parentService = PlayableServiceReference(*serviceParent);
    }
    if (propertyPrefixCount != 0) {
        row.VariableControlPropertyRoot() = propertyRoot;
        row.selectionCount = propertyPrefixCount;
        std::copy_n(propertyPrefix, propertyPrefixCount, row.selectedChildOrdinals.begin());
        row.containerInstanceCount = propertyPrefixCount;
        if (continuationParent != nullptr) {
            std::copy_n(continuationNodes, propertyPrefixCount, row.selectionPath.begin());
            std::copy_n(continuationInstances, propertyPrefixCount, row.containerInstances.begin());
        } else {
            std::copy_n(scratch->variableControlNestedPrefixPath.begin(), propertyPrefixCount, row.selectionPath.begin());
            for (std::uint32_t index = 0; index < propertyPrefixCount; ++index)
                row.containerInstances[index] = index == 0 ? scratch->variableControlOuterRoot.Handle()
                    : scratch->variableControlOuterPathChildren[index - 1u].Handle();
        }
    }
    row.rootInstance = instance;
    row.startFrame = startFrame;
    row.pendingImmediateEntry = laneEntry;
    SetPendingImmediateEntryWork(engine, row, laneEntry || row.queueTimingPending);
    row.hasZeroWorkCompletion = logicalCompletion.hasZeroWorkCompletion;
    row.zeroWorkCompletionFrame = zeroWorkCompletionFrame;
    row.variableControlDiscreteHasZeroWorkCompletion =
        discreteSchedule.hasZeroWorkCompletion;
    row.variableControlDiscreteZeroWorkCompletionFrame =
        discreteZeroWorkCompletionFrame;
    for (std::uint32_t index = 0; index < continuousCount; ++index) {
        if (!continuousHasLogicalCompletion[index]) continue;
        if (continuousLogicalOffsets[index] > UINT64_MAX - startFrame ||
            row.variableControlContinuousLogicalCount >=
                row.variableControlContinuousLogicalOrdinals.size()) {
            scratch->row = &row;
            scratch->variableControl = true;
            (void)CancelPreparedVariableControlInitial(engine, scratch);
            result.status = harken::PlayableStartStatus::CapabilityUnavailable;
            return result;
        }
        const std::uint32_t marker =
            row.variableControlContinuousLogicalCount++;
        row.variableControlContinuousLogicalOrdinals[marker] =
            continuous[index].childStableOrdinal;
        row.variableControlContinuousLogicalCompletionFrames[marker] =
            startFrame + continuousLogicalOffsets[index];
    }
    RefreshVariableControlZeroWorkCompletion(row);
    row.Invocation().worldGeneration = VariableControlWorldGeneration(world, packLease);
    row.Invocation().projectId = PlayableWorldProjectId(world);
    row.Invocation().playbackRequest = request.playbackRequest;
    row.Invocation().emitterOrigin = request.emitterOrigin;
    row.Invocation().invocationEmitter = request.emitter;
    row.Invocation().actionFiring = rootMetadata.actionFiring;
    if (!row.parentService.Valid())
        row.Invocation().actionExecutionOrdinal = rootMetadata.actionExecutionOrdinal;
    row.variableControlEmitter = request.emitter;
    BindVariableControlWorldAuthority(engine, row, world);
    for (std::uint32_t index = 0; index < childCount; ++index) {
        const std::uint32_t selectedOrdinal =
            (haveDiscrete && index == 0)
                ? discrete->childStableOrdinal
                : continuous[index - static_cast<std::uint32_t>(haveDiscrete)]
                      .childStableOrdinal;
        const harken::ContainerChildProgramViewV2* selectedChild =
            FindQueueChild(program, selectedOrdinal);
        if (selectedChild == nullptr) {
            scratch->row = &row;
            scratch->variableControl = true;
            scratch->variableControlChildCount = index;
            (void)CancelPreparedVariableControlInitial(engine, scratch);
            result.status = harken::PlayableStartStatus::InvalidInput;
            return result;
        }
        scratch->variableControlChildKinds[index] =
            selectedChild->playable.kind == harken::PlayableKindV1::Container
                ? harken::PlayableKind::Container
                : selectedChild->playable.kind == harken::PlayableKindV1::Track
                      ? harken::PlayableKind::Track
                      : selectedChild->playable.kind == harken::PlayableKindV1::Segment
                            ? harken::PlayableKind::Segment
                            : harken::PlayableKind::Sound;
        if (!engine.playableInstances.PrepareAcquire(
                scratch->variableControlChildKinds[index], instance,
                &scratch->variableControlChildren[index])) {
            scratch->variableControlChildCount = index;
            scratch->row = &row;
            scratch->variableControl = true;
            (void)CancelPreparedVariableControlInitial(engine, scratch);
            result.status = harken::PlayableStartStatus::Capacity;
            return result;
        }
        ObservePreparedContent(engine, scratch->variableControlChildren[index],
            MonitorContentFor(world, selectedChild->playable));
        scratch->variableControlChildCount = index + 1u;
    }
    // Materialized nested Container paths become real parented instances.
    // U3 admits only a one-child nested Container here; multi-child nested
    // selection remains owned by the shared executor introduced in U4.
    const auto resolveNested = [&](const harken::PlayableRefV1& ref) noexcept
        -> const harken::ContainerProgramViewV3* {
        if constexpr (std::is_same_v<WorldView, harken::PackPlaybackView>) {
            return world.ResolveContainer(
                ref.stableId, ref.expectedProgramSemanticFingerprint).programView;
        } else {
            return FindVariableControlNestedContainer(world, ref);
        }
    };
    const auto loopLimitFor = [&](VnObjectId stableId) noexcept {
        return ReadPlayableLoopCount(world, stableId);
    };
    const auto prepareNestedVariableControl =
        [&](const harken::PlayableInstanceHandle owner,
            const harken::ContainerProgramViewV3* nestedProgram,
            harken::BankVersionToken ownBank = {}) noexcept {
            return PrepareNestedVariableControlInitialResources(engine, *scratch, row, owner,
                nestedProgram, VariableControlWorldGeneration(world, packLease), bank, ownBank);
        };
    for (std::uint32_t policyIndex = 0; policyIndex < scratch->frontierPolicyCount; ++policyIndex) {
        auto& node = scratch->storage.frontierPolicies[policyIndex];
        std::uint32_t tokenIndex = UINT32_MAX;
        if (node.parentIndex == UINT32_MAX) {
            for (std::uint32_t childIndex = 0; childIndex < childCount; ++childIndex) {
                const auto ordinal = haveDiscrete && childIndex == 0 ? discrete->childStableOrdinal
                    : continuous[childIndex - static_cast<std::uint32_t>(haveDiscrete)].childStableOrdinal;
                if (ordinal == node.occurrenceOrdinal && node.continuousMember == !(haveDiscrete && childIndex == 0)) {
                    tokenIndex = childIndex; break;
                }
            }
            node.parent = instance;
            node.parentEpoch = preparedRoot.ScheduleEpoch();
        } else {
            if (node.parentIndex >= policyIndex) {
                (void)CancelPreparedVariableControlInitial(engine, scratch);
                result.status = harken::PlayableStartStatus::InvalidInput;
                return result;
            }
            const auto& parentNode = scratch->storage.frontierPolicies[node.parentIndex];
            node.parent = parentNode.instance;
            node.parentEpoch = parentNode.instanceEpoch;
            tokenIndex = scratch->variableControlChildCount;
            const auto kind = node.authored.kind == harken::PlayableKindV1::Container ? harken::PlayableKind::Container
                : node.authored.kind == harken::PlayableKindV1::Track ? harken::PlayableKind::Track
                : node.authored.kind == harken::PlayableKindV1::Segment ? harken::PlayableKind::Segment : harken::PlayableKind::Sound;
            if (tokenIndex >= scratch->variableControlChildren.size() ||
                !engine.playableInstances.PrepareAcquire(kind, node.parent, &scratch->variableControlChildren[tokenIndex])) {
                (void)CancelPreparedVariableControlInitial(engine, scratch);
                result.status = harken::PlayableStartStatus::Capacity;
                return result;
            }
            scratch->variableControlChildKinds[tokenIndex] = kind;
            ++scratch->variableControlChildCount;
        }
        if (tokenIndex >= scratch->variableControlChildCount) {
            (void)CancelPreparedVariableControlInitial(engine, scratch);
            result.status = harken::PlayableStartStatus::InvalidInput;
            return result;
        }
        node.instance = scratch->variableControlChildren[tokenIndex].Handle();
        node.instanceEpoch = scratch->variableControlChildren[tokenIndex].ScheduleEpoch();
        ObservePreparedContent(engine, scratch->variableControlChildren[tokenIndex],
            MonitorContentFor(world, node.authored));
        if (node.authored.kind != harken::PlayableKindV1::Container) continue;
        const auto* nestedProgram = resolveNested(node.authored);
        if (nestedProgram == nullptr ||
            scratch->variableControlContainerRowCount >= scratch->variableControlContainerRows.size() ||
            !engine.containerPlayback.Prepare(engine.playableInstances, node.instance, node.instanceEpoch,
                nestedProgram->containerStableId, nestedProgram->programSemanticFingerprint,
                static_cast<std::uint8_t>(nestedProgram->mode), loopLimitFor(nestedProgram->containerStableId),
                &scratch->variableControlContainerRows[scratch->variableControlContainerRowCount])) {
            (void)CancelPreparedVariableControlInitial(engine, scratch);
            result.status = harken::PlayableStartStatus::Capacity;
            return result;
        }
        ++scratch->variableControlContainerRowCount;
        if (!prepareNestedVariableControl(node.instance, nestedProgram, node.controlBank)) {
            (void)CancelPreparedVariableControlInitial(engine, scratch);
            result.status = harken::PlayableStartStatus::Capacity;
            return result;
        }
        const auto nestedIndex = scratch->variableControlNestedFrontierCount++;
        scratch->variableControlNestedParentIndices[nestedIndex] = static_cast<std::uint16_t>(tokenIndex);
        scratch->variableControlNestedPathOrdinals[nestedIndex] = node.occurrenceOrdinal;
        scratch->variableControlNestedModes[nestedIndex] = static_cast<std::uint8_t>(nestedProgram->mode);
        if (node.controlBank.Valid()) {
            auto* service = engine.ResolvePlayableService(scratch->variableControlNestedServices[
                scratch->variableControlNestedVariableControlCount - 1u]);
            if (service == nullptr || !ConfigureNestedVariableControlInitialPolicy(*service, row,
                    *scratch, policyIndex, *nestedProgram, request.emitter, startFrame, provisionalTicket)) {
                (void)CancelPreparedVariableControlInitial(engine, scratch);
                result.status = harken::PlayableStartStatus::Capacity;
                return result;
            }
            BindVariableControlWorldAuthority(engine, *service, world);
        }
    }
    if (!PopulateNestedVariableControlInitialChildren(engine, *scratch, startFrame, resolveNested)) {
        (void)CancelPreparedVariableControlInitial(engine, scratch);
        result.status = harken::PlayableStartStatus::Capacity;
        return result;
    }
    for (std::uint32_t leafIndex = 0; leafIndex < memberCount; ++leafIndex) {
        const auto& leaf = leafIndex < discreteCount ? discreteSchedule.leaves[leafIndex]
            : continuousLeaves[leafIndex - discreteCount];
        if (leaf.frontierPolicyIndex == UINT32_MAX) continue;
        const auto& node = scratch->storage.frontierPolicies[leaf.frontierPolicyIndex];
        if (node.authored.kind == harken::PlayableKindV1::Sound) {
            scratch->variableControlLeafHandles[leafIndex] = node.instance;
            scratch->variableControlLeafEpochs[leafIndex] = node.instanceEpoch;
        } else {
            const auto slot = scratch->variableControlLeafChildCount;
            if (slot >= scratch->variableControlLeafChildren.size() ||
                !engine.playableInstances.PrepareAcquire(harken::PlayableKind::Sound, node.instance,
                    &scratch->variableControlLeafChildren[slot])) {
                (void)CancelPreparedVariableControlInitial(engine, scratch);
                result.status = harken::PlayableStartStatus::Capacity;
                return result;
            }
            ObservePreparedContent(engine, scratch->variableControlLeafChildren[slot],
                MonitorContentFor(world, leaf.leaf));
            ++scratch->variableControlLeafChildCount;
            scratch->variableControlLeafHandles[leafIndex] = scratch->variableControlLeafChildren[slot].Handle();
            scratch->variableControlLeafEpochs[leafIndex] = scratch->variableControlLeafChildren[slot].ScheduleEpoch();
        }
    }
    for (std::uint32_t childIndex = 0; childIndex < childCount;
         ++childIndex) {
        if (dynamicScheduleChildren[childIndex] != 0) continue;
        const std::uint32_t selectedOrdinal =
            (haveDiscrete && childIndex == 0)
                ? discrete->childStableOrdinal
                : continuous[childIndex - static_cast<std::uint32_t>(haveDiscrete)]
                      .childStableOrdinal;
        const auto* selectedChild = FindQueueChild(program, selectedOrdinal);
        if (selectedChild == nullptr ||
            selectedChild->playable.kind != harken::PlayableKindV1::Container) {
            continue;
        }
        const bool discreteChild = haveDiscrete && childIndex == 0;
        const std::uint32_t continuousRowIndex =
            childIndex - static_cast<std::uint32_t>(haveDiscrete);
        const std::uint32_t nestedLeafBase = discreteChild
            ? 0u
            : continuousLeafOffsets[continuousRowIndex];
        const std::uint32_t nestedLeafCount = discreteChild
            ? discreteSchedule.leafCount
            : (continuousRowIndex < continuousCount
                   ? continuousLeafCounts[continuousRowIndex]
                   : 0u);
        if (std::any_of(scratch->storage.frontierPolicies.begin(),
                scratch->storage.frontierPolicies.begin() + scratch->frontierPolicyCount,
                [selectedOrdinal, discreteChild](const auto& node) {
                    return node.parentIndex == UINT32_MAX && node.occurrenceOrdinal == selectedOrdinal &&
                        node.continuousMember == !discreteChild;
                }))
            continue;
        if (nestedLeafCount != 1u) {
            scratch->row = &row;
            scratch->variableControl = true;
            (void)CancelPreparedVariableControlInitial(engine, scratch);
            result.status = harken::PlayableStartStatus::CapabilityUnavailable;
            return result;
        }
        const auto& pathLeaf = discreteChild
            ? discreteSchedule.leaves[0]
            : continuousLeaves[nestedLeafBase];
        if (pathLeaf.selectionCount < 2u ||
            pathLeaf.selectedOrdinals[0] != selectedOrdinal) {
            scratch->row = &row;
            scratch->variableControl = true;
            (void)CancelPreparedVariableControlInitial(engine, scratch);
            result.status = harken::PlayableStartStatus::CapabilityUnavailable;
            return result;
        }
        auto* currentProgram = resolveNested(selectedChild->playable);
        if (currentProgram == nullptr) {
            scratch->row = &row;
            scratch->variableControl = true;
            (void)CancelPreparedVariableControlInitial(engine, scratch);
            result.status = harken::PlayableStartStatus::CapabilityUnavailable;
            return result;
        }
        auto parent = scratch->variableControlChildren[childIndex].Handle();
        auto parentEpoch = scratch->variableControlChildren[childIndex].ScheduleEpoch();
        if (scratch->variableControlContainerRowCount >=
                scratch->variableControlContainerRows.size() ||
            !engine.containerPlayback.Prepare(engine.playableInstances, parent, parentEpoch, currentProgram->containerStableId,
                currentProgram->programSemanticFingerprint,
                static_cast<std::uint8_t>(currentProgram->mode),
                loopLimitFor(currentProgram->containerStableId),
                &scratch->variableControlContainerRows[
                    scratch->variableControlContainerRowCount])) {
            scratch->row = &row;
            scratch->variableControl = true;
            (void)CancelPreparedVariableControlInitial(engine, scratch);
            result.status = harken::PlayableStartStatus::Capacity;
            return result;
        }
        if (!prepareNestedVariableControl(parent, currentProgram)) {
            scratch->row = &row;
            scratch->variableControl = true;
            (void)CancelPreparedVariableControlInitial(engine, scratch);
            result.status = harken::PlayableStartStatus::Capacity;
            return result;
        }
        ++scratch->variableControlContainerRowCount;
        scratch->variableControlNestedParentIndices[
            scratch->variableControlNestedFrontierCount] =
            static_cast<std::uint16_t>(childIndex);
        scratch->variableControlNestedPathOrdinals[
            scratch->variableControlNestedFrontierCount] = selectedOrdinal;
        scratch->variableControlNestedModes[
            scratch->variableControlNestedFrontierCount] =
            static_cast<std::uint8_t>(currentProgram->mode);
        ++scratch->variableControlNestedFrontierCount;
        for (std::uint32_t pathIndex = 1;
             pathIndex + 1u < pathLeaf.selectionCount; ++pathIndex) {
            const auto* nestedChild = FindQueueChild(
                *currentProgram, pathLeaf.selectedOrdinals[pathIndex]);
            if (nestedChild == nullptr ||
                nestedChild->playable.kind != harken::PlayableKindV1::Container) {
                scratch->row = &row;
                scratch->variableControl = true;
                (void)CancelPreparedVariableControlInitial(engine, scratch);
                result.status = harken::PlayableStartStatus::CapabilityUnavailable;
                return result;
            }
            currentProgram = resolveNested(nestedChild->playable);
            if (currentProgram == nullptr ||
                scratch->variableControlChildCount >=
                    scratch->variableControlChildren.size() ||
                scratch->variableControlContainerRowCount >=
                    scratch->variableControlContainerRows.size() ||
                !engine.playableInstances.PrepareAcquire(
                    harken::PlayableKind::Container, parent,
                    &scratch->variableControlChildren[
                        scratch->variableControlChildCount])) {
                scratch->row = &row;
                scratch->variableControl = true;
                (void)CancelPreparedVariableControlInitial(engine, scratch);
                result.status = harken::PlayableStartStatus::Capacity;
                return result;
            }
            ObservePreparedContent(engine,
                scratch->variableControlChildren[scratch->variableControlChildCount],
                MonitorContentFor(world, nestedChild->playable));
            scratch->variableControlChildKinds[
                scratch->variableControlChildCount] =
                harken::PlayableKind::Container;
            parent = scratch->variableControlChildren[
                         scratch->variableControlChildCount]
                         .Handle();
            parentEpoch = scratch->variableControlChildren[
                              scratch->variableControlChildCount]
                              .ScheduleEpoch();
            ++scratch->variableControlChildCount;
            if (!engine.containerPlayback.Prepare(engine.playableInstances, parent, parentEpoch, currentProgram->containerStableId,
                    currentProgram->programSemanticFingerprint,
                    static_cast<std::uint8_t>(currentProgram->mode),
                    loopLimitFor(currentProgram->containerStableId),
                    &scratch->variableControlContainerRows[
                        scratch->variableControlContainerRowCount])) {
                scratch->row = &row;
                scratch->variableControl = true;
                (void)CancelPreparedVariableControlInitial(engine, scratch);
                result.status = harken::PlayableStartStatus::Capacity;
                return result;
            }
            if (!prepareNestedVariableControl(parent, currentProgram)) {
                scratch->row = &row;
                scratch->variableControl = true;
                (void)CancelPreparedVariableControlInitial(engine, scratch);
                result.status = harken::PlayableStartStatus::Capacity;
                return result;
            }
            ++scratch->variableControlContainerRowCount;
            scratch->variableControlNestedParentIndices[
                scratch->variableControlNestedFrontierCount] =
                static_cast<std::uint16_t>(
                    scratch->variableControlChildCount - 1u);
            scratch->variableControlNestedPathOrdinals[
                scratch->variableControlNestedFrontierCount] =
                pathLeaf.selectedOrdinals[pathIndex];
            scratch->variableControlNestedModes[
                scratch->variableControlNestedFrontierCount] =
                static_cast<std::uint8_t>(currentProgram->mode);
            ++scratch->variableControlNestedFrontierCount;
        }
        const auto* finalChild = FindQueueChild(
            *currentProgram,
            pathLeaf.selectedOrdinals[pathLeaf.selectionCount - 1u]);
        if (finalChild == nullptr) {
            scratch->row = &row;
            scratch->variableControl = true;
            (void)CancelPreparedVariableControlInitial(engine, scratch);
            result.status = harken::PlayableStartStatus::CapabilityUnavailable;
            return result;
        }
        harken::PlayableKind finalKind =
            finalChild->playable.kind == harken::PlayableKindV1::Track
                ? harken::PlayableKind::Track
                : finalChild->playable.kind == harken::PlayableKindV1::Segment
                      ? harken::PlayableKind::Segment
                      : harken::PlayableKind::Sound;
        if (scratch->variableControlChildCount >=
                scratch->variableControlChildren.size() ||
            !engine.playableInstances.PrepareAcquire(
                finalKind, parent,
                &scratch->variableControlChildren[
                    scratch->variableControlChildCount])) {
            scratch->row = &row;
            scratch->variableControl = true;
            (void)CancelPreparedVariableControlInitial(engine, scratch);
            result.status = harken::PlayableStartStatus::Capacity;
            return result;
        }
        ObservePreparedContent(engine,
            scratch->variableControlChildren[scratch->variableControlChildCount],
            MonitorContentFor(world, finalChild->playable));
        scratch->variableControlChildKinds[
            scratch->variableControlChildCount] = finalKind;
        const auto finalInstance = scratch->variableControlChildren[
            scratch->variableControlChildCount].Handle();
        ++scratch->variableControlChildCount;
        if (finalKind == harken::PlayableKind::Track ||
            finalKind == harken::PlayableKind::Segment) {
            if (scratch->variableControlLeafChildCount >=
                    scratch->variableControlLeafChildren.size() ||
                !engine.playableInstances.PrepareAcquire(
                    harken::PlayableKind::Sound, finalInstance,
                    &scratch->variableControlLeafChildren[
                        scratch->variableControlLeafChildCount])) {
                scratch->row = &row;
                scratch->variableControl = true;
                (void)CancelPreparedVariableControlInitial(engine, scratch);
                result.status = harken::PlayableStartStatus::Capacity;
                return result;
            }
            const std::uint32_t preparedLeaf =
                scratch->variableControlLeafChildCount++;
            ObservePreparedContent(engine, scratch->variableControlLeafChildren[preparedLeaf],
                MonitorContentFor(world, pathLeaf.leaf));
            scratch->variableControlLeafHandles[nestedLeafBase] =
                scratch->variableControlLeafChildren[preparedLeaf].Handle();
            scratch->variableControlLeafEpochs[nestedLeafBase] =
                scratch->variableControlLeafChildren[preparedLeaf]
                    .ScheduleEpoch();
        } else {
            scratch->variableControlLeafHandles[nestedLeafBase] = finalInstance;
            scratch->variableControlLeafEpochs[nestedLeafBase] =
                scratch->variableControlChildren[
                    scratch->variableControlChildCount - 1u]
                    .ScheduleEpoch();
        }
    }
    for (std::uint32_t leafIndex = 0; leafIndex < memberCount;
         ++leafIndex) {
        const std::uint32_t childIndex = leafChildIndices[leafIndex];
        const harken::PlayableInstanceHandle selectedChild =
            scratch->variableControlChildren[childIndex].Handle();
        const harken::PlayableKind selectedKind =
            scratch->variableControlChildKinds[childIndex];
        if (scratch->variableControlLeafHandles[leafIndex] != 0) {
            continue;
        }
        if (selectedKind != harken::PlayableKind::Track &&
            selectedKind != harken::PlayableKind::Segment) {
            scratch->variableControlLeafHandles[leafIndex] = selectedChild;
            scratch->variableControlLeafEpochs[leafIndex] =
                scratch->variableControlChildren[childIndex].ScheduleEpoch();
            continue;
        }
        if (scratch->variableControlLeafChildCount >=
            scratch->variableControlLeafChildren.size() ||
            !engine.playableInstances.PrepareAcquire(
                harken::PlayableKind::Sound, selectedChild,
                &scratch->variableControlLeafChildren[
                    scratch->variableControlLeafChildCount])) {
            scratch->row = &row;
            scratch->variableControl = true;
            (void)CancelPreparedVariableControlInitial(engine, scratch);
            result.status = harken::PlayableStartStatus::Capacity;
            return result;
        }
        const std::uint32_t preparedLeaf =
            scratch->variableControlLeafChildCount++;
        const auto& leaf = leafIndex < discreteCount ? discreteSchedule.leaves[leafIndex]
            : continuousLeaves[leafIndex - discreteCount];
        ObservePreparedContent(engine, scratch->variableControlLeafChildren[preparedLeaf],
            MonitorContentFor(world, leaf.leaf));
        scratch->variableControlLeafHandles[leafIndex] =
            scratch->variableControlLeafChildren[preparedLeaf].Handle();
        scratch->variableControlLeafEpochs[leafIndex] =
            scratch->variableControlLeafChildren[preparedLeaf].ScheduleEpoch();
    }
    const PlayableStorageBases bases =
        StorageBasesForRow(engine, row);
    const std::size_t base = bases.member;
    if (base > UINT32_MAX ||
        base + engine.playableStorage.memberStride >
            engine.PlayableMemberCount()) {
        for (std::uint32_t index = scratch->variableControlChildCount;
             index-- > 0;) {
            (void)engine.playableInstances.CancelPrepared(
                &scratch->variableControlChildren[index]);
        }
        scratch->variableControlChildCount = 0;
        (void)cancelPreparedRoot();
        if (ResetPlayableStartRow(engine, row) !=
            PlayableStartResetResult::Released) {
            scratch->row = &row;
            engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
            result.status = harken::PlayableStartStatus::RuntimeRecreateRequired;
            return result;
        }
        result.status = harken::PlayableStartStatus::Capacity;
        return result;
    }

    if (engine.forceActionVariableControlBeforeMemberFailureForTest &&
        (scratch->variableControlNestedVariableControlCount != 0 ||
         scratch->storage.deferredContainerOwner.active)) {
        engine.forceActionVariableControlBeforeMemberFailureForTest = false;
        scratch->row = &row;
        scratch->variableControl = true;
        (void)CancelPreparedVariableControlInitial(engine, scratch);
        engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
        result.status = harken::PlayableStartStatus::RuntimeRecreateRequired;
        return result;
    }
    if (!engine.PrepareVariableControlOwners(row, scratch->variableControlNestedVariableControlCount,
            scratch->variableControlContainerRowCount)) {
        scratch->row = &row;
        scratch->variableControl = true;
        (void)CancelPreparedVariableControlInitial(engine, scratch);
        result.status = harken::PlayableStartStatus::Backpressure;
        return result;
    }
    row.actionPrepared = true;
    row.rootInstance = instance;
    scratch->authorityOwnerContext.service = &row;
    if (schedule == nullptr && scratch->variableControlNested &&
        scratch->variableControlOuterRoot.Valid()) {
        row.Invocation().variableControlOuterRootInstance =
            scratch->variableControlOuterRoot.Handle();
        row.Invocation().variableControlOuterRootEpoch =
            scratch->variableControlOuterRoot.ScheduleEpoch();
    }
    row.Invocation().playbackRequest = request.playbackRequest;
    row.Invocation().emitterOrigin = request.emitterOrigin;
    row.Invocation().invocationEmitter = request.emitter;
    row.ticket = provisionalTicket;
    row.Invocation().worldGeneration = VariableControlWorldGeneration(world, packLease);
    row.Invocation().projectId = PlayableWorldProjectId(world);
    row.root = request.root;
    if (discreteCount != 0) {
        row.leaf = discreteSchedule.leaves[0].leaf;
    }
    row.scheduleStorageBase = static_cast<std::uint32_t>(base);
    row.scheduleLeafCount = memberCount;
    row.pendingFutureCount = memberCount;
    row.startFrame = startFrame;
    row.variableControlDiscreteMemberCount = discreteCount;
    row.variableControlInitialDiscreteMemberCount = 0;
    row.variableControlChildCount = childCount;
    row.variableControlNestedChildCount = scratch->variableControlChildCount;
    if (scratch->variableControlNestedQueueSuccessor.Valid()) {
        row.variableControlNestedQueueSuccessorInstance =
            scratch->variableControlNestedQueueSuccessor.Handle();
        row.variableControlNestedQueueSuccessorEpoch =
            scratch->variableControlNestedQueueSuccessor.ScheduleEpoch();
        row.variableControlNestedQueueSuccessorOrdinal =
            scratch->variableControlNestedQueueSuccessorOrdinal;
    }
    for (std::uint32_t index = 0; index < childCount; ++index) {
        row.variableControlChildInstances[index] =
            scratch->variableControlChildren[index].Handle();
        row.variableControlChildKinds[index] =
            scratch->variableControlChildKinds[index];
        row.variableControlChildEpochs[index] =
            scratch->variableControlChildren[index].ScheduleEpoch();
    }
    for (std::uint32_t index = childCount;
         index < scratch->variableControlChildCount; ++index) {
        if (index >= row.variableControlChildInstances.size()) {
            (void)CancelPreparedVariableControlInitial(engine, scratch);
            result.status = harken::PlayableStartStatus::Capacity;
            return result;
        }
        row.variableControlChildInstances[index] =
            scratch->variableControlChildren[index].Handle();
        row.variableControlChildKinds[index] =
            scratch->variableControlChildKinds[index];
        row.variableControlChildEpochs[index] =
            scratch->variableControlChildren[index].ScheduleEpoch();
    }
    row.variableControlNestedContainerCount =
        scratch->variableControlContainerRowCount;
    for (std::uint32_t index = 0;
         index < scratch->variableControlContainerRowCount; ++index) {
        row.variableControlContainers[index].handle =
            scratch->variableControlContainerRows[index].Instance();
        row.variableControlContainers[index].epoch = 0;
        for (std::uint32_t childIndex = 0;
             childIndex < scratch->variableControlChildCount; ++childIndex) {
            if (scratch->variableControlChildren[childIndex].Handle() ==
                row.variableControlContainers[index].handle) {
                row.variableControlContainers[index].epoch =
                    scratch->variableControlChildren[childIndex].ScheduleEpoch();
                break;
            }
        }
    }
    for (std::uint32_t index = 0; index < memberCount; ++index) {
        row.variableControlLeafInstances[index] =
            scratch->variableControlLeafHandles[index];
        row.variableControlLeafEpochs[index] =
            scratch->variableControlLeafEpochs[index];
    }
    row.variableControlDiscreteCurrentChildOrdinal = haveDiscrete
        ? discrete->childStableOrdinal
        : 0;
    row.variableControlContinuousMemberOffset =
        engine.config.maxKnownScheduleLeaves;
    row.variableControlDiscreteTransitionOffset =
        row.variableControlContinuousMemberOffset +
        engine.config.maxVariableControlLiveRows;
    row.variableControlContinuousMemberCount = continuousLeafCount;
    row.variableControlInitialContinuousMemberCount = 0;
    row.variableControlIndependentFrontier = true;
    BindVariableControlWorldAuthority(engine, row, world);
    row.variableControlEmitter = request.emitter;
    row.variableControlDiscreteNextEvaluationFrame =
        discreteSidePresent && program.discreteTiming == 1
        ? startFrame + program.evaluationPeriodFrames
        : 0;
    row.VariablePayload().variableControlNextEvaluationFrame = continuousSidePresent && program.continuousAxisCount != 0 && program.continuousTiming == 1
        ? startFrame + program.evaluationPeriodFrames
        : 0;
    row.variableControlDiscreteSilent =
        discreteSidePresent && !haveDiscrete;
    row.runtimeProgram = {};
    row.schedule.ownerInstance = instance;
    row.schedule.ownerInstanceScheduleEpoch = preparedRoot.ScheduleEpoch();
    row.schedule.transactionId = provisionalTicket;
    row.schedule.entryAnchorFrame = startFrame;
    row.schedule.events = nullptr;
    row.schedule.eventCount = 0;
    row.schedule.runtimeProgram = {};

    if (schedule != nullptr && scratch->selectionPlayCount != 0 && scratch->selectionPlays[0].Valid())
        row.selectionSeedProbe = engine.selectionMemory.PreparedPlaySeedProbe(scratch->selectionPlays[0]);
    scratch->row = &row;
    scratch->variableControl = true;
    row.containerLoopAuthorityKind = packLease != nullptr
        ? harken::PlayableExecutionAuthorityKind::Pack : harken::PlayableExecutionAuthorityKind::CurrentWorld;
    if constexpr (!std::is_same_v<WorldView, harken::PackPlaybackView>) row.ContainerLoopWorld() = world;
    if (!engine.PrepareVariableControlMemberWeights(row, continuousLeafCount) ||
        !engine.PrepareVariableControlChildWeights(row, continuousCount)) {
        (void)CancelPreparedVariableControlInitial(engine, scratch);
        result.status = harken::PlayableStartStatus::Capacity;
        return result;
    }
    if (!PrepareVariableControlOuterFrontier(engine, world, request, *scratch, row, provisionalTicket,
            schedule == nullptr ? nullptr : schedule->parent)) {
        (void)CancelPreparedVariableControlInitial(engine, scratch);
        result.status = harken::PlayableStartStatus::Capacity;
        return result;
    }
    if (schedule != nullptr && schedule->child != nullptr) {
        auto* boundary = &row;
        std::uint32_t depth = 0;
        while (engine.ResolvePlayableService(boundary->parentService) != schedule->parent) {
            if (++depth > harken::kSelectionPathNodeCapacity ||
                (boundary = engine.ResolvePlayableService(boundary->parentService)) == nullptr) {
                (void)CancelPreparedVariableControlInitial(engine, scratch);
                result.status = harken::PlayableStartStatus::InvalidInput;
                return result;
            }
        }
        boundary->parentChildOrdinal = schedule->parentChildOrdinal;
        schedule->child->service = PlayableServiceReference(*boundary);
    }
    if (sharedNestedPaths) {
        for (std::uint32_t index = 0; index < memberCount; ++index) {
            const auto& pathLeaf = index < discreteCount ? discreteSchedule.leaves[index]
                : continuousLeaves[index - discreteCount];
            if (pathLeaf.selectionCount <= 1u) continue;
            const auto* selected = FindQueueChild(program, pathLeaf.selectedOrdinals[0]);
            if (selected == nullptr) {
                (void)CancelPreparedVariableControlInitial(engine, scratch);
                result.status = harken::PlayableStartStatus::InvalidInput;
                return result;
            }
            if (selected->playable.kind != harken::PlayableKindV1::Container) continue;
            if (!PrepareVariableControlChildFrontier(engine, world, request, program, *scratch, row,
                    pathLeaf, scratch->variableControlLeafHandles[index], provisionalTicket, startFrame)) {
                (void)CancelPreparedVariableControlInitial(engine, scratch);
                result.status = harken::PlayableStartStatus::Capacity;
                return result;
            }
        }
        for (std::uint32_t policyIndex = 0; policyIndex < scratch->frontierPolicyCount; ++policyIndex) {
            const auto& node = scratch->storage.frontierPolicies[policyIndex];
            if (node.parentIndex == UINT32_MAX ||
                (node.authored.kind != harken::PlayableKindV1::Track && node.authored.kind != harken::PlayableKindV1::Segment)) continue;
            bool hasPhysicalMembers = false;
            for (std::uint32_t index = 0; index < memberCount; ++index) {
                const auto& leaf = index < discreteCount ? discreteSchedule.leaves[index]
                    : continuousLeaves[index - discreteCount];
                hasPhysicalMembers = hasPhysicalMembers || leaf.frontierPolicyIndex == policyIndex;
            }
            if (hasPhysicalMembers) continue;
            MaterializedScheduleLeaf path{};
            path.leaf = node.authored;
            path.selectionCount = node.depth;
            path.frontierPolicyIndex = policyIndex;
            auto cursor = policyIndex;
            for (std::uint32_t depth = node.depth; depth != 0; --depth) {
                if (cursor >= scratch->frontierPolicyCount) {
                    (void)CancelPreparedVariableControlInitial(engine, scratch);
                    result.status = harken::PlayableStartStatus::InvalidInput;
                    return result;
                }
                const auto& ancestor = scratch->storage.frontierPolicies[cursor];
                path.selectedOrdinals[depth - 1u] = ancestor.occurrenceOrdinal;
                cursor = ancestor.parentIndex;
            }
            if (!PrepareVariableControlChildFrontier(engine, world, request, program, *scratch, row,
                    path, node.instance, provisionalTicket, startFrame)) {
                (void)CancelPreparedVariableControlInitial(engine, scratch);
                result.status = harken::PlayableStartStatus::Capacity;
                return result;
            }
        }
    }

    harken::VariableControlInstanceCreateRequest create{};
    create.world = row.Invocation().worldGeneration;
    create.rootInstance = instance;
    create.containerStableId = program.containerStableId;
    create.programSemanticFingerprint = program.programSemanticFingerprint;
    if (engine.PrepareVariableControlInstance(row, create, &scratch->variableControlInstance) !=
        harken::VariableControlInstanceStatus::Ok) {
        scratch->row = &row;
        scratch->variableControl = true;
        (void)CancelPreparedVariableControlInitial(engine, scratch);
        result.status = harken::PlayableStartStatus::Capacity;
        return result;
    }
    row.variableControlInstance = scratch->variableControlInstance.Token();
    row.variableControlAcceptedEpoch = preparedRoot.ScheduleEpoch();
    scratch->continuationTransportEpoch = engine.timelinePool.Epoch();
    const auto prepareDecision = [&](
        harken::PreparedDecisionReservation* preparedDecision,
        harken::DecisionToken* outDecision,
        harken::LogicCommitSequence* outTicket) noexcept {
        harken::DecisionReserveRequest decision{};
        decision.world = row.Invocation().worldGeneration;
        decision.transport = scratch->continuationTransportEpoch;
        decision.expectedContinuationGeneration =
            preparedRoot.ScheduleEpoch();
        decision.sliceCount = 1;
        if (!engine.PrepareOriginalDecisionReservation(decision, preparedDecision)) {
            return false;
        }
        *outDecision = preparedDecision->Token();
        *outTicket = provisionalTicket;
        return true;
    };
    if (discreteSidePresent) {
        const bool prepared = haveDiscrete
            ? prepareDecision(
                  &scratch->variableControlDiscreteDecision,
                  &row.variableControlDiscreteDecision,
                  &row.variableControlDiscreteTicket) &&
                  engine.variableControlInstances.PrepareSide(
                      scratch->variableControlInstance,
                      harken::VariableControlSide::Discrete,
                      row.variableControlDiscreteDecision, bank) ==
                      harken::VariableControlInstanceStatus::Ok
            : engine.variableControlInstances.CommitSilentSide(
                  scratch->variableControlInstance,
                  harken::VariableControlSide::Discrete, bank) ==
                  harken::VariableControlInstanceStatus::Ok;
        if (!prepared) {
            (void)CancelPreparedVariableControlInitial(engine, scratch);
            result.status = harken::PlayableStartStatus::Capacity;
            return result;
        }
    }
    row.variableControlDiscreteBank = discreteSidePresent
        ? bank
        : harken::BankVersionToken{};
    if (continuousSidePresent) {
        const bool prepared = continuousCount != 0
            ? prepareDecision(
                  &scratch->variableControlContinuousDecision,
                  &row.variableControlContinuousDecision,
                  &row.variableControlContinuousTicket) &&
                  engine.variableControlInstances.PrepareSide(
                      scratch->variableControlInstance,
                      harken::VariableControlSide::Continuous,
                      row.variableControlContinuousDecision, bank) ==
                      harken::VariableControlInstanceStatus::Ok
            : engine.variableControlInstances.CommitSilentSide(
                  scratch->variableControlInstance,
                  harken::VariableControlSide::Continuous, bank) ==
                  harken::VariableControlInstanceStatus::Ok;
        if (!prepared) {
            (void)CancelPreparedVariableControlInitial(engine, scratch);
            result.status = harken::PlayableStartStatus::Capacity;
            return result;
        }
    }
    row.variableControlContinuousBank = continuousSidePresent
        ? bank
        : harken::BankVersionToken{};

    for (std::uint32_t index = 0; index < continuousCount; ++index) {
        if (!AddVariableControlChildWeight(row, continuous[index].childStableOrdinal,
                continuous[index].weight, program, startFrame, bank)) {
            (void)CancelPreparedVariableControlInitial(engine, scratch);
            result.status = harken::PlayableStartStatus::Capacity;
            return result;
        }
    }

    if (schedulePreparation != nullptr && !laneEntry &&
        std::any_of(dynamicScheduleChildren.begin(), dynamicScheduleChildren.begin() + childCount,
            [](std::uint8_t value) noexcept { return value != 0; }) &&
        !PrepareVariableInitialNativeForest(*schedulePreparation, *scratch)) {
        (void)CancelPreparedVariableControlInitial(engine, scratch);
        result.status = harken::PlayableStartStatus::InvalidInput;
        return result;
    }
    if (schedulePreparation != nullptr &&
        !PrepareVariableScheduleBranches(*schedulePreparation, *scratch, program,
            {dynamicScheduleChildren.data(), childCount},
            {dynamicScheduleOrdinals.data(), childCount}, startFrame, initialEndFrame,
            initialVariableOrder, haveDiscrete)) {
        (void)CancelPreparedVariableControlInitial(engine, scratch);
        result.status = harken::PlayableStartStatus::Backpressure;
        return result;
    }

    const harken::PackPlaybackView* preparingBindingPack = nullptr;
    if constexpr (std::is_same_v<WorldView, harken::PackPlaybackView>) preparingBindingPack = &world;
    struct InitialArmCounts {
        harken::EnginePlayableServiceRow* owner = nullptr;
        std::uint32_t discrete = 0;
        std::uint32_t continuous = 0;
    };
    std::array<InitialArmCounts, harken::kMaxActionVariableControlOwnerTokens + 1u> initialArmCounts{};
    initialArmCounts[0].owner = &row;
    initialArmCounts[0].discrete = row.variableControlInitialDiscreteMemberCount;
    initialArmCounts[0].continuous = row.variableControlInitialContinuousMemberCount;
    std::uint32_t initialOwnerCount = 1;
    std::uint32_t relationCount = memberCount;
    for (std::uint32_t index = 0; index < memberCount; ++index) {
        const auto& leaf = index < discreteCount ? discreteSchedule.leaves[index]
            : continuousLeaves[index - discreteCount];
        PreparedVariableControlLeafBinding binding{};
        auto* resource = ResolvePreparedResourceService(engine, row,
            row.variableControlLeafInstances[index], scratch->variableControlChildren,
            scratch->variableControlLeafChildren, std::array{preparedRoot});
        if (resource == nullptr || !ResolveVariableControlLeafBinding(engine, scratch->storage.frontierPolicies,
                scratch->frontierPolicyCount, leaf.frontierPolicyIndex, startFrame, &binding, preparingBindingPack)) {
            (void)CancelPreparedVariableControlInitial(engine, scratch);
            result.status = harken::PlayableStartStatus::Capacity;
            return result;
        }
        if (binding.memberCount != 0 && binding.members[0].owner != &row) ++relationCount;
        if (resource->queueMode || IsOrdinaryContainerStart(*resource)) ++relationCount;
        auto* owner = binding.memberCount == 0 ? &row : binding.members[0].owner;
        const bool discreteArm = binding.memberCount == 0 ? index < discreteCount : binding.members[0].discrete;
        auto counts = std::find_if(initialArmCounts.begin(), initialArmCounts.begin() + initialOwnerCount,
            [&](const auto& candidate) { return candidate.owner == owner; });
        if (counts == initialArmCounts.begin() + initialOwnerCount) {
            if (initialOwnerCount == initialArmCounts.size()) {
                (void)CancelPreparedVariableControlInitial(engine, scratch);
                result.status = harken::PlayableStartStatus::Capacity;
                return result;
            }
            counts = initialArmCounts.begin() + initialOwnerCount++;
            counts->owner = owner;
        }
        if (discreteArm) ++counts->discrete;
        else ++counts->continuous;
    }
    for (std::uint32_t index = 0; index < initialOwnerCount; ++index) {
        const auto& counts = initialArmCounts[index];
        if (!engine.PrepareVariableControlInitialArms(*counts.owner, counts.discrete + counts.continuous)) {
            (void)CancelPreparedVariableControlInitial(engine, scratch);
            result.status = harken::PlayableStartStatus::Backpressure;
            return result;
        }
        counts.owner->variableControlInitialArms.continuousOffset = counts.discrete;
    }
    if (!CollectVariableScheduleInitialArms(engine, *scratch)) {
        (void)CancelPreparedVariableControlInitial(engine, scratch);
        result.status = harken::PlayableStartStatus::InvalidInput;
        return result;
    }
    harken::StableStoragePreparation relationBacking;
    if (!engine.PrepareMemberRelationWrite(relationCount, &relationBacking)) {
        (void)CancelPreparedVariableControlInitial(engine, scratch);
        result.status = harken::PlayableStartStatus::Backpressure;
        return result;
    }
    auto installFailure = harken::PlayableStartStatus::Capacity;
    std::uint32_t installedCount = 0;
    {
    const auto relationUse = relationBacking.Use();
    for (; installedCount < memberCount; ++installedCount) {
        const bool discreteMember = installedCount < discreteCount;
        auto* controlOwner = &row;
        bool controlDiscrete = discreteMember;
        std::uint32_t controlOrdinal = discreteMember ? discrete->childStableOrdinal
            : continuous[leafChildIndices[installedCount] - static_cast<std::uint32_t>(haveDiscrete)].childStableOrdinal;
        std::array<harken::VariableWeightControlBinding, harken::kSelectionPathNodeCapacity> inheritedWeights{};
        std::uint32_t inheritedWeightCount = 0;
        const auto& materializedLeaf = discreteMember ? discreteSchedule.leaves[installedCount]
            : continuousLeaves[installedCount - discreteCount];
        harken::WeightSegmentV1 variableWeight{};
        if (!discreteMember) {
            const auto& selected = continuous[leafChildIndices[installedCount] -
                static_cast<std::uint32_t>(haveDiscrete)];
            variableWeight.startWeight = program.envelopeFrames != 0 ? 0.0f : selected.weight;
            variableWeight.endWeight = selected.weight;
            variableWeight.startFrame = startFrame;
            variableWeight.endFrame = startFrame + initialEnvelopeFrames;
            variableWeight.segmentGeneration = 1;
            variableWeight.decision = row.variableControlContinuousDecision;
            variableWeight.bank = bank;
        }
        auto* captured = &scratch->voiceStarts.Captures()[installedCount];
        const auto capturedInput = captured->voice.Input();
        if (row.variableControlIndependentFrontier) {
            PreparedVariableControlLeafBinding binding{};
            if (!ResolveVariableControlLeafBinding(engine, scratch->storage.frontierPolicies,
                    scratch->frontierPolicyCount, materializedLeaf.frontierPolicyIndex, startFrame, &binding,
                    preparingBindingPack)) break;
            if (binding.memberCount != 0) {
                controlOwner = binding.members[0].owner;
                controlDiscrete = binding.members[0].discrete;
                controlOrdinal = binding.members[0].ordinal;
            }
            inheritedWeights = binding.weights;
            inheritedWeightCount = binding.weightCount;
            if (!discreteMember) {
                if (inheritedWeightCount >= inheritedWeights.size()) break;
                auto& binding = inheritedWeights[inheritedWeightCount++];
                binding.owner = {row.ownerInstance, row.ownerEpoch, 1};
                binding.segment = variableWeight;
            }
        }
        if (schedulePreparation != nullptr) {
            const auto* branch = &row;
            std::size_t depth = 0;
            bool validAncestors = true;
            while (branch->parentService.Valid()) {
                if (++depth > engine.playableServices.size()) { validAncestors = false; break; }
                const auto* ancestor = engine.ResolvePlayableService(branch->parentService);
                if (ancestor == nullptr) { validAncestors = false; break; }
                harken::WeightSegmentV1 ancestorWeight{};
                if (CaptureVariableBranchWeight(*ancestor, *branch, &ancestorWeight)) {
                    if (inheritedWeightCount >= inheritedWeights.size()) { validAncestors = false; break; }
                    inheritedWeights[inheritedWeightCount++] =
                        {{ancestor->ownerInstance, ancestor->ownerEpoch, 1}, ancestorWeight};
                }
                branch = ancestor;
            }
            if (!validAncestors) break;
        }
        if (controlOwner != &row && !controlDiscrete &&
            !engine.PrepareVariableControlMemberWeights(*controlOwner,
                controlOwner->variableControlContinuousMemberCount + 1u)) break;
        const harken::DecisionToken parent = controlDiscrete
            ? controlOwner->variableControlDiscreteDecision : controlOwner->variableControlContinuousDecision;
        const auto controlBases = StorageBasesForRow(engine, *controlOwner);
        const std::uint16_t memberIndex = row.variableControlIndependentFrontier
            ? static_cast<std::uint16_t>(controlDiscrete ? controlOwner->variableControlInitialDiscreteMemberCount
                                                       : controlOwner->variableControlInitialContinuousMemberCount)
            : discreteMember ? static_cast<std::uint16_t>(installedCount)
                             : static_cast<std::uint16_t>(installedCount - discreteCount);
        const auto& source = materializedLeaf;
        const std::uint32_t childIndex = leafChildIndices[installedCount];
        const harken::PlayableInstanceHandle childInstance =
            row.variableControlLeafInstances[installedCount];
        const std::size_t logicalOffset = discreteMember
            ? installedCount
            : row.variableControlContinuousMemberOffset + installedCount - discreteCount;
        const std::size_t logicalSlot = base + logicalOffset;
        auto* resourceService = ResolvePreparedResourceService(engine, row, childInstance,
            scratch->variableControlChildren, scratch->variableControlLeafChildren,
            std::array{preparedRoot});
        std::size_t slot = 0;
        if (resourceService == nullptr || !PreparePlayableMemberStorage(engine, *resourceService,
                logicalSlot, childInstance, row.variableControlLeafEpochs[installedCount], &slot)) break;
        engine.SetPlayableMemberOrdinal(logicalSlot, capturedInput.facts->target.occurrenceOrdinal);
        const auto resourceBases = StorageBasesForRow(engine, *resourceService);
        const auto resourceOffset = slot - resourceBases.member;
        if (resourceOffset >= engine.playableStorage.initialProgramStride) break;
        auto* memberProgram = engine.AcquireMemberProgram(*resourceService,
            engine.ReadPlayableMemberReference(logicalSlot));
        if (memberProgram == nullptr) break;
        harken::PlayableProgramKey queueCompletionProgram{};
        const harken::OccurrenceToken* queueProgressOccurrence = nullptr;
        const harken::PlayableProgramKey* queueCompletionProgramPtr = nullptr;
        if (resourceService->queueMode && installedCount == 0 &&
            resourceService->QueuePayload().queueCurrentOccurrence.generation != 0) {
            queueCompletionProgram.kind = harken::PlayableKindV1::Sound;
            queueCompletionProgram.stableId = source.leaf.stableId;
            queueCompletionProgram.world = row.Invocation().worldGeneration;
            queueCompletionProgram.runtimeSemanticFingerprint =
                source.leaf.expectedProgramSemanticFingerprint;
            queueProgressOccurrence = &resourceService->QueuePayload().queueCurrentOccurrence;
            queueCompletionProgramPtr = &queueCompletionProgram;
        }
        const std::uint64_t leafStartFrame = startFrame + source.startOffsetFrames;
        // Preserve the original leaf onset when the fresh read cut is already later.
        if (laneEntry && initialVariableCut != nullptr && initialVariableCut->Valid() &&
            initialVariableOrder.frame > leafStartFrame) {
            (void)CancelPreparedVariableControlInitial(engine, scratch);
            result.status = harken::PlayableStartStatus::Backpressure;
            return result;
        }
        harken::ParentAudioGroupRef nativeAdmission{parent};
        std::uint16_t nativeMember = memberIndex;
        bool queueAdmission = false;
        if (resourceService == nullptr || !ResolveInitialSourceAdmission(engine, *scratch,
                *resourceService, &nativeAdmission, &nativeMember, &queueAdmission)) break;
        const bool privateNativeSource = InitialNativePlacementOwner(engine, *scratch) != nullptr ||
            ScheduleSourceNativeForestOwner(engine, *scratch) != nullptr;
        const TimelineVoiceInstallResult installed =
            InstallTimelineVoiceStart(
                engine, capturedInput, childInstance, leafStartFrame, instance, row.rootInstance,
                queueProgressOccurrence, queueCompletionProgramPtr,
                nativeAdmission,
                nativeMember,
                !discreteMember && !row.variableControlIndependentFrontier ? &variableWeight : nullptr,
                &scratch->voiceStarts[installedCount], nullptr,
                resourceService, nullptr, laneEntry || privateNativeSource,
                privateNativeSource, false, false,
                initialVariableCut, initialVariableOrder, true,
                laneEntry
                    ? schedule != nullptr && leafStartFrame >= initialVariableOrder.frame
                        ? leafStartFrame - initialVariableOrder.frame
                        : source.startOffsetFrames
                    : 0u,
                nullptr, TimelineVoiceInstallPublication::Default, nullptr, privateScheduleOwner, nullptr,
                privateNativeSource ? scratch : nullptr);
        if (installed.status != VN_OK) {
            if (installed.status == VN_BACKPRESSURE)
                installFailure = harken::PlayableStartStatus::Backpressure;
            break;
        }
        scratch->voiceStartCount = installedCount + 1u;
        if (inheritedWeightCount != 0 &&
            !engine.voices.PrepareVariableWeightControls(installed.renderHandle,
                inheritedWeights.data(), inheritedWeightCount)) break;
        captured->Stage(engine.MutablePlayableMember(slot).voice);
        engine.MutablePlayableMember(slot).leaf = source.leaf;
        engine.MutablePlayableMember(slot).arm = installed.armToken;
        engine.MutablePlayableMember(slot).release = installed.releaseObserver;
        engine.SetPlayableMemberCompletion(slot,
            {childInstance, row.variableControlLeafEpochs[installedCount], installed.sourceTerminal});
        engine.MutablePlayableMember(slot).monitorSelection = installed.monitorSelection;
        engine.MutablePlayableMember(slot).dynamic = 0;
        if (!queueAdmission) {
            if (controlDiscrete) {
                controlOwner->variableControlInitialArms.Discrete()[memberIndex] = installed.armToken;
            } else {
                controlOwner->variableControlInitialArms.Continuous()[memberIndex] = installed.armToken;
            }
            if (row.variableControlIndependentFrontier) {
                if (controlDiscrete) ++controlOwner->variableControlInitialDiscreteMemberCount;
                else ++controlOwner->variableControlInitialContinuousMemberCount;
            }
        }
        if (controlOwner != &row) {
            const auto offset = controlDiscrete ? controlOwner->variableControlDiscreteMemberCount++
                : controlOwner->variableControlContinuousMemberOffset + controlOwner->variableControlContinuousMemberCount++;
            if (!engine.SetPlayableMemberReference(controlBases.member + offset,
                    engine.ReadPlayableMemberReference(logicalSlot))) break;
            engine.SetPlayableMemberOrdinal(controlBases.member + offset, controlOrdinal);
            if (!controlDiscrete && inheritedWeightCount != 0)
                controlOwner->VariablePayload().variableControlMemberWeights[controlOwner->variableControlContinuousMemberCount - 1u] =
                    inheritedWeights[0].segment;
            const auto leafSlot = controlOwner->scheduleLeafCount++;
            controlOwner->variableControlLeafInstances[leafSlot] = childInstance;
            controlOwner->variableControlLeafEpochs[leafSlot] = row.variableControlLeafEpochs[installedCount];
            ++controlOwner->pendingFutureCount;
            if (leafSlot == 0) {
                controlOwner->leaf = source.leaf;
                controlOwner->arm = installed.armToken;
                controlOwner->renderHandle = installed.renderHandle;
            }
        }
        engine.MutablePlayableMember(slot).render =
            installed.renderHandle;
        engine.MutablePlayableMember(slot).startFrame = leafStartFrame;
        if (!discreteMember)
            row.VariablePayload().variableControlMemberWeights[installedCount - discreteCount] = variableWeight;
        harken::TimelineEventPayload& payload =
            memberProgram->payloads[0];
        payload = {};
        payload.kind = harken::TimelineEventKind::Start;
        payload.target = capturedInput.facts->target;
        payload.reserved = harken::kTimelineEventTransientStartArm;
        harken::EventTemplate& event =
            memberProgram->events[0];
        event = {};
        event.logicCommitSequence = discreteMember
            ? row.variableControlDiscreteTicket
            : row.variableControlContinuousTicket;
        if (const auto* sourceRoot = ScheduleSourceNativeForestOwner(engine, *scratch))
            event.executionOrdinal = sourceRoot->continuationOrder.executionOrdinal;
        event.eventIndex = installedCount;
        event.transactionOrdinal = installedCount;
        event.subeventPhase = 20;
        event.frameOffsetFromEntry =
            static_cast<std::int64_t>(source.startOffsetFrames);
        event.payload = 0;
        event.armToken = installed.armToken;
        harken::TimelineProgramView& runtime =
            memberProgram->runtime;
        runtime = {};
        runtime.readFence = &memberProgram->readFence;
        runtime.generation = childInstance;
        runtime.payloads = &payload;
        runtime.payloadCount = 1;
        harken::ProgramView& schedule =
            memberProgram->schedule;
        schedule = {};
        schedule.ownerInstance = childInstance;
        schedule.ownerInstanceScheduleEpoch =
            row.variableControlLeafEpochs[installedCount];
        schedule.transactionId = event.logicCommitSequence;
        schedule.entryAnchorFrame = startFrame;
        schedule.events = &event;
        schedule.eventCount = 1;
        schedule.runtimeProgram = {childInstance, &runtime};
        schedule.armToken = installed.armToken;
        if (resourceService->queueMode || IsOrdinaryContainerStart(*resourceService)) {
            const auto member = resourceService->scheduleLeafCount;
            if (member >= engine.playableStorage.memberStride) break;
            if (member == 0) {
                resourceService->leaf = source.leaf;
                resourceService->arm = installed.armToken;
                resourceService->renderHandle = installed.renderHandle;
                resourceService->releaseObserver = installed.releaseObserver;
                resourceService->schedule = schedule;
            }
            ++resourceService->scheduleLeafCount;
            ++resourceService->pendingFutureCount;
            resourceService->ticket = provisionalTicket;
            if (!engine.SetPlayableMemberReference(resourceBases.member + member,
                    engine.ReadPlayableMemberReference(logicalSlot))) break;
        }
    }
    }
    if (installedCount != memberCount) {
        (void)CancelPreparedVariableControlInitial(engine, scratch);
        result.status = installFailure;
        return result;
    }
    if (!BindVariableScheduleMembers(engine, *scratch)) {
        (void)CancelPreparedVariableControlInitial(engine, scratch);
        result.status = harken::PlayableStartStatus::Backpressure;
        return result;
    }
    const auto reserveControlArms = [&](harken::EnginePlayableServiceRow& control) {
        return (!control.variableControlDiscreteDecision.Valid() ||
            engine.armGroups.Reserve(control.variableControlDiscreteDecision,
                control.variableControlInitialArms.Discrete().data(),
                static_cast<std::uint16_t>(control.variableControlInitialDiscreteMemberCount),
                &control.variableControlDiscreteArmGroup)) &&
            (!control.variableControlContinuousDecision.Valid() ||
            engine.armGroups.Reserve(control.variableControlContinuousDecision,
                control.variableControlInitialArms.Continuous().data(),
                static_cast<std::uint16_t>(control.variableControlInitialContinuousMemberCount),
                &control.variableControlContinuousArmGroup));
    };
    bool groupsReady = reserveControlArms(row);
    if (row.variableControlIndependentFrontier) {
        for (std::uint32_t index = 0; index < scratch->variableControlNestedVariableControlCount; ++index) {
            auto* control = engine.ResolvePlayableService(scratch->variableControlNestedServices[index]);
            if (control == nullptr || !reserveControlArms(*control)) groupsReady = false;
        }
    }
    if (!groupsReady) {
        (void)CancelPreparedVariableControlInitial(engine, scratch);
        result.status = harken::PlayableStartStatus::Capacity;
        return result;
    }
    if (memberCount != 0) {
        const std::size_t firstLogicalSlot = base +
            (discreteCount != 0
                 ? 0u
                 : row.variableControlContinuousMemberOffset);
        std::size_t firstMemberSlot = 0;
        if (!engine.ResolvePlayableMemberSlot(firstLogicalSlot, &firstMemberSlot)) {
            (void)CancelPreparedVariableControlInitial(engine, scratch);
            result.status = harken::PlayableStartStatus::Capacity;
            return result;
        }
        row.leaf = engine.ReadPlayableMember(firstMemberSlot).leaf;
        row.arm = engine.ReadPlayableMember(firstMemberSlot).arm;
        row.renderHandle = engine.ReadPlayableMember(
            firstMemberSlot).render;
    }
    // Transfer every prepared playable/container reservation into the shared
    // executor. Root starts expose their root through the executor's external
    // context; nested Action starts adopt their inner root alongside the
    // already adopted outer path so the complete Action tree has one rollback
    // transaction.
    const bool executorOwnsNestedTree = scratch->variableControlOuterTreeTokensAdopted ||
        continuationParent != nullptr;
    if (executorOwnsRoot || executorOwnsNestedTree) {
        if (executorOwnsNestedTree &&
            !scratch->playableTreeExecutor.AdoptPreparedInstanceReservation(
                &preparedRoot)) {
            (void)scratch->playableTreeExecutor.Cancel(
                engine.playableInstances);
            (void)CancelPreparedVariableControlInitial(engine, scratch);
            result.status = harken::PlayableStartStatus::Capacity;
            return result;
        }
        for (std::uint32_t index = 0;
             index < scratch->variableControlChildCount; ++index) {
            if (scratch->storage.variableControlScheduleOwned[index] != 0) continue;
            if (!scratch->playableTreeExecutor.AdoptPreparedInstanceReservation(
                    &scratch->variableControlChildren[index])) {
                (void)CancelPreparedVariableControlInitial(engine, scratch);
                result.status = harken::PlayableStartStatus::Capacity;
                return result;
            }
        }
        for (std::uint32_t index = 0;
             index < scratch->variableControlLeafChildCount; ++index) {
            if (!scratch->playableTreeExecutor.AdoptPreparedInstanceReservation(
                    &scratch->variableControlLeafChildren[index])) {
                (void)CancelPreparedVariableControlInitial(engine, scratch);
                result.status = harken::PlayableStartStatus::Capacity;
                return result;
            }
        }
        for (std::uint32_t index = 0;
             index < scratch->variableControlContainerRowCount; ++index) {
            if (!scratch->playableTreeExecutor.AdoptPreparedContainerReservation(
                    &scratch->variableControlContainerRows[index])) {
                (void)CancelPreparedVariableControlInitial(engine, scratch);
                result.status = harken::PlayableStartStatus::Capacity;
                return result;
            }
        }
        if (!scratch->playableTreeExecutor.AdoptPreparedContainerReservation(
                &scratch->variableControlControllerRow)) {
            (void)CancelPreparedVariableControlInitial(engine, scratch);
            result.status = harken::PlayableStartStatus::Capacity;
            return result;
        }
        if (scratch->variableControlNestedQueueSuccessor.Valid() &&
            !scratch->playableTreeExecutor.AdoptPreparedInstanceReservation(
                &scratch->variableControlNestedQueueSuccessor)) {
            (void)CancelPreparedVariableControlInitial(engine, scratch);
            result.status = harken::PlayableStartStatus::Capacity;
            return result;
        }
        scratch->variableControlTreeTokensAdopted = true;
    }
    if (!FreezeInitialQueuePrograms(engine, row)) {
        (void)CancelPreparedVariableControlInitial(engine, scratch);
        result.status = harken::PlayableStartStatus::Capacity;
        return result;
    }
    scratch->prepared = true;
    result.status = harken::PlayableStartStatus::Accepted;
    result.instance = instance;
    result.ticket = provisionalTicket;
    return result;
}

harken::PlayableStartResult PrepareVariableControlInitial(
    harken::Engine& engine,
    const harken::PlayableWorldViewV1& world,
    const harken::PlayableStartRequest& request,
    const harken::ContainerProgramViewV3& program,
    const harken::DiscreteGridSelection* discrete,
    const harken::ContinuousGridWeight* continuous,
    std::uint32_t continuousCount,
    harken::BankVersionToken bank,
    harken::EnginePlayableServiceRow& row,
    harken::LogicCommitSequence provisionalTicket,
    const harken::PlayableRootMetadata& rootMetadata,
    harken::EngineActionPlayScratch* scratch,
    std::uint64_t admittedStartFrame = 0,
    bool pendingImmediateLane = false,
    harken::VariableReadCutRef* initialVariableCut = nullptr,
    harken::VariablePlaybackOrder initialVariableOrder = {},
    ContainerPreparationContext* schedulePreparation = nullptr) noexcept;

harken::PlayableStartResult PrepareVariableControlInitial(
    harken::Engine& engine,
    const harken::PackPlaybackView& world,
    const harken::PackPartitionLease& packLease,
    const harken::PlayableStartRequest& request,
    const harken::ContainerProgramViewV3& program,
    const harken::DiscreteGridSelection* discrete,
    const harken::ContinuousGridWeight* continuous,
    std::uint32_t continuousCount,
    harken::BankVersionToken bank,
    harken::EnginePlayableServiceRow& row,
    harken::LogicCommitSequence provisionalTicket,
    const harken::PlayableRootMetadata& rootMetadata,
    harken::EngineActionPlayScratch* scratch,
    std::uint64_t admittedStartFrame = 0,
    bool pendingImmediateLane = false,
    harken::VariableReadCutRef* initialVariableCut = nullptr,
    harken::VariablePlaybackOrder initialVariableOrder = {},
    ContainerPreparationContext* schedulePreparation = nullptr) noexcept;

enum class InitialFrontierPrepareStatus : std::uint8_t {
    Ready,
    // Batch precheck refused before any write. No frontier activation exists yet.
    TransientAdmission,
    Failed,
    FailedCapacity,
    FailedGenerationExhausted
};

template <typename WorldView>
bool PrepareNestedVariableControlOuterTree(
    harken::Engine& engine,
    const WorldView& world,
    const harken::PlayableStartRequest& request,
    const harken::SelectionPathNodeV1* path,
    std::uint32_t pathCount,
    harken::EngineActionPlayScratch* scratch,
    harken::ActionFiringHandle actionFiring = 0,
    std::uint32_t actionExecutionOrdinal = UINT32_MAX,
    harken::PlayableInstanceHandle preparedParent = 0) noexcept {
    if (scratch == nullptr || path == nullptr || pathCount == 0 ||
        pathCount > harken::kSelectionPathNodeCapacity ||
        request.root.kind != harken::PlayableKindV1::Container ||
        scratch->variableControlNested ||
        scratch->variableControlOuterRoot.Valid()) {
        return false;
    }
    const auto authority = [&]() noexcept {
        if constexpr (std::is_same_v<WorldView, harken::PackPlaybackView>) {
            return harken::PlayableExecutionAuthority::Pack(world);
        } else {
            return harken::PlayableExecutionAuthority::Current(world);
        }
    }();
    const auto resolve = [&](const harken::PlayableRefV1& ref) noexcept
        -> const harken::ContainerProgramViewV3* {
        const harken::ContainerProgramViewV3* program = nullptr;
        return ResolveSharedContainerProgram(
                   authority, world, ref, &program)
            ? program
            : nullptr;
    };
    const auto loopLimitFor = [&](VnObjectId stableId) noexcept {
        return ReadPlayableLoopCount(world, stableId);
    };
    const auto* rootProgram = resolve(request.root);
    if (rootProgram == nullptr ||
        rootProgram->mode == harken::ContainerModeV1::VariableControl) {
        return false;
    }
    harken::PlayableRootMetadata metadata{};
    metadata.projectId = PlayableWorldProjectId(world);
    metadata.definitionKind = harken::PlayableKind::Container;
    metadata.definitionStableId = request.root.stableId;
    metadata.programSemanticFingerprint =
        request.root.expectedProgramSemanticFingerprint;
    metadata.worldGeneration = VariableControlWorldGeneration(world, nullptr);
    metadata.invocationEmitter = request.emitter;
    metadata.actionFiring = actionFiring;
    metadata.actionExecutionOrdinal = actionExecutionOrdinal;
    if (!engine.playableInstances.PrepareAcquire(
            harken::PlayableKind::Container, preparedParent,
            &scratch->variableControlOuterRoot, request.playbackRequest, request.emitterOrigin) ||
        !engine.playableInstances.SetPreparedRootMetadata(
            scratch->variableControlOuterRoot, metadata) ||
        !engine.containerPlayback.Prepare(
            engine.playableInstances,
            scratch->variableControlOuterRoot.Handle(),
            scratch->variableControlOuterRoot.ScheduleEpoch(),
            rootProgram->containerStableId,
            rootProgram->programSemanticFingerprint,
            static_cast<std::uint8_t>(rootProgram->mode),
            loopLimitFor(rootProgram->containerStableId),
            &scratch->variableControlOuterContainerRow)) {
        if (scratch->variableControlOuterContainerRow.Valid()) {
            (void)engine.containerPlayback.Cancel(
                &scratch->variableControlOuterContainerRow);
        }
        if (scratch->variableControlOuterRoot.Valid()) {
            (void)engine.playableInstances.CancelPrepared(
                &scratch->variableControlOuterRoot);
        }
        return false;
    }
    const auto fail = [&]() noexcept {
        if (scratch->variableControlOuterTreeTokensAdopted) {
            (void)scratch->playableTreeExecutor.Cancel(
                engine.playableInstances);
            scratch->variableControlOuterTreeTokensAdopted = false;
        }
        for (std::uint32_t index =
                 scratch->variableControlOuterPathContainerRowCount;
             index-- > 0;) {
            (void)engine.containerPlayback.Cancel(
                &scratch->variableControlOuterPathContainerRows[index]);
        }
        for (std::uint32_t index = scratch->variableControlOuterPathChildCount;
             index-- > 0;) {
            (void)engine.playableInstances.CancelPrepared(
                &scratch->variableControlOuterPathChildren[index]);
        }
        if (scratch->variableControlOuterContainerRow.Valid()) {
            (void)engine.containerPlayback.Cancel(
                &scratch->variableControlOuterContainerRow);
        }
        if (scratch->variableControlOuterRoot.Valid()) {
            (void)engine.playableInstances.CancelPrepared(
                &scratch->variableControlOuterRoot);
        }
        scratch->variableControlOuterPathContainerRowCount = 0;
        scratch->variableControlOuterPathChildCount = 0;
        return false;
    };

    ObservePreparedContent(engine, scratch->variableControlOuterRoot, MonitorContentFor(world, request.root));
    harken::PlayableInstanceHandle parent =
        scratch->variableControlOuterRoot.Handle();
    const harken::ContainerProgramViewV3* currentProgram = rootProgram;
    for (std::uint32_t index = 0; index + 1u < pathCount; ++index) {
        const harken::ContainerChildProgramViewV2* child = nullptr;
        if (!ResolveSharedContainerChild(
                authority, *currentProgram, path[index].childOrdinal,
                &child) ||
            child == nullptr ||
            child->playable.kind != harken::PlayableKindV1::Container ||
            scratch->variableControlOuterPathChildCount >=
                scratch->variableControlOuterPathChildren.size() ||
            scratch->variableControlOuterPathContainerRowCount >=
                scratch->variableControlOuterPathContainerRows.size() ||
            !engine.playableInstances.PrepareAcquire(
                harken::PlayableKind::Container, parent,
                &scratch->variableControlOuterPathChildren[
                    scratch->variableControlOuterPathChildCount])) {
            return fail();
        }
        auto& childPrepared = scratch->variableControlOuterPathChildren[
            scratch->variableControlOuterPathChildCount++];
        ObservePreparedContent(engine, childPrepared, MonitorContentFor(world, child->playable));
        const auto childHandle = childPrepared.Handle();
        const auto childEpoch = childPrepared.ScheduleEpoch();
        const auto* childProgram = resolve(child->playable);
        if (childProgram == nullptr ||
            childProgram->mode == harken::ContainerModeV1::VariableControl ||
            !engine.containerPlayback.Prepare(engine.playableInstances, childHandle, childEpoch, childProgram->containerStableId,
                childProgram->programSemanticFingerprint,
                static_cast<std::uint8_t>(childProgram->mode),
                loopLimitFor(childProgram->containerStableId),
                &scratch->variableControlOuterPathContainerRows[
                    scratch->variableControlOuterPathContainerRowCount])) {
            return fail();
        }
        ++scratch->variableControlOuterPathContainerRowCount;
        parent = childHandle;
        currentProgram = childProgram;
    }
    const harken::ContainerChildProgramViewV2* finalChild = nullptr;
    if (!ResolveSharedContainerChild(
            authority, *currentProgram, path[pathCount - 1u].childOrdinal,
            &finalChild) ||
        finalChild == nullptr ||
        finalChild->playable.kind != harken::PlayableKindV1::Container) {
        return fail();
    }
    const auto* finalProgram = resolve(finalChild->playable);
    if (finalProgram == nullptr ||
        finalProgram->mode != harken::ContainerModeV1::VariableControl) {
        return fail();
    }

    // Keep the complete outer path in the same executor transaction as the
    // nested VariableControl start.  The adapter-owned tokens remain in the
    // scratch object for identity publication, while the executor becomes
    // their single cancellation/commit owner.
    scratch->variableControlOuterTreeTokensAdopted = true;
    if (!scratch->playableTreeExecutor.AdoptPreparedInstanceReservation(
            &scratch->variableControlOuterRoot)) {
        return fail();
    }
    for (std::uint32_t index = 0;
         index < scratch->variableControlOuterPathChildCount; ++index) {
        if (!scratch->playableTreeExecutor.AdoptPreparedInstanceReservation(
                &scratch->variableControlOuterPathChildren[index])) {
            return fail();
        }
    }
    if (!scratch->playableTreeExecutor.AdoptPreparedContainerReservation(
            &scratch->variableControlOuterContainerRow)) {
        return fail();
    }
    for (std::uint32_t index = 0;
         index < scratch->variableControlOuterPathContainerRowCount; ++index) {
        if (!scratch->playableTreeExecutor.AdoptPreparedContainerReservation(
                &scratch->variableControlOuterPathContainerRows[index])) {
            return fail();
        }
    }
    scratch->variableControlParentInstance = parent;
    scratch->variableControlParentEpoch =
        pathCount == 1u ? scratch->variableControlOuterRoot.ScheduleEpoch()
            : scratch->variableControlOuterPathChildren[pathCount - 2u].ScheduleEpoch();
    scratch->variableControlNested = true;
    scratch->variableControlOuterRootMetadata = metadata;
    scratch->variableControlNestedPrefixCount = pathCount;
    for (std::uint32_t index = 0; index < pathCount; ++index) {
        scratch->variableControlNestedPrefixPath[index] = path[index];
        scratch->variableControlNestedPrefixOrdinals[index] =
            path[index].childOrdinal;
    }
    return true;
}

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

template <typename WorldView>
bool PrepareFrontierContainerPath(harken::Engine&, harken::EngineActionPlayScratch&,
    harken::EnginePlayableServiceRow&, const harken::PlayableExecutionAuthority&, const WorldView&,
    const harken::PlayableRefV1&, harken::PlayableInstanceHandle, std::uint64_t, std::uint64_t,
    std::uint64_t, std::uint64_t, std::uint64_t, std::uint64_t, PreparedFrontierPath&, bool = false,
    QueueActionInitialization = {}) noexcept;

template <typename WorldView>
bool ResolveStaticQueueChildTerminal(const WorldView& world,
    harken::PlayableRefV1 current, harken::PlayableRefV1* terminal,
    std::uint32_t capacity = harken::kSelectionPathNodeCapacity) noexcept {
    for (std::uint32_t depth = 0; current.kind == harken::PlayableKindV1::Container; ++depth) {
        const auto* program = FindVariableControlNestedContainer(world, current);
        if (depth >= capacity || program == nullptr || program->childCount != 1 ||
            program->children == nullptr ||
            (program->mode != harken::ContainerModeV1::Random &&
             program->mode != harken::ContainerModeV1::Sequence) ||
            ReadPlayableLoopCount(world, current.stableId) != 1) return false;
        current = program->children[0].playable;
    }
    *terminal = current;
    return true;
}

QueueContinuationPrepareStatus PrepareQueueContinuation(
    harken::Engine& engine, const harken::PlayableWorldViewV1& world,
    const harken::ContainerProgramViewV3& program,
    harken::EnginePlayableServiceRow& row,
    harken::RetiredQueueSourceProof retiredSource = {}) noexcept;

template <typename WorldView>
bool PrepareFrontierContainerPath(
    harken::Engine& engine, harken::EngineActionPlayScratch& scratch,
    harken::EnginePlayableServiceRow& parentService,
    const harken::PlayableExecutionAuthority& authority, const WorldView& world,
    const harken::PlayableRefV1& child, harken::PlayableInstanceHandle parent,
    std::uint64_t parentEpoch, std::uint64_t worldFingerprint,
    std::uint64_t callerSeed, std::uint64_t ticket, std::uint64_t startFrame,
    std::uint64_t loopIteration, PreparedFrontierPath& result,
    bool stopBeforeVariableControl, QueueActionInitialization action) noexcept {
    auto& workspace = engine.frontierExpansion;
    const bool adopted = result.adoptedSelectionCount != 0;
    if (workspace.occupied || !workspace.nodes.ConstructThrough(1u) || (!adopted && (parent == 0 || parentEpoch == 0)) ||
        result.selectionCount >= result.path.size()) return false;
    const auto parentView = engine.playableInstances.Classify(parent);
    if (!adopted && (!parentView.live || parentView.scheduleEpoch != parentEpoch)) return false;
    workspace.occupied = true;
    workspace.count = 1;
    struct ReleaseWorkspace {
        harken::EngineFrontierExpansionScratch& value;
        ~ReleaseWorkspace() { value.count = 0; value.occupied = false; }
    } release{workspace};
    workspace.nodes[0] = {};
    workspace.nodes[0].authored = child;
    workspace.nodes[0].parent = parent;
    workspace.nodes[0].parentEpoch = parentEpoch;
    workspace.nodes[0].depth = result.selectionCount;
    workspace.nodes[0].service = PlayableServiceReference(parentService);
    result.firstNewDepth = result.selectionCount;
    for (std::uint32_t index = 0; index < workspace.count; ++index) {
        auto& node = workspace.nodes[index];
        if (node.authored.kind != harken::PlayableKindV1::Container) {
            result.terminal = node.authored;
            result.terminalParent = node.parent;
            result.terminalParentEpoch = node.parentEpoch;
            result.resourceService = node.service;
            break;
        }
        if (node.depth >= result.path.size()) return false;
        const harken::ContainerProgramViewV3* program = nullptr;
        if (!ResolveSharedContainerProgram(authority, world, node.authored, &program) || program == nullptr)
            return false;
        if (!adopted && stopBeforeVariableControl && program->mode == harken::ContainerModeV1::VariableControl) {
            result.terminal = node.authored;
            result.terminalParent = node.parent;
            result.terminalParentEpoch = node.parentEpoch;
            result.resourceService = node.service;
            break;
        }
        const bool queue = program->mode == harken::ContainerModeV1::SequenceQueue ||
            program->mode == harken::ContainerModeV1::RandomQueue;
        const bool control = adopted && program->mode == harken::ContainerModeV1::VariableControl;
        if (!queue && !control && program->mode != harken::ContainerModeV1::Sequence &&
            program->mode != harken::ContainerModeV1::Random) return false;
        auto& tree = scratch.playableTreeExecutor;
        if (adopted) {
            if (node.depth >= result.adoptedSelectionCount) return false;
            node.instance = result.containers[node.depth];
            if (node.depth == 0 && node.instance == parentService.ownerInstance)
                node.instanceEpoch = parentService.ownerEpoch;
            else {
                for (std::size_t slot = 0; slot < tree.PreparedInstanceCensusCount(); ++slot) {
                    const auto* token = tree.PreparedInstanceCensusToken(slot);
                    if (token != nullptr && token->Valid() && token->Handle() == node.instance &&
                        token->Parent() == node.parent) node.instanceEpoch = token->ScheduleEpoch();
                }
                const auto& future = scratch.variableControlNestedQueueSuccessor;
                if (future.Valid() && future.Handle() == node.instance && future.Parent() == node.parent)
                    node.instanceEpoch = future.ScheduleEpoch();
                for (const auto& token : scratch.variableControlChildren)
                    if (token.Valid() && token.Handle() == node.instance && token.Parent() == node.parent)
                        node.instanceEpoch = token.ScheduleEpoch();
            }
            if (node.instance == 0 || node.instanceEpoch == 0) return false;
        } else {
            if (!tree.PrepareInstance(engine.playableInstances, harken::PlayableKind::Container, node.parent)) return false;
            const auto instanceSlot = tree.InstanceReservationCount() - 1u;
            node.instance = tree.PreparedInstanceHandle(instanceSlot);
            node.instanceEpoch = tree.PreparedInstanceEpoch(instanceSlot);
        }
        ObservePreparedContent(engine, tree, node.instance, MonitorContentFor(world, node.authored));
        if (!adopted && !tree.PrepareContainer(engine.playableInstances, engine.containerPlayback,
                node.instance, node.instanceEpoch, program->containerStableId,
                program->programSemanticFingerprint, static_cast<std::uint8_t>(program->mode),
                ReadPlayableLoopCount(world, program->containerStableId))) return false;
        auto* serviceParent = engine.ResolvePlayableService(node.service);
        if (serviceParent == nullptr) return false;
        const bool adoptedRoot = adopted && node.depth == 0 && node.instance == parentService.ownerInstance;
        auto* service = adoptedRoot ? &parentService : nullptr;
        if (!adoptedRoot && adopted) {
            for (auto& existing : engine.playableServices) {
                if (existing.partition.Valid() && existing.ownerInstance == node.instance &&
                    existing.ownerEpoch == node.instanceEpoch && existing.actionPrepared &&
                    existing.invocation == parentService.invocation) {
                    service = &existing;
                    service->parentService = PlayableServiceReference(*serviceParent);
                    break;
                }
            }
        }
        if (service == nullptr) service = PrepareFrontierPathService(engine, scratch, *serviceParent,
            node.instance, node.instanceEpoch, *program);
        if (service == nullptr) return false;
        service->ordinaryLifecycleOwned = !control;
        if (!adoptedRoot && node.depth != 0)
            service->parentChildOrdinal = result.ordinals[node.depth - 1u];
        node.service = PlayableServiceReference(*service);
        if (!adoptedRoot) {
            if (!result.rootService.Valid()) result.rootService = node.service;
            else if (!serviceParent->variableControlInstance.Valid())
                serviceParent->frontierChildService = node.service;
        }
        result.containers[node.depth] = node.instance;
        const harken::ContainerChildProgramViewV2* selected = nullptr;
        if (queue) {
            SharedInitialFrontier frontier{};
            const SharedInitialFrontierRequest request{
                {parentService.Invocation().worldGeneration, worldFingerprint,
                 parentService.root.stableId, parentService.Invocation().invocationEmitter, callerSeed, ticket, action},
                result.ordinals.data(), node.depth, engine.config.mixRate.SampleRate(),
                engine.config.maxKnownScheduleLeaves, harken::kSelectionPathNodeCapacity};
            const auto frontierStatus = PrepareSharedInitialFrontier(
                engine, world, node.authored, program, nullptr, request, &frontier);
            if ((frontierStatus != SharedInitialFrontierStatus::Ok && frontierStatus != SharedInitialFrontierStatus::ZeroWork) ||
                frontier.authoredChild == nullptr ||
                (!service->queueInstance.Valid() && !PrepareFrontierQueueMode(engine, scratch, *service, *program,
                    frontier.queue.frontier.initial, frontier.queue.frontier.resetInitial,
                    frontier.queue.frontier.next, frontier.queue.randomSeed,
                    frontier.queue.frontier.status == harken::QueueSequenceStepStatus::Successor, action))) return false;
            node.selectedOrdinal = frontier.queue.frontier.initial.currentChildOrdinal;
            selected = frontier.authoredChild;
            if (adopted && node.selectedOrdinal != result.ordinals[node.depth]) return false;
        } else if (adopted) {
            node.selectedOrdinal = result.ordinals[node.depth];
            if (!ResolveSharedContainerChild(authority, *program, node.selectedOrdinal, &selected) || selected == nullptr)
                return false;
        } else {
            if (scratch.selectionPlayCount >= scratch.selectionPlays.size()) return false;
            harken::SelectionMemoryKeyV1 key{};
            key.world = parentService.Invocation().worldGeneration;
            key.containerStableId = program->containerStableId;
            key.programSemanticFingerprint = program->programSemanticFingerprint;
            key.memoryScope = program->memoryScope;
            key.emitterSlot = program->memoryScope == harken::MemoryScopeV1::Global
                ? UINT32_MAX : static_cast<std::uint32_t>(parentService.Invocation().invocationEmitter);
            key.emitterGeneration = program->memoryScope == harken::MemoryScopeV1::Global
                ? 0 : static_cast<std::uint32_t>(parentService.Invocation().invocationEmitter >> 32);
            const auto slot = scratch.selectionPlayCount;
            auto& prepared = scratch.selectionPlays[slot];
            OrdinarySuccessorPath selectedPath;
            if (!BuildOrdinarySuccessorPath(engine, parentService, result.ordinals.data(), result.path.data(),
                    node.depth, selectedPath)) return false;
            if (PrepareSharedSelectionPlay(engine, key, program, worldFingerprint,
                    selectedPath.root.stableId,
                    selectedPath.seed == nullptr ? callerSeed : selectedPath.seed->derivedCallerSeed,
                    selectedPath.seed == nullptr ? ticket : selectedPath.seed->acceptedPostOrdinal,
                    selectedPath.count, selectedPath.nodes.data(),
                    node.depth == 0 ? 0 : result.ordinals[node.depth - 1u], ticket, slot,
                    startFrame, &prepared, &node.selectedOrdinal, loopIteration) !=
                    harken::SelectionMemoryStatusV1::Ok) return false;
            ++scratch.selectionPlayCount;
            auto& context = scratch.selectionOwnerContexts[slot];
            context = {&engine.selectionMemory, &prepared, false};
            if ((!stopBeforeVariableControl && !RegisterFrontierPreparedOwner(scratch, &context, ValidatePreparedSelectionOwner,
                    CommitPreparedSelectionOwner, CancelPreparedSelectionOwner)) ||
                !ResolveSharedContainerChild(authority, *program, node.selectedOrdinal, &selected) || selected == nullptr)
                return false;
        }
        result.path[node.depth] = MakeContainerSelectionPathNode(program->containerStableId, node.selectedOrdinal);
        result.ordinals[node.depth] = node.selectedOrdinal;
        result.selectionCount = node.depth + 1u;
        result.terminalChild = selected;
        if (workspace.count == UINT32_MAX || !workspace.nodes.ConstructThrough(workspace.count + 1u)) return false;
        auto& next = workspace.nodes[workspace.count++];
        next = {};
        next.parentIndex = index;
        next.parent = node.instance;
        next.parentEpoch = node.instanceEpoch;
        next.depth = node.depth + 1u;
        next.authored = selected->playable;
        next.service = node.service;
    }
    if (result.terminalParent == 0) return false;
    for (std::uint32_t index = 0; index < workspace.count; ++index) {
        const auto& node = workspace.nodes[index];
        if (node.instance == 0) continue;
        auto* service = engine.ResolvePlayableService(node.service);
        if (service == nullptr) return false;
        service->selectionPath = result.path;
        if (!service->variableControlInstance.Valid()) {
            service->root = parentService.VariableControlPropertyRoot().stableId != VnObjectId{}
                ? parentService.VariableControlPropertyRoot() : parentService.root;
            service->selectedChildOrdinals = result.ordinals;
            service->selectionCount = result.selectionCount;
        }
        service->containerInstances = result.containers;
        service->containerInstanceCount = result.selectionCount;
        if (!adopted || (service != &parentService &&
                service != engine.ResolvePlayableService(result.resourceService)))
            service->activeLeafInstance = 0;
    }
    return true;
}

template <typename WorldView>
bool PrepareVariableControlChildFrontier(harken::Engine& engine, const WorldView& world,
    const harken::PlayableStartRequest& request, const harken::ContainerProgramViewV3& controlProgram,
    harken::EngineActionPlayScratch& scratch,
    harken::EnginePlayableServiceRow& row, const MaterializedScheduleLeaf& pathLeaf,
    harken::PlayableInstanceHandle leaf, std::uint64_t ticket, std::uint64_t startFrame) noexcept {
    if (pathLeaf.selectionCount < 2u || pathLeaf.selectionCount > harken::kSelectionPathNodeCapacity) return false;
    const auto authority = [&]() {
        if constexpr (std::is_same_v<WorldView, harken::PackPlaybackView>) return harken::PlayableExecutionAuthority::Pack(world);
        else return harken::PlayableExecutionAuthority::Current(world);
    }();
    const auto fingerprint = [&]() {
        if constexpr (std::is_same_v<WorldView, harken::PackPlaybackView>) return world.WorldSemanticFingerprint();
        else return world.identity.runtimeSemanticFingerprint;
    }();
    PreparedFrontierPath path{};
    const auto prefix = row.VariableControlPropertyRoot().stableId != VnObjectId{} ? row.selectionCount : 0u;
    if (prefix > path.path.size() - pathLeaf.selectionCount || prefix > row.containerInstanceCount) return false;
    path.adoptedSelectionCount = prefix + pathLeaf.selectionCount;
    std::copy_n(row.selectionPath.begin(), prefix, path.path.begin());
    std::copy_n(row.selectedChildOrdinals.begin(), prefix, path.ordinals.begin());
    std::copy_n(row.containerInstances.begin(), prefix, path.containers.begin());
    std::copy_n(pathLeaf.selectedOrdinals.begin(), pathLeaf.selectionCount, path.ordinals.begin() + prefix);
    auto current = leaf;
    for (std::uint32_t depth = pathLeaf.selectionCount; depth != 0; --depth) {
        const harken::PreparedPlayableInstance* token = nullptr;
        for (const auto& candidate : scratch.variableControlChildren)
            if (candidate.Valid() && candidate.Handle() == current) token = &candidate;
        if (token == nullptr)
            for (const auto& candidate : scratch.variableControlLeafChildren)
                if (candidate.Valid() && candidate.Handle() == current) token = &candidate;
        if (token == nullptr) return false;
        current = token->Parent();
        path.containers[prefix + depth - 1u] = current;
    }
    if (current != row.ownerInstance) return false;
    const harken::ContainerChildProgramViewV2* selected = nullptr;
    if (!ResolveSharedContainerChild(authority, controlProgram, path.ordinals[prefix], &selected) ||
        selected == nullptr) return false;
    path.path[prefix] = MakeContainerSelectionPathNode(controlProgram.containerStableId, path.ordinals[prefix]);
    path.selectionCount = prefix + 1u;
    if (!PrepareFrontierContainerPath(engine, scratch, row, authority, world, selected->playable,
            row.ownerInstance, row.ownerEpoch, fingerprint, request.callerSeed, ticket, startFrame, 0, path)) return false;
    auto terminalInstance = leaf;
    if (path.terminal.kind == harken::PlayableKindV1::Track || path.terminal.kind == harken::PlayableKindV1::Segment) {
        if (path.selectionCount >= path.containers.size()) return false;
        terminalInstance = pathLeaf.leaf.kind == harken::PlayableKindV1::Sound
            ? path.containers[path.selectionCount] : leaf;
        const auto token = std::find_if(scratch.variableControlChildren.begin(), scratch.variableControlChildren.end(),
            [&](const auto& candidate) { return candidate.Valid() && candidate.Handle() == terminalInstance &&
                candidate.Parent() == path.terminalParent; });
        if (token == scratch.variableControlChildren.end()) return false;
        const auto policy = std::find_if(scratch.storage.frontierPolicies.begin(),
            scratch.storage.frontierPolicies.begin() + scratch.frontierPolicyCount, [&](const auto& node) {
                return node.instance == terminalInstance && node.instanceEpoch == token->ScheduleEpoch() &&
                    node.parent == path.terminalParent && node.authored.kind == path.terminal.kind &&
                    node.authored.stableId == path.terminal.stableId &&
                    node.authored.expectedProgramSemanticFingerprint == path.terminal.expectedProgramSemanticFingerprint;
            });
        if (policy == scratch.storage.frontierPolicies.begin() + scratch.frontierPolicyCount) return false;
    } else if (path.terminal.kind != harken::PlayableKindV1::Sound) return false;
    auto* resource = engine.ResolvePlayableService(path.resourceService);
    if (resource == nullptr) return false;
    resource->activeLeafInstance = terminalInstance;
    if (pathLeaf.leaf.kind == harken::PlayableKindV1::Track || pathLeaf.leaf.kind == harken::PlayableKindV1::Segment) {
        MaterializedScheduleSet materialized{};
        const auto status = [&]() noexcept {
            if constexpr (std::is_same_v<WorldView, harken::PackPlaybackView>)
                return MaterializeSchedule(world, path.terminal, engine.config.mixRate.SampleRate(),
                    engine.config.maxKnownScheduleLeaves, harken::kSelectionPathNodeCapacity, &materialized);
            else return MaterializeSchedule(world, path.terminal, engine.config.mixRate.SampleRate(), &materialized);
        }();
        if (status != ScheduleMaterializeStatus::ZeroWork ||
            materialized.zeroWorkCompletionOffsetFrames > UINT64_MAX - startFrame) return false;
        resource->hasZeroWorkCompletion = true;
        resource->zeroWorkCompletionFrame = startFrame + materialized.zeroWorkCompletionOffsetFrames;
        resource->pendingFutureCount = 1;
        if (resource->queueMode) {
            resource->QueuePayload().queueCompletionFrame = resource->zeroWorkCompletionFrame;
            if (resource->queueSignalOnlyNoOverlap && !resource->queueNaturalEnd) {
                harken::EngineFrontierQueueOwnerContext* queue = nullptr;
                for (std::uint32_t index = 0; index < scratch.frontierQueueCount; ++index) {
                    auto& candidate = scratch.storage.frontierQueues[index];
                    if (engine.ResolvePlayableService(candidate.service) != resource) continue;
                    if (queue != nullptr) return false;
                    queue = &candidate;
                }
                if (queue == nullptr || !queue->prepared.Valid()) return false;
                auto& current = queue->current;
                if (current.engine != nullptr || current.decision.Valid() ||
                    current.occurrencePrepared || resource->QueuePayload().queueCurrentOccurrence.generation != 0) return false;
                current.engine = &engine;
                current.service = queue->service;
                queue->binding.current = &current;
                if (!RegisterFrontierPreparedOwner(scratch, &current, ValidateFrontierQueueCurrentOwner,
                        CommitFrontierQueueCurrentOwner, CancelFrontierQueueCurrentOwner) ||
                    !RegisterFrontierPreparedOwner(scratch, &queue->binding, ValidateFrontierQueueBindings,
                        CommitFrontierQueueBindings, CancelFrontierQueueBindings)) return false;
                // Logical currents own a real decision and occurrence without a render source.
                harken::DecisionReserveRequest reserve{};
                reserve.world = resource->Invocation().worldGeneration;
                reserve.transport = engine.timelinePool.Epoch();
                reserve.expectedContinuationGeneration = resource->ownerEpoch;
                reserve.sliceCount = 1;
                if (!engine.PrepareOriginalQueueDecisionReservation(reserve, &current.decision)) return false;
                resource->QueueFiling().queueDecision = current.decision.Token();
                harken::OccurrenceKey key{};
                key.arrangingInstance = resource->ownerInstance;
                key.clipId = path.terminal.stableId;
                key.occurrenceOrdinal = path.ordinals[path.selectionCount - 1u];
                if (!engine.PrepareOriginalOccurrence(key, &current.occurrence)) return false;
                current.occurrencePrepared = true;
                resource->QueuePayload().queueCurrentOccurrence = current.occurrence;
                resource->queueDeferredNeedsFullPreparation = true;
            }
        }
        else {
            resource->zeroWorkMarker = true;
            resource->startFrame = resource->zeroWorkCompletionFrame;
        }
    }
    return true;
}

std::uint32_t ReadPlayableLoopCount(
    const harken::PlayableWorldViewV1& world,
    VnObjectId stableId) noexcept;

std::uint32_t ReadPlayableLoopCount(
    const harken::PackPlaybackView& world,
    VnObjectId stableId, harken::playableproperties::ContentPropertyKindV1 kind) noexcept;

const harken::PlayableWorldViewV1* ContainerLoopWorld(
    harken::Engine& engine,
    harken::EnginePlayableServiceRow& row) noexcept;

std::uint64_t RollingPlayablePublicationFrame(const harken::Engine& engine,
    std::uint64_t observedAudioSequence, std::uint64_t requestedFrame) noexcept;

std::uint64_t RollingPlayablePublicationFrame(const harken::Engine& engine,
    std::uint64_t observedAudioSequence, std::uint64_t requestedFrame) noexcept;

enum class PendingScheduleEntryStatus : std::uint8_t { Published, Waiting, Failed, Prepared };

enum class QueueChildObservation { Playback, ArrangementBoundary };

enum class VariableRetargetPrepareStatus : std::uint8_t {
    NoChange = 0,
    Prepared = 1,
    Retry = 2,
    Fatal = 3,
    Capacity = 4,
    FatalCapacity,
    FatalGenerationExhausted,
};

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

void RefreshPlayableChildObservation(
    const harken::Engine& engine,
    harken::EnginePlayableServiceRow& row) noexcept;

struct PlayableChildObservationRefreshGuard {
    const harken::Engine& engine;
    harken::EnginePlayableServiceRow& row;
    bool enabled = false;

    ~PlayableChildObservationRefreshGuard() {
        if (enabled &&
            row.phase != harken::EnginePlayableStartPhase::Free) {
            RefreshPlayableChildObservation(engine, row);
        }
    }
};

enum class PendingVariableGroupSelectionResult : std::uint8_t { Published, Waiting, Refused };

class PendingSelectionCensusPublication {
public:
    PendingSelectionCensusPublication(harken::Engine& engine,
        harken::EngineImmediateEntryAttempt& attempt) noexcept
        : engine_(engine), attempt_(attempt), cells_(attempt.selectionPublicationCells), generation_(attempt.generation),
          root_(attempt.selectionCensusRoot), producerCount_(attempt.selectionProducerCount) {}
    PendingSelectionCensusPublication(const PendingSelectionCensusPublication&) = delete;
    PendingSelectionCensusPublication& operator=(const PendingSelectionCensusPublication&) = delete;

    bool Prepare() noexcept {
        if (prepared_ || producerCount_ > cells_.size()) return false;
        if (producerCount_ == 0) {
            prepared_ = root_ == 0 && attempt_.selectionCensusGeneration == 0;
            return prepared_;
        }
        if (!engine_.PreparePendingSelectionCensusCommitInputs(attempt_, &count_) || count_ == 0)
            return false;
        std::fill_n(cells_.begin(), producerCount_, harken::EngineSelectionPublicationCell{});
        std::uint32_t captured = 0;
        for (std::uint32_t index = 0; index < producerCount_; ++index) {
            const auto& cell = attempt_.selectionProducers[index];
            if (cell.returned) continue;
            auto* owner = engine_.ResolvePendingSelectionCensusProducer(cell);
            if (owner == nullptr || captured == count_) return false;
            for (std::uint32_t previous = 0; previous < captured; ++previous)
                if (cells_[previous].owner == owner) return false;
            if (!cell.variableControl) {
                auto& storage = engine_.actionPlayStorage[cell.token.slot];
                if (storage.initialSelection.preparation.mode == harken::EngineSelectionPreparationMode::PendingInitial) {
                    if (storage.initialVariableService != &engine_.variables ||
                        !engine_.variables.CanTransferReadCutToTimelineUses(storage.initialVariableCut)) return false;
                    cells_[captured].cutStorage = &storage;
                    cells_[captured].cut = storage.initialVariableCut;
                }
            }
            cells_[captured++].owner = owner;
        }
        prepared_ = captured == count_ && ValidateInputs();
        return prepared_;
    }

    bool Apply() noexcept {
        if (!prepared_ || !ValidateInputs()) return false;
        if (count_ == 0) { prepared_ = false; return true; }
        // Publication has succeeded. No selection writer runs between this recheck and commit.
        if (engine_.selectionMemory.CommitPendingBatches(attempt_.selectionCommitInputs.data(), count_) !=
                harken::SelectionMemoryStatusV1::Ok) return false;
        // Core invalidates the tokens; the original wrappers must be captured before that happens.
        for (std::uint32_t index = 0; index < count_; ++index)
            if (!cells_[index].owner->ReturnAfterCommit()) return false;
        for (std::uint32_t index = 0; index < count_; ++index) {
            auto& cell = cells_[index];
            if (cell.cutStorage == nullptr) continue;
            if (!engine_.variables.TransferReadCutToTimelineUses(cell.cut)) return false;
            cell.cutStorage->initialVariableCut = {};
            cell.cutStorage->initialVariableService = nullptr;
        }
        for (auto& input : attempt_.selectionCommitInputs) input = {};
        prepared_ = false;
        return true;
    }

private:
    bool ValidateInputs() noexcept {
        if (attempt_.generation != generation_ || attempt_.selectionCensusRoot != root_ ||
            attempt_.selectionProducerCount != producerCount_) return false;
        if (producerCount_ == 0)
            return count_ == 0 && root_ == 0 && attempt_.selectionCensusGeneration == 0;
        if (!engine_.MatchesPendingSelectionCensus(attempt_)) return false;
        std::uint32_t captured = 0;
        for (std::uint32_t index = 0; index < producerCount_; ++index) {
            const auto& cell = attempt_.selectionProducers[index];
            if (cell.returned) continue;
            if (captured == count_ || engine_.ResolvePendingSelectionCensusProducer(cell) != cells_[captured].owner)
                return false;
            const auto& saved = cells_[captured];
            const auto current = saved.owner->CommitInput();
            if (saved.cutStorage != nullptr &&
                (saved.cutStorage != &engine_.actionPlayStorage[cell.token.slot] ||
                 saved.cutStorage->initialVariableService != &engine_.variables ||
                 saved.cutStorage->initialVariableCut != saved.cut ||
                 !engine_.variables.CanTransferReadCutToTimelineUses(saved.cut))) return false;
            const auto& original = attempt_.selectionCommitInputs[captured++];
            if (current.batch == nullptr || current.batch != original.batch ||
                current.revision != original.revision) return false;
        }
        return captured == count_ && engine_.selectionMemory.CanCommitPendingBatches(
            attempt_.selectionCommitInputs.data(), count_) == harken::SelectionMemoryStatusV1::Ok;
    }

    harken::Engine& engine_;
    harken::EngineImmediateEntryAttempt& attempt_;
    std::span<harken::EngineSelectionPublicationCell> cells_;
    std::uint64_t generation_ = 0;
    harken::ActionFiringHandle root_ = 0;
    std::uint32_t producerCount_ = 0;
    std::uint32_t count_ = 0;
    bool prepared_ = false;
};

struct PendingPrivateVcRootPublicationProof {
    explicit PendingPrivateVcRootPublicationProof(harken::Engine& owner) noexcept : engine(owner) {}
    ~PendingPrivateVcRootPublicationProof() {
        while (activationCount != 0)
            engine.initialRootActivationPublicationProofs[--activationCount].Release();
    }
    harken::Engine& engine;
    harken::PrivateImmediateLanePublicationProof lane;
    harken::TimelineArmTable::BoundArmPublicationProof arms;
    harken::ImmediateEntryAttemptGate::PublicationProof gate;
    harken::PrivateImmediateLaneGroupsPublicationProof groups;
    std::uint32_t activationCount = 0;
};

enum class DirectPendingStartResult : std::uint8_t { Waiting, Filed, Refused };

// --- bus audibility (mute/solo) ---
//
// Mute and solo are logic-side audibility state composed at the bus-volume
// publish point: every published bus gain funnels through WireBusVolumeDb,
// which substitutes a silence floor while the bus is effectively inaudible.
// The BusTargetStore combine slots are never touched, so the authored volume
// base and Variable contributions survive a mute/solo round trip untouched
// and the changed-only reference keeps tracking the composed value.

// Finite for the dB->linear conversion, but far below the float denormal
// range, so the applied gain converts to exact linear zero.
inline constexpr float kBusMuteFloorDb = -960.0f;

// Admission bounds the scratch; Prepare reserves and freezes the actual run
// before any irreversible Voice commit. Publish consumes that exact proof.
// Helper-emitted records share this writer and never expose a partial prefix.
class AdmittedCommandWriter {
public:
    AdmittedCommandWriter(harken::Engine& engine, std::uint32_t limit,
                          harken::PlayLedBatchKind batchKind,
                          std::uint64_t armToken = 0)
        : engine_(engine), limit_(limit), batchKind_(batchKind),
          armToken_(armToken) {
        assert(limit_ > 0);
        assert(limit_ <= engine_.playLedBatchScratch.size());
        assert(batchKind_ != harken::PlayLedBatchKind::None);
    }

    ~AdmittedCommandWriter() {
        proof_.Release();
        engine_.commands.CancelReservedBatch(&reservation_);
    }

    bool Push(harken::CommandRecord command) {
        if (proof_.Valid() || count_ >= limit_) {
            overflowed_ = true;
            return false;
        }
        if (count_ == 0) {
            assert(command.opcode == harken::kOpcodePlay);
            command.payload.play.batch = {};
            command.payload.play.batch.batchVersion =
                harken::kPlayLedBatchVersion;
            command.payload.play.batch.batchKind = batchKind_;
            command.payload.play.batch.armToken = armToken_;
        }
        engine_.playLedBatchScratch[count_++] = command;
        return true;
    }

    std::uint32_t Count() const noexcept { return count_; }
    bool Overflowed() const noexcept { return overflowed_; }

    VnResult Prepare() noexcept {
        if (count_ == 0 || count_ > limit_ || overflowed_ || proof_.Valid())
            return VN_INVALID_CONFIG;
        engine_.playLedBatchScratch[0].payload.play.batch.batchCommandCount = count_;
        if (!engine_.commands.ReserveBatch(count_, &reservation_)) return VN_BACKPRESSURE;
        if (!engine_.commands.ProvePreparedBatch(&reservation_,
                engine_.playLedBatchScratch.data(), count_, &proof_)) {
            engine_.commands.CancelReservedBatch(&reservation_);
            return VN_DEVICE_ERROR;
        }
        if (!harken::PrepareBusActivityWake(engine_, reservation_,
                {engine_.playLedBatchScratch.data(), count_}, proof_)) {
            proof_.Release();
            return VN_DEVICE_ERROR;
        }
        return VN_OK;
    }

    void Publish() noexcept {
        assert(proof_.Valid());
        const auto published = engine_.commands.ConsumePreparedBatch(std::move(proof_));
        assert(published.Count() == count_);
        (void)published;
        count_ = 0;
    }

private:
    harken::Engine& engine_;
    harken::CommandQueue::BatchReservation reservation_{};
    harken::CommandQueue::PreparedBatchProof proof_;
    std::uint32_t limit_ = 0;
    std::uint32_t count_ = 0;
    bool overflowed_ = false;
    harken::PlayLedBatchKind batchKind_ = harken::PlayLedBatchKind::None;
    std::uint64_t armToken_ = 0;
};

// Commits a VoiceManager DirectVirtual decision for a deferred PCM start
// instead of compiling a render Play. The caller owns all capacity and
// audibility selection.
// The render slot it would have taken stays free. The ledger entry
// transitions PendingStart -> Parked (public handle preserved), a ParkRecord is
// built from the staged values (so a later return reconstructs the voice at its
// virtual offset), and only VN_NOTIFY_VOICE_PARKED is emitted; the play was
// already counted as a start when the raw-Voice seam accepted it. The caller
// has already gated on a resident PCM source. Logic thread only.
enum class DirectParkPendingResult : std::uint8_t {
    Parked,
    Retry,
    CompletionGuarded,
};

// What one attempt at landing a pending start achieved. The deferred pass
// ignores it — every non-terminal outcome simply retries at the next update —
// while the staged-install commit reports it to a caller that cannot retry
// mid-install and must know whether the start is now owned by the engine.
enum class PendingStartOutcome : std::uint8_t {
    NotDue,       // the onset gate has not passed; nothing was attempted
    BankBlocked,  // a Variable bank cut still owns a required dependency
    Started,      // the admitted command run was emitted; the voice is live
    StealArmed,   // a victim's stop is armed; the start lands once it releases
    Parked,       // admitted as a virtual voice
    Ended,        // the record terminated itself; its handle is now stale
    NoRender,     // no Render slot could be admitted
    NoStream,     // no stream slot could be claimed
    QueueFull,    // the command queue could not currently take the whole batch
    BatchTooLarge,// the batch exceeds a fixed queue or per-quantum capacity
    Unavailable,  // a slot observed free was taken before the claim landed
    CompletionGuarded, // a pinned completion owner forbids this onset mutation
    DeviceError,  // a logic-side store refused the prepared state
    InvalidInput, // initial volume cannot convert; the start is refused
    UnknownProfile, // a captured attenuation identity no longer resolves
};

struct NativeReadCutPreparation {
    harken::Engine* engine;
    harken::LogicCommitCoordinator::PreparedIssue issue;
    harken::VariableReadCutRef cut{};
    harken::HeldCurrentSliceToken calendar;
    harken::VariableNativeStartIdentity identity{};
    harken::VariableReadCutReader reader{};
    std::uint64_t frame = 0;
    bool committed = false;

    ~NativeReadCutPreparation() {
        if (committed || !cut.Valid()) return;
        if (identity.cut.Valid())
            (void)engine->variables.CancelPreparedNativeReadCut(identity);
        if (calendar.IsHeld())
            (void)engine->variables.CancelNativeReadCutCalendar(cut, &calendar);
        const bool released = engine->variables.ReleaseReadCut(cut);
        assert(released);
        (void)released;
    }

    bool Capture(VnEmitterHandle emitter) {
        if (engine->logicCommits.PrepareIssue(&issue) !=
                harken::LogicCommitCoordinator::IssueStatus::Issued) return false;
        frame = engine->variables.EarliestReadCutFrame(*engine);
        if (!engine->variables.CaptureReadCut(emitter, frame, issue.Sequence(), 0, &cut)) return false;
        reader = engine->variables.ReadCutReader(cut);
        return true;
    }

    bool ReadBinding(VnBindingId id) {
        const auto* def = engine->bindings.Find(id);
        if (def == nullptr || def->sourceKind != harken::BindingSourceKind::Variable) return true;
        float input = 0;
        return reader.Read(def->variableId, &input) != harken::VariableReadCutValueStatus::Failed;
    }

    bool CapturePending(const harken::PendingStartRecord& rec) {
        bool needed = false;
        const auto isVariable = [&](VnBindingId id) {
            const auto* def = engine->bindings.Find(id);
            return def != nullptr && def->sourceKind == harken::BindingSourceKind::Variable;
        };
        for (std::uint32_t i = 0; i < rec.pinnedBindingCount; ++i)
            needed = needed || isVariable(rec.pinnedBindings[i].bindingId);
        for (std::uint32_t i = 0; i < rec.recipeBindingCount; ++i)
            needed = needed || isVariable(rec.recipeBindingIds[i]);
        if (!needed) return true;
        if (!Capture(engine->emitters.IsLive(rec.emitterHandle) ? rec.emitterHandle : 0u)) return false;
        for (std::uint32_t i = 0; i < rec.pinnedBindingCount; ++i)
            if (!ReadBinding(rec.pinnedBindings[i].bindingId)) return false;
        for (std::uint32_t i = 0; i < rec.recipeBindingCount; ++i)
            if (!ReadBinding(rec.recipeBindingIds[i])) return false;
        return true;
    }

    const harken::VariableReadCutReader* Reader() const noexcept {
        return cut.Valid() ? &reader : nullptr;
    }

    bool PrepareSources() {
        return !cut.Valid() || !engine->variables.ReadCutHasSources(cut) ||
            (engine->variables.ReserveNativeReadCutCalendar(cut, frame, &calendar) &&
             engine->variables.PrepareReadCutSources(*engine, cut));
    }

    bool BindVoice(VnVoiceHandle render) {
        return !cut.Valid() ||
            (engine->variables.PublishReadCut(cut, frame) != harken::VariableReadCutStatus::Failed &&
             engine->variables.PrepareNativeReadCut(cut, render, frame, &identity) &&
             engine->voices.BindPreparedNativeReadCut(render, identity));
    }

    void Commit() {
        if (!cut.Valid()) return;
        const bool receiptCommitted = engine->variables.CommitNativeReadCut(identity);
        assert(receiptCommitted);
        (void)receiptCommitted;
        engine->logicCommits.ConsumePreparedIssue(std::move(issue));
        committed = true;
    }

    void ReleaseCalendar() {
        if (!calendar.IsHeld()) return;
        const bool released = engine->timelinePool.ReleaseHeldCurrentSlice(&calendar);
        assert(released);
        (void)released;
    }
};

struct CapturedGroupStop {
    std::vector<harken::CapturedStopTarget> targets;
    std::uint32_t slot = UINT32_MAX;
    std::uint32_t directTargets = 0;

    VnResult Prepare(harken::Engine& engine, VnEmitterHandle emitter,
                     std::uint32_t direct, std::uint32_t& commands, std::uint32_t fadeMs) {
        // StopAll must reach every captured target in the same render quantum.
        if (commands < 2 || (emitter != 0 && (!engine.config.automaticStopTransport ||
            AtomicBatchFitsCapacities(engine, commands)))) return VN_OK;
        slot = engine.commands.PrepareGroupStop();
        if (slot == UINT32_MAX) return VN_BACKPRESSURE;
        directTargets = direct;
        targets.reserve(commands);
        engine.ledger.ForEachLive([&](VnVoiceHandle render, std::uint32_t, std::uint64_t, bool) {
            if (emitter == 0 || engine.params.EmitterHandleOf(render) == emitter)
                targets.push_back({render, fadeMs});
        });
        if (targets.size() != direct) return VN_DEVICE_ERROR;
        commands = 1;
        return VN_OK;
    }

    bool Publish(harken::Engine& engine, const harken::MonitorControlCause& cause) {
        if (slot == UINT32_MAX) return false;
        for (std::uint32_t i = 0; i < directTargets; ++i) engine.ledger.MarkTerminating(targets[i].render, cause);
        if (!engine.commands.PublishGroupStop(slot, std::move(targets)))
            engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
        return true;
    }
};

// --- audibility parking / return (virtual voices) ---

// Fixed return hysteresis: park below the threshold, return at or above
// threshold + this (spec-fixed, not config), so a voice hovering at the
// threshold does not flap between live and parked.
inline constexpr float kParkReturnHysteresisDb = 6.0f;

enum class StreamVictimWaitResult : std::uint8_t {
    NotApplicable,
    Committed,
    Refused
};

enum class StreamVictimCompletionGuard : std::uint8_t {
    NotApplicable,
    Allowed,
    CompletionGuarded,
    Invalid,
};

// --- bus topology: cycle check, feeds-first sort, plan publish ---

// Runs the combined tree+send graph's feeds-first topological sort (Kahn with
// highest-index-ready selection, so a pure tree yields exactly descending index
// — bit-identical to the pre-plan fold). An optional prospective edge (extraFrom
// -> extraTo, both valid) is included so a connect can be cycle-checked before
// its edge is committed, and an optional prospective tree-edge override
// (treeChild's parent read as treeNewParent, both valid) so a reparent can be
// cycle-checked the same way — both are pure read-only preflights. Writes the
// order into `order` (busCount entries) when non-null. Returns true if acyclic
// (every bus emitted), false if a cycle remains. Logic thread only (its
// scratch is logic-side heap).
using ProspectiveTopologyView = harken::ProspectiveTopologyView;

// Own the existing plan slot and queue proof through preparation. All fallible
// work precedes logical edits; publication consumes the already frozen batch.
class PreparedTopologyPublication {
public:
    PreparedTopologyPublication(harken::Engine& engine, std::uint32_t index,
        std::uint32_t ownedDynamicPlan = harken::kInvalidDynamicRoutePlanIndex)
        : engine_(engine), index_(index), ownedDynamicPlan_(ownedDynamicPlan) {}
    ~PreparedTopologyPublication() {
        proof_.Release();
        engine_.buses.DrainActivities();
        engine_.commands.CancelReservedBatch(&reservation_);
        if (index_ != harken::kInvalidTopologyPlanIndex) engine_.topologyPlans.Recycle(index_);
        if (ownedDynamicPlan_ != harken::kInvalidDynamicRoutePlanIndex)
            engine_.dynamicRoutes.AbandonPlan(ownedDynamicPlan_);
    }
    bool Prepare(std::span<const harken::CommandRecord> following = {},
                 std::uint32_t dynamicPlan = harken::kInvalidDynamicRoutePlanIndex) {
        if (following.size() >= UINT32_MAX || engine_.acceptedBusTopologyRevision == UINT64_MAX) return false;
        std::vector<harken::CommandRecord> commands(1);
        auto& command = commands.front();
        command.opcode = harken::kOpcodeSetBusTopologyPlan;
        command.payload.setBusTopologyPlan.planIndex = index_;
        command.payload.setBusTopologyPlan.dynamicRoutePlanIndex = dynamicPlan;
        command.payload.setBusTopologyPlan.connectFrom = harken::kInvalidBusIndex;
        command.payload.setBusTopologyPlan.connectTo = harken::kInvalidBusIndex;
        revision_ = engine_.acceptedBusTopologyRevision + 1;
        command.payload.setBusTopologyPlan.acceptedGraphRevision = revision_;
        count_ = static_cast<std::uint32_t>(following.size() + 1);
        command.payload.setBusTopologyPlan.batchCommandCount = count_;
        commands.insert(commands.end(), following.begin(), following.end());
        return engine_.commands.ReserveBatch(count_, &reservation_) &&
            harken::PrepareTopologyActivity(engine_, engine_.topologyPlans.View(index_), reservation_, commands, proof_);
    }
    bool PrepareEmbedded(const harken::CommandRecord& command) noexcept {
        const auto index = command.opcode == harken::kOpcodeSetBusEffect
            ? command.payload.setBusEffect.topologyPlanIndex
            : command.opcode == harken::kOpcodeClearBusEffect
                ? command.payload.clearBusEffect.topologyPlanIndex : harken::kInvalidTopologyPlanIndex;
        if (index == harken::kInvalidTopologyPlanIndex || index != index_ || proof_.Valid()) return false;
        count_ = 1;
        return engine_.commands.ReserveBatch(count_, &reservation_) &&
            harken::PrepareTopologyActivity(engine_, engine_.topologyPlans.View(index_),
                reservation_, {&command, 1}, proof_);
    }
    void Publish() noexcept {
        assert(proof_.Valid() && (revision_ == 0 || revision_ == engine_.acceptedBusTopologyRevision + 1));
        if (revision_ != 0) engine_.acceptedBusTopologyRevision = revision_;
        const auto published = engine_.commands.ConsumePreparedBatch(std::move(proof_));
        assert(published.Count() == count_);
        (void)published;
        ++engine_.topologyPlanCount;
        index_ = harken::kInvalidTopologyPlanIndex;
        ownedDynamicPlan_ = harken::kInvalidDynamicRoutePlanIndex;
    }
private:
    harken::Engine& engine_;
    std::uint32_t index_, count_ = 0;
    std::uint32_t ownedDynamicPlan_;
    std::uint64_t revision_ = 0;
    harken::CommandQueue::BatchReservation reservation_{};
    harken::CommandQueue::PreparedBatchProof proof_;
};

harken::LogicCommitSequence ActionPlanCommitSequence(
    const ImmediateActionPlan& plan,
    harken::LogicCommitSequence currentSequence) noexcept;

bool BindInitialActionSelectionContext(ImmediateActionPlan& plan,
    const harken::EngineActionStepPlanRow& planned, harken::EngineActionPlayScratch& scratch,
    const harken::PlayableRefV1& root, harken::WorldGeneration world,
    std::uint64_t fingerprint) noexcept;

harken::ActionFiringStepResult MakeImmediateActionStepResult(
    const ImmediateActionPlan& plan,
    const harken::EngineActionStepPlanRow& planned,
    harken::ActionStepState state) noexcept;

bool ReleaseImmediateActionPlayableLease(
    harken::Engine& engine, harken::EngineActionPlayScratch* scratch,
    bool releasePackLease) noexcept;

bool ReleaseImmediateActionPlayableLease(
    harken::Engine& engine, harken::EngineActionPlayScratch* scratch,
    const ImmediateActionPlan* plan) noexcept;

bool ReleaseImmediateActionPlayableLease(
    harken::Engine& engine,
    harken::EngineActionPlayScratch* scratch) noexcept;

bool PrepareImmediateActionVariablePrefix(
    ImmediateActionPlan& plan,
    std::uint32_t executionOrdinalExclusive) noexcept;

bool ReleaseImmediateActionPlay(
    harken::Engine& engine, harken::EngineActionPlayScratch* scratch,
    const ImmediateActionPlan* plan,
    ImmediateActionReleaseWait* wait) noexcept;

bool ReleaseImmediateActionPlay(
    harken::Engine& engine,
    harken::EngineActionPlayScratch* scratch) noexcept;

bool PreparePlayableExecution(
    harken::Engine& engine, harken::EngineActionPlayScratch* scratch,
    harken::PlayableKind kind, const harken::MonitorRequestContext& playbackRequest,
    const harken::MonitorEmitterOrigin& emitterOrigin) noexcept;

bool PrepareSharedPlayablePath(
    harken::Engine& engine, harken::PlayableTreeExecutor& executor,
    harken::PlayableInstanceHandle rootInstance,
    std::uint64_t rootScheduleEpoch,
    const std::array<harken::PlayableRefV1,
                     harken::kSelectionPathNodeCapacity>& containers,
    const std::array<const harken::ContainerProgramViewV3*,
                     harken::kSelectionPathNodeCapacity>& programs,
    const std::array<harken::PlayableKind,
                     harken::kSelectionPathNodeCapacity>& childKinds,
    const std::array<std::uint32_t,
                     harken::kSelectionPathNodeCapacity>& loopLimits,
    std::uint32_t containerCount,
    const std::array<harken::MonitorContentIdentity,
                     harken::kSelectionPathNodeCapacity>& childIdentities) noexcept;

harken::SelectionMemoryStatusV1 PrepareSharedSelectionPlay(
    harken::Engine& engine, const harken::SelectionMemoryKeyV1& key,
    const harken::ContainerProgramViewV3* program,
    std::uint64_t worldSemanticFingerprint, VnObjectId rootStableId,
    std::uint64_t callerSeed, std::uint64_t acceptedPostOrdinal,
    std::uint32_t pathCount, const harken::SelectionPathNodeV1* path,
    std::uint32_t occurrenceOrdinal, std::uint64_t ticket,
    std::uint32_t eventIndex, std::uint64_t executeFrame,
    harken::PreparedSelectionPlayV1* prepared,
    std::uint32_t* selectedChildOrdinal,
    std::uint32_t loopIteration,
    const harken::EngineSelectionPreparation& preparation,
    std::uint32_t operationIndex) noexcept;

bool ValidatePlayableExecution(
    const harken::EngineActionPlayScratch* scratch) noexcept;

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

bool PrepareImmediateActionQueueInstance(
    harken::Engine& engine,
    harken::EngineActionPlayScratch* scratch,
    harken::EnginePlayableServiceRow& row,
    const harken::ContainerProgramViewV3& program,
    const harken::EffectiveQueueState& initial,
    const harken::EffectiveQueueState& resetInitial,
    bool hasContinuation,
    std::uint32_t currentChildOrdinal,
    const harken::PlayableRefV1& selectedPlayable,
    harken::PlayableInstanceHandle ownerInstance,
    std::uint64_t ownerScheduleEpoch,
    std::uint64_t worldGeneration,
    std::uint64_t emitter, bool signalOnlyNoOverlap, bool prepareTerminalOccurrence,
    QueueActionInitialization action) noexcept;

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

template <typename Release>
bool PrepareContainerQueueRoot(
    QueueRootPreparationContext& context, const Release& release,
    harken::EngineActionPlayScratch* scratch,
    const harken::ContainerProgramViewV3& program,
    const harken::EffectiveQueueState& initial,
    const harken::EffectiveQueueState& resetInitial,
    bool hasContinuation,
    std::uint32_t currentChildOrdinal,
    const harken::PlayableRefV1& selectedPlayable,
    harken::PlayableInstanceHandle ownerInstance = 0,
    std::uint64_t ownerEpoch = 0) noexcept {
    const bool compositeChild =
        selectedPlayable.kind == harken::PlayableKindV1::Track ||
        selectedPlayable.kind == harken::PlayableKindV1::Segment;
    const bool logicalCompositeChild =
        scratch != nullptr && scratch->row != nullptr && compositeChild &&
        scratch->row->scheduleLeafCount == 0 &&
        scratch->row->hasZeroWorkCompletion;
    if (scratch == nullptr || scratch->row == nullptr ||
        (!compositeChild && scratch->voiceStartCount != 1) ||
        (compositeChild &&
         (scratch->voiceStartCount != 0 ||
          (scratch->row->scheduleLeafCount == 0 &&
           !logicalCompositeChild))) ||
        !scratch->instance.Valid() ||
        context.engine == nullptr ||
        (selectedPlayable.kind != harken::PlayableKindV1::Sound &&
         !compositeChild)) {
        context.result = VN_CAPABILITY_UNAVAILABLE;
        return false;
    }
    harken::Engine& engine = *context.engine;
    harken::EnginePlayableServiceRow& row = *scratch->row;
    if (context.signalOnlyNoOverlap && hasContinuation &&
        (program.queueSplice != harken::QueueSpliceV1::Butt || program.transitionProgramIndex != UINT32_MAX)) {
        context.result = VN_CAPABILITY_UNAVAILABLE;
        return false;
    }
    if (row.pendingImmediateEntry)
        engine.SetPlayableServiceCohortRoot(row, context.rootHandle);
    // A terminal direct child has no successor timing cohort. A retained
    // frontier child still owns its independently prepared timing resources.
    SetQueueTimingPending(engine, row, row.pendingImmediateEntry &&
        (hasContinuation || scratch->frontierInitialChild.Valid()));
    if (row.queueTimingPending)
        row.queueInitialCohortEntryFrame = context.admittedImmediateFrame;
    if (ownerInstance == 0) {
        ownerInstance = scratch->instance.Handle();
        ownerEpoch = scratch->instance.ScheduleEpoch();
    }
    if (ownerEpoch == 0 || (scratch->initialForestPublication &&
            (ownerInstance != row.ownerInstance || ownerEpoch != row.ownerEpoch))) {
        context.result = VN_CAPABILITY_UNAVAILABLE;
        return false;
    }
    const bool packQueue = scratch->packLeaseOwned || scratch->packLeaseBorrowed;
    const std::uint64_t queueWorldGeneration =
        packQueue ? scratch->packLease.compositeGeneration
                  : row.Invocation().worldGeneration;
    if (!PrepareImmediateActionQueueInstance(
            engine, scratch, row, program, initial, resetInitial,
            hasContinuation, currentChildOrdinal, selectedPlayable,
            ownerInstance, ownerEpoch,
            queueWorldGeneration, context.emitter, context.signalOnlyNoOverlap, context.directRoot, context.action)) {
        context.result = VN_NO_VOICE;
        return false;
    }

    if (!ReserveInitialSourceAdmission(engine, *scratch, row, context.admittedImmediateFrame)) {
        context.result = VN_BACKPRESSURE;
        return false;
    }

    // The initial Action schedule must carry the current occurrence so the
    // render sink can advance its completion proof and activate the queued
    // successor when the first voice retires.
    if (hasContinuation && scratch->queueCurrentOccurrencePrepared) {
        row.schedule.occurrence.present = true;
        row.schedule.occurrence.token = scratch->queueCurrentOccurrence;
        row.schedule.occurrence.occurrenceScheduleEpoch =
            engine.timelineOccurrences.ScheduleEpochOf(
                scratch->queueCurrentOccurrence);
        row.schedule.occurrence.arrangingInstanceScheduleEpoch = ownerEpoch;
        const auto* occurrenceKey = engine.timelineOccurrences.KeyOf(
            scratch->queueCurrentOccurrence);
        if (row.schedule.occurrence.occurrenceScheduleEpoch == 0 ||
            occurrenceKey == nullptr ||
            occurrenceKey->arrangingInstance != ownerInstance) {
            context.result = VN_NO_VOICE;
            (void)release(scratch);
            return false;
        }
    }

    if (!hasContinuation) return true;
    if (context.signalOnlyNoOverlap) {
        row.queueTimingPending = false;
        if (scratch->voiceStartCount != 0)
            row.QueuePayload().queueCurrentTailFrames = scratch->voiceStarts[0].postSourceTailFrames;
        return true;
    }

    if (compositeChild) {
        return true;
    }

    harken::PCMView media{};
    if (packQueue) {
        if (engine.packs.LookupExactClosure(
                scratch->packLease.resourceClosureToken, row.leaf.stableId,
                engine.registry, &media) != VN_OK) {
            context.result = VN_BAD_PACK;
            (void)release(scratch);
            return false;
        }
    } else {
        media = engine.registry.Lookup(row.leaf.stableId);
    }
    const std::uint32_t renderGeneration =
        static_cast<std::uint32_t>(
            scratch->voiceStarts[0].renderHandle >> 32);
    harken::PlayableProgramKey completionProgram{};
    completionProgram.kind = harken::PlayableKindV1::Sound;
    completionProgram.stableId = row.leaf.stableId;
    completionProgram.world = queueWorldGeneration;
    completionProgram.runtimeSemanticFingerprint =
        row.leaf.expectedProgramSemanticFingerprint;
    const auto* currentVoice = engine.ResolvePlayableServiceVoice(row);
    if (currentVoice == nullptr) {
        context.result = VN_DEVICE_ERROR;
        (void)release(scratch);
        return false;
    }
    auto facts = CompletionFactsForVoice(engine, currentVoice->Input(), media);
    facts.occurrence = scratch->queueCurrentOccurrence;
    facts.renderGeneration = renderGeneration;
    facts.absoluteLogicalStartFrame = row.startFrame;
    facts.progressBaselineCompletedThroughBlockSequence =
        engine.mixer.BlocksRendered();
    facts.playbackFactsRevision =
        engine.timelineOccurrences.ScheduleEpochOf(
            scratch->queueCurrentOccurrence);
    facts.program = completionProgram;
    harken::KnownCompletionPredicateV1 completion{};
    const auto predictability = harken::MaterializeKnownCompletion(facts, &completion);
    if (predictability == harken::CompletionPredictability::SignalOnly) {
        if (program.queueSplice != harken::QueueSpliceV1::Butt ||
            program.transitionProgramIndex != UINT32_MAX) {
            context.result = VN_CAPABILITY_UNAVAILABLE;
            (void)release(scratch);
            return false;
        }
        row.queueSignalOnlyNoOverlap = true;
        row.queueTimingPending = false;
        row.QueuePayload().queueCurrentTailFrames = scratch->voiceStarts[0].postSourceTailFrames;
        scratch->queueHasContinuation = false;
        return true;
    }
    harken::DecisionReserveRequest decision{};
    decision.world = queueWorldGeneration;
    decision.transport = engine.timelinePool.Epoch();
    decision.expectedContinuationGeneration = ownerEpoch;
    decision.sliceCount = 1;
    if (predictability != harken::CompletionPredictability::KnownFinite ||
        !engine.PrepareOriginalQueueDecisionReservation(decision, &scratch->queueDecision) ||
        !engine.timelineOccurrences.BindCompletionProgress(
            scratch->queueCurrentOccurrence, renderGeneration,
            completion.playbackFactsRevision,
            completion.progressBaselineCompletedThroughBlockSequence)) {
        context.result = VN_NO_VOICE;
        (void)release(scratch);
        return false;
    }
    row.QueueFiling().queueDecision = scratch->queueDecision.Token();
    scratch->voiceStarts[0].completionPredictability =
        harken::CompletionPredictability::KnownFinite;
    scratch->voiceStarts[0].completionPredicate = completion;
    scratch->voiceStarts[0].progressOccurrence =
        scratch->queueCurrentOccurrence;
    scratch->voiceStarts[0].completionProgressBound = true;
    auto* originalProgress = engine.timelineOccurrences.CompletionProgressOf(
        scratch->queueCurrentOccurrence);
    if (!engine.voices.BindCompletionProgress(
            scratch->voiceStarts[0].renderHandle,
            originalProgress,
            scratch->queueCurrentOccurrence,
            completion.playbackFactsRevision)) {
        context.result = VN_NO_VOICE;
        (void)release(scratch);
        return false;
    }
    auto& originalBinding = scratch->voiceStarts[0].voicePreparation;
    originalBinding.completionProgress = originalProgress;
    originalBinding.completionOccurrence = scratch->queueCurrentOccurrence;
    originalBinding.completionRenderGeneration = renderGeneration;
    originalBinding.playbackFactsRevision = completion.playbackFactsRevision;

    scratch->queueCurrentOwner = harken::CompletionOwnerRef::Single(
        scratch->queueDecision.Token(),
        completion.playbackFactsRevision);
    const bool originalSingleCompletion = engine.OriginalSinglePreparationForArm(scratch->voiceStarts[0].arm) != nullptr;
    if (!(originalSingleCompletion
            ? engine.PinOriginalSingleCompletionOwner(scratch->queueCurrentOccurrence, scratch->queueCurrentOwner)
            : engine.timelineOccurrences.TryPinCompletionOwner(scratch->queueCurrentOccurrence, scratch->queueCurrentOwner))) {
        context.result = VN_NO_VOICE;
        (void)release(scratch);
        return false;
    }
    scratch->queueCompletionOwnerPinned = true;
    harken::KnownCompletionPredicateV1 bound{};
    if (!BindKnownCompletionPredicate(
            completion, completionProgram,
            scratch->queueCurrentOwner, &bound) ||
        !engine.ledger.BindPreparedSingleCompletionMutation(
            &scratch->voiceStarts[0].ledgerPreparation,
            {scratch->queueCurrentOccurrence, scratch->queueCurrentOwner})) {
        context.result = VN_NO_VOICE;
        (void)release(scratch);
        return false;
    }
    scratch->queueCompletionMutationCount = 1;
    if (originalSingleCompletion && !engine.ProveOriginalSingleCompletionPreparation(scratch->voiceStarts[0])) {
        context.result = VN_NO_VOICE;
        (void)release(scratch);
        return false;
    }
    row.QueuePayload().queueCurrentCompletion = bound;
    row.QueuePayload().queueCompletionFrame = row.hasZeroWorkCompletion
        ? std::max(bound.absoluteLogicalCompleteFrame,
                   row.zeroWorkCompletionFrame)
        : bound.absoluteLogicalCompleteFrame;
    row.QueuePayload().queueCurrentTailFrames =
        scratch->voiceStarts[0].postSourceTailFrames;
    return true;
}

bool PrepareImmediateActionQueueRoot(
    ImmediateActionPlan& plan,
    std::uint32_t plannedStepIndex,
    harken::EngineActionPlayScratch* scratch,
    const harken::ContainerProgramViewV3& program,
    const harken::EffectiveQueueState& initial,
    const harken::EffectiveQueueState& resetInitial,
    bool hasContinuation,
    std::uint32_t currentChildOrdinal,
    const harken::PlayableRefV1& selectedPlayable,
    harken::PlayableInstanceHandle ownerInstance = 0,
    std::uint64_t ownerEpoch = 0) noexcept;

bool PrepareInitialQueueEntryDecision(
    ImmediateActionPlan& plan, harken::EngineActionPlayScratch& scratch,
    harken::EnginePlayableServiceRow& row, std::uint16_t sliceCount) noexcept;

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

bool PrepareQueueContinuation(
    QueuePreparationEntry& entry,
    harken::EngineActionPlayScratch* scratch,
    const harken::ContainerProgramViewV3& program,
    const harken::EffectiveQueueState& current,
    const harken::EffectiveQueueState& initialNext,
    harken::EnginePlayableServiceRow* actualQueue = nullptr,
    PreparedImmediateQueueSuccessorSelection* retainedSelection = nullptr) noexcept;

bool PrepareImmediateActionQueueContinuation(
    ImmediateActionPlan& plan,
    harken::EngineActionPlayScratch* scratch,
    const harken::ContainerProgramViewV3& program,
    const harken::EffectiveQueueState& current,
    const harken::EffectiveQueueState& initialNext,
    harken::EnginePlayableServiceRow* actualQueue = nullptr,
    PreparedImmediateQueueSuccessorSelection* retainedSelection = nullptr) noexcept;

struct QueueFutureCurrentView {
    harken::DecisionToken decision{};
    harken::EngineFrontierQueueCurrentOwnerContext* canonical = nullptr;
    harken::OccurrenceToken occurrence{};
    harken::CompletionOwnerRef owner{};
    harken::CompositeCompletionOwnerToken composite{};
};

bool PrepareOwnedQueueFuture(QueuePreparationEntry& entry, harken::EngineActionPlayScratch& parent,
    harken::EnginePlayableServiceRow& queue, harken::PreparedQueueInstanceV1& preparedQueue,
    const harken::ContainerProgramViewV3& program, const harken::EffectiveQueueState& initial,
    const harken::EffectiveQueueState& next, const QueueFutureCurrentView& current,
    PreparedImmediateQueueSuccessorSelection* selection = nullptr) noexcept;

bool SameCanonicalQueueState(const harken::EffectiveQueueState& a,
    const harken::EffectiveQueueState& b) noexcept;

template <typename PrepareRoot>
bool PrepareContainerQueueCompositeTree(
    harken::Engine& engine, const harken::PlayableWorldViewV1& currentWorld,
    const harken::PlayableRootMetadata& metadata, const harken::MonitorRequestContext& request,
    const harken::MonitorEmitterOrigin& origin, const PrepareRoot& prepareRoot,
    harken::EngineActionPlayScratch* scratch,
    const harken::PlayableRefV1& root,
    const std::uint32_t* selectedOrdinals, std::uint32_t selectionCount,
    const MaterializedScheduleSet& materialized,
    harken::PlayableExecutionAuthorityKind worldAuthority = harken::PlayableExecutionAuthorityKind::CurrentWorld) noexcept {
    if (scratch == nullptr ||
        selectedOrdinals == nullptr || selectionCount == 0 ||
        selectionCount >= harken::kSelectionPathNodeCapacity) {
        return false;
    }
    const harken::PlayableWorldViewV1 world =
        (scratch->packLeaseOwned || scratch->packLeaseBorrowed) ? harken::PlayableWorldViewV1{}
                                : currentWorld;
    const auto loopLimit = [&](VnObjectId stableId) noexcept {
        return (scratch->packLeaseOwned || scratch->packLeaseBorrowed)
                   ? ReadPlayableLoopCount(scratch->packPlaybackView, stableId)
                                        : ReadPlayableLoopCount(world, stableId);
    };
    if (!prepareRoot(harken::PlayableKind::Container, request, origin, *scratch)) {
        return false;
    }
    if (!scratch->playableTreeExecutor.SetPreparedRootMetadata(
            engine.playableInstances, metadata)) {
        scratch->playableTreeExecutor.Cancel(engine.playableInstances);
        return false;
    }
    auto finalKind = harken::PlayableKind::Container;
    const auto authority = (scratch->packLeaseOwned || scratch->packLeaseBorrowed)
        ? harken::PlayableExecutionAuthority::Pack(scratch->packPlaybackView)
        : worldAuthority == harken::PlayableExecutionAuthorityKind::FrozenWorld
            ? harken::PlayableExecutionAuthority::Frozen(world) : harken::PlayableExecutionAuthority::Current(world);
    const bool frontierPrepared = (scratch->packLeaseOwned || scratch->packLeaseBorrowed)
        ? PrepareSharedPlayableFrontier(
              engine, scratch->playableTreeExecutor, authority,
              scratch->packPlaybackView, root, selectedOrdinals,
              selectionCount, scratch->instance.Handle(),
              scratch->instance.ScheduleEpoch(), loopLimit, nullptr,
              &finalKind)
        : PrepareSharedPlayableFrontier(
              engine, scratch->playableTreeExecutor, authority, world, root,
              selectedOrdinals, selectionCount, scratch->instance.Handle(),
              scratch->instance.ScheduleEpoch(), loopLimit, nullptr,
              &finalKind);
    if (!frontierPrepared) {
        scratch->playableTreeExecutor.Cancel(engine.playableInstances);
        return false;
    }
    if (finalKind != harken::PlayableKind::Track &&
        finalKind != harken::PlayableKind::Segment) {
        scratch->playableTreeExecutor.Cancel(engine.playableInstances);
        return false;
    }
    // The action root is an adopted external reservation and is therefore not
    // included in the executor's private reservation count. A direct
    // Container -> Track/Segment frontier legitimately has one private child.
    if (scratch->playableTreeExecutor.InstanceReservationCount() == 0u) {
        scratch->playableTreeExecutor.Cancel(engine.playableInstances);
        return false;
    }
    const auto parent = scratch->playableTreeExecutor.PreparedInstanceHandle(
        scratch->playableTreeExecutor.InstanceReservationCount() - 1u);
    for (std::uint32_t index = 0; index < materialized.leafCount; ++index) {
        if (!scratch->playableTreeExecutor.PrepareInstance(
                engine.playableInstances, harken::PlayableKind::Sound, parent)) {
            scratch->playableTreeExecutor.Cancel(engine.playableInstances);
            return false;
        }
        const auto instance = scratch->playableTreeExecutor.PreparedInstanceHandle(
            scratch->playableTreeExecutor.InstanceReservationCount() - 1u);
        ObservePreparedContent(engine, scratch->playableTreeExecutor, instance, (scratch->packLeaseOwned || scratch->packLeaseBorrowed)
            ? MonitorContentFor(scratch->packPlaybackView, materialized.leaves[index].leaf)
            : MonitorContentFor(world, materialized.leaves[index].leaf));
    }
    return ValidatePlayableExecution(scratch);
}

bool PrepareImmediateActionNestedQueueCompositeTree(
    ImmediateActionPlan& plan, std::uint32_t plannedStepIndex,
    harken::EngineActionPlayScratch* scratch,
    const harken::PlayableRefV1& root,
    const std::uint32_t* selectedOrdinals, std::uint32_t selectionCount,
    const MaterializedScheduleSet& materialized) noexcept;

bool EarlierVariableWritesUseInitialVcLane(const ImmediateActionPlan& plan,
    std::uint32_t playIndex, const harken::ContainerProgramViewV3& program,
    const SharedVariableControlDecisionPlan& selected) noexcept;

bool PromoteInitialVariableControlQueuesToLane(
    ImmediateActionPlan& plan, harken::EngineActionPlayScratch& scratch,
    VnActionFiringHandle firing) noexcept;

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

QueueRootPlanStatus PrepareContainerMusicQueueRootPlan(harken::Engine& engine,
    const harken::ContainerProgramViewV3& program, const QueueRootPlanRequest& request,
    ContainerPreparationContext* context, harken::EngineActionPlayScratch* scratch,
    std::span<const std::uint32_t> localPrefix, QueueRootPlan* out,
    const harken::EngineScheduleAggregateChild* plannedChild) noexcept;

bool BeginInitialQueueEntryDomain(ContainerPreparationContext& context,
    harken::EngineActionPlayScratch& scratch) noexcept;

// These operations retain the real Action factory/rollback capabilities. They
// do not manufacture an Action to admit an internal child. A child adapter
// must supply equivalent proofs and true-parent root preparation separately.
struct ActionContainerPreparationOperations {
    ImmediateActionPlan& plan;
    std::uint32_t stepIndex;
    ContainerPreparationContext& context;
    bool AllowsSingleImmediateEntry() const noexcept {
        return context.allowImmediateLane && context.playCount == 1u && context.stopCount == 0 &&
            context.variableWriteCount == 0 && context.deferredCount == 0 &&
            context.selectionResetCount == 0 && context.queueResetCount == 0 &&
            context.queueReplacementCount == 0 && context.entry.deferredFrame == 0 &&
            !context.materializingDeferred;
    }
    bool Release(harken::EngineActionPlayScratch* scratch) noexcept {
        return ReleaseImmediateActionPlay(*plan.engine, scratch, &plan);
    }
    bool ReleaseLease(harken::EngineActionPlayScratch* scratch) noexcept {
        return ReleaseImmediateActionPlayableLease(*plan.engine, scratch, &plan);
    }
    harken::LogicCommitSequence CommitSequence(harken::LogicCommitSequence current) const noexcept {
        return ActionPlanCommitSequence(plan, current);
    }
    bool PrepareRoot(harken::PlayableKind kind,
        const harken::MonitorRequestContext& request,
        const harken::MonitorEmitterOrigin& origin,
        harken::EngineActionPlayScratch& scratch) noexcept {
        if (context.parentInstance != 0) return false;
        return PreparePlayableExecution(*plan.engine, &scratch, kind, request, origin);
    }
    bool BindSelection(harken::EngineActionPlayScratch& scratch,
        const harken::PlayableRefV1& root, harken::WorldGeneration world, std::uint64_t fingerprint) noexcept {
        if (!BindInitialActionSelectionContext(plan, plan.engine->actionStepPlanScratch[stepIndex],
                scratch, root, world, fingerprint)) return false;
        context.selectionProducer = scratch.storage.selectionProducer;
        return true;
    }
    bool PrepareVariables() noexcept {
        return PrepareImmediateActionVariablePrefix(plan,
            plan.engine->actionStepPlanScratch[stepIndex].executionOrdinal);
    }
    bool SealPrefix(harken::EngineActionPlayScratch& scratch,
        const harken::SelectionPathNodeV1* path, std::uint32_t count) noexcept {
        return scratch.storage.initialSelection.SealPrefix(scratch.storage.generation, path, count);
    }
    bool AllowMode(harken::ContainerModeV1) const noexcept { return true; }
    bool DecorateTraversal(ContainerTraversalRequest&) noexcept { return true; }
    std::uint32_t SelectionCount(const harken::EngineActionPlayScratch& scratch) const noexcept {
        return scratch.selectionPlayCount;
    }
    bool AcceptSelection(harken::EngineActionPlayScratch& scratch) const noexcept {
        ++scratch.selectionPlayCount;
        return true;
    }
    bool EarlierWrites(const harken::ContainerProgramViewV3& program,
        const SharedVariableControlDecisionPlan& selected) const noexcept {
        return EarlierVariableWritesUseInitialVcLane(plan, stepIndex, program, selected);
    }
    void BindAttemptOrigin(harken::EngineActionPlayScratch& scratch) const noexcept {
        scratch.plannedStepIndex = stepIndex;
    }
    bool RecordStep(const harken::EnginePlayableServiceRow& row) noexcept {
        const auto& planned = plan.engine->actionStepPlanScratch[stepIndex];
        const auto& firing = plan.engine->actionFiringPlanScratch[planned.firingIndex];
        if (!firing.prepared.Valid()) return true;
        auto result = MakeImmediateActionStepResult(plan, planned, harken::ActionStepState::Active);
        result.producedPlayableInstance = PublicPlayableInstance(row);
        return plan.engine->actionFirings.SetPreparedStep(
            firing.prepared, planned.step->authoredEventIndex, result);
    }
    template <typename... Args>
    bool CallPrepareImmediateActionQueueRoot(Args&&... args) noexcept {
        return PrepareImmediateActionQueueRoot(plan, stepIndex, std::forward<Args>(args)...);
    }
    template <typename... Args>
    bool CallPrepareInitialQueueEntryDecision(Args&&... args) noexcept {
        return PrepareInitialQueueEntryDecision(plan, std::forward<Args>(args)...);
    }
    template <typename... Args>
    bool CallPrepareImmediateActionQueueContinuation(Args&&... args) noexcept {
        return PrepareImmediateActionQueueContinuation(plan, std::forward<Args>(args)...);
    }
    template <typename... Args>
    bool CallPrepareImmediateActionNestedQueueCompositeTree(Args&&... args) noexcept {
        return PrepareImmediateActionNestedQueueCompositeTree(plan, stepIndex, std::forward<Args>(args)...);
    }
    template <typename... Args>
    bool CallPromoteInitialVariableControlQueuesToLane(Args&&... args) noexcept {
        return PromoteInitialVariableControlQueuesToLane(plan, std::forward<Args>(args)...);
    }

    template <typename... Args>
    decltype(auto) ResolveProperties(Args&&... args) noexcept {
        return plan.engine->playablePropertyCutScratch.Resolve(std::forward<Args>(args)...);
    }
    template <typename... Args>
    decltype(auto) PrepareVariableInitial(Args&&... args) noexcept {
        return PrepareVariableControlInitial(std::forward<Args>(args)..., &context);
    }
    template <typename... Args>
    decltype(auto) PrepareService(Args&&... args) noexcept {
        return PreparePlayableServiceRow(std::forward<Args>(args)...);
    }
    template <typename... Args>
    decltype(auto) BuildScheduleLeaf(Args&&... args) noexcept {
        return BuildScheduleLeafStart(std::forward<Args>(args)...);
    }
    template <typename... Args>
    decltype(auto) PrepareNestedOuterTree(Args&&... args) noexcept {
        return PrepareNestedVariableControlOuterTree(std::forward<Args>(args)...);
    }
};

// An internal schedule child uses its real prepared parent and shared invocation.
// Queue and VC use the same native preparation factories with explicit schedule inputs.
struct ScheduleContainerPreparationOperations {
    ContainerPreparationContext& context;
    harken::Engine& engine;
    std::array<harken::SelectionPathNodeV1, harken::kSelectionPathNodeCapacity> selectionPath{};
    harken::EngineActionPlayScratch* activeScratch = nullptr;

    bool AllowsSingleImmediateEntry() const noexcept { return false; }

    bool DirectRootAllowed(const harken::EngineActionPlayScratch* scratch) const noexcept {
        return context.directRoot && context.parentInstance == 0 && context.parentEpoch == 0 &&
            !context.parentService.Valid() && scratch != nullptr && scratch->directExecution &&
            engine.logicCommits.IsOriginalPreparedIssueFor(context.originalSingleIssue) &&
            (engine.HasOriginalWorldNoPackPreparation(scratch->storage) ||
             (scratch->packLeaseOwned && !scratch->packLeaseBorrowed && scratch->storage.originalPackLease.Valid() &&
              engine.packComposition.ValidateLease(scratch->packLease) == VN_OK));
    }
    bool HasPreparationAuthority(const harken::EngineActionPlayScratch* scratch) const noexcept {
        return Parent() != nullptr || DirectRootAllowed(scratch);
    }

    harken::EnginePlayableServiceRow* Parent() const noexcept {
        auto* parent = engine.ResolvePlayableService(context.parentService);
        return parent != nullptr && parent->InvocationValid() &&
            parent->ownerInstance == context.parentInstance &&
            parent->ownerEpoch == context.parentEpoch ? parent : nullptr;
    }
    harken::LogicCommitSequence PreparationSequence() const noexcept {
        if (engine.logicCommits.IsOriginalPreparedIssueFor(context.originalSingleIssue))
            return context.originalSingleIssue.Sequence();
        if (engine.actionFirings.IsPreparedChildActive(context.deferredChildIdentity))
            return context.deferredChildIdentity.Sequence();
        if (context.claimedResetOrder.Valid()) return context.claimedResetOrder.Sequence();
        // This stack-local context inherits the Action boundary's validated deferred claim.
        auto* parent = Parent();
        if (!context.materializingDeferred || context.preparedDeferredSequence == 0 ||
            context.preparedDeferredSequence != context.materializationSequence ||
            context.preparedDeferredRoot != context.propertyRoot.stableId ||
            context.actionFiring == 0 || parent == nullptr ||
            parent->Invocation().actionFiring != context.actionFiring ||
            parent->Invocation().actionExecutionOrdinal != context.entry.executionOrdinal ||
            parent->Invocation().invocationEmitter != context.emitter) return 0;
        return context.preparedDeferredSequence;
    }

    bool Refuse() noexcept { context.result = VN_CAPABILITY_UNAVAILABLE; return false; }
    bool AllowMode(harken::ContainerModeV1 mode) noexcept {
        const bool queue = mode == harken::ContainerModeV1::SequenceQueue ||
            mode == harken::ContainerModeV1::RandomQueue;
        if (queue && activeScratch != nullptr && !BeginInitialQueueEntryDomain(context, *activeScratch)) {
            return Refuse();
        }
        return mode == harken::ContainerModeV1::Random || mode == harken::ContainerModeV1::Sequence ||
            mode == harken::ContainerModeV1::VariableControl || mode == harken::ContainerModeV1::SequenceQueue ||
            mode == harken::ContainerModeV1::RandomQueue ? true : Refuse();
    }
    bool Release(harken::EngineActionPlayScratch* scratch) noexcept {
        return ReleaseImmediateActionPlay(engine, scratch, nullptr);
    }
    bool ReleaseLease(harken::EngineActionPlayScratch* scratch) noexcept {
        if (scratch != nullptr && scratch->packLeaseBorrowed && !scratch->packLeaseOwned)
            return true;
        return ReleaseImmediateActionPlayableLease(engine, scratch, true);
    }
    harken::LogicCommitSequence CommitSequence(harken::LogicCommitSequence current) const noexcept {
        return context.materializationSequence != 0 ? context.materializationSequence : current + 1u;
    }
    bool PrepareRoot(harken::PlayableKind kind,
        const harken::MonitorRequestContext& request,
        const harken::MonitorEmitterOrigin& origin,
        harken::EngineActionPlayScratch& scratch) noexcept {
        activeScratch = &scratch;
        if (!HasPreparationAuthority(&scratch)) return false;
        auto* root = context.preparedScheduleRoot;
        if (root != nullptr) {
            if (context.preparedScheduleRootOwnedFlag == nullptr ||
                *context.preparedScheduleRootOwnedFlag != 0 || !root->Valid() ||
                root->Parent() != context.parentInstance ||
                !engine.playableInstances.IsPrepared(root->Handle())) return false;
        } else {
            root = &scratch.instance;
            if (!engine.playableInstances.PrepareAcquire(kind, context.parentInstance,
                    root, request, origin)) return false;
        }
        if (!scratch.playableTreeExecutor.AdoptPreparedInstance(engine.playableInstances, root)) {
            if (context.preparedScheduleRoot == nullptr)
                (void)engine.playableInstances.CancelPrepared(root);
            return false;
        }
        scratch.storage.schedulePreparedRoot = root;
        if (context.preparedScheduleRootOwnedFlag != nullptr)
            *context.preparedScheduleRootOwnedFlag = 1;
        auto& owner = scratch.authorityOwnerContext;
        owner.engine = &engine;
        owner.pack = scratch.packLeaseOwned || scratch.packLeaseBorrowed;
        owner.packLease = scratch.packLease;
        owner.worldGeneration = owner.pack ? scratch.packLease.compositeGeneration : context.world.generation;
        owner.frozen = !owner.pack && context.worldAuthority == harken::PlayableExecutionAuthorityKind::FrozenWorld;
        scratch.authorityOwnerRegistered = scratch.playableTreeExecutor.AdoptPreparedOwnerToken(
            &owner, ValidatePreparedAuthorityOwner, CommitPreparedAuthorityOwner, CancelPreparedAuthorityOwner);
        if (!scratch.authorityOwnerRegistered) {
            (void)scratch.playableTreeExecutor.Cancel(engine.playableInstances);
            return false;
        }
        return true;
    }
    bool PrepareService(harken::Engine& targetEngine, harken::EnginePlayableServiceRow& row,
        harken::PlayableInstanceHandle owner, std::uint64_t epoch,
        harken::EnginePlayableStartRow* invocationOwner = nullptr,
        harken::EngineActionPlayScratch::PreparedVariableControlOwnerContext* original = nullptr,
        harken::EngineActionPlayStorage* storage = nullptr,
        const harken::EnginePlayableServiceRow* preparingParent = nullptr,
        bool featureArrays = true) noexcept {
        auto* parent = Parent();
        if (&targetEngine != &engine || !HasPreparationAuthority(activeScratch) ||
            storage == nullptr || activeScratch == nullptr || storage != &activeScratch->storage ||
            (invocationOwner != nullptr && (parent == nullptr || invocationOwner != &parent->Invocation())) ||
            (preparingParent != nullptr && preparingParent != parent)) return false;
        if (!PreparePlayableServiceRow(engine, row, owner, epoch,
                parent == nullptr ? nullptr : &parent->Invocation(), original, storage, parent, featureArrays)) return false;
        row.parentService = context.parentService;
        row.parentChildOrdinal = context.parentChildOrdinal;
        if (context.scheduleChild != nullptr)
            context.scheduleChild->service = PlayableServiceReference(row);
        return true;
    }
    template <typename World>
    harken::ResolvedPlayablePropertyCutStatusV1 ResolveProperties(
        const World& world, const harken::PlayableRefV1&,
        const std::uint32_t* suffix, std::uint32_t suffixCount) noexcept {
        std::array<std::uint32_t, harken::kSelectionPathNodeCapacity> ordinals{};
        std::array<VnObjectId, harken::kSelectionPathNodeCapacity> tracks{};
        const auto prefix = context.prefixOrdinals.size();
        if (context.propertyRoot.stableId == VnObjectId{} ||
            prefix != context.prefixTrackIds.size() || prefix > ordinals.size() ||
            suffixCount > ordinals.size() - prefix || (suffixCount != 0 && suffix == nullptr))
            return harken::ResolvedPlayablePropertyCutStatusV1::InvalidInput;
        std::copy(context.prefixOrdinals.begin(), context.prefixOrdinals.end(), ordinals.begin());
        std::copy(context.prefixTrackIds.begin(), context.prefixTrackIds.end(), tracks.begin());
        if (suffixCount != 0) std::copy_n(suffix, suffixCount, ordinals.begin() + prefix);
        return engine.playablePropertyCutScratch.Resolve(world, context.propertyRoot,
            ordinals.data(), static_cast<std::uint32_t>(prefix + suffixCount), tracks.data());
    }
    bool ReusesMusicSelection(harken::EngineActionPlayScratch& scratch) const noexcept {
        return context.privateScheduleOwner == &scratch && scratch.pendingScheduleChild != nullptr &&
            scratch.continuationExecution && Parent() != nullptr &&
            harken::Engine::SameSelectionServiceReference(scratch.continuationService, context.parentService) &&
            ResolveSelectionProducer(engine, scratch) == &scratch &&
            scratch.storage.initialSelectionBatch.Empty();
    }
    bool BindSelection(harken::EngineActionPlayScratch& scratch,
        const harken::PlayableRefV1&, harken::WorldGeneration world,
        std::uint64_t fingerprint) noexcept {
        if (!HasPreparationAuthority(&scratch) || scratch.storage.generation == 0 ||
            context.selectionEventBegin == UINT32_MAX ||
            context.selectionEventBegin > UINT32_MAX - harken::kSelectionPathNodeCapacity ||
            context.propertyRoot.stableId == VnObjectId{} || world == 0 || fingerprint == 0)
            return false;
        const auto ticket = PreparationSequence();
        if (ticket == 0 || ticket != CommitSequence(engine.logicCommits.Current())) return false;
        auto& selection = scratch.storage.initialSelection;
        if (selection.attemptGeneration != 0) {
            const auto& identity = selection.identity;
            return ReusesMusicSelection(scratch) && identity.world == world &&
                identity.worldSemanticFingerprint == fingerprint &&
                identity.rootStableId == context.propertyRoot.stableId && identity.ticket == ticket &&
                identity.callerSeed == context.callerSeed &&
                identity.emitterSlot == (context.emitter == 0 ? UINT32_MAX : static_cast<std::uint32_t>(context.emitter)) &&
                identity.emitterGeneration == static_cast<std::uint32_t>(context.emitter >> 32) &&
                selection.executeFrame == context.startFrame;
        }
        selection.identity = {world, fingerprint, context.propertyRoot.stableId,
            context.callerSeed, context.ordinaryAcceptedPost ? context.ordinaryAcceptedPost : ticket, ticket,
            context.emitter == 0 ? UINT32_MAX : static_cast<std::uint32_t>(context.emitter),
            static_cast<std::uint32_t>(context.emitter >> 32), context.selectionEventBegin,
            harken::kSelectionPathNodeCapacity};
        selection.attemptGeneration = scratch.storage.generation;
        selection.executeFrame = context.startFrame;
        if (context.selectionProducer.Valid()) {
            auto* producer = FindFrontierAttempt(engine, context.selectionProducer);
            if (producer == nullptr || ResolveSelectionProducer(engine, *producer) != producer ||
                producer->storage.initialSelection.identity.world != world ||
                producer->storage.initialSelection.identity.worldSemanticFingerprint != fingerprint ||
                producer->storage.initialSelection.identity.ticket != ticket) return false;
            selection.identity = producer->storage.initialSelection.identity;
            scratch.storage.selectionProducer = context.selectionProducer;
        }
        return true;
    }
    bool SealPrefix(harken::EngineActionPlayScratch& scratch,
        const harken::SelectionPathNodeV1* path, std::uint32_t count) noexcept {
        const auto prefix = context.typedPrefix.size();
        if (prefix > selectionPath.size() || count > selectionPath.size() - prefix ||
            (count != 0 && path == nullptr)) return false;
        std::copy(context.typedPrefix.begin(), context.typedPrefix.end(), selectionPath.begin());
        if (count != 0) std::copy_n(path, count, selectionPath.begin() + prefix);
        auto& selection = scratch.storage.initialSelection;
        if (selection.prefixSealed && ReusesMusicSelection(scratch)) {
            if (selection.prefixCount > prefix + count) return false;
            for (std::uint32_t index = 0; index < selection.prefixCount; ++index) {
                const auto& old = selection.prefix[index];
                const auto& next = selectionPath[index];
                if (old.kind != next.kind || old.objectId != next.objectId || old.trackId != next.trackId ||
                    old.clipId != next.clipId || old.clipGuidHigh != next.clipGuidHigh ||
                    old.clipGuidLow != next.clipGuidLow || old.childOrdinal != next.childOrdinal) return false;
            }
            std::copy_n(selectionPath.begin(), prefix + count, selection.prefix.begin());
            selection.prefixCount = static_cast<std::uint32_t>(prefix + count);
            return true;
        }
        return scratch.storage.initialSelection.SealPrefix(scratch.storage.generation,
            selectionPath.data(), static_cast<std::uint32_t>(prefix + count));
    }
    bool DecorateTraversal(ContainerTraversalRequest& request) noexcept {
        const auto prefix = context.typedPrefix.size();
        if (prefix > selectionPath.size() || request.pathCount > selectionPath.size() - prefix ||
            (request.pathCount != 0 && request.path == nullptr)) return false;
        std::copy(context.typedPrefix.begin(), context.typedPrefix.end(), selectionPath.begin());
        if (request.pathCount != 0)
            std::copy_n(request.path, request.pathCount, selectionPath.begin() + prefix);
        if (context.ordinaryAcceptedPost && !request.pathCount && prefix)
            request.occurrenceOrdinal = context.typedPrefix.back().childOrdinal;
        request.pathCount += static_cast<std::uint32_t>(prefix);
        request.path = selectionPath.data();
        if (context.directRoot || context.projectOrdinarySelection) {
            if (activeScratch == nullptr || activeScratch->directSelectionOwnerCount >=
                    activeScratch->directSelectionOwnerContexts.size()) return false;
            auto& owner = activeScratch->directSelectionOwnerContexts[activeScratch->directSelectionOwnerCount];
            owner.table = &engine.selectionMemory;
            request.ownership = ContainerTraversalOwnership::DirectDelta;
            request.delta = &owner.delta;
            request.prepared = nullptr;
            request.materializedOrdinal = nullptr;
            if (context.directRoot) {
                request.eventIndex = request.pathCount;
                request.executeFrame = 0;
            }
        }
        return true;
    }
    std::uint32_t SelectionCount(const harken::EngineActionPlayScratch& scratch) const noexcept {
        return (context.directRoot || context.projectOrdinarySelection) ? scratch.directSelectionOwnerCount : scratch.selectionPlayCount;
    }
    bool AcceptSelection(harken::EngineActionPlayScratch& scratch) noexcept {
        if (!context.directRoot && !context.projectOrdinarySelection) {
            const auto index = scratch.selectionPlayCount++;
            scratch.selectionOwnerContexts[index] = {&engine.selectionMemory, &scratch.selectionPlays[index], false};
            return true;
        }
        auto& owner = scratch.directSelectionOwnerContexts[scratch.directSelectionOwnerCount++];
        return RegisterFrontierPreparedOwner(scratch, &owner, ValidatePreparedDirectSelectionOwner,
            CommitPreparedDirectSelectionOwner, CancelPreparedDirectSelectionOwner);
    }
    bool PrepareVariables() noexcept {
        if (activeScratch != nullptr && context.initialNativeForestOwner.Valid()) {
            auto* root = ResolveInitialNativeQueueForest(engine, *activeScratch);
            if (root == nullptr) return false;
            // A Queue signal owns its root admission. Only descendants (or an
            // independent entry seed) require a prerequisite from that root.
            // An initial Queue shares admission, but the VC still owns its read cut.
            if (activeScratch != root || root->nativeEntryForestRoot) {
                if (!IsInitialQueueRootForest(engine, *root)) activeScratch->nativeEntryDomain = true;
                context.initialAdmissionGroup = {};
                context.initialAdmissionMemberCursor = nullptr;
                context.initialForestReadCutOwner = nullptr;
                context.originalReadFrame = context.startFrame;
                activeScratch->initialReadCutOwner = {engine.actionPlayStorage.IndexOf(activeScratch->storage),
                    activeScratch->storage.generation};
            }
        }
        const auto ticket = PreparationSequence();
        return HasPreparationAuthority(activeScratch) && context.originalReadFrame.has_value() &&
            ticket != 0 && ticket == CommitSequence(engine.logicCommits.Current());
    }
    bool EarlierWrites(const harken::ContainerProgramViewV3&,
        const SharedVariableControlDecisionPlan&) const noexcept { return false; }
    void BindAttemptOrigin(harken::EngineActionPlayScratch& scratch) const noexcept {
        scratch.plannedStepIndex = UINT32_MAX;
    }
    bool RecordStep(const harken::EnginePlayableServiceRow&) const noexcept { return true; }

    template <typename... Args> bool CallPrepareImmediateActionQueueRoot(Args&&... args) noexcept {
        QueueRootPreparationContext root{&engine, context.result, context.emitter,
            context.rootHandle, context.startFrame,
            context.directRoot && context.directQueueSignalOnlyNoOverlap, context.directRoot, context.actionQueueInitialization};
        return HasPreparationAuthority(activeScratch) && PrepareContainerQueueRoot(root,
            [&](harken::EngineActionPlayScratch* scratch) noexcept { return Release(scratch); },
            std::forward<Args>(args)...);
    }
    bool CallPrepareInitialQueueEntryDecision(harken::EngineActionPlayScratch& scratch,
        harken::EnginePlayableServiceRow& row, std::uint16_t slices) noexcept {
        ScheduleQueuePreparation schedule{&engine, &scratch, Parent(), context.rootHandle,
            context.startFrame, &context.result, &context.queueProgramCapacityRefused, context.privateScheduleOwner};
        QueuePreparationEntry entry(schedule);
        return entry.PrepareDecision(scratch, row, slices);
    }
    bool CallPrepareImmediateActionQueueContinuation(harken::EngineActionPlayScratch* scratch,
        const harken::ContainerProgramViewV3& program, const harken::EffectiveQueueState& current,
        const harken::EffectiveQueueState& next, harken::EnginePlayableServiceRow* queue = nullptr,
        PreparedImmediateQueueSuccessorSelection* selection = nullptr) noexcept {
        if (scratch == nullptr || !HasPreparationAuthority(scratch)) return Refuse();
        if (queue == nullptr && scratch->row != nullptr && scratch->row->queueSignalOnlyNoOverlap &&
            !scratch->queueDecision.Valid() && !scratch->queueHasContinuation) return true;
        // Ordinary Direct admission accepts the current Source before trying its successor.
        if (context.directRoot && !scratch->variableControl) return true;
        ScheduleQueuePreparation schedule{&engine, scratch, Parent(), context.rootHandle,
            context.startFrame, &context.result, &context.queueProgramCapacityRefused, context.privateScheduleOwner};
        QueuePreparationEntry entry(schedule);
        if (queue == nullptr && scratch->row != nullptr && scratch->initialForestPublication &&
            scratch->queueDecision.Valid() &&
            FindInitialSourceAdmission(*scratch, PlayableServiceReference(*scratch->row)) != nullptr) {
            std::optional<PreparedImmediateQueueSuccessorSelection> localSelection;
            if (selection == nullptr) {
                localSelection.emplace(engine);
                if (!localSelection->Resolve(engine, scratch, *scratch->row, program,
                        current, next, false, entry.Result(), entry.PrivateScheduleOwner())) return false;
                selection = &*localSelection;
            }
            if (selection->dynamicSchedule || selection->naturalClipEnded ||
                (selection->leafCount == 0 && program.transitionProgramIndex != UINT32_MAX) ||
                scratch->row->QueuePayload().queueCompletionFrame >= engine.timelinePool.WindowEndFrame())
                return PrepareQueueContinuation(entry, scratch, program, current, next, nullptr, selection);
            if (!scratch->queueInstance.Valid() || !scratch->queueCurrentOccurrencePrepared ||
                !PrepareOriginalSingleNonVariableOwners(engine, *scratch, context.originalSingleIssue.Sequence()))
                return false;
            const QueueFutureCurrentView borrowed{scratch->queueDecision.Token(), nullptr,
                scratch->queueCurrentOccurrence, scratch->queueCurrentOwner, scratch->queueCurrentCompositeOwner};
            if (!PrepareOwnedQueueFuture(entry, *scratch, *scratch->row, scratch->queueInstance,
                    program, current, next, borrowed, selection)) return false;
            scratch->queueHasContinuation = false;
            return true;
        }
        return PrepareQueueContinuation(entry, scratch, program, current, next, queue, selection);
    }
    bool CallPrepareImmediateActionNestedQueueCompositeTree(harken::EngineActionPlayScratch* scratch,
        const harken::PlayableRefV1& root, const std::uint32_t* ordinals, std::uint32_t count,
        const MaterializedScheduleSet& materialized) noexcept {
        if (scratch == nullptr || !HasPreparationAuthority(scratch)) return false;
        const bool pack = scratch->packLeaseOwned || scratch->packLeaseBorrowed;
        harken::PlayableRootMetadata metadata{};
        metadata.projectId = pack ? scratch->packPlaybackView.ProjectId() : context.world.identity.projectId;
        metadata.definitionKind = harken::PlayableKind::Container;
        metadata.definitionStableId = root.stableId;
        metadata.programSemanticFingerprint = root.expectedProgramSemanticFingerprint;
        metadata.worldGeneration = pack ? scratch->packLease.compositeGeneration : context.world.generation;
        metadata.invocationEmitter = context.emitter;
        metadata.actionFiring = context.actionFiring;
        metadata.actionExecutionOrdinal = context.entry.executionOrdinal;
        return PrepareContainerQueueCompositeTree(engine, context.world,
            PreparedServiceMetadata(metadata, Parent()),
            context.playbackRequest, context.emitterOrigin,
            [&](harken::PlayableKind kind, const harken::MonitorRequestContext& request,
                const harken::MonitorEmitterOrigin& origin, harken::EngineActionPlayScratch& owned) noexcept {
                return PrepareRoot(kind, request, origin, owned);
            }, scratch, root, ordinals, count, materialized, context.worldAuthority);
    }
    bool CallPromoteInitialVariableControlQueuesToLane(harken::EngineActionPlayScratch& scratch,
        VnActionFiringHandle) noexcept {
        if (scratch.row == nullptr || scratch.row->pendingImmediateEntry) return false;
        for (std::uint32_t index = 0; index < scratch.frontierQueueCount; ++index) {
            const auto* queue = engine.ResolvePlayableService(scratch.storage.frontierQueues[index].service);
            if (queue == nullptr || queue->queueTimingPending) return false;
        }
        return true;
    }
    template <typename World>
    bool PrepareNestedOuterTree(harken::Engine& targetEngine, const World& world,
        const harken::PlayableStartRequest& request, const harken::SelectionPathNodeV1* path,
        std::uint32_t pathCount, harken::EngineActionPlayScratch* scratch,
        harken::ActionFiringHandle firing, std::uint32_t ordinal) noexcept {
        const auto* parent = Parent();
        return &targetEngine == &engine && HasPreparationAuthority(scratch) &&
            PrepareNestedVariableControlOuterTree(engine, world, request, path, pathCount,
                scratch, parent == nullptr ? firing : parent->Invocation().actionFiring,
                parent == nullptr ? ordinal : parent->Invocation().actionExecutionOrdinal, context.parentInstance);
    }
    harken::PlayableStartResult PrepareVariableInitial(harken::Engine& targetEngine,
        const harken::PlayableWorldViewV1& world,
        const harken::PlayableStartRequest& request, const harken::ContainerProgramViewV3& program,
        const harken::DiscreteGridSelection* discrete, const harken::ContinuousGridWeight* continuous,
        std::uint32_t count, harken::BankVersionToken bank, harken::EnginePlayableServiceRow& row,
        harken::LogicCommitSequence ticket, const harken::PlayableRootMetadata& metadata,
        harken::EngineActionPlayScratch* scratch, std::uint64_t startFrame, bool pending,
        harken::VariableReadCutRef* cut, harken::VariablePlaybackOrder order) noexcept {
        ScheduleContainerInitialContext schedule{Parent(), context.propertyRoot,
            context.prefixOrdinals, context.prefixTrackIds, context.startFrame, context.endFrame, context.scheduleChild};
        schedule.parentChildOrdinal = context.parentChildOrdinal;
        schedule.sourceOffsetFrames = context.sourceOffsetFrames;
        schedule.preparedRoot = context.preparedScheduleRoot;
        schedule.preparedRootOwnedFlag = context.preparedScheduleRootOwnedFlag;
        if (&targetEngine != &engine || !HasPreparationAuthority(scratch) || pending ||
            scratch == nullptr || !context.originalReadFrame.has_value() ||
            order.frame != *context.originalReadFrame) {
            harken::PlayableStartResult refused{};
            refused.status = harken::PlayableStartStatus::InvalidInput;
            return refused;
        }
        return PrepareVariableControlInitialImpl(engine, world, nullptr, request, program,
            discrete, continuous, count, bank, row, ticket, metadata, scratch, startFrame,
            nullptr, nullptr, 0, false, cut, order, nullptr, nullptr,
            DirectRootAllowed(scratch) ? nullptr : &schedule,
            &context,
            context.privateScheduleOwner);
    }
    harken::PlayableStartResult PrepareVariableInitial(harken::Engine& targetEngine,
        const harken::PackPlaybackView& world,
        const harken::PackPartitionLease& lease,
        const harken::PlayableStartRequest& request, const harken::ContainerProgramViewV3& program,
        const harken::DiscreteGridSelection* discrete, const harken::ContinuousGridWeight* continuous,
        std::uint32_t count, harken::BankVersionToken bank, harken::EnginePlayableServiceRow& row,
        harken::LogicCommitSequence ticket, const harken::PlayableRootMetadata& metadata,
        harken::EngineActionPlayScratch* scratch, std::uint64_t startFrame, bool pending,
        harken::VariableReadCutRef* cut, harken::VariablePlaybackOrder order) noexcept {
        ScheduleContainerInitialContext schedule{Parent(), context.propertyRoot,
            context.prefixOrdinals, context.prefixTrackIds, context.startFrame, context.endFrame, context.scheduleChild};
        schedule.parentChildOrdinal = context.parentChildOrdinal;
        schedule.sourceOffsetFrames = context.sourceOffsetFrames;
        schedule.preparedRoot = context.preparedScheduleRoot;
        schedule.preparedRootOwnedFlag = context.preparedScheduleRootOwnedFlag;
        if (&targetEngine != &engine || !HasPreparationAuthority(scratch) || pending ||
            scratch == nullptr || !context.originalReadFrame.has_value() ||
            order.frame != *context.originalReadFrame) {
            harken::PlayableStartResult refused{};
            refused.status = harken::PlayableStartStatus::InvalidInput;
            return refused;
        }
        return PrepareVariableControlInitialImpl(engine, world, &lease, request, program,
            discrete, continuous, count, bank, row, ticket, metadata, scratch, startFrame,
            nullptr, nullptr, 0, false, cut, order, nullptr, nullptr,
            DirectRootAllowed(scratch) ? nullptr : &schedule, &context, context.privateScheduleOwner);
    }
    bool PrefixMaterializedLeaf(const MaterializedScheduleLeaf& source,
        MaterializedScheduleLeaf& leaf) const noexcept {
        leaf = source;
        if (context.endFrame != UINT64_MAX) {
            const auto available = context.endFrame > context.startFrame ? context.endFrame - context.startFrame : 0;
            if (leaf.startOffsetFrames >= available) return false;
            leaf.endOffsetFrames = std::min(leaf.endOffsetFrames, available);
        }
        const auto prefix = context.prefixOrdinals.size();
        if (prefix != context.prefixTrackIds.size() || leaf.selectionCount > leaf.selectedOrdinals.size() ||
            prefix > leaf.selectedOrdinals.size() - leaf.selectionCount) return false;
        std::move_backward(leaf.selectedOrdinals.begin(), leaf.selectedOrdinals.begin() + leaf.selectionCount,
            leaf.selectedOrdinals.begin() + leaf.selectionCount + prefix);
        std::move_backward(leaf.pathTrackIds.begin(), leaf.pathTrackIds.begin() + leaf.selectionCount,
            leaf.pathTrackIds.begin() + leaf.selectionCount + prefix);
        std::copy(context.prefixOrdinals.begin(), context.prefixOrdinals.end(), leaf.selectedOrdinals.begin());
        std::copy(context.prefixTrackIds.begin(), context.prefixTrackIds.end(), leaf.pathTrackIds.begin());
        leaf.selectionCount += static_cast<std::uint32_t>(prefix);
        return true;
    }
    harken::PlayableStartStatus BuildScheduleLeaf(harken::Engine& targetEngine,
        const harken::PlayableWorldViewV1& world, const harken::PlayableRefV1&,
        const MaterializedScheduleLeaf& source, PreparedScheduleLeafStart* out,
        bool allowRegisteredStream = false) noexcept {
        MaterializedScheduleLeaf leaf{};
        if (&targetEngine != &engine || !PrefixMaterializedLeaf(source, leaf))
            return harken::PlayableStartStatus::Capacity;
        return BuildScheduleLeafStart(engine, world, context.propertyRoot, leaf, out, allowRegisteredStream);
    }
    harken::PlayableStartStatus BuildScheduleLeaf(harken::Engine& targetEngine,
        const harken::PackPlaybackView& world, const harken::PlayableRefV1&,
        const MaterializedScheduleLeaf& source, const harken::PackPartitionLease& lease,
        PreparedScheduleLeafStart* out, bool allowRegisteredStream = false) noexcept {
        MaterializedScheduleLeaf leaf{};
        if (&targetEngine != &engine || !PrefixMaterializedLeaf(source, leaf))
            return harken::PlayableStartStatus::Capacity;
        return BuildScheduleLeafStart(engine, world, context.propertyRoot, leaf, lease, out,
                                      allowRegisteredStream);
    }
};

template <typename World>
bool NeedsQueueChildService(const World&, const harken::PlayableRefV1&, const harken::Engine&) noexcept;

template <typename World>
bool NeedsQueueChildService(const World& world, const harken::PlayableRefV1& child,
    const harken::Engine& engine) noexcept {
    auto terminal = child;
    if (terminal.kind == harken::PlayableKindV1::Container &&
        !ResolveStaticQueueChildTerminal(world, terminal, &terminal)) {
        const auto* program = FindVariableControlNestedContainer(world, child);
        return program && program->mode != harken::ContainerModeV1::VariableControl &&
            ReadPlayableLoopCount(world, child.stableId) == 1;
    }
    if (terminal.kind != harken::PlayableKindV1::Track && terminal.kind != harken::PlayableKindV1::Segment)
        return false;
    auto singleTrack = terminal;
    if (singleTrack.kind == harken::PlayableKindV1::Segment) {
        const auto segment = FindSegmentSchedule(world, singleTrack);
        if (segment != nullptr && segment->trackRefCount == 1) singleTrack = segment->trackRefs[0].trackDefinition;
    }
    if (singleTrack.kind == harken::PlayableKindV1::Track) {
        const auto track = FindTrackSchedule(world, singleTrack);
        if (track != nullptr && track->placementCount == 1 && track->placements[0].content.kind == harken::PlayableKindV1::Container) {
            const auto* inner = FindVariableControlNestedContainer(world, track->placements[0].content);
            if (inner && (inner->childCount == 1 || inner->mode == harken::ContainerModeV1::VariableControl)) return false;
        }
    }
    auto& schedule = g_queueShapeProbe;
    if constexpr (std::is_same_v<World, harken::PackPlaybackView>)
        return MaterializeSchedule(world, terminal, engine.config.mixRate.SampleRate(),
            engine.config.maxKnownScheduleLeaves, harken::kSelectionPathNodeCapacity, &schedule) ==
            ScheduleMaterializeStatus::Dynamic;
    else
        return MaterializeSchedule(world, terminal, engine.config.mixRate.SampleRate(), &schedule) ==
            ScheduleMaterializeStatus::Dynamic;
}

enum class SingleLeafTree { Prepare, Reuse, StaticQueuePath };

bool PrepareVariableInitialNativeForest(ContainerPreparationContext& context,
    harken::EngineActionPlayScratch& scratch) noexcept;

bool PrepareVariableScheduleBranches(ContainerPreparationContext& context,
    harken::EngineActionPlayScratch& scratch,
    const harken::ContainerProgramViewV3& program,
    std::span<const std::uint8_t> dynamic,
    std::span<const std::uint32_t> ordinals,
    std::uint64_t startFrame, std::uint64_t endFrame,
    harken::VariablePlaybackOrder originalOrder, bool haveDiscrete) noexcept;

bool BindVariableScheduleMembers(harken::Engine& engine,
    harken::EngineActionPlayScratch& parent) noexcept;

template <typename World>
bool RequiresDynamicCompositeSelection(const harken::Engine& engine, const World& world,
    const harken::PlayableRefV1& root, bool includeDistantLeaves = true) noexcept {
    auto& schedule = g_actionMaterialization.schedule;
    const auto status = [&] {
        if constexpr (std::is_same_v<World, harken::PackPlaybackView>)
            return MaterializeSchedule(world, root, engine.config.mixRate.SampleRate(),
                engine.config.maxKnownScheduleLeaves, harken::WorldCapacitySummaryV1{}.maxTrackSegmentScheduleDepth, &schedule);
        else return MaterializeSchedule(world, root, engine.config.mixRate.SampleRate(), &schedule);
    }();
    return status == ScheduleMaterializeStatus::Dynamic ||
        (includeDistantLeaves && status == ScheduleMaterializeStatus::Ok && std::any_of(schedule.leaves.begin(), schedule.leaves.begin() + schedule.leafCount,
            [&](const auto& leaf) { return leaf.startOffsetFrames >= engine.timelinePool.WindowEndFrame() - engine.timelinePool.WindowStartFrame(); }));
}

template <typename World>
bool ContainsCompositeSelection(const harken::Engine& engine, const harken::PlayableExecutionAuthority& authority, const World& world,
    const harken::ContainerProgramViewV3& program, std::uint32_t depth) noexcept {
    if (depth >= harken::kSelectionPathNodeCapacity) return false;
    for (std::uint32_t index = 0; index < program.childCount; ++index) {
        const auto& child = program.children[index].playable;
        if ((program.mode == harken::ContainerModeV1::SequenceQueue || program.mode == harken::ContainerModeV1::RandomQueue) &&
            child.kind == harken::PlayableKindV1::Container && NeedsQueueChildService(world, child, engine)) return true;
        if ((child.kind == harken::PlayableKindV1::Track || child.kind == harken::PlayableKindV1::Segment) &&
            RequiresDynamicCompositeSelection(engine, world, child)) return true;
        const harken::ContainerProgramViewV3* nested = nullptr;
        if (child.kind == harken::PlayableKindV1::Container &&
            ResolveSharedContainerProgram(authority, world, child, &nested) && nested != nullptr &&
            ContainsCompositeSelection(engine, authority, world, *nested, depth + 1u)) return true;
    }
    return false;
}

bool CanPublishNativeScheduleTransition(NativeScheduleTransitionPreparation& native) noexcept;

bool PublishNativeScheduleTransition(NativeScheduleTransitionPreparation& native) noexcept;

bool PrepareOriginalSingleNonVariableOwners(harken::Engine& engine,
    harken::EngineActionPlayScratch& scratch, harken::LogicCommitSequence sequence) noexcept;

// Everything one staged v2 load carries into its prospective transaction.
// Staging performs validation and allocation only; the transaction guard owns
// every later reservation until the media commit transfers ownership.
struct PackStaging {
    harken::PackLogicImage image;
    harken::PackTable::AlignedBuffer bytes;
    std::vector<VnPackHandle> providers;
    // Pack buses in a parent-first creation order (indices into
// image.buses), computed during staging so apply's CreateBus calls
    // always find their parents.
    std::vector<std::uint32_t> busApplyOrder;
    // Binding curves unpacked once during staging, reused at apply.
    std::vector<harken::UnpackedBindingCurve> bindingCurves;
    // Ledger content, fully built during staging so the apply only moves
    // it (no bookkeeping allocation after the first mutation).
    harken::PackLogicRecord stagedRecord;
    // Pack-table media entry records, prebuilt during staging for the
    // same reason: the apply's media step only stamps cookies and moves.
    std::vector<harken::PackEntry> mediaEntries;
    harken::PackTable::PreparedLoadToken loadToken;
    harken::PackLogicStore::PreparedClaimToken claimToken;
    harken::PackPendingRevision transaction;
};

// The combined bus graph of {live engine state + this pack's buses and
// sends}, on provisional dense indices: existing buses keep theirs, pack
// bus i sits at busCount() + i. Only the SHAPE matters here (staging
// cycle and control-loop checks); apply re-resolves real indices and the
// plan republish re-sorts real state.
struct CombinedBusGraph {
    const harken::Engine* engine = nullptr;
    const harken::PackLogicImage* image = nullptr;
    std::uint32_t existing = 0;
    std::uint32_t total = 0;
    // Replace-staging overrides: when addSends is non-null it supplies
    // the prospective edges INSTEAD of image->busSends, and removeSends
    // names live edges the revision deletes (skipped from the existing
    // adjacency). The load path leaves both null. Kept buses resolve to
    // their live dense index through IndexOf's live-first order, so the
    // provisional slots their image entries occupy are isolated source
    // nodes that never affect reachability or acyclicity.
    const std::vector<harken::PackBusSendEntry>* addSends = nullptr;
    const std::vector<harken::PackBusSendEntry>* removeSends = nullptr;
    VnPackHandle replaceDynamicRouteOwner = 0;

    std::uint32_t IndexOf(VnBusId id) const {
        const std::uint32_t live = engine->buses.FindIndex(id);
        if (live != harken::kInvalidBusIndex) {
            return live;
        }
        for (std::size_t i = 0; i < image->buses.size(); ++i) {
            if (image->buses[i].busId == id) {
                return existing + static_cast<std::uint32_t>(i);
            }
        }
        return harken::kInvalidBusIndex;
    }

    // Parent of a combined node (itself for the master).
    std::uint32_t ParentOf(std::uint32_t node) const {
        if (node < existing) {
            return engine->buses.ParentOf(node);
        }
        return IndexOf(image->buses[node - existing].parentBusId);
    }

    template <typename Fn>
    void ForEachSendTarget(std::uint32_t from, Fn&& fn) const {
        if (from < existing) {
            for (const auto& edge : engine->busSends.From(from)) {
                const auto to = edge.target;
                if (removeSends != nullptr) {
                    bool removed = false;
                    for (const harken::PackBusSendEntry& gone : *removeSends) {
                        if (IndexOf(gone.fromBusId) == from &&
                            IndexOf(gone.toBusId) == to) {
                            removed = true;
                            break;
                        }
                    }
                    if (removed) {
                        continue;
                    }
                }
                fn(to);
            }
            engine->dynamicRoutes.ForEachDefinition(
                [&](const harken::DynamicRouteDefinition& route) {
                    if (replaceDynamicRouteOwner != 0 &&
                        route.ownerCookie == replaceDynamicRouteOwner) {
                        return;
                    }
                    if (route.sourceKind == VN_DYNAMIC_SOURCE_BUS &&
                        route.sourceIndex == from) {
                        fn(route.targetBusIndex);
                    }
                });
        }
        const std::vector<harken::PackBusSendEntry>& prospective =
            addSends != nullptr ? *addSends : image->busSends;
        for (const harken::PackBusSendEntry& send : prospective) {
            const std::uint32_t f = IndexOf(send.fromBusId);
            if (f == from) {
                const std::uint32_t to = IndexOf(send.toBusId);
                if (to != harken::kInvalidBusIndex) {
                    fn(to);
                }
            }
        }
        for (const harken::PackEffectDynamicRouteEntry& route :
             image->dynamicRoutes) {
            const std::uint32_t source = IndexOf(route.sourceId);
            if (source == from) {
                const std::uint32_t target =
                    IndexOf(route.targetBusId);
                if (target != harken::kInvalidBusIndex) {
                    fn(target);
                }
            }
        }
    }
};

// One stack-bound visit. References remain valid only while the coordinator
// owns the control lane. No visit state is retained by the render thread.
struct PlaybackVisit {
    harken::Engine& engine;
    harken::EnginePlayableServiceRow& row;
    std::uint64_t observedAudioSequence;
    std::uint64_t* blockingFrame;
    std::uint64_t* requiredPublicationFrame;
    std::uint64_t blockFrames;
    harken::EnginePlayableServiceReference& repeatedService;
    harken::EnginePlayableServiceReference& previousService;
    std::uint32_t& queueSettlementPasses;
    harken::EnginePlayableServiceReference currentService;
    bool hasScheduleAggregateAncestor{};
    harken::EnginePlayableServiceRow* aggregateParent{};
    const harken::EngineScheduleAggregateChild* ownedScheduleChild{};
    bool startedRootSound{};
    PlayableStorageBases storageBases{};

    void blockAt(std::uint64_t frame) const noexcept {
        if (blockingFrame != nullptr) {
            *blockingFrame = std::min(*blockingFrame, frame);
        }
    }
    void blockPublication() const noexcept { blockAt(row.startFrame); }
    void requirePublication(std::uint64_t frame) const noexcept {
        if (requiredPublicationFrame != nullptr) {
            *requiredPublicationFrame =
                std::max(*requiredPublicationFrame,
                    hasScheduleAggregateAncestor || row.scheduleVariableChildren != nullptr
                    ? RollingPlayablePublicationFrame(engine, observedAudioSequence, frame) : frame);
        }
    }
    void requireRollingPublication(std::uint64_t frame) const noexcept {
        // A live arrival can retain WindowStart. Follow actual audio while
        // leaving later completion pages available for atomic replacement.
        requirePublication(RollingPlayablePublicationFrame(engine, observedAudioSequence, frame));
    }
};

// Next finishes this visit, including any deferral or explicitly queued
// repeat. Proceed runs the next operation on the very same service.
enum class RowStep { Proceed, Next, Abort };

} // namespace harken_api

namespace harken {
TimelineArmOperationDisposition WithdrawOrdinarySelection(Engine& engine,
    const EngineOrdinaryChildHandoff& handoff, std::size_t first) noexcept;
} // namespace harken

namespace harken {
struct PreparedPlayableStopCommands {
    PlayableInstanceHandle root = 0;
    std::uint64_t epoch = 0;
    std::vector<CommandRecord> commands;
    bool ready = false;
};
} // namespace harken

namespace harken::detail {
bool HasTimelineWorker(const Engine& engine) noexcept;
} // namespace harken::detail
