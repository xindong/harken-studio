#pragma once

#include "../Engine.h"
#include "../HarkenApiInternal.h"
#include "../PlayableRuntime.h"
#include "../action/ActionSelection.h"
#include "../action/ImmediatePlan.h"
#include "../playback/ChildHandoff.h"
#include "../playback/FrontierOwnership.h"
#include "../playback/InitialFrontier.h"
#include "../playback/PreparationContracts.h"
#include "../playback/ServicePreparation.h"
#include "../schedule/LeafPreparation.h"
#include "../schedule/MaterializedSchedule.h"
#include "FrontierPath.h"
#include "NestedVariableFrontier.h"
#include "QueueRootPreparation.h"
#include "QueueSuccessorPlan.h"
#include "TraversalPlan.h"
#include "VariableFrontier.h"
#include "VariableInitialPreparation.h"
#include "VariableSelection.h"

namespace harken_api {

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
    std::uint64_t soundStartFrame = 0;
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
    bool directQueueFixedStart = false;
    bool allowImmediateLane = true;
    void ApplyDeferredVariables(const VnObjectId* ids, std::uint32_t count, float* values) const noexcept {
        const auto* plan = actionQueueInitialization.plan;
        if (!plan || !plan->deferredPlayInputs) return;
        for (const auto& input : plan->deferredPlayInputs->variables) {
            if (input.playOrdinal != actionQueueInitialization.executionOrdinal) continue;
            for (std::uint32_t i = 0; i < count; ++i)
                if (ids[i] == input.id) values[i] = input.value;
        }
    }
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
    bool* deferSelectedControl = nullptr;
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
        result.producedServiceSlot = row.identity.slot;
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

} // namespace harken_api
