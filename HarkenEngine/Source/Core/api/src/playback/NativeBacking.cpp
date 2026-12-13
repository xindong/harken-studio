#include <harken/Harken.h>
#if HARKEN_ENGINE_DEV
#include <harken/HarkenDevelopment.h>
#endif

#include "../Engine.h"
#include "../playback/ChildHandoff.h"
#include "../container/RandomSequencePlayback.h"
#include "../BusBindingSourceStamp.h"
#include "../CallbackByteSource.h"
#include "../EngineNativeBackingEnvelope.h"
#include <map>
#include <optional>
#include "../RealDeviceInitStage.h"
#include "../ActionAdmission.h"
#include "../PackVariablePublication.h"
#include "../MonitorSeam.h"
#include "../MonitorRequestObservation.h"
#include "../RemoteSeam.h"
#include "../PlayableRuntime.h"
#include "../TopologySlotPlan.h"
#include "../HarkenApiInternal.h"
#include "../TimelineCapacityOverrideForTest.h"
#include "../PrivateVcPageCohortFaultForTest.h"
#include "harken/core/ClockKernel.h"
#include "harken/core/CurrentWorldArtifact.h"
#include "harken/core/CurrentWorldCodec.h"
#include "harken/core/detail/CurrentWorldValidation.h"
#include "harken/core/LogicAllocCheckpoint.h"
#include "harken/core/AllocGuard.h"
#include "harken/core/MediaContentRevision.h"
#include "harken/core/PcmRegistration.h"
#include "harken/core/PlayablePropertyCut.h"
#include "harken/core/TimelineRuntimeInstall.h"
#include "harken/core/VariableControlGrid.h"
#include "harken/abi/TimelineStopContract.h"
#include "harken/core/MonitorLifecycleSink.h"
#include "harken/core/Utf8Path.h"
#include "harken/core/MonitorLifecycleSink.h"
#include "harken/media/PackFormat.h"
#include "harken/media/PackLogicImage.h"
#include "harken/media/ExternalMediaRoot.h"
#include "../ResidentPackDirectory.h"
#include "../TraceRuntimeMediaSource.h"
#include "harken/media/CanonicalAttenuationFingerprint.h"
#include "harken/core/PackComposition.h"
#include "harken/core/PlayablePropertyRuntime.h"
#include "harken/BusDefinitionFingerprintValue.h"
#include "harken/render/DynamicRoute.h"
#include "harken/render/BusActivityPlan.h"
#include "harken/core/ResamplerAdvance.h"
#include "harken/core/PackReadinessContract.h"
#include "harken/render/BuiltinEffects.h"
#include "harken/render/EffectRegistry.h"
#include "harken/dsp/GainRamp.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <mutex>
#include <thread>
#include "harken/core/StreamServiceWake.h"
#include <array>
#include <bit>
#include <cassert>
#include <cmath>
#include <cstddef>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <limits>
#include <memory>
#include <new>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <tuple>
#include <type_traits>
#include <utility>
#include <vector>
#include <map>

#include "../action/EntryOwnership.h"
#include "../container/QueueContinuation.h"
#include "PlaybackTypes.h"
#include "VoiceInstall.h"

namespace harken_api {}
using namespace harken_api;

