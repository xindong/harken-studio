#include "QueuePreparation.h"

#include <harken/Harken.h>
#if HARKEN_ENGINE_DEV
#include <harken/HarkenDevelopment.h>
#endif

#include "../CallbackByteSource.h"
#include "../Engine.h"
#include "../EngineNativeBackingEnvelope.h"
#include "../HarkenApiInternal.h"
#include "../MonitorRequestObservation.h"
#include "../PlayableRuntime.h"
#include "../PrivateVcPageCohortFaultForTest.h"
#include "../TopologySlotPlan.h"
#include "../action/ActionAdmissionPlan.h"
#include "../action/ActionReservation.h"
#include "../action/ActionSelection.h"
#include "../action/EntryOwnership.h"
#include "../action/ImmediatePlan.h"
#include "../playback/ChildHandoff.h"
#include "../playback/FrontierOwnership.h"
#include "../playback/PlaybackCancellation.h"
#include "../playback/PlaybackPreparation.h"
#include "../playback/PlaybackRetirement.h"
#include "../playback/PreparationContracts.h"
#include "../playback/ServicePreparation.h"
#include "../playback/StartPublication.h"
#include "../playback/StreamPreparation.h"
#include "../playback/VoiceInstallPlan.h"
#include "../playback/VoicePublication.h"
#include "../schedule/LeafPreparation.h"
#include "../schedule/MaterializedSchedule.h"
#include "ContainerSelection.h"
#include "FrontierPath.h"
#include "QueueContinuation.h"
#include "QueuePlayback.h"
#include "QueueResources.h"
#include "QueueResourcesVisit.h"
#include "QueueRootPreparation.h"
#include "QueueSuccessorPlan.h"
#include "TraversalPlan.h"

#include "harken/core/PlayablePropertyCut.h"
#include "harken/media/ExternalMediaRoot.h"
#include "harken/media/PackLogicImage.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <optional>
#include <tuple>
#include <utility>

namespace harken_api {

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
    QueueActionInitialization action) noexcept {
    if (scratch == nullptr || ownerInstance == 0 ||
        ownerScheduleEpoch == 0 || !engine.PreparePlayableMemberDirectory(row)) {
        return false;
    }
    QueueEmitterIdentity emitterIdentity{};
    if (ResolveQueueEmitterIdentity(
            program.mode, program.memoryScope, program.resumePosition != 0,
            emitter, &emitterIdentity) !=
        QueueRootPlanStatus::Ok) {
        return false;
    }
    const bool packQueue = scratch->packLeaseOwned || scratch->packLeaseBorrowed;
    harken::QueueCheckpointKey checkpoint{};
    checkpoint.world = worldGeneration;
    checkpoint.containerStableId = program.containerStableId;
    checkpoint.programSemanticFingerprint =
        program.programSemanticFingerprint;
    checkpoint.resetEpoch = engine.transportEpochOwner.Current();
    checkpoint.emitterSlot = emitterIdentity.slot;
    checkpoint.emitterGeneration = emitterIdentity.generation;
    harken::QueueInstanceCreateRequest create{};
    create.projectId = row.Invocation().projectId;
    create.world = worldGeneration;
    create.rootInstance = ownerInstance;
    create.containerStableId = program.containerStableId;
    create.programSemanticFingerprint = program.programSemanticFingerprint;
    create.childCount = program.childCount;
    create.cycle = program.queueCycle;
    create.resumePosition = program.resumePosition != 0;
    create.resetEpoch = checkpoint.resetEpoch;
    create.emitterSlot = checkpoint.emitterSlot;
    create.emitterGeneration = checkpoint.emitterGeneration;
    create.initial = initial;
    create.resetInitial = resetInitial;
    if (!engine.PrepareOriginalQueueAcquire(create, &scratch->queueInstance,
            &engine.originalPlayableServiceLifetimeHolders[row.identity.slot]) ||
        !PrepareQueueInitializationReset(action, create, scratch->queueInstance)) {
        return false;
    }
    // Direct Sound and schedule entries also need the Queue prefix if a later
    // selection descends into a container.
    if (row.containerInstanceCount == 0 && row.selectionCount == 1 &&
        ownerInstance == row.ownerInstance && HasAuthoredQueueRoot(row, program)) {
        row.containerInstanceCount = 1;
        row.containerInstances[0] = ownerInstance;
        row.selectionPath[0] = MakeContainerSelectionPathNode(program.containerStableId, currentChildOrdinal);
    }
    row.queueMode = true;
    row.queueWorldUsesCurrentAuthority = !packQueue &&
        row.containerLoopAuthorityKind != harken::PlayableExecutionAuthorityKind::FrozenWorld;
    if (!packQueue && !row.queueWorldUsesCurrentAuthority) row.QueueWorld() = row.ContainerLoopWorld();
    row.queueResumePosition = program.resumePosition != 0;
    row.QueuePayload().queueContainerStableId = program.containerStableId;
    row.QueuePayload().queueProgramSemanticFingerprint = program.programSemanticFingerprint;
    row.queueInstance = scratch->queueInstance.Token();
    row.QueueCheckpointKey() = checkpoint;
    row.queueNaturalEnd = !hasContinuation;
    scratch->queueProgram = &program;
    scratch->queueHasContinuation = hasContinuation && !signalOnlyNoOverlap;
    row.queueSignalOnlyNoOverlap = signalOnlyNoOverlap;
    if (!hasContinuation && !prepareTerminalOccurrence) return true;

    if (hasContinuation && selectedPlayable.kind != harken::PlayableKindV1::Sound && !signalOnlyNoOverlap) {
        harken::DecisionReserveRequest decision{};
        decision.world = worldGeneration;
        decision.transport = engine.timelinePool.Epoch();
        decision.expectedContinuationGeneration = ownerScheduleEpoch;
        decision.sliceCount = 1;
        if (!engine.PrepareOriginalQueueDecisionReservation(decision, &scratch->queueDecision)) {
            return false;
        }
        row.QueueFiling().queueDecision = scratch->queueDecision.Token();
    }
    harken::OccurrenceKey occurrence{};
    occurrence.arrangingInstance = ownerInstance;
    occurrence.clipId = selectedPlayable.stableId;
    occurrence.occurrenceOrdinal = currentChildOrdinal;
    if (!engine.PrepareOriginalOccurrence(
            occurrence, &scratch->queueCurrentOccurrence)) {
        return false;
    }
    scratch->queueCurrentOccurrencePrepared = true;
    row.QueuePayload().queueCurrentOccurrence = scratch->queueCurrentOccurrence;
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
    harken::PlayableInstanceHandle ownerInstance,
    std::uint64_t ownerEpoch) noexcept {
    if (plan.engine == nullptr || plan.emitter == 0 || plannedStepIndex >= plan.stepCount) {
        plan.result = VN_CAPABILITY_UNAVAILABLE;
        return false;
    }
    QueueRootPreparationContext context{plan.engine, plan.result, plan.emitter,
        plan.rootHandle, plan.admittedImmediateFrame};
    const auto& step = plan.engine->actionStepPlanScratch[plannedStepIndex];
    context.action = {&plan, step.executionOrdinal,
        step.deferredFrame != 0 ? step.deferredFrame : plan.admittedImmediateFrame};
    return PrepareContainerQueueRoot(context,
        [&](harken::EngineActionPlayScratch* owned) noexcept {
            return ReleaseImmediateActionPlay(*plan.engine, owned, &plan);
        }, scratch, program, initial, resetInitial, hasContinuation,
        currentChildOrdinal, selectedPlayable, ownerInstance, ownerEpoch);
}

harken::DecisionToken QueuePreparationDecision(const harken::EngineActionPlayScratch& scratch) noexcept {
    return scratch.queueFutureExecution ? scratch.queueFutureCurrentDecision : scratch.queueDecision.Token();
}

bool BorrowsInitialQueueCurrentFrom(const harken::EngineInitialQueueEntryDecisionOwner& owner,
    const harken::EngineActionPlayStorage& storage) noexcept {
    if (owner.borrowedCurrent == nullptr) return false;
    for (std::uint32_t index = 0; index < storage.frontierQueues.size(); ++index)
        if (&storage.frontierQueues[index].current == owner.borrowedCurrent) return true;
    return false;
}

harken::EngineFrontierQueueCurrentOwnerContext* ResolveBorrowedInitialQueueCurrent(
    harken::Engine& engine, const harken::EngineInitialQueueEntryDecisionOwner& owner) noexcept {
    auto* current = owner.borrowedCurrent;
    if (current == nullptr) return nullptr;
    auto* parent = FindFrontierAttempt(engine, current->initialDecisionContext.parent);
    const auto index = current->initialDecisionContext.queueIndex;
    if (parent == nullptr || index >= parent->frontierQueueCount ||
        index >= parent->storage.frontierQueues.size() ||
        &parent->storage.frontierQueues[index].current != current ||
        current->initialDecisionContext.current != current || !current->canonicalInitial ||
        current->canonicalRoot != owner.root || current->service.token != owner.service ||
        current->service.owner != owner.owner || current->service.epoch != owner.ownerEpoch ||
        current->service.invocationGeneration != owner.invocationGeneration) return nullptr;
    return current;
}

harken::DecisionToken InitialQueueOwnerToken(harken::Engine& engine,
    const harken::EngineInitialQueueEntryDecisionOwner& owner) noexcept {
    if (owner.borrowedCurrent != nullptr) {
        auto* current = ResolveBorrowedInitialQueueCurrent(engine, owner);
        return current == nullptr ? harken::DecisionToken{} : current->canonicalDecision;
    }
    return owner.reservation.Valid() ? owner.reservation.Token() : harken::DecisionToken{};
}

bool PrepareQueueEntryDecisionCore(
    harken::Engine& engine, VnActionFiringHandle root,
    harken::EnginePlayableServiceRow& row, std::uint16_t sliceCount,
    auto&& owners, std::uint32_t& ownerCount) noexcept {
    if (!row.queueTimingPending) return true;
    if (root == 0 || sliceCount == 0 ||
        !row.identity.Valid() || !row.BelongsToImmediateCohort(root)) return false;
    if (ownerCount != 0 &&
        owners[0].root != root) return false;
    for (std::uint32_t index = 0;
         index < ownerCount; ++index) {
        const auto& owner = owners[index];
        if (owner.service != row.identity) continue;
        if (owner.borrowedCurrent != nullptr) {
            auto* current = ResolveBorrowedInitialQueueCurrent(engine, owner);
            return current != nullptr && current->decision.Valid() &&
                current->canonicalProgress == harken::EngineInitialQueueDecisionProgress::Prepared &&
                current->canonicalRequest.sliceCount == sliceCount &&
                row.QueuePayload().privateInitialQueueCurrent == current &&
                SameCanonicalDecision(row.QueueFiling().queueDecision, current->canonicalDecision) &&
                SameCanonicalDecision(row.initialQueueEntryDecision, current->canonicalDecision) &&
                engine.decisions.MatchesOpenReservation(current->canonicalDecision,
                    current->canonicalRequest);
        }
        return owner.root == root &&
            owner.owner == row.ownerInstance &&
            owner.ownerEpoch == row.ownerEpoch &&
            owner.invocationGeneration == row.invocationGeneration &&
            owner.reservation.Valid() &&
            row.initialQueueEntryDecision.slot ==
                owner.reservation.Token().slot &&
            row.initialQueueEntryDecision.generation ==
                owner.reservation.Token().generation;
    }
    if (ownerCount >= owners.size() ||
        row.initialQueueEntryDecision.Valid()) return false;
    auto& owner = owners[ownerCount];
    if (owner.reservation.Valid() || owner.committed.Valid()) return false;
    harken::DecisionReserveRequest request{};
    request.world = row.Invocation().worldGeneration;
    request.transport = engine.timelinePool.Epoch();
    request.expectedContinuationGeneration = row.invocationGeneration;
    request.sliceCount = sliceCount;
    if (!engine.PrepareOriginalQueueDecisionReservation(
            request, &owner.reservation)) return false;
    owner.root = root;
    owner.service = row.identity;
    owner.owner = row.ownerInstance;
    owner.ownerEpoch = row.ownerEpoch;
    owner.invocationGeneration = row.invocationGeneration;
    row.initialQueueEntryDecision = owner.reservation.Token();
    ++ownerCount;
    return true;
}

bool PrepareInitialQueueEntryDecision(
    ImmediateActionPlan& plan, harken::EngineActionPlayScratch& scratch,
    harken::EnginePlayableServiceRow& row, std::uint16_t sliceCount) noexcept {
    if (!row.queueTimingPending) return true;
    if (plan.engine == nullptr) return false;
    auto& engine = *plan.engine;
    return PrepareQueueEntryDecisionCore(engine, plan.rootHandle, row, sliceCount,
        engine.initialQueueEntryDecisionOwnersScratch, engine.initialQueueEntryDecisionOwnerCount);
}

harken::DecisionToken QueueInitialGroupDecision(
    const harken::EngineActionPlayScratch& scratch,
    const harken::EnginePlayableServiceRow& row) noexcept {
    return row.queueTimingPending
        ? row.initialQueueEntryDecision
        : QueuePreparationDecision(scratch);
}

harken::QueueInstanceToken QueuePreparationInstance(const harken::EngineActionPlayScratch& scratch) noexcept {
    return scratch.queueFutureExecution && scratch.queueFuturePreparedQueue != nullptr
        ? scratch.queueFuturePreparedQueue->Token() : scratch.queueInstance.Token();
}

// Only initial root first-continuation geometry has the genuine two-member
// C0/C1 family. Capacity zero and canonical/VC/Page routes remain ordinary.
bool InitialQueueOriginalScratchRetryRetained(harken::Engine& engine,
    const harken::EngineActionPlayScratch& scratch) noexcept {
    const auto* row = scratch.row;
    if (row == nullptr || !scratch.initialOriginalConditionalVersion.Valid() ||
        !scratch.initialOriginalConditionalQueue.Valid() ||
        scratch.initialOriginalConditionalQueue.slot >= engine.originalQueueConditionalHolders.size() ||
        !scratch.initialOriginalScratchService.Valid() ||
        row->identity != scratch.initialOriginalScratchService ||
        row->invocationGeneration != scratch.initialOriginalScratchInvocationGeneration ||
        scratch.initialOriginalScratchInvocationGeneration == 0 ||
        scratch.storage.phase != harken::EngineFrontierAttemptPhase::CancelPending)
        return false;
    // These fields are written only by the same-call original factory. They
    // classify retained cleanup; all native cancellation still needs its cap.
    if (scratch.initialOriginalConditional != nullptr &&
        scratch.initialOriginalConditional !=
            &engine.originalQueueConditionalHolders[
                scratch.initialOriginalConditionalQueue.slot].baseline) return false;
    if (scratch.initialOriginalGroupRoot == 0) return true;
    if (!scratch.initialOriginalCohortService.Valid() ||
        scratch.initialOriginalCohortInvocationGeneration == 0 ||
        scratch.initialOriginalGroupAttemptGeneration == 0) return false;
    if (scratch.initialOriginalGroupsDisposed &&
        scratch.initialOriginalConditional != nullptr) return true;
    const auto* attempt = FindImmediateEntryAttempt(
        engine, scratch.initialOriginalGroupRoot);
    if (attempt == nullptr || !attempt->active ||
        attempt->root != scratch.initialOriginalGroupRoot ||
        attempt->generation != scratch.initialOriginalGroupAttemptGeneration ||
        attempt->initialService != scratch.initialOriginalCohortService ||
        attempt->initialInvocationGeneration != scratch.initialOriginalCohortInvocationGeneration)
        return false;
    if (!scratch.initialOriginalGroupsDisposed) return true;
    // Group disposal can precede the actual coordinator reservation's return.
    // Authenticate that remaining owner; a completed prefix alone must never
    // mask an independent Source cancellation refusal.
    return engine.OriginalSingleDecisionPreparation(
               attempt->QueueCoordinators().initialQueueCoordinatorReservation) != nullptr ||
        engine.OriginalSingleDecisionPreparation(
            attempt->QueueCoordinators().queueContinuationCoordinatorReservation) != nullptr;
}

bool InitialQueueOriginalAttemptRetryRetained(ImmediateActionPlan& plan,
    const harken::EngineImmediateEntryAttempt& attempt) noexcept {
    if (plan.engine == nullptr || !attempt.active || attempt.root != plan.rootHandle)
        return false;
    for (std::uint32_t index = 0; index < plan.preparedPlayCount; ++index) {
        auto* scratch = FindImmediateActionPlay(plan, index);
        if (scratch != nullptr && InitialQueueOriginalScratchRetryRetained(*plan.engine, *scratch) &&
            scratch->initialOriginalGroupRoot == attempt.root &&
            scratch->initialOriginalGroupAttemptGeneration == attempt.generation &&
            scratch->initialOriginalCohortService == attempt.initialService &&
            scratch->initialOriginalCohortInvocationGeneration == attempt.initialInvocationGeneration)
            return true;
    }
    return false;
}

bool RetireInitialQueueOriginalGroupPrefix(harken::Engine& engine,
    harken::EngineActionPlayScratch& scratch) noexcept {
    if (scratch.initialOriginalGroupRoot == 0) return true;
    if (!scratch.initialOriginalConditionalVersion.Valid() ||
        scratch.initialOriginalConditional != nullptr || scratch.row == nullptr ||
        scratch.storage.phase != harken::EngineFrontierAttemptPhase::CancelPending)
        return false;
    const auto root = scratch.initialOriginalGroupRoot;
    auto* attempt = FindImmediateEntryAttempt(engine, root);
    // A genuine bulk success and the original attempt retirement
    // are the only completed prefix receipt.
    if (scratch.initialOriginalGroupsDisposed && attempt == nullptr) return true;
    if (attempt == nullptr || !attempt->active ||
        attempt->generation != scratch.initialOriginalGroupAttemptGeneration ||
        attempt->initialService != scratch.initialOriginalCohortService ||
        attempt->initialInvocationGeneration != scratch.initialOriginalCohortInvocationGeneration)
        return false;
    // This route is the original unplaced Post prefix. Installed native groups
    // remain under the existing full-manifest N cleanup phase and its receipts.
    if (attempt->lane.Valid() &&
        (!engine.immediateActionLane.OwnsNeverCommitted(attempt->lane, root) ||
         engine.immediateActionLane.PrivatePinGroupCount(attempt->lane) != 0))
        return false;
    if (!scratch.initialOriginalGroupsDisposed &&
        !engine.CancelOriginalQueueLaneGroups(root, engine.mixer.BlocksRendered())) return false;
    scratch.initialOriginalGroupsDisposed = true;
    attempt->ClearQueuePrimaryGroups();
    bool storageRetained = false;
    if (attempt->lane.Valid()) {
        if (!engine.immediateActionLane.Cancel(attempt->lane)) return false;
        const auto completed = engine.mixer.BlocksRendered();
        if (engine.RetireOriginalImmediateEntryLane(*attempt, completed)) {
            attempt->lane = {};
        } else {
            storageRetained = OriginalUnpublishedImmediateEntryStorageRetained(
                engine, *attempt, completed);
            if (!storageRetained) return false;
        }
    }
    if (!ReleaseInitialQueueCoordinator(engine, *attempt) ||
        !ReleaseInitialQueueEntryDecisionOwners(engine, root)) return false;
    // The genuine foreign loan retains only the native attempt. Source, ledger,
    // arm and occurrence cancellation below must not wait for that storage.
    if (storageRetained) return true;
    const auto gate = attempt->gate.Observe(attempt->generation);
    if (gate == harken::ImmediateEntryAttemptState::Preparing ||
        gate == harken::ImmediateEntryAttemptState::Finalizing) {
        if (!attempt->gate.Abort(attempt->generation)) return false;
    }
    if (!attempt->gate.Retire(attempt->generation)) return false;
    engine.SetImmediateEntryAttemptActive(*attempt, false);
    attempt->root = 0;
    // Retain the authentic root/64-bit generation until full scratch reset.
    for (auto& sibling : engine.actionPlayScratch) {
        if (sibling.initialOriginalGroupRoot == root &&
            sibling.initialOriginalGroupAttemptGeneration == scratch.initialOriginalGroupAttemptGeneration &&
            sibling.initialOriginalCohortService == scratch.initialOriginalCohortService &&
            sibling.initialOriginalCohortInvocationGeneration == scratch.initialOriginalCohortInvocationGeneration)
            sibling.initialOriginalGroupsDisposed = true;
    }
    return true;
}

bool PrepareQueueConditionalWithOriginal(
    harken::Engine& engine, harken::EngineActionPlayScratch& scratch,
    harken::EnginePlayableServiceRow& row,
    const harken::ConditionalQueuePrepareRequest& request) noexcept {
    const bool initial = engine.queueInstances.SupportsOriginalConditionals() &&
        scratch.row == &row && !scratch.variableControl && !scratch.variableControlCommitted &&
        !scratch.queueFutureExecution && scratch.queueFutureCanonicalCurrent == nullptr &&
        !row.variableControlIndependentFrontier && row.queueTimingPending &&
        !row.QueueFiling().queueTransition.Valid() && row.queueFirstContinuationLane && row.QueuePayload().queueUnplacedGroupCount == 2u &&
        !request.completionIsLogicalBoundary && !request.completionHasLogicalFloor &&
        request.completion.owner.kind == harken::CompletionOwnerKind::SingleQueue &&
        harken::IsBoundKnownCompletionPredicate(request.completion);
    if (!initial) {
        const auto token = QueuePreparationInstance(scratch);
        auto* const bank = row.QueueFiling().queueSuccessorProgramBank;
        if (engine.queueInstances.SupportsOriginalConditionals() && bank && bank->programCount == 1 &&
            row.queueSuccessorDecision.Valid() && !row.QueueFiling().queueTransition.Valid() &&
            !request.completionIsLogicalBoundary && !request.completionHasLogicalFloor &&
            request.completion.owner.kind == harken::CompletionOwnerKind::SingleQueue &&
            harken::IsBoundKnownCompletionPredicate(request.completion) &&
            token.Valid() && token.slot < engine.originalQueueLifetimeHolders.size())
            return engine.queueInstances.PrepareConditional(token, request, &scratch.queueConditional,
                engine.originalQueueLifetimeHolders[token.slot], &bank->chain.original);
        return engine.queueInstances.PrepareConditional(token, request, &scratch.queueConditional);
    }
    if (scratch.initialOriginalConditional != nullptr ||
        scratch.initialOriginalConditionalVersion.Valid()) return false;
    if (!engine.PrepareOriginalQueueConditional(QueuePreparationInstance(scratch), request,
            &scratch.queueConditional, &scratch.initialOriginalConditional)) return false;
    scratch.initialOriginalConditionalVersion = scratch.queueConditional.Version();

    scratch.initialOriginalConditionalQueue = scratch.initialOriginalConditional->Token();
    scratch.initialOriginalScratchService = row.identity;
    scratch.initialOriginalScratchInvocationGeneration = row.invocationGeneration;
    return true;
}

bool PrepareInitialQueueConditionalWithOriginal(
    ImmediateActionPlan& plan, harken::EngineActionPlayScratch& scratch,
    harken::EnginePlayableServiceRow& row,
    const harken::ConditionalQueuePrepareRequest& request) noexcept {
    return PrepareQueueConditionalWithOriginal(*plan.engine, scratch, row, request);
}

bool AbortInitialQueueConditionalOriginals(ImmediateActionPlan& plan,
    bool* hadOriginal) noexcept {
    if (hadOriginal == nullptr || plan.engine == nullptr) return false;
    *hadOriginal = false;
    for (std::uint32_t index = 0; index < plan.preparedPlayCount; ++index) {
        auto* scratch = FindImmediateActionPlay(plan, index);
        if (scratch == nullptr) {
            if (index >= plan.engine->actionPlayAttemptTokens.size()) return false;
            const auto token = plan.engine->actionPlayAttemptTokens[index];
            if (!token.Valid() || !plan.engine->actionPlayScratch.IsConstructed(token.slot)) return false;
            const auto& completed = plan.engine->actionPlayScratch[token.slot];
            // Successful private rollback reconstructs the same scratch as Free.
            // Recognize only that completed attempt, never a lost or reused owner.
            if (completed.storage.generation != token.generation ||
                completed.storage.phase != harken::EngineFrontierAttemptPhase::Free ||
                !completed.storage.ownerLedger.Empty() || completed.row != nullptr ||
                completed.prepared || completed.queueTransactions.Held() ||
                completed.queueInstance.Valid() || completed.queueParentInstance.Valid() ||
                completed.queueInstanceCommitted.Valid() || completed.queueParentInstanceCommitted.Valid() ||
                completed.queueConditional.Valid() || completed.initialOriginalConditional != nullptr ||
                completed.initialOriginalConditionalVersion.Valid() ||
                completed.initialOriginalConditionalQueue.Valid() ||
                completed.initialOriginalGroupRoot != 0 ||
                completed.initialOriginalGroupAttemptGeneration != 0 ||
                completed.initialOriginalScratchService.Valid() ||
                completed.initialOriginalScratchInvocationGeneration != 0 ||
                completed.initialOriginalCohortService.Valid() ||
                completed.initialOriginalCohortInvocationGeneration != 0) return false;
            continue;
        }
        if (!scratch->initialOriginalConditionalVersion.Valid()) continue;
        *hadOriginal = true;
        if (scratch->row == nullptr) return false;
        auto& row = *scratch->row;
        if (!BeginCancellingFrontierAttempt(*plan.engine, *scratch)) return false;
        if (!plan.engine->AbortIssuedOriginalQueueConditional(scratch->queueConditional,
                &scratch->queueInstance, scratch->initialOriginalConditional,
                scratch->initialOriginalConditionalQueue,
                scratch->initialOriginalConditionalVersion, row.QueueFiling().queueDecision,
                scratch->queueCurrentOccurrence)) return false;
        if (row.QueueFiling().queueConditional.version == scratch->initialOriginalConditionalVersion.version)
            row.QueueFiling().queueConditional = {};
        auto& resources = scratch->actionResourceOwnerContext;
        if (resources.conditionalVersion.version == scratch->initialOriginalConditionalVersion.version)
            resources.conditionalCommitted = false;
        // Keep the same-call version receipt until the entire scratch is reset.
        // It selects retry retention only; it grants no native return right.
    }
    return true;
}

