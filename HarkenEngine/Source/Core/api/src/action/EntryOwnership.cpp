#include "EntryOwnership.h"

#include <harken/Harken.h>
#if HARKEN_ENGINE_DEV
#include <harken/HarkenDevelopment.h>
#endif

#include "../CallbackByteSource.h"
#include "../Engine.h"
#include "../HarkenApiInternal.h"
#include "../PlayableRuntime.h"
#include "../PrivateVcPageCohortFaultForTest.h"
#include "../TopologySlotPlan.h"
#include "../container/ContainerSelection.h"
#include "../container/QueueContinuation.h"
#include "../container/QueuePreparation.h"
#include "../container/QueueResources.h"
#include "../container/RandomSequencePlayback.h"
#include "../control/VoiceControl.h"
#include "../playback/ChildHandoff.h"
#include "../playback/FrontierOwnership.h"
#include "../playback/InitialAttempts.h"
#include "../playback/PlaybackCancellation.h"
#include "../playback/PlaybackPreparation.h"
#include "../playback/PlaybackRetirement.h"
#include "../playback/ServicePreparation.h"
#include "../playback/StartPublication.h"
#include "../playback/VoicePublication.h"
#include "../schedule/LeafPreparation.h"
#include "ActionPublication.h"
#include "ActionSelection.h"
#include "ImmediatePlan.h"

#include "harken/core/LogicAllocCheckpoint.h"
#include "harken/core/PlayablePropertyCut.h"
#include "harken/media/ExternalMediaRoot.h"
#include "harken/render/BusActivityPlan.h"

#include <algorithm>
#include <atomic>
#include <cassert>
#include <cstddef>
#include <memory>
#include <tuple>