namespace harken {

EngineFrontierAttemptToken Engine::NativeBackingTokenFor(const EngineActionPlayScratch& scratch) const noexcept {
    for (std::uint32_t slot = 0; slot < actionPlayScratch.size(); ++slot)
        if (actionPlayScratch.IsConstructed(slot) && &actionPlayScratch[slot] == &scratch)
            return {slot, scratch.storage.generation};
    return {};
}

bool Engine::PrepareOriginalQueueCheckpointReturn(const OriginalQueueFactoryLifetimeHolder& factory,
    QueueCheckpointTable::BackingPreparation** destination) noexcept {
    if (destination == nullptr) return false;
    *destination = nullptr;
    const auto token = factory.checkpointBorrower_;
    if (!token.Valid()) return true;
    auto* child = FindFrontierAttempt(*this, token);
    if (child == nullptr || !child->queueRolesBorrowed || !child->queueCheckpointBacking.Valid() ||
        !factory.checkpointBacking_.Valid()) return false;
    auto* group = NativeBackingGroupFor(*child);
    std::uint32_t ordinal = UINT32_MAX;
    auto* owner = group == nullptr ? nullptr : NativeBackingOwnerFor(*group, &ordinal);
    if (owner == nullptr || ordinal >= owner->queueRoleReservations.size()) return false;
    const auto& slot = owner->queueRoleReservations[ordinal];
    if (slot.state != QueueRoleReservationSlot::State::Borrowed || !slot.directory.Empty() ||
        slot.borrower.slot != token.slot || slot.borrower.generation != token.generation ||
        child->frontierQueueCount > child->storage.frontierQueues.size()) return false;
    std::uint32_t matches = 0;
    for (std::uint32_t index = 0; index < child->frontierQueueCount; ++index)
        matches += &child->storage.frontierQueues[index].prepared == factory.preparation_;
    if (matches != 1) return false;
    *destination = &child->queueCheckpointBacking;
    return true;
}

bool Engine::FinishOriginalQueueCheckpointReturn(OriginalQueueFactoryLifetimeHolder& factory,
    QueueCheckpointTable::BackingPreparation* destination) noexcept {
    if (destination != nullptr) {
        if (!factory.checkpointBacking_.ReturnTo(destination)) {
            RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
            return false;
        }
    } else factory.checkpointBacking_.Release();
    factory.checkpointBorrower_ = {};
    return true;
}

EngineActionPlayScratch* Engine::NativeBackingParentFor(const EngineActionPlayScratch& future) noexcept {
    const auto token = NativeBackingTokenFor(future);
    if (!token.Valid() || FindFrontierAttempt(*this, token) != &future || !future.queueFutureExecution ||
        !future.directExecution || !future.continuationExecution) return nullptr;
    auto* parent = FindFrontierAttempt(*this, future.queueFutureParent);
    if (parent == nullptr || parent->queueFutureAttemptCount > parent->storage.queueFutureAttempts.size() ||
        parent->queueFutureAttemptCount > parent->storage.queueFutureOwners.size() ||
        parent->frontierQueueCount > parent->storage.frontierQueues.size()) return nullptr;
    std::uint32_t links = 0;
    for (std::uint32_t index = 0; index < parent->queueFutureAttemptCount; ++index) {
        const auto candidate = parent->storage.queueFutureAttempts[index];
        if (candidate.slot != token.slot || candidate.generation != token.generation) continue;
        const auto& owner = parent->storage.queueFutureOwners[index];
        if (owner.engine != this || owner.parent.slot != future.queueFutureParent.slot ||
            owner.parent.generation != future.queueFutureParent.generation ||
            owner.child.slot != token.slot || owner.child.generation != token.generation) return nullptr;
        ++links;
    }
    if (links != 1) return nullptr;
    const auto* row = ResolvePlayableService(future.continuationService);
    if (row == nullptr || row != future.row ||
        !playablePartitions.Owns(future.continuationPartition, future.continuationService.token) ||
        row->partition.slot != future.continuationPartition.slot ||
        row->partition.generation != future.continuationPartition.generation) return nullptr;
    std::uint32_t queues = 0;
    if (parent->row == row && future.queueFuturePreparedQueue == &parent->queueInstance &&
        parent->initialForestPublication && parent->queueInstance.Valid() &&
        FindInitialSourceAdmission(*parent, PlayableServiceReference(*row)) != nullptr &&
        parent->queueInstance.Token().slot == row->queueInstance.slot &&
        parent->queueInstance.Token().generation == row->queueInstance.generation)
        ++queues;
    for (std::uint32_t index = 0; index < parent->frontierQueueCount; ++index) {
        const auto& queue = parent->storage.frontierQueues[index];
        if (&queue.prepared != future.queueFuturePreparedQueue) continue;
        if (queue.engine != this || !SameSelectionServiceReference(queue.service, future.continuationService))
            return nullptr;
        ++queues;
    }
    return queues == 1 ? parent : nullptr;
}

Engine::OriginalPendingVariableGroupHolder* Engine::NativeBackingGroupFor(
    const EngineActionPlayScratch& child) noexcept {
    const auto reference = child.pendingVariableReplacementService;
    const auto producerToken = child.pendingVariableReplacementProducer;
    if (!reference.Valid() || (reference.token.slot >= acceptedPendingVariableGroups.size()) ||
        !producerToken.Valid() || !actionPlayScratch.IsConstructed(producerToken.slot)) return nullptr;
    auto& group = acceptedPendingVariableGroups[reference.token.slot];
    const auto& producer = actionPlayScratch[producerToken.slot];
    const auto& retention = producer.storage.originalPendingVariableProducer;
    const auto& issued = group.reprepare_;
    const auto* attempt = issued.attempt;
    const auto childToken = NativeBackingTokenFor(child);
    if (group.engine != this || !group.accepted || !group.cut.Valid() || !group.producer.Valid() ||
        group.producer.original_ != &retention || group.producer.marker_ != retention.marker_ ||
        retention.marker_ == 0 || !SameSelectionServiceReference(retention.reference_, group.reference) ||
        retention.engine_ != this || retention.storage_ != &producer.storage ||
        producer.storage.generation != producerToken.generation ||
        retention.storageGeneration_ != producerToken.generation ||
        !SameSelectionServiceReference(reference, group.reference) ||
        !MatchesOriginalPlayableServiceLifetime(group.service) ||
        !SameSelectionServiceReference(group.service.FactoryReference(), group.reference) ||
        child.pendingVariableReplacementCut != group.cut ||
        issued.engine != this || issued.storage != &producer.storage ||
        issued.storageGeneration != producerToken.generation || issued.producerMarker != retention.marker_ ||
        issued.cut != group.cut || attempt == nullptr || !OwnsImmediateEntryAttemptStorage(*attempt) ||
        issued.attemptGeneration != attempt->generation ||
        !attempt->active || FindImmediateEntryAttempt(*this, attempt->root) != attempt ||
        child.pendingVariableReplacementEntryGeneration != attempt->generation ||
        issued.replacementChildren.slot != childToken.slot || issued.replacementChildren.generation != childToken.generation ||
        (child.storage.phase != EngineFrontierAttemptPhase::PendingVariableChildren &&
         child.storage.phase != EngineFrontierAttemptPhase::PendingVariableChildrenSourcesCommitting &&
         child.storage.phase != EngineFrontierAttemptPhase::PendingVariableChildrenSourcesPrivateCommitted &&
         child.storage.phase != EngineFrontierAttemptPhase::PendingVariableChildrenCancelPending))
        return nullptr;
    return &group;
}

Engine::OriginalPendingVariableGroupHolder* Engine::NativeBackingOwnerFor(
    OriginalPendingVariableGroupHolder& group, std::uint32_t* ordinal) noexcept {
    if (ordinal == nullptr || group.engine != this) return nullptr;
    if (group.reprepare_.cohortHead == nullptr) {
        *ordinal = 0;
        return &group;
    }
    auto* head = group.reprepare_.cohortHead;
    bool owned = false;
    for (auto& candidate : acceptedPendingVariableGroups) if (&candidate == head) { owned = true; break; }
    if (!owned) for (auto& candidate : preparedPendingVariableGroups) if (&candidate == head) { owned = true; break; }
    if (!owned || head->engine != this || head->reprepare_.cohortHead != head ||
        group.reprepare_.cohortCount == 0 || group.reprepare_.cohortOrdinal >= group.reprepare_.cohortCount ||
        head->reprepare_.cohortCount != group.reprepare_.cohortCount ||
        head->reprepare_.attempt != group.reprepare_.attempt ||
        head->reprepare_.attemptGeneration != group.reprepare_.attemptGeneration ||
        !head->accepted || !head->cut.Valid() || !head->producer.Valid() ||
        !MatchesOriginalPlayableServiceLifetime(head->service) ||
        !SameSelectionServiceReference(head->service.FactoryReference(), head->reference) ||
        head->reprepare_.cut != head->cut) return nullptr;
    const auto* original = head->producer.original_;
    if (original == nullptr || original->engine_ != this || original->storage_ != head->reprepare_.storage ||
        original->storageGeneration_ != head->reprepare_.storageGeneration || original->marker_ == 0 ||
        head->producer.marker_ != original->marker_ || head->reprepare_.producerMarker != original->marker_ ||
        !SameSelectionServiceReference(original->reference_, head->reference)) return nullptr;
    *ordinal = group.reprepare_.cohortOrdinal;
    return head;
}

bool Engine::PrepareNativeVoiceSide(EngineActionPlayScratch& scratch,
    bool successor, std::uint32_t shape) noexcept {
    auto& side = successor ? scratch.queueSuccessorVoiceStarts : scratch.voiceStarts;
    auto& borrowed = successor ? scratch.successorNativeBorrowed : scratch.currentNativeBorrowed;
    if (shape > kMaxKnownScheduleLeaves) return false;
    if (!side.Empty() || borrowed) return side.Shape() == shape && shape <= side.size();
    const auto token = NativeBackingTokenFor(scratch);
    if (!token.Valid()) return false;
    if (!successor && !scratch.pendingVariableReplacementService.Valid()) {
        OriginalPendingOrdinarySelectionHolder* holder = nullptr;
        for (auto& candidate : pendingOrdinarySelections) {
            if (candidate.replacement.slot != token.slot || candidate.replacement.generation != token.generation) continue;
            if (holder != nullptr) return false;
            holder = &candidate;
        }
        if (holder != nullptr) {
            if (shape != 1 || holder->engine != this || holder->storage == nullptr ||
                holder->storage->generation != holder->generation || !holder->producer.Valid() ||
                !MatchesOriginalPlayableServiceLifetime(holder->service) ||
                !SameSelectionServiceReference(scratch.continuationService, holder->reference) ||
                holder->nativeReplacement.size() != 1 || holder->nativeReplacement.Shape() != 0) return false;
            side = std::move(holder->nativeReplacement);
            const bool activated = side.Activate(shape);
            assert(activated);
            borrowed = true;
            return activated;
        }
    }
    auto* parent = successor && scratch.queueFutureParent.Valid()
        ? NativeBackingParentFor(scratch) : &scratch;
    if (parent != nullptr && parent->pendingVariableReplacementService.Valid()) {
        if (successor && shape == 0) return true;
        auto* group = NativeBackingGroupFor(*parent);
        std::uint32_t ordinal = UINT32_MAX;
        auto* owner = group == nullptr ? nullptr : NativeBackingOwnerFor(*group, &ordinal);
        const auto* originalRow = group == nullptr ? nullptr : ResolvePlayableService(group->reference);
        if (owner == nullptr || owner->nativeReplacementSlots.empty() || originalRow == nullptr ||
            ResolveVariableControlProgram(*this, *originalRow) == nullptr) return false;
        NativeReplacementSlot* selected = nullptr;
        for (auto& slot : owner->nativeReplacementSlots) {
            if ((successor ? slot.producerOrdinal != UINT32_MAX : slot.producerOrdinal != ordinal) ||
                slot.borrower.Valid() || slot.capacity < shape || slot.side.size() != slot.capacity ||
                slot.side.Shape() != 0 || slot.side.Captures().size() != slot.capacity) continue;
            if (selected == nullptr || slot.capacity < selected->capacity) selected = &slot;
        }
        if (selected == nullptr) return false;
        side = std::move(selected->side);
        const bool activated = side.Activate(shape);
        assert(activated);
        selected->borrower = token;
        borrowed = true;
        return activated;
    }
    // Replacement children must use their pre-retirement episode even after partial cleanup.
    if (scratch.pendingVariableReplacementService.Valid() ||
        (successor && scratch.queueFutureParent.Valid() && parent == nullptr)) return false;
    if (shape == 1 && !ordinarySingleVoiceBacking.Empty()) {
        assert(ordinarySingleVoiceBacking.size() == 1 && ordinarySingleVoiceBacking.Shape() == 0);
        side = std::move(ordinarySingleVoiceBacking);
        const bool activated = side.Activate(shape);
        assert(activated);
        return activated;
    }
    if (shape > 1) ordinarySingleVoiceBacking = {};
    return side.Construct(shape, shape, [&]() noexcept { return AllowNativeBackingAllocation(); });
}

void Engine::RecycleOrdinaryVoiceBackingAfterSafeReset(EngineActionPlayScratch& scratch) noexcept {
    const auto recycle = [&](auto& side, bool borrowed) noexcept {
        assert(!borrowed);
        if (borrowed || !ordinarySingleVoiceBacking.Empty() || side.size() != 1) return;
        side.ResetOrdinaryAfterSafeReset();
        ordinarySingleVoiceBacking = std::move(side);
    };
    recycle(scratch.voiceStarts, scratch.currentNativeBorrowed);
    recycle(scratch.queueSuccessorVoiceStarts, scratch.successorNativeBorrowed);
}

bool Engine::AdoptPendingVariableQueueRoles(EngineActionPlayScratch& scratch) noexcept {
    auto* group = NativeBackingGroupFor(scratch);
    std::uint32_t ordinal = UINT32_MAX;
    auto* owner = group == nullptr ? nullptr : NativeBackingOwnerFor(*group, &ordinal);
    const auto token = NativeBackingTokenFor(scratch);
    if (owner == nullptr || ordinal >= owner->queueRoleReservations.size() || !token.Valid()) return false;
    auto& slot = owner->queueRoleReservations[ordinal];
    if (scratch.queueRolesBorrowed) {
        return slot.state == QueueRoleReservationSlot::State::Borrowed && slot.directory.Empty() &&
            slot.ReplacementStorageEmpty() &&
            scratch.queueCheckpointBacking.Valid() &&
            slot.borrower.slot == token.slot && slot.borrower.generation == token.generation &&
            scratch.storage.frontierQueues.size() == slot.capacity && scratch.frontierQueueCount <= slot.capacity &&
            scratch.pendingVariableReplacementControls.size() == slot.controlCapacity &&
            scratch.pendingVariableReplacementGroups.size() == slot.GroupCapacity() &&
            scratch.pendingVariableReplacementQueueLanes.size() == slot.LaneCapacity();
    }
    if (slot.state != QueueRoleReservationSlot::State::Available || slot.borrower.Valid() ||
        slot.directory.size() != slot.capacity || slot.capacity > scratch.storage.queueRoleCapacity ||
        !slot.ReplacementStorageComplete() || !scratch.pendingVariableReplacementControls.empty() ||
        !scratch.pendingVariableReplacementGroups.empty() || !scratch.pendingVariableReplacementQueueLanes.empty() ||
        scratch.queueCheckpointBacking.Valid() ||
        !scratch.storage.frontierQueues.Empty() || scratch.frontierQueueCount != 0) return false;
    scratch.storage.frontierQueues = std::move(slot.directory);
    scratch.pendingVariableReplacementControls = std::move(slot.controls);
    scratch.pendingVariableReplacementGroups = std::move(slot.groups);
    scratch.pendingVariableReplacementQueueLanes = std::move(slot.lanes);
    scratch.queueCheckpointBacking = std::move(slot.checkpoints);
    slot.borrower = token;
    slot.state = QueueRoleReservationSlot::State::Borrowed;
    scratch.queueRolesBorrowed = true;
    return true;
}

bool Engine::PrepareNativeBackingReturn(const EngineActionPlayScratch& scratch,
    NativeBackingReturnPlan* plan) noexcept {
    if (plan == nullptr) return false;
    *plan = {};
    if (!scratch.currentNativeBorrowed && !scratch.successorNativeBorrowed && !scratch.queueRolesBorrowed) return true;
    if (scratch.storage.ownerLedger.TransferredFor(scratch.storage.generation)) return false;
    const auto token = NativeBackingTokenFor(scratch);
    if (!token.Valid()) return false;
    const auto find = [&](bool successor, auto** destination, auto** borrower, auto** capacity) noexcept {
        const auto& side = successor ? scratch.queueSuccessorVoiceStarts : scratch.voiceStarts;
        if (!(successor ? scratch.successorNativeBorrowed : scratch.currentNativeBorrowed)) return true;
        if (!side.CaptureReadersReturned()) return false;
        if (!successor && !scratch.pendingVariableReplacementService.Valid()) {
            for (auto& holder : pendingOrdinarySelections) {
                if (holder.replacement.slot != token.slot || holder.replacement.generation != token.generation) continue;
                if (*destination != nullptr || holder.engine != this || holder.storage == nullptr ||
                    holder.storage->generation != holder.generation || !holder.producer.Valid() ||
                    !MatchesOriginalPlayableServiceLifetime(holder.service) ||
                    !SameSelectionServiceReference(scratch.continuationService, holder.reference) ||
                    !holder.nativeReplacement.Empty() || side.size() != 1) return false;
                *destination = &holder.nativeReplacement;
                *borrower = &holder.replacement;
            }
            return *destination != nullptr;
        }
        auto* parent = successor ? NativeBackingParentFor(scratch) : &scratch;
        auto* group = parent == nullptr ? nullptr : NativeBackingGroupFor(*parent);
        std::uint32_t ordinal = UINT32_MAX;
        auto* owner = group == nullptr ? nullptr : NativeBackingOwnerFor(*group, &ordinal);
        if (owner == nullptr) return false;
        if (successor && (!scratch.queueFutureExecution || !scratch.continuationService.Valid() ||
                !scratch.continuationPartition.Valid())) return false;
        for (auto& slot : owner->nativeReplacementSlots) {
            if (slot.borrower.slot != token.slot || slot.borrower.generation != token.generation) continue;
            if (*destination != nullptr ||
                (successor ? slot.producerOrdinal != UINT32_MAX : slot.producerOrdinal != ordinal) ||
                slot.capacity != side.size() || side.Shape() > slot.capacity || !slot.side.Empty()) return false;
            *destination = &slot.side;
            *borrower = &slot.borrower;
            *capacity = &slot.capacity;
        }
        return *destination != nullptr;
    };
    if (!find(false, &plan->current, &plan->currentBorrower, &plan->currentCapacity) ||
        !find(true, &plan->successor, &plan->successorBorrower, &plan->successorCapacity)) return false;
    if (scratch.queueRolesBorrowed) {
        auto* group = NativeBackingGroupFor(scratch);
        std::uint32_t ordinal = UINT32_MAX;
        auto* owner = group == nullptr ? nullptr : NativeBackingOwnerFor(*group, &ordinal);
        if (owner == nullptr || ordinal >= owner->queueRoleReservations.size()) return false;
        auto& slot = owner->queueRoleReservations[ordinal];
        if (slot.state != QueueRoleReservationSlot::State::Borrowed || !slot.directory.Empty() ||
            !slot.ReplacementStorageEmpty() ||
            !scratch.queueCheckpointBacking.Valid() ||
            slot.borrower.slot != token.slot || slot.borrower.generation != token.generation ||
            scratch.storage.frontierQueues.size() != slot.capacity ||
            slot.capacity > scratch.storage.queueRoleCapacity || scratch.frontierQueueCount > slot.capacity ||
            scratch.pendingVariableReplacementControls.size() != slot.controlCapacity ||
            scratch.pendingVariableReplacementGroups.size() != slot.GroupCapacity() ||
            scratch.pendingVariableReplacementQueueLanes.size() != slot.LaneCapacity()) return false;
        plan->queue = &slot;
    }
    return true;
}

void Engine::CommitNativeBackingReturn(EngineActionPlayScratch& scratch,
    const NativeBackingReturnPlan& plan) noexcept {
    const auto finish = [](auto& side, bool& borrowed, auto* destination, auto* borrower) noexcept {
        if (destination == nullptr) { assert(!borrowed); return; }
        assert(borrowed && borrower != nullptr && borrower->Valid() && destination->Empty());
        side.ClearAfterSafeReset();
        *destination = std::move(side);
        *borrower = {};
        borrowed = false;
    };
    finish(scratch.voiceStarts, scratch.currentNativeBorrowed, plan.current, plan.currentBorrower);
    finish(scratch.queueSuccessorVoiceStarts, scratch.successorNativeBorrowed, plan.successor, plan.successorBorrower);
    if (plan.queue != nullptr) {
        assert(scratch.queueRolesBorrowed && plan.queue->state == QueueRoleReservationSlot::State::Borrowed &&
            plan.queue->directory.Empty());
        scratch.storage.frontierQueues.ClearAfterSafeReset();
        plan.queue->directory = std::move(scratch.storage.frontierQueues);
        for (auto& control : scratch.pendingVariableReplacementControls) control = {};
        std::fill(scratch.pendingVariableReplacementGroups.begin(), scratch.pendingVariableReplacementGroups.end(),
            ScheduleGroupSliceIdentity{});
        std::fill(scratch.pendingVariableReplacementQueueLanes.begin(), scratch.pendingVariableReplacementQueueLanes.end(),
            EngineActionPlayScratch::PendingVariableReplacementQueueLane{});
        plan.queue->controls = std::move(scratch.pendingVariableReplacementControls);
        plan.queue->groups = std::move(scratch.pendingVariableReplacementGroups);
        plan.queue->lanes = std::move(scratch.pendingVariableReplacementQueueLanes);
        plan.queue->checkpoints = std::move(scratch.queueCheckpointBacking);
        plan.queue->borrower = {};
        plan.queue->state = QueueRoleReservationSlot::State::Available;
        scratch.queueRolesBorrowed = false;
    } else assert(!scratch.queueRolesBorrowed);
}

void Engine::CommitNativeBackingTransferEnd(EngineActionPlayScratch& scratch,
    const NativeBackingReturnPlan& plan) noexcept {
    assert(scratch.storage.ownerLedger.TransferredFor(scratch.storage.generation));
    if (plan.currentBorrower != nullptr) *plan.currentBorrower = {};
    if (plan.successorBorrower != nullptr) *plan.successorBorrower = {};
    if (plan.currentCapacity != nullptr) *plan.currentCapacity = 0;
    if (plan.successorCapacity != nullptr) *plan.successorCapacity = 0;
    scratch.currentNativeBorrowed = false;
    scratch.successorNativeBorrowed = false;
    if (plan.queue != nullptr) {
        assert(scratch.queueRolesBorrowed && plan.queue->state == QueueRoleReservationSlot::State::Borrowed &&
            plan.queue->directory.Empty());
        const auto token = NativeBackingTokenFor(scratch);
        for (auto& factory : originalQueueFactoryLifetimeHolders)
            if (factory.checkpointBorrower_.slot == token.slot &&
                factory.checkpointBorrower_.generation == token.generation)
                factory.checkpointBorrower_ = {};
        scratch.queueCheckpointBacking.Release();
        plan.queue->borrower = {};
        plan.queue->state = QueueRoleReservationSlot::State::Consumed;
        scratch.queueRolesBorrowed = false;
    }
}

Engine::OriginalPendingVariableGroupHolder* Engine::PreparedPendingVariableNativeBackingGroup(
    EngineActionPlayScratch& producer, const EngineImmediateEntryAttempt& attempt) noexcept {
    if (!OwnsImmediateEntryAttemptStorage(attempt) || !attempt.active || attempt.generation == 0 ||
        attempt.root == 0 || !attempt.lane.Valid() ||
        attempt.gate.Observe(attempt.generation) != ImmediateEntryAttemptState::Preparing ||
        !producer.prepared || producer.variableControlCommitted || !producer.variableControl ||
        producer.storage.phase != EngineFrontierAttemptPhase::Preparing || producer.row == nullptr ||
        !NativeBackingTokenFor(producer).Valid()) return nullptr;
    auto& row = *producer.row;
    auto* group = PreparedPendingVariableGroupFor(producer.storage);
    const auto& cohort = producer.privateInitialVcPageCohort;
    if (group == nullptr || group->engine != this || group->accepted || !group->cut.Valid() ||
        !group->producer.Valid() || !group->service.Valid() || !group->root.Valid() ||
        !row.actionPrepared || !row.pendingImmediateEntry || !row.InvocationValid() ||
        row.Invocation().actionFiring != attempt.root || !cohort.laneAcceptedOriginals ||
        cohort.cohortRoot != attempt.root || cohort.attemptGeneration != producer.storage.generation ||
        cohort.originalLane.slot != attempt.lane.slot || cohort.originalLane.generation != attempt.lane.generation ||
        row.pendingImmediateTimeDomain != ImmediateLaneTimeDomain::RelativeToAnchor ||
        !MatchesOriginalPlayableServiceStorage(row)) return nullptr;
    const auto& original = producer.storage.originalPendingVariableProducer;
    const EnginePlayableServiceReference reference{row.identity, row.ownerInstance,
        row.ownerEpoch, row.invocationGeneration};
    if (group->producer.original_ != &original || group->producer.marker_ != original.marker_ ||
        original.engine_ != this || original.storage_ != &producer.storage ||
        original.storageGeneration_ != producer.storage.generation || original.service_ != &row ||
        original.invocation_ != row.invocation || !SameSelectionServiceReference(original.reference_, reference) ||
        !SameSelectionServiceReference(group->reference, reference) ||
        !SameSelectionServiceReference(group->service.FactoryReference(), reference) ||
        !MatchesOriginalPlayableServiceLifetime(group->service)) return nullptr;
    const auto root = row.Invocation().variableControlOuterRootInstance != 0
        ? row.Invocation().variableControlOuterRootInstance : row.rootInstance;
    const auto* links = producer.playableTreeExecutor.OriginalPreparedParentLinks(playableInstances);
    if (links == nullptr || !playableInstances.IsOriginalLifetimePinFor(group->root, root) ||
        !playableInstances.IsOriginalLifetimeCurrent(group->root) ||
        !playableInstances.MatchesPreparedOriginalAncestry(*links, row.ownerInstance, root)) return nullptr;
    return group;
}

bool Engine::PregrantPendingVariableCohortNativeBacking(const EngineImmediateEntryAttempt& attempt,
    std::span<const EngineFrontierAttemptToken> producers) noexcept {
    if (producers.empty() || producers.data() != actionPlayAttemptTokens.data() ||
        producers.size() > actionPlayAttemptTokens.size()) return false;
    auto* producer = FindFrontierAttempt(*this, producers.front());
    auto* head = producer == nullptr ? nullptr : PreparedPendingVariableNativeBackingGroup(*producer, attempt);
    if (head == nullptr || !head->nativeReplacementSlots.empty() ||
        !head->queueRoleReservations.empty() || head->nativeRuntimeBacking) return false;
    std::vector<NativeReplacementSlot> candidate;
    std::vector<QueueRoleReservationSlot> queueCandidate;
    std::unique_ptr<NativeRuntimeBacking> runtimeCandidate;
    if (!BuildPendingVariableNativeBacking(attempt, nullptr, &candidate, &queueCandidate,
            &runtimeCandidate, nullptr, producers)) return false;
    head->nativeReplacementSlots = std::move(candidate);
    head->queueRoleReservations = std::move(queueCandidate);
    head->nativeRuntimeBacking = std::move(runtimeCandidate);
    return true;
}

// Before publication the preparing play owns the Pack. After publication the
// invocation owns it. Resolve the program and its backing from the same view.
struct PendingControlContent {
    const PackPartitionLease& lease;
    const PackPlaybackView& view;