bool ValidatePreparedInitialQueueCurrentComposite(
    ImmediateActionPlan& plan, const harken::EngineActionPlayScratch& scratch,
    const harken::EnginePlayableServiceRow& row, bool* outSameOnset) noexcept;

bool MatchesPreparedDirectDelayedCurrentMembers(
    ImmediateActionPlan& plan, harken::EngineActionPlayScratch& scratch,
    const harken::EnginePlayableServiceRow& row) noexcept;

bool PrepareQueueTransitionContinuation(
    QueuePreparationEntry& entry,
    harken::EngineActionPlayScratch* scratch,
    const harken::ContainerProgramViewV3& program,
    const harken::PlayableWorldViewV1& world,
    std::uint64_t queueWorldGeneration,
    bool packQueue,
    const harken::EffectiveQueueState& current,
    const harken::EffectiveQueueState& next,
    bool successorHasContinuation,
    const harken::ContainerChildProgramViewV2& selected,
    const MaterializedScheduleSet& materialized,
    const harken::TransitionRuleViewV1& transitionRule,
    harken::EnginePlayableServiceRow& row,
    harken::PlayableInstanceHandle successorInstance,
    std::uint64_t successorEpoch) noexcept {
    const auto leafCount = materialized.leafCount;
    const auto& leaves = materialized.leaves;
    if (scratch == nullptr || scratch->row == nullptr ||
        entry.EnginePtr() == nullptr || leafCount == 0 ||
        leafCount > harken::kMaxKnownScheduleLeaves ||
        !QueuePreparationDecision(*scratch).Valid() ||
        !scratch->queueCurrentOccurrencePrepared) {
        return false;
    }
    harken::Engine& engine = *entry.EnginePtr();
    auto captures = scratch->queueSuccessorVoiceStarts.Captures();
    if (scratch->queueSuccessorVoiceStarts.Shape() != leafCount || captures.size() < leafCount)
        return false;
    for (std::uint32_t index = 0; index < leafCount; ++index)
        if (!captures[index].voice.Valid()) return false;
    const auto executionOrdinal = row.Invocation().actionFiring != 0
        ? row.Invocation().actionExecutionOrdinal : 0u;
    if (executionOrdinal == UINT32_MAX) return false;
    const std::uint8_t successorPlane =
        row.QueuePayload().queueCurrentProgramPlane == 0 ? 1 : 0;
    if (row.ownerInstance != row.rootInstance || row.ownerEpoch == 0) {
        return false;
    }
    const std::uint64_t arrangingEpoch = row.ownerEpoch;
    const bool sourceFadeActive = transitionRule.sourceFade.active != 0;
    const bool targetFadeActive = transitionRule.targetFade.active != 0;
    const std::uint32_t sourceFadeFrames = sourceFadeActive
        ? transitionRule.sourceFade.durationFrames : 0;
    const std::uint32_t targetFadeFrames = targetFadeActive
        ? transitionRule.targetFade.durationFrames : 0;
    const bool naturalEnd = transitionRule.sourceExit ==
        harken::TransitionSourceExitV1::NaturalEnd;
    std::uint64_t sourceFadeElapsed = 0;
    if (naturalEnd && row.QueuePayload().queueCompletionFrame >= row.startFrame) {
        const auto remaining = row.QueuePayload().queueCompletionFrame - row.startFrame;
        if (sourceFadeFrames > remaining) {
            sourceFadeElapsed = sourceFadeFrames - remaining;
            const auto* voice = engine.ResolvePlayableServiceVoice(row);
            if (row.QueuePayload().queueCurrentScheduleLeafCount > 1 || voice == nullptr ||
                voice->Facts().sourceOutputOffsetFrames < sourceFadeElapsed) return false;
        }
    }
    harken::CurveLUT sourceFadeCurve{};
    harken::CurveLUT targetFadeCurve{};
    if ((sourceFadeActive &&
         !BakeTransitionFadeCurve(
             program, transitionRule.sourceFade,
             &sourceFadeCurve)) ||
        (targetFadeActive &&
         !BakeTransitionFadeCurve(
             program, transitionRule.targetFade,
             &targetFadeCurve)) ||
        (naturalEnd &&
         (row.QueuePayload().queueCompletionFrame < row.startFrame ||
          sourceFadeFrames >
              row.QueuePayload().queueCompletionFrame - row.startFrame + sourceFadeElapsed)) ||
        (!naturalEnd &&
         sourceFadeFrames > UINT64_MAX - row.QueuePayload().queueCompletionFrame)) {
        return false;
    }
    const std::uint64_t sourcePhaseFrame = naturalEnd
        ? row.QueuePayload().queueCompletionFrame - (sourceFadeFrames - sourceFadeElapsed)
        : row.QueuePayload().queueCompletionFrame;
    QueueTransitionSourceSet sourceSet{};
    if (!ResolveQueueTransitionSources(
            engine, row, naturalEnd,
            naturalEnd && sourceFadeActive,
            sourcePhaseFrame, &sourceSet)) {
        return false;
    }
    const std::uint32_t sourceControlCount = sourceSet.count;
    if (sourceControlCount + leafCount >
        engine.config.maxArmsPerGroup) {
        return false;
    }
    const std::uint64_t sourceStopFrame = naturalEnd
        ? row.QueuePayload().queueCompletionFrame
        : row.QueuePayload().queueCompletionFrame + sourceFadeFrames;
    if (leaves[0].startOffsetFrames >
        UINT64_MAX - row.QueuePayload().queueCompletionFrame) {
        return false;
    }
    const std::uint64_t successorEntryFrame =
        row.QueuePayload().queueCompletionFrame + leaves[0].startOffsetFrames;
    const bool sourceControlRequired = sourceControlCount != 0;
    const bool naturalEndPrelude = naturalEnd &&
        sourceControlRequired &&
        sourcePhaseFrame < row.QueuePayload().queueCompletionFrame;
    const bool delayedTargetLock = !sourceControlRequired &&
        successorEntryFrame > row.QueuePayload().queueCompletionFrame;
    const std::uint32_t sliceCount =
        naturalEndPrelude || delayedTargetLock ? 2u : 1u;
    if (scratch->queueFutureCanonicalCurrent != nullptr) {
        const auto& canonical = *scratch->queueFutureCanonicalCurrent;
        const harken::PlayableProgramKey targetProgram{harken::PlayableKindV1::Sound, leaves[0].leaf.stableId,
            queueWorldGeneration, leaves[0].leaf.expectedProgramSemanticFingerprint};
        if (row.QueuePayload().privateInitialQueueCurrent != &canonical || !canonical.canonicalInitial ||
            !SameCanonicalDecision(QueuePreparationDecision(*scratch), canonical.canonicalDecision) ||
            !SameCanonicalQueueState(current, canonical.canonicalCurrent) ||
            !SameCanonicalQueueState(next, canonical.canonicalNext) ||
            leafCount != 1 || sourceSet.count != 1 || sliceCount != 2 ||
            sourceSet.renderHandles[0] != canonical.canonicalSourceRender ||
            sourceSet.targets[0] != canonical.canonicalSourceTarget ||
            !harken::SamePlayableProgramKey(row.QueuePayload().queueCurrentCompletion.program, canonical.canonicalSourceProgram) ||
            !harken::SamePlayableProgramKey(targetProgram, canonical.canonicalTargetProgram) ||
            sourcePhaseFrame != canonical.canonicalSourcePhase ||
            row.QueuePayload().queueCompletionFrame != canonical.canonicalCompletion ||
            successorEntryFrame != canonical.canonicalTargetEntry ||
            transitionRule.stableRuleOrdinal != canonical.canonicalRuleOrdinal ||
            sourceFadeFrames != canonical.canonicalSourceFade.durationFrames ||
            transitionRule.sourceFade.curveLocalId != canonical.canonicalSourceFade.curveLocalId ||
            transitionRule.targetFade.active != canonical.canonicalTargetFade.active ||
            targetFadeFrames != (canonical.canonicalTargetFade.active != 0 ? canonical.canonicalTargetFade.durationFrames : 0u) ||
            transitionRule.targetFade.curveLocalId != canonical.canonicalTargetFade.curveLocalId) return false;
    }
    // Canonical Current keeps both transition slices in its original decision.
    // Root C1 geometry must not replace that already reserved geometry.
    row.queueFirstContinuationLane = scratch->queueFutureCanonicalCurrent == nullptr &&
        row.queueTimingPending &&
        successorEntryFrame == row.QueuePayload().queueCompletionFrame &&
        row.QueuePayload().queueCompletionFrame > row.startFrame &&
        (harken::IsBoundKnownCompletionPredicate(row.QueuePayload().queueCurrentCompletion) ||
         row.QueuePayload().queueCurrentCompositeOwner.Valid()) &&
        ((!naturalEnd && sourceControlCount == 0u && sliceCount == 1u) ||
         (naturalEndPrelude && sourceControlCount == 1u && sliceCount == 2u &&
          sourcePhaseFrame > row.startFrame));
    if (!entry.PrepareDecision(*scratch, row,
            static_cast<std::uint16_t>(row.queueFirstContinuationLane ? 1u : sliceCount)))
        return false;

    const auto transitionDecision = row.queueFirstContinuationLane
        ? QueuePreparationDecision(*scratch) : QueueInitialGroupDecision(*scratch, row);

    const PlayableStorageBases bases = StorageBasesForRow(engine, row);
    const std::size_t successorBase = bases.endpoint;
    const std::uint32_t targetEventCount = targetFadeActive
        ? 2u * leafCount : leafCount;
    if (successorBase > UINT32_MAX ||
        successorBase + leafCount >
            engine.PlayableEndpointCount()) {
        return false;
    }
    row.QueueFiling().queueSuccessorProgramBank = ReserveQueueProgramBank(engine,
        {sourceControlCount + leafCount, targetEventCount +
            sourceControlCount * (static_cast<std::uint32_t>(sourceFadeActive) + !naturalEnd)});
    if (row.QueueFiling().queueSuccessorProgramBank == nullptr) {
        entry.MarkProgramCapacityRefused();
        entry.Result() = VN_BACKPRESSURE;
        (void)entry.ReleasePrefix(scratch);
        return false;
    }
    auto& bank = *row.QueueFiling().queueSuccessorProgramBank;
    auto& successorPayloadStorage = bank.payloads;
    auto& successorEventStorage = bank.events;
    auto& successorRuntimeStorage = bank.runtimes;
    auto& successorScheduleStorage = bank.schedules;
    constexpr std::size_t successorEventBase = 0;

    if (successorHasContinuation) {
        harken::DecisionReserveRequest decision{};
        decision.world = queueWorldGeneration;
        decision.transport = engine.timelinePool.Epoch();
        decision.expectedContinuationGeneration =
            row.ownerEpoch;
        decision.sliceCount = 1;
        if (!engine.PrepareOriginalQueueDecisionReservation(
                decision, &scratch->queueSuccessorDecision)) {
            (void)entry.ReleasePrefix(scratch);
            return false;
        }
        row.queueSuccessorDecision =
            scratch->queueSuccessorDecision.Token();
    }

    harken::OccurrenceKey successorKey{};
    successorKey.arrangingInstance = row.rootInstance;
    successorKey.clipId = selected.playable.stableId;
    successorKey.occurrenceOrdinal = selected.stableChildOrdinal;
    if (!engine.PrepareOriginalOccurrence(
            successorKey, &scratch->queueSuccessorOccurrence)) {
        (void)entry.ReleasePrefix(scratch);
        return false;
    }
    scratch->queueSuccessorOccurrencePrepared = true;
    row.QueueFiling().queueSuccessorOccurrence = scratch->queueSuccessorOccurrence;
    row.QueueFiling().queueSuccessorProgramPlane = successorPlane;
    row.QueueFiling().queueSuccessorScheduleBase =
        static_cast<std::uint32_t>(successorBase);
    row.QueueFiling().queueSuccessorScheduleLeafCount = leafCount > 1 ||
        (row.parentService.Valid() && selected.playable.kind != harken::PlayableKindV1::Sound) ? leafCount : 0;

    std::array<harken::KnownScheduleLeafV1,
               harken::kMaxKnownScheduleLeaves> knownLeaves{};
    std::array<std::array<harken::ScheduledEventInput, 2>,
               2u * harken::kMaxKnownScheduleLeaves> transactionEvents{};
    std::array<harken::TransactionRequest,
               2u * harken::kMaxKnownScheduleLeaves> transactions{};
    std::uint64_t transitionEndFrame = sourceStopFrame;
    const bool prepareMember = scratch->queueFutureExecution && row.parentService.Valid();
    auto leafParent = successorInstance;
    auto leafParentEpoch = successorEpoch;
    auto terminal = selected.playable;
    if (prepareMember && !(packQueue
            ? PrepareScheduledQueueChildPath(engine, *scratch, row, scratch->packPlaybackView,
                next.currentChildOrdinal, terminal, leafParent, leafParentEpoch)
            : PrepareScheduledQueueChildPath(engine, *scratch, row, world,
                next.currentChildOrdinal, terminal, leafParent, leafParentEpoch))) return false;
    auto& resource = ScheduledQueueResource(engine, *scratch, row);
    for (std::uint32_t index = 0; index < leafCount; ++index) {
        auto* retained = prepareMember ? nullptr : engine.AcquireQueueProgramMember(bank, index);
        if (!prepareMember && retained == nullptr) {
            entry.Result() = VN_BACKPRESSURE;
            (void)entry.ReleasePrefix(scratch);
            return false;
        }
        const auto capturedInput = captures[index].voice.Input();
        if (leaves[index].startOffsetFrames >
            UINT64_MAX - row.QueuePayload().queueCompletionFrame) {
            (void)entry.ReleasePrefix(scratch);
            return false;
        }
        const std::uint64_t startFrame =
            row.QueuePayload().queueCompletionFrame + leaves[index].startOffsetFrames;
        if (targetFadeFrames > UINT64_MAX - startFrame) {
            (void)entry.ReleasePrefix(scratch);
            return false;
        }
        harken::OccurrenceToken* progressOccurrence = nullptr;
        harken::PlayableProgramKey completionProgram{};
        if (successorHasContinuation) {
            if (leafCount == 1) {
                scratch->queueSuccessorLeafOccurrences[index] =
                    scratch->queueSuccessorOccurrence;
            } else {
                harken::OccurrenceKey leafKey{};
                leafKey.arrangingInstance = row.rootInstance;
                leafKey.clipId = leaves[index].leaf.stableId;
                leafKey.occurrenceOrdinal = capturedInput.facts->target.occurrenceOrdinal;
                if (!engine.PrepareOriginalOccurrence(
                        leafKey,
                        &scratch->queueSuccessorLeafOccurrences[index])) {
                    (void)entry.ReleasePrefix(scratch);
                    return false;
                }
            scratch->queueSuccessorLeafOccurrenceCount = index + 1u;
                scratch->queueSuccessorLeafOccurrencesPrepared[index] = true;
            }
            progressOccurrence =
                &scratch->queueSuccessorLeafOccurrences[index];
            completionProgram.kind = harken::PlayableKindV1::Sound;
            completionProgram.stableId = leaves[index].leaf.stableId;
            completionProgram.world = queueWorldGeneration;
            completionProgram.runtimeSemanticFingerprint =
                leaves[index].leaf.expectedProgramSemanticFingerprint;
        }
        auto leafInstance = leafParent;
        auto leafEpoch = leafParentEpoch;
        if ((prepareMember || !row.parentService.Valid()) && terminal.kind != harken::PlayableKindV1::Sound) {
            auto& tree = scratch->playableTreeExecutor;
            if (!tree.PrepareInstance(engine.playableInstances, harken::PlayableKind::Sound, leafParent)) {
                (void)entry.ReleasePrefix(scratch);
                return false;
            }
            const auto leafIndex = tree.InstanceReservationCount() - 1u;
            leafInstance = tree.PreparedInstanceHandle(leafIndex);
            leafEpoch = tree.PreparedInstanceEpoch(leafIndex);
            ObservePreparedContent(engine, tree, leafInstance, packQueue
                ? MonitorContentFor(scratch->packPlaybackView, leaves[index].leaf)
                : MonitorContentFor(world, leaves[index].leaf));
        }
        std::size_t memberSlot = 0;
        if (prepareMember) {
            scratch->queueFutureMemberBase = engine.playableStorage.MemberBase(row.partition.slot) +
                std::max(1u, row.scheduleLeafCount);
            const auto logicalSlot = scratch->queueFutureMemberBase + index;
            if (index >= scratch->queueFutureMemberSlots.size() ||
                index + std::max(1u, row.scheduleLeafCount) >= engine.playableStorage.memberStride ||
                logicalSlot >= engine.PlayableMemberCount()) {
                (void)entry.ReleasePrefix(scratch);
                return false;
            }
            scratch->queueFuturePriorMemberReferences[index] = engine.ReadPlayableMemberReference(logicalSlot);
            if (!PreparePlayableMemberStorage(engine, resource, logicalSlot, leafInstance, leafEpoch, &memberSlot)) {
                (void)entry.ReleasePrefix(scratch);
                return false;
            }
            scratch->queueFutureMemberSlots[index] = memberSlot;
            scratch->queueFutureMemberCount = index + 1u;
            engine.SetPlayableMemberOrdinal(logicalSlot, next.currentChildOrdinal);
        }
        const TimelineVoiceInstallResult installed =
            InstallTimelineVoiceStart(
                engine, capturedInput, leafInstance,
                startFrame, row.rootInstance, row.rootInstance, progressOccurrence,
                successorHasContinuation ? &completionProgram : nullptr,
                harken::ParentAudioGroupRef{
                    transitionDecision},
                static_cast<std::uint16_t>(sourceControlCount + index),
                nullptr, &scratch->queueSuccessorVoiceStarts[index], nullptr,
                &resource, nullptr, row.queueTimingPending,
                false, false, false, nullptr, {}, false, 0, nullptr,
                TimelineVoiceInstallPublication::Default, nullptr, entry.PrivateScheduleOwner());
        if (scratch->queueSuccessorVoiceStarts[index].prepared)
            scratch->queueSuccessorVoiceStartCount = index + 1u;
        if (installed.status != VN_OK ||
            (successorHasContinuation &&
             installed.completionPredictability !=
                 harken::CompletionPredictability::KnownFinite)) {
            (void)entry.ReleasePrefix(scratch);
            return false;
        }
        if (!entry.PrepareAncestorWeights(*scratch, row, installed.renderHandle)) {
            (void)entry.ReleasePrefix(scratch);
            return false;
        }
        if (prepareMember) {
            retained = RetainQueueProgramMemberAt(engine, bank, index, resource, memberSlot);
            if (retained == nullptr) {
                (void)entry.ReleasePrefix(scratch);
                return false;
            }
            captures[index].Stage(retained->voice);
            engine.SetPlayableMemberCompletion(memberSlot, {leafInstance, leafEpoch, installed.sourceTerminal});
            SetQueueProgramMemberFacts(*retained, leaves[index].leaf, installed, startFrame,
                successorHasContinuation ? scratch->queueSuccessorLeafOccurrences[index] : scratch->queueSuccessorOccurrence);
        } else {
            CaptureQueueProgramMember(engine, *retained, captures[index].voice.Share(), leaves[index].leaf,
                installed, startFrame, successorHasContinuation
                    ? scratch->queueSuccessorLeafOccurrences[index] : scratch->queueSuccessorOccurrence);
        }
        const std::uint32_t eventBase = targetFadeActive
            ? 2u * index : index;
        auto& startPayload =
            successorPayloadStorage[successorEventBase + eventBase];
        startPayload = {};
        startPayload.kind = harken::TimelineEventKind::Start;
        startPayload.target = capturedInput.facts->target;
        auto& startEvent =
            successorEventStorage[successorEventBase + eventBase];
        startEvent = {};
        startEvent.frameOffsetFromEntry = static_cast<std::int64_t>(
            startFrame - successorEntryFrame);
        startEvent.logicCommitSequence = row.ticket;
        startEvent.eventIndex = eventBase;
        startEvent.executionOrdinal = executionOrdinal;
        startEvent.transactionOrdinal = index;
        startEvent.subeventPhase = 20;
        startEvent.armToken = installed.armToken;
        std::uint32_t leafEventCount = 1;
        auto& inputSet = transactionEvents[index];
        inputSet[0].executeFrame = startFrame;
        inputSet[0].eventIndex = eventBase;
        inputSet[0].executionOrdinal = executionOrdinal;
        inputSet[0].transactionOrdinal = index;
        inputSet[0].subeventPhase = 20;
        inputSet[0].payload = 0;
        inputSet[0].armToken = installed.armToken;
        if (targetFadeActive) {
            auto& fadePayload = successorPayloadStorage[
                successorEventBase + eventBase + 1u];
            fadePayload = {};
            fadePayload.kind = harken::TimelineEventKind::Envelope;
            fadePayload.envelopeDirection =
                harken::TimelineEnvelopeDirection::FadeIn;
            fadePayload.envelopeIndex = 0;
            fadePayload.target = capturedInput.facts->target;
            fadePayload.envelopeStartFrame = startFrame;
            fadePayload.envelopeEndFrame =
                startFrame + targetFadeFrames;
            fadePayload.envelopeCurve =
                &targetFadeCurve;
            auto& fadeEvent = successorEventStorage[
                successorEventBase + eventBase + 1u];
            fadeEvent = {};
            fadeEvent.frameOffsetFromEntry =
                startEvent.frameOffsetFromEntry;
            fadeEvent.logicCommitSequence = row.ticket;
            fadeEvent.eventIndex = eventBase + 1u;
            fadeEvent.executionOrdinal = executionOrdinal;
            fadeEvent.transactionOrdinal = index;
            fadeEvent.subeventPhase = 30;
            fadeEvent.payload = 1;
            fadeEvent.armToken = installed.armToken;
            inputSet[1].executeFrame = startFrame;
            inputSet[1].eventIndex = eventBase + 1u;
            inputSet[1].executionOrdinal = executionOrdinal;
            inputSet[1].transactionOrdinal = index;
            inputSet[1].subeventPhase = 30;
            inputSet[1].payload = 1;
            inputSet[1].armToken = installed.armToken;
            leafEventCount = 2;
            transitionEndFrame = std::max(
                transitionEndFrame, startFrame + targetFadeFrames);
        }
        auto& runtime = successorRuntimeStorage[index];
        runtime = {};
        runtime.generation = leafInstance;
        runtime.payloads = successorPayloadStorage.data() + successorEventBase + eventBase;
        runtime.payloadCount = leafEventCount;
        auto& schedule = successorScheduleStorage[index];
        schedule = {};
        schedule.ownerInstance = row.parentService.Valid() ? successorInstance : row.ownerInstance;
        schedule.ownerInstanceScheduleEpoch =
            row.parentService.Valid() ? successorEpoch : row.ownerEpoch;
        schedule.transactionId = row.ticket;
        schedule.entryAnchorFrame = successorEntryFrame;
        schedule.events = successorEventStorage.data() + successorEventBase + eventBase;
        schedule.eventCount = leafEventCount;
        schedule.runtimeProgram = {leafInstance, &runtime};
        schedule.occurrence.present = true;
        schedule.occurrence.token =
            retained->occurrence;
        schedule.occurrence.occurrenceScheduleEpoch =
            engine.timelineOccurrences.ScheduleEpochOf(
                schedule.occurrence.token);
        schedule.occurrence.arrangingInstanceScheduleEpoch = arrangingEpoch;
        schedule.armToken = installed.armToken;
        auto& transaction = transactions[index];
        transaction.transactionId = index + 1u;
        transaction.transportEpoch = engine.timelinePool.Epoch();
        transaction.ownerInstanceHandle = successorInstance;
        transaction.ownerInstanceScheduleEpoch =
            successorEpoch;
        transaction.occurrence = schedule.occurrence;
        transaction.program = schedule.runtimeProgram;
        transaction.armToken = installed.armToken;
        transaction.events = inputSet.data();
        transaction.eventCount = leafEventCount;
        if (successorHasContinuation && leafCount > 1) {
            auto& known = knownLeaves[index];
            known.stableLeafOrdinal =
                materialized.leaves[index].stableLeafOrdinal;
            known.authoredOffset.domain =
                harken::AuthoredTimeDomainV1::SourceFrames;
            known.authoredOffset.numerator = static_cast<std::int64_t>(
                leaves[index].startOffsetFrames);
            known.authoredOffset.denominator = 1;
            known.occurrence =
                scratch->queueSuccessorLeafOccurrences[index];
            known.renderGeneration = static_cast<std::uint32_t>(
                installed.renderHandle >> 32);
            known.absoluteLeafStartFrame = startFrame;
            known.predicate = installed.completionPredicate;
        }
    }

    if (successorHasContinuation && leafCount > 1) {
        if (engine.PrepareOriginalCompositeCompletion(
                scratch->queueSuccessorOccurrence, 1,
                knownLeaves.data(), leafCount,
                engine.timelineOccurrences,
                &scratch->queueSuccessorCompositeOwner, &scratch->queueSuccessorOriginalComposite) !=
            harken::CompositeCompletionAcquireStatus::Ok) {
            (void)entry.ReleasePrefix(scratch);
            return false;
        }
        scratch->queueSuccessorCompositeOwnerPrepared = true;
        row.QueueFiling().queueSuccessorCompositeOwner =
            scratch->queueSuccessorCompositeOwner;
        for (std::uint32_t index = 0; index < leafCount; ++index) {
            harken::KnownScheduleLeafV1 bound{};
            if (!engine.compositeCompletionOwners.CapturePreparedLeaf(
                    scratch->queueSuccessorCompositeOwner, index,
                    &bound) ||
                !engine.BindOriginalCompositeLedgerPreparation(scratch->queueSuccessorVoiceStarts[index],
                    scratch->queueSuccessorOriginalComposite, index)) {
                (void)entry.ReleasePrefix(scratch);
                return false;
            }
            scratch->queueSuccessorCompletionMutationCount = index + 1u;
            if (auto* member = engine.FindQueueProgramMember(&bank, index))
                member->nativeCompletion = bound.predicate;
        }
        if (!engine.PrepareOriginalCompositeLeafCompletionCommits(scratch->queueSuccessorOriginalComposite)) {
            (void)entry.ReleasePrefix(scratch);
            return false;
        }
    } else if (successorHasContinuation) {
        scratch->queueSuccessorOwner =
            harken::CompletionOwnerRef::Single(
                scratch->queueSuccessorDecision.Token(),
                engine.FindQueueProgramMember(&bank, 0)->nativeCompletion.
                    playbackFactsRevision);
        if (!engine.timelineOccurrences.TryPinCompletionOwner(
                scratch->queueSuccessorOccurrence,
                scratch->queueSuccessorOwner)) {
            (void)entry.ReleasePrefix(scratch);
            return false;
        }
        scratch->queueSuccessorCompletionOwnerPinned = true;
        harken::PlayableProgramKey successorProgram{};
        successorProgram.kind = harken::PlayableKindV1::Sound;
        successorProgram.stableId = leaves[0].leaf.stableId;
        successorProgram.world = queueWorldGeneration;
        successorProgram.runtimeSemanticFingerprint =
            leaves[0].leaf.expectedProgramSemanticFingerprint;
        harken::KnownCompletionPredicateV1 bound{};
        if (!BindKnownCompletionPredicate(
                engine.FindQueueProgramMember(&bank, 0)->nativeCompletion,
                successorProgram, scratch->queueSuccessorOwner, &bound) ||
            !engine.ledger.BindPreparedSingleCompletionMutation(
                &scratch->queueSuccessorVoiceStarts[0].ledgerPreparation,
                {scratch->queueSuccessorOccurrence,
                 scratch->queueSuccessorOwner})) {
            (void)entry.ReleasePrefix(scratch);
            return false;
        }
        scratch->queueSuccessorCompletionMutationCount = 1;
        engine.FindQueueProgramMember(&bank, 0)->nativeCompletion = bound;
        row.QueuePayload().queueSuccessorOwner = scratch->queueSuccessorOwner;
        row.QueueFiling().queueSuccessorCompletion = bound;
    }
    if (leafCount == 1u)
        engine.FindQueueProgramMember(&bank, 0)->nativeCompletion = row.QueueFiling().queueSuccessorCompletion;

    const auto& firstMember = *engine.FindQueueProgramMember(&bank, 0);
    row.QueueSuccessorLeaf() = firstMember.leaf;
    row.QueueFiling().queueSuccessorArm = firstMember.arm;
    row.QueueFiling().queueMonitorSelection = firstMember.monitorSelection;
    row.QueuePayload().queueSuccessorRenderHandle = firstMember.render;
    row.QueuePayload().queueSuccessorTailFrames = firstMember.postSourceTailFrames;

    const std::uint64_t audibleFrame = sourceControlRequired
        ? sourcePhaseFrame : successorEntryFrame;
    if (!engine.transitionInstances.PrepareAcquire(
            {audibleFrame,
             audibleFrame / engine.config.blockFrames,
             engine.CaptureMonitorOwner(row.ownerInstance)},
            &scratch->queueTransition)) {
        (void)entry.ReleasePrefix(scratch);
        return false;
    }
    scratch->queueTransitionPrepared = true;
    row.QueueFiling().queueTransition = scratch->queueTransition;
    const bool preparedTransitionOwner = !scratch->queueFutureExecution &&
        scratch->queueDecision.Valid() &&
        SameCanonicalDecision(transitionDecision, scratch->queueDecision.Token());
    const bool attached = preparedTransitionOwner
        ? engine.decisions.AttachPreparedTransitionGateBeforeCommit(
            scratch->queueDecision, scratch->queueTransition,
            static_cast<std::uint16_t>(sliceCount))
        : engine.decisions.AttachTransitionGateBeforeCommit(
            transitionDecision, scratch->queueTransition,
            static_cast<std::uint16_t>(sliceCount));
    if (!attached) {
        (void)entry.ReleasePrefix(scratch);
        return false;
    }
    if (scratch->queueFutureCanonicalCurrent != nullptr) {
        scratch->queueFutureCanonicalCurrent->canonicalRequest.transitionGate = scratch->queueTransition;
        row.CanonicalInitialQueueRequest() = scratch->queueFutureCanonicalCurrent->canonicalRequest;
    }

    row.QueueFiling().queueTransitionGroupArms.Clear();
    for (std::uint32_t index = 0;
         index < sourceControlCount; ++index) {
        const VnVoiceHandle handle = sourceSet.renderHandles[index];
        const std::uint64_t armDeadline =
            (sourcePhaseFrame / engine.config.blockFrames) *
            engine.config.blockFrames;
        const auto renderSlot = static_cast<std::uint32_t>(handle);
        const auto renderGeneration = static_cast<std::uint32_t>(handle >> 32);
        const auto parentGroup = harken::ParentAudioGroupRef{
            transitionDecision};
        const bool prepared = row.queueTimingPending
            ? engine.timelineArms.PreparePendingImmediateGrouped(
                  renderSlot, renderGeneration, row.rootInstance,
                  sourceSet.targets[index], parentGroup,
                  static_cast<std::uint16_t>(index),
                  &row.QueueFiling().queueTransitionGroupArms[index])
            : engine.timelineArms.PrepareGrouped(
                  renderSlot, renderGeneration,
                  sourcePhaseFrame, armDeadline, row.rootInstance,
                  sourceSet.targets[index], parentGroup,
                  static_cast<std::uint16_t>(index),
                  &row.QueueFiling().queueTransitionGroupArms[index]);
        if (!prepared) {
            (void)entry.ReleasePrefix(scratch);
            return false;
        }
        auto& preparation = scratch->queueSourceArmPreparations[index];
        preparation = {};
        preparation.arm = row.QueueFiling().queueTransitionGroupArms[index];
        preparation.startFrame = row.queueTimingPending ? 0 : sourcePhaseFrame;
        preparation.armDeadline = row.queueTimingPending ? 0 : armDeadline;
        preparation.programGeneration = row.rootInstance;
        preparation.target = sourceSet.targets[index];
        preparation.parentGroup = parentGroup;
        preparation.memberIndex = static_cast<std::uint16_t>(index);
        preparation.pendingImmediateStart = row.queueTimingPending;
        scratch->queueSourceControlArmCount = index + 1u;
        auto& command = scratch->queueSourceCommands[index];
        command = {};
        command.opcode = harken::kOpcodePlay;
        command.payload.play.batch.batchVersion =
            harken::kPlayLedBatchVersion;
        command.payload.play.batch.batchKind =
            harken::PlayLedBatchKind::TimelineControlArm;
        command.payload.play.batch.batchCommandCount = 1;
        command.payload.play.batch.armToken =
            (static_cast<std::uint64_t>(
                 row.QueueFiling().queueTransitionGroupArms[index].generation) << 32) |
            row.QueueFiling().queueTransitionGroupArms[index].slot;
        command.payload.play.handle = handle;
        command.payload.play.sourceIdentity = handle;
        scratch->queueSourceCommandCount = index + 1u;
    }
    row.QueueFiling().queueSourceControlArmCount = sourceControlCount;
    row.QueuePayload().queueSourceArm = sourceControlCount == 0
        ? harken::TimelineArmToken{}
        : row.QueueFiling().queueTransitionGroupArms[0];
    for (std::uint32_t index = 0; index < leafCount; ++index) {
        row.QueueFiling().queueTransitionGroupArms[sourceControlCount + index] =
            engine.FindQueueProgramMember(&bank, index)->arm;
    }
    row.QueueFiling().queueTransitionGroupArmCount = sourceControlCount + leafCount;
    if (!engine.armGroups.Prepare(
            transitionDecision,
            row.QueueFiling().queueTransitionGroupArms.data(),
            static_cast<std::uint16_t>(
                row.QueueFiling().queueTransitionGroupArmCount),
            &scratch->queueArmGroup)) {
        (void)entry.ReleasePrefix(scratch);
        return false;
    }
    scratch->queueArmGroupPrepared = true;
    row.QueueFiling().queueArmGroup = scratch->queueArmGroup;
    if (row.queueFirstContinuationLane) {
        if (!engine.armGroups.Prepare(row.initialQueueEntryDecision, nullptr, 0,
                &scratch->queueInitialLaneArmGroup)) {
            (void)entry.ReleasePrefix(scratch);
            return false;
        }
        scratch->queueInitialLaneArmGroupPrepared = true;
        row.QueuePayload().queueInitialLaneArmGroup = scratch->queueInitialLaneArmGroup;
    }

    harken::TimelineProgramView& successorRuntime = successorPlane == 0
        ? row.runtimeProgram : row.QueueRuntimeViews().queueSuccessorRuntimeProgram;
    harken::ProgramView& successorSchedule = successorPlane == 0
        ? row.schedule : row.QueueFiling().queueSuccessorSchedule;
    successorRuntime = {};
    successorRuntime.generation = successorInstance;
    successorRuntime.payloads =
        successorPayloadStorage.data() + successorEventBase;
    successorRuntime.payloadCount = targetEventCount;
    successorSchedule = {};
    successorSchedule.ownerInstance = row.parentService.Valid() ? successorInstance : row.ownerInstance;
    successorSchedule.ownerInstanceScheduleEpoch =
        row.parentService.Valid() ? successorEpoch : row.ownerEpoch;
    successorSchedule.transactionId = row.ticket;
    successorSchedule.entryAnchorFrame = successorEntryFrame;
    successorSchedule.events =
        successorEventStorage.data() + successorEventBase;
    successorSchedule.eventCount = targetEventCount;
    successorSchedule.runtimeProgram = {
        successorInstance, &successorRuntime};
    successorSchedule.occurrence.present = true;
    successorSchedule.occurrence.token =
        scratch->queueSuccessorOccurrence;
    successorSchedule.occurrence.occurrenceScheduleEpoch =
        engine.timelineOccurrences.ScheduleEpochOf(
            scratch->queueSuccessorOccurrence);
    successorSchedule.occurrence.arrangingInstanceScheduleEpoch = arrangingEpoch;
    successorSchedule.armToken =
        engine.FindQueueProgramMember(&bank, 0)->arm;

    if (!PrepareQueueSourcePrograms(row, bank, leafCount, targetEventCount, sourceControlCount,
            sourceControlCount * (static_cast<std::uint32_t>(sourceFadeActive) + !naturalEnd))) {
        (void)entry.ReleasePrefix(scratch);
        return false;
    }
    std::uint32_t sourceEventTotal = 0;
    for (std::uint32_t sourceIndex = 0;
         sourceIndex < sourceControlCount; ++sourceIndex) {
        const std::uint32_t requestIndex = leafCount + sourceIndex;
        const std::uint32_t sourceEventBase = sourceEventTotal;
        const harken::TimelineArmToken arm =
            row.QueueFiling().queueTransitionGroupArms[sourceIndex];
        const harken::TimelineSemanticTarget& target =
            sourceSet.targets[sourceIndex];
        auto& inputSet = transactionEvents[requestIndex];
        std::uint32_t sourceEventCount = 0;
        if (sourceFadeActive) {
            const std::uint32_t eventIndex = sourceEventTotal++;
            auto& fade = row.QueueRuntimeViews().queueSourcePayloads[eventIndex];
            fade = {};
            fade.kind = harken::TimelineEventKind::Envelope;
            fade.envelopeDirection =
                harken::TimelineEnvelopeDirection::FadeOut;
            fade.reserved = harken::kTimelineEventTransientControlArm;
            fade.envelopeIndex = 1;
            fade.target = target;
            fade.envelopeStartFrame = sourcePhaseFrame;
            fade.envelopeEndFrame = sourceStopFrame;
            fade.envelopeElapsedFrames = sourceFadeElapsed;
            fade.envelopeCurve =
                &sourceFadeCurve;
            fade.authoredFadeOutCandidate = true;
            auto& event = row.QueueRuntimeViews().queueSourceEvents[eventIndex];
            event = {};
            event.logicCommitSequence = row.ticket;
            event.eventIndex = eventIndex;
            event.executionOrdinal = executionOrdinal;
            event.transactionOrdinal = sourceIndex;
            event.payload = eventIndex - sourceEventBase;
            event.subeventPhase = 30;
            event.authoredFadeOutCandidate = true;
            event.armToken = arm;
            inputSet[sourceEventCount].executeFrame = sourcePhaseFrame;
            inputSet[sourceEventCount].eventIndex = eventIndex;
            inputSet[sourceEventCount].executionOrdinal = executionOrdinal;
            inputSet[sourceEventCount].transactionOrdinal = sourceIndex;
            inputSet[sourceEventCount].subeventPhase = 30;
            inputSet[sourceEventCount].payload =
                eventIndex - sourceEventBase;
            inputSet[sourceEventCount].authoredFadeOutCandidate = true;
            inputSet[sourceEventCount].armToken = arm;
            ++sourceEventCount;
        }
        if (!naturalEnd) {
            const std::uint32_t eventIndex = sourceEventTotal++;
            auto& stop = row.QueueRuntimeViews().queueSourcePayloads[eventIndex];
            stop = {};
            stop.kind = harken::TimelineEventKind::Stop;
            stop.reserved = harken::kTimelineEventTransientControlArm;
            stop.target = target;
            stop.envelopeEndFrame = sourceStopFrame;
            stop.authoredFadeOutCandidate = sourceFadeActive;
            auto& event = row.QueueRuntimeViews().queueSourceEvents[eventIndex];
            event = {};
            event.frameOffsetFromEntry =
                sourceStopFrame - sourcePhaseFrame;
            event.logicCommitSequence = row.ticket;
            event.eventIndex = eventIndex;
            event.executionOrdinal = executionOrdinal;
            event.transactionOrdinal = sourceIndex;
            event.subeventPhase = 50;
            event.payload = eventIndex - sourceEventBase;
            event.authoredFadeOutCandidate = sourceFadeActive;
            event.armToken = arm;
            inputSet[sourceEventCount].executeFrame = sourceStopFrame;
            inputSet[sourceEventCount].eventIndex = eventIndex;
            inputSet[sourceEventCount].executionOrdinal = executionOrdinal;
            inputSet[sourceEventCount].transactionOrdinal = sourceIndex;
            inputSet[sourceEventCount].subeventPhase = 50;
            inputSet[sourceEventCount].payload =
                eventIndex - sourceEventBase;
            inputSet[sourceEventCount].authoredFadeOutCandidate =
                sourceFadeActive;
            inputSet[sourceEventCount].armToken = arm;
            ++sourceEventCount;
        }
        auto& runtime = row.QueueRuntimeViews().queueSourceRuntimePrograms[sourceIndex];
        runtime = {};
        runtime.generation = row.rootInstance;
        runtime.payloads =
            row.QueueRuntimeViews().queueSourcePayloads.data() + sourceEventBase;
        runtime.payloadCount = sourceEventCount;
        auto& schedule = row.QueueRuntimeViews().queueSourceSchedules[sourceIndex];
        schedule = {};
        schedule.ownerInstance = row.rootInstance;
        schedule.ownerInstanceScheduleEpoch =
            row.ownerEpoch;
        schedule.transactionId = row.ticket;
        schedule.entryAnchorFrame = sourcePhaseFrame;
        schedule.events =
            row.QueueRuntimeViews().queueSourceEvents.data() + sourceEventBase;
        schedule.eventCount = sourceEventCount;
        schedule.runtimeProgram = {row.rootInstance, &runtime};
        schedule.armToken = arm;
        auto& transaction = transactions[requestIndex];
        transaction.transactionId = requestIndex + 1u;
        transaction.transportEpoch = engine.timelinePool.Epoch();
        transaction.ownerInstanceHandle = row.rootInstance;
        transaction.ownerInstanceScheduleEpoch =
            row.ownerEpoch;
        transaction.program = schedule.runtimeProgram;
        transaction.armToken = arm;
        transaction.events = inputSet.data();
        transaction.eventCount = sourceEventCount;
    }
    row.QueueRuntimeViews().queueSourceRuntimeProgram = {};
    row.QueueRuntimeViews().queueSourceRuntimeProgram.generation = row.rootInstance;
    row.QueueRuntimeViews().queueSourceRuntimeProgram.payloads =
        row.QueueRuntimeViews().queueSourcePayloads.data();
    row.QueueRuntimeViews().queueSourceRuntimeProgram.payloadCount = sourceEventTotal;
    row.QueueFiling().queueSourceSchedule = {};
    row.QueueFiling().queueSourceSchedule.ownerInstance = row.rootInstance;
    row.QueueFiling().queueSourceSchedule.ownerInstanceScheduleEpoch =
        row.ownerEpoch;
    row.QueueFiling().queueSourceSchedule.transactionId = row.ticket;
    row.QueueFiling().queueSourceSchedule.entryAnchorFrame = sourcePhaseFrame;
    row.QueueFiling().queueSourceSchedule.events = row.QueueRuntimeViews().queueSourceEvents.data();
    row.QueueFiling().queueSourceSchedule.eventCount = sourceEventTotal;
    row.QueueFiling().queueSourceSchedule.runtimeProgram = {
        row.rootInstance, &row.QueueRuntimeViews().queueSourceRuntimeProgram};
    row.QueueFiling().queueSourceSchedule.armToken = row.QueuePayload().queueSourceArm;

    for (std::uint32_t index = 0; index < leafCount + sourceControlCount; ++index) {
        auto& schedule = index < leafCount
            ? successorScheduleStorage[index]
            : row.QueueRuntimeViews().queueSourceSchedules[index - leafCount];
        const auto* frozen = FreezeQueueProgram(engine, bank, schedule);
        if (frozen == nullptr) {
            (void)entry.ReleasePrefix(scratch);
            return false;
        }
        transactions[index].program = frozen->runtimeProgram;
    }
    if (!FreezeQueueAggregate(bank, successorSchedule, 0, leafCount) ||
        (sourceControlCount != 0 && !FreezeQueueAggregate(bank, row.QueueFiling().queueSourceSchedule,
            leafCount, sourceControlCount)) ||
        !BindQueueSuccessorPrograms(row.QueueFiling(), bank, 0, leafCount) ||
        !BindScheduledQueueChildPrograms(engine, *scratch, bank, 0, leafCount, successorEntryFrame, false, 0)) {
        (void)entry.ReleasePrefix(scratch);
        return false;
    }
    const std::array<std::uint64_t, 3> privateGroupFrames = {
        row.queueFirstContinuationLane ? row.startFrame :
            naturalEndPrelude ? sourcePhaseFrame : row.QueuePayload().queueCompletionFrame,
        row.queueFirstContinuationLane && naturalEndPrelude ? sourcePhaseFrame :
            naturalEndPrelude ? row.QueuePayload().queueCompletionFrame : successorEntryFrame,
        successorEntryFrame};
    if (row.queueTimingPending) {
        const auto credit = ReserveQueueUnplacedCredit(
                engine, row, &bank, leafCount + sourceControlCount,
                privateGroupFrames.data(), row.queueFirstContinuationLane ? 1u + sliceCount : sliceCount);
        if (credit != QueueUnplacedCreditStatus::Reserved) {
            entry.Result() = credit == QueueUnplacedCreditStatus::Capacity
                ? VN_BACKPRESSURE : VN_DEVICE_ERROR;
            (void)entry.ReleasePrefix(scratch);
            return false;
        }
    } else if (engine.timelinePool.PrepareTransactionBatch(
                   transactions.data(), leafCount + sourceControlCount,
                   engine.timelinePool.PublishCutoffFrame(),
                   &scratch->queueTransactions) !=
               harken::ReserveRefusal::None) {
        (void)entry.ReleasePrefix(scratch);
        return false;
    }

    harken::ScheduleGroupSliceInput group{};
    group.executeFrame = naturalEndPrelude
        ? sourcePhaseFrame : row.QueuePayload().queueCompletionFrame;
    group.decision = transitionDecision;
    group.members = row.QueueFiling().queueTransitionGroupArms.data();
    group.memberCount = static_cast<std::uint16_t>(
        row.QueueFiling().queueTransitionGroupArmCount);
    group.sourceControlCount =
        static_cast<std::uint16_t>(sourceControlCount);
    if (!row.queueTimingPending &&
        engine.timelinePool.PrepareScheduleGroupSlice(
            group, engine.timelineArms,
            &scratch->queueGroupSlices[0]) !=
            harken::ScheduleGroupReserveStatus::Committed) {
        (void)entry.ReleasePrefix(scratch);
        return false;
    }
    scratch->queueGroupSliceCount = row.queueTimingPending ? 0 : 1;
    if (sliceCount == 2) {
        harken::ScheduleGroupSliceInput second = group;
        second.executeFrame = naturalEndPrelude
            ? row.QueuePayload().queueCompletionFrame : successorEntryFrame;
        second.sliceIndex = 1;
        if (!row.queueTimingPending &&
            engine.timelinePool.PrepareScheduleGroupSlice(
                second, engine.timelineArms,
                &scratch->queueGroupSlices[1]) !=
            harken::ScheduleGroupReserveStatus::Committed) {
            (void)entry.ReleasePrefix(scratch);
            return false;
        }
        scratch->queueGroupSliceCount = row.queueTimingPending ? 0 : 2;
    }

    std::uint32_t page = 0;
    const harken::HorizonPageHeader* header = nullptr;
    if (!row.queueTimingPending &&
        (!engine.timelinePool.PageForFrame(
             row.QueuePayload().queueCompletionFrame, &page) ||
         page == UINT32_MAX ||
         (header = engine.timelinePool.Page(page)) == nullptr ||
         header->pageGeneration == 0 ||
         header->pageGeneration > UINT32_MAX)) {
        (void)entry.ReleasePrefix(scratch);
        return false;
    }
    harken::ConditionalQueuePrepareRequest conditional{};
    conditional.expectedCurrentVersion = current.version;
    conditional.rootDecision = QueuePreparationDecision(*scratch);
    conditional.expectedCurrentOccurrence =
        scratch->queueCurrentOccurrence;
    conditional.successorOccurrence =
        scratch->queueSuccessorOccurrence;
    AttachQueueCurrentCompletion(
        row,
        row.QueuePayload().queueCurrentCompletion,
        scratch->queueCurrentCompositeOwner.Valid()
            ? harken::CompletionOwnerRef::Composite(
                  scratch->queueCurrentCompositeOwner, 1)
            : scratch->queueCurrentOwner,
        conditional);
    conditional.next = next;
    AttachQueueProjection(engine, conditional);
    if (!entry.PrepareConditional(*scratch, row, conditional)) {
        (void)entry.ReleasePrefix(scratch);
        return false;
    }
    row.QueueNextState() = next;
    if (!row.queueTimingPending)
        row.QueuePayload().queuePreparedPages = {
            page + 1u,
            static_cast<std::uint32_t>(header->pageGeneration)};
    row.QueueFiling().queueTransitionEndFrame = transitionEndFrame;
    scratch->queueHasContinuation = false;
    return true;
}