namespace harken_api {

bool TransferScheduleChildResponsibilities(harken::Engine&, harken::EngineActionPlayScratch&) noexcept;

bool CanResetImmediateActionPlayScratchUnchangedResources(
    const harken::EngineActionPlayScratch* scratch) noexcept {
    return CanResetImmediateActionPlayScratchResourcesExceptParentLinks(scratch) &&
        !scratch->playableTreeExecutor.ParentLinkProofHeld();
}

bool PrepareImmediateActionPlayScratchResourceReset(
    harken::EngineActionPlayScratch* scratch) noexcept {
    if (scratch != nullptr) {
        if (scratch->frontierQueueCount > scratch->storage.frontierQueues.size() ||
            scratch->pendingScheduleOccurrence.generation != 0 ||
            scratch->pendingScheduleOccurrencePrepared) return false;
        const auto& storage = scratch->storage;
        if (storage.initialSelection.attemptGeneration != 0 &&
            !storage.initialSelection.BoundFor(storage.generation)) return false;
        if (!storage.originalPendingVariableProducer.ReclaimReady()) return false;
        if (storage.scheduleChildren != nullptr) {
            if (storage.scheduleChildren->count > storage.scheduleChildren->owners.size()) return false;
            for (std::uint32_t index = 0; index < storage.scheduleChildren->count; ++index) {
                const auto& owner = storage.scheduleChildren->owners[index];
                if (owner.child.Valid() || owner.occurrence.generation != 0 || owner.committed) return false;
            }
        }
        if (!storage.initialSelectionBatch.Empty()) return false;
        if (storage.musicSelection.HasPreparedTokens()) return false;
        if (!storage.initialSelectionCensus.Empty()) return false;
        if ((storage.initialVariableService != nullptr) != storage.initialVariableCut.Valid() ||
            (storage.initialVariableCut.Valid() &&
             !storage.initialVariableService->CanReleaseReadCut(storage.initialVariableCut))) return false;
    }
    if (scratch != nullptr) {
        for (std::uint32_t index = 0; index < scratch->frontierQueueCount; ++index) {
            const auto& queue = scratch->storage.frontierQueues[index];
            const auto& entry = queue.entryDecision.owner;
            if (entry.root != 0 || entry.reservation.Valid() || entry.committed.Valid() ||
                entry.borrowedCurrent != nullptr || entry.transferred) return false;
            const auto& current = queue.current;
            if (current.canonicalInitial &&
                current.canonicalProgress != harken::EngineInitialQueueDecisionProgress::Disposed &&
                current.canonicalProgress != harken::EngineInitialQueueDecisionProgress::Transferred) return false;
        }
    }
    if (!CanResetImmediateActionPlayScratchUnchangedResources(scratch) ||
        !scratch->initialSourceAdmissions.empty() ||
        scratch->storage.phase == harken::EngineFrontierAttemptPhase::Published ||
        scratch->storage.phase == harken::EngineFrontierAttemptPhase::PublishedGroupReclaim ||
        !scratch->storage.ownerLedger.Empty() ||
        !scratch->playableTreeExecutor.ResetForReuse() ||
        (scratch->storage.variableControlRollbackSnapshotCaptured &&
         (scratch->storage.variableControlRollbackStage !=
              harken::EngineActionPlayStorage::VariableControlRollbackStage::ParentReleased ||
          scratch->storage.variableControlRollbackEdgeCount != 0))) return false;
    return true;
}

bool PrepareImmediateActionPlayScratchReset(harken::Engine& engine,
    harken::EngineActionPlayScratch* scratch, harken::Engine::NativeBackingReturnPlan* plan) noexcept {
    if (!plan) return false;
    *plan = {};
    // Resetting frees the queue records, so no registered entry may still point into them.
    for (std::uint32_t index = 0; scratch != nullptr && index < engine.initialQueueEntryDecisionOwnerCount; ++index)
        if (BorrowsInitialQueueCurrentFrom(
                engine.initialQueueEntryDecisionOwnersScratch[index], scratch->storage)) return false;
    return PrepareImmediateActionPlayScratchResourceReset(scratch) && engine.PrepareNativeBackingReturn(*scratch, plan);
}

bool CommitImmediateActionPlayScratchReset(harken::Engine& engine,
    harken::EngineActionPlayScratch* scratch, const harken::Engine::NativeBackingReturnPlan& plan) noexcept {
    // A deferred step can settle other owners after the preflight. Never use
    // saved destinations to reclaim a reused slot or a newly published attempt.
    return scratch && plan.Matches(engine, *scratch) && ResetImmediateActionPlayScratch(engine, scratch);
}

bool ResetImmediateActionPlayScratch(harken::Engine& engine,
    harken::EngineActionPlayScratch* scratch) noexcept {
    harken::Engine::NativeBackingReturnPlan plan;
    if (!PrepareImmediateActionPlayScratchReset(engine, scratch, &plan)) return false;
    auto& storage = scratch->storage;
    const bool producerReturned = storage.originalPendingVariableProducer.ForgetAfterOwnLoansReturned();
    assert(producerReturned);
    (void)producerReturned;
    if (storage.initialVariableCut.Valid()) {
        const bool released = storage.initialVariableService->ReleaseReadCut(storage.initialVariableCut);
        assert(released);
        (void)released;
        storage.initialVariableCut = {};
        storage.initialVariableService = nullptr;
    }
    storage.originalInvocationStorage.ForgetAfterScratchExit();
    storage.originalWorldNoPackPreparation.ForgetAfterScratchExit();
    storage.originalDeferredPackRecord = {};
    // A retained plan owns metadata only. Executable children move with the parent service.
    storage.scheduleAggregatePlan.reset();
    storage.scheduleChildren.reset();
    storage.schedulePreparedRoot = nullptr;
    storage.initialSelection = {};
    storage.selectionProducer = {};
    storage.musicSelection.Reset();
    storage.musicQueuePositions.clear();
    storage.musicPublicationOwners.clear();
    storage.musicPublicationCommits.clear();
    assert(storage.initialSelectionBatch.Empty());
    storage.ordinaryDeferredRollback = {};
    storage.deferredContainerOwner = {};
    storage.variableControlRollbackStage =
        harken::EngineActionPlayStorage::VariableControlRollbackStage::None;
    storage.variableControlRollbackSnapshotCaptured = false;
    storage.variableControlRollbackParent = {};
    storage.variableControlRollbackParentPartition = {};
    storage.retiredInitialVcArmCount = 0;
    storage.retiredInitialVcAttemptGeneration = 0;
    storage.initialVcExactCommandAttemptGeneration = 0;
    storage.initialVcExactCommandCount = 0;
    storage.initialVcRetirementEntry = {};
    storage.initialVcRetirementPrimary = {};
    storage.initialVcRetirementDecisionsOpen = false;
    storage.initialVcUnboundRetirementConsumed = false;
    for (std::uint32_t index = 0; index < scratch->frontierQueueCount; ++index) {
        storage.frontierQueues[index].current = {};
        storage.frontierQueues[index].binding = {};
        storage.frontierQueues[index].entryDecision = {};
    }
    engine.CommitNativeBackingReturn(*scratch, plan);
    storage.frontierQueues.ReleaseAfterSafeReset();
    std::fill(storage.variableControlScheduleOwned.begin(),
        storage.variableControlScheduleOwned.end(), std::uint8_t{0});
    engine.RecycleOrdinaryVoiceBackingAfterSafeReset(*scratch);
    std::destroy_at(scratch);
    std::construct_at(scratch, storage);
    storage.phase = harken::EngineFrontierAttemptPhase::Free;
    return true;
}

harken::EngineActionPlayScratch* AcquireFrontierAttempt(
    harken::Engine& engine, harken::EngineFrontierAttemptToken* token,
    bool preferHighSlots, bool needsContainerState) noexcept {
    if (token != nullptr) *token = {};
    for (std::uint32_t offset = 0; offset < engine.actionPlayScratch.size(); ++offset) {
        const auto index = preferHighSlots
            ? static_cast<std::uint32_t>(engine.actionPlayScratch.size() - 1u - offset)
            : offset;
        bool resetRequired = true;
        if (!engine.actionPlayScratch.IsConstructed(index)) {
            if (engine.actionPlayScratch.PreparedUseActive()) continue;
            // A newly constructed scratch and storage have no previous ownership to return.
            resetRequired = engine.actionPlayStorage.IsConstructed(index) ||
                engine.actionPlayScratch.HasPreparedBacking();
            if (!engine.EnsureActionPlaySlot(index, needsContainerState)) return nullptr;
        }
        auto& scratch = engine.actionPlayScratch[index];
        auto& storage = scratch.storage;
        if (storage.phase != harken::EngineFrontierAttemptPhase::Free) continue;
        if (storage.generation == UINT64_MAX) {
            storage.phase = harken::EngineFrontierAttemptPhase::Quarantined;
            continue;
        }
        const auto width = engine.BorrowedActionPlayWidth();
        if (width != 0 && !engine.FitsDeferredTree(storage, width)) continue;
        if (!engine.EnsureActionPlaySlot(index, needsContainerState)) return nullptr;
        if (!engine.ProtectActionPlayBackingForAcquire(index)) return nullptr;
        if (resetRequired && !ResetImmediateActionPlayScratch(engine, &scratch)) {
            storage.phase = harken::EngineFrontierAttemptPhase::CancelPending;
            continue;
        }
        ++storage.generation;
        if (!storage.ownerLedger.Begin(storage.generation)) {
            storage.phase = harken::EngineFrontierAttemptPhase::Quarantined;
            continue;
        }
        storage.ownerBatch = {&storage.ownerLedger, storage.generation};
        storage.rollbackSuccessor = {};
        storage.phase = harken::EngineFrontierAttemptPhase::Preparing;
        if (token != nullptr) *token = {index, storage.generation};
        return &scratch;
    }
    return nullptr;
}

harken::EngineActionPlayScratch* AcquireDeferredMusicAttempt(
    harken::Engine& engine, harken::EngineFrontierAttemptToken& token,
    bool leaf, VnResult& failure) noexcept {
    // The service pass can include unrelated failures. Only this slot's allocation
    // evidence distinguishes a physical failure from temporary pressure.
    harken::detail::LogicAllocCallScope allocation;
    auto* attempt = AcquireFrontierAttempt(engine, &token, leaf, !leaf);
    if (attempt == nullptr) {
        if (engine.runtimeRecreateRequired) failure = VN_RUNTIME_RECREATE_REQUIRED;
        else if (allocation.Failure().site != harken::detail::LogicAllocSite::None) failure = VN_OUT_OF_MEMORY;
        else failure = VN_BACKPRESSURE;
    }
    return attempt;
}

harken::EngineActionPlayScratch* FindFrontierAttempt(
    harken::Engine& engine, harken::EngineFrontierAttemptToken token) noexcept {
    if (!token.Valid() || !engine.actionPlayScratch.IsConstructed(token.slot)) return nullptr;
    auto& scratch = engine.actionPlayScratch[token.slot];
    return scratch.storage.generation == token.generation &&
            scratch.storage.phase != harken::EngineFrontierAttemptPhase::Free &&
            scratch.storage.phase != harken::EngineFrontierAttemptPhase::Quarantined
        ? &scratch
        : nullptr;
}

bool MatchesPrivateImmediateVcProducerChain(harken::Engine& engine,
    const harken::EngineImmediateEntryAttempt& attempt, bool issued) noexcept {
    bool ownedAttempt = false;
    for (std::uint32_t index = 0; index < engine.immediateEntryAttempts.size(); ++index) {
        if (&engine.immediateEntryAttempts[index] == &attempt) {
            ownedAttempt = true;
            break;
        }
    }
    if (!ownedAttempt) return false;
    const auto count = attempt.privateVcProducerCount;
    const auto* head = FindFrontierAttempt(engine, attempt.privateVcProducerHead);
    const bool acceptedOriginals = head != nullptr && head->privateInitialVcPageCohort.laneAcceptedOriginals;
    if (!attempt.active || !attempt.lane.Valid() || attempt.root == 0 ||
        attempt.generation == 0 || count == 0 || count > engine.actionPlayScratch.size() ||
        !attempt.privateVcProducerHead.Valid() ||
        (!acceptedOriginals && (static_cast<std::uint64_t>(count) * 3u != attempt.originalLaneDemand.groups ||
         static_cast<std::uint64_t>(count) * 3u + attempt.originalLaneDemand.members !=
            attempt.originalLaneDemand.events)))
        return false;
    if (issued && (attempt.producerSlot != attempt.privateVcProducerHead.slot ||
        attempt.producerGeneration != attempt.privateVcProducerHead.generation)) return false;
    auto token = attempt.privateVcProducerHead;
    std::uint32_t firstMember = 0;
    std::uint64_t ownedGroups = 0;
    for (std::uint32_t index = 0; index < count; ++index) {
        const auto* scratch = FindFrontierAttempt(engine, token);
        if (scratch == nullptr || scratch->row == nullptr) return false;
        const auto& held = scratch->privateInitialVcPageCohort;
        const auto& row = *scratch->row;
        if (held.backing != harken::EngineActionPlayScratch::PrivateInitialVcPageCohort::Backing::ImmediateLane ||
            held.laneAcceptedOriginals != acceptedOriginals ||
            held.rootProducerGeneration != attempt.generation || held.cohortRoot != attempt.root ||
            held.attemptGeneration != token.generation || !held.laneEntry.Valid() ||
            held.laneEntry.attempt != token.generation || held.laneEntryOrdinal != index ||
            !held.laneMembersDeclared || held.laneFirstMemberOrdinal != firstMember ||
            held.laneMemberCount == 0 || held.laneMemberCount > held.laneMemberManifests.size() ||
            held.laneMemberCount > attempt.originalLaneDemand.members - firstMember ||
            held.originalLane.slot != attempt.lane.slot ||
            held.originalLane.generation != attempt.lane.generation ||
            held.originalLaneDemand.members != attempt.originalLaneDemand.members ||
            held.originalLaneDemand.groups != attempt.originalLaneDemand.groups ||
            held.originalLaneDemand.events != attempt.originalLaneDemand.events ||
            held.originalLaneDemand.buckets != attempt.originalLaneDemand.buckets ||
            held.rootProducerPartition.slot != row.partition.slot ||
            held.rootProducerPartition.generation != row.partition.generation ||
            held.rootProducerInvocationGeneration != row.invocationGeneration ||
            !row.BelongsToImmediateCohort(attempt.root) ||
            held.laneEntry.owner.child != row.ownerInstance ||
            held.laneEntry.owner.childEpoch != row.ownerEpoch ||
            held.laneEntry.owner.invocation != row.rootInstance ||
            held.laneEntry.owner.serviceSlot != row.identity.slot ||
            held.laneEntry.owner.serviceGeneration != row.identity.generation ||
            engine.ResolvePlayableService(row.identity, row.ownerInstance, row.ownerEpoch) != &row ||
            !engine.immediateActionLane.MatchesPrivateEntryAssociation(attempt.lane,
                attempt.root, held.laneEntryOrdinal, held.laneEntry)) return false;
        if (issued && (!scratch->variableControlCommitted ||
            !MatchesPrivateImmediateEntryReceiver(engine, row) ||
            !(row.privateImmediateEntry.entry == held.laneEntry) ||
            row.privateImmediateEntry.ordinal != held.laneEntryOrdinal)) return false;
        firstMember += held.laneMemberCount;
        if (acceptedOriginals && (held.laneOwnedGroupCount < 2u ||
            held.laneOwnedGroupCount > scratch->storage.privateInitialVcLaneGroups.size())) return false;
        ownedGroups += held.laneOwnedGroupCount;
        token = held.rootProducerNext;
    }
    return token.slot == UINT32_MAX && token.generation == 0 &&
        firstMember == attempt.originalLaneDemand.members &&
        (!acceptedOriginals || ownedGroups == attempt.originalLaneDemand.groups);
}

void ClearPrivateImmediateVcProducerChain(harken::EngineImmediateEntryAttempt& attempt) noexcept {
    attempt.privateVcProducerHead = {};
    attempt.privateVcProducerCount = 0;
    attempt.privateVcPoolPublished = false;
}

bool BeginCancellingFrontierAttempt(harken::Engine& engine,
    harken::EngineActionPlayScratch& scratch) noexcept {
    auto& storage = scratch.storage;
    if (storage.phase == harken::EngineFrontierAttemptPhase::Published ||
        storage.phase == harken::EngineFrontierAttemptPhase::PublishedGroupReclaim) return false;
    storage.phase = harken::EngineFrontierAttemptPhase::CancelPending;
    // The cleanup can take several passes. Its commands are never sent, and as
    // long as they are reserved nobody else can stop or start anything.
    if (scratch.directCommandsReserved) {
        engine.commands.CancelReservedBatch(&scratch.directCommandReservation);
        scratch.directCommandsReserved = false;
    }
    const auto successor = storage.rollbackSuccessor;
    if (!successor.Valid()) return true;
    if (!engine.actionPlayStorage.IsConstructed(successor.slot)) return false;
    const auto& later = engine.actionPlayStorage[successor.slot];
    if (&later == &storage || later.generation < successor.generation) return false;
    // A newer generation can only have been acquired after the original was freed.
    if (later.generation > successor.generation) return true;
    const bool successorRetired =
        (later.phase == harken::EngineFrontierAttemptPhase::Free ||
         later.phase == harken::EngineFrontierAttemptPhase::Quarantined) &&
        later.ownerLedger.Empty();
    return successorRetired;
}

bool CanPublishDeferredAttemptRoot(harken::Engine& engine,
    const harken::EngineActionPlayScratch& parent, const harken::EngineActionPlayScratch& child,
    const harken::PlayableInstanceTable::PreparedParentLinksProof* original, bool deferred) noexcept {
    return deferred && original != nullptr && parent.playableTreeExecutor.CanPublishCommittedLinks() &&
        child.playableTreeExecutor.CanPublishCommittedLinks() &&
        original == parent.playableTreeExecutor.OriginalPreparedParentLinks(engine.playableInstances);
}

bool IsEmptySameProgramQueueFuture(const harken::EngineActionPlayScratch& scratch) noexcept {
    return scratch.queueFutureExecution && scratch.row != nullptr &&
        scratch.row->QueueFiling().queueSameProgramKey &&
        scratch.variableControlNestedQueueSuccessor.Handle() == 0 &&
        scratch.queueSuccessorVoiceStartCount == 0 && scratch.voiceStartCount == 0 &&
        scratch.playableTreeExecutor.PreparedInstanceCensusCount() == 0 &&
        scratch.playableTreeExecutor.ContainerReservationCount() == 0 &&
        scratch.queueFutureAttemptCount == 0 &&
        (scratch.storage.scheduleChildren == nullptr || scratch.storage.scheduleChildren->count == 0);
}

bool CanTransferFrontierQueueResponsibilitiesAfterLinks(harken::Engine& engine,
    const harken::EngineActionPlayScratch& scratch, bool privateLinks) noexcept {
    if (scratch.queueFutureAttemptCount > scratch.storage.queueFutureAttempts.size() ||
        scratch.queueFutureAttemptCount > scratch.storage.queueFutureOwners.size() ||
        scratch.frontierQueueCount > scratch.storage.frontierQueues.size()) return false;
    for (std::uint32_t index = 0; index < scratch.queueFutureAttemptCount; ++index) {
        const auto token = scratch.storage.queueFutureAttempts[index];
        if (!token.Valid()) continue;
        const auto* child = FindFrontierAttempt(engine, token);
        const auto& owner = scratch.storage.queueFutureOwners[index];
        if (child == nullptr || !child->queueFutureExecution ||
            FindFrontierAttempt(engine, child->queueFutureParent) != &scratch ||
            engine.ResolvePlayableService(child->continuationService) != child->row ||
            child->row == nullptr ||
            (child->storage.phase != harken::EngineFrontierAttemptPhase::PrivateCommitted &&
             child->storage.phase != harken::EngineFrontierAttemptPhase::Published) ||
            !child->storage.ownerLedger.CanTransfer(child->storage.generation) ||
            !(privateLinks && !IsEmptySameProgramQueueFuture(*child) ? child->playableTreeExecutor.CanPublishCommittedLinks()
                : child->playableTreeExecutor.CanReleasePublishedOwnership()) ||
            !child->storage.originalPendingVariableProducer.ReclaimReady() ||
            owner.engine != &engine || !owner.committed ||
            owner.child.slot != token.slot || owner.child.generation != token.generation ||
            owner.parent.slot != child->queueFutureParent.slot ||
            owner.parent.generation != child->queueFutureParent.generation ||
            (privateLinks && !IsEmptySameProgramQueueFuture(*child) ? !CanPublishDeferredAttemptRoot(engine, scratch, *child,
                owner.originalParentLinks, owner.rootLinkDeferred)
                : owner.rootLinkDeferred || owner.originalParentLinks != nullptr) ||
            child->actionResourceOwnerContext.groupSlicesCommitted > child->queueCommittedGroupSlices.size()) return false;
        harken::Engine::NativeBackingReturnPlan backingTransfer;
        if (!engine.PrepareNativeBackingReturn(*child, &backingTransfer)) return false;
        for (std::uint32_t slice = 0; slice < child->actionResourceOwnerContext.groupSlicesCommitted; ++slice)
            if (!engine.timelinePool.CanReleaseCommittedScheduleGroupSliceOwnership(child->queueCommittedGroupSlices[slice]))
                return false;
        for (std::uint32_t prior = 0; prior < index; ++prior)
            if (scratch.storage.queueFutureAttempts[prior].slot == token.slot &&
                scratch.storage.queueFutureAttempts[prior].generation == token.generation) return false;
        const auto& queue = *child->row;
        if (child->variableControlNestedQueueSuccessor.Handle() != 0) {
            const auto successor = engine.playableInstances.Classify(child->variableControlNestedQueueSuccessor.Handle());
            if (!successor.live || successor.parent != queue.ownerInstance ||
                successor.scheduleEpoch != child->variableControlNestedQueueSuccessor.ScheduleEpoch()) return false;
        }
        if (queue.QueueFiling().queueConditional.Valid() && !queue.queueContinuationPrepared && queue.pendingFutureCount == UINT32_MAX)
            return false;
        if (queue.QueueFiling().queueSuccessorProgramBank != child->queueFutureProgramBank ||
            (queue.QueueFiling().queueSuccessorProgramBank != nullptr && !queue.QueueFiling().queueSuccessorProgramBank->occupied)) return false;
    }
    for (std::uint32_t index = 0; index < scratch.frontierQueueCount; ++index) {
        const auto& current = scratch.storage.frontierQueues[index].current;
        if (!current.canonicalInitial) continue;
        const auto* queue = engine.ResolvePlayableService(current.service);
        if (queue == nullptr || queue->QueuePayload().privateInitialQueueCurrent != &current ||
            current.canonicalProgress != harken::EngineInitialQueueDecisionProgress::PrivateOpen ||
            !SameCanonicalDecision(queue->QueueFiling().queueDecision, current.canonicalDecision) ||
            !SameCanonicalDecision(queue->initialQueueEntryDecision, current.canonicalDecision) ||
            queue->QueueFiling().queueSuccessorProgramBank == nullptr || !queue->QueueFiling().queueSuccessorProgramBank->occupied) return false;
    }
    return true;
}

bool CanTransferFrontierQueueResponsibilities(harken::Engine& engine,
    const harken::EngineActionPlayScratch& scratch) noexcept {
    return CanTransferFrontierQueueResponsibilitiesAfterLinks(engine, scratch, false);
}

bool TransferFrontierQueueFutureResponsibilities(harken::Engine& engine,
    harken::EngineActionPlayScratch& scratch) noexcept {
    for (std::uint32_t index = 0; index < scratch.queueFutureAttemptCount; ++index) {
        auto& token = scratch.storage.queueFutureAttempts[index];
        if (!token.Valid()) continue;
        auto* child = FindFrontierAttempt(engine, token);
        if (child == nullptr || !child->queueFutureExecution ||
            child->queueFutureParent.generation != scratch.storage.generation ||
            engine.ResolvePlayableService(child->continuationService) != child->row ||
            (child->storage.phase != harken::EngineFrontierAttemptPhase::PrivateCommitted &&
             child->storage.phase != harken::EngineFrontierAttemptPhase::Published) ||
            !child->storage.ownerLedger.CanTransfer(child->storage.generation)) return false;
        if (scratch.storage.queueFutureOwners[index].rootLinkDeferred ||
            scratch.storage.queueFutureOwners[index].originalParentLinks != nullptr) return false;
        child->storage.phase = harken::EngineFrontierAttemptPhase::Published;
        auto& resources = child->actionResourceOwnerContext;
        while (resources.groupSlicesCommitted != 0) {
            auto& slice = child->queueCommittedGroupSlices[resources.groupSlicesCommitted - 1u];
            if (!engine.timelinePool.ReleaseCommittedScheduleGroupSliceOwnership(&slice)) return false;
            --resources.groupSlicesCommitted;
        }
        auto& queue = *child->row;
        if (child->variableControlNestedQueueSuccessor.Handle() != 0) {
            const auto successor = engine.playableInstances.Classify(
                child->variableControlNestedQueueSuccessor.Handle());
            if (!successor.live || successor.parent != queue.ownerInstance ||
                successor.scheduleEpoch != child->variableControlNestedQueueSuccessor.ScheduleEpoch()) return false;
            queue.variableControlNestedQueueSuccessorInstance =
                child->variableControlNestedQueueSuccessor.Handle();
            queue.variableControlNestedQueueSuccessorEpoch =
                child->variableControlNestedQueueSuccessor.ScheduleEpoch();
            queue.variableControlNestedQueueSuccessorOrdinal =
                child->variableControlNestedQueueSuccessorOrdinal;
        }
        if (queue.QueueFiling().queueConditional.Valid() && !queue.queueContinuationPrepared) {
            queue.queueContinuationPrepared = true;
            ++queue.pendingFutureCount;
        }
        if (queue.QueueFiling().queueSuccessorProgramBank != nullptr) {
            queue.QueueFiling().queueSuccessorProgramBank->groups[0] = queue.QueueFiling().queueArmGroup;
            queue.QueueFiling().queueSuccessorProgramBank->transition = queue.QueueFiling().queueTransition;
            queue.QueueFiling().queueSuccessorProgramBank->heldByOwner = true;
            queue.QueueFiling().queueSuccessorProgramBank->published = !queue.queueTimingPending;
        }
        harken::Engine::NativeBackingReturnPlan nativeTransfer;
        if (!engine.PrepareNativeBackingReturn(*child, &nativeTransfer)) return false;
        for (std::uint32_t serviceIndex = 0; serviceIndex < child->frontierServiceCount; ++serviceIndex) {
            auto* service = engine.ResolvePlayableService(child->storage.frontierServices[serviceIndex].service);
            if (service == nullptr || !engine.playablePartitions.Publish(service->partition, service->identity)) return false;
            service->actionPrepared = false;
        }
        if (!child->playableTreeExecutor.ReleasePublishedOwnership() ||
            !child->storage.ownerLedger.Transfer(child->storage.generation)) return false;
        if (!engine.CommitNativeBackingTransferEnd(*child, nativeTransfer)) return false;
        if (!child->storage.originalPendingVariableProducer.ReclaimReady()) return false;
        child->pendingVariableReplacementTopology.ReturnOriginalLifetimes();
        child->storage.phase = harken::EngineFrontierAttemptPhase::Free;
        token = {};
        scratch.storage.queueFutureOwners[index] = {};
    }
    return true;
}

void TransferFrontierQueueCurrentResponsibilities(harken::Engine& engine,
    harken::EngineActionPlayScratch& scratch) noexcept {
    for (std::uint32_t index = 0; index < scratch.frontierQueueCount; ++index) {
        auto& queueOwner = scratch.storage.frontierQueues[index];
        auto& current = queueOwner.current;
        if (current.canonicalInitial) {
            auto* queue = engine.ResolvePlayableService(current.service);
            assert(queue != nullptr && queue->QueuePayload().privateInitialQueueCurrent == &current);
            queue->QueuePayload().privateInitialQueueCurrent = nullptr;
            current.canonicalProgress = harken::EngineInitialQueueDecisionProgress::Transferred;
        }
        // The committed decision now belongs to the service, not this scratch alias.
        queueOwner.entryDecision = {};
    }
}

bool TransferFrontierAttempt(harken::Engine& engine,
    harken::EngineActionPlayScratch& scratch) noexcept {
    if (scratch.storage.phase != harken::EngineFrontierAttemptPhase::Published) return false;
    if (!scratch.storage.initialSelectionBatch.Empty()) {
        if (scratch.row == nullptr || !scratch.row->pendingImmediateEntry) return false;
        if (scratch.variableControlCommitted) {
            const auto* receiver = engine.PreparedPendingVariableGroupFor(scratch.storage);
            if (receiver == nullptr || receiver->Empty()) return false;
        } else {
            const auto* receiver = engine.PendingOrdinarySelectionFor(scratch.storage);
            if (receiver == nullptr || receiver->accepted ||
                !engine.MatchesPendingOrdinarySelection(*receiver, scratch.storage, *scratch.row)) return false;
        }
    }
    if (!CanTransferScheduleChildResponsibilities(engine, scratch, 0) ||
        !TransferScheduleChildResponsibilities(engine, scratch) ||
        !CanTransferFrontierQueueResponsibilities(engine, scratch) ||
        !TransferFrontierQueueFutureResponsibilities(engine, scratch)) return false;
    if (!scratch.storage.ownerLedger.Empty() &&
        !scratch.storage.ownerLedger.CanTransfer(scratch.storage.generation)) return false;
    if (scratch.frontierPrimary.Valid() &&
        !engine.timelinePool.ReleaseCommittedScheduleGroupSliceOwnership(&scratch.frontierPrimary)) return false;
    while (scratch.variableControlInitialCommittedSliceCount != 0) {
        auto& slice = scratch.variableControlInitialCommittedSlices[
            scratch.variableControlInitialCommittedSliceCount - 1u];
        if (!engine.timelinePool.ReleaseCommittedScheduleGroupSliceOwnership(&slice)) return false;
        --scratch.variableControlInitialCommittedSliceCount;
    }
    if (scratch.frontierOwnerBatchRegistered &&
        scratch.storage.initialSelection.preparation.mode == harken::EngineSelectionPreparationMode::Legacy) {
        for (std::uint32_t index = 0; index < scratch.selectionPlayCount; ++index) {
            auto& context = scratch.selectionOwnerContexts[index];
            if (!context.committed || context.table->FinalizeCommittedPlay(context.token) !=
                    harken::SelectionMemoryStatusV1::Ok) return false;
            context.committed = false;
        }
        scratch.selectionPlayCount = 0;
    }
    if (scratch.frontierInitialChild.Valid()) {
        auto* child = engine.ResolvePlayableService(scratch.frontierInitialChild);
        auto* resource = scratch.frontierResourceService.Valid()
            ? engine.ResolvePlayableService(scratch.frontierResourceService) : child;
        if (scratch.row == nullptr || child == nullptr || resource == nullptr) return false;
        TransferFrontierLeafResource(engine, *scratch.row, *resource);
        scratch.row->frontierChildService = PlayableServiceReference(*child);
        if (!ForwardPlainInitialQueuePending(engine, *scratch.row, *resource)) return false;
        scratch.frontierInitialChild = {};
        scratch.frontierResourceService = {};
    }
    PublishPlayableServiceOwnership(engine, scratch.row);
#if defined(HARKEN_TEST_CORE_INJECTION)
    if (scratch.storage.deferredContainerOwner.active &&
        engine.forceDeferredFrontierPostHelperFailureForTest) {
        engine.forceDeferredFrontierPostHelperFailureForTest = false;
        return false;
    }
#endif
    for (std::uint32_t index = 0; index < scratch.frontierServiceCount; ++index) {
        auto* service = engine.ResolvePlayableService(scratch.storage.frontierServices[index].service);
        if (service == nullptr || !engine.playablePartitions.Publish(service->partition, service->identity))
            return false;
        service->actionPrepared = false;
    }
    if (scratch.playableTreeExecutor.Committed() &&
        !scratch.playableTreeExecutor.ReleasePublishedOwnership()) return false;
    if (!scratch.storage.ownerLedger.Empty() &&
        !scratch.storage.ownerLedger.CanTransfer(scratch.storage.generation)) return false;
    if (!scratch.storage.ownerLedger.Empty() &&
        !scratch.storage.ownerLedger.Transfer(scratch.storage.generation)) return false;
    TransferFrontierQueueCurrentResponsibilities(engine, scratch);
    if (!engine.AcceptPendingVariableGroup(scratch)) return false;
    const bool pendingOrdinarySelection = !scratch.storage.initialSelectionBatch.Empty();
    if (pendingOrdinarySelection && !engine.AcceptPendingOrdinarySelection(scratch)) return false;
    const bool pendingVariableControl = scratch.row != nullptr &&
        scratch.row->pendingImmediateEntry && scratch.variableControlCommitted;
    if (!pendingVariableControl && !pendingOrdinarySelection &&
        !scratch.storage.originalPendingVariableProducer.ReclaimReady()) return false;
    scratch.storage.phase = pendingVariableControl || pendingOrdinarySelection
        ? harken::EngineFrontierAttemptPhase::PrivateCommitted
        : harken::EngineFrontierAttemptPhase::Free;
    return true;
}

bool ResolveScheduleChildAttemptOwner(harken::EngineScheduleChildAttemptOwnerContext& context,
    harken::EngineActionPlayScratch** outParent, harken::EngineActionPlayScratch** outChild,
    harken::EnginePlayableServiceRow** outParentService,
    harken::EnginePlayableServiceRow** outEntry) noexcept {
    if (context.engine == nullptr || context.record == nullptr) return false;
    auto& engine = *context.engine;
    auto* parent = FindFrontierAttempt(engine, context.parent);
    auto* child = FindFrontierAttempt(engine, context.child);
    auto* service = engine.ResolvePlayableService(context.parentService);
    auto* entry = engine.ResolvePlayableService(context.record->service);
    if (parent == nullptr || child == nullptr || parent->row == nullptr || child->row == nullptr ||
        service == nullptr || entry == nullptr ||
        !harken::Engine::SameSelectionServiceReference(entry->parentService, context.parentService) ||
        service->invocation != parent->row->invocation ||
        service->invocationGeneration != parent->row->invocationGeneration ||
        entry->invocation != service->invocation || entry->invocationGeneration != service->invocationGeneration)
        return false;
    bool ownsRecord = service->scheduleTerminalChild.get() == context.record;
    if (service->scheduleAggregate != nullptr)
        ownsRecord = ownsRecord || !service->scheduleAggregate->VisitChildren([&](const auto& record) noexcept {
            return &record != context.record;
        });
    if (service->scheduleVariableChildren != nullptr)
        for (auto& record : *service->scheduleVariableChildren)
            ownsRecord = ownsRecord || &record == context.record;
    if (!ownsRecord) return false;
    *outParent = parent;
    *outChild = child;
    *outParentService = service;
    *outEntry = entry;
    return true;
}

bool ValidateScheduleChildAttemptOwner(void* opaque) noexcept {
    auto* context = static_cast<harken::EngineScheduleChildAttemptOwnerContext*>(opaque);
    if (context == nullptr || context->committed) return false;
    harken::EngineActionPlayScratch* parent = nullptr;
    harken::EngineActionPlayScratch* child = nullptr;
    harken::EnginePlayableServiceRow* service = nullptr;
    harken::EnginePlayableServiceRow* entry = nullptr;
    if (!ResolveScheduleChildAttemptOwner(*context, &parent, &child, &service, &entry) || !child->prepared ||
        child->storage.phase != harken::EngineFrontierAttemptPhase::Preparing ||
        !child->playableTreeExecutor.Validate()) return false;
    const auto& tree = child->playableTreeExecutor;
    for (std::size_t index = 0; index < tree.PreparedInstanceCensusCount(); ++index) {
        const auto* token = tree.PreparedInstanceCensusToken(index);
        if (token != nullptr && token->Handle() == entry->ownerInstance)
            return token->Valid() && token->Parent() == service->ownerInstance &&
                token->ScheduleEpoch() == entry->ownerEpoch;
    }
    return false;
}

bool CancelScheduleChildSignalAdmission(harken::Engine& engine,
    const harken::EngineScheduleChildAttemptOwnerContext& context) noexcept {
    if (!context.queueSignalAdmissionOwner.Valid()) return true;
    auto* root = FindFrontierAttempt(engine, context.queueSignalAdmissionOwner);
    auto* parent = FindFrontierAttempt(engine, context.parent);
    auto* child = FindFrontierAttempt(engine, context.child);
    const auto sameForest = [&](const harken::EngineActionPlayScratch* attempt) noexcept {
        return attempt != nullptr &&
            attempt->initialNativeForestOwner.slot == context.queueSignalAdmissionOwner.slot &&
            attempt->initialNativeForestOwner.generation == context.queueSignalAdmissionOwner.generation;
    };
    if (!sameForest(root) || !sameForest(parent) || !sameForest(child) ||
        !root->initialForestPublication ||
        (!root->continuationExecution && !IsInitialQueueRootForest(engine, *root)) ||
        (root->storage.phase != harken::EngineFrontierAttemptPhase::Preparing &&
         root->storage.phase != harken::EngineFrontierAttemptPhase::PrivateCommitted &&
         root->storage.phase != harken::EngineFrontierAttemptPhase::CancelPending)) return false;
    auto* signal = root->initialQueueSignalAdmission.get();
    bool ownsContext = false;
    if (!VisitPrivateInitialForest(engine, *root, [&](auto& attempt) noexcept {
            if (&attempt != parent || attempt.storage.scheduleChildren == nullptr) return true;
            const auto& children = *attempt.storage.scheduleChildren;
            if (children.count > children.owners.size()) return false;
            for (std::uint32_t index = 0; index < children.count; ++index)
                ownsContext = ownsContext || &children.owners[index] == &context;
            return true;
        }) || !ownsContext) return false;
    if (signal != nullptr && signal->committed.Valid() &&
        (!engine.timelinePool.MatchesCommittedScheduleGroupSlice(signal->committed, signal->group) ||
         !engine.timelinePool.PrivateScheduleGroupBindable(signal->group))) return false;
    // PlayableTreeExecutor cancels a failed child before returning to the root.
    // Consume the still-private original group before that child can drop an arm.
    return SealPrivateInitialForest(engine, *root) &&
        CancelInitialQueueSignalAdmission(engine, *root) && CancelNativeEntryForestAdmissions(engine, *root);
}

bool CancelScheduleChildAttemptOwner(void* opaque) noexcept {
    auto* context = static_cast<harken::EngineScheduleChildAttemptOwnerContext*>(opaque);
    if (context == nullptr || context->engine == nullptr) return false;
    auto& engine = *context->engine;
    if (context->child.Valid()) {
        auto* child = FindFrontierAttempt(engine, context->child);
        if (child == nullptr || !CancelScheduleChildSignalAdmission(engine, *context)) return false;
        const bool released = ReleaseImmediateActionPlay(engine, child, nullptr);
        // Preparation can fail before the child acquires any native owner.
        // The general release then resets that exact scratch but reports no reservation.
        const bool emptyChildReset = child->storage.generation == context->child.generation &&
            child->storage.phase == harken::EngineFrontierAttemptPhase::Free &&
            child->storage.ownerLedger.Empty() && child->row == nullptr &&
            !child->instance.Valid() && !child->packLeaseOwned && !child->packLeaseBorrowed;
        if (!released && !emptyChildReset) return false;
        context->child = {};
    }
    if (context->occurrence.generation != 0) {
        harken::EngineActionPlayScratch::PreparedOccurrenceOwnerContext occurrence{
            &engine.timelineOccurrences, &context->occurrence, &context->occurrencePrepared};
        occurrence.observedCompletionBlockSequence = engine.mixer.BlocksRendered();
        if (!CancelPreparedOccurrenceOwner(&occurrence)) return false;
    }
    context->committed = false;
    context->rootLinkDeferred = false;
    context->originalParentLinks = nullptr;
    context->queueSignalAdmissionOwner = {};
    return true;
}

bool CommitScheduleChildAttemptOwner(void* opaque, std::uint64_t sequence) noexcept {
    auto* context = static_cast<harken::EngineScheduleChildAttemptOwnerContext*>(opaque);
    if (!ValidateScheduleChildAttemptOwner(context)) return false;
    auto& engine = *context->engine;
    harken::EngineActionPlayScratch* parent = nullptr;
    harken::EngineActionPlayScratch* child = nullptr;
    harken::EnginePlayableServiceRow* service = nullptr;
    harken::EnginePlayableServiceRow* entry = nullptr;
    if (!ResolveScheduleChildAttemptOwner(*context, &parent, &child, &service, &entry)) return false;
    if (context->occurrence.generation != 0) {
        if (!context->occurrencePrepared ||
            !engine.timelineOccurrences.CommitPreparedAcquire(context->occurrence)) return false;
        context->occurrencePrepared = false;
        if (!engine.timelineOccurrences.Advance(context->occurrence,
                harken::OccurrenceStage::Active)) return false;
    }
    if (!CommitInitialPlayableAttempt(engine, *child, sequence, 0, false, nullptr,
            !parent->playableTreeExecutor.DefersCurrentCommitLinks())) return false;
    const auto actual = engine.playableInstances.Classify(entry->ownerInstance);
    const auto actualParent = engine.playableInstances.Classify(service->ownerInstance);
    if (!actual.live || actual.parent != service->ownerInstance ||
        actual.scheduleEpoch != entry->ownerEpoch || !actualParent.live ||
        actualParent.scheduleEpoch != service->ownerEpoch) return false;
    if (parent->playableTreeExecutor.ParentLinkProofHeld()) {
        const auto* links = parent->playableTreeExecutor.OriginalPreparedParentLinks(engine.playableInstances);
        if (links == nullptr || context->originalParentLinks != links) return false;
        context->rootLinkDeferred = true;
    } else {
        if (context->originalParentLinks != nullptr ||
            !engine.playableInstances.PublishPreparedLink(entry->ownerInstance)) return false;
    }
    context->committed = true;
    return true;
}

bool PublishCommittedScheduleChildLinks(harken::Engine& engine,
    harken::EngineActionPlayScratch& parent) noexcept {
    if (parent.storage.scheduleChildren == nullptr) return true;
    auto& children = *parent.storage.scheduleChildren;
    if (children.count > children.owners.size() || parent.playableTreeExecutor.ParentLinkProofHeld()) return false;
    for (std::uint32_t index = 0; index < children.count; ++index) {
        auto& owner = children.owners[index];
        harken::EngineActionPlayScratch* actualParent = nullptr;
        harken::EngineActionPlayScratch* child = nullptr;
        harken::EnginePlayableServiceRow* service = nullptr;
        harken::EnginePlayableServiceRow* entry = nullptr;
        if (!owner.committed ||
            !ResolveScheduleChildAttemptOwner(owner, &actualParent, &child, &service, &entry) ||
            actualParent != &parent || child->storage.phase != harken::EngineFrontierAttemptPhase::PrivateCommitted)
            return false;
        if (!owner.rootLinkDeferred) continue;
        const auto actual = engine.playableInstances.Classify(entry->ownerInstance);
        if (!actual.live || actual.parent != service->ownerInstance || actual.scheduleEpoch != entry->ownerEpoch ||
            owner.originalParentLinks == nullptr ||
            !engine.playableInstances.PublishPreparedLink(entry->ownerInstance)) return false;
        owner.rootLinkDeferred = false;
        owner.originalParentLinks = nullptr;
    }
    return true;
}

bool CanTransferScheduleChildResponsibilitiesAfterLinks(harken::Engine& engine,
    harken::EngineActionPlayScratch& parent, bool privateLinks, std::size_t depth) noexcept {
    if (depth >= engine.actionPlayScratch.size()) return false;
    if (parent.storage.scheduleChildren == nullptr) return true;
    auto& children = *parent.storage.scheduleChildren;
    if (parent.row == nullptr || children.count > children.owners.size()) return false;
    for (std::uint32_t index = 0; index < children.count; ++index) {
        auto& owner = children.owners[index];
        harken::EngineActionPlayScratch* actualParent = nullptr;
        harken::EngineActionPlayScratch* child = nullptr;
        harken::EnginePlayableServiceRow* service = nullptr;
        harken::EnginePlayableServiceRow* entry = nullptr;
        if (!owner.committed || (!privateLinks && (owner.rootLinkDeferred || owner.originalParentLinks != nullptr)) ||
            !ResolveScheduleChildAttemptOwner(owner, &actualParent, &child, &service, &entry) ||
            actualParent != &parent ||
            child->storage.phase != harken::EngineFrontierAttemptPhase::PrivateCommitted ||
            child->row->pendingImmediateEntry || !child->storage.ownerLedger.CanTransfer(child->storage.generation) ||
            !(privateLinks ? CanPublishDeferredAttemptRoot(engine, parent, *child,
                owner.originalParentLinks, owner.rootLinkDeferred)
                : child->playableTreeExecutor.CanReleasePublishedOwnership()) ||
            !CanTransferFrontierQueueResponsibilitiesAfterLinks(engine, *child, privateLinks) ||
            !CanTransferScheduleChildResponsibilitiesAfterLinks(engine, *child, privateLinks, depth + 1u)) return false;
        harken::Engine::NativeBackingReturnPlan transfer;
        if (!engine.PrepareNativeBackingReturn(*child, &transfer)) return false;
    }
    return true;
}

bool CanTransferScheduleChildResponsibilities(harken::Engine& engine,
    harken::EngineActionPlayScratch& parent, std::size_t depth) noexcept {
    return CanTransferScheduleChildResponsibilitiesAfterLinks(engine, parent, false, depth);
}

bool TransferScheduleChildResponsibilities(harken::Engine& engine,
    harken::EngineActionPlayScratch& parent) noexcept {
    if (!CanTransferScheduleChildResponsibilities(engine, parent)) return false;
    if (parent.storage.scheduleChildren == nullptr) return true;
    auto& children = *parent.storage.scheduleChildren;
    for (std::uint32_t index = 0; index < children.count; ++index) {
        auto& owner = children.owners[index];
        auto* child = FindFrontierAttempt(engine, owner.child);
        harken::Engine::NativeBackingReturnPlan transfer;
        if (!engine.PrepareNativeBackingReturn(*child, &transfer)) return false;
        child->storage.phase = harken::EngineFrontierAttemptPhase::Published;
        if (!TransferFrontierAttempt(engine, *child)) return false;
        if (!engine.CommitNativeBackingTransferEnd(*child, transfer)) return false;
        if (child->packLeaseBorrowed && !child->packLeaseOwned &&
            !ReleaseImmediateActionPlayableLease(engine, child, true)) return false;
        if (!ResetImmediateActionPlayScratch(engine, child)) return false;
        // The actual service now owns the clip occurrence through its stable record.
        owner.record->lifecycleOwned = true;
        owner = {};
    }
    children.count = 0;
    if (parent.row->scheduleAggregate != nullptr) parent.row->scheduleAggregate->committed = true;
    return true;
}

bool ReleaseCancelledFrontierServices(harken::Engine& engine,
    harken::EngineActionPlayScratch& scratch) noexcept {
    while (scratch.frontierServiceCount != 0) {
        const auto reference = scratch.storage.frontierServices[scratch.frontierServiceCount - 1u].service;
        if (scratch.storage.variableControlRollbackSnapshotCaptured &&
            scratch.storage.variableControlRollbackStage ==
                harken::EngineActionPlayStorage::VariableControlRollbackStage::Captured) {
            bool nested = false;
            for (const auto& child : scratch.variableControlNestedServices) {
                if (child.token == reference.token &&
                    child.invocationGeneration == reference.invocationGeneration &&
                    child.owner == reference.owner && child.epoch == reference.epoch) {
                    nested = true;
                    break;
                }
            }
            if (nested) {
                --scratch.frontierServiceCount;
                continue;
            }
        }
        auto* service = engine.ResolvePlayableService(reference);
        if (service == nullptr) return false;
        if (ResetPlayableStartRow(engine, *service, &scratch) !=
            PlayableStartResetResult::Released) return false;
        if (engine.ResolvePlayableService(reference) != nullptr) return false;
        ForgetReleasedVariableControlRollbackChild(scratch, reference);
        --scratch.frontierServiceCount;
    }
    scratch.frontierInitialChild = {};
    scratch.frontierResourceService = {};
    return true;
}

void ReconcileVariableFutureInvalidation(harken::Engine& engine,
    harken::EnginePlayableServiceRow& row) noexcept {
    if (!row.frontierLifetimeEntry.Valid() || !row.variableControlInstance.Valid() ||
        row.controlLifecycle != harken::PlayableControlLifecycle::Active ||
        (!row.variableControlDiscreteRetargetPrepared && !row.variableControlRetargetPrepared)) return;
    auto& groups = engine.timelineGroupCaptureScratch;
    const auto count = engine.timelinePool.CaptureLiveScheduleGroups(groups.data(), groups.size());
    if (count > groups.size()) {
engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
        return;
    }
    for (std::size_t index = 0; index < count; ++index) {
        const auto& group = groups[index];
        const auto* binding = group.frontier;
        if (binding == nullptr || binding->role != harken::FrontierGroupRole::Future || group.lease == nullptr ||
            !(binding->entry == row.frontierLifetimeEntry) ||
            binding->operation.owner.child != row.ownerInstance || binding->operation.owner.childEpoch != row.ownerEpoch ||
            binding->variableSide.slot != row.variableControlInstance.slot ||
            binding->variableSide.generation != row.variableControlInstance.generation) continue;
        const bool discrete = binding->variableSide.side == 0;
        const auto decision = discrete ? row.VariablePayload().variableControlDiscreteRetargetDecision : row.VariablePayload().variableControlRetargetDecision;
        const bool superseded = discrete ? row.variableControlDiscreteRetargetSuperseded : row.variableControlRetargetSuperseded;
        if (superseded || group.identity.decision.slot != decision.slot ||
            group.identity.decision.generation != decision.generation) continue;
        const auto lease = group.lease->Capture();
        if (lease.state != harken::AudioSliceState::SliceInvalidated ||
            (lease.pendingReasonBits & ~harken::AudioSliceReasonSupersede) == 0) continue;
        if (engine.decisions.Invalidate(decision) == harken::DecisionInvalidationDisposition::DeferredByFrontier) return;
        // A newer write can invalidate an entrance, an exit or a weight
        // change after the previous decision retired. The applied bank
        // still identifies the side that must be restored.
        harken::VariableControlInstanceSnapshot controller{};
        if (lease.pendingReasonBits == harken::AudioSliceReasonCancel &&
            !(discrete ? row.variableControlDiscreteRetargetApplied : row.variableControlRetargetApplied) &&
            engine.variableControlInstances.Capture(row.variableControlInstance, &controller) &&
            (discrete ? controller.discrete : controller.continuous).lastApplied.Valid()) {
            if (discrete) row.variableControlDiscreteRetargetSuperseded = true;
            else row.variableControlRetargetSuperseded = true;
            WakePlayableServiceTree(engine, row);
            return;
        }
        row.phase = harken::EnginePlayableStartPhase::Cancelling;
        row.controlLifecycle = harken::PlayableControlLifecycle::FailingSourceActive;
        row.controlReason = (lease.pendingReasonBits & harken::AudioSliceReasonDeadline) != 0
            ? harken::PlayableControlReason::Deadline : harken::PlayableControlReason::StartRefused;
        row.pendingFutureCount = 0;
        WakePlayableServiceTree(engine, row);
        return;
    }
}

harken::EngineImmediateEntryAttempt* FindImmediateEntryAttempt(
    harken::Engine& engine, harken::ActionFiringHandle root) noexcept {
    if (root == 0 || engine.activeImmediateEntryAttemptCount == 0) return nullptr;
    for (std::uint32_t index = 0;
         index < engine.immediateEntryAttempts.size(); ++index) {
        auto& attempt = engine.immediateEntryAttempts[index];
        if (attempt.active && attempt.root == root) return &attempt;
    }
    return nullptr;
}

bool IsInitialRootQueueTimingOnlyCurrent(
    const harken::EnginePlayableServiceRow& row) noexcept {
    if (!row.queueMode || !row.HasFeatureArrays()) return false;
    const bool scalar = row.scheduleLeafCount == 0 && row.QueuePayload().queueCurrentScheduleLeafCount == 0 &&
        !row.QueuePayload().queueCurrentCompositeOwner.Valid() && row.activeLeafInstance != 0 &&
        harken::IsBoundKnownCompletionPredicate(row.QueuePayload().queueCurrentCompletion) &&
        harken::SameCompletionOwner(row.QueuePayload().queueCurrentCompletion.owner,
            harken::CompletionOwnerRef::Single(row.QueueFiling().queueDecision,
                row.QueuePayload().queueCurrentCompletion.playbackFactsRevision));
    const bool mixed = row.scheduleLeafCount == 1 && row.QueuePayload().queueCurrentScheduleLeafCount == 1 &&
        row.QueuePayload().queueCurrentCompositeOwner.Valid() &&
        (!row.hasZeroWorkCompletion || row.zeroWorkCompletionFrame == row.QueuePayload().queueCompletionFrame);
    return !row.parentService.Valid() &&
        row.identity.Valid() && row.partition.Valid() && row.InvocationValid() &&
        row.PendingImmediateCohortRoot() != 0 &&
        row.Invocation().actionFiring != 0 &&
        row.ownerInstance != 0 && row.ownerEpoch != 0 && row.queueInstance.Valid() &&
        row.queueTimingPending && row.queueDeferredNeedsFullPreparation &&
        row.queueSignalOnlyNoOverlap && !row.queueContinuationPrepared &&
        row.QueueFiling().queueDecision.Valid() && row.arm.Valid() && row.renderHandle != 0 &&
        row.QueuePayload().queueCurrentOccurrence.generation != 0 && (scalar || mixed) &&
        row.QueuePayload().queueCurrentProgramBank != nullptr && row.QueuePayload().queueCurrentProgramBank->occupied &&
        row.QueuePayload().queueCurrentProgramBank->programCount == 1 &&
        !row.QueuePayload().queueUnplacedCredit.Valid() && row.QueuePayload().queueUnplacedGroupCount == 0 &&
        row.QueuePayload().queueUnplacedTransactionCount == 0 &&
        row.QueueFiling().queueSuccessorProgramBank == nullptr && !row.QueueFiling().queueConditional.Valid() &&
        !row.QueueFiling().queueSuccessorArm.Valid() && row.variableControlNestedQueueSuccessorInstance == 0;
}

bool CaptureInitialRootQueueCurrentMutation(harken::Engine& engine,
    const harken::EnginePlayableServiceRow& row, harken::CompletionMutationBinding* out,
    harken::PlayableInstanceHandle* outLeaf) noexcept {
    if (out == nullptr) return false;
    if (!row.HasFeatureArrays()) {
        *out = {};
        if (outLeaf != nullptr) *outLeaf = row.activeLeafInstance;
        return true;
    }
    if (!row.QueuePayload().queueCurrentCompositeOwner.Valid()) {
        *out = {row.QueuePayload().queueCurrentOccurrence, row.QueuePayload().queueCurrentCompletion.owner};
        if (outLeaf != nullptr) *outLeaf = row.activeLeafInstance;
        return true;
    }
    harken::KnownScheduleLeafV1 leaf{};
    if (!engine.compositeCompletionOwners.CaptureLeaf(row.QueuePayload().queueCurrentCompositeOwner, 0, &leaf) &&
        !engine.compositeCompletionOwners.CapturePreparedLeaf(row.QueuePayload().queueCurrentCompositeOwner, 0, &leaf))
        return false;
    *out = {leaf.occurrence, leaf.predicate.owner};
    if (outLeaf != nullptr) {
        const auto base = StorageBasesForRow(engine, row).member;
        if (base >= engine.PlayableMemberCount()) return false;
        *outLeaf = engine.ReadPlayableMember(base).completion.leafInstance;
    }
    return true;
}

bool CaptureInitialRootQueueLedgerMutation(harken::Engine& engine,
    const harken::EnginePlayableServiceRow& row, harken::CompletionMutationBinding* out) noexcept {
    if (out == nullptr) return false;
    if (engine.ledger.CaptureCompletionMutationForRender(row.renderHandle, out)) return true;
    if (!row.actionPrepared) return false;
    const harken::EnginePreparedTimelineVoiceStart* held = nullptr;
    for (const auto& scratch : engine.actionPlayScratch) {
        if (!scratch.prepared || scratch.row != &row) continue;
        if (held != nullptr || scratch.instance.Handle() != row.ownerInstance ||
            scratch.instance.ScheduleEpoch() != row.ownerEpoch || scratch.voiceStartCount != 1u)
            return false;
        held = &scratch.voiceStarts[0];
    }
    harken::TimelineArmObservation arm{};
    harken::CompletionMutationBinding mutation{};
    if (held == nullptr || !held->prepared || !held->ledgerOwnershipHeld ||
        !held->voiceOwnershipHeld || !held->armOwnershipHeld ||
        held->renderHandle != row.renderHandle ||
        !harken::Engine::SameOriginalSingleArm(held->arm, row.arm) ||
        held->ledgerPreparation.identity.slot != held->ledgerSlot ||
        held->ledgerPreparation.renderHandle != row.renderHandle ||
        held->ledgerPreparation.parent.internalToken != row.rootInstance ||
        !engine.timelineArms.Observe(held->arm, &arm) || arm.state != harken::ArmState::Prepared ||
        (held->originalQueueSource != nullptr && !engine.HasOriginalCompositeLedgerCommit(*held)) ||
        !engine.ledger.CaptureCompletionMutationForSlot(held->ledgerSlot, &mutation) ||
        !harken::SameCompletionMutationBinding(mutation, held->ledgerPreparation.completionMutation))
        return false;
    *out = mutation;
    return true;
}

bool ValidateInitialRootQueueMixedCurrent(harken::Engine& engine,
    const harken::EnginePlayableServiceRow& row) noexcept {
    const auto bases = StorageBasesForRow(engine, row);
    const auto* currentProgram = ResolveQueueCurrentProgram(row, 0);
    if (!row.HasFeatureArrays() || !row.QueuePayload().queueCurrentCompositeOwner.Valid() || row.scheduleLeafCount != 1 ||
        row.QueuePayload().queueCurrentScheduleLeafCount != 1 || row.QueuePayload().queueCurrentScheduleBase != bases.member ||
        bases.member >= engine.PlayableMemberCount() ||
        currentProgram == nullptr ||
        bases.endpoint >= engine.PlayableEndpointCount() ||
        bases.paired >= engine.PlayablePairedCount()) return false;
    harken::CompositeCompletionOwnerInfo info{};
    harken::KnownScheduleLeafV1 leaf{};
    if ((!engine.compositeCompletionOwners.Capture(row.QueuePayload().queueCurrentCompositeOwner, &info) &&
         !engine.compositeCompletionOwners.CapturePrepared(row.QueuePayload().queueCurrentCompositeOwner, &info)) ||
        info.leafCount != 1 || info.aggregateRevision != 1 ||
        info.composedOccurrence.slot != row.QueuePayload().queueCurrentOccurrence.slot ||
        info.composedOccurrence.generation != row.QueuePayload().queueCurrentOccurrence.generation ||
        (!engine.compositeCompletionOwners.CaptureLeaf(row.QueuePayload().queueCurrentCompositeOwner, 0, &leaf) &&
         !engine.compositeCompletionOwners.CapturePreparedLeaf(row.QueuePayload().queueCurrentCompositeOwner, 0, &leaf)) ||
        !harken::IsBoundKnownCompletionPredicate(leaf.predicate) ||
        !harken::SameCompletionOwner(leaf.predicate.owner,
            harken::CompletionOwnerRef::Composite(row.QueuePayload().queueCurrentCompositeOwner,
                leaf.predicate.playbackFactsRevision)) ||
        leaf.absoluteLeafStartFrame != row.startFrame ||
        leaf.predicate.absoluteLogicalStartFrame != row.startFrame ||
        leaf.predicate.absoluteLogicalCompleteFrame != info.absoluteLogicalCompleteFrame) return false;
    // A single Track or Segment can end on its Source or on a later logical boundary.
    if (row.hasZeroWorkCompletion) {
        if (info.absoluteLogicalCompleteFrame >= row.zeroWorkCompletionFrame ||
            row.zeroWorkCompletionFrame != row.QueuePayload().queueCompletionFrame) return false;
    } else if (info.absoluteLogicalCompleteFrame != row.QueuePayload().queueCompletionFrame) return false;
    const auto& physical = engine.ReadPlayableMember(bases.member).completion;
    const auto* source = engine.sourceTerminals.Resolve(physical.source);
    const auto* arm = engine.timelineArms.Resolve(row.arm);
    const auto* voice = engine.voices.Resolve(row.renderHandle);
    auto* progress = engine.timelineOccurrences.CompletionProgressOf(leaf.occurrence);
    const auto* occurrence = engine.timelineOccurrences.KeyOf(leaf.occurrence);
    const auto sameArm = [&](harken::TimelineArmToken actual) {
        return actual.slot == row.arm.slot && actual.generation == row.arm.generation &&
            actual.renderSlot == row.arm.renderSlot && actual.renderGeneration == row.arm.renderGeneration;
    };
    const auto exactProgram = [&](const harken::ProgramView& program) {
        const auto* runtime = program.runtimeProgram.program;
        return runtime != nullptr && program.runtimeProgram.programGeneration == physical.leafInstance &&
            runtime->generation == physical.leafInstance && runtime->role == harken::TimelineProgramRole::Voice &&
            runtime->payloadCount == 1 && runtime->payloads != nullptr &&
            runtime->payloads[0].kind == harken::TimelineEventKind::Start && arm != nullptr &&
            runtime->payloads[0].target == arm->target && program.ownerInstance == row.ownerInstance &&
            program.ownerInstanceScheduleEpoch == row.ownerEpoch && program.entryAnchorFrame == row.startFrame &&
            program.eventCount == 1 && program.events != nullptr && sameArm(program.armToken) &&
            sameArm(program.events[0].armToken) && program.events[0].frameOffsetFromEntry == 0 &&
            program.events[0].payload == 0 && !program.occurrence.present;
    };
    harken::CompletionMutationBinding mutation{};
    harken::CompletionOwnerRef owner{};
    harken::CompletionProgressSnapshot snapshot{};
    harken::EngineTimelineVoiceInstallIdentity install{};
    const auto instance = engine.playableInstances.Classify(physical.leafInstance);
    return physical.leafInstance != 0 && physical.leafEpoch != 0 && source != nullptr && arm != nullptr &&
        voice != nullptr && progress != nullptr && occurrence != nullptr &&
        occurrence->arrangingInstance == row.ownerInstance &&
        engine.ReadLogicalPlayableMember(bases.member).occurrence.slot == leaf.occurrence.slot &&
        engine.ReadLogicalPlayableMember(bases.member).occurrence.generation == leaf.occurrence.generation &&
        (row.actionPrepared || (instance.live && instance.scheduleEpoch == physical.leafEpoch)) &&
        source->leaf == physical.leafInstance && source->acceptedEpoch == physical.leafEpoch &&
        source->controller == row.rootInstance && source->render == row.renderHandle &&
        engine.ResolveSourceResourceOwner(source->resourceOwner) == &row &&
        engine.ReadPlayableMember(bases.member).render == row.renderHandle &&
        sameArm(engine.ReadPlayableMember(bases.member).arm) &&
        arm->programGeneration == physical.leafInstance && arm->pendingImmediateStart &&
        arm->frontierAdmission == nullptr && !arm->parentGroup.Valid() &&
        engine.CaptureTimelineVoiceInstallIdentity(row.renderHandle, &install) &&
        install.rootInstance == row.rootInstance && sameArm(install.startArm) &&
        install.target == arm->target && install.releaseObserver.slot == source->release.slot &&
        install.releaseObserver.targetSequence == source->release.targetSequence &&
        !row.QueuePayload().queueCurrentProgramBank->published &&
        exactProgram(*currentProgram) &&
        CaptureInitialRootQueueLedgerMutation(engine, row, &mutation) &&
        harken::SameCompletionMutationBinding(mutation, {leaf.occurrence, leaf.predicate.owner}) &&
        engine.timelineOccurrences.CaptureCompletionOwner(leaf.occurrence, &owner) &&
        harken::SameCompletionOwner(owner, leaf.predicate.owner) &&
        voice->completionProgress == progress && voice->completionOccurrence.slot == leaf.occurrence.slot &&
        voice->completionOccurrence.generation == leaf.occurrence.generation &&
        voice->completionRenderGeneration == leaf.renderGeneration && leaf.renderGeneration == row.arm.renderGeneration &&
        harken::CaptureCompletionProgressExact(*progress, leaf.occurrence, leaf.renderGeneration, &snapshot) &&
        snapshot.logicalOutputFramesProduced == leaf.predicate.progressBaselineOutputFrames &&
        snapshot.playbackFactsRevision == leaf.predicate.playbackFactsRevision;
}

bool ValidateInitialRootQueueCurrent(
    harken::Engine& engine, const harken::EnginePlayableServiceRow& row) noexcept {
    if (!IsInitialRootQueueTimingOnlyCurrent(row) ||
        engine.ResolvePlayableService(row.identity, row.ownerInstance, row.ownerEpoch) != &row ||
        !engine.playablePartitions.Owns(row.partition, row.identity)) return false;
    if (row.QueuePayload().queueCurrentCompositeOwner.Valid()) return ValidateInitialRootQueueMixedCurrent(engine, row);
    const auto& completion = row.QueuePayload().queueCurrentCompletion;
    const auto& source = row.schedule;
    const auto& frozen = row.QueuePayload().queueCurrentProgramBank->schedules[0];
    const auto sameArm = [&](harken::TimelineArmToken arm) {
        return arm.slot == row.arm.slot && arm.generation == row.arm.generation &&
            arm.renderSlot == row.arm.renderSlot && arm.renderGeneration == row.arm.renderGeneration;
    };
    harken::CompletionOwnerRef owner{};
    const auto* progress = engine.timelineOccurrences.CompletionProgressOf(row.QueuePayload().queueCurrentOccurrence);
    const auto* voice = engine.voices.Resolve(row.renderHandle);
    const auto* arm = engine.timelineArms.Resolve(row.arm);
    const auto* occurrenceKey = engine.timelineOccurrences.KeyOf(row.QueuePayload().queueCurrentOccurrence);
    const auto exactOccurrence = [&](const harken::TransactionOccurrenceRef& occurrence) {
        return occurrence.present && occurrence.token.slot == row.QueuePayload().queueCurrentOccurrence.slot &&
            occurrence.token.generation == row.QueuePayload().queueCurrentOccurrence.generation &&
            occurrence.occurrenceScheduleEpoch ==
                engine.timelineOccurrences.ScheduleEpochOf(row.QueuePayload().queueCurrentOccurrence) &&
            occurrence.arrangingInstanceScheduleEpoch == row.ownerEpoch;
    };
    const auto exactProgram = [&](const harken::ProgramView& program) {
        const auto* runtime = program.runtimeProgram.program;
        return program.ownerInstance == row.ownerInstance &&
            program.ownerInstanceScheduleEpoch == row.ownerEpoch &&
            program.ownerInstanceScheduleEpoch == source.ownerInstanceScheduleEpoch &&
            program.eventCount == 1 && program.events != nullptr &&
            sameArm(program.armToken) && sameArm(program.events[0].armToken) &&
            program.events[0].frameOffsetFromEntry == 0 &&
            runtime != nullptr && runtime->generation == program.runtimeProgram.programGeneration &&
            runtime->generation == row.activeLeafInstance &&
            runtime->generation == source.runtimeProgram.programGeneration &&
            runtime->role == harken::TimelineProgramRole::Voice && runtime->payloadCount == 1 &&
            runtime->payloads != nullptr && program.events[0].payload == 0 &&
            runtime->payloads[0].kind == harken::TimelineEventKind::Start &&
            arm != nullptr && runtime->payloads[0].target == arm->target &&
            exactOccurrence(program.occurrence);
    };
    harken::CompletionProgressSnapshot snapshot{};
    const auto sourceInstance = engine.playableInstances.Classify(row.activeLeafInstance);
    const auto arrangingInstance = engine.playableInstances.Classify(row.ownerInstance);
    const auto sourceLinked = [&]() {
        auto child = row.activeLeafInstance;
        auto view = sourceInstance;
        if (!view.live) return false;
        if (view.parent == row.ownerInstance) return true;
        if (row.containerInstanceCount < 2 || row.containerInstanceCount != row.selectionCount ||
            row.containerInstanceCount > row.containerInstances.size() ||
            row.containerInstances[0] != row.ownerInstance) return false;
        for (auto i = row.containerInstanceCount - 1u; i > 0; --i) {
            harken::ContainerPlaybackRow playback{};
            if (view.parent != row.containerInstances[i] ||
                !engine.containerPlayback.Capture(view.parent, &playback) ||
                (playback.mode != static_cast<std::uint8_t>(harken::ContainerModeV1::Random) &&
                 playback.mode != static_cast<std::uint8_t>(harken::ContainerModeV1::Sequence)) ||
                playback.loopLimit != 1 || playback.activeChild != child ||
                playback.activeChildEpoch != view.scheduleEpoch) return false;
            child = view.parent;
            view = engine.playableInstances.Classify(child);
            if (!view.live || view.scheduleEpoch != playback.expectedScheduleEpoch) return false;
        }
        return view.parent == row.ownerInstance;
    };
    return (row.actionPrepared || (sourceLinked() &&
        arrangingInstance.live && arrangingInstance.scheduleEpoch == row.ownerEpoch)) &&
        occurrenceKey != nullptr && occurrenceKey->arrangingInstance == row.ownerInstance &&
        exactProgram(source) && exactProgram(frozen) &&
        !row.QueuePayload().queueCurrentProgramBank->published && sameArm(source.armToken) &&
        sameArm(frozen.armToken) && source.eventCount == 1 && frozen.eventCount == 1 &&
        source.events != nullptr && frozen.events != nullptr &&
        source.events[0].frameOffsetFromEntry == 0 &&
        frozen.events[0].frameOffsetFromEntry == 0 &&
        source.entryAnchorFrame == row.startFrame && frozen.entryAnchorFrame == row.startFrame &&
        source.ownerInstance == frozen.ownerInstance &&
        source.ownerInstanceScheduleEpoch == frozen.ownerInstanceScheduleEpoch &&
        completion.occurrence.slot == row.QueuePayload().queueCurrentOccurrence.slot &&
        completion.occurrence.generation == row.QueuePayload().queueCurrentOccurrence.generation &&
        completion.renderGeneration == row.arm.renderGeneration &&
        completion.absoluteLogicalStartFrame == row.startFrame &&
        completion.absoluteLogicalCompleteFrame == row.QueuePayload().queueCompletionFrame &&
        completion.totalLogicalOutputFrames != 0 &&
        engine.timelineOccurrences.CaptureCompletionOwner(row.QueuePayload().queueCurrentOccurrence, &owner) &&
        harken::SameCompletionOwner(owner, completion.owner) &&
        progress != nullptr && voice != nullptr && voice->completionProgress == progress &&
        voice->completionOccurrence.slot == row.QueuePayload().queueCurrentOccurrence.slot &&
        voice->completionOccurrence.generation == row.QueuePayload().queueCurrentOccurrence.generation &&
        voice->completionRenderGeneration == completion.renderGeneration &&
        voice->playbackFactsRevision == completion.playbackFactsRevision &&
        harken::CaptureCompletionProgressExact(*progress, row.QueuePayload().queueCurrentOccurrence,
            completion.renderGeneration, &snapshot) &&
        snapshot.logicalOutputFramesProduced == completion.progressBaselineOutputFrames &&
        snapshot.playbackFactsRevision == completion.playbackFactsRevision &&
        arm != nullptr && arm->pendingImmediateStart &&
        arm->frontierAdmission == nullptr && !arm->parentGroup.Valid();
}

bool HasSingleInitialQueueCurrent(
    const harken::EnginePlayableServiceRow& row) noexcept {
    if (!row.HasFeatureArrays() || row.QueuePayload().queueCurrentScheduleLeafCount != 1) return false;
    if (row.queueNaturalEnd && !row.queueSignalOnlyNoOverlap) return true;
    // A nested successor outside the publication window has no arm or credit in this entry.
    return row.queueMode && row.parentService.Valid() && !row.queueNaturalEnd &&
        row.queueDeferredNeedsFullPreparation && row.queueSignalOnlyNoOverlap &&
        !row.queueContinuationPrepared;
}

bool IsInitialQueueTimingOnlyCurrent(
    const harken::EnginePlayableServiceRow& row) noexcept {
    if (IsInitialRootQueueTimingOnlyCurrent(row)) return true;
    return row.queueMode && row.parentService.Valid() &&
        row.identity.Valid() && row.partition.Valid() &&
        row.InvocationValid() && row.PendingImmediateCohortRoot() != 0 &&
        row.Invocation().actionFiring != 0 &&
        row.ownerInstance != 0 && row.ownerEpoch != 0 &&
        row.queueInstance.Valid() && row.queueTimingPending &&
        !row.queueContinuationPrepared && HasSingleInitialQueueCurrent(row) &&
        row.QueueFiling().queueDecision.Valid() &&
        row.QueuePayload().queueCurrentOccurrence.generation != 0 &&
        harken::IsBoundKnownCompletionPredicate(row.QueuePayload().queueCurrentCompletion) &&
        ((row.arm.Valid() && row.renderHandle != 0) ||
         (row.actionPrepared && !row.arm.Valid() && row.renderHandle == 0)) &&
        !row.QueuePayload().queueUnplacedCredit.Valid() &&
        row.QueuePayload().queueUnplacedGroupCount == 0 &&
        row.QueuePayload().queueUnplacedTransactionCount == 0 &&
        row.QueueFiling().queueSuccessorProgramBank == nullptr &&
        !row.QueueFiling().queueConditional.Valid() &&
        !row.QueueFiling().queueSuccessorArm.Valid() &&
        row.variableControlNestedQueueSuccessorInstance == 0;
}

bool ResolveImmediateInitialMemberSlots(
    harken::Engine& engine, const harken::EnginePlayableServiceRow& row,
    std::uint32_t leaf, std::size_t* logicalSlot,
    std::size_t* physicalSlot) noexcept {
    if (logicalSlot == nullptr || physicalSlot == nullptr ||
        leaf >= row.scheduleLeafCount) return false;
    std::uint32_t offset = leaf;
    if (row.variableControlIndependentFrontier) {
        if (row.variableControlDiscreteMemberCount > row.scheduleLeafCount ||
            row.variableControlContinuousMemberCount !=
                row.scheduleLeafCount - row.variableControlDiscreteMemberCount)
            return false;
        if (leaf >= row.variableControlDiscreteMemberCount) {
            const auto continuous =
                leaf - row.variableControlDiscreteMemberCount;
            if (continuous > UINT32_MAX -
                    row.variableControlContinuousMemberOffset) return false;
            offset = row.variableControlContinuousMemberOffset + continuous;
        }
    }
    if (offset >= engine.playableStorage.memberStride) return false;
    *logicalSlot = StorageBasesForRow(engine, row).member + offset;
    return engine.ResolvePlayableMemberSlot(*logicalSlot, physicalSlot);
}

void PublishMonitorPendingInitialSelections(harken::Engine& engine,
    harken::EngineActionPlayScratch& producer) noexcept {
    if (producer.row == nullptr) return;
    const auto& row = *producer.row;
    if (!row.variableControlInstance.Valid()) {
        PublishMonitorInitialSelections(engine, producer);
        return;
    }
    const auto cause = MonitorInitialSelectionCause(row, true);
    for (std::uint32_t leaf = 0; leaf < row.scheduleLeafCount; ++leaf) {
        std::size_t logical = 0, physical = 0;
        if (!ResolveImmediateInitialMemberSlots(engine, row, leaf, &logical, &physical)) continue;
        PublishMonitorMemberSelection(engine, physical, cause);
    }
}

void PublishMonitorPendingCensusSelections(harken::Engine& engine,
    const harken::EngineImmediateEntryAttempt& attempt) noexcept {
    for (std::uint32_t index = 0; index < attempt.selectionProducerCount; ++index) {
        const auto& cell = attempt.selectionProducers[index];
        if (cell.returned) continue;
        auto* producer = FindFrontierAttempt(engine, cell.token);
        if (producer != nullptr) PublishMonitorPendingInitialSelections(engine, *producer);
    }
}

harken::EngineImmediateEntryAttempt* AcquireImmediateEntryAttempt(
    harken::Engine& engine, harken::ActionFiringHandle root,
    harken::EngineImmediateEntryStorageDemand storageDemand) noexcept {
    for (std::uint32_t index = 0;
         index < UINT32_MAX; ++index) {
        if (!engine.EnsureImmediateEntryAttempt(index)) return nullptr;
        auto& attempt = engine.immediateEntryAttempts[index];
        if (attempt.active || attempt.originalLaneLifetime.HandleObservation().Valid() ||
            attempt.selectionProducerCount != 0 || attempt.selectionCensusRoot != 0 ||
            attempt.selectionCensusGeneration != 0 ||
            attempt.originalLaneFactoryRoot != 0 || attempt.originalLaneFactoryAttemptGeneration != 0 ||
            attempt.generation == UINT64_MAX ||
            attempt.queueContinuationHead != UINT32_MAX ||
            attempt.queueContinuationCount != 0 ||
            attempt.queueFutureHead != UINT32_MAX ||
            attempt.queueFutureCount != 0 ||
            attempt.QueueCoordinators().initialQueueCoordinatorReservation.Valid() ||
            attempt.QueueCoordinators().initialQueueCoordinator.Valid() ||
            attempt.QueueCoordinators().initialQueueCoordinatorArmGroup.Valid() ||
            attempt.QueueCoordinators().initialQueuePrimaryGroup.Exact() ||
            attempt.QueueCoordinators().queueContinuationCoordinatorReservation.Valid() ||
            attempt.QueueCoordinators().queueContinuationCoordinator.Valid() ||
            attempt.QueueCoordinators().queueContinuationCoordinatorArmGroup.Valid() ||
            attempt.QueueCoordinators().queueContinuationPrimaryGroup.Exact()) continue;
        if (!engine.PrepareImmediateEntryStorage(attempt, storageDemand)) return nullptr;
        const auto generation = attempt.generation + 1u;
        if (!engine.ResetInitialSoundQueueCohort(attempt) ||
            !attempt.gate.Prepare(generation)) continue;
        attempt.generation = generation;
        attempt.root = root;
        attempt.initialService = {};
        if (attempt.HasQueueCoordinators()) {
            auto& coordinators = attempt.PreparedQueueCoordinators();
            coordinators.initialQueueDescriptor = {};
            coordinators.queueContinuationDescriptor = {};
        }
        for (std::uint32_t source = 0; source < attempt.plainSourceCount; ++source) {
            assert(!attempt.plainSources[source].bindingReader.Valid());
            attempt.plainSources[source] = {};
        }
        for (std::uint32_t stop = 0; stop < attempt.plainStopCount; ++stop)
            attempt.plainStops[stop] = {};
        assert(!attempt.plainLayout.Valid());
        attempt.plainSourceCount = 0;
        attempt.plainStopCount = 0;
        attempt.plainSelected = false;
        attempt.plainGeometryChosen = false;
        attempt.plainLayoutConsumed = false;
        attempt.plainArmsPinned = false;
        attempt.plainPublished = false;
        attempt.plainAbortPending = false;
        attempt.plainCancellationCause = {};
        attempt.plainCancellationIntent = 0;
        attempt.plainCancellationFadeMs = 0;
        attempt.plainReferencesReturned = false;
        attempt.plainAnchor = 0;
        attempt.plainFirstDue = 0;
        attempt.originalLaneDemand = {};
        attempt.initialInvocationGeneration = 0;
        attempt.initialEntryFrame = 0;
        attempt.initialMediaWaitAllowed = false;
        attempt.hasTimedPlaySibling = false;
        attempt.entryEventCount = 0;
        attempt.producerSlot = UINT32_MAX;
        attempt.producerGeneration = 0;
        ClearPrivateImmediateVcProducerChain(attempt);
        attempt.producerAbortPending = false;
        attempt.producerAbortPendingVariableStop = false;
        attempt.producerAbortPartialArmPublished = false;
        attempt.producerAbortVoicesCaptured = false;
        attempt.partialInitialActivationRemoved = false;
        attempt.producerExposureReleased = false;
        attempt.producerFailureCapacity = false;
        attempt.privateCleanupPhase =
            harken::InitialQueuePrivateCleanupPhase::None;
        attempt.privateInitialBindingsReleased = false;
        attempt.privateContinuationBindingsReleased = false;
        attempt.privateInitialCoordinatorRolledBack = false;
        attempt.privateContinuationCoordinatorRolledBack = false;
        attempt.privateInitialActivationCancelled = false;
        attempt.privateContinuationActivationCancelled = false;
        for (std::uint32_t voice = 0; voice < attempt.privateVoiceCount; ++voice)
            attempt.privateVoices[voice] = {};
        attempt.privateVoiceCount = 0;
        attempt.queueContinuationQueue = {};
        attempt.queueContinuationVersion = {};
        attempt.queueContinuationMemberDecision = {};
        attempt.queueContinuationFailed = false;
        attempt.laneFailureReason = harken::ActionTerminalReason::None;
        attempt.queueContinuationHead = UINT32_MAX;
        attempt.queueContinuationCount = 0;
        attempt.queueFutureHead = UINT32_MAX;
        attempt.queueFutureCount = 0;
        engine.SetImmediateEntryAttemptActive(attempt, true);
        return &attempt;
    }
    return nullptr;
}

harken::EngineQueueContinuationRecord* AcquireQueueContinuationRecord(
    harken::Engine& engine, harken::EngineImmediateEntryAttempt& attempt,
    const harken::EnginePlayableServiceRow& holder) noexcept {
    if (!attempt.active || attempt.root == 0 ||
        attempt.queueContinuationCount == UINT32_MAX ||
        !holder.identity.Valid() || !holder.queueInstance.Valid() ||
        !holder.QueueFiling().queueDecision.Valid() ||
        !holder.initialQueueEntryDecision.Valid() ||
        holder.PendingImmediateCohortRoot() != attempt.root)
        return nullptr;
    for (std::uint32_t index = 0;
         index < engine.queueContinuationRecords.size(); ++index) {
        auto& record = engine.queueContinuationRecords[index];
        if (record.occupied || record.generation == UINT64_MAX ||
            record.coordinatorReservation.Valid() ||
            record.coordinator.Valid() || record.coordinatorArmGroup.Valid() ||
            record.primaryGroup.Exact() || record.targetMember.Exact() ||
            record.prerequisiteMemberPin.Valid() || record.sourceTransitionBinding.Valid())
            continue;
        record.generation += 1u;
        record.occupied = true;
        record.abortRetireCommittedCoordinator = false;
        record.root = attempt.root;
        record.attemptGeneration = attempt.generation;
        record.service = holder.identity;
        record.queue = holder.queueInstance;
        record.memberDecision = holder.QueueFiling().queueDecision;
        record.initialDecision = holder.initialQueueEntryDecision;
        record.ownerInstance = holder.ownerInstance;
        record.ownerEpoch = holder.ownerEpoch;
        record.next = attempt.queueContinuationHead;
        attempt.queueContinuationHead = index;
        ++attempt.queueContinuationCount;
        return &record;
    }
    return nullptr;
}

harken::EngineQueueFutureRecord* AcquireQueueFutureRecord(
    harken::Engine& engine, harken::EngineImmediateEntryAttempt& attempt,
    const harken::EnginePlayableServiceRow& holder) noexcept {
    if (!attempt.active || attempt.root == 0 ||
        attempt.queueFutureCount == UINT32_MAX ||
        !holder.identity.Valid() || !holder.queueInstance.Valid() ||
        !holder.initialQueueEntryDecision.Valid() ||
        holder.queueFirstContinuationLane ||
        holder.PendingImmediateCohortRoot() != attempt.root)
        return nullptr;
    auto* free = engine.AcquireReusableRow(engine.queueFutureRecords, engine.QueueFutureReusable,
        [](std::uint32_t) noexcept { return true; });
    if (free == nullptr) return nullptr;
    auto& record = *free;
    ++record.generation;
    record.exitedFutureBindings = 0;
    record.occupied = true;
    record.root = attempt.root;
    record.attemptGeneration = attempt.generation;
    record.service = holder.identity;
    record.queue = holder.queueInstance;
    record.memberDecision = holder.initialQueueEntryDecision;
    record.initialDecision = holder.initialQueueEntryDecision;
    record.ownerInstance = holder.ownerInstance;
    record.ownerEpoch = holder.ownerEpoch;
    record.next = attempt.queueFutureHead;
    attempt.queueFutureHead = engine.queueFutureRecords.IndexOf(free);
    ++attempt.queueFutureCount;
    return free;

}

bool ReleaseQueueContinuationReaderPins(
    harken::Engine& engine, harken::EngineImmediateEntryAttempt& attempt,
    std::uint64_t completedAudioSequence) noexcept {
    auto index = attempt.queueContinuationHead;
    for (std::uint32_t count = 0; count < attempt.queueContinuationCount;
         ++count) {
        if (index >= engine.queueContinuationRecords.size()) return false;
        auto& record = engine.queueContinuationRecords[index];
        if (!record.occupied || record.root != attempt.root ||
            record.attemptGeneration != attempt.generation)
            return false;
        if (record.prerequisiteMemberPin.Valid() &&
            !record.prerequisiteMemberPin.Release(completedAudioSequence))
            return false;
        index = record.next;
    }
    return index == UINT32_MAX;
}

bool ReleaseQueueFutureReaderPins(
    harken::Engine& engine, harken::EngineImmediateEntryAttempt& attempt,
    std::uint64_t completedAudioSequence) noexcept {
    auto index = attempt.queueFutureHead;
    for (std::uint32_t count = 0; count < attempt.queueFutureCount; ++count) {
        if (index >= engine.queueFutureRecords.size()) return false;
        auto& record = engine.queueFutureRecords[index];
        if (!record.occupied || record.root != attempt.root ||
            record.attemptGeneration != attempt.generation) return false;
        if (record.prerequisiteMemberPin.Valid() &&
            !record.prerequisiteMemberPin.Release(completedAudioSequence))
            return false;
        if (record.parentPin.Valid() && !record.parentPin.Release())
            return false;
        record.parentEntry = {};
        index = record.next;
    }
    return index == UINT32_MAX;
}

bool MarkQueueContinuationGroupsCancelled(
    harken::Engine& engine,
    harken::EngineImmediateEntryAttempt& attempt) noexcept {
    auto index = attempt.queueContinuationHead;
    for (std::uint32_t count = 0; count < attempt.queueContinuationCount;
         ++count) {
        if (index >= engine.queueContinuationRecords.size()) return false;
        auto& record = engine.queueContinuationRecords[index];
        if (!record.occupied || record.root != attempt.root ||
            record.attemptGeneration != attempt.generation) return false;
        record.primaryGroup = {};
        record.prerequisiteMember = {};
        record.conditionalMember = {};
        record.targetMember = {};
        index = record.next;
    }
    return index == UINT32_MAX;
}

bool MarkQueueFutureGroupsCancelled(
    harken::Engine& engine, harken::EngineImmediateEntryAttempt& attempt) noexcept {
    auto index = attempt.queueFutureHead;
    for (std::uint32_t count = 0; count < attempt.queueFutureCount; ++count) {
        if (index >= engine.queueFutureRecords.size()) return false;
        auto& record = engine.queueFutureRecords[index];
        if (!record.occupied || record.root != attempt.root ||
            record.attemptGeneration != attempt.generation) return false;
        record.primaryGroup = {};
        record.prerequisiteMember = {};
        record.sourceMember = {};
        record.targetMember = {};
        index = record.next;
    }
    return index == UINT32_MAX;
}

bool ReleaseQueueContinuationHeadRecord(
    harken::Engine& engine, harken::EngineImmediateEntryAttempt& attempt) noexcept {
    if (attempt.queueContinuationCount == 0) return false;
    {
        const auto index = attempt.queueContinuationHead;
        if (index >= engine.queueContinuationRecords.size()) return false;
        auto& record = engine.queueContinuationRecords[index];
        if (!record.occupied || record.root != attempt.root ||
            record.attemptGeneration != attempt.generation ||
            record.primaryGroup.Exact() || record.targetMember.Exact() ||
            record.prerequisiteMemberPin.Valid() || record.sourceTransitionBinding.Valid())
            return false;
        if (record.coordinatorArmGroupPrepared) {
            if (!engine.armGroups.CancelPrepared(
                    record.coordinatorArmGroup)) return false;
            record.coordinatorArmGroupPrepared = false;
            record.coordinatorArmGroup = {};
        }
        if (record.coordinatorReservation.Valid() &&
            !engine.decisions.CancelPreparedReservation(
                &record.coordinatorReservation)) return false;
        if (record.coordinator.Valid()) {
            const bool cancelled = engine.decisions.IsOpen(record.coordinator) ||
                engine.decisions.IsCancelled(record.coordinator);
            harken::DecisionCommittedSnapshot committed{};
            if (!cancelled && (!engine.decisions.CaptureCommitted(record.coordinator, &committed) ||
                    committed.armGroup.slot != record.coordinatorArmGroup.slot ||
                    committed.armGroup.generation != record.coordinatorArmGroup.generation)) return false;
            if (record.abortRetireCommittedCoordinator) {
                harken::ArmGroupSnapshot group{};
                if (!record.coordinatorArmGroup.Valid() ||
                    !engine.armGroups.Capture(record.coordinatorArmGroup, &group) ||
                    group.parent.slot != record.coordinator.slot ||
                    group.parent.generation != record.coordinator.generation ||
                    group.memberCount != 0 || group.tombstonedCount != 0 ||
                    (group.state != harken::ArmGroupState::Retiring &&
                     !engine.armGroups.BeginRetire(record.coordinatorArmGroup)) ||
                    !engine.armGroups.Reclaim(record.coordinatorArmGroup,
                        engine.mixer.BlocksRendered())) return false;
                record.coordinatorArmGroup = {};
            } else if (attempt.producerAbortMirrorProved) {
                harken::ArmGroupSnapshot group{};
                if (!record.coordinatorArmGroup.Valid() ||
                    !engine.armGroups.Capture(
                        record.coordinatorArmGroup, &group) ||
                    group.parent.slot != record.coordinator.slot ||
                    group.parent.generation !=
                        record.coordinator.generation ||
                    group.memberCount != group.tombstonedCount ||
                    (group.state == harken::ArmGroupState::Ready &&
                     !engine.armGroups.BeginRetire(
                         record.coordinatorArmGroup)) ||
                    (group.state != harken::ArmGroupState::Ready &&
                     group.state != harken::ArmGroupState::Retiring))
                    return false;
            } else if (record.coordinatorArmGroup.Valid() &&
                       !engine.armGroups.BeginRetire(
                           record.coordinatorArmGroup)) return false;
            if (!TransferDecisionRetirement(engine,
                    record.coordinator, cancelled,
                    record.coordinatorArmGroup)) return false;
        }
        const auto next = record.next;
        record.coordinator = {};
        record.coordinatorArmGroup = {};
        record.primaryGroup = {};
        record.prerequisiteMember = {};
        record.conditionalMember = {};
        record.targetMember = {};
        record.descriptor = {};
        record.service = {};
        record.queue = {};
        record.version = {};
        record.memberDecision = {};
        record.initialDecision = {};
        record.ownerInstance = 0;
        record.ownerEpoch = 0;
        record.root = 0;
        record.attemptGeneration = 0;
        record.next = UINT32_MAX;
        record.failed = false;
        record.abortRetireCommittedCoordinator = false;
        record.occupied = false;
        attempt.queueContinuationHead = next;
        --attempt.queueContinuationCount;
    }
    return true;
}

bool ReleaseQueueContinuationRecords(
    harken::Engine& engine, harken::EngineImmediateEntryAttempt& attempt) noexcept {
    while (attempt.queueContinuationCount != 0)
        if (!ReleaseQueueContinuationHeadRecord(engine, attempt)) return false;
    return attempt.queueContinuationHead == UINT32_MAX;
}

bool ReleaseQueueFutureHeadRecord(
    harken::Engine& engine, harken::EngineImmediateEntryAttempt& attempt) noexcept {
    if (attempt.queueFutureCount == 0) return false;
    {
        const auto index = attempt.queueFutureHead;
        if (index >= engine.queueFutureRecords.size()) return false;
        auto& record = engine.queueFutureRecords[index];
        if (!record.occupied || record.root != attempt.root ||
            record.attemptGeneration != attempt.generation ||
            record.primaryGroup.Exact() ||
            record.prerequisiteMemberPin.Valid() ||
            record.parentPin.Valid() || record.sourceTransitionBinding.Valid() ||
            record.bindingArmPinEntry.Valid()) return false;
        if (record.coordinatorArmGroupPrepared) {
            if (!engine.armGroups.CancelPrepared(
                    record.coordinatorArmGroup)) return false;
            record.coordinatorArmGroupPrepared = false;
            record.coordinatorArmGroup = {};
        }
        if (record.coordinatorReservation.Valid() &&
            !engine.decisions.CancelPreparedReservation(
                &record.coordinatorReservation)) return false;
        if (record.coordinator.Valid()) {
            const bool cancelled = engine.decisions.IsOpen(record.coordinator) ||
                engine.decisions.IsCancelled(record.coordinator);
            harken::DecisionCommittedSnapshot committed{};
            harken::ArmGroupSnapshot group{};
            const auto* const activation = engine.decisions.ResolveFrontierActivation(record.coordinator);
            if (activation != nullptr) {
                const auto& entry = record.descriptor.entry;
                const auto observed = engine.mixer.BlocksRendered();
                harken::FrontierActivationSidecarSnapshot sidecar{};
                harken::SchedulePageGroupView primary{};
                if (record.descriptor.Valid() || !entry.Valid() ||
                    !SameCanonicalDecision(entry.coordinator, record.coordinator) ||
                    entry.attempt != record.attemptGeneration ||
                    entry.owner.serviceSlot != record.service.slot ||
                    entry.owner.serviceGeneration != record.service.generation ||
                    entry.owner.child != record.ownerInstance || entry.owner.childEpoch != record.ownerEpoch ||
                    !(activation->Descriptor().entry == entry) ||
                    !engine.decisions.CaptureFrontierActivationSidecar(record.coordinator, entry, observed, &sidecar) ||
                    sidecar.receiptRead != harken::FrontierReceiptRead::Ready ||
                    (sidecar.state != harken::FrontierReceiptState::AudioFinal &&
                        sidecar.state != harken::FrontierReceiptState::LogicFinal) ||
                    sidecar.pagePinHeld || sidecar.observerPinHeld || !sidecar.primary.Exact() ||
                    engine.timelinePool.ResolveScheduleGroupSliceProducer(sidecar.primary, &primary) ||
                    engine.timelinePool.HasFrontierOwnerOperations(entry.owner, record.coordinator)) return false;
            }
            if (engine.decisions.HasFrontierDecisionBinding(record.coordinator) ||
                (!cancelled && (!engine.decisions.CaptureCommitted(record.coordinator, &committed) ||
                    committed.armGroup.slot != record.coordinatorArmGroup.slot ||
                    committed.armGroup.generation != record.coordinatorArmGroup.generation)) ||
                !engine.armGroups.Capture(record.coordinatorArmGroup, &group) ||
                group.parent.slot != record.coordinator.slot ||
                group.parent.generation != record.coordinator.generation ||
                group.memberCount != 0 || group.tombstonedCount != 0 ||
                (group.state != harken::ArmGroupState::Retiring &&
                    !engine.armGroups.BeginRetire(record.coordinatorArmGroup))) return false;
            if (!TransferDecisionRetirement(engine, record.coordinator, cancelled,
                    record.coordinatorArmGroup)) return false;
        }
        const auto next = record.next;
        record.coordinator = {};
        record.coordinatorArmGroup = {};
        record.primaryGroup = {};
        record.prerequisiteMember = {};
        record.sourceMember = {};
        record.targetMember = {};
        record.parentEntry = {};
        record.exitedFutureBindings = 0;
        record.descriptor = {};
        record.service = {};
        record.queue = {};
        record.memberDecision = {};
        record.initialDecision = {};
        record.ownerInstance = 0;
        record.ownerEpoch = 0;
        record.root = 0;
        record.attemptGeneration = 0;
        record.next = UINT32_MAX;
        record.occupied = false;
        attempt.queueFutureHead = next;
        --attempt.queueFutureCount;
    }
    return true;
}

bool ReleaseQueueFutureRecords(
    harken::Engine& engine, harken::EngineImmediateEntryAttempt& attempt) noexcept {
    while (attempt.queueFutureCount != 0)
        if (!ReleaseQueueFutureHeadRecord(engine, attempt)) return false;
    return attempt.queueFutureHead == UINT32_MAX;
}

bool ReleaseInitialQueueCoordinator(
    harken::Engine& engine,
    harken::EngineImmediateEntryAttempt& attempt) noexcept {
    if (attempt.QueueCoordinators().initialQueuePrimaryGroup.Exact() ||
        attempt.QueueCoordinators().queueContinuationPrimaryGroup.Exact()) return false;
    if (!ReleaseQueueContinuationRecords(engine, attempt) ||
        !ReleaseQueueFutureRecords(engine, attempt)) return false;
    if (!attempt.HasQueueCoordinators()) {
        attempt.queueContinuationService = {};
        return true;
    }
    if (attempt.QueueCoordinators().queueContinuationCoordinatorArmGroupPrepared) {
        if (!engine.armGroups.CancelPrepared(
                attempt.QueueCoordinators().queueContinuationCoordinatorArmGroup)) return false;
        attempt.PreparedQueueCoordinators().queueContinuationCoordinatorArmGroupPrepared = false;
        attempt.PreparedQueueCoordinators().queueContinuationCoordinatorArmGroup = {};
    }
    if (attempt.QueueCoordinators().queueContinuationCoordinatorReservation.Valid() &&
        !engine.decisions.CancelPreparedReservation(
            &attempt.PreparedQueueCoordinators().queueContinuationCoordinatorReservation)) return false;
    if (attempt.QueueCoordinators().queueContinuationCoordinator.Valid()) {
        harken::ArmGroupSnapshot group{};
        if (attempt.QueueCoordinators().queueContinuationCoordinatorArmGroup.Valid() &&
            engine.armGroups.Capture(attempt.QueueCoordinators().queueContinuationCoordinatorArmGroup,
                &group) && group.state != harken::ArmGroupState::Retiring &&
            !engine.armGroups.BeginRetire(
                attempt.QueueCoordinators().queueContinuationCoordinatorArmGroup)) return false;
        if (!TransferDecisionRetirement(engine,
                attempt.QueueCoordinators().queueContinuationCoordinator,
                engine.decisions.IsOpen(attempt.QueueCoordinators().queueContinuationCoordinator),
                attempt.QueueCoordinators().queueContinuationCoordinatorArmGroup)) return false;
    }
    attempt.PreparedQueueCoordinators().queueContinuationCoordinator = {};
    attempt.PreparedQueueCoordinators().queueContinuationCoordinatorArmGroup = {};
    attempt.queueContinuationService = {};
    if (attempt.QueueCoordinators().initialQueueCoordinatorArmGroupPrepared) {
        if (!engine.armGroups.CancelPrepared(
                attempt.QueueCoordinators().initialQueueCoordinatorArmGroup)) return false;
        attempt.PreparedQueueCoordinators().initialQueueCoordinatorArmGroup = {};
        attempt.PreparedQueueCoordinators().initialQueueCoordinatorArmGroupPrepared = false;
    }
    if (attempt.QueueCoordinators().initialQueueCoordinatorReservation.Valid() &&
        !engine.decisions.CancelPreparedReservation(
            &attempt.PreparedQueueCoordinators().initialQueueCoordinatorReservation)) return false;
    if (attempt.QueueCoordinators().initialQueueCoordinator.Valid()) {
        const auto coordinator = attempt.QueueCoordinators().initialQueueCoordinator;
        const auto service = std::find_if(engine.playableServices.begin(),
            engine.playableServices.end(), [&](const auto& row) {
                return row.identity == attempt.initialService &&
                    row.PendingImmediateCohortRoot() == attempt.root &&
                    attempt.QueueCoordinators().initialQueueDescriptor.entry.Valid() &&
                    row.frontierEntry == attempt.QueueCoordinators().initialQueueDescriptor.entry;
            });
        if (service != engine.playableServices.end()) return false;
        const auto cancelled = engine.decisions.IsOpen(coordinator);
        harken::ArmGroupSnapshot group{};
        if (attempt.QueueCoordinators().initialQueueCoordinatorArmGroup.Valid() &&
            engine.armGroups.Capture(attempt.QueueCoordinators().initialQueueCoordinatorArmGroup,
                &group) && group.state != harken::ArmGroupState::Retiring &&
            !engine.armGroups.BeginRetire(
                attempt.QueueCoordinators().initialQueueCoordinatorArmGroup)) return false;
        if (!TransferDecisionRetirement(engine,
                coordinator, cancelled,
                attempt.QueueCoordinators().initialQueueCoordinatorArmGroup)) return false;
    }
    attempt.PreparedQueueCoordinators().initialQueueCoordinator = {};
    attempt.PreparedQueueCoordinators().initialQueueCoordinatorArmGroup = {};
    return true;
}

bool PrivateStoppedRootQueueCoordinatorReady(
    harken::Engine& engine, const harken::EngineImmediateEntryAttempt& attempt) noexcept {
    harken::DecisionCommittedSnapshot decision{};
    harken::ArmGroupSnapshot arms{};
    harken::ActionFiringSnapshot firing{};
    harken::ScheduleImmediateLaneGroupDescriptor group{};
    harken::SchedulePageGroupView primary{};
    const auto coordinator = attempt.QueueCoordinators().initialQueueCoordinator;
    const bool cancelledLaneRetired = !attempt.lane.Valid() &&
        attempt.gate.Observe(attempt.generation) == harken::ImmediateEntryAttemptState::Aborted;
    if (!attempt.active || attempt.producerSlot != UINT32_MAX ||
        attempt.QueueCoordinators().initialQueueDescriptor.Valid() || !attempt.QueueCoordinators().initialQueuePrimaryGroup.Exact() ||
        attempt.QueueCoordinators().queueContinuationCoordinator.Valid() || attempt.queueContinuationCount != 0 ||
        attempt.queueFutureCount != 0 || attempt.queueContinuationHead != UINT32_MAX ||
        attempt.queueFutureHead != UINT32_MAX || attempt.QueueCoordinators().queueContinuationPrimaryGroup.Exact() ||
        attempt.QueueCoordinators().initialQueueCoordinatorReservation.Valid() || attempt.QueueCoordinators().initialQueueCoordinatorArmGroupPrepared ||
        attempt.QueueCoordinators().queueContinuationCoordinatorReservation.Valid() || attempt.QueueCoordinators().queueContinuationCoordinatorArmGroupPrepared ||
        attempt.QueueCoordinators().queueContinuationCoordinatorArmGroup.Valid() ||
        (!cancelledLaneRetired && (!engine.actionFirings.Capture(attempt.root, &firing) ||
        (firing.state != harken::ActionFiringState::Stopping &&
            !(firing.state == harken::ActionFiringState::TerminalRetained &&
              firing.outcome == harken::ActionFiringOutcome::Cancelled)))) ||
        !engine.decisions.CaptureCommitted(coordinator, &decision) ||
        (!cancelledLaneRetired && (decision.ticket.sequence != firing.acceptedLogicSequence ||
            decision.world != firing.worldGeneration)) ||
        coordinator.slot >= engine.decisionRetirements.size() ||
        engine.decisionRetirements[coordinator.slot].decision.Valid() ||
        decision.transport != engine.timelinePool.Epoch() || decision.continuationGeneration != attempt.generation ||
        decision.participantCount != 0 || decision.sliceCount != 1 || decision.consumedSlices != 0 ||
        decision.lastAudioSequence != 0 || decision.futurePinCount != 0 ||
        decision.audioState != harken::AudioGroupState::Pending || decision.transitionGate.Valid() ||
        engine.decisions.ResolveFrontierActivation(coordinator) != nullptr ||
        engine.decisions.HasFrontierDecisionBinding(coordinator) ||
        decision.pages.slot != attempt.QueueCoordinators().initialQueuePrimaryGroup.committedRow ||
        decision.pages.generation != attempt.QueueCoordinators().initialQueuePrimaryGroup.rowClaimGeneration ||
        decision.armGroup.slot != attempt.QueueCoordinators().initialQueueCoordinatorArmGroup.slot ||
        decision.armGroup.generation != attempt.QueueCoordinators().initialQueueCoordinatorArmGroup.generation ||
        !engine.armGroups.Capture(attempt.QueueCoordinators().initialQueueCoordinatorArmGroup, &arms) ||
        arms.parent.slot != coordinator.slot || arms.parent.generation != coordinator.generation ||
        arms.memberCount != 0 || arms.tombstonedCount != 0 ||
        (arms.state != harken::ArmGroupState::Ready && arms.state != harken::ArmGroupState::AwaitingAcks &&
            arms.state != harken::ArmGroupState::Retiring) ||
        engine.timelinePool.CaptureImmediateLaneCohortGroups(attempt.root, &group, 1) != 1 ||
        !(group.identity == attempt.QueueCoordinators().initialQueuePrimaryGroup) ||
        !(cancelledLaneRetired
            ? engine.timelinePool.PrivateImmediateLaneGroupRetirementReady(group.identity, engine.mixer.BlocksRendered())
            : engine.timelinePool.PrivateScheduleGroupBindable(group.identity)) ||
        !engine.timelinePool.ResolveScheduleGroupSliceProducer(group.identity, &primary) ||
        primary.memberCount != 0 || primary.sourceControlCount != 0 ||
        (primary.frontier != nullptr && primary.frontier->Valid())) return false;
    // Actual private Pool cancellation precedes ordinary committed retirement.
    // No activation or audio receipt exists for this never-published entry.
    return true;
}

bool FailedRootQueueCoordinatorOwned(
    harken::Engine& engine, const harken::EngineImmediateEntryAttempt& attempt,
    std::uint64_t observedAudioSequence) noexcept {
    const auto coordinator = attempt.QueueCoordinators().initialQueueCoordinator;
    const auto& descriptor = attempt.QueueCoordinators().initialQueueDescriptor;
    harken::DecisionCommittedSnapshot decision{};
    harken::ArmGroupSnapshot arms{};
    harken::SchedulePageGroupView primary{};
    if (!attempt.active || attempt.lane.Valid() || !attempt.queueContinuationFailed ||
        attempt.producerSlot != UINT32_MAX || !descriptor.Valid() ||
        !SameCanonicalDecision(descriptor.entry.coordinator, coordinator) ||
        descriptor.entry.attempt != attempt.generation ||
        descriptor.entry.owner.serviceSlot != attempt.initialService.slot ||
        descriptor.entry.owner.serviceGeneration != attempt.initialService.generation ||
        descriptor.expectedMemberCount != 0 || descriptor.expectedEntryEventCount != 1 ||
        !(descriptor.primary == attempt.QueueCoordinators().initialQueuePrimaryGroup) ||
        attempt.QueueCoordinators().queueContinuationCoordinator.Valid() || attempt.queueContinuationCount != 0 ||
        attempt.queueFutureCount != 0 || attempt.queueContinuationHead != UINT32_MAX ||
        attempt.queueFutureHead != UINT32_MAX || attempt.QueueCoordinators().queueContinuationPrimaryGroup.Exact() ||
        attempt.QueueCoordinators().initialQueueCoordinatorReservation.Valid() || attempt.QueueCoordinators().initialQueueCoordinatorArmGroupPrepared ||
        attempt.QueueCoordinators().queueContinuationCoordinatorReservation.Valid() || attempt.QueueCoordinators().queueContinuationCoordinatorArmGroupPrepared ||
        attempt.QueueCoordinators().queueContinuationCoordinatorArmGroup.Valid() ||
        !engine.decisions.CaptureCommitted(coordinator, &decision) ||
        decision.ticket.sequence != descriptor.order.logicCommitSequence ||
        decision.world != descriptor.worldGeneration || decision.transport != engine.timelinePool.Epoch() ||
        decision.continuationGeneration != attempt.generation || decision.participantCount != 0 ||
        decision.sliceCount != 1 || decision.consumedSlices != 0 ||
        engine.decisions.HasFrontierDecisionBinding(coordinator) ||
        decision.transitionGate.Valid() ||
        decision.pages.slot != descriptor.primary.committedRow ||
        decision.pages.generation != descriptor.primary.rowClaimGeneration ||
        decision.armGroup.slot != attempt.QueueCoordinators().initialQueueCoordinatorArmGroup.slot ||
        decision.armGroup.generation != attempt.QueueCoordinators().initialQueueCoordinatorArmGroup.generation ||
        coordinator.slot >= engine.decisionRetirements.size() ||
        engine.decisionRetirements[coordinator.slot].decision.Valid() ||
        !engine.armGroups.Capture(attempt.QueueCoordinators().initialQueueCoordinatorArmGroup, &arms) ||
        arms.parent.slot != coordinator.slot || arms.parent.generation != coordinator.generation ||
        arms.memberCount != 0 || arms.tombstonedCount != 0 ||
        (arms.state != harken::ArmGroupState::Ready && arms.state != harken::ArmGroupState::AwaitingAcks &&
            arms.state != harken::ArmGroupState::Retiring) ||
        descriptor.primary.backing != harken::ScheduleGroupBacking::ImmediateLane ||
        descriptor.primary.sliceIndex != 0 ||
        !engine.timelinePool.ResolveScheduleGroupSliceProducer(descriptor.primary, &primary) ||
        !(primary.identity == descriptor.primary) ||
        primary.memberCount != 0 || primary.sourceControlCount != 0) return false;
    const auto* activation = engine.decisions.ResolveFrontierActivation(coordinator);
    const bool privateCancelled = attempt.gate.Observe(attempt.generation) ==
        harken::ImmediateEntryAttemptState::Aborted &&
        decision.audioState == harken::AudioGroupState::Pending && decision.lastAudioSequence == 0;
    const bool detached = (primary.frontier == nullptr || !primary.frontier->Valid()) &&
        !engine.timelinePool.HasFrontierOwnerOperations(descriptor.entry.owner, coordinator);
    if (attempt.privateInitialActivationCancelled)
        return privateCancelled && activation == nullptr && detached && decision.futurePinCount == 0 &&
            engine.timelinePool.PrivateImmediateLaneGroupRetirementReady(descriptor.primary,
                observedAudioSequence);
    if (activation == nullptr) return false;
    const bool prepared = activation->State() == harken::FrontierReceiptState::Prepared;
    // A previous cleanup pass may have detached bindings before cancelling the activation.
    if (!detached) {
        if (primary.frontier == nullptr || !primary.frontier->Valid()) return false;
        const auto& binding = *primary.frontier;
        if (binding.role != harken::FrontierGroupRole::Coordinator ||
        !(binding.entry == descriptor.entry) || !(binding.primary == descriptor.primary) ||
        binding.operation.kind != harken::FrontierOperationKind::Entry ||
        !(binding.operation.owner == descriptor.entry.owner) ||
        !(binding.operation.group == descriptor.primary) ||
        !(binding.operation.order == descriptor.order) ||
            binding.operation.world != decision.world || binding.operation.transport != decision.transport)
            return false;
    } else if (!prepared) return false;
    const auto& actual = activation->Descriptor();
    if (!(actual.entry == descriptor.entry) || !(actual.primary == descriptor.primary) ||
        !(actual.order == descriptor.order) || actual.worldGeneration != descriptor.worldGeneration ||
        actual.worldSemanticFingerprint != descriptor.worldSemanticFingerprint ||
        actual.programGeneration != descriptor.programGeneration || actual.expectedMemberCount != 0 ||
        actual.expectedEntryEventCount != 1) return false;
    harken::FrontierActivationSidecarSnapshot sidecar{};
    if (!engine.decisions.CaptureFrontierActivationSidecar(coordinator, descriptor.entry,
            observedAudioSequence, &sidecar) || !(sidecar.primary == descriptor.primary) ||
        decision.futurePinCount != (sidecar.observerPinHeld ? 1u : 0u)) return false;
    if (prepared)
        return privateCancelled && sidecar.pagePinHeld && sidecar.observerPinHeld &&
            engine.decisions.MatchesPreparedFrontierActivationPool(descriptor.entry, engine.timelinePool) &&
            engine.timelinePool.PrivateScheduleGroupBindable(descriptor.primary) &&
            (detached || engine.timelinePool.PrivateImmediateLaneFrontierRollbackReady(descriptor.primary));
    if (activation->State() == harken::FrontierReceiptState::Pending)
        return sidecar.pagePinHeld && sidecar.observerPinHeld;
    harken::FrontierActivationReceipt receipt{};
    return activation->Read(descriptor.entry, observedAudioSequence, &receipt) ==
            harken::FrontierReceiptRead::Ready && receipt.entry == descriptor.entry &&
        receipt.order == descriptor.order &&
        receipt.outcome == harken::FrontierReceiptOutcome::DefinitivelyNotApplied &&
        receipt.reason == harken::FrontierReceiptReason::Cancelled;
}

bool ReleaseInitialQueueFrontierBindings(
    harken::Engine& engine,
    harken::EngineImmediateEntryAttempt& attempt,
    std::uint64_t observedAudioSequence) noexcept {
    const auto ready = [&](harken::DecisionToken coordinator,
                           const harken::FrontierActivationDescriptor& descriptor) {
        if (!coordinator.Valid()) return true;
        if (SameCanonicalDecision(coordinator, attempt.QueueCoordinators().initialQueueCoordinator) &&
            !descriptor.Valid()) return PrivateStoppedRootQueueCoordinatorReady(engine, attempt);
        auto* activation = engine.decisions.ResolveFrontierActivation(coordinator);
        harken::FrontierActivationReceipt receipt{};
        if (activation == nullptr ||
            !(activation->Descriptor().entry == descriptor.entry)) return false;
        auto read = activation->Read(descriptor.entry,
            observedAudioSequence, &receipt);
        if (read == harken::FrontierReceiptRead::InFlight &&
            attempt.queueContinuationFailed) {
            (void)activation->Cancel(descriptor.entry,
                harken::AudioSliceInvalidateReason::Cancel);
            read = activation->Read(descriptor.entry,
                observedAudioSequence, &receipt);
        }
        return read == harken::FrontierReceiptRead::Ready;
    };
    if (!ready(attempt.QueueCoordinators().initialQueueCoordinator, attempt.QueueCoordinators().initialQueueDescriptor) ||
        !ready(attempt.QueueCoordinators().queueContinuationCoordinator,
            attempt.QueueCoordinators().queueContinuationDescriptor)) return false;
    const bool released = (!attempt.QueueCoordinators().initialQueueCoordinator.Valid() ||
            ReleaseInitialFrontierBindings(engine,
                attempt.QueueCoordinators().initialQueueDescriptor.entry, observedAudioSequence)) &&
        (!attempt.QueueCoordinators().queueContinuationCoordinator.Valid() ||
            ReleaseInitialFrontierBindings(engine,
                attempt.QueueCoordinators().queueContinuationDescriptor.entry,
                observedAudioSequence));
    if (!released) return false;
    if (attempt.QueueCoordinators().queueContinuationCoordinator.Valid()) {
        const auto coordinator = attempt.QueueCoordinators().queueContinuationCoordinator;
        auto* activation = engine.decisions.ResolveFrontierActivation(
            coordinator);
        harken::FrontierActivationReceipt receipt{};
        if (activation == nullptr ||
            activation->Read(attempt.QueueCoordinators().queueContinuationDescriptor.entry,
                observedAudioSequence, &receipt) !=
                harken::FrontierReceiptRead::Ready ||
            !engine.decisions.ReconcileFrontierActivation(coordinator,
                attempt.QueueCoordinators().queueContinuationDescriptor.entry,
                observedAudioSequence, &receipt)) return false;
        const auto group = attempt.QueueCoordinators().queueContinuationCoordinatorArmGroup;
        harken::ArmGroupSnapshot groupSnapshot{};
        if (group.Valid() && engine.armGroups.Capture(group, &groupSnapshot) &&
            groupSnapshot.state != harken::ArmGroupState::Retiring &&
            !engine.armGroups.BeginRetire(group)) return false;
        if (!TransferDecisionRetirement(engine, coordinator, false, group))
            return false;
        attempt.PreparedQueueCoordinators().queueContinuationCoordinator = {};
    }
    return true;
}

bool ReleasePreHandoffCommittedInitialQueue(
    harken::Engine& engine, harken::EngineImmediateEntryAttempt& attempt,
    std::uint64_t observedAudioSequence) noexcept {
    if (!attempt.HasQueueCoordinators()) return true;
    const auto settle = [&](harken::DecisionToken& coordinator,
                            harken::FrontierActivationDescriptor& descriptor,
                            harken::ArmGroupToken group,
                            bool& preparedActivationCancelled) {
        if (!coordinator.Valid()) return true;
        if (descriptor.Valid()) {
            auto* activation = engine.decisions.ResolveFrontierActivation(
                coordinator);
            if (preparedActivationCancelled) {
                harken::DecisionCommittedSnapshot decision{};
                harken::SchedulePageGroupView primary{};
                if (activation != nullptr ||
                    !SameCanonicalDecision(coordinator, descriptor.entry.coordinator) ||
                    !engine.decisions.CaptureCommitted(coordinator, &decision) ||
                    decision.continuationGeneration != attempt.generation ||
                    decision.ticket.sequence != descriptor.order.logicCommitSequence ||
                    decision.world != descriptor.worldGeneration ||
                    decision.transport != engine.timelinePool.Epoch() ||
                    decision.futurePinCount != 0 || decision.lastAudioSequence != 0 ||
                    decision.audioState != harken::AudioGroupState::Pending ||
                    decision.pages.slot != descriptor.primary.committedRow ||
                    decision.pages.generation != descriptor.primary.rowClaimGeneration ||
                    decision.armGroup.slot != group.slot || decision.armGroup.generation != group.generation ||
                    engine.decisions.HasFrontierDecisionBinding(coordinator) ||
                    engine.timelinePool.HasFrontierOwnerOperations(descriptor.entry.owner, coordinator) ||
                    !engine.timelinePool.ResolveScheduleGroupSliceProducer(descriptor.primary, &primary) ||
                    (primary.frontier != nullptr && primary.frontier->Valid()) ||
                    !engine.timelinePool.PrivateImmediateLaneGroupRetirementReady(descriptor.primary,
                        observedAudioSequence)) return false;
            } else if (activation == nullptr || !(activation->Descriptor().entry == descriptor.entry)) {
                return false;
            } else if (activation->State() ==
                    harken::FrontierReceiptState::Prepared) {
                if (!ReleaseInitialFrontierBindings(engine, descriptor.entry,
                        observedAudioSequence) ||
                    !engine.decisions.CancelPreparedFrontierActivation(
                        coordinator)) return false;
                preparedActivationCancelled = true;
            } else {
                harken::FrontierActivationReceipt receipt{};
                auto read = activation->Read(descriptor.entry,
                    observedAudioSequence, &receipt);
                if (read == harken::FrontierReceiptRead::InFlight) {
                    const auto cancelled = activation->Cancel(descriptor.entry,
                        harken::AudioSliceInvalidateReason::Cancel);
                    if (cancelled == harken::FrontierCancelDisposition::Stale)
                        return false;
                    read = activation->Read(descriptor.entry,
                        observedAudioSequence, &receipt);
                }
                if (read != harken::FrontierReceiptRead::Ready ||
                    !ReleaseInitialFrontierBindings(engine, descriptor.entry,
                        observedAudioSequence) ||
                    !engine.decisions.ReconcileFrontierActivation(
                        coordinator, descriptor.entry, observedAudioSequence,
                        &receipt)) return false;
            }
        }
        harken::ArmGroupSnapshot snapshot{};
        if (group.Valid() && engine.armGroups.Capture(group, &snapshot) &&
            snapshot.state != harken::ArmGroupState::Retiring &&
            !engine.armGroups.BeginRetire(group)) return false;
        if (!TransferDecisionRetirement(engine, coordinator, false, group))
            return false;
        coordinator = {};
        return true;
    };
    return settle(attempt.PreparedQueueCoordinators().initialQueueCoordinator,
               attempt.PreparedQueueCoordinators().initialQueueDescriptor,
               attempt.QueueCoordinators().initialQueueCoordinatorArmGroup,
               attempt.privateInitialActivationCancelled) &&
        settle(attempt.PreparedQueueCoordinators().queueContinuationCoordinator,
               attempt.PreparedQueueCoordinators().queueContinuationDescriptor,
               attempt.QueueCoordinators().queueContinuationCoordinatorArmGroup,
               attempt.privateContinuationActivationCancelled);
}

bool InitialQueueNativeManifestOwnerMatches(const harken::Engine& engine,
    const harken::EngineImmediateEntryAttempt& attempt,
    const harken::FrontierGroupBinding& binding,
    const harken::FrontierActivationDescriptor& descriptor) noexcept {
    if (engine.HasInitialSoundQueueCohort(attempt)) {
        const bool continuation = descriptor.entry == attempt.QueueCoordinators().queueContinuationDescriptor.entry;
        if (!(descriptor.entry == attempt.QueueCoordinators().initialQueueDescriptor.entry) && !continuation) return false;
        if (binding.role == harken::FrontierGroupRole::Coordinator)
            return binding.operation.owner == descriptor.entry.owner &&
                engine.MatchesInitialSoundQueueFrontierOwner(attempt, binding.operation.owner, continuation);
        return binding.role == harken::FrontierGroupRole::EntryMember &&
            engine.MatchesInitialSoundQueueFrontierOwner(attempt, binding.operation.owner, true) &&
            engine.MatchesInitialSoundQueueFrontierOwner(attempt, descriptor.entry.owner, continuation);
    }
    return binding.operation.owner.serviceSlot == attempt.initialService.slot &&
        binding.operation.owner.serviceGeneration == attempt.initialService.generation &&
        binding.operation.owner == descriptor.entry.owner;
}

bool ServicePrivateInitialQueuePinGroupCleanup(
    harken::Engine& engine, harken::EngineImmediateEntryAttempt& attempt) noexcept {
    using Phase = harken::InitialQueuePrivateCleanupPhase;
    if (attempt.active && attempt.privateCleanupPhase == Phase::Finished)
        return true;
    if (!attempt.active || attempt.privateCleanupPhase == Phase::None ||
        !attempt.QueueCoordinators().initialQueueCoordinator.Valid() || !attempt.lane.Valid() ||
        !engine.immediateActionLane.OwnsNeverCommitted(
            attempt.lane, attempt.root)) return false;
    const auto initial = std::find_if(engine.playableServices.begin(),
        engine.playableServices.end(), [&](const auto& row) {
            return row.identity == attempt.initialService &&
                row.invocationGeneration == attempt.initialInvocationGeneration &&
                row.PendingImmediateCohortRoot() == attempt.root;
        });
    if (initial == engine.playableServices.end()) return false;
    const auto count = engine.immediateActionLane.PrivatePinGroupCount(
        attempt.lane);
    if (count == 0 || count > engine.config.maxScheduleGroupHeadersPerPage)
        return false;
    const auto descriptorFor = [&](const harken::FrontierEntryReceiptRef& entry)
        -> const harken::FrontierActivationDescriptor* {
        if (entry == attempt.QueueCoordinators().initialQueueDescriptor.entry)
            return &attempt.QueueCoordinators().initialQueueDescriptor;
        if (attempt.QueueCoordinators().queueContinuationCoordinator.Valid() &&
            entry == attempt.QueueCoordinators().queueContinuationDescriptor.entry)
            return &attempt.QueueCoordinators().queueContinuationDescriptor;
        return nullptr;
    };
    if (attempt.privateCleanupPhase == Phase::Prove) {
        if (attempt.gate.Observe(attempt.generation) !=
            harken::ImmediateEntryAttemptState::Preparing) return false;
        if (attempt.privateVoiceCount == 0) {
            std::uint32_t captured = 0;
            for (const auto& installation : engine.timelineVoiceInstallIdentities) {
                if (installation.renderHandle == 0) continue;
                const harken::EnginePlayableServiceRow* service = nullptr;
                for (const auto& row : engine.playableServices) {
                    if (row.phase == harken::EnginePlayableStartPhase::Free ||
                        !row.BelongsToImmediateCohort(attempt.root) ||
                        (row.invocationGeneration != attempt.initialInvocationGeneration &&
                         !engine.MatchesInitialSoundQueueParticipant(attempt, row)) ||
                        row.rootInstance != installation.rootInstance) continue;
                    if (service != nullptr || row.frontierArmPin.Valid()) return false;
                    service = &row;
                }
                if (service == nullptr) continue;
                const auto owner = engine.ledger.OwnerForRender(
                    installation.renderHandle);
                if (captured >= attempt.privateVoices.size() ||
                    !installation.startArm.Valid() ||
                    !installation.releaseObserver.Valid() ||
                    !owner.live ||
                    owner.visibility != harken::VoiceLedger::PublicVisibility::
                        PlayableOwnedInternal ||
                    owner.parent.internalToken != installation.rootInstance ||
                    engine.timelineArms.Resolve(installation.startArm) == nullptr)
                    return false;
                auto& voice = attempt.privateVoices[captured++];
                voice = {};
                voice.render = installation.renderHandle;
                voice.rootInstance = installation.rootInstance;
                voice.startArm = installation.startArm;
                voice.release = installation.releaseObserver;
                voice.service = service->identity;
                voice.capturedAudioSequence = engine.mixer.BlocksRendered();
            }
            if (captured == 0) return false;
            attempt.privateVoiceCount = captured;
        }
        for (auto token : {attempt.QueueCoordinators().initialQueueCoordinator,
                           attempt.QueueCoordinators().queueContinuationCoordinator}) {
            if (!token.Valid()) continue;
            const auto* activation =
                engine.decisions.ResolveFrontierActivation(token);
            const auto& descriptor = token.slot ==
                    attempt.QueueCoordinators().initialQueueCoordinator.slot &&
                    token.generation == attempt.QueueCoordinators().initialQueueCoordinator.generation
                ? attempt.QueueCoordinators().initialQueueDescriptor
                : attempt.QueueCoordinators().queueContinuationDescriptor;
            if (activation == nullptr ||
                activation->State() != harken::FrontierReceiptState::Prepared ||
                !(activation->Descriptor().entry == descriptor.entry) ||
                !engine.decisions.CanRollbackPreparedFrontierDecision(
                    token, token)) return false;
        }
        std::uint32_t coordinators = 0;
        std::uint32_t members = 0;
        for (std::uint32_t i = 0; i < count; ++i) {
            harken::ScheduleGroupSliceIdentity identity{};
            harken::SchedulePageGroupView group{};
            if (!engine.immediateActionLane.CapturePrivatePinGroup(
                    attempt.lane, i, &identity) ||
                !engine.timelinePool.PrivateImmediateLaneFrontierRollbackReady(
                    identity) ||
                !engine.timelinePool.ResolveScheduleGroupSliceProducer(
                    identity, &group) ||
                group.frontier == nullptr || group.lease == nullptr ||
                !(group.frontier->operation.group == identity)) return false;
            const auto* descriptor = descriptorFor(group.frontier->entry);
            if (descriptor == nullptr ||
                !InitialQueueNativeManifestOwnerMatches(engine, attempt, *group.frontier, *descriptor) ||
                !(group.frontier->primary == descriptor->primary))
                return false;
            if (group.frontier->role ==
                    harken::FrontierGroupRole::Coordinator) {
                if (!(identity == descriptor->primary) ||
                    group.memberCount != 0) return false;
                ++coordinators;
            } else if (group.frontier->role ==
                    harken::FrontierGroupRole::EntryMember) {
                if (!engine.decisions.CanRollbackPreparedFrontierDecision(
                        identity.decision, descriptor->entry.coordinator,
                        group.frontier)) return false;
                ++members;
            } else return false;
            for (std::uint16_t armIndex = 0;
                 armIndex < group.memberCount; ++armIndex)
                if (!engine.timelineArms.PrivateFrontierAdmissionReady(
                        group.members[armIndex], *group.frontier,
                        *group.lease) &&
                    !engine.immediateActionLane.PrivateInstalledInitialArmRollbackReady(
                        attempt.lane, attempt.root, engine.timelineArms,
                        engine.timelinePool, group.members[armIndex],
                        *group.frontier, *group.lease)) return false;
        }
        if (coordinators != (attempt.QueueCoordinators().queueContinuationCoordinator.Valid()
                ? 2u : 1u) || members == 0) return false;
        if (!engine.immediateActionLane.Cancel(attempt.lane)) return false;
        attempt.privateCleanupPhase = Phase::Members;
    }
    if (attempt.privateCleanupPhase == Phase::Members) {
        for (std::uint32_t i = 0; i < count; ++i) {
            harken::ScheduleGroupSliceIdentity identity{};
            harken::SchedulePageGroupView group{};
            if (!engine.immediateActionLane.CapturePrivatePinGroup(
                    attempt.lane, i, &identity) ||
                !engine.timelinePool.ResolveScheduleGroupSliceProducer(
                    identity, &group) || group.frontier == nullptr)
                return false;
            if (group.frontier->role !=
                harken::FrontierGroupRole::EntryMember) continue;
            const auto* descriptor = descriptorFor(group.frontier->entry);
            if (descriptor == nullptr ||
                !engine.decisions.RollbackPreparedFrontierDecision(
                    identity.decision, descriptor->entry.coordinator,
                    group.frontier)) return false;
            const auto& owner = group.frontier->operation.owner;
            for (auto& row : engine.playableServices) {
                if (row.phase == harken::EnginePlayableStartPhase::Free ||
                    row.PendingImmediateCohortRoot() != attempt.root ||
                    row.identity.slot != owner.serviceSlot ||
                    row.identity.generation != owner.serviceGeneration ||
                    row.QueueFiling().queueDecision.slot != identity.decision.slot ||
                    row.QueueFiling().queueDecision.generation !=
                        identity.decision.generation) continue;
                // The member decision is Open again; the prepared Queue
                // resources remain owned by the row for normal cancellation.
                row.QueueFiling().queueDecisionCommitted = false;
                break;
            }
        }
        attempt.privateCleanupPhase = Phase::LanePins;
    }
    if (attempt.privateCleanupPhase == Phase::LanePins) {
        if (!engine.immediateActionLane.ReleasePrivatePinGroupOwnership(
                attempt.lane, engine.timelinePool) &&
            !engine.immediateActionLane.ReleaseCancelledPrivateInitialPins(
                attempt.lane, attempt.root, engine.timelineArms,
                engine.timelinePool, engine.decisions,
                engine.mixer.BlocksRendered())) return false;
        attempt.privateCleanupPhase = Phase::RootReaders;
    }
    if (attempt.privateCleanupPhase == Phase::RootReaders) {
        const auto completed = engine.mixer.BlocksRendered();
#if defined(HARKEN_TEST_CORE_INJECTION)
        if (engine.forceInitialQueuePrivateRootReaderYieldAfterForTest == UINT32_MAX - 1u) {
            if (completed <= engine.forceInitialQueuePrivateRootReaderYieldSequenceForTest)
                return false;
            engine.forceInitialQueuePrivateRootReaderYieldAfterForTest = UINT32_MAX;
        }
#endif
        for (std::uint32_t i = 0; i < attempt.privateVoiceCount; ++i) {
            auto& voice = attempt.privateVoices[i];
            if (voice.rootArmComplete) continue;
            const auto arm = voice.startArm;
            if (!arm.Valid() || arm.slot >= engine.initialFrontierArmPins.size() ||
                voice.render != ((static_cast<std::uint64_t>(
                    arm.renderGeneration) << 32) | arm.renderSlot)) return false;
            auto* row = engine.timelineArms.RowAt(arm.slot);
            if (row == nullptr || row->reservation.test_and_set(std::memory_order_acquire))
                return false;
            harken::TimelineArmObservation actual{};
            const bool originalRow = engine.timelineArms.Observe(arm, &actual) &&
                row->generation == arm.generation && row->renderSlot == arm.renderSlot &&
                row->renderGeneration == arm.renderGeneration;
            row->reservation.clear(std::memory_order_release);
            if (!originalRow) return false;
            auto& owned = engine.initialFrontierArmPins[arm.slot];
            if (owned.pin.Valid()) {
                const bool cohortEntry =
                    owned.entry == attempt.QueueCoordinators().initialQueueDescriptor.entry ||
                    (attempt.QueueCoordinators().queueContinuationCoordinator.Valid() &&
                     owned.entry == attempt.QueueCoordinators().queueContinuationDescriptor.entry);
                if (voice.rootReaderReleased ||
                    owned.arm.slot != arm.slot ||
                    owned.arm.generation != arm.generation ||
                    owned.arm.renderSlot != arm.renderSlot ||
                    owned.arm.renderGeneration != arm.renderGeneration ||
                    !cohortEntry ||
                    row->frontierReaderPins.load(std::memory_order_acquire) == 0 ||
                    row->frontierAdmission == nullptr ||
                    row->frontierAdmissionLease == nullptr ||
                    !owned.pin.Release(completed)) return false;
                voice.rootReaderReleased = true;
                owned.arm = {};
                owned.entry = {};
            } else if (!voice.rootReaderReleased &&
                       (row->frontierAdmission != nullptr ||
                        row->frontierAdmissionLease != nullptr)) return false;
            if (row->reservation.test_and_set(std::memory_order_acquire)) return false;
            const auto lastRead = row->frontierLastReadSequence.load(std::memory_order_acquire);
            const bool rootComplete = engine.timelineArms.Observe(arm, &actual) &&
                row->generation == arm.generation && row->renderSlot == arm.renderSlot &&
                row->renderGeneration == arm.renderGeneration &&
                row->frontierReaderPins.load(std::memory_order_acquire) == 0 &&
                row->frontierAdmissionFinished.load(std::memory_order_acquire) &&
                row->frontierActiveLease.load(std::memory_order_acquire) == nullptr &&
                (lastRead == 0 || completed > lastRead);
            row->reservation.clear(std::memory_order_release);
            if (!rootComplete) return false;
            voice.rootArmComplete = true;
#if defined(HARKEN_TEST_CORE_INJECTION)
            if (engine.forceInitialQueuePrivateRootReaderYieldAfterForTest == i) {
                engine.forceInitialQueuePrivateRootReaderYieldSequenceForTest =
                    completed;
                engine.forceInitialQueuePrivateRootReaderYieldAfterForTest =
                    UINT32_MAX - 1u;
                return false;
            }
#endif
        }
        attempt.privateCleanupPhase = Phase::Bindings;
    }
    if (attempt.privateCleanupPhase == Phase::Bindings) {
        if (!attempt.privateInitialBindingsReleased) {
            if (!ReleaseInitialFrontierBindings(engine,
                    attempt.QueueCoordinators().initialQueueDescriptor.entry, 0)) return false;
            attempt.privateInitialBindingsReleased = true;
        }
        if (attempt.QueueCoordinators().queueContinuationCoordinator.Valid() &&
            !attempt.privateContinuationBindingsReleased) {
            if (!ReleaseInitialFrontierBindings(engine,
                    attempt.QueueCoordinators().queueContinuationDescriptor.entry, 0)) return false;
            attempt.privateContinuationBindingsReleased = true;
        }
        attempt.privateCleanupPhase = Phase::Coordinators;
    }
    if (attempt.privateCleanupPhase == Phase::Coordinators) {
        if (!attempt.privateInitialCoordinatorRolledBack) {
            if (!engine.decisions.RollbackPreparedFrontierDecision(
                    attempt.QueueCoordinators().initialQueueCoordinator,
                    attempt.QueueCoordinators().initialQueueCoordinator)) return false;
            attempt.privateInitialCoordinatorRolledBack = true;
        }
        if (attempt.QueueCoordinators().queueContinuationCoordinator.Valid() &&
            !attempt.privateContinuationCoordinatorRolledBack) {
            if (!engine.decisions.RollbackPreparedFrontierDecision(
                    attempt.QueueCoordinators().queueContinuationCoordinator,
                    attempt.QueueCoordinators().queueContinuationCoordinator)) return false;
            attempt.privateContinuationCoordinatorRolledBack = true;
        }
        attempt.privateCleanupPhase = Phase::StopQueued;
    }
    if (attempt.privateCleanupPhase == Phase::StopQueued) {
        for (std::uint32_t i = 0; i < attempt.privateVoiceCount; ++i) {
            auto& voice = attempt.privateVoices[i];
            if (voice.stopQueued || engine.voices.ReleaseObserved(voice.release))
                continue;
            if (!engine.voices.IsAlive(voice.render) ||
                engine.ledger.IsTerminating(voice.render)) continue;
#if defined(HARKEN_TEST_CORE_INJECTION)
            if (engine.forceInitialQueuePrivateStopPushFailureAtForTest == i) {
                harken::CommandRecord filler{};
                filler.opcode = harken::kOpcodeStop;
                filler.payload.stop.handle = UINT64_MAX;
                while (engine.commands.FreeSlots() > 0) {
                    if (!engine.commands.TryPush(filler)) return false;
                }
                engine.forceInitialQueuePrivateStopRetrySequenceForTest =
                    engine.mixer.BlocksRendered();
                engine.forceInitialQueuePrivateStopPushFailureAtForTest =
                    UINT32_MAX - 1u;
            } else if (engine.forceInitialQueuePrivateStopPushFailureAtForTest ==
                    UINT32_MAX - 1u) {
                if (engine.mixer.BlocksRendered() <=
                    engine.forceInitialQueuePrivateStopRetrySequenceForTest)
                    return false;
                engine.forceInitialQueuePrivateStopPushFailureAtForTest = UINT32_MAX;
            }
#endif
            harken::CommandRecord stop{};
            stop.opcode = harken::kOpcodeStop;
            stop.payload.stop.handle = voice.render;
            stop.payload.stop.fadeMs = 0;
            if (!engine.commands.TryPush(stop)) return false;
            engine.ledger.MarkTerminating(voice.render);
            voice.stopQueued = true;
            voice.stopQueuedAudioSequence = engine.mixer.BlocksRendered();
        }
        attempt.privateCleanupPhase = Phase::VoiceReceipt;
    }
    if (attempt.privateCleanupPhase == Phase::VoiceReceipt) {
        const auto completed = engine.mixer.BlocksRendered();
        for (std::uint32_t i = 0; i < attempt.privateVoiceCount; ++i) {
            const auto& voice = attempt.privateVoices[i];
            const auto fence = voice.stopQueued
                ? voice.stopQueuedAudioSequence : voice.capturedAudioSequence;
            if (!engine.voices.ReleaseObserved(voice.release) ||
                engine.voices.IsAlive(voice.render) ||
                completed <= fence ||
                engine.ledger.OwnerForRender(voice.render).live) return false;
        }
        for (std::uint32_t i = 0; i < attempt.privateVoiceCount; ++i) {
            const auto& voice = attempt.privateVoices[i];
            // The whole original physical receipt prefix is complete. This
            // exact clear preserves absent or independently reissued mirrors.
            (void)engine.ClearOriginalTimelineVoiceInstallIdentity(
                voice.render, voice.release, voice.startArm);
        }
        attempt.privateCleanupPhase = Phase::Activations;
    }
    if (attempt.privateCleanupPhase == Phase::Activations) {
        auto* original = harken::Engine::ResolveOriginalQueueConditionalBaseline(
            &engine, engine.queueInstances, attempt.queueContinuationQueue);
        if (original != nullptr) {
            // The real private readers, coordinators and physical voices have
            // returned. Native Queue failure must return its original clock
            // and group loans before the activation and Lane retirement.
            auto* queue = engine.HasInitialSoundQueueCohort(attempt)
                ? engine.ResolveInitialSoundQueueParticipant(attempt) : &*initial;
            const auto completed = engine.mixer.BlocksRendered();
            if (queue == nullptr || !queue->InvocationValid() ||
                queue->PendingImmediateCohortRoot() != attempt.root ||
                queue->identity != attempt.queueContinuationService ||
                queue->queueInstance.slot != attempt.queueContinuationQueue.slot ||
                queue->queueInstance.generation != attempt.queueContinuationQueue.generation ||
                queue->QueueFiling().queueConditional.version != original->Version().version ||
                !engine.queueInstances.IsOriginalConditionalFutureReservationFor(
                    *original, engine.originalQueueLifetimeHolders[queue->queueInstance.slot],
                    queue->queueInstance, queue->QueueFiling().queueConditional, queue->QueueFiling().queueDecision,
                    queue->QueuePayload().queueCurrentOccurrence) ||
                completed > UINT64_MAX / engine.config.blockFrames ||
                !FailQueueForInvalidation(engine, *queue,
                    completed * engine.config.blockFrames,
                    harken::QueueFailureReason::TargetPreparationFailed,
                    harken::ConditionalQueueActivation::InvalidatedIdentity,
                    harken::PlayableControlReason::StartRefused)) return false;
        }
        if (!attempt.privateInitialActivationCancelled) {
            if (!engine.decisions.CancelPreparedFrontierActivation(
                    attempt.QueueCoordinators().initialQueueCoordinator)) return false;
            attempt.privateInitialActivationCancelled = true;
        }
        if (attempt.QueueCoordinators().queueContinuationCoordinator.Valid() &&
            !attempt.privateContinuationActivationCancelled) {
            if (!engine.decisions.CancelPreparedFrontierActivation(
                    attempt.QueueCoordinators().queueContinuationCoordinator)) return false;
            attempt.privateContinuationActivationCancelled = true;
        }
        if (!engine.RetireOriginalImmediateEntryLane(attempt, engine.mixer.BlocksRendered())) return false;
        attempt.lane = {};
        attempt.privateCleanupPhase = Phase::Finished;
    }
    return attempt.privateCleanupPhase == Phase::Finished;
}

bool HasPlainInitialQueueCurrentLane(
    const harken::EngineImmediateEntryAttempt& attempt,
    const harken::EnginePlayableServiceRow& root) noexcept {
    return attempt.active && attempt.lane.Valid() &&
        attempt.originalLaneDemand.groups == 0 &&
        attempt.originalLaneDemand.members == 0 &&
        attempt.originalLaneDemand.events == 1 &&
        attempt.originalLaneDemand.buckets == 1 &&
        attempt.entryEventCount == 1 && attempt.entryQuantum == attempt.lastQuantum &&
        attempt.producerSlot == UINT32_MAX && attempt.producerGeneration == 0 &&
        attempt.privateVcProducerCount == 0 && !attempt.privateVcProducerHead.Valid() &&
        !attempt.QueueCoordinators().initialQueueCoordinator.Valid() &&
        !attempt.QueueCoordinators().initialQueueDescriptor.Valid() &&
        !attempt.QueueCoordinators().initialQueuePrimaryGroup.Exact() &&
        !attempt.QueueCoordinators().initialQueueCoordinatorArmGroup.Valid() &&
        !attempt.QueueCoordinators().queueContinuationCoordinator.Valid() &&
        attempt.queueContinuationCount == 0 && attempt.queueFutureCount == 0 &&
        !root.frontierEntry.Valid() && !root.variableControlInstance.Valid() &&
        root.identity == attempt.initialService && root.InvocationValid() &&
        root.invocationGeneration == attempt.initialInvocationGeneration &&
        root.BelongsToImmediateCohort(attempt.root) &&
        root.immediateLane.slot == attempt.lane.slot &&
        root.immediateLane.generation == attempt.lane.generation;
}

bool ProvePlainInitialQueueCurrentStart(
    harken::Engine& engine, const harken::EngineImmediateEntryAttempt& attempt,
    const harken::EnginePlayableServiceRow& root,
    const harken::EnginePlayableServiceRow& current,
    std::uint64_t observedAudioSequence, bool* started) noexcept {
    // Stop advances only the root epoch. The outstanding receipt still
    // belongs to the exact original child, Source and installation.
    const auto rootOwner = engine.playableInstances.Classify(root.ownerInstance);
    const bool stopped = root.phase == harken::EnginePlayableStartPhase::Cancelling &&
        root.controlReason == harken::PlayableControlReason::StopRequested &&
        root.controlLifecycle == harken::PlayableControlLifecycle::Cancelling &&
        rootOwner.live && rootOwner.scheduleEpoch > root.ownerEpoch;
    if (started == nullptr || !HasPlainInitialQueueCurrentLane(attempt, root) ||
        !IsInitialQueueTimingOnlyCurrent(current) || !current.parentService.Valid() ||
        current.actionPrepared ||
        ResolvePlainInitialForwardedResource(engine, root, false, false,
            stopped ? rootOwner.scheduleEpoch : 0) != &current ||
        current.invocation != root.invocation ||
        current.invocationGeneration != root.invocationGeneration ||
        current.immediateLane.slot != attempt.lane.slot ||
        current.immediateLane.generation != attempt.lane.generation ||
        !engine.playablePartitions.Owns(current.partition, current.identity) ||
        engine.config.blockFrames == 0 ||
        current.QueuePayload().queueCurrentScheduleBase >= engine.PlayableMemberCount())
        return false;
    const auto slot = current.QueuePayload().queueCurrentScheduleBase;
    const auto base = engine.playableStorage.MemberBase(current.partition.slot);
    if (slot < base || slot - base >= engine.playableStorage.memberStride) return false;
    const auto& physical = engine.ReadPlayableMember(slot).completion;
    const auto* source = engine.sourceTerminals.Resolve(physical.source);
    const auto leaf = engine.playableInstances.Classify(physical.leafInstance);
    const auto owner = engine.playableInstances.Classify(current.ownerInstance);
    const auto* parent = engine.ResolvePlayableService(current.parentService);
    const auto& program = current.schedule;
    const auto* runtime = program.runtimeProgram.program;
    const auto* arm = engine.timelineArms.RowAt(current.arm.slot);
    harken::TimelineArmObservation observation{};
    harken::EngineTimelineVoiceInstallIdentity installation{};
    harken::CompletionMutationBinding mutation{};
    harken::CompletionOwnerRef completionOwner{};
    const auto& completion = current.QueuePayload().queueCurrentCompletion;
    const auto sameArm = [&](harken::TimelineArmToken token) {
        return token.slot == current.arm.slot && token.generation == current.arm.generation &&
            token.renderSlot == current.arm.renderSlot &&
            token.renderGeneration == current.arm.renderGeneration;
    };
    if (!owner.live || owner.scheduleEpoch != current.ownerEpoch ||
        parent == nullptr || owner.parent != parent->ownerInstance || !rootOwner.live ||
        (!stopped && rootOwner.scheduleEpoch != root.ownerEpoch) ||
        !leaf.live || leaf.scheduleEpoch != physical.leafEpoch ||
        leaf.parent != current.ownerInstance || source == nullptr ||
        source->leaf != physical.leafInstance || source->acceptedEpoch != physical.leafEpoch ||
        source->render != current.renderHandle || source->controller != current.rootInstance ||
        engine.ResolveSourceResourceOwner(source->resourceOwner) != &current ||
        source->release.slot != current.releaseObserver.slot ||
        source->release.targetSequence != current.releaseObserver.targetSequence ||
        engine.ReadPlayableMember(slot).render != current.renderHandle ||
        !sameArm(engine.ReadPlayableMember(slot).arm) ||
        program.eventCount != 1 || program.events == nullptr ||
        program.events[0].frameOffsetFromEntry != 0 ||
        !sameArm(program.armToken) || !sameArm(program.events[0].armToken) ||
        runtime == nullptr || runtime->generation != physical.leafInstance ||
        runtime->generation != program.runtimeProgram.programGeneration ||
        runtime->payloadCount != 1 || runtime->payloads == nullptr ||
        program.events[0].payload != 0 ||
        runtime->payloads[0].kind != harken::TimelineEventKind::Start ||
        !engine.timelineArms.Observe(current.arm, &observation) ||
        arm == nullptr || arm->renderSlot != current.arm.renderSlot ||
        arm->renderGeneration != current.arm.renderGeneration ||
        arm->programGeneration != runtime->generation ||
        arm->target != runtime->payloads[0].target || arm->parentGroup.Valid() ||
        arm->frontierAdmission != nullptr ||
        arm->startFrame != current.startFrame || program.entryAnchorFrame != current.startFrame ||
        current.startFrame / engine.config.blockFrames != attempt.entryQuantum ||
        !engine.CaptureTimelineVoiceInstallIdentity(current.renderHandle, &installation) ||
        installation.rootInstance != root.rootInstance ||
        installation.renderHandle != current.renderHandle ||
        installation.target != arm->target || !sameArm(installation.startArm) ||
        installation.onsetFrame != current.startFrame ||
        installation.releaseObserver.slot != source->release.slot ||
        installation.releaseObserver.targetSequence != source->release.targetSequence ||
        !engine.timelineOccurrences.CaptureCompletionOwner(current.QueuePayload().queueCurrentOccurrence,
            &completionOwner) || !harken::SameCompletionOwner(completionOwner, completion.owner) ||
        !harken::SameCompletionOwner(completion.owner,
            harken::CompletionOwnerRef::Single(current.QueueFiling().queueDecision,
                completion.playbackFactsRevision)) ||
        completion.absoluteLogicalStartFrame != current.startFrame ||
        completion.absoluteLogicalCompleteFrame != current.QueuePayload().queueCompletionFrame ||
        completion.renderGeneration != current.arm.renderGeneration) return false;
    const auto* progress = engine.timelineOccurrences.CompletionProgressOf(current.QueuePayload().queueCurrentOccurrence);
    const auto* voice = engine.voices.Resolve(current.renderHandle);
    harken::CompletionProgressSnapshot snapshot{};
    if (progress == nullptr || !harken::CaptureCompletionProgressExact(*progress,
            current.QueuePayload().queueCurrentOccurrence, completion.renderGeneration, &snapshot) ||
        snapshot.playbackFactsRevision != completion.playbackFactsRevision ||
        (voice != nullptr && (voice->completionProgress != progress ||
            voice->completionOccurrence.slot != current.QueuePayload().queueCurrentOccurrence.slot ||
            voice->completionOccurrence.generation != current.QueuePayload().queueCurrentOccurrence.generation ||
            voice->completionRenderGeneration != completion.renderGeneration ||
            voice->playbackFactsRevision != completion.playbackFactsRevision))) return false;
    bool terminalWitnessObserved = true;
    if (engine.ledger.CaptureCompletionMutationForRender(current.renderHandle, &mutation)) {
        if (!harken::SameCompletionMutationBinding(mutation,
                {current.QueuePayload().queueCurrentOccurrence, completion.owner})) return false;
    } else {
        // A terminal notification can reap the ledger before startup receipt service.
        // The original source and occurrence retain the completed render identity.
        const auto terminalSequence = source->completedSequence.load(std::memory_order_acquire);
        harken::SourceTerminalPayload terminal{};
        if (voice != nullptr || observation.state != harken::ArmState::Tombstoned ||
            observation.startedBlockSequence != attempt.entryQuantum + 1u ||
            observation.logicalCompletionSequence == 0 ||
            !engine.sourceTerminals.Capture(physical.source, terminalSequence, &terminal) ||
            terminal.kind != harken::SourceTerminalKind::Natural ||
            terminal.frame != current.QueuePayload().queueCompletionFrame ||
            !engine.voices.ReleaseObserved(source->release) ||
            snapshot.logicalSourceExhausted == 0 ||
            snapshot.logicalOutputFramesProduced !=
                current.QueuePayload().queueCompletionFrame - current.startFrame ||
            snapshot.completedThroughBlockSequence < terminalSequence ||
            observation.tombstoneAudioSequence == UINT64_MAX ||
            snapshot.completedThroughBlockSequence != observation.tombstoneAudioSequence + 1u ||
            observation.logicalCompletionSequence != terminalSequence) return false;
        terminalWitnessObserved = terminalSequence <= observedAudioSequence &&
            snapshot.completedThroughBlockSequence <= observedAudioSequence &&
            observation.tombstoneAudioSequence < observedAudioSequence;
    }
    *started = terminalWitnessObserved && observation.startedBlockSequence != 0 &&
        observation.startedBlockSequence == attempt.entryQuantum + 1u &&
        observation.startedBlockSequence <= observedAudioSequence;
    return observation.startedBlockSequence == attempt.entryQuantum + 1u ||
        (observation.startedBlockSequence == 0 &&
        (observation.state == harken::ArmState::Published ||
         observation.state == harken::ArmState::AudioClaimed));
}

bool HasFixedImmediateSoundCohort(harken::Engine& engine,
    harken::ActionFiringHandle root) noexcept {
    if (root == 0) return false;
    harken::Engine::PlayableCohortCursor cursor{};
    while (const auto* member = engine.NextOccupiedPlayableCohortService(root, &cursor)) {
        if (member->phase != harken::EnginePlayableStartPhase::Free &&
            member->InvocationValid() && member->PendingImmediateCohortRoot() == root &&
            member->pendingImmediateTimeDomain ==
                harken::ImmediateLaneTimeDomain::FixedAbsoluteFrame) return true;
    }
    return false;
}

bool ResolvePendingImmediateLeafFrame(const harken::EnginePlayableServiceRow& row,
    const harken::ProgramView& program, std::uint64_t anchor,
    std::uint64_t* outBase, std::uint64_t* outDue,
    bool* outArithmeticOverflow) noexcept {
    if (outArithmeticOverflow != nullptr) *outArithmeticOverflow = false;
    if (outBase == nullptr || outDue == nullptr || program.events == nullptr ||
        program.eventCount != 1 || program.events[0].frameOffsetFromEntry < 0)
        return false;
    std::uint64_t base = anchor;
    if (row.pendingImmediateTimeDomain == harken::ImmediateLaneTimeDomain::FixedAbsoluteFrame) {
        base = row.pendingImmediateFixedEntryFrame;
        if (base == 0 || base == UINT64_MAX) return false;
    } else if (row.pendingImmediateTimeDomain != harken::ImmediateLaneTimeDomain::RelativeToAnchor ||
               row.pendingImmediateFixedEntryFrame != 0) return false;
    const auto offset = static_cast<std::uint64_t>(program.events[0].frameOffsetFromEntry);
    if (offset > UINT64_MAX - base || base + offset == UINT64_MAX) {
        if (outArithmeticOverflow != nullptr) *outArithmeticOverflow = true;
        return false;
    }
    *outBase = base;
    *outDue = base + offset;
    return true;
}

} // namespace harken_api