    const ContainerProgramViewV3* Program(Engine& engine, const EnginePlayableServiceRow& row) const noexcept {
        return lease.leaseToken != 0 && !row.variableControlWorldUsesCurrentAuthority
            ? view.ResolveContainer(row.root.stableId, row.root.expectedProgramSemanticFingerprint).programView
            : ResolveVariableControlProgram(engine, row);
    }
};

static PendingControlContent PendingControlContentFor(const EngineActionPlayScratch& producer) noexcept {
    const auto& invocation = producer.row->Invocation();
    if (invocation.packLease.leaseToken != 0) return {invocation.packLease, invocation.packPlaybackView};
    return {producer.packLease, producer.packPlaybackView};
}

static bool CountPendingVariableBacking(Engine& engine, EngineActionPlayScratch& producer,
    std::vector<native_backing::MemoEntry>& memo, native_backing::Result& result, bool* waiting) {
    namespace backing = native_backing;
    auto& row = *producer.row;
    if (!row.InvocationValid()) return false;
    const auto source = PendingControlContentFor(producer);
    const auto* program = source.Program(engine, row);
    if (program == nullptr || program->mode != ContainerModeV1::VariableControl ||
        row.root.kind != PlayableKindV1::Container) return false;
    const auto& selection = producer.storage.initialSelection;
    const bool boundSelection = selection.BoundFor(producer.storage.generation);
    if (boundSelection && (!selection.prefixSealed || selection.prefixCount > selection.prefix.size())) return false;
    backing::Limits limits{};
    if (row.selectionCount > row.selectedChildOrdinals.size()) return false;
    limits.includeDynamicInstanceRows = true;
    limits.immediateFutureSides = limits.queueRoleCapacity = UINT32_MAX;
    limits.propertyPrefixCount = row.VariableControlPropertyRoot().stableId != VnObjectId{} ? row.selectionCount : 0;
    limits.seedPrefixCount = boundSelection ? selection.prefixCount : 0;
    const bool pack = !row.variableControlWorldUsesCurrentAuthority && source.lease.leaseToken != 0;
    PlayableWorldViewV1 world{};
    backing::AuthorityStamp stamp{};
    if (pack) {
        const auto& invocation = row.Invocation();
        if (source.lease.compositeGeneration != invocation.worldGeneration ||
            source.view.CompositeGeneration() != invocation.worldGeneration ||
            engine.packComposition.ValidateLease(source.lease) != VN_OK) return false;
        stamp = {invocation.worldGeneration, source.view.WorldSemanticFingerprint()};
        limits.currentScheduleDepth = kSelectionPathNodeCapacity;
        limits.directFutureScheduleDepth = WorldCapacitySummaryV1{}.maxTrackSegmentScheduleDepth;
    } else {
        world = row.variableControlWorldUsesCurrentAuthority ? engine.variables.CurrentPlayableWorld() : row.VariableControlWorld();
        if (world.generation != row.Invocation().worldGeneration) return false;
        stamp = {world.generation, world.identity.runtimeSemanticFingerprint};
        // A world containing no schedules may declare zero depth. There is no
        // schedule edge to traverse when sizing an ordinary container switch.
        limits.currentScheduleDepth = limits.directFutureScheduleDepth =
            world.trackScheduleCount == 0 && world.segmentScheduleCount == 0 ? 1u : world.maxTrackSegmentScheduleDepth;
    }
    for (;;) {
        backing::MemoWorkspace workspace(memo.data(), memo.size());
        if (pack) {
            backing::PackContent content(source.view);
            result = backing::Counter(content, limits, workspace).Count(row.root, stamp,
                limits.propertyPrefixCount == 0 ? nullptr : &row.VariableControlPropertyRoot(),
                {row.selectionPath.data(), limits.propertyPrefixCount});
        } else {
            backing::WorldContent content(world, &engine.bindings);
            result = backing::Counter(content, limits, workspace).Count(row.root, stamp,
                limits.propertyPrefixCount == 0 ? nullptr : &row.VariableControlPropertyRoot(),
                {row.selectionPath.data(), limits.propertyPrefixCount});
        }
        if (result.status != backing::Status::WorkspaceExhausted) break;
        if (memo.size() > memo.max_size() / 2u) return false;
        const auto nextSize = memo.empty() ? 64u : memo.size() * 2u;
        if (!engine.AllowNativeBackingAllocation()) {
            if (waiting != nullptr) *waiting = true;
            return false;
        }
        memo.resize(nextSize);
    }
    if (!result || source.Program(engine, row) != program) return false;
    if (!pack) {
        const auto after = row.variableControlWorldUsesCurrentAuthority ? engine.variables.CurrentPlayableWorld() : row.VariableControlWorld();
        if (after.generation != stamp.generation || after.identity.runtimeSemanticFingerprint != stamp.semanticFingerprint)
            return false;
    } else if (engine.packComposition.ValidateLease(source.lease) != VN_OK ||
        source.view.CompositeGeneration() != stamp.generation ||
        source.view.WorldSemanticFingerprint() != stamp.semanticFingerprint) return false;
    return true;
}

// Count only controller instances. A Sound needs no controller, including when
// reached through an ordinary container, Track or Segment.
template<class Content>
static bool CountPendingControllers(const Content& content, const PlayableRefV1& root, std::uint32_t& count) {
    struct Node {
        const ContainerProgramViewV3* container = nullptr;
        const TrackScheduleProgramViewV1* track = nullptr;
        const SegmentScheduleProgramViewV1* segment = nullptr;
        std::uint32_t next = 0;
        std::uint32_t largest = 0;
        std::uint32_t second = 0;
        std::uint32_t first = 0;
        std::uint64_t sum = 0;
        bool HasChild() const noexcept {
            return next < (container ? container->childCount : track ? track->placementCount : segment->trackRefCount);
        }
        const PlayableRefV1& Child() const noexcept {
            return container ? container->children[next].playable : track ? track->placements[next].content :
                segment->trackRefs[next].trackDefinition;
        }
        const void* Key() const noexcept {
            if (container) return container;
            if (track) return track;
            return segment;
        }
        void Add(std::uint32_t rows) noexcept {
            const auto index = next++;
            if (rows == 0) return;
            if (!container) { sum += rows; return; }
            if (container->mode == ContainerModeV1::VariableControl) {
                const auto ordinal = container->children[index].stableChildOrdinal;
                for (const auto& row : std::span(container->continuousRows, container->continuousRowCount)) {
                    if (row.childStableOrdinal == ordinal) { sum += rows; break; }
                }
                for (const auto& row : std::span(container->discreteRows, container->discreteRowCount)) {
                    if (row.childStableOrdinal == ordinal) { largest = std::max(largest, rows); break; }
                }
            } else {
                if (index == 0) first = rows;
                second = std::max(second, std::min(rows, largest));
                largest = std::max(largest, rows);
            }
        }
        std::uint64_t Total() const noexcept {
            if (!container) return sum;
            if (container->mode == ContainerModeV1::VariableControl) return 1u + sum + largest;
            if (container->mode != ContainerModeV1::SequenceQueue && container->mode != ContainerModeV1::RandomQueue)
                return largest;
            // Current and prepared successor coexist. Sequence can wrap to its
            // first child, and Random can repeat any child when looping.
            auto total = std::uint64_t{largest} + second;
            if (container->queueCycle == QueueCycleV1::Loop && (container->queueCycleCount == 0 || container->queueCycleCount > 1u)) {
                const auto repeat = container->mode == ContainerModeV1::SequenceQueue ? first : largest;
                total = std::max(total, std::uint64_t{2} * repeat);
            }
            return total;
        }
    };
    auto resolve = [&](const PlayableRefV1& ref) {
        Node node;
        if (ref.kind == PlayableKindV1::Container) node.container = content.Container(ref);
        else if (ref.kind == PlayableKindV1::Track) node.track = content.Track(ref);
        else if (ref.kind == PlayableKindV1::Segment) node.segment = content.Segment(ref);
        return node;
    };
    // Keep ordinary graphs on the stack. A shared definition is visited once
    // and contributes separately for each placement.
    struct Entry { Node node; std::size_t parent = SIZE_MAX; std::optional<std::uint32_t> total; };
    std::array<Entry, 16> local{};
    struct Overflow {
        std::vector<Entry> entries;
        std::map<const void*, std::size_t> byDefinition;
    };
    std::optional<Overflow> overflow;
    std::size_t used = 1;
    auto at = [&](std::size_t i) -> Entry& {
        return i < local.size() ? local[i] : overflow->entries[i - local.size()];
    };
    local[0].node = resolve(root);
    if (!local[0].node.Key()) return false;
    std::size_t index = 0;
    while (index != SIZE_MAX) {
        auto& entry = at(index);
        auto& node = entry.node;
        if (!node.HasChild()) {
            const auto total = node.Total();
            if (total > UINT32_MAX) return false;
            count = static_cast<std::uint32_t>(total);
            entry.total = count;
            index = entry.parent;
            if (index != SIZE_MAX) at(index).node.Add(count);
            continue;
        }
        const auto& ref = node.Child();
        if (ref.kind == PlayableKindV1::Sound) { node.Add(0); continue; }
        const auto child = resolve(ref);
        const auto key = child.Key();
        if (!key) return false;
        std::size_t slot = 0;
        const auto end = std::min(used, local.size());
        while (slot < end && local[slot].node.Key() != key) ++slot;
        if (slot == local.size()) {
            if (!overflow) overflow.emplace();
            const auto [position, inserted] = overflow->byDefinition.try_emplace(key, used);
            slot = position->second;
            if (inserted) overflow->entries.emplace_back();
        }
        if (slot == used) {
            ++used;
            at(slot) = {child, index, std::nullopt};
            index = slot;
        } else {
            const auto value = at(slot).total;
            if (!value) return false;
            at(index).node.Add(*value);
        }
    }
    return true;
}

bool PreparePendingControllerRows(Engine& engine, EngineActionPlayScratch& producer,
    StableStoragePreparation* out) noexcept {
    if (producer.row == nullptr || !producer.row->InvocationValid() || out == nullptr || out->Valid()) return false;
    const auto& row = *producer.row;
    const auto source = PendingControlContentFor(producer);
    const auto* program = source.Program(engine, row);
    if (program == nullptr) return false;
    const auto children = std::span(program->children, program->childCount);
    if (std::all_of(children.begin(), children.end(),
            [](const auto& child) { return child.playable.kind == PlayableKindV1::Sound; })) return true;
    try {
        std::uint32_t count = 0;
        if (!row.variableControlWorldUsesCurrentAuthority && source.lease.leaseToken != 0) {
            if (source.view.CompositeGeneration() != row.Invocation().worldGeneration ||
                engine.packComposition.ValidateLease(source.lease) != VN_OK ||
                !CountPendingControllers(native_backing::PackContent(source.view), row.root, count)) return false;
        } else {
            const auto world = row.variableControlWorldUsesCurrentAuthority ? engine.variables.CurrentPlayableWorld() : row.VariableControlWorld();
            if (world.generation != row.Invocation().worldGeneration ||
                !CountPendingControllers(native_backing::WorldContent(world), row.root, count)) return false;
        }
        return count == 1u || (count > 1u && engine.variableControlInstances.PrepareBacking(count - 1u, out));
    } catch (const std::bad_alloc&) {
        detail::RecordCurrentLogicAllocFailure(detail::LogicAllocSite::EngineStorage);
        return false;
    } catch (const std::length_error&) {
        return false;
    }
}

bool Engine::BuildPendingVariableNativeBacking(const EngineImmediateEntryAttempt& attempt,
    EngineActionPlayScratch* single, std::vector<NativeReplacementSlot>* slots,
    std::vector<QueueRoleReservationSlot>* queueSlots,
    std::unique_ptr<NativeRuntimeBacking>* runtimeBacking, bool* waiting,
    std::span<const EngineFrontierAttemptToken> preparedProducers) noexcept {
    namespace backing = native_backing;
    if (waiting != nullptr) *waiting = false;
    if (slots == nullptr || !slots->empty() || queueSlots == nullptr || !queueSlots->empty() ||
        runtimeBacking == nullptr || *runtimeBacking != nullptr ||
        !OwnsImmediateEntryAttemptStorage(attempt) ||
        !attempt.active || attempt.generation == 0 || attempt.root == 0) return false;
    const bool preparing = !preparedProducers.empty();
    if (preparing && (single != nullptr || preparedProducers.data() != actionPlayAttemptTokens.data() ||
        preparedProducers.size() > actionPlayAttemptTokens.size() || preparedProducers.size() > UINT32_MAX)) return false;
    const auto producerCount = preparing ? static_cast<std::uint32_t>(preparedProducers.size())
        : single == nullptr ? attempt.privateVcProducerCount : 1u;
    if (producerCount == 0 || producerCount > actionPlayScratch.size() ||
        (!preparing && (single == nullptr ? !MatchesPrivateImmediateVcProducerChain(*this, attempt, true)
            : attempt.privateVcProducerCount != 0 || !actionPlayScratch.IsConstructed(attempt.producerSlot) ||
              &actionPlayScratch[attempt.producerSlot] != single ||
              single->storage.generation != attempt.producerGeneration))) return false;
    const auto firstToken = [&]() noexcept {
        return preparing ? preparedProducers.front()
            : single == nullptr ? attempt.privateVcProducerHead : NativeBackingTokenFor(*single);
    };
    const auto nextToken = [&](const EngineActionPlayScratch& producer, std::uint32_t ordinal) noexcept {
        return preparing ? ordinal + 1u < producerCount ? preparedProducers[ordinal + 1u] : EngineFrontierAttemptToken{}
            : single == nullptr ? producer.privateInitialVcPageCohort.rootProducerNext : EngineFrontierAttemptToken{};
    };
    const auto resolveGroup = [&](EngineActionPlayScratch* producer) noexcept {
        return producer == nullptr ? nullptr : preparing
            ? PreparedPendingVariableNativeBackingGroup(*producer, attempt)
            : OriginalPendingVariableGroupForProducer(*producer, attempt);
    };
    const auto shortage = [&]() noexcept { if (waiting != nullptr) *waiting = true; return false; };
    try {
        if (!AllowNativeBackingAllocation()) return shortage();
        std::vector<backing::Profile> profiles(producerCount);
        std::vector<backing::MemoEntry> memo;
        backing::Profile futures{};
        std::uint64_t nativeVoices = 0;
        std::uint64_t nativeInstances = 0;
        std::uint64_t nativeSelections = 0;
        SelectionMemoryTableV1::BackingShape selectionShape{};
        std::uint64_t nativeRelations = 0;
        std::vector<std::uint32_t> completionWidths;
        std::uint64_t nativeGroups = 0;
        std::uint64_t nativeTransitions = 0;
        std::uint64_t nativeLaneMembers = 0;
        std::uint64_t nativeBindingRows = 0;
        std::uint64_t queueControls = 0;
        std::uint64_t scheduleBanks = 0;
        EffectPoolBank::BackingDemand effectInstances{};
        auto token = firstToken();
        for (std::uint32_t ordinal = 0; ordinal < producerCount; ++ordinal) {
            auto* producer = FindFrontierAttempt(*this, token);
            auto* group = resolveGroup(producer);
            if (group == nullptr || producer->row == nullptr || group->RepreparePending() ||
                group->leafRetirement != OriginalPendingVariableGroupHolder::LeafRetirement::None ||
                !group->nativeReplacementSlots.empty() || !group->queueRoleReservations.empty()) return false;
            auto& row = *producer->row;
            backing::Result result;
            if (!CountPendingVariableBacking(*this, *producer, memo, result, waiting)) return false;
            if (!PrepareVoiceBindingResolutionStorage(result.profile.voice.bindings)) return shortage();
            profiles[ordinal] = result.profile;
            if (result.profile.controlSides < 2u || result.profile.containerRows == 0 || result.profile.variableControls == 0) return false;
            if (!PrepareVariableControlOwners(row,
                    std::min(kMaxKnownScheduleLeaves + 64u, result.profile.controlSides / 2u - 1u),
                    std::min(kMaxKnownScheduleLeaves + 64u, result.profile.containerRows - 1u))) return shortage();
            futures.voice.Include(result.profile.voice);
            futures.queue.Include(result.profile.queue);
            const auto voiceRows = backing::ReservedRows(result.profile);
            const auto bindingsPerVoice = result.profile.voice.bindings;
            const auto bindingRows = voiceRows * bindingsPerVoice;
            if (nativeBindingRows > UINT64_MAX - bindingRows) return false;
            nativeBindingRows += bindingRows;
            for (std::uint32_t type = 0; type < effectInstances.size(); ++type) {
                const auto count = voiceRows * result.profile.voice.effectInstances[type];
                if (effectInstances[type] > UINT64_MAX - count) return false;
                effectInstances[type] += count;
            }
            const auto futureRows = voiceRows - result.profile.current;
            // Initial Queue groups can repeat current leaves; both transition slices retain future members.
            const auto laneMembers = result.profile.current * (1ull + result.profile.Q) +
                2ull * (futureRows + result.profile.Q);
            if (nativeLaneMembers > UINT64_MAX - laneMembers) return false;
            nativeLaneMembers += laneMembers;
            nativeVoices += voiceRows;
            const auto selectionDemand = 2ull * result.profile.selectionCount;
            if (selectionDemand > UINT32_MAX || nativeSelections > UINT32_MAX - selectionDemand)
                return shortage();
            nativeSelections += selectionDemand;
            selectionShape.Include(result.profile.selection);
            nativeRelations += result.profile.referenceRows;
            nativeInstances += result.profile.instanceRows - 1u;
            if (!backing::AppendCompositeWidths(result.profile, completionWidths)) return shortage();
            nativeTransitions += result.profile.transitionRows;
            if (group->replacementControls.ReservedRows() < result.profile.variableControls - 1u) return false;
            queueControls += result.profile.Q;
            scheduleBanks += 2ull * result.profile.Q + result.profile.scheduleBankRows;
            if (scheduleBanks > UINT32_MAX) return shortage();
            nativeGroups += backing::ArmGroupRows(result.profile);
            for (std::uint32_t threshold = 1; threshold <= backing::kLeafCapacity; ++threshold) {
                if (result.profile.H[threshold] > UINT32_MAX - futures.H[threshold]) return false;
                futures.H[threshold] += result.profile.H[threshold];
                const auto root = threshold <= result.profile.rootContinuousMembers ? 1u : 0u;
                if (result.profile.controllerWeights[threshold] < root) return false;
                const auto nested = result.profile.controllerWeights[threshold] - root;
                if (nested > UINT32_MAX - futures.controllerWeights[threshold]) return false;
                futures.controllerWeights[threshold] += nested;
                const auto childRoot = threshold <= result.profile.rootContinuousChildren ? 1u : 0u;
                if (result.profile.controllerChildWeights[threshold] < childRoot) return false;
                const auto childNested = result.profile.controllerChildWeights[threshold] - childRoot;
                if (childNested > UINT32_MAX - futures.controllerChildWeights[threshold]) return false;
                futures.controllerChildWeights[threshold] += childNested;
                const auto initialRoot = threshold <= result.profile.rootInitialMembers ? 1u : 0u;
                if (result.profile.controllerInitialArms[threshold] < initialRoot) return false;
                const auto initialNested = result.profile.controllerInitialArms[threshold] - initialRoot;
                if (initialNested > UINT32_MAX - futures.controllerInitialArms[threshold]) return false;
                futures.controllerInitialArms[threshold] += initialNested;
            }
            if (preparing)
                for (std::uint32_t prior = 0; prior < ordinal; ++prior)
                    if (preparedProducers[prior].slot == token.slot) return false;
            token = nextToken(*producer, ordinal);
        }
        if (token.Valid()) return false;
        const auto slotCount = static_cast<std::uint64_t>(producerCount) + futures.H[1];
        std::vector<NativeReplacementSlot> candidate;
        if (slotCount > candidate.max_size()) return false;
        if (!AllowNativeBackingAllocation()) return shortage();
        candidate.reserve(static_cast<std::size_t>(slotCount));
        const auto append = [&](std::uint32_t capacity, std::uint32_t ordinal) noexcept {
            auto& slot = candidate.emplace_back();
            slot.capacity = capacity;
            slot.producerOrdinal = ordinal;
            const auto allow = [&]() noexcept { return AllowNativeBackingAllocation(); };
            if (!slot.side.Construct(capacity, 0, allow) || !slot.side.ConstructCaptures(allow)) return false;
            const auto& columns = ordinal == UINT32_MAX ? futures.voice : profiles[ordinal].voice;
            for (auto& captured : slot.side.Captures()) {
                if (!allow() || CapturedTimelineVoiceInstallBuilder::Reserve(
                        columns.bindings,
                        columns.path, columns.sends,
                        std::min({columns.effects, config.fxSlotsPerVoice, kTimelineMaxVoiceEffects}), &captured.voice) !=
                            PlayableStartStatus::Accepted) return false;
            }
            return true;
        };
        for (std::uint32_t ordinal = 0; ordinal < producerCount; ++ordinal)
            if (!append(profiles[ordinal].current, ordinal)) return shortage();
        if (!backing::EmitDescendingFutureCapacities(futures,
                [&](std::uint32_t capacity) noexcept { return append(capacity, UINT32_MAX); })) return shortage();
        std::vector<QueueRoleReservationSlot> queueCandidate;
        if (!AllowNativeBackingAllocation()) return shortage();
        queueCandidate.reserve(producerCount);
        for (std::uint32_t ordinal = 0; ordinal < producerCount; ++ordinal) {
            auto& slot = queueCandidate.emplace_back();
            slot.capacity = profiles[ordinal].Q;
            slot.controlCapacity = std::max(2u, profiles[ordinal].controlSides);
            if (slot.controlCapacity < 2u ||
                slot.controlCapacity > EngineActionPlayScratch::kPendingVariableReplacementControlCapacity) return false;
            if (!slot.directory.Construct(slot.capacity, [&]() noexcept { return AllowNativeBackingAllocation(); }))
                return shortage();
            if (!AllowNativeBackingAllocation()) return shortage();
            slot.controls.resize(slot.controlCapacity);
            if (!AllowNativeBackingAllocation()) return shortage();
            slot.groups.resize(slot.GroupCapacity());
            if (slot.LaneCapacity() != 0) {
                if (!AllowNativeBackingAllocation()) return shortage();
                slot.lanes.resize(slot.LaneCapacity());
            }
        }
        if (nativeVoices > UINT32_MAX || nativeGroups > UINT32_MAX ||
            nativeTransitions > UINT32_MAX || nativeRelations > UINT32_MAX ||
            queueControls > UINT32_MAX - nativeVoices || queueControls > UINT32_MAX / 2u) return false;
        if (!AllowNativeBackingAllocation()) return shortage();
        auto nativeCandidate = std::make_unique<NativeRuntimeBacking>();
        for (const auto& profile : profiles) {
            // Re-selection may replace a narrow branch with a wider one while this request is pending.
            const auto width = std::max<std::uint64_t>(profile.Q, 2ull * profile.instanceRows + 1u);
            if (width > UINT32_MAX) return shortage();
            if (width > config.maxPlayableInstances)
                nativeCandidate->width = std::max(nativeCandidate->width, static_cast<std::uint32_t>(width));
        }
        if (!AllowNativeBackingAllocation()) return shortage();
        nativeCandidate->rootMemberWeights.resize(producerCount);
        if (!AllowNativeBackingAllocation()) return shortage();
        nativeCandidate->rootInitialArms.resize(producerCount);
        token = firstToken();
        for (std::uint32_t ordinal = 0; ordinal < producerCount; ++ordinal) {
            const auto* producer = FindFrontierAttempt(*this, token);
            if (producer == nullptr || producer->row == nullptr) return false;
            auto& root = nativeCandidate->rootMemberWeights[ordinal];
            root.service = producer->row->identity;
            const auto capacity = std::min(profiles[ordinal].rootContinuousMembers, config.maxVariableControlLiveRows);
            // Roots survive retry cancellation, so each keeps its full allowance separate from new nested services.
            if (producer->row->VariablePayload().variableControlMemberWeights.size() >= capacity)
                root.weights.storage = producer->row->VariablePayload().variableControlMemberWeights.storage;
            else {
                if (!AllowNativeBackingAllocation()) return shortage();
                root.weights.storage = std::make_shared<EngineVariableMemberWeights::Values>(capacity);
            }
            const auto childCapacity = profiles[ordinal].rootContinuousChildren;
            if (producer->row->VariablePayload().variableControlMemberWeights.Children().size() >= childCapacity)
                root.weights.childStorage = producer->row->VariablePayload().variableControlMemberWeights.childStorage;
            else {
                if (!AllowNativeBackingAllocation()) return shortage();
                root.weights.childStorage = std::make_shared<EngineVariableMemberWeights::ChildValues>(childCapacity);
            }
            auto& initial = nativeCandidate->rootInitialArms[ordinal];
            initial.service = producer->row->identity;
            const auto initialCapacity = profiles[ordinal].rootInitialMembers;
            if (producer->row->variableControlInitialArms.size() >= initialCapacity)
                initial.arms = producer->row->variableControlInitialArms;
            else {
                if (!AllowNativeBackingAllocation()) return shortage();
                initial.arms.storage = std::make_shared<EngineVariableInitialArms::Values>(initialCapacity);
            }
            token = nextToken(*producer, ordinal);
        }
        if (token.Valid()) return false;
        const auto weightColumns = std::max(futures.controllerWeights[1], futures.controllerChildWeights[1]);
        if (weightColumns != 0) {
            if (!AllowNativeBackingAllocation()) return shortage();
            nativeCandidate->memberWeights.resize(weightColumns);
            const auto prepareColumn = [&](const auto& counts, auto column, std::uint32_t limit) noexcept {
                std::uint32_t index = 0;
                return backing::EmitDescendingCapacities(counts, [&](std::uint32_t capacity) noexcept {
                    if (!AllowNativeBackingAllocation()) return false;
                    try {
                        auto& storage = nativeCandidate->memberWeights[index++].*column;
                        using Values = typename std::remove_reference_t<decltype(storage)>::element_type;
                        storage = std::make_shared<Values>(std::min(capacity, limit));
                    } catch (...) { harken::detail::RecordCurrentLogicAllocFailure(harken::detail::LogicAllocSite::EngineStorage); return false; }
                    return true;
                });
            };
            if (!prepareColumn(futures.controllerWeights, &EngineVariableMemberWeights::storage,
                    config.maxVariableControlLiveRows) ||
                !prepareColumn(futures.controllerChildWeights, &EngineVariableMemberWeights::childStorage,
                    backing::kLeafCapacity)) return shortage();
        }
        if (futures.controllerInitialArms[1] != 0) {
            if (!AllowNativeBackingAllocation()) return shortage();
            nativeCandidate->initialArms.reserve(futures.controllerInitialArms[1]);
            if (!backing::EmitDescendingCapacities(futures.controllerInitialArms, [&](std::uint32_t capacity) noexcept {
                    if (!AllowNativeBackingAllocation()) return false;
                    try {
                        auto& arms = nativeCandidate->initialArms.emplace_back();
                        arms.storage = std::make_shared<EngineVariableInitialArms::Values>(capacity);
                    } catch (...) { harken::detail::RecordCurrentLogicAllocFailure(harken::detail::LogicAllocSite::EngineStorage); return false; }
                    return true;
                })) return shortage();
        }
        if (!AllowNativeBackingAllocation()) return shortage();
        nativeCandidate->reprepareProducers.resize(producerCount);
        if (!AllowNativeBackingAllocation()) return shortage();
        // Preserve the selection workspace bound independently of the final
        // PCM leaf limit: selected children may complete without a PCM leaf.
        nativeCandidate->reprepareLeaves.resize(kMaxKnownScheduleLeaves);
        for (auto& leaf : nativeCandidate->reprepareLeaves) {
            if (!AllowNativeBackingAllocation() ||
                CapturedTimelineVoiceInstallBuilder::Reserve(futures.voice.bindings, futures.voice.path,
                    futures.voice.sends, futures.voice.effects, &leaf.capture) != PlayableStartStatus::Accepted)
                return shortage();
        }
        if (!AllowNativeBackingAllocation()) return shortage();
        nativeCandidate->selections.resize(producerCount);
        if (!AllowNativeBackingAllocation()) return shortage();
        nativeCandidate->publicationProducers.resize(producerCount);
        if (!AllowNativeBackingAllocation()) return shortage();
        nativeCandidate->publicationChildren.resize(producerCount);
        if (!AllowNativeBackingAllocation()) return shortage();
        nativeCandidate->publicationOwners.resize(producerCount);
        if (scheduleBanks != 0 && !queueScheduleStorage.Prepare(
                {futures.queue.programs, futures.queue.events}, static_cast<std::uint32_t>(scheduleBanks),
                &nativeCandidate->queueSchedules,
                [&]() noexcept { return AllowNativeBackingAllocation(); })) return shortage();
        // Queue futures acquire a slot even when their selected schedule has no leaves.
        if (nativeInstances > UINT32_MAX ||
            !playableInstances.PrepareFutureAcquisitions(static_cast<std::uint32_t>(nativeInstances), &nativeCandidate->instances) ||
            !containerPlayback.PrepareStorage(playableInstances.ConstructedEntryCount()) ||
            !PrepareActionPlayBacking(producerCount, static_cast<std::uint32_t>(queueControls),
                &nativeCandidate->actionPlays, nativeCandidate.get()) ||
            !PrepareQueueProgramBankBacking(static_cast<std::uint32_t>(scheduleBanks),
                &nativeCandidate->queueBanks) ||
            (nativeTransitions != 0 && !transitionInstances.PrepareBacking(
                static_cast<std::uint32_t>(nativeTransitions), &nativeCandidate->transitions)) ||
            !PrepareQueueFutureBacking(static_cast<std::uint32_t>(queueControls), &nativeCandidate->queueFutures) ||
            !PrepareMemberProgramBacking(static_cast<std::uint32_t>(nativeVoices),
                &nativeCandidate->memberPrograms) ||
            !PreparePlayableMemberBacking(static_cast<std::uint32_t>(nativeVoices),
                &nativeCandidate->members) ||
            !PrepareMemberRelationBacking(static_cast<std::uint32_t>(nativeRelations), &nativeCandidate->relations) ||
            !queueInstances.PrepareBacking(static_cast<std::uint32_t>(queueControls),
                static_cast<std::uint32_t>(queueControls), &nativeCandidate->queues) ||
            !queueCheckpoints.PrepareBacking(static_cast<std::uint32_t>(queueControls), &nativeCandidate->checkpoints) ||
            !decisions.PrepareBacking(static_cast<std::uint32_t>(nativeGroups), &nativeCandidate->decisions) ||
            !compositeCompletionOwners.PrepareBacking(completionWidths, &nativeCandidate->completions) ||
            !voices.PrepareSlotBacking(static_cast<std::uint32_t>(nativeVoices), &nativeCandidate->voices) ||
            !ledger.PrepareBacking(static_cast<std::uint32_t>(std::min<std::uint64_t>(
                nativeVoices, ledger.Capacity())), &nativeCandidate->ledger) ||
            !ledger.PrepareMonitorSelectionBacking(static_cast<std::uint32_t>(std::min<std::uint64_t>(
                nativeVoices, ledger.MonitorSelectionCapacity())), &nativeCandidate->monitor) ||
            !selectionMemory.PrepareBacking({
                static_cast<std::uint32_t>(nativeSelections),
                static_cast<std::uint32_t>(std::min<std::uint64_t>(nativeSelections, selectionMemory.DeltaCapacity())),
                std::min(producerCount, selectionMemory.BatchCapacity()), selectionShape},
                &nativeCandidate->selectionHistory) ||
            !timelineArms.PrepareBacking(static_cast<std::uint32_t>(nativeVoices + queueControls),
                &nativeCandidate->arms) ||
            nativeVoices + queueControls + producerCount > UINT32_MAX ||
            !variables.PrepareReadCutBacking(static_cast<std::uint32_t>(nativeVoices + queueControls + producerCount),
                &nativeCandidate->readCuts) ||
            !armGroups.PrepareBacking(static_cast<std::uint32_t>(nativeGroups),
                static_cast<std::uint32_t>(nativeVoices + queueControls), &nativeCandidate->groups) ||
            !timelinePool.PrepareImmediateLaneBacking(static_cast<std::uint32_t>(nativeGroups),
                nativeLaneMembers, &nativeCandidate->laneGroups) ||
            !immediateActionLane.PreparePrivateEntryBacking(static_cast<std::uint32_t>(nativeGroups),
                &nativeCandidate->laneEntries) ||
            !immediateActionLane.PrepareAttemptBacking(&nativeCandidate->laneAttempts) ||
            !PreparePlayableServiceBacking(static_cast<std::uint32_t>(nativeGroups), &nativeCandidate->services) ||
            !PreparePendingVariableQueueOriginBacking(static_cast<std::uint32_t>(nativeGroups),
                &nativeCandidate->queueOrigins) ||
            !effectBank.PrepareBacking(effectInstances, &nativeCandidate->effects) ||
            nativeBindingRows > UINT32_MAX ||
            !params.PrepareBindingBacking(static_cast<std::uint32_t>(nativeBindingRows), &nativeCandidate->bindings)) return shortage();
        for (std::uint32_t ordinal = 0; ordinal < producerCount; ++ordinal)
            if (!nativeCandidate->checkpoints.Split(profiles[ordinal].Q, &queueCandidate[ordinal].checkpoints))
                return false;
        if (!preparing && single == nullptr && !MatchesPrivateImmediateVcProducerChain(*this, attempt, true)) return false;
        token = firstToken();
        for (std::uint32_t ordinal = 0; ordinal < producerCount; ++ordinal) {
            auto* producer = FindFrontierAttempt(*this, token);
            auto* group = resolveGroup(producer);
            if (group == nullptr || producer->row == nullptr || group->RepreparePending() ||
                group->leafRetirement != OriginalPendingVariableGroupHolder::LeafRetirement::None ||
                !group->nativeReplacementSlots.empty() || !group->queueRoleReservations.empty() ||
                ResolveVariableControlProgram(*this, *producer->row) == nullptr) return false;
            const auto& row = *producer->row;
            if (!row.InvocationValid()) return false;
            if (!row.variableControlWorldUsesCurrentAuthority && row.Invocation().packLease.leaseToken != 0) {
                if (packComposition.ValidateLease(row.Invocation().packLease) != VN_OK ||
                    row.Invocation().packPlaybackView.CompositeGeneration() != row.Invocation().worldGeneration) return false;
            } else {
                const auto world = row.variableControlWorldUsesCurrentAuthority
                    ? variables.CurrentPlayableWorld() : row.VariableControlWorld();
                if (world.generation != row.Invocation().worldGeneration) return false;
            }
            token = nextToken(*producer, ordinal);
        }
        if (token.Valid()) return false;
        *slots = std::move(candidate);
        *queueSlots = std::move(queueCandidate);
        *runtimeBacking = std::move(nativeCandidate);
        return true;
    } catch (const std::bad_alloc&) { harken::detail::RecordCurrentLogicAllocFailure(harken::detail::LogicAllocSite::EngineStorage);
        return shortage();
    } catch (const std::length_error&) {
        return false;
    }
}

bool Engine::MatchesPendingVariableNativeBacking(OriginalPendingVariableGroupHolder& owner,
    std::uint32_t producerCount) noexcept {
    if (producerCount == 0 || producerCount > owner.nativeReplacementSlots.size() ||
        owner.queueRoleReservations.size() != producerCount || !owner.nativeRuntimeBacking ||
        !owner.nativeRuntimeBacking->groups.Valid() || !owner.nativeRuntimeBacking->actionPlays.Valid() ||
        !owner.nativeRuntimeBacking->memberPrograms.Valid() ||
        !owner.nativeRuntimeBacking->members.Valid() ||
        !owner.nativeRuntimeBacking->relations.Valid() ||
        !owner.nativeRuntimeBacking->queueBanks.Valid() ||
        !owner.nativeRuntimeBacking->queues.instances.Valid() ||
        !owner.nativeRuntimeBacking->queues.conditionals.Valid() || !owner.nativeRuntimeBacking->checkpoints.Valid() ||
        !owner.nativeRuntimeBacking->arms.Valid() || !owner.nativeRuntimeBacking->ledger.Valid() ||
        !owner.nativeRuntimeBacking->bindings.Valid() ||
        !owner.nativeRuntimeBacking->laneAttempts.Valid()) return false;
    for (const auto& slot : owner.queueRoleReservations)
        if (slot.capacity != 0 && !owner.nativeRuntimeBacking->queueSchedules.Valid()) return false;
    for (std::size_t index = 0; index < owner.nativeReplacementSlots.size(); ++index) {
        const auto& slot = owner.nativeReplacementSlots[index];
        if (slot.producerOrdinal != (index < producerCount ? index : UINT32_MAX) ||
            slot.capacity > kMaxKnownScheduleLeaves) return false;
        if (!slot.borrower.Valid()) {
            if (slot.side.size() != slot.capacity || slot.side.Shape() != 0 ||
                slot.side.Captures().size() != slot.capacity) return false;
            for (const auto& capture : slot.side.Captures()) if (!capture.voice.HasStorage()) return false;
            continue;
        }
        auto* child = FindFrontierAttempt(*this, slot.borrower);
        const bool successor = slot.producerOrdinal == UINT32_MAX;
        if (child == nullptr || !slot.side.Empty()) return false;
        const auto& side = successor ? child->queueSuccessorVoiceStarts : child->voiceStarts;
        if (!(successor ? child->successorNativeBorrowed : child->currentNativeBorrowed) ||
            side.size() != slot.capacity || side.Shape() > slot.capacity ||
            side.Captures().size() != slot.capacity) return false;
        for (const auto& capture : side.Captures()) if (!capture.voice.HasStorage()) return false;
        auto* parent = successor ? NativeBackingParentFor(*child) : child;
        auto* group = parent == nullptr ? nullptr : NativeBackingGroupFor(*parent);
        std::uint32_t ordinal = UINT32_MAX;
        if (group == nullptr || NativeBackingOwnerFor(*group, &ordinal) != &owner ||
            (!successor && ordinal != slot.producerOrdinal)) return false;
    }
    for (std::uint32_t ordinal = 0; ordinal < producerCount; ++ordinal) {
        const auto& slot = owner.queueRoleReservations[ordinal];
        if (slot.state == QueueRoleReservationSlot::State::Available) {
            if (slot.borrower.Valid() || slot.directory.size() != slot.capacity ||
                !slot.ReplacementStorageComplete()) return false;
        } else if (slot.state == QueueRoleReservationSlot::State::Consumed) {
            if (slot.borrower.Valid() || !slot.directory.Empty() || !slot.ReplacementStorageEmpty()) return false;
        } else if (slot.state == QueueRoleReservationSlot::State::Borrowed) {
            auto* child = FindFrontierAttempt(*this, slot.borrower);
            if (child == nullptr || !child->queueRolesBorrowed || !slot.directory.Empty() || !slot.ReplacementStorageEmpty() ||
                !child->queueCheckpointBacking.Valid() ||
                child->storage.frontierQueues.size() != slot.capacity || child->frontierQueueCount > slot.capacity ||
                child->pendingVariableReplacementControls.size() != slot.controlCapacity ||
                child->pendingVariableReplacementGroups.size() != slot.GroupCapacity() ||
                child->pendingVariableReplacementQueueLanes.size() != slot.LaneCapacity())
                return false;
            auto* group = NativeBackingGroupFor(*child);
            std::uint32_t actual = UINT32_MAX;
            if (group == nullptr || NativeBackingOwnerFor(*group, &actual) != &owner || actual != ordinal) return false;
        } else return false;
    }
    return true;
}

bool Engine::EnsurePendingVariableNativeBacking(EngineActionPlayScratch& producer,
    const EngineImmediateEntryAttempt& attempt, bool* waiting) noexcept {
    if (waiting != nullptr) *waiting = false;
    auto* group = OriginalPendingVariableGroupForProducer(producer, attempt);
    if (group == nullptr || !group->reprepare_.reserveForReplacement) return false;
    std::uint32_t ordinal = UINT32_MAX;
    auto* owner = NativeBackingOwnerFor(*group, &ordinal);
    const auto count = attempt.privateVcProducerCount == 0 ? 1u : attempt.privateVcProducerCount;
    if (owner == nullptr || ordinal >= count) return false;
    if (owner->nativeReplacementSlots.empty() != owner->queueRoleReservations.empty()) return false;
    if (owner->nativeReplacementSlots.empty()) {
        if (attempt.privateVcProducerCount != 0 || group->RepreparePending() ||
            group->leafRetirement != OriginalPendingVariableGroupHolder::LeafRetirement::None) return false;
        std::vector<NativeReplacementSlot> candidate;
        std::vector<QueueRoleReservationSlot> queueCandidate;
        std::unique_ptr<NativeRuntimeBacking> runtimeCandidate;
        if (!BuildPendingVariableNativeBacking(attempt, &producer, &candidate, &queueCandidate,
                &runtimeCandidate, waiting)) return false;
        owner->nativeReplacementSlots = std::move(candidate);
        owner->queueRoleReservations = std::move(queueCandidate);
        owner->nativeRuntimeBacking = std::move(runtimeCandidate);
    }
    return MatchesPendingVariableNativeBacking(*owner, count);
}

bool Engine::ReserveRegisteredPendingVariableNativeBacking(EngineImmediateEntryAttempt& attempt,
    bool* waiting) noexcept {
    if (waiting != nullptr) *waiting = false;
    if (!MatchesPrivateImmediateVcProducerChain(*this, attempt, true)) return false;
    auto* producer = FindFrontierAttempt(*this, attempt.privateVcProducerHead);
    auto* head = producer == nullptr ? nullptr : OriginalPendingVariableGroupForProducer(*producer, attempt);
    if (head == nullptr) return false;
    if (head->nativeReplacementSlots.empty() != head->queueRoleReservations.empty()) return false;
    if (head->nativeReplacementSlots.empty()) {
        std::vector<NativeReplacementSlot> candidate;
        std::vector<QueueRoleReservationSlot> queueCandidate;
        std::unique_ptr<NativeRuntimeBacking> runtimeCandidate;
        if (!BuildPendingVariableNativeBacking(attempt, nullptr, &candidate, &queueCandidate,
                &runtimeCandidate, waiting)) return false;
        head->nativeReplacementSlots = std::move(candidate);
        head->queueRoleReservations = std::move(queueCandidate);
        head->nativeRuntimeBacking = std::move(runtimeCandidate);
    }
    return MatchesPendingVariableNativeBacking(*head, attempt.privateVcProducerCount);
}

bool Engine::CancelPendingOrdinarySelectionCandidate(OriginalPendingOrdinarySelectionHolder& holder) noexcept {
    if (!holder.replacement.Valid()) return true;
    auto* child = FindFrontierAttempt(*this, holder.replacement);
    if (child == nullptr || !child->directExecution || !child->continuationExecution ||
        child->continuationService.token != holder.reference.token ||
        child->continuationService.owner != holder.reference.owner ||
        child->continuationService.epoch != holder.reference.epoch ||
        child->continuationService.invocationGeneration != holder.reference.invocationGeneration ||
        !CancelDirectFrontierAttempt(*this, *child)) return false;
    holder.replacement = {};
    return true;
}

VnResult Engine::PrepareNativeBindingGrowth(
    std::span<const std::pair<VnObjectId, std::uint32_t>> prospectiveBindings) noexcept {
    namespace backing = native_backing;
    if (prospectiveBindings.empty()) return VN_OK;
    if (nativeRuntimeBackingInUse != nullptr || actionPlayScratch.PreparedUseActive()) return VN_BACKPRESSURE;
    try {
        std::vector<backing::MemoEntry> memo;
        const auto count = [&](EnginePlayableServiceRow& row, bool variableControl,
                               backing::Profile& profile, const EngineActionPlayStorage* storage = nullptr) {
            const bool pack = variableControl
                ? !row.variableControlWorldUsesCurrentAuthority && row.Invocation().packLease.leaseToken != 0
                : row.containerLoopAuthorityKind == PlayableExecutionAuthorityKind::Pack;
            PlayableWorldViewV1 world{};
            if (!pack) {
                if (variableControl) world = row.variableControlWorldUsesCurrentAuthority
                    ? variables.CurrentPlayableWorld() : row.VariableControlWorld();
                else {
                    const auto* current = ContainerLoopWorld(*this, row);
                    if (current == nullptr) return false;
                    world = *current;
                }
            }
            backing::Limits limits{};
            limits.currentScheduleDepth = limits.directFutureScheduleDepth = pack
                ? kSelectionPathNodeCapacity : world.maxTrackSegmentScheduleDepth;
            limits.immediateFutureSides = limits.queueRoleCapacity = UINT32_MAX;
            if (variableControl) {
                if (storage == nullptr) return false;
                const auto& initial = storage->initialSelection;
                if (initial.BoundFor(storage->generation)) {
                    if (!initial.prefixSealed || initial.prefixCount > initial.prefix.size()) return false;
                    limits.seedPrefixCount = initial.prefixCount;
                }
                if (pack) limits.directFutureScheduleDepth = WorldCapacitySummaryV1{}.maxTrackSegmentScheduleDepth;
            }
            limits.propertyPrefixCount = variableControl && row.VariableControlPropertyRoot().stableId != VnObjectId{}
                ? row.selectionCount : 0;
            const backing::AuthorityStamp stamp{pack ? row.Invocation().worldGeneration : world.generation,
                pack ? row.Invocation().packPlaybackView.WorldSemanticFingerprint() : world.identity.runtimeSemanticFingerprint};
            for (;;) {
                backing::MemoWorkspace workspace(memo.data(), memo.size());
                const auto* inheritedRoot = limits.propertyPrefixCount == 0 ? nullptr : &row.VariableControlPropertyRoot();
                const std::span<const SelectionPathNodeV1> inheritedPath{row.selectionPath.data(), limits.propertyPrefixCount};
                const auto result = pack
                    ? backing::Counter(backing::PackContent(row.Invocation().packPlaybackView), limits, workspace)
                        .Count(row.root, stamp, inheritedRoot, inheritedPath)
                    : backing::Counter(backing::WorldContent(world, &bindings, prospectiveBindings), limits, workspace)
                        .Count(row.root, stamp, inheritedRoot, inheritedPath);
                if (result.status != backing::Status::WorkspaceExhausted) {
                    if (!result) return false;
                    profile = result.profile;
                    return true;
                }
                if (!AllowNativeBackingAllocation() || memo.size() > memo.max_size() / 2u) return false;
                memo.resize(memo.empty() ? 64u : memo.size() * 2u);
            }
        };
        const auto grow = [&](CapturedTimelineVoiceInstall& capture, const backing::VoiceColumns& columns) {
            return CapturedTimelineVoiceInstallBuilder::GrowPreservingInput(columns.bindings, columns.path,
                columns.sends, columns.effects, [&] { return AllowNativeBackingAllocation(); }, &capture)
                == PlayableStartStatus::Accepted;
        };
        const auto growSide = [&](auto& side, const backing::VoiceColumns& columns) {
            for (auto& capture : side.Captures()) {
                auto old = capture.voice.Share();
                if (!grow(capture.voice, columns)) return false;
                for (auto* reader : capture.stagedReaders)
                    if (reader != nullptr && reader->SharesStorage(old)) *reader = capture.voice.Share();
            }
            return true;
        };
        const auto refreshGroups = [&](auto& groups) {
            for (auto& group : groups) {
                if (!group.nativeRuntimeBacking) continue;
                auto& runtime = *group.nativeRuntimeBacking;
                std::vector<backing::Profile> profiles(runtime.rootMemberWeights.size());
                backing::VoiceColumns future;
                std::uint64_t bindingRows = 0;
                bool currentAuthority = false;
                for (std::size_t i = 0; i < profiles.size(); ++i) {
                    const auto found = std::find_if(groups.begin(), groups.end(), [&](const auto& candidate) {
                        return candidate.producer.Valid() && candidate.producer.original_->service_ != nullptr &&
                            candidate.producer.original_->service_->identity == runtime.rootMemberWeights[i].service;
                    });
                    if (found == groups.end()) return false;
                    auto* row = found->producer.original_->service_;
                    currentAuthority |= row->variableControlWorldUsesCurrentAuthority || row->Invocation().packLease.leaseToken == 0;
                    if (!count(*row, true, profiles[i], found->producer.original_->storage_)) return false;
                    future.Include(profiles[i].voice);
                }
                if (!currentAuthority) continue;
                for (const auto& slot : group.nativeReplacementSlots) {
                    if (slot.producerOrdinal != UINT32_MAX && slot.producerOrdinal >= profiles.size()) return false;
                    const auto& columns = slot.producerOrdinal == UINT32_MAX ? future : profiles[slot.producerOrdinal].voice;
                    bindingRows += std::uint64_t{slot.capacity} * columns.bindings;
                }
                if (bindingRows > UINT32_MAX) return false;
                if (bindingRows > runtime.bindings.ReservedRows()) {
                    ParamSystem::BackingPreparation candidate;
                    if (!params.PrepareBindingBacking(static_cast<std::uint32_t>(bindingRows), &candidate)) return false;
                    runtime.bindings = std::move(candidate);
                }
                if (!PrepareVoiceBindingResolutionStorage(future.bindings)) return false;
                for (auto& slot : group.nativeReplacementSlots) {
                    auto* side = &slot.side;
                    if (slot.borrower.Valid()) {
                        auto* child = FindFrontierAttempt(*this, slot.borrower);
                        if (child == nullptr) return false;
                        side = slot.producerOrdinal == UINT32_MAX ? &child->queueSuccessorVoiceStarts : &child->voiceStarts;
                    }
                    const auto& columns = slot.producerOrdinal == UINT32_MAX ? future : profiles[slot.producerOrdinal].voice;
                    if (!growSide(*side, columns)) return false;
                }
                for (auto& leaf : runtime.reprepareLeaves) {
                    if (!grow(leaf.capture, future)) return false;
                    if (leaf.capture.Valid()) {
                        leaf.voice.bindings = leaf.capture.Input().bindings;
                        leaf.voice.sends = leaf.capture.Input().sends;
                    }
                }
            }
            return true;
        };
        if (!refreshGroups(preparedPendingVariableGroups) || !refreshGroups(acceptedPendingVariableGroups))
            return VN_BACKPRESSURE;
        for (auto& holder : pendingOrdinarySelections) {
            if (!holder.replacementVoice.HasStorage()) continue;
            auto* row = ResolvePlayableService(holder.reference);
            if (row == nullptr || row->containerLoopAuthorityKind == PlayableExecutionAuthorityKind::Pack) continue;
            backing::Profile profile;
            if (!count(*row, false, profile)) return VN_BACKPRESSURE;
            if (profile.voice.bindings > holder.nativeBindingBacking.ReservedRows()) {
                ParamSystem::BackingPreparation candidate;
                if (!params.PrepareBindingBacking(profile.voice.bindings, &candidate)) return VN_BACKPRESSURE;
                holder.nativeBindingBacking = std::move(candidate);
            }
            if (!PrepareVoiceBindingResolutionStorage(profile.voice.bindings) ||
                !grow(holder.replacementVoice, profile.voice) || !growSide(holder.nativeReplacement, profile.voice))
                return VN_BACKPRESSURE;
            if (holder.replacement.Valid()) {
                auto* child = FindFrontierAttempt(*this, holder.replacement);
                if (child == nullptr || !growSide(child->voiceStarts, profile.voice)) return VN_BACKPRESSURE;
            }
        }
        return VN_OK;
    } catch (...) {
        detail::RecordCurrentLogicAllocFailure(detail::LogicAllocSite::BindingStorage);
        return VN_OUT_OF_MEMORY;
    }
}

} // namespace harken