bool PrepareQueueSameKeyContinuation(
    QueuePreparationEntry& entry,
    harken::EngineActionPlayScratch* scratch,
    const harken::EffectiveQueueState& current,
    const harken::EffectiveQueueState& next,
    bool successorHasContinuation,
    harken::EnginePlayableServiceRow& row) noexcept {
    if (scratch == nullptr || scratch->row == nullptr ||
        entry.EnginePtr() == nullptr || !QueuePreparationDecision(*scratch).Valid() ||
        !scratch->queueCurrentOccurrencePrepared) {
        return false;
    }
    harken::Engine& engine = *entry.EnginePtr();
    if (!entry.PrepareDecision(*scratch, row, 1))
        return false;
    row.queueFirstContinuationLane = row.queueTimingPending &&
        harken::IsBoundKnownCompletionPredicate(row.QueuePayload().queueCurrentCompletion) &&
        row.QueuePayload().queueCompletionFrame > row.startFrame;
    if (successorHasContinuation) {
        harken::DecisionReserveRequest decision{};
        decision.world = (scratch->packLeaseOwned || scratch->packLeaseBorrowed)
                             ? scratch->packLease.compositeGeneration
                             : engine.variables.CurrentPlayableWorld().generation;
        decision.transport = engine.timelinePool.Epoch();
        decision.expectedContinuationGeneration =
            row.ownerEpoch;
        decision.sliceCount = 1;
        if (!engine.PrepareOriginalQueueDecisionReservation(
                decision, &scratch->queueSuccessorDecision)) {
            (void)entry.ReleasePrefix(scratch);
            return false;
        }
        row.queueSuccessorDecision =
            scratch->queueSuccessorDecision.Token();
    }
    const auto conditionalDecision = row.queueFirstContinuationLane
        ? QueuePreparationDecision(*scratch)
        : QueueInitialGroupDecision(*scratch, row);
    if (!engine.armGroups.Prepare(
            conditionalDecision, nullptr, 0,
            &scratch->queueArmGroup)) {
        (void)entry.ReleasePrefix(scratch);
        return false;
    }
    scratch->queueArmGroupPrepared = true;
    if (row.queueFirstContinuationLane) {
        if (!engine.armGroups.Prepare(
                row.initialQueueEntryDecision, nullptr, 0,
                &scratch->queueInitialLaneArmGroup)) {
            (void)entry.ReleasePrefix(scratch);
            return false;
        }
        scratch->queueInitialLaneArmGroupPrepared = true;
        row.QueuePayload().queueInitialLaneArmGroup = scratch->queueInitialLaneArmGroup;
    }

    harken::ScheduleGroupSliceInput group{};
    group.executeFrame = row.QueuePayload().queueCompletionFrame;
    group.decision = conditionalDecision;
    if (row.queueTimingPending) {
        const std::array<std::uint64_t, 2> privateGroupFrames{
            row.queueFirstContinuationLane ? row.startFrame
                                           : row.QueuePayload().queueCompletionFrame,
            row.QueuePayload().queueCompletionFrame};
        const auto credit = ReserveQueueUnplacedCredit(
                engine, row, nullptr, 0, privateGroupFrames.data(),
                row.queueFirstContinuationLane ? 2u : 1u);
        if (credit != QueueUnplacedCreditStatus::Reserved) {
            entry.Result() = credit == QueueUnplacedCreditStatus::Capacity
                ? VN_BACKPRESSURE : VN_DEVICE_ERROR;
            (void)entry.ReleasePrefix(scratch);
            return false;
        }
    } else if (engine.timelinePool.PrepareScheduleGroupSlice(
            group, engine.timelineArms,
            &scratch->queueGroupSlices[0]) !=
        harken::ScheduleGroupReserveStatus::Committed) {
        (void)entry.ReleasePrefix(scratch);
        return false;
    }
    scratch->queueGroupSliceCount = row.queueTimingPending ? 0 : 1;

    std::uint32_t page = 0;
    const harken::HorizonPageHeader* header = nullptr;
    if (!row.queueTimingPending &&
        (!engine.timelinePool.PageForFrame(
             row.QueuePayload().queueCompletionFrame, &page) ||
         page == UINT32_MAX ||
         (header = engine.timelinePool.Page(page)) == nullptr ||
         header->pageGeneration == 0 ||
         header->pageGeneration > UINT32_MAX)) {
        (void)entry.ReleasePrefix(scratch);
        return false;
    }

    harken::ConditionalQueuePrepareRequest conditional{};
    conditional.expectedCurrentVersion = current.version;
    conditional.rootDecision = QueuePreparationDecision(*scratch);
    conditional.expectedCurrentOccurrence =
        scratch->queueCurrentOccurrence;
    conditional.successorOccurrence =
        scratch->queueCurrentOccurrence;
    AttachQueueCurrentCompletion(
        row,
        row.QueuePayload().queueCurrentCompletion,
        scratch->queueCurrentCompositeOwner.Valid()
            ? harken::CompletionOwnerRef::Composite(
                  scratch->queueCurrentCompositeOwner, 1)
            : scratch->queueCurrentOwner,
        conditional);
    conditional.next = next;
    AttachQueueProjection(engine, conditional);
    if (!entry.PrepareConditional(*scratch, row, conditional)) {
        (void)entry.ReleasePrefix(scratch);
        return false;
    }

    row.QueueNextState() = next;
    if (!row.queueTimingPending)
        row.QueuePayload().queuePreparedPages = {
            page + 1u,
            static_cast<std::uint32_t>(header->pageGeneration)};
    row.QueueFiling().queueSameProgramKey = true;
    row.QueueFiling().queueArmGroup = scratch->queueArmGroup;
    scratch->queueHasContinuation = false;
    return true;
}

bool ResolveImmediateQueueDirectSoundLeaf(
    harken::Engine& engine,
    const harken::EngineActionPlayScratch& scratch,
    const harken::EnginePlayableServiceRow& row,
    const harken::PlayableWorldViewV1& world,
    const harken::ContainerChildProgramViewV2& selected,
    bool actualChild,
    MaterializedScheduleLeaf& leaf) noexcept {
    const bool packQueue = scratch.packLeaseOwned || scratch.packLeaseBorrowed;
    const auto prefix = actualChild && row.selectionCount != 0 ? row.selectionCount - 1u : 0u;
    if (prefix >= leaf.selectedOrdinals.size()) return false;
    for (std::uint32_t index = 0; index < prefix; ++index)
        leaf.selectedOrdinals[index] = row.selectionPath[index].childOrdinal;
    leaf.selectedOrdinals[prefix] = selected.stableChildOrdinal;
    leaf.selectionCount = prefix + 1u;
    const auto cutStatus = packQueue
        ? engine.playablePropertyCutScratch.Resolve(scratch.packPlaybackView, row.root,
            leaf.selectedOrdinals.data(), leaf.selectionCount)
        : engine.playablePropertyCutScratch.Resolve(world, row.root,
            leaf.selectedOrdinals.data(), leaf.selectionCount);
    if (cutStatus != harken::ResolvedPlayablePropertyCutStatusV1::Ok) return false;
    leaf.leaf = engine.playablePropertyCutScratch.View().leaf;
    leaf.stableLeafOrdinal = selected.stableChildOrdinal;
    return true;
}

bool ResolveImmediateQueueDirectSoundTarget(
    harken::Engine& engine, const harken::EngineActionPlayScratch& scratch,
    const harken::EnginePlayableServiceRow& row, const harken::PlayableWorldViewV1& world,
    const harken::ContainerChildProgramViewV2& selected, bool actualChild,
    PreparedScheduleLeafStart& leaf) noexcept {
    MaterializedScheduleLeaf materialized{};
    if (!ResolveImmediateQueueDirectSoundLeaf(engine, scratch, row, world, selected,
            actualChild, materialized)) return false;
    const auto& cut = engine.playablePropertyCutScratch.View();
    const bool packQueue = scratch.packLeaseOwned || scratch.packLeaseBorrowed;
    if (BuildTimelineVoiceInstallFromCut(engine, cut, &leaf.voice,
            packQueue ? &scratch.packLease : nullptr) != harken::PlayableStartStatus::Accepted) return false;
    leaf.leaf = materialized.leaf;
    leaf.occurrenceOrdinal = selected.stableChildOrdinal;
    return true;
}

bool SameC1PreparedOccurrence(harken::OccurrenceToken a,
                             harken::OccurrenceToken b) noexcept {
    return a.slot == b.slot && a.generation == b.generation;
}

bool SameC1PreparedComposite(harken::CompositeCompletionOwnerToken a,
                            harken::CompositeCompletionOwnerToken b) noexcept {
    return a.slot == b.slot && a.generation == b.generation;
}

bool SameC1PreparedArm(harken::TimelineArmToken a,
                      harken::TimelineArmToken b) noexcept {
    return a.slot == b.slot && a.generation == b.generation &&
        a.renderSlot == b.renderSlot && a.renderGeneration == b.renderGeneration;
}

bool SameC1PreparedCompletionFacts(const harken::KnownCompletionPredicateV1& a,
                                   const harken::KnownCompletionPredicateV1& b) noexcept {
    return SameC1PreparedOccurrence(a.occurrence, b.occurrence) &&
        a.renderGeneration == b.renderGeneration &&
        a.absoluteLogicalStartFrame == b.absoluteLogicalStartFrame &&
        a.absoluteLogicalCompleteFrame == b.absoluteLogicalCompleteFrame &&
        a.totalLogicalOutputFrames == b.totalLogicalOutputFrames &&
        a.progressBaselineOutputFrames == b.progressBaselineOutputFrames &&
        a.progressBaselineRevision == b.progressBaselineRevision &&
        a.playbackFactsRevision == b.playbackFactsRevision &&
        a.progressBaselineCompletedThroughBlockSequence ==
            b.progressBaselineCompletedThroughBlockSequence &&
        harken::SamePlayableProgramKey(a.program, b.program);
}

// Both branches retain the actual issuer. A child borrows its parent's actual
// current context; a numeric service, token, or copied predicate cannot replace it.
bool ValidatePreparedQueueCurrentCompositeCore(
    harken::Engine& engine, VnActionFiringHandle root, std::uint64_t entryFrame,
    const harken::EngineActionPlayScratch& scratch,
    const harken::EnginePlayableServiceRow& row,
    bool* outSameOnset) noexcept {
    if (outSameOnset == nullptr ||
        !row.queueTimingPending || !row.QueuePayload().queueCurrentCompositeOwner.Valid() ||
        !row.BelongsToImmediateCohort(root) ||
        row.queueInitialCohortEntryFrame != entryFrame) return false;
    if (engine.ResolvePlayableService(row.identity, row.ownerInstance, row.ownerEpoch) != &row ||
        !engine.playablePartitions.Owns(row.partition, row.identity) ||
        !scratch.queueCurrentOccurrencePrepared ||
        !SameC1PreparedOccurrence(scratch.queueCurrentOccurrence, row.QueuePayload().queueCurrentOccurrence) ||
        !SameC1PreparedComposite(scratch.queueCurrentCompositeOwner, row.QueuePayload().queueCurrentCompositeOwner))
        return false;

    const harken::EngineActionPlayScratch* issuer = &scratch;
    const harken::EngineFrontierQueueCurrentOwnerContext* borrowed = nullptr;
    if (scratch.queueFutureExecution) {
        auto* parent = FindFrontierAttempt(engine, scratch.queueFutureParent);
        if (parent == nullptr || parent->row == nullptr || !parent->row->InvocationValid() ||
            parent->row->invocation != row.invocation ||
            parent->row->invocationGeneration != row.invocationGeneration ||
            !parent->row->pendingImmediateEntry || scratch.row != &row ||
            engine.ResolvePlayableService(scratch.continuationService) != &row ||
            scratch.continuationPartition.slot != row.partition.slot ||
            scratch.continuationPartition.generation != row.partition.generation ||
            parent->frontierQueueCount > parent->storage.frontierQueues.size() ||
            parent->queueFutureAttemptCount > parent->storage.queueFutureAttempts.size() ||
            parent->queueFutureAttemptCount > parent->storage.queueFutureOwners.size()) return false;
        const harken::EngineFrontierQueueOwnerContext* queue = nullptr;
        for (std::uint32_t index = 0; index < parent->frontierQueueCount; ++index) {
            const auto& candidate = parent->storage.frontierQueues[index];
            if (&candidate.prepared != scratch.queueFuturePreparedQueue) continue;
            if (queue != nullptr || candidate.engine != &engine ||
                engine.ResolvePlayableService(candidate.service) != &row ||
                !candidate.prepared.Valid() ||
                candidate.prepared.Token().slot != row.queueInstance.slot ||
                candidate.prepared.Token().generation != row.queueInstance.generation) return false;
            queue = &candidate;
        }
        if (queue == nullptr) return false;
        std::uint32_t links = 0;
        for (std::uint32_t index = 0; index < parent->queueFutureAttemptCount; ++index) {
            const auto token = parent->storage.queueFutureAttempts[index];
            if (FindFrontierAttempt(engine, token) != &scratch) continue;
            const auto& owner = parent->storage.queueFutureOwners[index];
            if (owner.engine != &engine || owner.committed ||
                owner.parent.slot != scratch.queueFutureParent.slot ||
                owner.parent.generation != scratch.queueFutureParent.generation ||
                owner.child.slot != token.slot || owner.child.generation != token.generation)
                return false;
            ++links;
        }
        if (links != 1) return false;
        const auto& current = queue->current;
        if (current.engine != &engine || engine.ResolvePlayableService(current.service) != &row ||
            !current.occurrencePrepared || !current.compositePrepared ||
            !current.decision.Valid() || current.decisionCommitted ||
            current.decision.Token().slot != scratch.queueFutureCurrentDecision.slot ||
            current.decision.Token().generation != scratch.queueFutureCurrentDecision.generation ||
            current.decision.Token().slot != row.QueueFiling().queueDecision.slot ||
            current.decision.Token().generation != row.QueueFiling().queueDecision.generation ||
            !SameC1PreparedOccurrence(current.occurrence, row.QueuePayload().queueCurrentOccurrence) ||
            !SameC1PreparedComposite(current.composite, row.QueuePayload().queueCurrentCompositeOwner)) return false;
        issuer = parent;
        borrowed = &current;
    } else {
        if (scratch.row != &row || !scratch.queueCurrentCompositeOwnerPrepared ||
            !scratch.instance.Valid() || scratch.instance.Handle() != row.ownerInstance ||
            scratch.instance.ScheduleEpoch() != row.ownerEpoch || !scratch.queueInstance.Valid() ||
            scratch.queueInstance.Token().slot != row.queueInstance.slot ||
            scratch.queueInstance.Token().generation != row.queueInstance.generation) return false;
    }

    if (issuer->row == nullptr || issuer->voiceStartCount > issuer->voiceStarts.size() ||
        !issuer->row->InvocationValid() ||
        issuer->row->invocation != row.invocation ||
        issuer->row->invocationGeneration != row.invocationGeneration) return false;
    harken::CompositeCompletionOwnerInfo info{};
    const auto token = row.QueuePayload().queueCurrentCompositeOwner;
    if (!engine.compositeCompletionOwners.CapturePrepared(token, &info) ||
        !SameC1PreparedOccurrence(info.composedOccurrence, row.QueuePayload().queueCurrentOccurrence) ||
        info.aggregateRevision != 1u || info.leafCount == 0 ||
        info.leafCount > harken::kMaxKnownScheduleLeaves ||
        info.leafCount != row.QueuePayload().queueCurrentScheduleLeafCount) return false;
    if (borrowed != nullptr) {
        if (info.leafCount != borrowed->leafCount ||
            info.leafCount != borrowed->mutationCount) return false;
    } else if (info.leafCount != scratch.queueCurrentLeafOccurrenceCount ||
               info.leafCount != scratch.queueCompletionMutationCount ||
               info.leafCount != scratch.voiceStartCount) return false;
    const auto* composedKey = engine.timelineOccurrences.KeyOf(info.composedOccurrence);
    if (composedKey == nullptr || composedKey->arrangingInstance != row.ownerInstance) return false;

    const auto bases = StorageBasesForRow(engine, row);
    if (row.QueuePayload().queueCurrentScheduleBase != bases.member) return false;
    const auto fits = [](std::size_t base, std::size_t count, std::size_t capacity) noexcept {
        return base <= capacity && count <= capacity - base;
    };
    if (!fits(bases.member, info.leafCount, engine.PlayableMemberCount()) ||
        !fits(bases.endpoint, info.leafCount, engine.PlayableEndpointCount()) ||
        !fits(bases.paired, info.leafCount, engine.PlayablePairedCount()) ||
        !fits(bases.paired, info.leafCount, engine.PlayablePairedCount())) return false;

    bool sameOnset = true;
    std::uint64_t originalAuthoredBase = 0;
    std::uint64_t last = 0;
    for (std::uint32_t index = 0; index < info.leafCount; ++index) {
        const auto occurrence = borrowed != nullptr ? borrowed->leafOccurrences[index]
                                                    : scratch.queueCurrentLeafOccurrences[index];
        const bool occurrencePrepared = borrowed != nullptr ? borrowed->leafPrepared[index]
                                                            : scratch.queueCurrentLeafOccurrencesPrepared[index];
        const auto* original = borrowed != nullptr ? borrowed->voices[index]
                                                   : &scratch.voiceStarts[index];
        std::uint32_t sourceMatches = 0;
        // Compare addresses before dereferencing a borrowed original Start.
        for (std::uint32_t source = 0; source < issuer->voiceStartCount; ++source)
            sourceMatches += original == &issuer->voiceStarts[source];
        if (!occurrencePrepared || sourceMatches != 1 || original == nullptr) return false;
        const auto& start = *original;
        harken::KnownScheduleLeafV1 leaf{};
        if (!engine.compositeCompletionOwners.CapturePreparedLeaf(token, index, &leaf) ||
            !SameC1PreparedOccurrence(leaf.occurrence, occurrence) ||
            !SameC1PreparedOccurrence(leaf.predicate.occurrence, occurrence) ||
            !harken::IsBoundKnownCompletionPredicate(leaf.predicate) ||
            !harken::SameCompletionOwner(leaf.predicate.owner,
                harken::CompletionOwnerRef::Composite(token, leaf.predicate.playbackFactsRevision)) ||
            !start.prepared || !start.voiceOwnershipHeld || !start.ledgerOwnershipHeld ||
            !start.armOwnershipHeld || !start.completionProgressBound ||
            start.completionPredictability != harken::CompletionPredictability::KnownFinite ||
            !SameC1PreparedOccurrence(start.progressOccurrence, occurrence) ||
            !SameC1PreparedOccurrence(start.voicePreparation.completionOccurrence, occurrence) ||
            start.renderHandle == 0 || !start.arm.Valid() ||
            !SameC1PreparedArm(start.armPreparation.arm, start.arm) ||
            start.arm.renderGeneration != leaf.renderGeneration ||
            static_cast<std::uint32_t>(start.renderHandle >> 32) != leaf.renderGeneration ||
            start.voicePreparation.completionRenderGeneration != leaf.renderGeneration ||
            start.voicePreparation.playbackFactsRevision != leaf.predicate.playbackFactsRevision ||
            leaf.predicate.renderGeneration != leaf.renderGeneration ||
            leaf.absoluteLeafStartFrame != leaf.predicate.absoluteLogicalStartFrame ||
            !SameC1PreparedCompletionFacts(start.completionPredicate, leaf.predicate)) return false;
        const auto member = bases.member + index;
        const auto& physical = engine.ReadPlayableMember(member).completion;
        const auto& stored = engine.ReadPlayableMember(member).nativeCompletion;
        if (engine.ReadPlayableMember(member).render != start.renderHandle ||
            !SameC1PreparedArm(engine.ReadPlayableMember(member).arm, start.arm) ||
            engine.ReadPlayableMember(member).startFrame != leaf.absoluteLeafStartFrame ||
            physical.source.slot != start.sourceTerminal.slot ||
            physical.source.generation != start.sourceTerminal.generation ||
            physical.leafInstance != start.armPreparation.programGeneration ||
            physical.leafInstance == 0 || physical.leafEpoch == 0 ||
            !SameC1PreparedOccurrence(engine.ReadPlayableMember(member).occurrence, occurrence) ||
            !SameC1PreparedCompletionFacts(stored, leaf.predicate) ||
            !harken::SameCompletionOwner(stored.owner, leaf.predicate.owner) ||
            engine.ReadPlayableMember(member).postSourceTailFrames != start.postSourceTailFrames)
            return false;
        auto* progress = engine.timelineOccurrences.CompletionProgressOf(occurrence);
        harken::CompletionProgressSnapshot actual{};
        harken::CompletionMutationBinding mutation{};
        if (progress == nullptr || start.voicePreparation.completionProgress != progress ||
            !harken::CaptureCompletionProgressExact(*progress, occurrence, leaf.renderGeneration, &actual) ||
            actual.playbackFactsRevision != leaf.predicate.playbackFactsRevision ||
            !engine.ledger.CaptureCompletionMutationForSlot(start.ledgerSlot, &mutation) ||
            !harken::SameCompletionMutationBinding(mutation, {occurrence, leaf.predicate.owner})) return false;
        if (leaf.authoredOffset.domain != harken::AuthoredTimeDomainV1::SourceFrames ||
            leaf.authoredOffset.denominator != 1 || leaf.authoredOffset.numerator < 0 ||
            static_cast<std::uint64_t>(leaf.authoredOffset.numerator) >
                leaf.absoluteLeafStartFrame) return false;
        const auto authoredBase = leaf.absoluteLeafStartFrame -
            static_cast<std::uint64_t>(leaf.authoredOffset.numerator);
        if (index == 0) originalAuthoredBase = authoredBase;
        else if (originalAuthoredBase != authoredBase) return false;
        if (borrowed != nullptr && authoredBase != row.startFrame) return false;
        sameOnset = sameOnset && leaf.absoluteLeafStartFrame == row.startFrame;
        last = std::max(last, leaf.predicate.absoluteLogicalCompleteFrame);
    }
    if (last != info.absoluteLogicalCompleteFrame ||
        row.QueuePayload().queueCompletionFrame != (row.hasZeroWorkCompletion
            ? std::max(last, row.zeroWorkCompletionFrame) : last)) return false;
    *outSameOnset = sameOnset;
    return true;
}

bool ObserveDirectDelayedCurrentBeforeSource(
    const harken::Engine& engine, const PreparedScheduleLeafStart* leaves,
    std::uint32_t count, std::uint64_t base, bool hasZeroWork,
    std::uint64_t zeroWork, std::uint64_t* outComplete) noexcept {
    if (leaves == nullptr || outComplete == nullptr || count == 0u ||
        count > harken::kMaxKnownScheduleLeaves ||
        engine.config.blockFrames == 0u || base % engine.config.blockFrames != 0u ||
        leaves[0].startOffsetFrames != 0u ||
        engine.voices.RenderWorkerCount() != 0u)
        return false;
    bool delayed = false;
    std::uint64_t complete = hasZeroWork ? zeroWork : 0u;
    for (std::uint32_t index = 0; index < count; ++index) {
        const auto& leaf = leaves[index];
        const auto& install = leaf.voice;
        // Other original supported profiles retain their existing factory route.
        if (leaf.startOffsetFrames > UINT64_MAX - base || install.streamed)
            return false;
        const auto media = install.capturedMedia.Valid()
            ? install.capturedMedia : engine.registry.Lookup(install.soundId);
        const LegacyTimelineVoiceInstallProjection projection(install);
        std::uint64_t duration = 0;
        if (projection.Status() != VN_OK || harken::ResolveKnownCompletionDuration(
                CompletionFactsForVoice(engine, projection.Input(), media), &duration) !=
                harken::CompletionPredictability::KnownFinite) return false;
        const auto start = base + leaf.startOffsetFrames;
        if (duration == 0u || duration > UINT64_MAX - start) return false;
        complete = std::max(complete, start + duration);
        delayed = delayed || leaf.startOffsetFrames != 0u;
    }
    if (!delayed || complete <= base || complete >= engine.timelinePool.WindowEndFrame())
        return false;
    *outComplete = complete;
    return true;
}

bool ValidatePreparedInitialQueueCurrentComposite(
    ImmediateActionPlan& plan, const harken::EngineActionPlayScratch& scratch,
    const harken::EnginePlayableServiceRow& row, bool* outSameOnset) noexcept {
    return plan.engine != nullptr && ValidatePreparedQueueCurrentCompositeCore(
        *plan.engine, plan.rootHandle, plan.admittedImmediateFrame, scratch, row, outSameOnset);
}

bool MatchesPreparedDirectDelayedQueueCurrentCore(
    harken::Engine& engine, VnActionFiringHandle root,
    const auto& owners, std::uint32_t ownerCount,
    harken::EngineActionPlayScratch& scratch,
    const harken::EnginePlayableServiceRow& row) noexcept {
    if (ownerCount > owners.size() || scratch.row != &row || scratch.queueFutureExecution ||
        !scratch.instance.Valid() || scratch.instance.Handle() != row.ownerInstance ||
        scratch.instance.ScheduleEpoch() != row.ownerEpoch ||
        !scratch.queueInstance.Valid() ||
        scratch.queueInstance.Token().slot != row.queueInstance.slot ||
        scratch.queueInstance.Token().generation != row.queueInstance.generation ||
        row.QueuePayload().queueInitialCurrentDelayedCount == 0u ||
        row.QueuePayload().queueInitialCurrentMemberLeafCount != row.QueuePayload().queueCurrentScheduleLeafCount ||
        row.QueuePayload().queueInitialCurrentMemberLeafCount != scratch.voiceStartCount ||
        row.QueuePayload().queueInitialCurrentMemberLeafCount > harken::kMaxKnownScheduleLeaves)
        return false;
    std::uint32_t ownerMatches = 0u;
    for (std::uint32_t index = 0;
         index < ownerCount; ++index) {
        const auto& owner = owners[index];
        if (owner.borrowedCurrent != nullptr || !owner.reservation.Valid() ||
            owner.root != root || owner.service != row.identity ||
            owner.owner != row.ownerInstance || owner.ownerEpoch != row.ownerEpoch ||
            owner.invocationGeneration != row.invocationGeneration ||
            owner.reservation.Token().slot != row.initialQueueEntryDecision.slot ||
            owner.reservation.Token().generation != row.initialQueueEntryDecision.generation)
            continue;
        harken::DecisionReserveRequest request{};
        request.world = row.Invocation().worldGeneration;
        request.transport = engine.timelinePool.Epoch();
        request.expectedContinuationGeneration = row.invocationGeneration;
        request.sliceCount = 1u;
        if (!engine.decisions.MatchesOpenReservation(owner.reservation.Token(), request))
            return false;
        ++ownerMatches;
    }
    if (ownerMatches != 1u) return false;
    std::uint16_t delayed = 0u;
    for (std::uint32_t leaf = 0; leaf < row.QueuePayload().queueInitialCurrentMemberLeafCount; ++leaf) {
        const auto& start = scratch.voiceStarts[leaf];
        const auto member = row.QueuePayload().queueInitialCurrentMemberIndices[leaf];
        if (member == UINT16_MAX) {
            if (start.armPreparation.parentGroup.Valid() ||
                start.completionPredicate.absoluteLogicalStartFrame != row.startFrame)
                return false;
            continue;
        }
        if (member != delayed || member >= row.QueuePayload().queueInitialCurrentDelayedCount ||
            start.armPreparation.parentGroup.decision.slot != row.initialQueueEntryDecision.slot ||
            start.armPreparation.parentGroup.decision.generation != row.initialQueueEntryDecision.generation ||
            start.armPreparation.memberIndex != member ||
            !SameC1PreparedArm(start.arm, row.QueuePayload().queueInitialCurrentDelayedArms[member]) ||
            start.completionPredicate.absoluteLogicalStartFrame <= row.startFrame ||
            start.completionPredicate.absoluteLogicalCompleteFrame >=
                engine.timelinePool.WindowEndFrame())
            return false;
        ++delayed;
    }
    return delayed == row.QueuePayload().queueInitialCurrentDelayedCount;
}

bool MatchesPreparedDirectDelayedCurrentMembers(
    ImmediateActionPlan& plan, harken::EngineActionPlayScratch& scratch,
    const harken::EnginePlayableServiceRow& row) noexcept {
    if (plan.engine == nullptr) return false;
    const auto& engine = *plan.engine;
    return MatchesPreparedDirectDelayedQueueCurrentCore(*plan.engine, plan.rootHandle,
        engine.initialQueueEntryDecisionOwnersScratch, engine.initialQueueEntryDecisionOwnerCount,
        scratch, row);
}

harken::EngineFrontierQueueOwnerContext* QueuePreparationEntry::ReplacementQueue(
    const harken::EngineActionPlayScratch& scratch, const harken::EnginePlayableServiceRow& row) noexcept {
    if (replacement_ == nullptr || replacementAttempt_ == nullptr || replacementEngine_ == nullptr ||
        replacement_->frontierQueueCount > replacement_->storage.frontierQueues.size() ||
        replacement_->queueFutureAttemptCount > replacement_->storage.queueFutureAttempts.size() ||
        replacement_->queueFutureAttemptCount > replacement_->storage.queueFutureOwners.size() ||
        !scratch.queueFutureExecution || scratch.row != &row ||
        FindFrontierAttempt(*replacementEngine_, scratch.queueFutureParent) != replacement_ ||
        replacementEngine_->ResolvePlayableService(scratch.continuationService) != &row ||
        scratch.continuationPartition.slot != row.partition.slot ||
        scratch.continuationPartition.generation != row.partition.generation) return nullptr;
    harken::EngineFrontierQueueOwnerContext* found = nullptr;
    for (std::uint32_t index = 0; index < replacement_->frontierQueueCount; ++index) {
        auto& queue = replacement_->storage.frontierQueues[index];
        if (&queue.prepared != scratch.queueFuturePreparedQueue) continue;
        if (found != nullptr || replacementEngine_->ResolvePlayableService(queue.service) != &row ||
            !replacementEngine_->MatchesPendingVariableReplacementQueueIssuer(
                *replacement_, queue, RootHandle(), replacementAttempt_->generation)) return nullptr;
        found = &queue;
    }
    std::uint32_t links = 0;
    for (std::uint32_t index = 0; index < replacement_->queueFutureAttemptCount; ++index) {
        const auto token = replacement_->storage.queueFutureAttempts[index];
        const auto& owner = replacement_->storage.queueFutureOwners[index];
        if (FindFrontierAttempt(*replacementEngine_, token) != &scratch) continue;
        if (owner.engine != replacementEngine_ || owner.committed ||
            owner.parent.slot != scratch.queueFutureParent.slot ||
            owner.parent.generation != scratch.queueFutureParent.generation ||
            owner.child.slot != token.slot || owner.child.generation != token.generation) return nullptr;
        ++links;
    }
    return links == 1 ? found : nullptr;
}

bool QueuePreparationEntry::PrepareDecision(harken::EngineActionPlayScratch& scratch,
    harken::EnginePlayableServiceRow& row, std::uint16_t slices) noexcept {
    if (schedule_ != nullptr) return MatchesSchedule(scratch, row) && !row.queueTimingPending;
    if (initial_ != nullptr) return PrepareInitialQueueEntryDecision(*initial_, scratch, row, slices);
    auto* queue = ReplacementQueue(scratch, row);
    if (queue == nullptr) return false;
    if (!row.queueTimingPending) return true;
    auto& context = queue->entryDecision;
    if (!context.registered || context.engine != replacementEngine_ ||
        FindFrontierAttempt(*replacementEngine_, context.parent) != replacement_ ||
        context.root != RootHandle() || context.attemptGeneration != replacementAttempt_->generation) return false;
    auto count = context.owner.root == 0 ? 0u : 1u;
    return PrepareQueueEntryDecisionCore(*replacementEngine_, RootHandle(), row, slices,
        std::span(&context.owner, 1u), count);
}

bool QueuePreparationEntry::PrepareAncestorWeights(const harken::EngineActionPlayScratch& scratch,
    const harken::EnginePlayableServiceRow& row, VnVoiceHandle render) noexcept {
    if (schedule_ != nullptr) return MatchesSchedule(scratch, row) &&
        PrepareVariableAncestorWeights(*EnginePtr(), row, render, schedule_->privateScheduleOwner);
    if (initial_ != nullptr) return PrepareVariableAncestorWeights(*EnginePtr(), row, render);
    if (ReplacementQueue(scratch, row) == nullptr || replacement_->row == nullptr ||
        replacement_->pendingVariableReplacementTopCount > replacement_->pendingVariableReplacementTops.size() ||
        replacement_->pendingVariableReplacementTopCount > replacement_->variableControlChildCount) return false;
    std::array<harken::VariableWeightControlBinding, harken::kSelectionPathNodeCapacity> bindings{};
    std::uint32_t count = 0, depth = 0;
    bool foundReplacement = false;
    for (auto* branch = &row; branch->parentService.Valid();) {
        if (++depth > harken::kSelectionPathNodeCapacity) return false;
        auto* ancestor = EnginePtr()->ResolvePlayableService(branch->parentService);
        if (ancestor == nullptr) return false;
        harken::WeightSegmentV1 weight{};
        bool hasWeight = false;
        if (ancestor == replacement_->row) {
            if (foundReplacement) return false;
            // The live outer row still holds the old selection until commit.
            const harken::EngineActionPlayScratch::PendingVariableReplacementTop* top = nullptr;
            for (std::uint32_t index = 0; index < replacement_->pendingVariableReplacementTopCount; ++index) {
                const auto& instance = replacement_->variableControlChildren[index];
                if (instance.Handle() != branch->ownerInstance) continue;
                const auto& candidate = replacement_->pendingVariableReplacementTops[index];
                if (top != nullptr || instance.ScheduleEpoch() != branch->ownerEpoch ||
                    candidate.authoredChildOrdinal != branch->parentChildOrdinal) return false;
                top = &candidate;
            }
            if (top == nullptr) return false;
            foundReplacement = true;
            if (top->side == harken::VariableControlSide::Continuous) {
                weight = top->weight;
                hasWeight = true;
            } else if (top->side != harken::VariableControlSide::Discrete) return false;
        } else hasWeight = CaptureVariableBranchWeight(*ancestor, *branch, &weight);
        if (hasWeight) {
            if (count >= bindings.size()) return false;
            bindings[count++] = {{ancestor->ownerInstance, ancestor->ownerEpoch, 1}, weight};
        }
        branch = ancestor;
    }
    return foundReplacement && (count == 0 ||
        EnginePtr()->voices.PrepareVariableWeightControls(render, bindings.data(), count));
}

bool QueuePreparationEntry::ValidateCurrentComposite(const harken::EngineActionPlayScratch& scratch,
    const harken::EnginePlayableServiceRow& row, bool* sameOnset) noexcept {
    if (schedule_ != nullptr) {
        if (!MatchesSchedule(scratch, row) || row.queueTimingPending) return false;
    } else if (initial_ == nullptr && ReplacementQueue(scratch, row) == nullptr) return false;
    return ValidatePreparedQueueCurrentCompositeCore(*EnginePtr(), RootHandle(), EntryFrame(), scratch, row, sameOnset);
}

bool QueuePreparationEntry::MatchesDirectDelayedCurrent(harken::EngineActionPlayScratch& scratch,
    const harken::EnginePlayableServiceRow& row) noexcept {
    if (schedule_ != nullptr) return false;
    if (initial_ != nullptr) return MatchesPreparedDirectDelayedCurrentMembers(*initial_, scratch, row);
    auto* queue = ReplacementQueue(scratch, row);
    return queue != nullptr && MatchesPreparedDirectDelayedQueueCurrentCore(*replacementEngine_, RootHandle(),
        std::span(&queue->entryDecision.owner, 1u), 1u, scratch, row);
}

bool PrepareQueueContinuation(
    QueuePreparationEntry& entry,
    harken::EngineActionPlayScratch* scratch,
    const harken::ContainerProgramViewV3& program,
    const harken::EffectiveQueueState& current,
    const harken::EffectiveQueueState& initialNext,
    harken::EnginePlayableServiceRow* actualQueue,
    PreparedImmediateQueueSuccessorSelection* retainedSelection) noexcept {
    if (scratch == nullptr || scratch->row == nullptr ||
        entry.EnginePtr() == nullptr || !QueuePreparationDecision(*scratch).Valid() ||
        !scratch->queueCurrentOccurrencePrepared) {
        return false;
    }
    harken::Engine& engine = *entry.EnginePtr();
    harken::EnginePlayableServiceRow& row = actualQueue != nullptr ? *actualQueue : *scratch->row;
    const bool actualChild = actualQueue != nullptr;
    if (actualChild) {
        const bool sameInitialCohort = row.queueTimingPending &&
            row.PendingImmediateCohortRoot() != 0 &&
            row.PendingImmediateCohortRoot() == entry.RootHandle() &&
            row.queueInitialCohortEntryFrame == entry.EntryFrame() &&
            row.InvocationValid() && scratch->row->BelongsToImmediateCohort(entry.RootHandle()) &&
            row.invocation == scratch->row->invocation &&
            row.invocationGeneration == scratch->row->invocationGeneration;
        SetQueueTimingPending(engine, row, sameInitialCohort || scratch->row->pendingImmediateEntry);
        if (row.queueTimingPending && !sameInitialCohort)
            row.queueInitialCohortEntryFrame =
                scratch->row->queueInitialCohortEntryFrame;
    }
    if (row.ownerInstance != row.rootInstance || row.ownerEpoch == 0) {
        return false;
    }
    const std::uint64_t arrangingEpoch = row.ownerEpoch;
    if (actualChild && !scratch->queueFutureExecution) return false;
    std::optional<PreparedImmediateQueueSuccessorSelection> localSelection;
    if (retainedSelection == nullptr) {
        localSelection.emplace(engine);
        if (!localSelection->Resolve(engine, scratch, row, program,
                current, initialNext, actualChild, entry.Result(), entry.PrivateScheduleOwner())) return false;
        retainedSelection = &*localSelection;
    }
    if (!retainedSelection->Matches(engine, scratch, row, program,
            current, initialNext)) return false;
    auto& selection = *retainedSelection;
    if (selection.dynamicSchedule || selection.naturalClipEnded ||
        (selection.leafCount == 0 && program.transitionProgramIndex != UINT32_MAX)) {
        // Keep the authored Queue state and its Current owners. The existing
        // deferred path resolves NaturalEnd at the real clip boundary, or
        // prepares the zero-work transition without creating an audio member.
        row.queueSignalOnlyNoOverlap = true;
        row.queueDeferredNeedsFullPreparation = true;
        scratch->queueHasContinuation = false;
        return true;
    }
    const bool packQueue = selection.packQueue;
    const auto& world = selection.world;
    const auto queueWorldGeneration = selection.queueWorldGeneration;
    auto& projection = selection.projection;
    auto& next = selection.next;
    auto& nextState = selection.nextState;
    const auto* selected = selection.selected;
    const bool successorHasContinuation = selection.successorHasContinuation;
    auto& materialized = selection.materialized;
    const auto& leaves = materialized.leaves;
    const auto leafCount = selection.leafCount;
    std::uint64_t successorZeroWorkCompletionFrame = 0;
    if (!ResolveZeroWorkCompletionFrame(
            materialized, row.QueuePayload().queueCompletionFrame,
            &successorZeroWorkCompletionFrame)) {
        return false;
    }
    // A successor may need a new source even when Current is resident.
    // Keep the real current occurrence and let the timeline resolve that
    // future source, as it already does for completions beyond the window.
    bool coldSuccessor = false;
    if (packQueue && harken::detail::ImmediateMediaProbe::For(engine)) {
        for (std::uint32_t i = 0; i < leafCount; ++i) {
            harken::PCMRegistry::PackReference ref;
            if (engine.packs.LookupExactClosureReference(scratch->packLease.resourceClosureToken,
                    leaves[i].leaf.stableId, engine.registry, &ref) != VN_OK) return false;
            std::shared_ptr<const harken::PackMediaRange> pin;
            if (engine.streams.NeedsAsyncOpen(ref.Range(), pin)) {
                coldSuccessor = true;
                break;
            }
        }
    }
    if (coldSuccessor || row.QueuePayload().queueCompletionFrame >=
        engine.timelinePool.WindowEndFrame()) {
        if (!coldSuccessor && !selection.ValidateLeaves()) return false;
        row.queueDeferredNeedsFullPreparation = true;
        row.queueSignalOnlyNoOverlap = true;
        scratch->queueHasContinuation = false;
        return true;
    }
    if (selection.sourceContinuationShape && CanShareQueueSound(program, projection.Previous(), next) &&
        harken::IsBoundKnownCompletionPredicate(
            row.QueuePayload().queueCurrentCompletion)) {
        harken::PlayableProgramKey targetProgram{};
        targetProgram.kind = harken::PlayableKindV1::Sound;
        targetProgram.stableId = leaves[0].leaf.stableId;
        targetProgram.world = queueWorldGeneration;
        targetProgram.runtimeSemanticFingerprint =
            leaves[0].leaf.expectedProgramSemanticFingerprint;
        if (harken::SamePlayableProgramKey(
                row.QueuePayload().queueCurrentCompletion.program, targetProgram) &&
            !harken::QueueSuccessorRestartsCycle(current, next)) {
            if (!selection.ValidateLeaves()) return false;
            return PrepareQueueSameKeyContinuation(
                entry, scratch, current, next,
                successorHasContinuation, row);
        }
    }
    if (!selection.CaptureSources(entry.Result())) return false;
    auto captures = scratch->queueSuccessorVoiceStarts.Captures();
    // A same-program continuation retains Current and has no successor Source.
    // Reserve a child instance only after that continuation has been excluded.
    if (actualChild) {
        const auto nextKind = selected->playable.kind == harken::PlayableKindV1::Container
            ? harken::PlayableKind::Container
            : selected->playable.kind == harken::PlayableKindV1::Track
                ? harken::PlayableKind::Track
                : selected->playable.kind == harken::PlayableKindV1::Segment
                    ? harken::PlayableKind::Segment : harken::PlayableKind::Sound;
        if (!engine.playableInstances.PrepareAcquire(nextKind, row.ownerInstance,
                &scratch->variableControlNestedQueueSuccessor) ||
            !scratch->playableTreeExecutor.AdoptPreparedInstance(engine.playableInstances,
                &scratch->variableControlNestedQueueSuccessor)) return false;
        ObservePreparedContent(engine, scratch->playableTreeExecutor,
            scratch->variableControlNestedQueueSuccessor.Handle(), packQueue
                ? MonitorContentFor(scratch->packPlaybackView, selected->playable)
                : MonitorContentFor(world, selected->playable));
    }
    auto successorInstance = scratch->variableControlNestedQueueSuccessor.Handle();
    auto successorEpoch = scratch->variableControlNestedQueueSuccessor.ScheduleEpoch();
    if (!actualChild) {
        const auto kind = selected->playable.kind == harken::PlayableKindV1::Sound ? harken::PlayableKind::Sound :
            selected->playable.kind == harken::PlayableKindV1::Track ? harken::PlayableKind::Track :
            selected->playable.kind == harken::PlayableKindV1::Segment ? harken::PlayableKind::Segment :
            harken::PlayableKind::Container;
        auto& tree = scratch->playableTreeExecutor;
        if (!tree.PrepareInstance(engine.playableInstances, kind, row.ownerInstance)) return false;
        const auto index = tree.InstanceReservationCount() - 1u;
        successorInstance = tree.PreparedInstanceHandle(index);
        successorEpoch = tree.PreparedInstanceEpoch(index);
        ObservePreparedContent(engine, tree, successorInstance, packQueue
            ? MonitorContentFor(scratch->packPlaybackView, selected->playable)
            : MonitorContentFor(world, selected->playable));
    }
    if (program.transitionProgramIndex != UINT32_MAX) {
        const harken::ContainerChildProgramViewV2* currentChild =
            FindQueueChild(program, projection.Previous().currentChildOrdinal);
        const harken::TransitionRuleViewV1* transitionRule =
            currentChild == nullptr
                ? nullptr
                : packQueue ? ResolveBasicTransitionRule(scratch->packPlaybackView,
                      program, currentChild->playable, selected->playable)
                : ResolveBasicTransitionRule(world, program, currentChild->playable, selected->playable);
        if (transitionRule == nullptr ||
            !PrepareQueueTransitionContinuation(
                entry, scratch, program, world, queueWorldGeneration, packQueue, current, next,
                successorHasContinuation, *selected, materialized,
                *transitionRule, row, successorInstance, successorEpoch)) {
            return false;
        }
        return true;
    }
    if (leafCount != 0 &&
        PreflightScheduleLeafStartsImpl(engine,
            [&](std::uint32_t index) {
                return ScheduleLeafStartBorrow{leaves[index], captures[index].voice};
            }, [&](std::uint32_t index) { return captures[index].voice.Input().effects; },
            leafCount, row.QueuePayload().queueCompletionFrame, 0, false) !=
            harken::PlayableStartStatus::Accepted) {
        return false;
    }

    const PlayableStorageBases bases = StorageBasesForRow(engine, row);
    const std::size_t successorBase = bases.endpoint;
    const std::uint8_t successorPlane =
        row.QueuePayload().queueCurrentProgramPlane == 0 ? 1 : 0;
    if (successorBase > UINT32_MAX ||
        successorBase + leafCount >
            engine.PlayableEndpointCount()) {
        return false;
    }

    if (!entry.PrepareDecision(*scratch, row, 1))
        return false;

    bool knownCurrent = harken::IsBoundKnownCompletionPredicate(row.QueuePayload().queueCurrentCompletion);
    if (row.queueTimingPending && leafCount == 1u &&
        leaves[0].startOffsetFrames == 0 && row.QueuePayload().queueCurrentCompositeOwner.Valid()) {
        bool sameOnset = false;
        if (!entry.ValidateCurrentComposite(*scratch, row, &sameOnset))
            return false;
        const bool matchesOriginalDelayed =
            entry.MatchesDirectDelayedCurrent(*scratch, row);
        if (row.QueuePayload().queueInitialCurrentDelayedCount != 0u && !matchesOriginalDelayed)
            return false;
        knownCurrent = sameOnset || matchesOriginalDelayed;
    }
    if (row.QueuePayload().queueInitialCurrentDelayedCount != 0u && !knownCurrent) return false;
    // Composite membership does not change the conditional Queue admission.
    row.queueFirstContinuationLane = row.queueTimingPending &&
        ((leafCount != 0u && leaves[0].startOffsetFrames == 0) ||
         (leafCount == 0u && materialized.hasZeroWorkCompletion)) && knownCurrent &&
        row.QueuePayload().queueCompletionFrame > row.startFrame;

    const auto* inheritedFade = FindInheritedScheduleTargetFade(engine, row, entry.PrivateScheduleOwner());
    std::array<std::uint32_t, harken::kMaxKnownScheduleLeaves + 1u> eventOffsets{};
    for (std::uint32_t index = 0; index < leafCount; ++index) {
        if (leaves[index].startOffsetFrames > UINT64_MAX - row.QueuePayload().queueCompletionFrame) return false;
        const auto startFrame = row.QueuePayload().queueCompletionFrame + leaves[index].startOffsetFrames;
        const bool fading = inheritedFade != nullptr && startFrame < inheritedFade->envelopeEndFrame;
        if (fading && startFrame < inheritedFade->envelopeStartFrame) return false;
        eventOffsets[index + 1u] = eventOffsets[index] + 1u + static_cast<std::uint32_t>(fading);
    }
    const auto successorEventCount = eventOffsets[leafCount];
    row.QueueFiling().queueSuccessorProgramBank = ReserveQueueProgramBank(engine, {leafCount, successorEventCount});
    if (row.QueueFiling().queueSuccessorProgramBank == nullptr) {
        entry.MarkProgramCapacityRefused();
        entry.Result() = VN_BACKPRESSURE;
        (void)entry.ReleasePrefix(scratch);
        return false;
    }
    auto& bank = *row.QueueFiling().queueSuccessorProgramBank;
    if (!actualChild && leafCount == 0 && materialized.hasZeroWorkCompletion)
        bank.logicalChild = successorInstance;
    auto& successorPayloadStorage = bank.payloads;
    auto& successorEventStorage = bank.events;
    auto& successorRuntimeStorage = bank.runtimes;
    auto& successorScheduleStorage = bank.schedules;
    constexpr std::size_t successorEventBase = 0;

    const bool prepareMember = scratch->queueFutureExecution && actualChild;

    if (successorHasContinuation) {
        harken::DecisionReserveRequest decision{};
        decision.world = queueWorldGeneration;
        decision.transport = engine.timelinePool.Epoch();
        decision.expectedContinuationGeneration =
            row.ownerEpoch;
        decision.sliceCount = 1;
        if (!engine.PrepareOriginalQueueDecisionReservation(
                decision, &scratch->queueSuccessorDecision)) {
            (void)entry.ReleasePrefix(scratch);
            return false;
        }
        row.queueSuccessorDecision =
            scratch->queueSuccessorDecision.Token();
    }

    harken::OccurrenceKey successorKey{};
    successorKey.arrangingInstance = row.rootInstance;
    successorKey.clipId = selected->playable.stableId;
    successorKey.occurrenceOrdinal = selected->stableChildOrdinal;
    if (!engine.PrepareOriginalOccurrence(
            successorKey, &scratch->queueSuccessorOccurrence)) {
        (void)entry.ReleasePrefix(scratch);
        return false;
    }
    scratch->queueSuccessorOccurrencePrepared = true;

    row.QueueFiling().queueSuccessorProgramPlane = successorPlane;
    row.QueueFiling().queueSuccessorScheduleBase =
        static_cast<std::uint32_t>(successorBase);
    row.QueueFiling().queueSuccessorScheduleLeafCount = leafCount > 1 ||
        (row.parentService.Valid() && selected->playable.kind != harken::PlayableKindV1::Sound) ? leafCount : 0;
    std::array<harken::KnownScheduleLeafV1,
               harken::kMaxKnownScheduleLeaves> knownLeaves{};
    std::array<harken::TimelineArmToken,
               harken::kMaxKnownScheduleLeaves> groupMembers{};
    std::array<harken::ScheduledEventInput,
               harken::kMaxKnownScheduleLeaves * 2u> transactionEvents{};
    std::array<harken::TransactionRequest,
               harken::kMaxKnownScheduleLeaves> transactions{};
    std::uint64_t successorEntryFrame = row.QueuePayload().queueCompletionFrame;
    auto leafParent = successorInstance;
    auto leafParentEpoch = successorEpoch;
    auto terminal = selected->playable;
    if (prepareMember && !(packQueue
            ? PrepareScheduledQueueChildPath(engine, *scratch, row,
                scratch->packPlaybackView, nextState.currentChildOrdinal, terminal, leafParent, leafParentEpoch)
            : PrepareScheduledQueueChildPath(engine, *scratch, row,
                world, nextState.currentChildOrdinal, terminal, leafParent, leafParentEpoch))) return false;
    auto& resource = ScheduledQueueResource(engine, *scratch, row);
    for (std::uint32_t index = 0; index < leafCount; ++index) {
        auto* retained = prepareMember ? nullptr : engine.AcquireQueueProgramMember(bank, index);
        if (!prepareMember && retained == nullptr) {
            entry.Result() = VN_BACKPRESSURE;
            (void)entry.ReleasePrefix(scratch);
            return false;
        }
        const auto capturedInput = captures[index].voice.Input();
        if (leaves[index].startOffsetFrames >
            UINT64_MAX - row.QueuePayload().queueCompletionFrame) {
            (void)entry.ReleasePrefix(scratch);
            return false;
        }
        const std::uint64_t startFrame =
            row.QueuePayload().queueCompletionFrame + leaves[index].startOffsetFrames;
        if (index == 0) {
            successorEntryFrame = startFrame;
        }
        harken::OccurrenceToken* progressOccurrence = nullptr;
        harken::PlayableProgramKey completionProgram{};
        if (successorHasContinuation) {
            if (leafCount == 1) {
                scratch->queueSuccessorLeafOccurrences[index] =
                    scratch->queueSuccessorOccurrence;
            } else {
                harken::OccurrenceKey leafKey{};
                leafKey.arrangingInstance = row.rootInstance;
                leafKey.clipId = leaves[index].leaf.stableId;
                leafKey.occurrenceOrdinal =
                    capturedInput.facts->target.occurrenceOrdinal;
                if (!engine.PrepareOriginalOccurrence(
                        leafKey,
                        &scratch->queueSuccessorLeafOccurrences[index])) {
                    (void)entry.ReleasePrefix(scratch);
                    return false;
                }
            scratch->queueSuccessorLeafOccurrenceCount = index + 1u;
                scratch->queueSuccessorLeafOccurrencesPrepared[index] = true;
            }
            progressOccurrence =
                &scratch->queueSuccessorLeafOccurrences[index];
            completionProgram.kind = harken::PlayableKindV1::Sound;
            completionProgram.stableId = leaves[index].leaf.stableId;
            completionProgram.world = queueWorldGeneration;
            completionProgram.runtimeSemanticFingerprint =
                leaves[index].leaf.expectedProgramSemanticFingerprint;
        }
        auto leafInstance = leafParent;
        auto leafEpoch = leafParentEpoch;
        if ((prepareMember || !actualChild) && terminal.kind != harken::PlayableKindV1::Sound) {
            auto& tree = scratch->playableTreeExecutor;
            if (!tree.PrepareInstance(engine.playableInstances, harken::PlayableKind::Sound, leafParent)) {
                (void)entry.ReleasePrefix(scratch);
                return false;
            }
            const auto leafIndex = tree.InstanceReservationCount() - 1u;
            leafInstance = tree.PreparedInstanceHandle(leafIndex);
            leafEpoch = tree.PreparedInstanceEpoch(leafIndex);
            ObservePreparedContent(engine, tree, leafInstance, packQueue
                ? MonitorContentFor(scratch->packPlaybackView, leaves[index].leaf)
                : MonitorContentFor(world, leaves[index].leaf));
        }
        std::size_t memberSlot = 0;
        if (prepareMember) {
            scratch->queueFutureMemberBase = engine.playableStorage.MemberBase(row.partition.slot) +
                std::max(1u, row.scheduleLeafCount);
            const auto logicalSlot = scratch->queueFutureMemberBase + index;
            if (index >= scratch->queueFutureMemberSlots.size() ||
                index + std::max(1u, row.scheduleLeafCount) >= engine.playableStorage.memberStride ||
                logicalSlot >= engine.PlayableMemberCount()) {
                (void)entry.ReleasePrefix(scratch);
                return false;
            }
            scratch->queueFuturePriorMemberReferences[index] = engine.ReadPlayableMemberReference(logicalSlot);
            if (!PreparePlayableMemberStorage(engine, resource, logicalSlot, leafInstance, leafEpoch, &memberSlot)) {
                (void)entry.ReleasePrefix(scratch);
                return false;
            }
            scratch->queueFutureMemberSlots[index] = memberSlot;
            scratch->queueFutureMemberCount = index + 1u;
            engine.SetPlayableMemberOrdinal(logicalSlot, nextState.currentChildOrdinal);
        }
        const TimelineVoiceInstallResult installed =
            InstallTimelineVoiceStart(
                engine, capturedInput, leafInstance,
                startFrame, row.rootInstance, row.rootInstance, progressOccurrence,
                successorHasContinuation ? &completionProgram : nullptr,
                harken::ParentAudioGroupRef{
                    row.queueFirstContinuationLane
                        ? QueuePreparationDecision(*scratch)
                        : QueueInitialGroupDecision(*scratch, row)},
                static_cast<std::uint16_t>(index), nullptr,
                &scratch->queueSuccessorVoiceStarts[index], nullptr,
                &resource, nullptr, row.queueTimingPending,
                false, false, false, nullptr, {}, false, 0, nullptr,
                TimelineVoiceInstallPublication::Default, nullptr, entry.PrivateScheduleOwner());
        if (scratch->queueSuccessorVoiceStarts[index].prepared)
            scratch->queueSuccessorVoiceStartCount = index + 1u;
        if (installed.status != VN_OK ||
            (successorHasContinuation &&
             installed.completionPredictability !=
                 harken::CompletionPredictability::KnownFinite)) {
            (void)entry.ReleasePrefix(scratch);
            return false;
        }
        if (row.parentService.Valid() && !entry.PrepareAncestorWeights(*scratch, row, installed.renderHandle)) {
            (void)entry.ReleasePrefix(scratch);
            return false;
        }
        if (prepareMember) {
            retained = RetainQueueProgramMemberAt(engine, bank, index, resource, memberSlot);
            if (retained == nullptr) {
                (void)entry.ReleasePrefix(scratch);
                return false;
            }
            captures[index].Stage(retained->voice);
            engine.SetPlayableMemberCompletion(memberSlot, {leafInstance, leafEpoch, installed.sourceTerminal});
            SetQueueProgramMemberFacts(*retained, leaves[index].leaf, installed, startFrame,
                successorHasContinuation ? scratch->queueSuccessorLeafOccurrences[index] : scratch->queueSuccessorOccurrence);
        } else {
            CaptureQueueProgramMember(engine, *retained, captures[index].voice.Share(), leaves[index].leaf,
                installed, startFrame, successorHasContinuation
                    ? scratch->queueSuccessorLeafOccurrences[index] : scratch->queueSuccessorOccurrence);
        }
        groupMembers[index] = installed.armToken;
        const auto eventBase = eventOffsets[index];
        const auto eventCount = eventOffsets[index + 1u] - eventBase;
        auto& payload =
            successorPayloadStorage[successorEventBase + eventBase];
        payload = {};
        payload.kind = harken::TimelineEventKind::Start;
        payload.target = capturedInput.facts->target;
        auto& event =
            successorEventStorage[successorEventBase + eventBase];
        event = {};
        event.frameOffsetFromEntry = static_cast<std::int64_t>(
            startFrame - successorEntryFrame);
        // The lane coordinator precedes its starts within the same Play step.
        if (row.queueTimingPending) event.executionOrdinal = row.Invocation().actionExecutionOrdinal;
        event.eventIndex = eventBase;
        event.transactionOrdinal = index;
        event.subeventPhase = 20;
        event.armToken = installed.armToken;
        auto& runtime = successorRuntimeStorage[index];
        runtime = {};
        runtime.generation = leafInstance;
        runtime.payloads = &payload;
        runtime.payloadCount = eventCount;
        auto& schedule = successorScheduleStorage[index];
        schedule = {};
        schedule.ownerInstance = actualChild ? successorInstance : row.ownerInstance;
        schedule.ownerInstanceScheduleEpoch =
            actualChild ? successorEpoch : row.ownerEpoch;
        schedule.transactionId = row.ticket;
        schedule.entryAnchorFrame = successorEntryFrame;
        schedule.events = &event;
        schedule.eventCount = eventCount;
        schedule.runtimeProgram = {leafInstance, &runtime};
        schedule.occurrence.present = true;
        schedule.occurrence.token =
            retained->occurrence;
        schedule.occurrence.occurrenceScheduleEpoch =
            engine.timelineOccurrences.ScheduleEpochOf(
                schedule.occurrence.token);
        schedule.occurrence.arrangingInstanceScheduleEpoch = arrangingEpoch;
        schedule.armToken = installed.armToken;
        auto& transactionEvent = transactionEvents[eventBase];
        transactionEvent.executeFrame = startFrame;
        transactionEvent.executionOrdinal = event.executionOrdinal;
        transactionEvent.eventIndex = eventBase;
        transactionEvent.transactionOrdinal = index;
        transactionEvent.subeventPhase = 20;
        transactionEvent.armToken = installed.armToken;
        auto& transaction = transactions[index];
        transaction.transactionId = index + 1u;
        transaction.transportEpoch = engine.timelinePool.Epoch();
        transaction.ownerInstanceHandle = successorInstance;
        transaction.ownerInstanceScheduleEpoch =
            successorEpoch;
        transaction.occurrence = schedule.occurrence;
        transaction.program = schedule.runtimeProgram;
        transaction.armToken = installed.armToken;
        transaction.events = &transactionEvent;
        transaction.eventCount = eventCount;
        if (eventCount == 2u) {
            auto& fade = successorPayloadStorage[successorEventBase + eventBase + 1u];
            fade = *inheritedFade;
            fade.target = payload.target;
            auto& fadeEvent = successorEventStorage[successorEventBase + eventBase + 1u];
            fadeEvent = event;
            fadeEvent.eventIndex = eventBase + 1u;
            fadeEvent.payload = 1;
            fadeEvent.subeventPhase = 30;
            auto& scheduledFade = transactionEvents[eventBase + 1u];
            scheduledFade = transactionEvent;
            scheduledFade.eventIndex = fadeEvent.eventIndex;
            scheduledFade.payload = 1;
            scheduledFade.subeventPhase = 30;
        }
        if (successorHasContinuation && leafCount > 1) {
            auto& known = knownLeaves[index];
            known.stableLeafOrdinal =
                materialized.leaves[index].stableLeafOrdinal;
            known.authoredOffset.domain =
                harken::AuthoredTimeDomainV1::SourceFrames;
            known.authoredOffset.numerator = static_cast<std::int64_t>(
                leaves[index].startOffsetFrames);
            known.authoredOffset.denominator = 1;
            known.occurrence =
                scratch->queueSuccessorLeafOccurrences[index];
            known.renderGeneration = static_cast<std::uint32_t>(
                installed.renderHandle >> 32);
            known.absoluteLeafStartFrame = startFrame;
            known.predicate = installed.completionPredicate;
        }
    }

    if (successorHasContinuation && leafCount > 1) {
        if (engine.PrepareOriginalCompositeCompletion(
                scratch->queueSuccessorOccurrence, 1,
                knownLeaves.data(), leafCount,
                engine.timelineOccurrences,
                &scratch->queueSuccessorCompositeOwner, &scratch->queueSuccessorOriginalComposite) !=
            harken::CompositeCompletionAcquireStatus::Ok) {
            (void)entry.ReleasePrefix(scratch);
            return false;
        }
        scratch->queueSuccessorCompositeOwnerPrepared = true;
        row.QueueFiling().queueSuccessorCompositeOwner =
            scratch->queueSuccessorCompositeOwner;
        for (std::uint32_t index = 0; index < leafCount; ++index) {
            harken::KnownScheduleLeafV1 bound{};
            if (!engine.compositeCompletionOwners.CapturePreparedLeaf(
                    scratch->queueSuccessorCompositeOwner, index,
                    &bound) ||
                !engine.BindOriginalCompositeLedgerPreparation(scratch->queueSuccessorVoiceStarts[index],
                    scratch->queueSuccessorOriginalComposite, index)) {
                (void)entry.ReleasePrefix(scratch);
                return false;
            }
            scratch->queueSuccessorCompletionMutationCount = index + 1u;
            if (auto* member = engine.FindQueueProgramMember(&bank, index))
                member->nativeCompletion = bound.predicate;
        }
        if (!engine.PrepareOriginalCompositeLeafCompletionCommits(scratch->queueSuccessorOriginalComposite)) {
            (void)entry.ReleasePrefix(scratch);
            return false;
        }
    } else if (successorHasContinuation && leafCount != 0) {
        scratch->queueSuccessorOwner =
            harken::CompletionOwnerRef::Single(
                scratch->queueSuccessorDecision.Token(),
                engine.FindQueueProgramMember(&bank, 0)->nativeCompletion.
                    playbackFactsRevision);
        if (!engine.timelineOccurrences.TryPinCompletionOwner(
                scratch->queueSuccessorOccurrence,
                scratch->queueSuccessorOwner)) {
            (void)entry.ReleasePrefix(scratch);
            return false;
        }
        scratch->queueSuccessorCompletionOwnerPinned = true;
        harken::PlayableProgramKey successorProgram{};
        successorProgram.kind = harken::PlayableKindV1::Sound;
        successorProgram.stableId = leaves[0].leaf.stableId;
        successorProgram.world = queueWorldGeneration;
        successorProgram.runtimeSemanticFingerprint =
            leaves[0].leaf.expectedProgramSemanticFingerprint;
        harken::KnownCompletionPredicateV1 bound{};
        if (!BindKnownCompletionPredicate(
                engine.FindQueueProgramMember(&bank, 0)->nativeCompletion,
                successorProgram, scratch->queueSuccessorOwner, &bound) ||
            !engine.ledger.BindPreparedSingleCompletionMutation(
                &scratch->queueSuccessorVoiceStarts[0].ledgerPreparation,
                {scratch->queueSuccessorOccurrence,
                 scratch->queueSuccessorOwner})) {
            (void)entry.ReleasePrefix(scratch);
            return false;
        }
        scratch->queueSuccessorCompletionMutationCount = 1;
        engine.FindQueueProgramMember(&bank, 0)->nativeCompletion = bound;
        row.QueuePayload().queueSuccessorOwner = scratch->queueSuccessorOwner;
        row.QueueFiling().queueSuccessorCompletion = bound;
    }

    if (leafCount == 1u)
        engine.FindQueueProgramMember(&bank, 0)->nativeCompletion = row.QueueFiling().queueSuccessorCompletion;
    row.QueueFiling().queueSuccessorOccurrence = scratch->queueSuccessorOccurrence;
    if (leafCount != 0) {
        const auto& firstMember = *engine.FindQueueProgramMember(&bank, 0);
        row.QueueSuccessorLeaf() = firstMember.leaf;
        row.QueueFiling().queueSuccessorArm = firstMember.arm;
        row.QueueFiling().queueMonitorSelection = firstMember.monitorSelection;
        row.QueuePayload().preparedTerminalRender =
            !successorHasContinuation && leafCount == 1 && selected->playable.kind == harken::PlayableKindV1::Sound
                ? firstMember.render : 0;
        row.QueuePayload().queueSuccessorRenderHandle = firstMember.render;
        row.QueuePayload().queueSuccessorTailFrames = firstMember.postSourceTailFrames;
    } else {
        row.QueueSuccessorLeaf() = {};
        row.QueueFiling().queueSuccessorArm = {};
        row.QueuePayload().queueSuccessorRenderHandle = 0;
        row.QueuePayload().queueSuccessorTailFrames = 0;
    }
    harken::TimelineProgramView& successorRuntime =
        successorPlane == 0
            ? row.runtimeProgram
            : row.QueueRuntimeViews().queueSuccessorRuntimeProgram;
    harken::ProgramView& successorSchedule =
        successorPlane == 0
            ? row.schedule
            : row.QueueFiling().queueSuccessorSchedule;
    successorRuntime = {};
    successorRuntime.generation = successorInstance;
    successorRuntime.payloads =
        successorPayloadStorage.data() + successorEventBase;
    successorRuntime.payloadCount = successorEventCount;
    successorSchedule = {};
    successorSchedule.ownerInstance = actualChild ? successorInstance : row.ownerInstance;
    successorSchedule.ownerInstanceScheduleEpoch =
        actualChild ? successorEpoch : row.ownerEpoch;
    successorSchedule.transactionId = row.ticket;
    successorSchedule.entryAnchorFrame = successorEntryFrame;
    successorSchedule.events =
        successorEventStorage.data() + successorEventBase;
    successorSchedule.eventCount = successorEventCount;
    successorSchedule.runtimeProgram = {
        successorInstance, &successorRuntime};
    successorSchedule.occurrence.present = true;
    successorSchedule.occurrence.token =
        scratch->queueSuccessorOccurrence;
    successorSchedule.occurrence.occurrenceScheduleEpoch =
        engine.timelineOccurrences.ScheduleEpochOf(
            scratch->queueSuccessorOccurrence);
    successorSchedule.occurrence.arrangingInstanceScheduleEpoch = arrangingEpoch;
    successorSchedule.armToken =
        leafCount == 0 ? harken::TimelineArmToken{} : groupMembers[0];

    if (!engine.armGroups.Prepare(
            row.queueFirstContinuationLane
                ? QueuePreparationDecision(*scratch)
                : QueueInitialGroupDecision(*scratch, row),
            groupMembers.data(),
            static_cast<std::uint16_t>(leafCount),
            &scratch->queueArmGroup)) {
        (void)entry.ReleasePrefix(scratch);
        return false;
    }
    scratch->queueArmGroupPrepared = true;
    if (row.queueFirstContinuationLane) {
        if (!engine.armGroups.Prepare(
                row.initialQueueEntryDecision,
                row.QueuePayload().queueInitialCurrentDelayedCount == 0u ? nullptr
                    : row.QueuePayload().queueInitialCurrentDelayedArms.data(),
                row.QueuePayload().queueInitialCurrentDelayedCount,
                &scratch->queueInitialLaneArmGroup)) {
            (void)entry.ReleasePrefix(scratch);
            return false;
        }
        scratch->queueInitialLaneArmGroupPrepared = true;
        row.QueuePayload().queueInitialLaneArmGroup = scratch->queueInitialLaneArmGroup;
    }

    for (std::uint32_t index = 0; index < leafCount; ++index) {
        const auto* frozen = FreezeQueueProgram(engine, bank, successorScheduleStorage[index]);
        if (frozen == nullptr) {
            (void)entry.ReleasePrefix(scratch);
            return false;
        }
        transactions[index].program = frozen->runtimeProgram;
    }
    if ((leafCount != 0 &&
        !FreezeQueueAggregate(bank, successorSchedule, 0, leafCount)) ||
        !BindQueueSuccessorPrograms(row.QueueFiling(), bank, 0, leafCount) ||
        !BindScheduledQueueChildPrograms(engine, *scratch, bank, 0, leafCount,
            successorEntryFrame, materialized.hasZeroWorkCompletion, successorZeroWorkCompletionFrame)) {
        (void)entry.ReleasePrefix(scratch);
        return false;
    }
    const std::array<std::uint64_t, 2> privateGroupFrames{
        row.queueFirstContinuationLane ? row.startFrame
                                       : row.QueuePayload().queueCompletionFrame,
        row.QueuePayload().queueCompletionFrame};
    if (row.queueTimingPending) {
        const auto credit = ReserveQueueUnplacedCredit(
                engine, row, &bank, leafCount,
                privateGroupFrames.data(),
                row.queueFirstContinuationLane ? 2u : 1u);
        if (credit != QueueUnplacedCreditStatus::Reserved) {
            entry.Result() = credit == QueueUnplacedCreditStatus::Capacity
                ? VN_BACKPRESSURE : VN_DEVICE_ERROR;
            (void)entry.ReleasePrefix(scratch);
            return false;
        }
    } else if (leafCount != 0 &&
        engine.timelinePool.PrepareTransactionBatch(
            transactions.data(), leafCount,
            engine.timelinePool.PublishCutoffFrame(),
            &scratch->queueTransactions) != harken::ReserveRefusal::None) {
        (void)entry.ReleasePrefix(scratch);
        return false;
    }

    harken::ScheduleGroupSliceInput group{};
    group.executeFrame = row.QueuePayload().queueCompletionFrame;
    group.decision = QueueInitialGroupDecision(*scratch, row);
    group.members = groupMembers.data();
    group.memberCount = static_cast<std::uint16_t>(leafCount);
    if (!row.queueTimingPending &&
        engine.timelinePool.PrepareScheduleGroupSlice(
            group, engine.timelineArms,
            &scratch->queueGroupSlices[0]) !=
        harken::ScheduleGroupReserveStatus::Committed) {
        (void)entry.ReleasePrefix(scratch);
        return false;
    }
    scratch->queueGroupSliceCount = row.queueTimingPending ? 0 : 1;

    std::uint32_t page = 0;
    const harken::HorizonPageHeader* header = nullptr;
    if (!row.queueTimingPending &&
        (!engine.timelinePool.PageForFrame(
             row.QueuePayload().queueCompletionFrame, &page) ||
         page == UINT32_MAX ||
         (header = engine.timelinePool.Page(page)) == nullptr ||
         header->pageGeneration == 0 ||
         header->pageGeneration > UINT32_MAX)) {
        (void)entry.ReleasePrefix(scratch);
        return false;
    }
    if (!row.queueTimingPending)
        row.QueuePayload().queuePreparedPages = {
            page + 1u,
            static_cast<std::uint32_t>(header->pageGeneration)};

    harken::ConditionalQueuePrepareRequest conditional{};
    conditional.expectedCurrentVersion = current.version;
    conditional.rootDecision = QueuePreparationDecision(*scratch);
    conditional.expectedCurrentOccurrence =
        scratch->queueCurrentOccurrence;
    conditional.successorOccurrence =
        scratch->queueSuccessorOccurrence;
    AttachQueueCurrentCompletion(
        row,
        row.QueuePayload().queueCurrentCompletion,
        scratch->queueCurrentCompositeOwner.Valid()
            ? harken::CompletionOwnerRef::Composite(
                  scratch->queueCurrentCompositeOwner, 1)
            : scratch->queueCurrentOwner,
        conditional);
    conditional.next = next;
    AttachQueueProjection(engine, conditional);
    if (!entry.PrepareConditional(*scratch, row, conditional)) {
        (void)entry.ReleasePrefix(scratch);
        return false;
    }
    row.QueueNextState() = next;
    std::copy_n(groupMembers.begin(), leafCount,
                row.QueueFiling().queueTransitionGroupArms.begin());
    row.QueueFiling().queueTransitionGroupArmCount = leafCount;
    row.QueueFiling().queueArmGroup = scratch->queueArmGroup;
    row.QueueFiling().queueSuccessorHasZeroWorkCompletion =
        materialized.hasZeroWorkCompletion;
    row.QueueFiling().queueSuccessorZeroWorkCompletionFrame =
        successorZeroWorkCompletionFrame;
    scratch->queueHasContinuation = false;
    return true;
}

bool PrepareImmediateActionQueueContinuation(
    ImmediateActionPlan& plan,
    harken::EngineActionPlayScratch* scratch,
    const harken::ContainerProgramViewV3& program,
    const harken::EffectiveQueueState& current,
    const harken::EffectiveQueueState& initialNext,
    harken::EnginePlayableServiceRow* actualQueue,
    PreparedImmediateQueueSuccessorSelection* retainedSelection) noexcept {
    if (scratch != nullptr && scratch->row != nullptr && actualQueue == nullptr &&
        scratch->row->queueSignalOnlyNoOverlap && !scratch->queueDecision.Valid() &&
        !scratch->queueHasContinuation) return true;
    QueuePreparationEntry entry(plan);
    return PrepareQueueContinuation(entry, scratch, program, current, initialNext,
        actualQueue, retainedSelection);
}

bool RegisterPreparedQueueFutureOwners(
    harken::Engine& engine, harken::EngineActionPlayScratch& scratch,
    harken::PreparedQueueInstanceV1* preparedQueue,
    harken::DecisionToken currentDecision) noexcept {
    if (!scratch.queueFutureExecution || scratch.row == nullptr ||
        preparedQueue == nullptr || !preparedQueue->Valid()) {
        return false;
    }
    auto& row = *scratch.row;
    const auto registerOccurrence = [&](auto& context, auto& token,
                                        bool& prepared) noexcept {
        if (!prepared) return true;
        context = {&engine.timelineOccurrences, &token, &prepared};
        return RegisterFrontierPreparedOwner(
            scratch, &context, ValidatePreparedOccurrenceOwner,
            CommitPreparedOccurrenceOwner, CancelPreparedOccurrenceOwner);
    };
    bool ok = true;
    if (scratch.queueSuccessorDecision.Valid()) {
        scratch.queueSuccessorDecisionOwnerContext = {
            &engine.decisions, &scratch.queueSuccessorDecision,
            &row.queueSuccessorDecision, &row.QueuePayload().queueSuccessorTicket, false};
        ok = RegisterFrontierPreparedOwner(
                 scratch, &scratch.queueSuccessorDecisionOwnerContext,
                 ValidatePreparedDecisionOwner, CommitPreparedDecisionOwner,
                 CancelPreparedDecisionOwner) &&
             ok;
    }
    ok = registerOccurrence(scratch.queueSuccessorOccurrenceOwnerContext,
             scratch.queueSuccessorOccurrence,
             scratch.queueSuccessorOccurrencePrepared) &&
         ok;
    for (std::uint32_t index = 0;
         index < scratch.queueSuccessorLeafOccurrenceCount; ++index) {
        ok = registerOccurrence(
                 scratch.queueSuccessorLeafOccurrenceOwnerContexts[index],
                 scratch.queueSuccessorLeafOccurrences[index],
                 scratch.queueSuccessorLeafOccurrencesPrepared[index]) &&
             ok;
    }
    if (scratch.queueSuccessorCompositeOwnerPrepared) {
        scratch.queueSuccessorCompositeOwnerContext = {
            &engine.compositeCompletionOwners,
            &scratch.queueSuccessorCompositeOwner,
            &engine.timelineOccurrences,
            &scratch.queueSuccessorCompositeOwnerPrepared, false};
        ok = RegisterFrontierPreparedOwner(
                 scratch, &scratch.queueSuccessorCompositeOwnerContext,
                 ValidatePreparedCompositeOwner, CommitPreparedCompositeOwner,
                 CancelPreparedCompositeOwner) &&
             ok;
    }
    for (std::uint32_t index = 0;
         index < scratch.queueSuccessorVoiceStartCount; ++index) {
        auto& context = scratch.queueSuccessorVoiceStarts.Owners()[index];
        context = {&engine, &scratch.queueSuccessorVoiceStarts[index], false};
        ok = RegisterFrontierPreparedOwner(
                 scratch, &context, ValidatePreparedTimelineVoiceOwner,
                 CommitPreparedTimelineVoiceOwner,
                 CancelPreparedTimelineVoiceOwner) &&
             ok;
    }
    scratch.actionResourceOwnerContext = {&engine, &scratch, &row};
    scratch.actionResourceOwnerContext.preparedQueue = preparedQueue;
    scratch.actionResourceOwnerContext.conditionalQueue = preparedQueue->Token();
    scratch.actionResourceOwnerContext.conditionalDecision = currentDecision;
    ok = RegisterFrontierPreparedOwner(
             scratch, &scratch.actionResourceOwnerContext,
             ValidatePreparedActionResourceOwner,
             CommitPreparedActionResourceOwner,
             CancelPreparedActionResourceOwner) &&
         ok;
#if defined(HARKEN_TEST_CORE_INJECTION)
    ok = scratch.playableTreeExecutor.AdoptPreparedOwnerToken(
             &engine, ValidatePreparedActionFinalOwnerFault,
             CommitPreparedActionFinalOwnerFault,
             CancelPreparedActionFinalOwnerFault) &&
         ok;
#endif
    scratch.frontierOwnerLedgerComplete = ok;
    scratch.prepared = ok;
    return ok && scratch.playableTreeExecutor.OwnerTokenCount() <= 2u;
}

bool LinkQueueFutureAttempt(
    harken::Engine& engine, harken::EngineActionPlayScratch& parent,
    harken::EngineActionPlayScratch& child,
    harken::EngineFrontierAttemptToken parentToken,
    harken::EngineFrontierAttemptToken childToken,
    harken::EnginePlayableServiceRow& row,
    harken::PreparedQueueInstanceV1* preparedQueue) noexcept {
    if (parent.queueFutureAttemptCount >= parent.storage.queueFutureAttempts.size()) {
        (void)ResetImmediateActionPlayScratch(engine, &child);
        return false;
    }
    child.directExecution = true;
    child.continuationExecution = true;
    child.queueFutureExecution = true;
    child.queueFutureParent = parentToken;
    child.queueFuturePreparedQueue = preparedQueue;
    child.row = &row;
    child.continuationService = PlayableServiceReference(row);
    child.continuationPartition = row.partition;
    child.queueFutureProgramBank = row.QueueFiling().queueSuccessorProgramBank;

    const std::uint32_t index = parent.queueFutureAttemptCount;
    auto& owner = parent.storage.queueFutureOwners[index];
    owner = {&engine, parentToken, childToken, false};
    if (!RegisterFrontierPreparedOwner(
            parent, &owner, ValidateQueueFutureAttemptOwner,
            CommitQueueFutureAttemptOwner, CancelQueueFutureAttemptOwner)) {
        owner = {};
        (void)ResetImmediateActionPlayScratch(engine, &child);
        return false;
    }
    parent.storage.queueFutureAttempts[index] = childToken;
    ++parent.queueFutureAttemptCount;
    return true;
}

bool PrepareOwnedQueueFuture(QueuePreparationEntry& entry, harken::EngineActionPlayScratch& parent,
    harken::EnginePlayableServiceRow& queue, harken::PreparedQueueInstanceV1& preparedQueue,
    const harken::ContainerProgramViewV3& program, const harken::EffectiveQueueState& initial,
    const harken::EffectiveQueueState& next, const QueueFutureCurrentView& current,
    PreparedImmediateQueueSuccessorSelection* selection) noexcept {
    auto& engine = *entry.EnginePtr();
    const auto parentSlot = engine.actionPlayScratch.IndexOf(parent);
    const harken::EngineFrontierAttemptToken parentToken{parentSlot, parent.storage.generation};
    harken::EngineFrontierAttemptToken token{};
    auto* child = AcquireFrontierAttempt(engine, &token, true);
    if (child == nullptr || !LinkQueueFutureAttempt(engine, parent, *child, parentToken,
            token, queue, &preparedQueue)) return false;
    // Current retains its original owners; this attempt owns only the Future.
    child->queueFutureCurrentDecision = current.decision;
    child->queueFutureCanonicalCurrent = current.canonical;
    child->queueCurrentOccurrence = current.occurrence;
    child->queueCurrentOccurrencePrepared = true;
    child->queueCurrentOwner = current.owner;
    child->queueCurrentCompositeOwner = current.composite;
    child->packLeaseOwned = false;
    child->packLeaseBorrowed = parent.packLeaseOwned || parent.packLeaseBorrowed;
    child->packLease = parent.packLease;
    child->packPlaybackView = parent.packPlaybackView;
    if (selection != nullptr && !selection->RebindToFuture(engine, parent, *child, queue,
            program, initial, next)) return false;
    const bool prepared = PrepareQueueContinuation(entry, child, program, initial, next, &queue, selection);
    child->queueFutureProgramBank = queue.QueueFiling().queueSuccessorProgramBank;
    const bool registered = RegisterPreparedQueueFutureOwners(engine, *child, &preparedQueue, current.decision);
    return prepared && registered;
}

bool SameCanonicalQueueState(const harken::EffectiveQueueState& a,
    const harken::EffectiveQueueState& b) noexcept {
    return a.version == b.version && a.cursor == b.cursor &&
        a.currentChildOrdinal == b.currentChildOrdinal && a.cycleOrdinal == b.cycleOrdinal &&
        a.selectionOrdinal == b.selectionOrdinal && a.randomInitialRecentCount == b.randomInitialRecentCount &&
        a.randomInitialRecent == b.randomInitialRecent;
}

bool SelectCanonicalInitialQueueProfile(harken::Engine& engine, VnActionFiringHandle root,
    harken::EngineActionPlayScratch& parent, harken::EngineFrontierQueueOwnerContext& queueOwner,
    harken::EnginePlayableServiceRow& row, const harken::KnownCompletionFactsV1& facts,
    const harken::KnownCompletionPredicateV1& predicate, bool* matched) noexcept {
    *matched = false;
    if (!row.queueTimingPending || parent.packLeaseOwned || parent.packLeaseBorrowed ||
        queueOwner.program == nullptr || !queueOwner.hasSuccessor || !row.BelongsToImmediateCohort(root) ||
        predicate.absoluteLogicalCompleteFrame >= engine.timelinePool.WindowEndFrame()) return true;
    std::uint64_t clipDuration = UINT64_MAX;
    const auto clipStatus = LimitInheritedNaturalClipDuration(engine, &row,
        row.ownerInstance, predicate.absoluteLogicalCompleteFrame, &clipDuration);
    if (clipStatus == harken::NaturalClipStartStatus::Invalid) return false;
    // Canonical Current requires a real target bank. A clip-terminal entry
    // keeps the ordinary Current proof and takes the existing deferred path.
    if (clipStatus == harken::NaturalClipStartStatus::Ended) return true;
    const auto& program = *queueOwner.program;
    const auto* source = FindQueueChild(program, queueOwner.initial.currentChildOrdinal);
    const auto* target = FindQueueChild(program, queueOwner.next.currentChildOrdinal);
    if (source == nullptr || target == nullptr) return false;
    if (source->playable.kind != harken::PlayableKindV1::Sound ||
        target->playable.kind != harken::PlayableKindV1::Sound ||
        (target->timingHint.kind != harken::ChildTimingHintKindV2::InlineSound &&
         target->timingHint.kind != harken::ChildTimingHintKindV2::Unknown)) return true;
    const auto world = engine.variables.CurrentPlayableWorld();
    const auto* rule = ResolveBasicTransitionRule(world, program, source->playable, target->playable);
    if (rule == nullptr || rule->sourceExit != harken::TransitionSourceExitV1::NaturalEnd ||
        rule->sourceFade.active == 0 || rule->sourceFade.durationFrames == 0) return true;
    if (row.hasZeroWorkCompletion && row.zeroWorkCompletionFrame > predicate.absoluteLogicalCompleteFrame)
        return true;
    if (world.generation != row.Invocation().worldGeneration ||
        predicate.absoluteLogicalCompleteFrame < facts.absoluteLogicalStartFrame ||
        rule->sourceFade.durationFrames > predicate.absoluteLogicalCompleteFrame - facts.absoluteLogicalStartFrame ||
        row.renderHandle != queueOwner.current.voices[0]->renderHandle) return false;
    PreparedScheduleLeafStart resolved{};
    if (!ResolveImmediateQueueDirectSoundTarget(engine, parent, row, world, *target, true, resolved)) return false;
    const harken::PlayableProgramKey targetProgram{harken::PlayableKindV1::Sound, resolved.leaf.stableId,
        world.generation, resolved.leaf.expectedProgramSemanticFingerprint};
    if (harken::SamePlayableProgramKey(facts.program, targetProgram)) return true;
    if (resolved.startOffsetFrames > UINT64_MAX - predicate.absoluteLogicalCompleteFrame) return false;
    auto& current = queueOwner.current;
    if (current.engine != &engine || engine.ResolvePlayableService(current.service) != &row ||
        row.QueuePayload().privateInitialQueueCurrent != nullptr || row.QueuePayload().canonicalInitialQueueDecision.Valid()) return false;
    const auto* sourceVoice = engine.ResolvePlayableServiceVoice(row);
    if (sourceVoice == nullptr) return false;
    resolved.voice.target.programSemanticFingerprint = program.programSemanticFingerprint;
    resolved.voice.target.subjectId = resolved.leaf.stableId;
    resolved.voice.target.occurrenceOrdinal = resolved.occurrenceOrdinal;
    harken::CapturedTimelineVoiceInstall captured;
    if (CaptureTimelineVoiceInstall(resolved.voice, &captured) !=
        harken::PlayableStartStatus::Accepted) return false;
    row.QueueRuntimeViews().canonicalInitialQueueTargetVoice = std::move(captured);
    current.canonicalCurrent = queueOwner.initial;
    current.canonicalNext = queueOwner.next;
    current.canonicalSourceProgram = facts.program;
    current.canonicalTargetProgram = targetProgram;
    current.canonicalSourceTarget = sourceVoice->Facts().target;
    current.canonicalSourceRender = row.renderHandle;
    current.canonicalSourceStart = facts.absoluteLogicalStartFrame;
    current.canonicalCompletion = predicate.absoluteLogicalCompleteFrame;
    current.canonicalSourcePhase = predicate.absoluteLogicalCompleteFrame - rule->sourceFade.durationFrames;
    current.canonicalTargetEntry = predicate.absoluteLogicalCompleteFrame + resolved.startOffsetFrames;
    current.canonicalRuleOrdinal = rule->stableRuleOrdinal;
    current.canonicalSourceFade = rule->sourceFade;
    current.canonicalTargetFade = rule->targetFade;
    *matched = true;
    return true;
}

bool PrepareCanonicalQueueCurrentDecision(harken::Engine& engine, VnActionFiringHandle root,
    harken::EngineActionPlayScratch& parent,
    harken::EngineFrontierQueueOwnerContext& queueOwner,
    harken::EnginePlayableServiceRow& row,
    const harken::DecisionReserveRequest& request) noexcept {
    auto& current = queueOwner.current;
    if (!row.BelongsToImmediateCohort(root) ||
        request.world != row.Invocation().worldGeneration ||
        request.transport != engine.timelinePool.Epoch() ||
        request.expectedContinuationGeneration != row.invocationGeneration || request.sliceCount != 2u ||
        engine.ResolvePlayableService(queueOwner.service) != &row || current.engine != &engine ||
        row.QueuePayload().privateInitialQueueCurrent != nullptr || row.initialQueueEntryDecision.Valid() ||
        row.QueuePayload().canonicalInitialQueueDecision.Valid() || row.QueueFiling().queueDecision.Valid() ||
        current.initialDecisionRegistered || current.decision.Valid() || current.canonicalDecision.Valid()) return false;
    const auto parentSlot = engine.actionPlayScratch.IndexOf(parent);
    const auto queueIndex = parent.storage.frontierQueues.IndexOf(queueOwner);
    if (queueIndex >= parent.frontierQueueCount) return false;
    current.canonicalRequest = request;
    current.canonicalPartition = row.partition;
    current.canonicalRoot = root;
    current.initialDecisionContext = {&current, {parentSlot, parent.storage.generation}, queueIndex};
    // The current completion and its canonical Decision have separate exit phases.
    if (!RegisterFrontierPreparedOwner(parent, &current.initialDecisionContext,
            ValidateFrontierQueueInitialDecision, CommitFrontierQueueInitialDecision,
            CancelFrontierQueueInitialDecision)) return false;
    current.initialDecisionRegistered = true;
    if (!engine.PrepareOriginalQueueDecisionReservation(request, &current.decision)) {
        current.initialReservationRefused = true;
        return false;
    }
    current.canonicalInitial = true;
    current.canonicalDecision = current.decision.Token();
    row.QueueFiling().queueDecision = current.canonicalDecision;
    row.QueuePayload().privateInitialQueueCurrent = &current;
    row.QueuePayload().canonicalInitialQueueDecision = current.canonicalDecision;
    row.CanonicalInitialQueueRequest() = request;
    row.initialQueueEntryDecision = current.canonicalDecision;
    return true;
}

bool PrepareInitialCanonicalQueueCurrentDecision(harken::Engine& engine,
    harken::EngineActionPlayScratch& parent,
    harken::EngineFrontierQueueOwnerContext& queueOwner,
    harken::EnginePlayableServiceRow& row, ImmediateActionPlan& plan,
    const harken::DecisionReserveRequest& request) noexcept {
    auto& owners = engine.initialQueueEntryDecisionOwnersScratch;
    if (plan.engine != &engine || plan.rootHandle == 0 ||
        engine.initialQueueEntryDecisionOwnerCount >= owners.size() ||
        (engine.initialQueueEntryDecisionOwnerCount != 0 && owners[0].root != plan.rootHandle)) return false;
    auto& owner = owners[engine.initialQueueEntryDecisionOwnerCount];
    if (owner.root != 0 || owner.reservation.Valid() || owner.borrowedCurrent != nullptr ||
        !PrepareCanonicalQueueCurrentDecision(engine, plan.rootHandle, parent, queueOwner, row, request)) return false;
    owner.root = plan.rootHandle;
    owner.service = row.identity;
    owner.owner = row.ownerInstance;
    owner.ownerEpoch = row.ownerEpoch;
    owner.invocationGeneration = row.invocationGeneration;
    owner.borrowedCurrent = &queueOwner.current;
    ++engine.initialQueueEntryDecisionOwnerCount;
    return true;
}

bool BindPreparedQueueLeafCompletionProgress(harken::Engine& engine,
    harken::EnginePreparedTimelineVoiceStart& voice, harken::OccurrenceToken occurrence,
    const harken::KnownCompletionFactsV1& facts,
    const harken::KnownCompletionPredicateV1& predicate) noexcept {
    if (!engine.timelineOccurrences.BindCompletionProgress(occurrence, facts.renderGeneration,
            facts.playbackFactsRevision, facts.progressBaselineCompletedThroughBlockSequence)) return false;
    voice.progressOccurrence = occurrence;
    voice.completionProgressBound = true;
    auto* originalProgress = engine.timelineOccurrences.CompletionProgressOf(occurrence);
    if (!engine.voices.BindCompletionProgress(voice.renderHandle,
            originalProgress, occurrence, facts.playbackFactsRevision,
            predicate.totalLogicalOutputFrames)) return false;
    voice.voicePreparation.completionProgress = originalProgress;
    voice.voicePreparation.completionOccurrence = occurrence;
    voice.voicePreparation.completionRenderGeneration = facts.renderGeneration;
    voice.voicePreparation.playbackFactsRevision = facts.playbackFactsRevision;
    voice.completionPredictability = harken::CompletionPredictability::KnownFinite;
    voice.completionPredicate = predicate;
    return true;
}

template <typename PrepareCanonicalDecision>
bool PrepareQueueCurrentCore(harken::Engine& engine,
    harken::EngineActionPlayScratch& parent,
    harken::EngineFrontierQueueOwnerContext& queueOwner,
    bool prepareSignalOnlyCurrent, VnActionFiringHandle entryRoot,
    const PrepareCanonicalDecision& prepareCanonicalDecision) noexcept {
    auto* row = engine.ResolvePlayableService(queueOwner.service);
    if (row == nullptr || queueOwner.program == nullptr) return false;
    auto& current = queueOwner.current;
    const auto* selected = FindQueueChild(
        *queueOwner.program, queueOwner.initial.currentChildOrdinal);
    if (selected == nullptr) return false;
    auto* voiceScratch = &parent;
    auto* voiceService = row;
    auto* soundChild = row->scheduleTerminalChild.get();
    const bool childCompletion = queueOwner.hasSuccessor && soundChild != nullptr &&
        soundChild->content.kind == harken::PlayableKindV1::Sound;
    if (childCompletion) {
        if (parent.storage.scheduleChildren == nullptr) return false;
        bool found = false;
        for (auto& owner : parent.storage.scheduleChildren->owners) {
            if (owner.record != soundChild) continue;
            harken::EngineActionPlayScratch* actualParent = nullptr;
            harken::EnginePlayableServiceRow* actualService = nullptr;
            if (found || !ResolveScheduleChildAttemptOwner(owner, &actualParent, &voiceScratch, &actualService, &voiceService) ||
                actualParent != &parent || actualService != row || voiceScratch->voiceStartCount != 1) return false;
            found = true;
        }
        if (!found) return false;
    }
    const auto base = engine.playableStorage.MemberBase(voiceService->partition.slot);
    std::array<std::size_t, harken::kMaxKnownScheduleLeaves> slots{};
    std::array<harken::KnownCompletionFactsV1, harken::kMaxKnownScheduleLeaves> completionFacts{};
    const auto* lease = parent.packLeaseOwned || parent.packLeaseBorrowed ? &parent.packLease : nullptr;
    std::uint32_t count = 0;
    for (std::uint32_t voiceIndex = 0; voiceIndex < voiceScratch->voiceStartCount; ++voiceIndex) {
        auto& voice = voiceScratch->voiceStarts[voiceIndex];
        for (std::uint32_t offset = 0; offset < engine.playableStorage.memberStride; ++offset) {
            const auto slot = base + offset;
            if (voice.renderHandle == 0 || engine.ReadPlayableMember(slot).render != voice.renderHandle) continue;
            if (count == slots.size()) return false;
            if (!ResolveQueueCompletionFacts(engine, engine.ReadPlayableMember(slot), lease,
                    completionFacts[count])) return false;
            std::uint64_t duration = 0;
            const auto classification = harken::ResolveKnownCompletionDuration(
                completionFacts[count], &duration);
            // Classify before reserving finite-completion owners. Signal-only
            // playback keeps its existing continuation path and ownership.
            if (classification == harken::CompletionPredictability::SignalOnly) return true;
            if (classification == harken::CompletionPredictability::Invalid) return false;
            slots[count] = slot;
            current.voices[count++] = &voice;
            break;
        }
    }
    const bool forwarded = parent.directExecution && !parent.variableControl && !prepareSignalOnlyCurrent &&
        queueOwner.hasSuccessor && !count && !childCompletion &&
        CanResolveQueueSoundTiming(selected) &&
        harken::Engine::SameSelectionServiceReference(queueOwner.service, parent.frontierResourceService) &&
        parent.row != nullptr &&
        parent.voiceStartCount == 1 && parent.row->renderHandle == parent.voiceStarts[0].renderHandle &&
        SamePlayableRef(parent.row->leaf, selected->playable);
    if (forwarded) {
        auto* serviceVoice = engine.ResolvePlayableServiceVoice(*parent.row);
        if (serviceVoice == nullptr || !ResolveLeafCompletionFacts(engine, *serviceVoice,
                parent.row->leaf.stableId, lease, completionFacts[0])) return false;
        std::uint64_t duration = 0;
        const auto classification = harken::ResolveKnownCompletionDuration(completionFacts[0], &duration);
        if (classification == harken::CompletionPredictability::SignalOnly) return true;
        if (classification != harken::CompletionPredictability::KnownFinite) return false;
        current.voices[count++] = &parent.voiceStarts[0];
    }
    if (childCompletion && count != 1) return false;
    const bool composite = childCompletion || count != 1;
    if (count == 0) {
        const auto* next = FindQueueChild(
            *queueOwner.program, queueOwner.next.currentChildOrdinal);
        const bool scheduledSuccessor = next != nullptr &&
            (next->playable.kind == harken::PlayableKindV1::Track ||
             next->playable.kind == harken::PlayableKindV1::Segment);
        // Action futures own signal-only subtrees separately. Direct frontiers
        // need an occurrence only when a scheduled successor will later use
        // the retiring current as its activation proof.
        if (!prepareSignalOnlyCurrent || !scheduledSuccessor) {
            if (entryRoot != 0 && row->queueTimingPending) {
                const auto* initial = parent.row;
                const bool replacement = parent.pendingVariableReplacementService.Valid();
                const auto anchor = replacement ? parent.pendingVariableReplacementAnchorFrame
                    : initial != nullptr ? initial->queueInitialCohortEntryFrame : UINT64_MAX;
                const bool zeroWorkCurrent = replacement &&
                    (selected->playable.kind == harken::PlayableKindV1::Track ||
                     selected->playable.kind == harken::PlayableKindV1::Segment) &&
                    row->hasZeroWorkCompletion && row->zeroWorkMarker &&
                    row->zeroWorkCompletionFrame >= anchor && row->scheduleLeafCount == 0;
                if (initial == nullptr || !initial->pendingImmediateEntry ||
                    !initial->InvocationValid() || !row->InvocationValid() ||
                    initial->invocation != row->invocation ||
                    initial->invocationGeneration != row->invocationGeneration ||
                    !row->BelongsToImmediateCohort(entryRoot) ||
                    row->queueInitialCohortEntryFrame != anchor ||
                    queueOwner.engine != &engine || !queueOwner.prepared.Valid() ||
                    queueOwner.prepared.Token().slot != row->queueInstance.slot ||
                    queueOwner.prepared.Token().generation != row->queueInstance.generation ||
                    (selected->playable.kind != harken::PlayableKindV1::Container && !zeroWorkCurrent) ||
                    current.decision.Valid() || current.canonicalDecision.Valid() ||
                    current.initialDecisionRegistered || current.occurrencePrepared ||
                    current.occurrence.generation != 0 || current.ownerPinned ||
                    current.owner.kind != harken::CompletionOwnerKind::None ||
                    current.compositePrepared || current.composite.Valid() ||
                    current.leafCount != 0 || current.mutationCount != 0 ||
                    row->QueueFiling().queueDecision.Valid() || row->initialQueueEntryDecision.Valid() ||
                    row->QueuePayload().canonicalInitialQueueDecision.Valid() ||
                    row->QueuePayload().privateInitialQueueCurrent != nullptr ||
                    row->QueuePayload().queueCurrentOccurrence.generation != 0 ||
                    row->QueuePayload().queueCurrentCompositeOwner.Valid() ||
                    harken::IsBoundKnownCompletionPredicate(row->QueuePayload().queueCurrentCompletion) ||
                    row->QueuePayload().queueCurrentScheduleLeafCount != 0 ||
                    row->queueSuccessorDecision.Valid() || row->QueueFiling().queueSuccessorProgramBank != nullptr ||
                    row->QueueFiling().queueSuccessorOccurrence.generation != 0 ||
                    row->QueueFiling().queueSuccessorCompositeOwner.Valid() ||
                    harken::IsBoundKnownCompletionPredicate(row->QueueFiling().queueSuccessorCompletion) ||
                    row->queueContinuationPrepared || row->QueueFiling().queueConditional.Valid() ||
                    row->queueFirstContinuationLane || row->QueueFiling().queueArmGroup.Valid()) return false;
                if (replacement && !engine.MatchesPendingVariableReplacementQueueIssuer(parent, queueOwner,
                        entryRoot, parent.pendingVariableReplacementEntryGeneration)) return false;
                if (zeroWorkCurrent) {
                    const auto* token = parent.playableTreeExecutor.FindPreparedInstanceToken(row->activeLeafInstance);
                    if (token == nullptr || !token->Valid() || token->Parent() != row->ownerInstance) return false;
                    bool matched = false;
                    for (std::uint32_t index = 0; index < parent.frontierPolicyCount; ++index) {
                        const auto& node = parent.storage.frontierPolicies[index];
                        if (node.instance != row->activeLeafInstance) continue;
                        matched = node.instanceEpoch == token->ScheduleEpoch() && node.parent == row->ownerInstance &&
                            node.parentEpoch == row->ownerEpoch && node.authored.kind == selected->playable.kind &&
                            node.authored.stableId == selected->playable.stableId &&
                            node.authored.expectedProgramSemanticFingerprint ==
                                selected->playable.expectedProgramSemanticFingerprint;
                        break;
                    }
                    if (!matched) return false;
                    row->queueTimingPending = false;
                    return true;
                }
                std::uint32_t children = 0;
                // Nested VC rows are separate from the frontier wrapper array.
                // The exact reservations below authenticate this attempt's child.
                for (const auto& candidate : engine.playableServices) {
                    const auto* child = &candidate;
                    if (engine.ResolvePlayableService(child->parentService) != row) continue;
                    if (!child->actionPrepared || !child->InvocationValid() ||
                        child->invocation != row->invocation ||
                        child->invocationGeneration != row->invocationGeneration ||
                        (child->queueTimingPending &&
                         (child->PendingImmediateCohortRoot() != entryRoot ||
                          child->queueInitialCohortEntryFrame != row->queueInitialCohortEntryFrame))) return false;
                    std::uint32_t depth = 0;
                    while (depth < row->containerInstanceCount && row->containerInstances[depth] != row->ownerInstance) ++depth;
                    if (depth >= row->containerInstanceCount ||
                        depth >= row->selectionCount ||
                        row->selectionPath[depth].objectId != queueOwner.program->containerStableId ||
                        row->selectedChildOrdinals[depth] != queueOwner.initial.currentChildOrdinal) return false;
                    // The selected VC service is the attempt's own row. Its
                    // adopted root reservation is not a private tree slot, and
                    // its branch paths begin at that root rather than the wrapper.
                    const bool adoptedControl = child == parent.row && parent.variableControl &&
                        parent.variableControlNested && parent.variableControlOuterTreeTokensAdopted &&
                        parent.variableControlTreeTokensAdopted && parent.instance.Valid() &&
                        parent.instance.Handle() == child->ownerInstance &&
                        parent.instance.Parent() == row->ownerInstance &&
                        parent.instance.ScheduleEpoch() == child->ownerEpoch &&
                        child->root.kind == selected->playable.kind &&
                        child->root.stableId == selected->playable.stableId &&
                        child->root.expectedProgramSemanticFingerprint ==
                            selected->playable.expectedProgramSemanticFingerprint &&
                        engine.ResolvePlayableService(row->frontierChildService) == child;
                    if (!adoptedControl && (depth + 1u >= child->containerInstanceCount ||
                        child->containerInstances[depth + 1u] != child->ownerInstance ||
                        child->selectionPath[depth + 1u].objectId != selected->playable.stableId)) return false;
                    if (!adoptedControl) {
                        const auto* token = parent.playableTreeExecutor.FindPreparedInstanceToken(
                            child->ownerInstance);
                        if (token == nullptr || !token->Valid() ||
                            token->Parent() != row->ownerInstance ||
                            token->ScheduleEpoch() != child->ownerEpoch) return false;
                    }
                    ++children;
                }
                if (children != 1) return false;
                // The prepared child owns the audible current; this wrapper owns no finite completion grant.
                row->queueTimingPending = false;
            }
            return true;
        }
    }
    current.engine = &engine;
    current.service = queueOwner.service;
    queueOwner.binding.current = &current;
    if (!RegisterFrontierPreparedOwner(
            parent, &current, ValidateFrontierQueueCurrentOwner,
            CommitFrontierQueueCurrentOwner,
            CancelFrontierQueueCurrentOwner) ||
        !RegisterFrontierPreparedOwner(
            parent, &queueOwner.binding, ValidateFrontierQueueBindings,
            CommitFrontierQueueBindings, CancelFrontierQueueBindings)) {
        return false;
    }
    const bool originalSingleCurrent = !composite && current.voices[0] != nullptr &&
        engine.OriginalSinglePreparationForArm(current.voices[0]->arm) != nullptr && !parent.queueFutureExecution;
    const auto prepareDecision = [&](bool canonical) noexcept {
        harken::DecisionReserveRequest request{};
        request.world = row->Invocation().worldGeneration;
        request.transport = engine.timelinePool.Epoch();
        request.expectedContinuationGeneration = canonical ? row->invocationGeneration : row->ownerEpoch;
        request.sliceCount = canonical ? 2u : 1u;
        if (!canonical) {
            if (!engine.PrepareOriginalQueueDecisionReservation(request, &current.decision)) return false;
            row->QueueFiling().queueDecision = current.decision.Token();
            return true;
        }
        return entryRoot != 0 && prepareCanonicalDecision(*row, request);
    };
    if (composite && !prepareDecision(false)) return false;
    harken::OccurrenceKey key{};
    key.arrangingInstance = row->ownerInstance;
    key.clipId = selected->playable.stableId;
    key.occurrenceOrdinal = selected->stableChildOrdinal;
    if (!engine.PrepareOriginalOccurrence(
            key, &current.occurrence)) {
        return false;
    }
    current.occurrencePrepared = true;
    row->QueuePayload().queueCurrentOccurrence = current.occurrence;
    if (count != 0 && !childCompletion && !forwarded) {
        if (slots[0] > UINT32_MAX) return false;
        row->QueuePayload().queueCurrentScheduleBase =
            static_cast<std::uint32_t>(slots[0]);
        row->QueuePayload().queueCurrentScheduleLeafCount = count;
    }
    current.leafCount = count;
    if (count == 0) return true;
    std::array<harken::KnownScheduleLeafV1, harken::kMaxKnownScheduleLeaves> known{};
    std::uint64_t completionFrame = 0;
    for (std::uint32_t index = 0; index < count; ++index) {
        auto& voice = *current.voices[index];
        const auto slot = slots[index];
        const auto& leaf = forwarded ? parent.row->leaf : engine.ReadPlayableMember(slot).leaf;
        auto occurrence = current.occurrence;
        if (composite) {
            auto leafKey = key;
            leafKey.clipId = leaf.stableId;
            leafKey.occurrenceOrdinal = index;
            if (!engine.PrepareOriginalOccurrence(leafKey, &current.leafOccurrences[index])) return false;
            current.leafPrepared[index] = true;
            occurrence = current.leafOccurrences[index];
        }
        auto facts = completionFacts[index];
        facts.occurrence = occurrence;
        facts.renderGeneration = static_cast<std::uint32_t>(voice.renderHandle >> 32);
        facts.absoluteLogicalStartFrame = forwarded ? parent.row->startFrame : engine.ReadPlayableMember(slot).startFrame;
        facts.progressBaselineCompletedThroughBlockSequence = engine.mixer.BlocksRendered();
        facts.playbackFactsRevision = engine.timelineOccurrences.ScheduleEpochOf(occurrence);
        facts.program = {harken::PlayableKindV1::Sound, leaf.stableId,
            row->Invocation().worldGeneration, leaf.expectedProgramSemanticFingerprint};
        harken::KnownCompletionPredicateV1 predicate{};
        if (harken::MaterializeKnownCompletion(facts, &predicate) != harken::CompletionPredictability::KnownFinite)
            return false;
        if (!composite) {
            bool canonical = false;
            if (entryRoot != 0 && !SelectCanonicalInitialQueueProfile(
                    engine, entryRoot, parent, queueOwner, *row, facts, predicate, &canonical)) return false;
            if (!prepareDecision(canonical)) return false;
        }
        if (!BindPreparedQueueLeafCompletionProgress(engine, voice, occurrence, facts, predicate)) return false;
        completionFrame = std::max(completionFrame, predicate.absoluteLogicalCompleteFrame);
        if (!composite) {
            current.owner = harken::CompletionOwnerRef::Single(current.decision.Token(), predicate.playbackFactsRevision);
            if (!(originalSingleCurrent
                    ? engine.PinOriginalSingleCompletionOwner(occurrence, current.owner)
                    : engine.timelineOccurrences.TryPinCompletionOwner(occurrence, current.owner))) return false;
            current.ownerPinned = true;
            if (!harken::BindKnownCompletionPredicate(predicate, facts.program, current.owner,
                    &row->QueuePayload().queueCurrentCompletion) ||
                !engine.ledger.BindPreparedSingleCompletionMutation(
                    &voice.ledgerPreparation, {occurrence, current.owner})) return false;
            current.mutationCount = 1;
            if (originalSingleCurrent && !engine.ProveOriginalSingleCompletionPreparation(voice)) return false;
        } else {
            known[index].stableLeafOrdinal = index + 1u;
            if (facts.absoluteLogicalStartFrame < row->startFrame ||
                facts.absoluteLogicalStartFrame - row->startFrame > INT64_MAX) return false;
            known[index].authoredOffset.domain = harken::AuthoredTimeDomainV1::SourceFrames;
            known[index].authoredOffset.numerator = static_cast<std::int64_t>(facts.absoluteLogicalStartFrame - row->startFrame);
            known[index].authoredOffset.denominator = 1;
            known[index].occurrence = occurrence;
            known[index].renderGeneration = facts.renderGeneration;
            known[index].absoluteLeafStartFrame = facts.absoluteLogicalStartFrame;
            known[index].predicate = predicate;
        }
    }
    if (composite) {
        const auto bases = StorageBasesForRow(engine, *voiceService);
        if (bases.member > UINT32_MAX || bases.endpoint + count > engine.PlayableEndpointCount() ||
            bases.paired + count > engine.PlayablePairedCount() ||
            bases.paired + count > engine.PlayablePairedCount()) return false;
        for (std::uint32_t index = 0; index < count; ++index)
            if (slots[index] != bases.member + index) return false;
        if (engine.PrepareOriginalCompositeCompletion(current.occurrence, 1,
                known.data(), count, engine.timelineOccurrences, &current.composite, &current.originalComposite) !=
            harken::CompositeCompletionAcquireStatus::Ok) return false;
        current.compositePrepared = true;
        row->QueuePayload().queueCurrentCompositeOwner = current.composite;
        if (!childCompletion) {
            row->QueuePayload().queueCurrentScheduleBase = static_cast<std::uint32_t>(bases.member);
            row->QueuePayload().queueCurrentScheduleLeafCount = count;
        }
        for (std::uint32_t index = 0; index < count; ++index) {
            harken::KnownScheduleLeafV1 leaf{};
            if (!engine.compositeCompletionOwners.CapturePreparedLeaf(current.composite, index, &leaf) ||
                !engine.BindOriginalCompositeLedgerPreparation(*current.voices[index],
                    current.originalComposite, index)) return false;
            current.mutationCount = index + 1u;
            auto& member = engine.MutablePlayableMember(slots[index]);
            member.occurrence = leaf.occurrence;
            member.nativeCompletion = leaf.predicate;
            member.postSourceTailFrames = current.voices[index]->postSourceTailFrames;
        }
        if (!engine.PrepareOriginalCompositeLeafCompletionCommits(current.originalComposite)) return false;
        if (childCompletion) {
            soundChild->queueCompletionOwner = current.composite;
            soundChild->queueCompletionLeaf = current.leafOccurrences[0];
            soundChild->queueLeafCompletion = engine.ReadPlayableMember(slots[0]).nativeCompletion;
            soundChild->queueCompletionRender = current.voices[0]->renderHandle;
        }
    }
    row->QueuePayload().queueCompletionFrame = row->hasZeroWorkCompletion
        ? std::max(completionFrame, row->zeroWorkCompletionFrame)
        : completionFrame;
    row->QueuePayload().queueCurrentTailFrames = current.voices[0]->postSourceTailFrames;
    return true;
}

harken::EngineActionPlayScratch* ResolveReplacementQueueEntryOwner(
    harken::EngineFrontierQueueEntryDecisionOwnerContext& context) noexcept {
    if (context.engine == nullptr || !context.registered) return nullptr;
    auto& engine = *context.engine;
    auto* parent = FindFrontierAttempt(engine, context.parent);
    if (parent == nullptr || context.queueIndex >= parent->frontierQueueCount ||
        context.queueIndex >= parent->storage.frontierQueues.size()) return nullptr;
    auto& queue = parent->storage.frontierQueues[context.queueIndex];
    return &queue.entryDecision == &context && engine.MatchesPendingVariableReplacementQueueIssuer(
        *parent, queue, context.root, context.attemptGeneration) ? parent : nullptr;
}

bool ValidateReplacementQueueEntryOwner(void* opaque) noexcept {
    auto* context = static_cast<harken::EngineFrontierQueueEntryDecisionOwnerContext*>(opaque);
    if (context == nullptr || ResolveReplacementQueueEntryOwner(*context) == nullptr) return false;
    const auto& owner = context->owner;
    if (owner.root == 0)
        return !owner.reservation.Valid() && !owner.committed.Valid() && owner.borrowedCurrent == nullptr &&
            !owner.transferred;
    return owner.root == context->root && ValidateQueueEntryDecisionOwner(*context->engine, owner, context->root);
}

bool CommitReplacementQueueEntryOwner(void* opaque, std::uint64_t ticket) noexcept {
    auto* context = static_cast<harken::EngineFrontierQueueEntryDecisionOwnerContext*>(opaque);
    if (context == nullptr || !ValidateReplacementQueueEntryOwner(context)) return false;
    auto* parent = ResolveReplacementQueueEntryOwner(*context);
    const auto* original = context->engine->ResolvePlayableService(parent->pendingVariableReplacementService);
    if (original == nullptr || original->ticket != ticket || ticket == 0) return false;
    return context->owner.root == 0 || CommitQueueEntryDecisionOwner(
        *context->engine, context->owner, ticket, context->attemptGeneration);
}

bool CancelReplacementQueueEntryOwner(void* opaque) noexcept {
    auto* context = static_cast<harken::EngineFrontierQueueEntryDecisionOwnerContext*>(opaque);
    if (context == nullptr) return false;
    const auto* parent = ResolveReplacementQueueEntryOwner(*context);
    if (parent == nullptr || parent->storage.phase != harken::EngineFrontierAttemptPhase::PendingVariableChildrenCancelPending ||
        parent->row != nullptr || parent->pendingVariableReplacementLane.Valid() ||
        parent->pendingVariableReplacementCoordinator.Valid() || parent->directCommandsReserved ||
        context->engine->preparedVoiceCommandBatchProof.Valid() ||
        std::any_of(parent->pendingVariableReplacementGroups.begin(), parent->pendingVariableReplacementGroups.end(),
            [](const auto& native) { return native.Valid(); })) return false;
    if (!ReleaseQueueEntryDecisionOwner(*context->engine, context->owner)) return false;
    context->registered = false;
    return true;
}

bool QueuePreparationEntry::PrepareCurrent(harken::EngineActionPlayScratch& parent,
    harken::EngineFrontierQueueOwnerContext& queue, bool signalOnly) noexcept {
    if (EnginePtr() == nullptr) return false;
    auto& engine = *EnginePtr();
    if (schedule_ != nullptr) {
        auto* row = engine.ResolvePlayableService(queue.service);
        if (row == nullptr || !MatchesSchedule(parent, *row) || row->queueTimingPending) return false;
        return PrepareQueueCurrentCore(engine, parent, queue, signalOnly, RootHandle(),
            [](harken::EnginePlayableServiceRow&, const harken::DecisionReserveRequest&) noexcept { return false; });
    }
    if (initial_ != nullptr) return PrepareQueueCurrentCore(engine, parent, queue, signalOnly, RootHandle(),
        [&](harken::EnginePlayableServiceRow& row, const harken::DecisionReserveRequest& request) noexcept {
            return PrepareInitialCanonicalQueueCurrentDecision(engine, parent, queue, row, *initial_, request);
        });
    if (RootHandle() == 0 || &parent != replacement_ || !engine.MatchesPendingVariableReplacementQueueIssuer(
            parent, queue, RootHandle(), replacementAttempt_->generation) ||
        queue.entryDecision.registered || queue.entryDecision.owner.root != 0) return false;
    if (!PrepareQueueCurrentCore(engine, parent, queue, signalOnly, RootHandle(),
        [&](harken::EnginePlayableServiceRow& row, const harken::DecisionReserveRequest& request) noexcept {
            return engine.MatchesPendingVariableReplacementQueueIssuer(parent, queue,
                RootHandle(), replacementAttempt_->generation) &&
                PrepareCanonicalQueueCurrentDecision(engine, RootHandle(), parent, queue, row, request);
        })) return false;
    auto* row = engine.ResolvePlayableService(queue.service);
    if (row == nullptr) return false;
    if (!row->queueTimingPending || !queue.current.decision.Valid()) return true;
    auto& context = queue.entryDecision;
    context.engine = &engine;
    context.parent = {engine.actionPlayScratch.IndexOf(parent), parent.storage.generation};
    context.queueIndex = parent.storage.frontierQueues.IndexOf(queue);
    if (context.queueIndex >= parent.frontierQueueCount) return false;
    context.root = RootHandle();
    context.attemptGeneration = replacementAttempt_->generation;
    if (queue.current.canonicalInitial) {
        auto& owner = context.owner;
        owner.root = context.root;
        owner.service = row->identity;
        owner.owner = row->ownerInstance;
        owner.ownerEpoch = row->ownerEpoch;
        owner.invocationGeneration = row->invocationGeneration;
        owner.borrowedCurrent = &queue.current;
    }
    // Future cancellation precedes this alias/reservation and current completion.
    if (!RegisterFrontierPreparedOwner(parent, &context, ValidateReplacementQueueEntryOwner,
            CommitReplacementQueueEntryOwner, CancelReplacementQueueEntryOwner)) {
        context = {};
        return false;
    }
    context.registered = true;
    return true;
}

bool PrepareGenericQueueCurrent(harken::Engine& engine,
    harken::EngineActionPlayScratch& parent,
    harken::EngineFrontierQueueOwnerContext& queueOwner,
    bool prepareSignalOnlyCurrent, ImmediateActionPlan* initialPlan) noexcept {
    if (initialPlan != nullptr) {
        if (initialPlan->engine != &engine) return false;
        QueuePreparationEntry entry(*initialPlan);
        return entry.PrepareCurrent(parent, queueOwner, prepareSignalOnlyCurrent);
    }
    return PrepareQueueCurrentCore(engine, parent, queueOwner, prepareSignalOnlyCurrent, 0,
        [](harken::EnginePlayableServiceRow&, const harken::DecisionReserveRequest&) noexcept { return false; });
}

bool PrepareQueueFuturesCore(QueuePreparationEntry& entry,
    harken::EngineActionPlayScratch& parent) noexcept {
    if (entry.EnginePtr() == nullptr) return false;
    auto& engine = *entry.EnginePtr();
    for (std::uint32_t index = 0; index < parent.frontierQueueCount; ++index) {
        auto& context = parent.storage.frontierQueues[index];
        auto* queue = engine.ResolvePlayableService(context.service);
        if (queue == nullptr) return false;
        if (!entry.PrepareCurrent(parent, context, false)) {
            return false;
        }
        if (!context.hasSuccessor || !context.current.decision.Valid()) continue;
        if (queue->scheduleTerminalChild != nullptr && queue->scheduleTerminalChild->queueCompletionOwner.Valid()) {
            queue->queueDeferredNeedsFullPreparation = true;
            continue;
        }
        std::uint64_t clipDuration = UINT64_MAX;
        const auto clipStatus = LimitInheritedNaturalClipDuration(engine, queue,
            queue->ownerInstance, queue->QueuePayload().queueCompletionFrame, &clipDuration,
            entry.PrivateScheduleOwner());
        if (clipStatus == harken::NaturalClipStartStatus::Invalid) return false;
        if (clipStatus == harken::NaturalClipStartStatus::Ended) {
            // Use the existing deferred Current path, without pretending the
            // authored Queue has no successor or changing its native proof.
            queue->queueSignalOnlyNoOverlap = true;
            queue->queueDeferredNeedsFullPreparation = true;
            continue;
        }
        // A live discrete branch may be replaced before a long first member
        // ends. Keep its distant successor off the shared initial lane.
        const auto currentEnd = queue->QueuePayload().queueCompletionFrame;
        const auto lead = (static_cast<std::uint64_t>(engine.timelinePool.PublishLeadQuanta()) + 1u) *
            engine.config.blockFrames;
        bool mutableBranch = false;
        if (queue->queueTimingPending && queue->ordinaryLifecycleOwned &&
            context.program->transitionProgramIndex == UINT32_MAX &&
            currentEnd > queue->startFrame && currentEnd - queue->startFrame > lead) {
            auto parent = queue->parentService;
            for (std::size_t depth = 0; parent.Valid() && depth < engine.playableServices.size(); ++depth) {
                const auto* service = engine.ResolvePlayableService(parent);
                if (service == nullptr) break;
                if (service->variableControlInstance.Valid()) {
                    const auto* controller = ResolveVariableControlProgram(engine, *service);
                    if (controller && controller->discreteTiming == 1 && controller->discreteRowCount != 0) {
                        mutableBranch = true;
                        break;
                    }
                }
                parent = service->parentService;
            }
        }
        if (mutableBranch || currentEnd >= engine.timelinePool.WindowEndFrame()) {
            queue->queueDeferredNeedsFullPreparation = true;
            queue->queueSignalOnlyNoOverlap = true;
            continue;
        }
        const QueueFutureCurrentView current{context.current.decision.Token(),
            context.current.canonicalInitial ? &context.current : nullptr, context.current.occurrence,
            context.current.owner, context.current.composite};
        if (!PrepareOwnedQueueFuture(entry, parent, *queue, context.prepared, *context.program,
                context.initial, context.next, current)) return false;
        if (!queue->queueDeferredNeedsFullPreparation)
            queue->queueSignalOnlyNoOverlap = false;
    }
    return true;
}

bool PrepareGenericQueueFutures(ImmediateActionPlan& plan,
    harken::EngineActionPlayScratch& parent) noexcept {
    QueuePreparationEntry entry(plan);
    return PrepareQueueFuturesCore(entry, parent);
}

bool PrepareInitialNestedQueueActionResources(ImmediateActionPlan& plan,
    harken::EngineActionPlayScratch& scratch) noexcept {
    if (scratch.frontierQueueCount != 0 &&
        !RegisterCurrentFrontierVoiceOwners(*plan.engine, scratch)) return false;
    return PrepareGenericQueueFutures(plan, scratch);
}

bool PrepareImmediateActionNestedQueueCompositeTree(
    ImmediateActionPlan& plan, std::uint32_t plannedStepIndex,
    harken::EngineActionPlayScratch* scratch,
    const harken::PlayableRefV1& root,
    const std::uint32_t* selectedOrdinals, std::uint32_t selectionCount,
    const MaterializedScheduleSet& materialized) noexcept {
    if (scratch == nullptr || plan.engine == nullptr || selectedOrdinals == nullptr ||
        selectionCount == 0 || selectionCount >= harken::kSelectionPathNodeCapacity) return false;
    auto& engine = *plan.engine;
    if (plannedStepIndex >= plan.stepCount) {
        if (PreparePlayableExecution(engine, scratch, harken::PlayableKind::Container,
                plan.playbackRequest, plan.emitterOrigin))
            (void)scratch->playableTreeExecutor.Cancel(engine.playableInstances);
        return false;
    }
    const auto& planned = engine.actionStepPlanScratch[plannedStepIndex];
    const auto world = ImmediateActionPlayableWorld(plan);
    harken::PlayableRootMetadata metadata{};
    metadata.projectId = scratch->packLeaseOwned ? scratch->packPlaybackView.ProjectId() : world.identity.projectId;
    metadata.definitionKind = harken::PlayableKind::Container;
    metadata.definitionStableId = root.stableId;
    metadata.programSemanticFingerprint = root.expectedProgramSemanticFingerprint;
    metadata.worldGeneration = scratch->packLeaseOwned ? scratch->packLease.compositeGeneration : world.generation;
    metadata.invocationEmitter = plan.emitter;
    metadata.actionFiring = engine.actionFiringPlanScratch[planned.firingIndex].handle;
    metadata.actionExecutionOrdinal = planned.executionOrdinal;
    return PrepareContainerQueueCompositeTree(engine, world, metadata, plan.playbackRequest, plan.emitterOrigin,
        [&](harken::PlayableKind kind, const harken::MonitorRequestContext& request,
            const harken::MonitorEmitterOrigin& origin, harken::EngineActionPlayScratch& owned) noexcept {
            return PreparePlayableExecution(engine, &owned, kind, request, origin);
        }, scratch, root, selectedOrdinals, selectionCount, materialized);
}

} // namespace harken_api
