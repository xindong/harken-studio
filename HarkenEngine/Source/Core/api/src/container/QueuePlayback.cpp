#include "QueuePlayback.h"

#include <harken/Harken.h>
#if HARKEN_ENGINE_DEV
#include <harken/HarkenDevelopment.h>
#endif

#include "../CallbackByteSource.h"
#include "../Engine.h"
#include "../EngineNativeBackingEnvelope.h"
#include "../HarkenApiInternal.h"
#include "../MonitorSeam.h"
#include "../PlayableRuntime.h"
#include "../PrivateVcPageCohortFaultForTest.h"
#include "../TopologySlotPlan.h"
#include "../container/RandomSequencePlayback.h"
#include "../control/VoiceControl.h"
#include "../playback/ChildHandoff.h"
#include "../playback/CompletionRecords.h"
#include "../playback/FrontierOwnership.h"
#include "../playback/PlaybackCancellation.h"
#include "../playback/PlaybackPreparation.h"
#include "../playback/PlaybackRetirement.h"
#include "../playback/PreparationContracts.h"
#include "../playback/ServicePreparation.h"
#include "../playback/StartPublication.h"
#include "../playback/VoiceInstallPlan.h"
#include "../schedule/LeafPreparation.h"
#include "../schedule/MaterializedSchedule.h"
#include "../schedule/NativeTransition.h"
#include "ContainerSelection.h"
#include "FrontierPath.h"
#include "QueueContinuation.h"
#include "QueueResources.h"
#include "TraversalPlan.h"
#include "VariableSelection.h"

#include "harken/core/PlayablePropertyCut.h"
#include "harken/media/ExternalMediaRoot.h"
#include "harken/media/PackLogicImage.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <utility>

namespace harken_api {

bool ExitCanonicalQueueChildResources(harken::Engine& engine,
    harken::EngineActionPlayScratch& scratch) noexcept {
    auto* current = scratch.queueFutureCanonicalCurrent;
    if (current == nullptr || current->engine != &engine ||
        !ValidateFrontierQueueInitialDecision(&current->initialDecisionContext) ||
        current->initialDecisionContext.parent.slot != scratch.queueFutureParent.slot ||
        current->initialDecisionContext.parent.generation != scratch.queueFutureParent.generation ||
        !SameCanonicalDecision(current->canonicalDecision, scratch.queueFutureCurrentDecision)) return false;
    auto& resources = scratch.actionResourceOwnerContext;
    auto& row = *scratch.row;
    if (row.QueuePayload().privateInitialQueueCurrent != current || scratch.queueInitialLaneArmGroup.Valid() ||
        resources.queueInitialLaneArmGroupCommitted || scratch.queueInitialLaneArmGroupPrepared) return false;
    if (current->canonicalResourceExited) return true;
    if (scratch.queueArmGroup.Valid()) {
        if (current->canonicalResourceGroup.Valid() &&
            (current->canonicalResourceGroup.slot != scratch.queueArmGroup.slot ||
             current->canonicalResourceGroup.generation != scratch.queueArmGroup.generation)) return false;
        current->canonicalResourceGroup = scratch.queueArmGroup;
    }
    if (scratch.queueTransition.Valid()) {
        if (current->canonicalResourceTransition.Valid() &&
            (current->canonicalResourceTransition.slot != scratch.queueTransition.slot ||
             current->canonicalResourceTransition.generation != scratch.queueTransition.generation)) return false;
        current->canonicalResourceTransition = scratch.queueTransition;
    }
    if (row.QueueFiling().queueSuccessorProgramBank != nullptr) {
        if (current->canonicalResourceBank != nullptr &&
            current->canonicalResourceBank != row.QueueFiling().queueSuccessorProgramBank) return false;
        current->canonicalResourceBank = row.QueueFiling().queueSuccessorProgramBank;
    }
    harken::DecisionCommittedSnapshot committed{};
    const bool actualCommitted = engine.decisions.CaptureCommitted(current->canonicalDecision, &committed);
    if (actualCommitted && (committed.sliceCount != 2 ||
        committed.world != current->canonicalRequest.world ||
        committed.transport != current->canonicalRequest.transport ||
        committed.continuationGeneration != current->canonicalRequest.expectedContinuationGeneration ||
        committed.armGroup.slot != current->canonicalResourceGroup.slot ||
        committed.armGroup.generation != current->canonicalResourceGroup.generation)) return false;
    if (!actualCommitted && !engine.decisions.IsOpen(current->canonicalDecision)) return false;
    if (!CancelPreparedActionResourceOwnerImpl(&resources, actualCommitted)) return false;
    if (actualCommitted) {
        current->canonicalResourcesAdopted = true;
        // Successful adoption transfers resource exit progress, never the Decision capability.
        scratch.queueArmGroup = {};
        scratch.queueArmGroupPrepared = false;
        resources.armGroupCommitted = false;
        scratch.queueTransition = {};
        scratch.queueTransitionPrepared = false;
        resources.transitionCommitted = false;
    } else {
        if ((current->canonicalResourceGroup.Valid() && !current->canonicalGroupExited) ||
            (current->canonicalResourceTransition.Valid() && !current->canonicalTransitionExited)) return false;
        // Invalid initial tokens mean no acquisition; disposed tokens require actual success flags.
        if (!current->canonicalResourceGroup.Valid()) current->canonicalGroupExited = true;
        if (!current->canonicalResourceTransition.Valid()) current->canonicalTransitionExited = true;
        row.QueueFiling().queueArmGroup = {};
        row.QueueFiling().queueTransition = {};
    }
    current->canonicalResourceExited = true;
    return true;
}

bool CancelFrontierQueueInitialDecision(void* opaque) noexcept {
    auto* context = static_cast<harken::EngineFrontierQueueInitialDecisionContext*>(opaque);
    if (context == nullptr || context->current == nullptr) return false;
    auto& current = *context->current;
    if (current.initialDecisionRegistered && current.initialReservationRefused) {
        auto* parent = FindFrontierAttempt(*current.engine, context->parent);
        const auto* row = current.engine->ResolvePlayableService(current.service);
        return parent != nullptr && context->queueIndex < parent->frontierQueueCount &&
            context->queueIndex < parent->storage.frontierQueues.size() &&
            &parent->storage.frontierQueues[context->queueIndex].current == &current &&
            &current.initialDecisionContext == context && !current.canonicalInitial &&
            !current.decision.Valid() && !current.canonicalDecision.Valid() && !current.decisionCommitted &&
            row != nullptr && row->BelongsToImmediateCohort(current.canonicalRoot) &&
            row->Invocation().worldGeneration == current.canonicalRequest.world &&
            row->partition.slot == current.canonicalPartition.slot &&
            row->partition.generation == current.canonicalPartition.generation &&
            current.engine->playablePartitions.Owns(current.canonicalPartition, row->identity) &&
            row->QueuePayload().privateInitialQueueCurrent == nullptr && !row->QueuePayload().canonicalInitialQueueDecision.Valid() &&
            !row->initialQueueEntryDecision.Valid() && !row->QueueFiling().queueDecision.Valid();
    }
    if (current.canonicalProgress == harken::EngineInitialQueueDecisionProgress::Disposed) return true;
    if (!ValidateFrontierQueueInitialDecision(opaque) || !current.sourceCompletionExited ||
        current.mutationCount != 0 || current.ownerPinned) return false;
    auto& engine = *current.engine;
    auto* row = engine.ResolvePlayableService(current.service);
    const auto* parent = FindFrontierAttempt(engine, context->parent);
    for (std::uint32_t index = 0; index < parent->queueFutureAttemptCount; ++index)
        if (parent->storage.queueFutureAttempts[index].Valid()) return false;
    if (current.canonicalDecisionExited) {
        // Resume bank exit after the actual Decision disposal.
    } else if (current.canonicalResourcesAdopted) {
        harken::ArmGroupSnapshot group{};
        harken::DecisionCommittedSnapshot committed{};
        harken::TransitionInstanceSnapshot transition{};
        if (!engine.armGroups.Capture(current.canonicalResourceGroup, &group) ||
            !SameCanonicalDecision(group.parent, current.canonicalDecision) ||
            group.tombstonedCount != group.memberCount || group.maxTombstoneSequence == 0 ||
            !engine.decisions.CaptureCommitted(current.canonicalDecision, &committed) ||
            committed.armGroup.slot != current.canonicalResourceGroup.slot ||
            committed.armGroup.generation != current.canonicalResourceGroup.generation ||
            committed.futurePinCount != 0 || committed.lastAudioSequence > engine.mixer.BlocksRendered()) return false;
        if (group.state != harken::ArmGroupState::Retiring &&
            !engine.armGroups.BeginRetire(current.canonicalResourceGroup)) return false;
        if (!engine.transitionInstances.Capture(current.canonicalResourceTransition, &transition)) return false;
        if (transition.state == harken::TransitionAudibleGateState::Replaceable &&
            !engine.transitionInstances.InvalidateReady(current.canonicalResourceTransition)) return false;
        if (transition.state != harken::TransitionAudibleGateState::Retired &&
            !engine.transitionInstances.BeginRetire(current.canonicalResourceTransition,
                group.maxTombstoneSequence)) return false;
        if (transition.state == harken::TransitionAudibleGateState::Retired &&
            (transition.retiredAtAudioSequence == 0 || transition.retiredAtAudioSequence > engine.mixer.BlocksRendered())) return false;
        if (!TransferDecisionRetirement(engine, current.canonicalDecision, false,
                current.canonicalResourceGroup, current.canonicalResourceTransition,
                current.canonicalResourceBank, &current.canonicalRequest)) return false;
        current.canonicalProgress = harken::EngineInitialQueueDecisionProgress::Retiring;
    } else if (current.decision.Valid()) {
        if (!engine.decisions.CancelPreparedReservation(&current.decision)) return false;
    } else {
        if (current.canonicalProgress != harken::EngineInitialQueueDecisionProgress::PrivateOpen ||
            !current.decisionCommitted || current.canonicalTicket == 0 ||
            engine.decisions.HasFrontierDecisionBinding(current.canonicalDecision) ||
            engine.decisions.ResolveFrontierActivation(current.canonicalDecision) != nullptr) return false;
        if (!engine.decisions.IsCancelled(current.canonicalDecision) &&
            (!engine.decisions.MatchesOpenReservation(current.canonicalDecision, current.canonicalRequest) ||
             !engine.decisions.Cancel(current.canonicalDecision))) return false;
        if (!engine.decisions.ReclaimCancelled(current.canonicalDecision)) return false;
    }
    current.canonicalDecisionExited = true;
    if (current.canonicalResourceBank != nullptr) {
        auto*& bank = current.canonicalResourceBank;
        if (current.canonicalProgress != harken::EngineInitialQueueDecisionProgress::Retiring) {
            if (CanonicalQueueBankHasReaders(engine, *bank)) return false;
            if (!CancelQueueProgramBank(engine, bank)) return false;
        }
        row->QueueFiling().queueSuccessorProgramBank = nullptr;
        row->QueueFiling().queueSuccessorPrograms = {};
    }
    row->QueueFiling().queueDecision = {};
    row->initialQueueEntryDecision = {};
    row->QueuePayload().canonicalInitialQueueDecision = {};
    row->QueuePayload().privateInitialQueueCurrent = nullptr;
    row->QueueFiling().queueArmGroup = {};
    row->QueueFiling().queueTransition = {};
    current.canonicalProgress = harken::EngineInitialQueueDecisionProgress::Disposed;
    return true;
}

void ClearQueueArrivalReferences(harken::EnginePlayableServiceRow& row) noexcept {
    row.queueArrivalDecision = {};
    if (row.HasFeatureArrays()) {
        row.QueuePayload().queueArrivalArmGroup = {};
        row.QueuePayload().queueArrivalArm = {};
        row.QueuePayload().queueArrivalSourceArm = {};
        row.QueuePayload().queueArrivalSourceControlArmCount = 0;
        row.QueuePayload().queueArrivalTransitionGroupArmCount = 0;
        row.QueuePayload().queueArrivalTransition = {};
        row.QueuePayload().queueArrivalScheduleBase = 0;
        row.QueuePayload().queueArrivalScheduleLeafCount = 0;
    }
    row.queueArrivalUsesSuccessorStorage = false;
    row.queueArrivalCleanupStarted = false;
    row.queueArrivalDecisionCancelled = false;
    if (row.HasFeatureArrays()) row.QueuePayload().queueArrivalCurrentRelease = {};
}

harken::EngineScheduleAggregateChild* FindRetiringQueueChild(
    harken::EnginePlayableServiceRow& parent, harken::PlayableInstanceHandle child, std::uint64_t epoch) noexcept {
    if (!parent.queueMode || !parent.scheduleVariableChildren) return nullptr;
    for (auto& retired : *parent.scheduleVariableChildren) {
        if (retired.service.owner != child || retired.service.epoch != epoch) continue;
        if (retired.queueRetiringOccurrence.generation != 0 ||
            (retired.lifecycleOwned && parent.scheduleTerminalChild && retired.queueSelectionVersion != 0 &&
             retired.queueSelectionVersion < parent.scheduleTerminalChild->queueSelectionVersion))
            return &retired;
    }
    return nullptr;
}

harken::EngineScheduleAggregateChild* PendingNativeQueueTarget(
    harken::Engine& engine, harken::EnginePlayableServiceRow& row, std::uint64_t version) noexcept {
    harken::EngineScheduleAggregateChild* target = nullptr;
    if (row.scheduleVariableChildren == nullptr) return nullptr;
    for (auto& child : *row.scheduleVariableChildren) {
        if (child.queueSelectionVersion != version || child.queueRetiringOccurrence.generation != 0) continue;
        auto* service = engine.ResolvePlayableService(child.service);
        if (target != nullptr || service == nullptr || !child.lifecycleOwned ||
            !harken::Engine::SameSelectionServiceReference(service->parentService, PlayableServiceReference(row)) ||
            service->invocation != row.invocation || service->invocationGeneration != row.invocationGeneration) return nullptr;
        target = &child;
    }
    return target;
}

harken::EngineSourceExit* PendingNativeQueueExit(harken::Engine& engine, harken::EnginePlayableServiceRow& row,
    const harken::EngineScheduleAggregateChild& child) noexcept {
    harken::EngineSourceExit* following = nullptr;
    for (const auto& exit : child.sourceExits) {
        const auto* filing = exit->queueFollowingFiling.get();
        if (!filing || !engine.queueInstances.ProvePendingConditionalIdentity(row.queueInstance,
                filing->queueConditional, filing->queueDecision)) continue;
        if (following || !exit->queueChain.recorded || !exit->queueChain.original.Valid() ||
            exit->queueChain.next.version != filing->queueConditional.version) return nullptr;
        following = exit.get();
    }
    return following;
}

static const harken::EngineQueueSignalEntry* StagedQueueSignal(const harken::EnginePlayableServiceRow& row,
    const harken::FrontierEntryReceiptRef& receipt) noexcept {
    if (row.queueMode && row.HasFeatureArrays() && receipt.Valid())
        for (const auto& signal : row.QueuePayload().stagedSignals)
            if (signal.entry == receipt) return &signal;
    return nullptr;
}

harken::EngineScheduleAggregateChild* PendingQueueSignalChild(harken::EnginePlayableServiceRow& row,
    const harken::FrontierEntryReceiptRef& receipt) noexcept {
    if (!row.scheduleVariableChildren || !receipt.Valid()) return nullptr;
    const auto* staged = StagedQueueSignal(row, receipt);
    if (!staged && (!(row.frontierEntry == receipt) || !row.frontierAcceptedSignal.Valid())) return nullptr;
    const auto& owner = receipt.owner;
    const auto version = staged ? staged->next.version : row.QueueNextState().version;
    for (auto& child : *row.scheduleVariableChildren)
        if (child.lifecycleOwned && child.queueSelectionVersion == version &&
            child.service.owner == owner.child && child.service.epoch == owner.childEpoch &&
            child.service.token.slot == owner.serviceSlot && child.service.token.generation == owner.serviceGeneration)
            return &child;
    return nullptr;
}

harken::EngineScheduleAggregateChild* LastQueueSignalChild(harken::EnginePlayableServiceRow& row) noexcept {
    const auto& staged = row.QueuePayload().stagedSignals;
    return PendingQueueSignalChild(row, staged.empty() ? row.frontierEntry : staged.back().entry);
}

harken::EnginePlayableServiceRow* ResolveQueueSignalReceiptOwner(harken::Engine& engine,
    const harken::FrontierEntryReceiptRef& receipt) noexcept {
    if (!receipt.Valid()) return nullptr;
    const auto& owner = receipt.owner;
    const auto* entry = engine.ResolvePlayableService({owner.serviceSlot, owner.serviceGeneration},
        owner.child, owner.childEpoch);
    auto* parent = entry == nullptr ? nullptr : engine.ResolvePlayableService(entry->parentService);
    auto* target = parent ? PendingQueueSignalChild(*parent, receipt) : nullptr;
    if (parent == nullptr || !parent->queueMode || !parent->InvocationValid() ||
        (!target && (!(parent->frontierEntry == receipt) || !parent->frontierAcceptedSignal.Valid())) ||
        parent->scheduleTerminalChild == nullptr ||
        !harken::Engine::SameSelectionServiceReference(target ? target->service : parent->scheduleTerminalChild->service,
            PlayableServiceReference(*entry)) ||
        !harken::Engine::SameSelectionServiceReference(parent->frontierChildService,
            parent->scheduleTerminalChild->service) ||
        owner.parent != parent->ownerInstance || owner.parentEpoch != parent->ownerEpoch ||
        !IsPlayableServiceDescendant(engine, *entry, *parent)) return nullptr;
    return parent;
}

bool ValidateSharedQueueEntrySide(harken::Engine& engine,
    const harken::FrontierActivationDescriptor& descriptor,
    const harken::SchedulePageGroupView& primary, const harken::SchedulePageGroupView& group) noexcept {
    if (group.frontier == nullptr) return false;
    const auto& binding = *group.frontier;
    const auto& owner = binding.operation.owner;
    const auto* service = engine.ResolvePlayableService({owner.serviceSlot, owner.serviceGeneration},
        owner.child, owner.childEpoch);
    const auto& entryOwner = descriptor.entry.owner;
    const auto* entry = engine.ResolvePlayableService({entryOwner.serviceSlot, entryOwner.serviceGeneration},
        entryOwner.child, entryOwner.childEpoch);
    harken::DecisionCommittedSnapshot decision{};
    harken::ArmGroupSnapshot arms{};
    if (!binding.Valid() || binding.role != harken::FrontierGroupRole::EntryMember ||
        binding.queueSignal.Valid() || binding.queueConditional.Valid() || binding.transition.Valid() ||
        binding.queueInitial.Valid() == binding.variableSide.Valid() ||
        !(binding.entry == descriptor.entry) || !(binding.primary == descriptor.primary) ||
        !(binding.operation.group == group.identity) || binding.operation.kind != harken::FrontierOperationKind::Entry ||
        binding.operation.world != descriptor.worldGeneration ||
        binding.operation.transport != descriptor.primary.transportEpoch ||
        binding.operation.order.executeFrame != descriptor.order.executeFrame ||
        binding.operation.order.logicCommitSequence != descriptor.order.logicCommitSequence ||
        !(descriptor.order < binding.operation.order) || service == nullptr || entry == nullptr ||
        !service->InvocationValid() || !engine.playablePartitions.Published(service->partition, service->identity) ||
        (service != entry && !IsPlayableServiceDescendant(engine, *service, *entry)) ||
        !(service->frontierLifetimeEntry == descriptor.entry) || !service->frontierLifetimePin.Valid() ||
        service->frontierLifetimePin.Owner() != &engine.decisions ||
        !SameCanonicalDecision(service->frontierLifetimePin.Token(), descriptor.entry.coordinator) ||
        owner.invocation != entryOwner.invocation || owner.invocationEpoch != entryOwner.invocationEpoch ||
        group.identity.backing != harken::ScheduleGroupBacking::Page || group.identity.sliceIndex != 0 ||
        group.lease != primary.lease || group.sourceControlCount != 0 ||
        (group.memberCount != 0 && group.members == nullptr) ||
        !engine.decisions.CaptureCommitted(group.identity.decision, &decision) ||
        decision.commit != harken::DecisionCommitState::Committed ||
        decision.audioState != harken::AudioGroupState::Pending || decision.consumedSlices != 0 ||
        decision.world != descriptor.worldGeneration || decision.transport != descriptor.primary.transportEpoch ||
        !engine.armGroups.Capture(decision.armGroup, &arms) ||
        !SameCanonicalDecision(arms.parent, group.identity.decision) ||
        arms.memberCount != group.memberCount || arms.tombstonedCount != 0) return false;
    if (binding.queueInitial.Valid()) {
        const auto& initial = binding.queueInitial;
        harken::QueueInstanceSnapshot queue{};
        return service->queueMode && initial.slot == service->queueInstance.slot &&
            initial.generation == service->queueInstance.generation &&
            engine.queueInstances.Capture(service->queueInstance, &queue) && queue.rootInstance == service->ownerInstance &&
            queue.world == descriptor.worldGeneration && queue.initialActivationSequence == 0 &&
            queue.failurePhase == harken::QueueFailurePhase::Healthy &&
            initial.version == queue.logicMirror.version && initial.programSemanticFingerprint == queue.programSemanticFingerprint &&
            engine.decisions.HasExclusiveParticipant(group.identity.decision,
                {harken::DecisionParticipantKind::QueueInstance, initial.slot, initial.generation});
    }
    const auto& side = binding.variableSide;
    harken::VariableControlActivationProof proof{};
    return side.slot == service->variableControlInstance.slot && side.generation == service->variableControlInstance.generation &&
        engine.variableControlInstances.ProveActivation(service->variableControlInstance, group.identity.decision, &proof) &&
        static_cast<std::uint8_t>(proof.side) == side.side && proof.sideGeneration == side.sideGeneration &&
        proof.bank.slot == side.bankSlot && proof.bank.generation == side.bankGeneration &&
        engine.decisions.HasExclusiveParticipant(group.identity.decision,
            {harken::DecisionParticipantKind::Variable, side.slot, side.generation});
}

bool CaptureQueueSignalEntryPublication(harken::Engine& engine,
    harken::EnginePlayableServiceRow& row, const harken::FrontierEntryReceiptRef& receipt,
    QueueSignalEntryPublication* out) noexcept {
    if (out == nullptr || !row.queueMode || !row.InvocationValid() ||
        row.scheduleTerminalChild == nullptr || !receipt.Valid() ||
        row.phase == harken::EnginePlayableStartPhase::Cancelling)
        return false;
    const auto* staged = StagedQueueSignal(row, receipt);
    if (!staged && !(row.frontierEntry == receipt)) return false;
    const auto& accepted = staged ? staged->accepted : row.frontierAcceptedSignal;
    auto* target = PendingQueueSignalChild(row, receipt);
    if (!accepted.Valid() || (staged && !target)) return false;
    auto* entry = engine.ResolvePlayableService(target ? target->service : row.scheduleTerminalChild->service);
    const auto* activation = engine.decisions.ResolveFrontierActivation(receipt.coordinator);
    if (entry == nullptr || !harken::Engine::SameSelectionServiceReference(
            row.frontierChildService, row.scheduleTerminalChild->service) ||
        !IsPlayableServiceDescendant(engine, *entry, row) || activation == nullptr ||
        activation->State() != harken::FrontierReceiptState::Pending ||
        accepted.queue.slot != row.queueInstance.slot || accepted.queue.generation != row.queueInstance.generation ||
        !engine.queueInstances.SettleSignalAdvance(accepted, harken::QueueSignalOutcomeV1::InFlight)) return false;
    const auto& descriptor = activation->Descriptor();
    harken::DecisionCommittedSnapshot coordinator{};
    harken::SchedulePageGroupView primary{};
    harken::QueueInstanceSnapshot queue{};
    if (!descriptor.Valid() || !(descriptor.entry == receipt) ||
        descriptor.entry.owner.child != entry->ownerInstance || descriptor.entry.owner.childEpoch != entry->ownerEpoch ||
        descriptor.entry.owner.serviceSlot != entry->identity.slot ||
        descriptor.entry.owner.serviceGeneration != entry->identity.generation ||
        descriptor.expectedMemberCount == 0u || descriptor.primary.backing != harken::ScheduleGroupBacking::Page ||
        descriptor.primary.transportEpoch != engine.timelinePool.Epoch() ||
        descriptor.worldGeneration != row.Invocation().worldGeneration ||
        descriptor.order.executeFrame != accepted.order.executeFrame || descriptor.order.executeFrame != (target ? entry->startFrame : row.startFrame) ||
        descriptor.order.logicCommitSequence != accepted.order.sequence ||
        descriptor.order.executionOrdinal != accepted.order.executionOrdinal ||
        (descriptor.initialVariables.Valid() && engine.variables.FrontierEntrySourcesStatus(descriptor) ==
            harken::VariableReadCutStatus::Failed) ||
        !engine.queueInstances.Capture(row.queueInstance, &queue) || queue.rootInstance != row.ownerInstance ||
        queue.world != descriptor.worldGeneration || queue.failurePhase != harken::QueueFailurePhase::Healthy ||
        !engine.decisions.CaptureCommitted(receipt.coordinator, &coordinator) ||
        coordinator.commit != harken::DecisionCommitState::Committed ||
        coordinator.audioState != harken::AudioGroupState::Pending || coordinator.consumedSlices != 0 ||
        coordinator.participantCount != descriptor.expectedMemberCount ||
        coordinator.world != descriptor.worldGeneration || coordinator.transport != descriptor.primary.transportEpoch ||
        !engine.timelinePool.ResolveScheduleGroupSliceProducer(descriptor.primary, &primary) ||
        primary.frontier == nullptr || !primary.frontier->Valid() ||
        primary.frontier->role != harken::FrontierGroupRole::Coordinator ||
        !(primary.frontier->entry == descriptor.entry) || !(primary.frontier->operation.order == descriptor.order) ||
        !(primary.frontier->initialVariables == descriptor.initialVariables) ||
        primary.memberCount != 0 || primary.sourceControlCount != 0 || primary.lease == nullptr ||
        primary.lease->Capture().state != harken::AudioSliceState::Ready) return false;
    auto& groups = engine.timelineGroupCaptureScratch;
    const auto groupCount = engine.timelinePool.CaptureLiveScheduleGroups(groups.data(), groups.size());
    if (groupCount > groups.size()) return false;
    QueueSignalEntryPublication captured{};
    std::uint32_t entryMemberCount = 0;
    for (std::size_t index = 0; index < groupCount; ++index) {
        const auto& group = groups[index];
        if (group.frontier == nullptr || group.frontier->role != harken::FrontierGroupRole::EntryMember ||
            !(group.frontier->entry == descriptor.entry)) continue;
        const auto& binding = *group.frontier;
        const auto& signal = binding.queueSignal;
        ++entryMemberCount;
        if (!signal.Valid()) {
            if (!ValidateSharedQueueEntrySide(engine, descriptor, primary, group)) return false;
            continue;
        }
        if (captured.activation != nullptr || !binding.Valid() || !signal.Valid() ||
            binding.variableSide.Valid() || binding.queueInitial.Valid() || binding.queueConditional.Valid() ||
            binding.transition.Valid() || !(binding.primary == descriptor.primary) ||
            !(binding.operation.group == group.identity) || binding.operation.kind != harken::FrontierOperationKind::Entry ||
            binding.operation.owner.child != row.ownerInstance || binding.operation.owner.childEpoch != row.ownerEpoch ||
            binding.operation.owner.serviceSlot != row.identity.slot ||
            binding.operation.owner.serviceGeneration != row.identity.generation ||
            binding.operation.owner.invocation != descriptor.entry.owner.invocation ||
            binding.operation.owner.invocationEpoch != descriptor.entry.owner.invocationEpoch ||
            binding.operation.world != descriptor.worldGeneration ||
            binding.operation.transport != descriptor.primary.transportEpoch ||
            binding.operation.order.executeFrame != accepted.order.executeFrame ||
            binding.operation.order.logicCommitSequence != accepted.order.sequence ||
            binding.operation.order.executionOrdinal != accepted.order.executionOrdinal ||
            signal.slot != accepted.queue.slot || signal.generation != accepted.queue.generation ||
            signal.attempt != accepted.attempt || signal.resetIntent != accepted.resetIntent ||
            signal.mirrorSequence != accepted.mirrorSequence || (!staged && signal.currentVersion != queue.logicMirror.version) ||
            signal.nextVersion != (staged ? staged->next.version : row.QueueNextState().version) ||
            signal.programSemanticFingerprint != queue.programSemanticFingerprint ||
            group.identity.sliceIndex != 0 || group.lease != primary.lease ||
            group.sourceControlCount != 0 || (group.memberCount != 0 && group.members == nullptr) ||
            !engine.decisions.CaptureCommitted(group.identity.decision, &captured.decision) ||
            captured.decision.commit != harken::DecisionCommitState::Committed ||
            captured.decision.audioState != harken::AudioGroupState::Pending || captured.decision.consumedSlices != 0 ||
            captured.decision.world != descriptor.worldGeneration ||
            captured.decision.transport != descriptor.primary.transportEpoch ||
            !engine.decisions.HasExclusiveParticipant(group.identity.decision,
                {harken::DecisionParticipantKind::QueueInstance, signal.slot, signal.generation}) ||
            !engine.armGroups.Capture(captured.decision.armGroup, &captured.arms) ||
            !SameCanonicalDecision(captured.arms.parent, group.identity.decision) ||
            captured.arms.memberCount != group.memberCount || captured.arms.tombstonedCount != 0) return false;
        captured.activation = activation;
        captured.group = group;
    }
    if (captured.activation == nullptr) return false;
    std::uint32_t signalDeclarations = 0;
    std::uint32_t memberDeclarations = 0;
    for (std::uint32_t index = 0; index < coordinator.participantCount; ++index) {
        harken::DecisionParticipantRef participant{};
        if (!engine.decisions.CaptureCommittedParticipant(receipt.coordinator, index, &participant) ||
            participant.kind != harken::DecisionParticipantKind::Subdecision) return false;
        for (std::uint32_t prior = 0; prior < index; ++prior) {
            harken::DecisionParticipantRef previous{};
            if (!engine.decisions.CaptureCommittedParticipant(receipt.coordinator, prior, &previous) ||
                (previous.slot == participant.slot && previous.generation == participant.generation)) return false;
        }
        const harken::DecisionToken token{participant.slot, participant.generation};
        std::uint32_t memberMatches = 0;
        for (std::size_t member = 0; member < groupCount; ++member) {
            const auto& group = groups[member];
            memberMatches += group.frontier != nullptr &&
                group.frontier->role == harken::FrontierGroupRole::EntryMember &&
                group.frontier->entry == descriptor.entry && SameCanonicalDecision(token, group.identity.decision);
        }
        if (memberMatches > 1u) return false;
        if (memberMatches == 1u) {
            ++memberDeclarations;
            signalDeclarations += SameCanonicalDecision(token, captured.group.identity.decision);
            continue;
        }
        const auto* nativeActivation = engine.decisions.ResolveFrontierActivation(token);
        if (nativeActivation == nullptr || nativeActivation->State() != harken::FrontierReceiptState::Pending)
            return false;
        const auto& nativeDescriptor = nativeActivation->Descriptor();
        const auto& owner = nativeDescriptor.entry.owner;
        const auto* native = engine.ResolvePlayableService({owner.serviceSlot, owner.serviceGeneration},
            owner.child, owner.childEpoch);
        harken::SchedulePageGroupView nativeGroup{};
        harken::DecisionCommittedSnapshot nativeCoordinator{};
        if (native == nullptr || native == entry || !nativeDescriptor.Valid() ||
            !SameCanonicalDecision(nativeDescriptor.entry.coordinator, token) ||
            !(native->frontierEntry == nativeDescriptor.entry) || !native->InvocationValid() ||
            !engine.playablePartitions.Published(native->partition, native->identity) ||
            !IsPlayableServiceDescendant(engine, *native, *entry) ||
            native->nativeEntryDependency == nullptr || !native->nativeEntryDependency->entryBound ||
            nativeDescriptor.primary.backing != harken::ScheduleGroupBacking::Page ||
            nativeDescriptor.primary.transportEpoch != descriptor.primary.transportEpoch ||
            nativeDescriptor.worldGeneration != descriptor.worldGeneration ||
            nativeDescriptor.worldSemanticFingerprint != native->root.expectedProgramSemanticFingerprint ||
            owner.invocation != descriptor.entry.owner.invocation ||
            owner.invocationEpoch != descriptor.entry.owner.invocationEpoch ||
            nativeDescriptor.order.executeFrame != descriptor.order.executeFrame ||
            nativeDescriptor.order.logicCommitSequence != descriptor.order.logicCommitSequence ||
            !(descriptor.order < nativeDescriptor.order) ||
            !(captured.group.frontier->operation.order < nativeDescriptor.order) ||
            (nativeDescriptor.initialVariables.Valid() &&
             engine.variables.FrontierEntrySourcesStatus(nativeDescriptor) == harken::VariableReadCutStatus::Failed) ||
            !engine.decisions.CaptureCommitted(token, &nativeCoordinator) ||
            nativeCoordinator.commit != harken::DecisionCommitState::Committed ||
            nativeCoordinator.audioState != harken::AudioGroupState::Pending || nativeCoordinator.consumedSlices != 0 ||
            nativeCoordinator.ticket.sequence != descriptor.order.logicCommitSequence ||
            nativeCoordinator.world != descriptor.worldGeneration ||
            nativeCoordinator.transport != descriptor.primary.transportEpoch ||
            nativeCoordinator.participantCount != nativeDescriptor.expectedMemberCount ||
            !engine.timelinePool.ResolveScheduleGroupSliceProducer(nativeDescriptor.primary, &nativeGroup) ||
            nativeGroup.frontier == nullptr || nativeGroup.lease == nullptr || nativeGroup.lease == primary.lease ||
            nativeGroup.memberCount != 0 || nativeGroup.sourceControlCount != 0 ||
            nativeGroup.lease->Capture().state != harken::AudioSliceState::Ready) return false;
        const auto& dependency = *native->nativeEntryDependency;
        const auto& binding = *nativeGroup.frontier;
        const auto actual = engine.playableInstances.Classify(owner.child);
        const auto parent = engine.playableInstances.Classify(owner.parent);
        if (!binding.Valid() || binding.role != harken::FrontierGroupRole::Coordinator ||
            binding.operation.kind != harken::FrontierOperationKind::Entry ||
            !(binding.entry == nativeDescriptor.entry) || !(binding.primary == nativeDescriptor.primary) ||
            !(binding.operation.group == nativeGroup.identity) || !(binding.operation.owner == owner) ||
            binding.operation.order != nativeDescriptor.order ||
            binding.operation.world != descriptor.worldGeneration ||
            binding.operation.transport != descriptor.primary.transportEpoch ||
            !(binding.initialVariables == nativeDescriptor.initialVariables) ||
            !(binding.prerequisite == descriptor.entry) || !(binding.prerequisiteMember == captured.group.identity) ||
            !actual.live || actual.scheduleEpoch != owner.childEpoch || actual.parent != owner.parent ||
            !parent.live || parent.scheduleEpoch != owner.parentEpoch ||
            !(dependency.entry == descriptor.entry) || !(dependency.primary == descriptor.primary) ||
            !(dependency.member == captured.group.identity) ||
            !harken::Engine::SameSelectionServiceReference(dependency.parentService, PlayableServiceReference(row)) ||
            dependency.coordinatorPin.Owner() != &engine.decisions ||
            !SameCanonicalDecision(dependency.coordinatorPin.Token(), descriptor.entry.coordinator) ||
            !MatchesNativeEntryDependency(engine, dependency, *native)) return false;
    }
    if (signalDeclarations != 1u || memberDeclarations != entryMemberCount) return false;
    *out = captured;
    return true;
}

bool IsPublishedIndependentQueueEntry(harken::Engine& engine,
    const harken::EnginePlayableServiceRow& native,
    const harken::FrontierEntryReceiptRef& entry) noexcept {
    const auto& owner = entry.owner;
    if (native.nativeEntryDependency != nullptr || !(native.frontierEntry == entry)) return false;
    if (!native.parentService.Valid())
        return owner.parent == 0 && owner.invocation == native.ownerInstance &&
            owner.invocationEpoch == native.ownerEpoch;
    auto* parent = engine.ResolvePlayableService(native.parentService);
    if (parent == nullptr || !parent->InvocationValid() ||
        !engine.playablePartitions.Published(parent->partition, parent->identity) ||
        parent->invocation != native.invocation || parent->invocationGeneration != native.invocationGeneration)
        return false;
    const auto* record = FindDirectScheduleAggregateChild(*parent, native.ownerInstance, native.ownerEpoch);
    const auto actual = engine.playableInstances.Classify(native.ownerInstance);
    const auto ancestor = engine.playableInstances.Classify(parent->ownerInstance);
    harken::PlayableInstanceHandle invocation = 0;
    std::uint64_t epoch = 0;
    return record != nullptr && record->lifecycleOwned && !record->pendingEntry &&
        !record->logicalComplete && !record->resourcesReleased &&
        harken::Engine::SameSelectionServiceReference(record->service, PlayableServiceReference(native)) &&
        actual.live && actual.scheduleEpoch == native.ownerEpoch && actual.parent == parent->ownerInstance &&
        ancestor.live && ancestor.scheduleEpoch == parent->ownerEpoch &&
        owner.parent == parent->ownerInstance && owner.parentEpoch == parent->ownerEpoch &&
        ResolveNativeEntryPublicIdentity(engine, native, &invocation, &epoch) &&
        owner.invocation == invocation && owner.invocationEpoch == epoch &&
        engine.playableInstances.Classify(invocation).live &&
        engine.playableInstances.Classify(invocation).scheduleEpoch == epoch;
}

bool CaptureNativeQueueInitialPublication(harken::Engine& engine,
    harken::EnginePlayableServiceRow& row, QueueSignalEntryPublication* out,
    bool* waitingOnSignal = nullptr) noexcept {
    if (out == nullptr || !row.queueMode || !row.queueInstance.Valid() || !row.InvocationValid() ||
        !row.frontierLifetimeEntry.Valid() || !row.frontierLifetimePin.Valid() ||
        row.frontierLifetimePin.Owner() != &engine.decisions ||
        !SameCanonicalDecision(row.frontierLifetimePin.Token(), row.frontierLifetimeEntry.coordinator) ||
        row.phase == harken::EnginePlayableStartPhase::Cancelling || row.pendingCancellationIntent != 0)
        return false;
    const auto* activation = engine.decisions.ResolveFrontierActivation(row.frontierLifetimeEntry.coordinator);
    if (activation == nullptr || activation->State() != harken::FrontierReceiptState::Pending) return false;
    const auto& descriptor = activation->Descriptor();
    const auto& owner = descriptor.entry.owner;
    const auto* native = engine.ResolvePlayableService({owner.serviceSlot, owner.serviceGeneration},
        owner.child, owner.childEpoch);
    auto* signalOwner = ResolveQueueSignalReceiptOwner(engine, descriptor.entry);
    const bool independentInitial = native != nullptr &&
        IsPublishedIndependentQueueEntry(engine, *native, descriptor.entry);
    harken::DecisionCommittedSnapshot coordinator{};
    harken::SchedulePageGroupView primary{};
    harken::QueueInstanceSnapshot queue{};
    if (!descriptor.Valid() || !(descriptor.entry == row.frontierLifetimeEntry) || native == nullptr ||
        (signalOwner == nullptr && !independentInitial && (!(native->frontierEntry == descriptor.entry) ||
         native->nativeEntryDependency == nullptr || !native->nativeEntryDependency->entryBound)) ||
        !engine.playablePartitions.Published(row.partition, row.identity) ||
        !engine.playablePartitions.Published(native->partition, native->identity) ||
        (native != &row && !IsPlayableServiceDescendant(engine, row, *native)) ||
        descriptor.primary.backing != harken::ScheduleGroupBacking::Page ||
        descriptor.primary.transportEpoch != engine.timelinePool.Epoch() ||
        descriptor.worldGeneration != row.Invocation().worldGeneration ||
        descriptor.order.executeFrame > row.startFrame ||
        (descriptor.initialVariables.Valid() && engine.variables.FrontierEntrySourcesStatus(descriptor) ==
            harken::VariableReadCutStatus::Failed) ||
        !engine.queueInstances.Capture(row.queueInstance, &queue) || queue.rootInstance != row.ownerInstance ||
        queue.world != descriptor.worldGeneration || queue.initialActivationSequence != 0 ||
        queue.failurePhase != harken::QueueFailurePhase::Healthy ||
        !engine.decisions.CaptureCommitted(descriptor.entry.coordinator, &coordinator) ||
        coordinator.commit != harken::DecisionCommitState::Committed ||
        coordinator.audioState != harken::AudioGroupState::Pending || coordinator.consumedSlices != 0 ||
        coordinator.ticket.sequence != descriptor.order.logicCommitSequence ||
        coordinator.participantCount != descriptor.expectedMemberCount ||
        coordinator.world != descriptor.worldGeneration || coordinator.transport != descriptor.primary.transportEpoch ||
        !engine.timelinePool.ResolveScheduleGroupSliceProducer(descriptor.primary, &primary) ||
        primary.frontier == nullptr || !primary.frontier->Valid() ||
        primary.frontier->role != harken::FrontierGroupRole::Coordinator ||
        !(primary.frontier->entry == descriptor.entry) || !(primary.frontier->primary == primary.identity) ||
        !(primary.frontier->operation.group == primary.identity) || !(primary.frontier->operation.owner == owner) ||
        primary.frontier->operation.order != descriptor.order ||
        !(primary.frontier->initialVariables == descriptor.initialVariables) ||
        primary.memberCount != 0 || primary.sourceControlCount != 0 || primary.lease == nullptr ||
        primary.lease->Capture().state != harken::AudioSliceState::Ready) return false;
    if (signalOwner != nullptr) {
        QueueSignalEntryPublication signal{};
        if (!CaptureQueueSignalEntryPublication(engine, *signalOwner, descriptor.entry, &signal) || signal.activation != activation) return false;
    } else if (!independentInitial) {
        const auto& dependency = *native->nativeEntryDependency;
        const auto* original = engine.decisions.ResolveFrontierActivation(dependency.entry.coordinator);
        harken::SchedulePageGroupView signal{};
        if (!MatchesNativeEntryDependency(engine, dependency, *native) ||
            dependency.coordinatorPin.Owner() != &engine.decisions ||
            !SameCanonicalDecision(dependency.coordinatorPin.Token(), dependency.entry.coordinator) ||
            !(primary.frontier->prerequisite == dependency.entry) ||
            !(primary.frontier->prerequisiteMember == dependency.member) ||
            original == nullptr || !(original->Descriptor().entry == dependency.entry) ||
            !(original->Descriptor().primary == dependency.primary) ||
            !(original->Descriptor().order < descriptor.order)) return false;
        if (dependency.appliedSignal != nullptr) {
            const bool proven = dependency.kind == harken::FrontierEntryPrerequisiteKind::SourceCohortChild
                ? engine.decisions.ProveAppliedSourceCohortPrerequisite(*dependency.appliedSignal,
                    *primary.frontier, engine.mixer.BlocksRendered())
                : engine.decisions.ProveAppliedSignalPrerequisite(*dependency.appliedSignal,
                    *primary.frontier, engine.mixer.BlocksRendered());
            if (!proven) return false;
        } else if (dependency.kind == harken::FrontierEntryPrerequisiteKind::SourceCohortChild) {
            harken::SchedulePageGroupView parent{};
            if (primary.frontier->appliedPrerequisite != nullptr ||
                !engine.timelinePool.ResolveScheduleGroupSliceProducer(dependency.primary, &parent) ||
                !engine.timelinePool.ResolveScheduleGroupSliceProducer(dependency.member, &signal) ||
                parent.frontier == nullptr || signal.frontier == nullptr ||
                !engine.decisions.ValidateSourceCohortPrerequisite(*primary.frontier, *parent.frontier, *signal.frontier))
                return false;
        } else if (primary.frontier->appliedPrerequisite != nullptr ||
            !engine.timelinePool.ResolveScheduleGroupSliceProducer(dependency.member, &signal) ||
            signal.frontier == nullptr || !signal.frontier->Valid() || !signal.frontier->queueSignal.Valid() ||
            signal.frontier->role != harken::FrontierGroupRole::EntryMember ||
            !(signal.frontier->entry == dependency.entry) || !(signal.frontier->primary == dependency.primary) ||
            !(signal.frontier->operation.group == dependency.member) ||
            !(signal.frontier->operation.order < descriptor.order)) return false;
        // A nested Queue can share the signal's page without a read of its own.
        // Its prerequisite must reach audio to enter SourceWait.
        if (waitingOnSignal && dependency.kind == harken::FrontierEntryPrerequisiteKind::QueueSignal &&
            dependency.appliedSignal == nullptr && !descriptor.initialVariables.Valid() &&
            !descriptor.initialMediaWaitAllowed && original->State() == harken::FrontierReceiptState::Pending &&
            original->Descriptor().order.executeFrame == descriptor.order.executeFrame &&
            original->Descriptor().initialVariables.Valid())
            *waitingOnSignal = engine.variables.FrontierEntrySourcesStatus(original->Descriptor()) ==
                harken::VariableReadCutStatus::Waiting;
    }
    if (independentInitial && (primary.frontier->prerequisite.Valid() ||
        primary.frontier->appliedPrerequisite != nullptr)) return false;
    QueueSignalEntryPublication captured{};
    auto& groups = engine.timelineGroupCaptureScratch;
    const auto groupCount = engine.timelinePool.CaptureLiveScheduleGroups(groups.data(), groups.size());
    if (groupCount > groups.size()) return false;
    for (std::size_t index = 0; index < groupCount; ++index) {
        const auto& group = groups[index];
        if (group.frontier == nullptr || group.frontier->role != harken::FrontierGroupRole::EntryMember ||
            !(group.frontier->entry == descriptor.entry) || !group.frontier->queueInitial.Valid() ||
            group.frontier->queueInitial.slot != row.queueInstance.slot ||
            group.frontier->queueInitial.generation != row.queueInstance.generation) continue;
        const auto& binding = *group.frontier;
        const auto& initial = binding.queueInitial;
        if (captured.activation != nullptr || !binding.Valid() || binding.queueSignal.Valid() ||
            binding.variableSide.Valid() || binding.queueConditional.Valid() || binding.transition.Valid() ||
            !(binding.primary == descriptor.primary) || !(binding.operation.group == group.identity) ||
            binding.operation.kind != harken::FrontierOperationKind::Entry ||
            binding.operation.owner.child != row.ownerInstance || binding.operation.owner.childEpoch != row.ownerEpoch ||
            binding.operation.owner.serviceSlot != row.identity.slot ||
            binding.operation.owner.serviceGeneration != row.identity.generation ||
            binding.operation.owner.invocation != owner.invocation || binding.operation.owner.invocationEpoch != owner.invocationEpoch ||
            binding.operation.world != descriptor.worldGeneration ||
            binding.operation.transport != descriptor.primary.transportEpoch ||
            binding.operation.order.executeFrame != descriptor.order.executeFrame ||
            initial.version != queue.logicMirror.version || initial.programSemanticFingerprint != queue.programSemanticFingerprint ||
            group.identity.backing != harken::ScheduleGroupBacking::Page || group.identity.sliceIndex != 0 ||
            group.lease != primary.lease || group.sourceControlCount != 0 ||
            (group.memberCount != 0 && group.members == nullptr) ||
            !engine.decisions.CaptureCommitted(group.identity.decision, &captured.decision) ||
            captured.decision.commit != harken::DecisionCommitState::Committed ||
            captured.decision.audioState != harken::AudioGroupState::Pending || captured.decision.consumedSlices != 0 ||
            captured.decision.world != descriptor.worldGeneration ||
            captured.decision.transport != descriptor.primary.transportEpoch ||
            !engine.decisions.HasExclusiveParticipant(group.identity.decision,
                {harken::DecisionParticipantKind::QueueInstance, initial.slot, initial.generation}) ||
            !engine.armGroups.Capture(captured.decision.armGroup, &captured.arms) ||
            !SameCanonicalDecision(captured.arms.parent, group.identity.decision) ||
            captured.arms.memberCount != group.memberCount || captured.arms.tombstonedCount != 0) return false;
        std::uint32_t declarations = 0;
        for (std::uint32_t participant = 0; participant < coordinator.participantCount; ++participant) {
            harken::DecisionParticipantRef declared{};
            if (!engine.decisions.CaptureCommittedParticipant(descriptor.entry.coordinator, participant, &declared)) return false;
            declarations += declared.kind == harken::DecisionParticipantKind::Subdecision &&
                declared.slot == group.identity.decision.slot && declared.generation == group.identity.decision.generation;
        }
        if (declarations != 1u) return false;
        captured.activation = activation;
        captured.group = group;
    }
    if (captured.activation == nullptr) return false;
    *out = captured;
    return true;
}

bool InspectQueueSignalEntryArms(harken::Engine& engine,
    const QueueSignalEntryPublication& entry, std::uint64_t observed,
    bool* ready, bool* published, bool* pendingPage, bool waitingOnSignal = false) noexcept {
    const auto& descriptor = entry.activation->Descriptor();
    const auto& group = entry.group;
    if (engine.config.blockFrames == 0 ||
        (entry.arms.state != harken::ArmGroupState::AwaitingAcks && entry.arms.state != harken::ArmGroupState::Ready)) return false;
    const auto quantum = descriptor.order.executeFrame / engine.config.blockFrames;
    const bool sourceWaiting = entry.activation->SourceWaitSequence(descriptor.entry, observed) != 0;
    *ready = true;
    *published = true;
    const bool ownSource = (descriptor.initialVariables.Valid() || descriptor.initialMediaWaitAllowed) &&
        engine.variables.FrontierEntrySourcesStatus(descriptor) != harken::VariableReadCutStatus::Failed;
    *pendingPage = (ownSource || waitingOnSignal) && (observed <= quantum || sourceWaiting);
    std::uint32_t acknowledged = 0;
    for (std::uint32_t index = 0; index < group.memberCount; ++index) {
        const auto token = group.members[index];
        const auto* arm = engine.timelineArms.Resolve(token);
        harken::TimelineArmObservation observedArm{};
        harken::ArmGroupMemberSnapshot member{};
        harken::EngineTimelineVoiceInstallIdentity source{};
        const auto render = (static_cast<std::uint64_t>(token.renderGeneration) << 32) | token.renderSlot;
        if (arm == nullptr || !engine.timelineArms.Observe(token, &observedArm) ||
            !engine.armGroups.CaptureMember(entry.decision.armGroup, static_cast<std::uint16_t>(index), &member) ||
            !harken::Engine::SameOriginalSingleArm(member.token, token) || member.tombstoned ||
            !SameCanonicalDecision(observedArm.parentGroup.decision, group.identity.decision) ||
            observedArm.memberIndex != index || arm->frontierAdmission != group.frontier ||
            arm->frontierAdmissionLease != group.lease || !arm->startBound ||
            arm->startFrame < descriptor.order.executeFrame || arm->originalSourceSubmission == nullptr ||
            arm->originalSourceEpisode == 0 || token.slot >= engine.initialFrontierArmPins.size() ||
            !engine.initialFrontierArmPins[token.slot].pin.Valid() ||
            !(engine.initialFrontierArmPins[token.slot].entry == descriptor.entry) ||
            !harken::Engine::SameOriginalSingleArm(engine.initialFrontierArmPins[token.slot].arm, token) ||
            !engine.CaptureTimelineVoiceInstallIdentity(render, &source) ||
            !harken::Engine::SameOriginalSingleArm(source.startArm, token) ||
            source.onsetFrame != arm->startFrame || !(source.target == arm->target) ||
            !source.releaseObserver.Valid() || engine.voices.ReleaseObserved(source.releaseObserver)) return false;
        const bool armPublished = observedArm.state == harken::ArmState::Published ||
            observedArm.state == harken::ArmState::AudioClaimed || observedArm.state == harken::ArmState::Started;
        if (member.acked != armPublished ||
            (!armPublished && observedArm.state != harken::ArmState::PendingApply &&
             observedArm.state != harken::ArmState::Armed)) return false;
        acknowledged += member.acked;
        *published = *published && armPublished;
        if (armPublished) continue;
        const bool timely = IsTimelyTimelineArmAck(observedArm.state, observedArm.armedCompletionSequence,
            observed, sourceWaiting ? observed : quantum);
        *ready = *ready && timely;
        if (observedArm.state == harken::ArmState::Armed && observedArm.armedCompletionSequence != 0 &&
            observedArm.armedCompletionSequence <= observed && !timely) return false;
        const auto use = engine.voices.TimelineVariableSourceRead(token.renderSlot, token.renderGeneration);
        if (use.Valid() && engine.variables.TimelineReadUseSourcesStatus(use, render) ==
                harken::VariableReadCutStatus::Failed) return false;
        const bool originalMedia = (descriptor.initialMediaWaitAllowed || waitingOnSignal) &&
            arm->startFrame == descriptor.order.executeFrame &&
            engine.originalSourceSubmissions.Find(token) == arm->originalSourceSubmission &&
            engine.originalSourceSubmissions.OriginalVoiceStillCurrent(token);
        *pendingPage = *pendingPage && (originalMedia || (use.Valid() &&
            engine.variables.PendingTimelineReadUseMatchesArm(use, render, token)));
    }
    if (acknowledged != entry.arms.ackedCount ||
        (entry.arms.state == harken::ArmGroupState::Ready) != *published ||
        (acknowledged != 0 && acknowledged != group.memberCount)) return false;
    return true;
}

void ServiceCapturedQueueEntryArms(harken::Engine& engine,
    const QueueSignalEntryPublication& entry, std::uint64_t observed) noexcept {
    const auto& descriptor = entry.activation->Descriptor();
    auto* activation = engine.decisions.ResolveFrontierActivation(descriptor.entry.coordinator);
    if (activation != entry.activation || activation->State() != harken::FrontierReceiptState::Pending) return;
    const auto cancel = [&](harken::AudioSliceInvalidateReason reason) {
        if (activation->State() == harken::FrontierReceiptState::Pending)
            (void)activation->Cancel(descriptor.entry, reason);
    };
    bool ready = false, published = false, pendingPage = false;
    if (!InspectQueueSignalEntryArms(engine, entry, observed, &ready, &published, &pendingPage)) {
        cancel(harken::AudioSliceInvalidateReason::Cancel);
        return;
    }
    if (published) return;
    const bool sourceWaiting = activation->SourceWaitSequence(descriptor.entry, observed) != 0;
    if (!sourceWaiting && observed > descriptor.order.executeFrame / engine.config.blockFrames) {
        cancel(harken::AudioSliceInvalidateReason::Deadline);
        return;
    }
    if (!ready) return;
    // The actual group owner validates all original Sources before publishing any.
    for (std::uint32_t index = 0; index < entry.group.memberCount; ++index) {
        harken::TimelineArmObservation arm{};
        if (!engine.timelineArms.Observe(entry.group.members[index], &arm) ||
            !IsTimelyTimelineArmAck(arm.state, arm.armedCompletionSequence, observed,
                sourceWaiting ? observed : descriptor.order.executeFrame / engine.config.blockFrames) ||
            !engine.armGroups.Acknowledge(entry.decision.armGroup, entry.group.members[index], arm.armedCompletionSequence)) {
            cancel(harken::AudioSliceInvalidateReason::Cancel);
            return;
        }
    }
    for (std::uint32_t index = 0; index < entry.group.memberCount; ++index) {
        if (!engine.timelineArms.Publish(entry.group.members[index])) {
            cancel(harken::AudioSliceInvalidateReason::Cancel);
            return;
        }
    }
}

void ServiceQueueSignalEntryArms(harken::Engine& engine,
    harken::EnginePlayableServiceRow& row, const harken::FrontierEntryReceiptRef& receipt, std::uint64_t observed) noexcept {
    auto* activation = engine.decisions.ResolveFrontierActivation(receipt.coordinator);
    if (activation == nullptr || activation->State() != harken::FrontierReceiptState::Pending) return;
    const auto& original = activation->Descriptor();
    if (original.Valid() && original.entry == receipt && original.expectedMemberCount == 0u) return;
    QueueSignalEntryPublication entry{};
    if (!CaptureQueueSignalEntryPublication(engine, row, receipt, &entry)) {
        // Capture requires Pending throughout. Audio may have taken ownership
        // during the scan, in which case invalidating its page would drop the entry.
        if (activation->State() == harken::FrontierReceiptState::Pending)
            (void)activation->Cancel(receipt, harken::AudioSliceInvalidateReason::Cancel);
        return;
    }
    ServiceCapturedQueueEntryArms(engine, entry, observed);
}

void ServiceNativeQueueInitialArms(harken::Engine& engine,
    harken::EnginePlayableServiceRow& row, std::uint64_t observed) noexcept {
    if (!row.queueMode || !row.frontierLifetimeEntry.Valid() || row.pendingCancellationIntent != 0 ||
        row.queueAbortRequested || row.phase == harken::EnginePlayableStartPhase::Cancelling) return;
    // A conditional successor retains the original admission for its own
    // future transitions. Only members of that admission may publish or cancel it.
    if (row.QueuePayload().inheritedTransitionLifetime) return;
    auto* activation = engine.decisions.ResolveFrontierActivation(row.frontierLifetimeEntry.coordinator);
    if (activation == nullptr || activation->State() != harken::FrontierReceiptState::Pending ||
        activation->Descriptor().primary.backing != harken::ScheduleGroupBacking::Page) return;
    QueueSignalEntryPublication entry{};
    if (!CaptureNativeQueueInitialPublication(engine, row, &entry)) {
        // Capture requires Pending throughout. Audio may have taken ownership
        // during the scan, in which case invalidating its page would drop the entry.
        if (activation->State() == harken::FrontierReceiptState::Pending)
            (void)activation->Cancel(row.frontierLifetimeEntry, harken::AudioSliceInvalidateReason::Cancel);
        return;
    }
    ServiceCapturedQueueEntryArms(engine, entry, observed);
}

bool QueueSignalArmMayPublishPending(harken::Engine& engine,
    harken::TimelineArmToken token, std::uint64_t observed) noexcept {
    const auto* arm = engine.timelineArms.Resolve(token);
    const auto* binding = arm != nullptr ? arm->frontierAdmission : nullptr;
    if (binding == nullptr || (!binding->queueSignal.Valid() && !binding->queueInitial.Valid())) return false;
    const auto& owner = binding->operation.owner;
    auto* row = engine.ResolvePlayableService({owner.serviceSlot, owner.serviceGeneration}, owner.child, owner.childEpoch);
    QueueSignalEntryPublication entry{};
    bool ready = false, published = false, pendingPage = false;
    bool waitingOnSignal = false;
    return row != nullptr && (binding->queueSignal.Valid()
            ? CaptureQueueSignalEntryPublication(engine, *row, binding->entry, &entry)
            : CaptureNativeQueueInitialPublication(engine, *row, &entry, &waitingOnSignal)) &&
        entry.group.frontier == binding && arm->memberIndex < entry.group.memberCount &&
        harken::Engine::SameOriginalSingleArm(entry.group.members[arm->memberIndex], token) &&
        InspectQueueSignalEntryArms(engine, entry, observed, &ready, &published, &pendingPage, waitingOnSignal) && pendingPage;
}

bool IsNativeInitialQueueMember(const harken::Engine& engine,
    const harken::EnginePlayableServiceRow& row, harken::TimelineArmToken token,
    const harken::TimelineArmObservation& observed) noexcept {
    const auto* arm = engine.timelineArms.Resolve(token);
    const auto* binding = arm == nullptr ? nullptr : arm->frontierAdmission;
    return row.queueMode && row.frontierLifetimeEntry.Valid() && binding != nullptr &&
        binding->role == harken::FrontierGroupRole::EntryMember && binding->queueInitial.Valid() &&
        binding->queueInitial.slot == row.queueInstance.slot &&
        binding->queueInitial.generation == row.queueInstance.generation &&
        binding->entry == row.frontierLifetimeEntry &&
        SameCanonicalDecision(binding->operation.group.decision, observed.parentGroup.decision);
}

static bool ReconcileCurrentFrontier(harken::Engine& engine, harken::EnginePlayableServiceRow& row,
    std::uint64_t completedAudioSequence, bool cancel) noexcept {
    const bool cancellationRequested = cancel ||
        row.phase == harken::EnginePlayableStartPhase::Cancelling;
    if (row.privateImmediateEntry.Valid() && !row.privateImmediateEntry.commonPinsRetired)
        return false;
    if (!row.frontierEntry.Valid()) return ReleaseUnusedNativeEntrySeed(row, completedAudioSequence);
    if (row.publishedDeferredStoppingGeneration != 0) {
        const auto slot = row.publishedDeferredStoppingSlot;
        if (!engine.actionPlayScratch.IsConstructed(slot)) return false;
        const auto& scratch = engine.actionPlayScratch[slot];
        const auto& owner = scratch.storage.deferredContainerOwner;
        if (scratch.storage.phase != harken::EngineFrontierAttemptPhase::PublishedStopping ||
            scratch.storage.generation != row.publishedDeferredStoppingGeneration ||
            !owner.active || owner.attemptGeneration != scratch.storage.generation ||
            owner.service != row.identity ||
            owner.partition.slot != row.partition.slot ||
            owner.partition.generation != row.partition.generation ||
            owner.invocationGeneration != row.invocationGeneration ||
            !(owner.stoppingEntry == row.frontierEntry)) {
            engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
        }
        return false;
    }
    auto* activation = engine.decisions.ResolveFrontierActivation(row.frontierEntry.coordinator);
    if (activation == nullptr || !(activation->Descriptor().entry == row.frontierEntry)) {
engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
        return false;
    }
    if (cancel) (void)activation->Cancel(row.frontierEntry, harken::AudioSliceInvalidateReason::Cancel);
    else if (row.queueMode && row.scheduleTerminalChild != nullptr && row.frontierAcceptedSignal.Valid())
        ServiceQueueSignalEntryArms(engine, row, row.frontierEntry, completedAudioSequence);
    harken::FrontierActivationReceipt receipt{};
    const auto read = activation->Read(row.frontierEntry, completedAudioSequence, &receipt);
    if (read == harken::FrontierReceiptRead::InFlight) return false;
    if (read != harken::FrontierReceiptRead::Ready) {
engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
        return false;
    }
    // Cancellation can borrow this coordinator or a member's shared lease.
    // Settle those readers before reconciliation retires their completion evidence.
    for (std::uint32_t cursor = 0;
         auto* borrower = engine.NextOccupiedPlayableService(&cursor);) {
        if (!borrower->variableControlDeferredCancellation) continue;
        const auto identity = borrower->variableControlDeferredCancellationSlice;
        bool belongs = identity.decision.slot == row.frontierEntry.coordinator.slot &&
            identity.decision.generation == row.frontierEntry.coordinator.generation;
        if (!belongs) {
            harken::SchedulePageGroupView group{};
            belongs = engine.timelinePool.ResolveScheduleGroupSliceProducer(identity, &group) &&
                group.identity == identity && group.frontier != nullptr &&
                group.frontier->entry == row.frontierEntry;
        }
        if (belongs && !CompleteDeferredPlayableCancellation(
                engine, *borrower, completedAudioSequence)) return false;
    }
    const bool ownsInitialSides = row.variableControlIndependentFrontier || row.frontierAcceptedSignal.Valid() ||
        (row.frontierEntry.owner.child == row.ownerInstance &&
         row.frontierEntry.owner.childEpoch == row.ownerEpoch && row.frontierEntry.owner.parent == 0);
    if (row.frontierAcceptedSignal.Valid()) {
        const auto outcome = receipt.outcome == harken::FrontierReceiptOutcome::Applied
            ? harken::QueueSignalOutcomeV1::Applied : harken::QueueSignalOutcomeV1::DefinitivelyNotApplied;
        // Retain the first applied signal entry before settling it, so a failed
        // pin acquisition leaves the original signal available for retry.
        if (receipt.outcome == harken::FrontierReceiptOutcome::Applied && !row.frontierLifetimePin.Valid()) {
            if (!engine.decisions.AcquireFuturePin(row.frontierEntry.coordinator, &row.frontierLifetimePin)) return false;
            row.frontierLifetimeEntry = row.frontierEntry;
        }
        if (!engine.queueInstances.SettleSignalAdvance(row.frontierAcceptedSignal, outcome)) {
engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
            return false;
        }
        if (auto* target = PendingQueueSignalChild(row, row.frontierEntry);
            target && receipt.outcome == harken::FrontierReceiptOutcome::Applied && !cancellationRequested) {
            harken::ContainerPlaybackRow playback{};
            auto* service = engine.ResolvePlayableService(target->service);
            if (!row.scheduleTerminalChild || !service ||
                !engine.containerPlayback.Capture(row.ownerInstance, &playback) ||
                (playback.phase == harken::ContainerPlaybackPhase::WaitingForChild &&
                    !engine.containerPlayback.BeginWaitingForNextFrontier(row.ownerInstance)) ||
                !harken::PlayableTreeExecutor::ServiceActiveChild(engine.playableInstances, engine.containerPlayback,
                    row.ownerInstance, target->service.owner)) {
                engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
                return false;
            }
            auto& payload = row.QueuePayload();
            row.scheduleTerminalChild->queueRetiringOccurrence = payload.queueCurrentOccurrence;
            payload.queueCurrentOccurrence = {};
            payload.queueCurrentCompositeOwner = {};
            std::swap(*row.scheduleTerminalChild, *target);
            row.frontierChildService = row.scheduleTerminalChild->service;
            row.activeLeafInstance = row.frontierChildService.owner;
            row.startFrame = row.frontierAcceptedSignal.order.executeFrame;
            row.ticket = row.frontierAcceptedSignal.order.sequence;
            row.queueNaturalEnd = !row.QueueFiling().queueSuccessorSignalOnlyNoOverlap;
            row.queueSignalOnlyNoOverlap = !row.queueNaturalEnd;
        }
#if HARKEN_ENGINE_DEV
        if (receipt.outcome == harken::FrontierReceiptOutcome::Applied) {
            // The receipt owner retains values even when the resource moved to a child service.
            auto& selection = row.QueueFiling().queueMonitorSelection;
            PublishMonitorSelection(engine, selection, selection.arm,
                selection.observation.RenderActivation(), selection.observation.Cause());
        }
#endif
        row.QueueFiling().queueMonitorSelection = {};
        row.frontierAcceptedSignal = {};
        if (receipt.outcome == harken::FrontierReceiptOutcome::DefinitivelyNotApplied) {
            (void)AbortTimelineArm(engine, row.arm);
            if (!cancellationRequested) {
                row.controlLifecycle = harken::PlayableControlLifecycle::FailingSourceActive;
                row.controlReason = receipt.reason == harken::FrontierReceiptReason::Deadline
                    ? harken::PlayableControlReason::Deadline : harken::PlayableControlReason::StartRefused;
                row.phase = harken::EnginePlayableStartPhase::Cancelling;
            }
            row.pendingFutureCount = 0;
        }
    }
    if (ownsInitialSides) {
        if (receipt.outcome == harken::FrontierReceiptOutcome::Applied) {
            const auto& owner = row.frontierEntry.owner;
            const auto* entryRoot = engine.ResolvePlayableService({owner.serviceSlot, owner.serviceGeneration},
                owner.child, owner.childEpoch);
            for (auto& service : engine.playableServices) {
                if ((!service.variableControlIndependentFrontier && !service.hasZeroWorkCompletion) || service.scheduleLeafCount != 0 ||
                    service.controlLifecycle != harken::PlayableControlLifecycle::Preparing ||
                    (&service != &row && &service != entryRoot && !(service.frontierLifetimeEntry == row.frontierEntry) &&
                     !(row.variableControlIndependentFrontier && IsPlayableServiceDescendant(engine, service, row)))) continue;
                service.lastAppliedBlockSequence = receipt.audioSequence;
                service.phase = harken::EnginePlayableStartPhase::Started;
                service.controlLifecycle = harken::PlayableControlLifecycle::Active;
            }
        }
        if (cancel || receipt.outcome == harken::FrontierReceiptOutcome::DefinitivelyNotApplied) {
            auto& groups = engine.timelineGroupCaptureScratch;
            const auto count = engine.timelinePool.CaptureLiveScheduleGroups(groups.data(), groups.size());
            if (count > groups.size()) return false;
            for (std::size_t index = 0; index < count; ++index) {
                const auto& group = groups[index];
                if (group.frontier == nullptr || group.frontier->role != harken::FrontierGroupRole::EntryMember ||
                    !(group.frontier->entry == row.frontierEntry)) continue;
                for (std::uint32_t member = 0; member < group.memberCount; ++member)
                    RequestPlayableArmCancellation(engine, group.members[member]);
                if (receipt.outcome == harken::FrontierReceiptOutcome::DefinitivelyNotApplied)
                    (void)engine.decisions.Invalidate(group.identity.decision);
            }
        }
        if (!ReleaseInitialFrontierBindings(engine, row.frontierEntry, completedAudioSequence)) return false;
        if ((row.variableControlIndependentFrontier || row.queueMode) &&
            receipt.outcome == harken::FrontierReceiptOutcome::DefinitivelyNotApplied &&
            !cancellationRequested) {
            row.phase = harken::EnginePlayableStartPhase::Cancelling;
            row.controlLifecycle = harken::PlayableControlLifecycle::FailingSourceActive;
            row.controlReason = row.pendingCancellationIntent == 1u
                ? harken::PlayableControlReason::StopRequested
                : harken::PlayableControlReason::StartRefused;
        }
    }
    if (!ownsInitialSides &&
        !ReleaseInitialFrontierBindings(engine, row.frontierEntry,
            completedAudioSequence)) return false;
    if (!row.frontierArmPin.Release(completedAudioSequence)) return false;
    if (engine.timelinePool.HasFrontierOwnerOperations(row.frontierEntry.owner, row.frontierEntry.coordinator) &&
        !engine.timelinePool.DetachScheduleGroupFrontier(activation->Descriptor().primary, completedAudioSequence))
        return false;
    if (!engine.decisions.ReconcileFrontierActivation(row.frontierEntry.coordinator,
            row.frontierEntry, completedAudioSequence, &receipt) ||
        !engine.armGroups.BeginRetire(row.frontierCoordinatorGroup) ||
        !TransferDecisionRetirement(engine, row.frontierEntry.coordinator, false, row.frontierCoordinatorGroup))
        return false;
    row.frontierEntry = {};
    row.frontierCoordinatorGroup = {};
    if (row.nativeEntryDependency != nullptr) row.nativeEntryDependency->entryBound = false;
    return ReleaseUnusedNativeEntrySeed(row, completedAudioSequence);
}

bool ReconcileQueueFrontier(harken::Engine& engine, harken::EnginePlayableServiceRow& row,
    std::uint64_t completedAudioSequence, bool cancel) noexcept {
    if (!row.queueMode || !row.HasFeatureArrays() || row.QueuePayload().stagedSignals.empty())
        return ReconcileCurrentFrontier(engine, row, completedAudioSequence, cancel);

    // Acknowledgements can overlap. Start arms are independent, but queue
    // state and the active child must advance in the original entry order.
    auto& signals = row.QueuePayload().stagedSignals;
    for (const auto& signal : signals) {
        if (cancel || row.phase == harken::EnginePlayableStartPhase::Cancelling) {
            if (auto* activation = engine.decisions.ResolveFrontierActivation(signal.entry.coordinator))
                (void)activation->Cancel(signal.entry, harken::AudioSliceInvalidateReason::Cancel);
        } else ServiceQueueSignalEntryArms(engine, row, signal.entry, completedAudioSequence);
    }
    while (!signals.empty()) {
        if (row.frontierEntry.Valid()) {
            (void)ReconcileCurrentFrontier(engine, row, completedAudioSequence, cancel);
            if (row.frontierEntry.Valid()) return false;
        }
        const auto& signal = signals.front();
        row.frontierEntry = signal.entry;
        row.frontierCoordinatorGroup = signal.coordinatorGroup;
        row.frontierAcceptedSignal = signal.accepted;
        row.QueueNextState() = signal.next;
        row.QueueFiling().queueSuccessorSignalOnlyNoOverlap = signal.hasSuccessor;
        signals.erase(signals.begin());
        cancel = cancel || row.phase == harken::EnginePlayableStartPhase::Cancelling;
    }
    return ReconcileCurrentFrontier(engine, row, completedAudioSequence, cancel);
}

bool TransferActiveQueueArrival(
    harken::Engine& engine, harken::EnginePlayableServiceRow& row) noexcept {
    if (!row.HasFeatureArrays()) return false;
    const auto decision = row.queueArrivalDecision;
    if (SameCanonicalDecision(row.QueuePayload().canonicalInitialQueueDecision, decision) &&
        row.QueuePayload().privateInitialQueueCurrent != nullptr) return false;
    auto* const bank = row.QueuePayload().queueCurrentProgramBank;
    if (!decision.Valid() || decision.slot >= engine.decisionRetirements.size() ||
        row.queueArrivalDecisionCancelled || row.queueArrivalCleanupStarted ||
        row.queueArrivalUsesSuccessorStorage || row.QueuePayload().queueAbortedSuccessorOccurrence.generation != 0 ||
        row.QueuePayload().queueArrivalScheduleLeafCount != 1 || !row.QueuePayload().queueArrivalArm.Valid() ||
        row.controlLifecycle != harken::PlayableControlLifecycle::Active ||
        bank == nullptr || !bank->occupied || !bank->published ||
        !engine.decisions.Contains(decision)) return false;
    harken::DecisionCommittedSnapshot committed{};
    harken::ArmGroupSnapshot group{};
    if (!engine.decisions.CaptureCommitted(decision, &committed) ||
        committed.commit != harken::DecisionCommitState::Committed ||
        committed.audioState != harken::AudioGroupState::Admitted ||
        committed.sliceCount == 0 || committed.consumedSlices != committed.sliceCount ||
        committed.lastAudioSequence == 0 ||
        engine.mixer.BlocksRendered() < committed.lastAudioSequence ||
        committed.armGroup.slot != row.QueuePayload().queueArrivalArmGroup.slot ||
        committed.armGroup.generation != row.QueuePayload().queueArrivalArmGroup.generation ||
        !engine.armGroups.Capture(row.QueuePayload().queueArrivalArmGroup, &group) ||
        group.parent.slot != decision.slot || group.parent.generation != decision.generation ||
        group.memberCount != row.QueuePayload().queueArrivalTransitionGroupArmCount ||
        group.memberCount > 2u * harken::kMaxKnownScheduleLeaves ||
        group.memberCount == 0 || group.ackedCount != group.memberCount) return false;
    const bool bankOwnsGroup = std::any_of(bank->groups.begin(), bank->groups.end(),
        [&](harken::ArmGroupToken candidate) {
            return candidate.slot == row.QueuePayload().queueArrivalArmGroup.slot &&
                candidate.generation == row.QueuePayload().queueArrivalArmGroup.generation;
        });
    if (!bankOwnsGroup) return false;
    const bool canonical = SameCanonicalDecision(row.QueuePayload().canonicalInitialQueueDecision, decision);
    if (canonical) {
        const auto& request = row.CanonicalInitialQueueRequest();
        harken::TransitionInstanceSnapshot transition{};
        if (!row.InvocationValid() || request.sliceCount != 2 || committed.sliceCount != 2 ||
            request.world != row.Invocation().worldGeneration ||
            request.expectedContinuationGeneration != row.invocationGeneration ||
            committed.world != request.world || committed.transport != request.transport ||
            committed.ticket.sequence != request.ticket.sequence ||
            committed.continuationGeneration != request.expectedContinuationGeneration ||
            request.transitionGate.slot != row.QueuePayload().queueArrivalTransition.slot ||
            request.transitionGate.generation != row.QueuePayload().queueArrivalTransition.generation ||
            committed.transitionGate.slot != row.QueuePayload().queueArrivalTransition.slot ||
            committed.transitionGate.generation != row.QueuePayload().queueArrivalTransition.generation ||
            bank->transition.slot != row.QueuePayload().queueArrivalTransition.slot ||
            bank->transition.generation != row.QueuePayload().queueArrivalTransition.generation ||
            row.QueuePayload().queueArrivalTransitionGroupArmCount != 2 || row.QueuePayload().queueArrivalSourceControlArmCount != 1 ||
            !engine.transitionInstances.Capture(row.QueuePayload().queueArrivalTransition, &transition)) return false;
        for (std::uint16_t index = 0; index < group.memberCount; ++index) {
            harken::ArmGroupMemberSnapshot member{};
            const auto expected = index == 0 ? row.QueuePayload().queueArrivalSourceArm : row.QueuePayload().queueArrivalArm;
            if (!engine.armGroups.CaptureMember(row.QueuePayload().queueArrivalArmGroup, index, &member) ||
                member.token.slot != expected.slot || member.token.generation != expected.generation ||
                member.token.renderSlot != expected.renderSlot ||
                member.token.renderGeneration != expected.renderGeneration) return false;
        }
    }
    const auto root = row.Invocation().variableControlOuterRootInstance != 0
        ? row.Invocation().variableControlOuterRootInstance : row.rootInstance;
    const auto owner = engine.playableInstances.Classify(root);
    if (!owner.live || owner.scheduleEpoch == 0) return false;
    auto& record = engine.decisionRetirements[decision.slot];
    if (record.decision.Valid()) {
        if (record.phase != harken::EngineDecisionOwnershipPhase::ActiveArrival ||
            record.decision.slot != decision.slot || record.decision.generation != decision.generation ||
            record.rootInstance != root || record.rootScheduleEpoch != owner.scheduleEpoch ||
            record.group.slot != row.QueuePayload().queueArrivalArmGroup.slot ||
            record.group.generation != row.QueuePayload().queueArrivalArmGroup.generation ||
            record.transition.slot != row.QueuePayload().queueArrivalTransition.slot ||
            record.transition.generation != row.QueuePayload().queueArrivalTransition.generation ||
            record.programBank != bank || record.cancelled ||
            record.canonicalQueue != SameCanonicalDecision(row.QueuePayload().canonicalInitialQueueDecision, decision)) return false;
    } else {
        for (std::uint16_t index = 0; index < group.memberCount; ++index) {
            harken::ArmGroupMemberSnapshot member{};
            if (!engine.armGroups.CaptureMember(row.QueuePayload().queueArrivalArmGroup, index, &member)) return false;
            harken::TimelineArmObservation arm{};
            if (!member.tombstoned && !engine.timelineArms.Observe(member.token, &arm)) return false;
        }
        if (group.state != harken::ArmGroupState::Retiring &&
            !engine.armGroups.BeginRetire(row.QueuePayload().queueArrivalArmGroup)) return false;
        record.decision = decision;
        record.group = row.QueuePayload().queueArrivalArmGroup;
        record.transition = row.QueuePayload().queueArrivalTransition;
        record.rootInstance = root;
        record.rootScheduleEpoch = owner.scheduleEpoch;
        record.programBank = bank;
        record.canonicalQueue = SameCanonicalDecision(row.QueuePayload().canonicalInitialQueueDecision, decision);
        record.phase = harken::EngineDecisionOwnershipPhase::ActiveArrival;
    }
    if (SameCanonicalDecision(row.QueuePayload().canonicalInitialQueueDecision, decision)) {
        if (SameCanonicalDecision(row.initialQueueEntryDecision, decision)) row.initialQueueEntryDecision = {};
        if (SameCanonicalDecision(row.QueueFiling().queueDecision, decision)) row.QueueFiling().queueDecision = {};
        row.QueuePayload().canonicalInitialQueueDecision = {};
    }
    ClearQueueArrivalReferences(row);
    return true;
}

void ServiceDecisionRetirements(harken::Engine& engine, std::uint64_t observed) noexcept {
    for (std::uint32_t slot = 0, count = engine.decisions.ConstructedRowCount();
         slot < count; ++slot) {
        (void)ServiceDecisionRetirement(engine, engine.decisionRetirements[slot], observed);
    }
}

bool OwnsTransferredQueueArrival(
    const harken::EngineDecisionRetirement& record,
    const harken::EnginePlayableServiceRow& row) noexcept {
    return record.decision.Valid() &&
        record.phase == harken::EngineDecisionOwnershipPhase::ActiveArrival &&
        (record.rootInstance == row.rootInstance ||
         record.rootInstance == row.Invocation().variableControlOuterRootInstance);
}

bool CancelTransferredQueueArrivals(
    harken::Engine& engine, const harken::EnginePlayableServiceRow& row,
    bool preflightOnly) noexcept {
    for (auto& record : engine.decisionRetirements) {
        if (!OwnsTransferredQueueArrival(record, row)) continue;
        harken::ArmGroupSnapshot group{};
        if (!engine.decisions.Contains(record.decision) ||
            !engine.armGroups.Capture(record.group, &group) ||
            group.parent.slot != record.decision.slot ||
            group.parent.generation != record.decision.generation) return false;
        for (std::uint16_t index = 0; index < group.memberCount; ++index) {
            harken::ArmGroupMemberSnapshot member{};
            if (!engine.armGroups.CaptureMember(record.group, index, &member)) return false;
            if (member.tombstoned) continue;
            harken::TimelineArmObservation arm{};
            if (!engine.timelineArms.Observe(member.token, &arm)) return false;
            // Started voices leave through the caller's Stop command and real
            // release fence. Applied control arms use their existing handshake.
            if (arm.state == harken::ArmState::Started ||
                arm.state == harken::ArmState::Tombstoned) continue;
            if (arm.state != harken::ArmState::PendingApply &&
                arm.state != harken::ArmState::Armed &&
                arm.state != harken::ArmState::Published &&
                arm.state != harken::ArmState::CancelRequested &&
                arm.state != harken::ArmState::AudioClaimed) return false;
#if defined(HARKEN_TEST_CORE_INJECTION)
            if (!preflightOnly && engine.queueArrivalCancelObservationHookForTest != nullptr)
                engine.queueArrivalCancelObservationHookForTest(engine, member.token);
#endif
            if (!preflightOnly && !AbortTimelineArm(engine, member.token) &&
                !engine.timelineArms.RequestCancelAppliedAudioSlice(member.token)) {
                harken::TimelineArmObservation advanced{};
                if (!engine.timelineArms.Observe(member.token, &advanced) ||
                    (advanced.state != harken::ArmState::Started &&
                     advanced.state != harken::ArmState::Tombstoned)) return false;
            }
        }
        if (!preflightOnly) (void)engine.decisions.Invalidate(record.decision);
    }
    return true;
}

bool ReclaimCompletedDecisionGroup(
    harken::Engine& engine, harken::ArmGroupToken& group, std::uint64_t observed) noexcept {
    if (!group.Valid()) return true;
    harken::ArmGroupSnapshot snapshot{};
    if (engine.armGroups.Capture(group, &snapshot) &&
        !engine.armGroups.Reclaim(group, observed)) return false;
    group = {};
    return true;
}

bool TransferCanonicalQueueRetirement(harken::Engine& engine,
    harken::EnginePlayableServiceRow& row, harken::DecisionToken decision,
    harken::ArmGroupToken group) noexcept {
    if (row.QueuePayload().privateInitialQueueCurrent != nullptr || !decision.Valid() || !group.Valid() ||
        !SameCanonicalDecision(row.QueuePayload().canonicalInitialQueueDecision, decision) ||
        decision.slot >= engine.decisionRetirements.size()) return false;
    const bool arrival = SameCanonicalDecision(row.queueArrivalDecision, decision);
    const auto transition = arrival ? row.QueuePayload().queueArrivalTransition : row.QueueFiling().queueTransition;
    harken::EngineQueueProgramBank* bank = nullptr;
    for (auto* candidate : {row.QueuePayload().queueCurrentProgramBank, row.QueueFiling().queueSuccessorProgramBank}) {
        if (candidate == nullptr || !candidate->occupied ||
            candidate->transition.slot != transition.slot || candidate->transition.generation != transition.generation ||
            !std::any_of(candidate->groups.begin(), candidate->groups.end(), [&](auto owned) noexcept {
                return owned.slot == group.slot && owned.generation == group.generation;
            })) continue;
        if (bank != nullptr && bank != candidate) return false;
        bank = candidate;
    }
    if (bank == nullptr) return false;
    const auto retirePending = [&]() noexcept {
        harken::QueueInstanceSnapshot queue{};
        if (!row.queueInstance.Valid() || !engine.queueInstances.Capture(row.queueInstance, &queue) ||
            queue.rootInstance != row.ownerInstance || queue.world != row.CanonicalInitialQueueRequest().world) return false;
        if (arrival) {
            if (SameCanonicalDecision(row.QueueFiling().queueDecision, decision)) return false;
            if (queue.pendingVersion == 0) return !row.QueueFiling().queueConditional.Valid();
            // Arrival retirement has no rights over the independent current.
            return row.QueueFiling().queueDecision.Valid() && row.QueueFiling().queueConditional.Valid() &&
                row.QueueFiling().queueConditional.version == queue.pendingVersion &&
                engine.queueInstances.ProvePendingConditionalIdentity(row.queueInstance,
                    row.QueueFiling().queueConditional, row.QueueFiling().queueDecision);
        }
        if (!SameCanonicalDecision(row.QueueFiling().queueDecision, decision)) return false;
        if (queue.pendingVersion != 0) {
            if (!row.QueueFiling().queueConditional.Valid() || row.QueueFiling().queueConditional.version != queue.pendingVersion ||
                !engine.queueInstances.RetireConditionalForAbort(row.queueInstance, row.QueueFiling().queueConditional, decision)) return false;
        }
        row.QueueFiling().queueConditional = {};
        return true;
    };
    const auto& existing = engine.decisionRetirements[decision.slot];
    if (existing.decision.Valid()) {
        if (!existing.canonicalQueue || existing.phase != harken::EngineDecisionOwnershipPhase::Retiring ||
            !SameCanonicalDecision(existing.decision, decision) ||
            existing.group.slot != group.slot || existing.group.generation != group.generation ||
            existing.transition.slot != transition.slot || existing.transition.generation != transition.generation ||
            existing.programBank != bank) return false;
        if (!retirePending()) return false;
    } else {
        harken::DecisionCommittedSnapshot committed{};
        harken::ArmGroupSnapshot arms{};
        harken::TransitionInstanceSnapshot gate{};
        const auto& request = row.CanonicalInitialQueueRequest();
        const bool actualCommitted = engine.decisions.CaptureCommitted(decision, &committed);
        const bool actualCancellation = engine.decisions.MatchesOpenReservation(decision, request) ||
            engine.decisions.MatchesCancelledReservation(decision, request);
        if (request.sliceCount != 2 || !row.InvocationValid() ||
            request.world != row.Invocation().worldGeneration ||
            request.expectedContinuationGeneration != row.invocationGeneration ||
            request.transitionGate.slot != transition.slot || request.transitionGate.generation != transition.generation ||
            (!actualCommitted && !actualCancellation) ||
            (actualCommitted && (committed.sliceCount != 2 || committed.world != request.world ||
                committed.transport != request.transport || committed.ticket.sequence != request.ticket.sequence ||
                committed.continuationGeneration != request.expectedContinuationGeneration ||
                committed.transitionGate.slot != transition.slot || committed.transitionGate.generation != transition.generation ||
                committed.armGroup.slot != group.slot || committed.armGroup.generation != group.generation)) ||
            !engine.armGroups.Capture(group, &arms) || !SameCanonicalDecision(arms.parent, decision) ||
            arms.state != harken::ArmGroupState::Retiring || arms.memberCount != arms.tombstonedCount ||
            arms.maxTombstoneSequence == 0 || committed.lastAudioSequence > engine.mixer.BlocksRendered() ||
            !engine.transitionInstances.Capture(transition, &gate) || bank == nullptr || !bank->occupied ||
            bank->transition.slot != transition.slot || bank->transition.generation != transition.generation)
            return false;
        const auto memberCount = arrival ? row.QueuePayload().queueArrivalTransitionGroupArmCount : row.QueueFiling().queueTransitionGroupArmCount;
        const auto sourceCount = arrival ? row.QueuePayload().queueArrivalSourceControlArmCount : row.QueueFiling().queueSourceControlArmCount;
        const std::array<harken::TimelineArmToken, 2> members{
            arrival ? row.QueuePayload().queueArrivalSourceArm : row.QueueFiling().queueTransitionGroupArms[0],
            arrival ? row.QueuePayload().queueArrivalArm : row.QueueFiling().queueTransitionGroupArms[1]};
        if (memberCount != 2u || sourceCount != 1u || arms.memberCount != memberCount) return false;
        for (std::uint16_t index = 0; index < memberCount; ++index) {
            harken::ArmGroupMemberSnapshot member{};
            if (!engine.armGroups.CaptureMember(group, index, &member) || !member.tombstoned ||
                member.token.slot != members[index].slot || member.token.generation != members[index].generation ||
                member.token.renderSlot != members[index].renderSlot ||
                member.token.renderGeneration != members[index].renderGeneration) return false;
        }
        const bool ownsGroup = std::any_of(bank->groups.begin(), bank->groups.end(),
            [&](auto candidate) noexcept { return candidate.slot == group.slot && candidate.generation == group.generation; });
        if (!ownsGroup) return false;
        // The exact pending owner must exit while its Decision alias is held.
        if (!retirePending()) return false;
        if (gate.state == harken::TransitionAudibleGateState::Replaceable &&
            !engine.transitionInstances.InvalidateReady(transition)) return false;
        if (gate.state != harken::TransitionAudibleGateState::Retired &&
            !engine.transitionInstances.BeginRetire(transition, arms.maxTombstoneSequence)) return false;
        if (gate.state == harken::TransitionAudibleGateState::Retired &&
            (gate.retiredAtAudioSequence == 0 || gate.retiredAtAudioSequence > engine.mixer.BlocksRendered())) return false;
        if (!TransferDecisionRetirement(engine, decision, !actualCommitted, group, transition, bank, &request)) return false;
    }
    if (SameCanonicalDecision(row.initialQueueEntryDecision, decision)) row.initialQueueEntryDecision = {};
    if (SameCanonicalDecision(row.QueueFiling().queueDecision, decision)) row.QueueFiling().queueDecision = {};
    if (arrival) {
        row.queueArrivalDecision = {};
        row.QueuePayload().queueArrivalTransition = {};
        row.QueuePayload().queueArrivalTransitionGroupArmCount = 0;
        row.QueuePayload().queueArrivalSourceControlArmCount = 0;
    } else {
        row.QueueFiling().queueTransition = {};
    }
    if (row.QueuePayload().queueCurrentProgramBank == bank) {
        row.QueuePayload().queueCurrentProgramBank = nullptr;
        row.QueuePayload().queueCurrentPrograms = {};
    }
    if (row.QueueFiling().queueSuccessorProgramBank == bank) {
        row.QueueFiling().queueSuccessorProgramBank = nullptr;
        row.QueueFiling().queueSuccessorPrograms = {};
    }
    for (auto* alias : {&row.QueuePayload().queueInitialLaneArmGroup, &row.QueueFiling().queueArmGroup, &row.QueuePayload().queueArrivalArmGroup})
        if (alias->slot == group.slot && alias->generation == group.generation) *alias = {};
    row.QueuePayload().canonicalInitialQueueDecision = {};
    return true;
}

bool ReclaimCompletedQueueDecisionGroup(harken::Engine& engine,
    harken::EnginePlayableServiceRow& row, harken::ArmGroupToken& group,
    std::uint64_t observed) noexcept {
    if (row.QueuePayload().privateInitialQueueCurrent != nullptr) return false;
    if (!group.Valid()) return true;
    harken::ArmGroupSnapshot snapshot{};
    if (!engine.armGroups.Capture(group, &snapshot))
        return !row.initialQueueEntryDecision.Valid() &&
            ReclaimCompletedDecisionGroup(engine, group, observed);
    const auto initial = row.initialQueueEntryDecision;
    if (row.QueuePayload().canonicalInitialQueueDecision.Valid() &&
        SameCanonicalDecision(snapshot.parent, row.QueuePayload().canonicalInitialQueueDecision)) {
        const auto token = group;
        if (!TransferCanonicalQueueRetirement(engine, row, row.QueuePayload().canonicalInitialQueueDecision, token)) return false;
        group = {};
        return true;
    }
    if (initial.Valid() && snapshot.parent.slot == initial.slot &&
        snapshot.parent.generation == initial.generation) {
        harken::DecisionCommittedSnapshot committed{};
        const bool haveCommitted = engine.decisions.CaptureCommitted(initial, &committed);
        const bool cancelled = engine.decisions.IsOpen(initial) || engine.decisions.IsCancelled(initial);
        if ((!haveCommitted && !cancelled) ||
            (haveCommitted && (committed.armGroup.slot != group.slot ||
                committed.armGroup.generation != group.generation)) ||
            snapshot.state != harken::ArmGroupState::Retiring ||
            snapshot.tombstonedCount != snapshot.memberCount ||
            !TransferDecisionRetirement(engine, initial, !haveCommitted, group)) return false;
        row.initialQueueEntryDecision = {};
        if (row.QueuePayload().queueInitialLaneArmGroup.slot == group.slot &&
            row.QueuePayload().queueInitialLaneArmGroup.generation == group.generation)
            row.QueuePayload().queueInitialLaneArmGroup = {};
        group = {};
        return true;
    }
    return ReclaimCompletedDecisionGroup(engine, group, observed);
}

void ReclaimVariableControlSide(
    harken::Engine& engine, bool& cleanupStarted,
    harken::DecisionToken& decision, harken::ArmGroupToken& group,
    harken::PreparedGroupToken& pages, harken::BankVersionToken& bank,
    bool& committed, std::uint64_t observedAudioSequence,
    harken::VariableControlInstanceToken instance,
    harken::TransitionInstanceToken* transition) noexcept {
    if (!cleanupStarted || !decision.Valid()) {
        return;
    }
    harken::VariableControlInstanceSnapshot snapshot{};
    if (engine.variableControlInstances.Capture(instance, &snapshot)) {
        // Preserve the exact Decision until a bound Pending side can cancel.
        for (const auto* side : {&snapshot.discrete, &snapshot.continuous}) {
            if (side->state == harken::VariableControlSideState::Pending &&
                side->decision.slot == decision.slot &&
                side->decision.generation == decision.generation) return;
        }
    }
    if (!TransferDecisionRetirement(engine, decision, !committed, group,
            transition != nullptr ? *transition : harken::TransitionInstanceToken{})) return;
    if (transition != nullptr) *transition = {};
    decision = {};
    group = {};
    pages = {};
    bank = {};
    committed = false;
    cleanupStarted = false;
}

// Consume the leaf result at its actual Queue owner before the Sound retires.
bool CompleteVariableControlNestedQueueChild(
    harken::Engine& engine, harken::EnginePlayableServiceRow& row,
    std::uint64_t outcomeOrdinal, QueueChildObservation origin,
    harken::PlayableInstanceHandle observedLeaf,
    std::uint64_t observedEpoch, VnVoiceHandle observedRender) noexcept {
    const bool ownsQueue = row.parentService.Valid() && row.queueMode;
    const bool singleFrontierLeaf = ownsQueue && row.ordinaryLifecycleOwned && row.scheduleLeafCount == 0;
    const bool retainedQueueLeaf = ownsQueue && row.scheduleLeafCount == 0 &&
        engine.FindLogicalPlayableMember(StorageBasesForRow(engine, row).member) != nullptr;
    if ((!ownsQueue && (!row.variableControlInstance.Valid() ||
                       row.variableControlNestedContainerCount == 0)) ||
        (!singleFrontierLeaf && !retainedQueueLeaf && row.scheduleLeafCount == 0) || outcomeOrdinal == 0) {
        return true;
    }
    harken::PlayableInstanceHandle nested = 0;
    std::uint64_t nestedEpoch = 0;
    if (ownsQueue) {
        nested = row.ownerInstance;
        nestedEpoch = row.ownerEpoch;
    } else {
        if (!ResolveVariableControlNestedQueueOwner(
                engine, row, &nested, &nestedEpoch)) return true;
    }
    if (ownsQueue) {
        const auto owner = engine.playableInstances.Classify(nested);
        if (!owner.live || owner.scheduleEpoch != nestedEpoch ||
            owner.lifecycle >= harken::PlayableLifecycle::LogicalComplete) return true;
        if (owner.parent != 0) {
            const auto parent = engine.playableInstances.Classify(owner.parent);
            if (!parent.live) return true;
            if (parent.lifecycle >= harken::PlayableLifecycle::LogicalComplete) {
                // A later Queue branch may have completed in the very same block.
                // Only its still-owned predecessor can deliver a late natural receipt.
                auto* service = engine.ResolvePlayableService(row.parentService);
                auto* prior = service && service->ownerInstance == owner.parent
                    ? FindRetiringQueueChild(*service, nested, nestedEpoch) : nullptr;
                if (parent.terminalOutcome.kind != harken::PlayableTerminalKind::NaturalCompletion ||
                    !prior || !prior->lifecycleOwned || prior->resourcesReleased ||
                    !harken::Engine::SameSelectionServiceReference(prior->service, PlayableServiceReference(row)))
                    return true;
            }
            if (auto* aggregate = FindScheduleAggregateService(engine, owner.parent)) {
                if (!aggregate->scheduleAggregate->committed) return false;
                if (aggregate->ownerEpoch != parent.scheduleEpoch) return true;
                if (FindDirectScheduleAggregateChild(*aggregate, nested, nestedEpoch) == nullptr) return false;
            } else if (parent.kind == harken::PlayableKind::Container) {
                harken::ContainerPlaybackRow parentPlayback{};
                if (!engine.containerPlayback.Capture(owner.parent, &parentPlayback)) return false;
                if (parentPlayback.expectedScheduleEpoch != parent.scheduleEpoch) return true;
            } else return false;
        }
        harken::ContainerPlaybackRow playback{};
        if (engine.containerPlayback.Capture(nested, &playback) &&
            playback.expectedScheduleEpoch == nestedEpoch && playback.activeChild == 0 &&
            playback.lastConsumedChild != 0 && playback.lastConsumedChildEpoch != 0 &&
            playback.lastConsumedOutcomeOrdinal == outcomeOrdinal) {
            bool matches = false;
            for (const auto& service : engine.playableServices) {
                if (service.ownerInstance == playback.lastConsumedChild && service.ownerEpoch == playback.lastConsumedChildEpoch &&
                    engine.ResolvePlayableService(service.parentService) == &row && service.ordinaryLifecycleOwned) {
                    matches = true;
                    break;
                }
            }
            if (matches) return !row.queueNaturalEnd ||
                (PublishNaturalPlayableCompletion(engine, nested, outcomeOrdinal) &&
                 engine.containerPlayback.MarkLogicalComplete(nested) &&
                 (engine.playableInstances.Classify(nested).parent == 0 ||
                  ConsumeNaturalContainerChild(engine, engine.playableInstances.Classify(nested).parent, nested)));
        }
    }
    const auto consumeDirectOutcome = [&](harken::PlayableInstanceHandle child, std::uint64_t epoch) noexcept {
        const auto view = engine.playableInstances.Classify(child);
        if (!view.live || view.parent != nested || view.scheduleEpoch != epoch ||
            view.terminalOutcome.kind != harken::PlayableTerminalKind::NaturalCompletion ||
            view.terminalOutcome.naturalCompletionOrdinal != outcomeOrdinal) return true;
        const auto status = harken::PlayableTreeExecutor::ServiceChildOutcome(
            engine.playableInstances, engine.containerPlayback, nested, child, epoch, outcomeOrdinal);
        using Status = harken::ContainerPlaybackTable::ChildOutcomeStatus;
        if (status == Status::Invalid) return false;
        if (status == Status::Mismatch) return true;
        if (!row.queueNaturalEnd) return true;
        const auto owner = engine.playableInstances.Classify(nested);
        if (!owner.live || owner.scheduleEpoch != nestedEpoch ||
            owner.lifecycle >= harken::PlayableLifecycle::LogicalComplete) return true;
        return PublishNaturalPlayableCompletion(engine, nested, outcomeOrdinal) &&
            engine.containerPlayback.MarkLogicalComplete(nested) &&
            (!ownsQueue || owner.parent == 0 || ConsumeNaturalContainerChild(engine, owner.parent, nested));
    };
    if (ownsQueue && QueueCurrentCompletionIsLogical(row)) {
        if (origin != QueueChildObservation::ArrangementBoundary) return true;
        const auto observed = engine.mixer.BlocksRendered();
        const auto blockFrames = engine.config.blockFrames;
        if (blockFrames == 0 || observed > UINT64_MAX / blockFrames) return false;
        // A retained Sound may end before the clipped Track's logical marker.
        if (observed * blockFrames < row.zeroWorkCompletionFrame) return true;
        const auto nestedView = engine.playableInstances.Classify(nested);
        if (!nestedView.live || nestedView.scheduleEpoch != nestedEpoch) {
            return true;
        }
        harken::ContainerPlaybackRow playback{};
        if (!engine.containerPlayback.Capture(nested, &playback)) return false;
        // The schedule carries its own terminal instance, including when a flattened
        // ordinary child wraps it. Match the direct occurrence before publishing.
        auto current = row.activeLeafInstance;
        auto accepted = engine.playableInstances.Classify(current);
        while (accepted.live && accepted.parent != nested && accepted.parent != 0) {
            current = accepted.parent;
            accepted = engine.playableInstances.Classify(current);
        }
        if (!accepted.live || accepted.parent != nested || playback.activeChild != current ||
            playback.activeChildEpoch != accepted.scheduleEpoch) return true;
        const auto epoch = accepted.scheduleEpoch;
        if (!CompleteScheduledQueueChild(engine, current, outcomeOrdinal)) return false;
        return consumeDirectOutcome(current, epoch);
    }
    if (ownsQueue && row.scheduleLeafCount != 0) {
        harken::ContainerPlaybackRow playback{};
        if (!engine.containerPlayback.Capture(nested, &playback)) return true;
        const auto child = engine.playableInstances.Classify(playback.activeChild);
        std::size_t first = 0;
        if (!engine.ResolvePlayableMemberSlot(row.scheduleStorageBase, &first)) return false;
        if (child.live && engine.ReadPlayableMember(first).completion.leafInstance != playback.activeChild) {
            bool observedMember = observedLeaf == 0;
            for (std::uint32_t index = 0; index < row.scheduleLeafCount; ++index) {
                std::size_t slot = 0;
                if (!engine.ResolvePlayableMemberSlot(row.scheduleStorageBase + index, &slot)) return false;
                const auto& member = engine.ReadPlayableMember(slot).completion;
                if (member.leafInstance == observedLeaf && member.leafEpoch == observedEpoch &&
                    engine.ReadPlayableMember(slot).render == observedRender) observedMember = true;
                if (member.completedSource.kind != harken::SourceTerminalKind::Natural ||
                    member.sourceCompletionSequence == 0) return true;
            }
            if (!observedMember) return true;
            if (!CompleteScheduledQueueChild(engine, playback.activeChild, outcomeOrdinal)) return false;
            return consumeDirectOutcome(playback.activeChild, child.scheduleEpoch);
        }
    }
    std::size_t memberSlot = 0;
    if (ownsQueue && !singleFrontierLeaf && !engine.ResolvePlayableMemberSlot(row.scheduleStorageBase, &memberSlot))
        return false;
    const auto leaf = singleFrontierLeaf ? row.activeLeafInstance : ownsQueue
        ? engine.ReadPlayableMember(memberSlot).completion.leafInstance
        : row.variableControlLeafInstances[0];
    if (observedLeaf != 0 && (leaf != observedLeaf ||
        (singleFrontierLeaf ? row.schedule.ownerInstanceScheduleEpoch :
         engine.ReadPlayableMember(memberSlot).completion.leafEpoch) != observedEpoch ||
        (singleFrontierLeaf ? row.renderHandle : engine.ReadPlayableMember(memberSlot).render) != observedRender)) return true;
    const auto nestedView = engine.playableInstances.Classify(nested);
    auto leafView = engine.playableInstances.Classify(leaf);
    if (!nestedView.live || nestedView.scheduleEpoch != nestedEpoch ||
        nestedView.lifecycle >= harken::PlayableLifecycle::LogicalComplete) return true;
    if (!leafView.live) {
        // The original Source can retire before its final same-program Queue
        // conditional settles. Match both retained native receipts before
        // forwarding that completion to the still-live parent.
        if (!ownsQueue || singleFrontierLeaf || !row.queueNaturalEnd) return true;
        const auto& member = engine.ReadPlayableMember(memberSlot).completion;
        harken::ContainerPlaybackRow playback{};
        if (member.completedSource.kind != harken::SourceTerminalKind::Natural ||
            member.sourceCompletionSequence != outcomeOrdinal ||
            !engine.containerPlayback.Capture(nested, &playback) ||
            playback.expectedScheduleEpoch != nestedEpoch || playback.activeChild != 0 ||
            playback.lastConsumedChild != leaf ||
            playback.lastConsumedChildEpoch != member.leafEpoch ||
            playback.lastConsumedOutcomeOrdinal != outcomeOrdinal) return true;
        return PublishNaturalPlayableCompletion(engine, nested, outcomeOrdinal) &&
            engine.containerPlayback.MarkLogicalComplete(nested) &&
            (nestedView.parent == 0 ||
             ConsumeNaturalContainerChild(engine, nestedView.parent, nested));
    }
    if (leafView.parent != nested) return true;
    if (leafView.lifecycle == harken::PlayableLifecycle::Active &&
        !PublishNaturalPlayableCompletion(engine, leaf, outcomeOrdinal)) return false;
    return consumeDirectOutcome(leaf, leafView.scheduleEpoch);
}

bool PromoteNestedQueueMemberReferences(
    harken::Engine& engine, harken::EnginePlayableServiceRow& row,
    std::uint32_t successorCount) noexcept {
    const auto base = StorageBasesForRow(engine, row).member;
    const auto currentCount = std::max(1u, row.scheduleLeafCount);
    if (successorCount == 0 || successorCount > harken::kMaxKnownScheduleLeaves ||
        currentCount + successorCount > engine.playableStorage.memberStride ||
        base + currentCount + successorCount > engine.PlayableMemberCount()) return false;
    const auto future = engine.ReadPlayableMemberReference(base + currentCount);
    const auto old = engine.ReadPlayableMemberReference(base);
    ReplacePlayableMemberReferences(engine, old, future, &row);
    for (std::uint32_t index = 0; index < successorCount; ++index)
        engine.MovePlayableMemberReference(base + currentCount + index, base + index);
    engine.ClearPlayableMemberReferences(base + successorCount, currentCount);
    row.scheduleLeafCount = successorCount;
    return true;
}

bool ActivateScheduledQueueContainers(harken::Engine& engine,
    harken::PlayableInstanceHandle instance) noexcept {
    for (std::uint32_t depth = 0; depth < harken::kSelectionPathNodeCapacity; ++depth) {
        const auto view = engine.playableInstances.Classify(instance);
        if (!view.live) return false;
        if (view.kind != harken::PlayableKind::Container) return true;
        harken::ContainerPlaybackRow playback{};
        const auto child = view.firstChild;
        if (child == 0 || engine.playableInstances.NextSibling(child) != 0 ||
            !engine.containerPlayback.Capture(instance, &playback) || playback.loopLimit != 1 ||
            (playback.mode != static_cast<std::uint8_t>(harken::ContainerModeV1::Random) &&
             playback.mode != static_cast<std::uint8_t>(harken::ContainerModeV1::Sequence))) return false;
        if (playback.activeChild != child && !harken::PlayableTreeExecutor::ServiceActiveChild(
                engine.playableInstances, engine.containerPlayback, instance, child)) return false;
        instance = child;
    }
    return false;
}

bool ActivateVariableControlNestedQueueSuccessor(
    harken::Engine& engine, harken::EnginePlayableServiceRow& row) noexcept {
    const bool ownsQueue = row.parentService.Valid() && row.queueMode;
    if (ownsQueue && row.variableControlNestedQueueSuccessorInstance == 0 &&
        !row.QueueFiling().queueSameProgramKey && row.QueueFiling().queueSuccessorProgramBank != nullptr) {
        auto& future = row.QueueFiling();
        auto& bank = *future.queueSuccessorProgramBank;
        const auto count = future.queueSuccessorPrograms.count;
        const auto* first = count != 0
            ? engine.FindQueueProgramMember(&bank, future.queueSuccessorPrograms.first) : nullptr;
        // Owned futures publish through their original member directory. A
        // repeated activation must not rebind that already-owned Source.
        if ((first != nullptr && first->primaryOwned) || (count == 0 && bank.logicalChild == 0)) return true;
        if (count != 0 && first == nullptr) return false;
        auto child = first != nullptr ? first->completion.leafInstance : bank.logicalChild;
        auto view = engine.playableInstances.Classify(child);
        for (std::uint32_t depth = 0; view.live && view.parent != row.ownerInstance &&
                depth < harken::kSelectionPathNodeCapacity; ++depth) {
            child = view.parent;
            view = engine.playableInstances.Classify(child);
        }
        if (!view.live || view.parent != row.ownerInstance) return false;
        harken::ContainerPlaybackRow playback{};
        if (!engine.containerPlayback.Capture(row.ownerInstance, &playback) ||
            playback.expectedScheduleEpoch != row.ownerEpoch) return false;
        const auto base = StorageBasesForRow(engine, row).member;
        const auto oldCount = std::max(1u, row.scheduleLeafCount);
        harken::StableStoragePreparation backing;
        if (!engine.PrepareMemberRelationWrite(count, &backing)) return false;
        const auto use = backing.Use();
        for (std::uint32_t index = 0; index < count; ++index) {
            const auto bankIndex = future.queueSuccessorPrograms.first + index;
            const auto* member = engine.FindQueueProgramMember(&bank, bankIndex);
            if (member == nullptr || !engine.PreparePlayableMemberBinding(row, index, bank.members[bankIndex]))
                return false;
            auto leaf = engine.playableInstances.Classify(member->completion.leafInstance);
            if (!leaf.live || leaf.scheduleEpoch != member->completion.leafEpoch) return false;
            auto ancestor = member->completion.leafInstance;
            for (std::uint32_t depth = 0; ancestor != child &&
                    depth < harken::kSelectionPathNodeCapacity; ++depth) {
                ancestor = leaf.parent;
                leaf = engine.playableInstances.Classify(ancestor);
                if (!leaf.live) return false;
            }
            if (ancestor != child) return false;
            const auto* source = engine.sourceTerminals.Resolve(member->completion.source);
            if (source != nullptr &&
                (engine.ResolveSourceResourceOwner(source->resourceOwner) != &row ||
                 source->leaf != member->completion.leafInstance ||
                 source->acceptedEpoch != member->completion.leafEpoch || source->render != member->render))
                return false;
            if (source == nullptr && member->completion.completedSource.kind == harken::SourceTerminalKind::None)
                return false;
        }
        if (view.kind == harken::PlayableKind::Container &&
            !ActivateScheduledQueueContainers(engine, child)) return false;
        if (playback.activeChild != child &&
            ((playback.activeChild != 0 &&
              !ConsumeNaturalContainerChild(engine, row.ownerInstance, playback.activeChild)) ||
             !harken::PlayableTreeExecutor::ServiceActiveChild(
                 engine.playableInstances, engine.containerPlayback, row.ownerInstance, child))) return false;
        // Initial bank-only successors retain real child instances just like
        // owned Queue futures; publish their original membership before promotion.
        if (count == 0) row.activeLeafInstance = child;
        for (std::uint32_t index = 0; index < count; ++index) {
            const auto bankIndex = future.queueSuccessorPrograms.first + index;
            auto* member = engine.FindQueueProgramMember(&bank, bankIndex);
            if (member == nullptr) return false;
            const auto old = engine.ReadPlayableMemberReference(base + index);
            if (!engine.BindPlayableMember(row, index, bank.members[bankIndex]) ||
                !engine.SetPlayableMemberReference(base + index, {
                    PlayableServiceReference(row), row.partition.generation, index,
                    member->completion.leafInstance, member->completion.leafEpoch})) return false;
            ReplacePlayableMemberReferences(engine, old, engine.ReadPlayableMemberReference(base + index), &row);
        }
        for (auto index = count; index < oldCount; ++index) {
            engine.ClearPlayableMemberReferences(base + index, 1);
            if (!engine.ReleasePlayableMember(row, index)) return false;
        }
        row.scheduleLeafCount = view.kind != harken::PlayableKind::Sound ? count : 0;
        return true;
    }
    if (!row.variableControlNestedQueueSuccessorInstance ||
        (!ownsQueue && row.variableControlNestedContainerCount == 0)) {
        return true;
    }
    harken::PlayableInstanceHandle nested = 0;
    std::uint64_t nestedEpoch = 0;
    if (ownsQueue) {
        nested = row.ownerInstance;
        nestedEpoch = row.ownerEpoch;
    } else {
        if (!ResolveVariableControlNestedQueueOwner(
                engine, row, &nested, &nestedEpoch)) return false;
    }
    const auto successor = row.variableControlNestedQueueSuccessorInstance;
    const auto view = engine.playableInstances.Classify(successor);
    if (!view.live || view.parent != nested || view.scheduleEpoch == 0 ||
        row.variableControlNestedQueueSuccessorEpoch == 0 ||
        view.scheduleEpoch != row.variableControlNestedQueueSuccessorEpoch) {
        return false;
    }
    const auto nestedView = engine.playableInstances.Classify(nested);
    if (!nestedView.live || nestedView.scheduleEpoch != nestedEpoch) return false;
    const bool scheduledSuccessor =
        view.kind == harken::PlayableKind::Track ||
        view.kind == harken::PlayableKind::Segment ||
        view.kind == harken::PlayableKind::Container;
    if (ownsQueue && scheduledSuccessor && !ActivateScheduledQueueContainers(engine, successor)) return false;
    if (ownsQueue && scheduledSuccessor &&
        row.QueueFiling().queueSuccessorScheduleLeafCount == 0 &&
        row.QueueFiling().queueSuccessorHasZeroWorkCompletion) {
        harken::ContainerPlaybackRow playback{};
        if (!engine.containerPlayback.Capture(nested, &playback)) return false;
        if (playback.phase == harken::ContainerPlaybackPhase::WaitingForChild &&
            !engine.containerPlayback.BeginWaitingForNextFrontier(nested)) {
            return false;
        }
        if (!harken::PlayableTreeExecutor::ServiceActiveChild(
                engine.playableInstances, engine.containerPlayback, nested,
                successor)) {
            return false;
        }
        row.activeLeafInstance = successor;
        row.variableControlNestedQueueSuccessorInstance = 0;
        row.variableControlNestedQueueSuccessorEpoch = 0;
        row.variableControlNestedQueueSuccessorOrdinal = 0;
        return true;
    }
    if (ownsQueue && scheduledSuccessor &&
        row.QueueFiling().queueSuccessorScheduleLeafCount != 0) {
        harken::ContainerPlaybackRow playback{};
        if (!engine.containerPlayback.Capture(nested, &playback)) return false;
        if (playback.phase == harken::ContainerPlaybackPhase::WaitingForChild &&
            !engine.containerPlayback.BeginWaitingForNextFrontier(nested)) return false;
        if (!harken::PlayableTreeExecutor::ServiceActiveChild(
                engine.playableInstances, engine.containerPlayback, nested, successor)) return false;
        if (!PromoteNestedQueueMemberReferences(engine, row, row.QueueFiling().queueSuccessorScheduleLeafCount)) return false;
        row.variableControlNestedQueueSuccessorInstance = 0;
        row.variableControlNestedQueueSuccessorEpoch = 0;
        row.variableControlNestedQueueSuccessorOrdinal = 0;
        return true;
    }
    const auto sourceSlot = engine.playableInstances.SourceRetirementSlot(successor);
    const auto* source = engine.sourceTerminals.At(sourceSlot);
    if (source == nullptr || !source->occupied || source->leaf != successor ||
        source->acceptedEpoch != view.scheduleEpoch) return false;
    const bool successorPending = row.QueueFiling().queueSuccessorArm.Valid() &&
        source->render == row.QueuePayload().queueSuccessorRenderHandle;
    if (!successorPending && source->render != row.renderHandle) return false;
    const PlayableStorageBases bases = StorageBasesForRow(engine, row);
    std::size_t memberSlot = bases.member;
    if (ownsQueue && !engine.ResolvePlayableMemberSlot(
            bases.member + std::max(1u, row.scheduleLeafCount), &memberSlot))
        return false;
    if (memberSlot >= engine.PlayableMemberCount()) return false;
    const auto* successorMember = successorPending ? engine.FindQueueProgramMember(
        row.QueueFiling().queueSuccessorProgramBank, row.QueueFiling().queueSuccessorPrograms.first) : nullptr;
    const auto* captured = successorPending
        ? successorMember != nullptr ? &successorMember->voice : nullptr
        : engine.ResolvePlayableServiceVoice(row);
    if (captured == nullptr || !captured->Valid() || captured->Facts().soundId !=
            (successorPending ? row.QueueSuccessorLeaf().stableId : row.leaf.stableId)) return false;
    const bool existingMember = engine.FindPlayableMember(memberSlot) != nullptr;
    if (ownsQueue) {
        if (!existingMember) return false;
    } else if (engine.AcquirePlayableMember(row, 0) == nullptr) return false;
    harken::ContainerPlaybackRow nestedPlayback{};
    const bool nestedCaptured = engine.containerPlayback.Capture(
        nested, &nestedPlayback);
    if (nestedCaptured && nestedPlayback.phase ==
            harken::ContainerPlaybackPhase::WaitingForChild &&
        !engine.containerPlayback.BeginWaitingForNextFrontier(nested)) {
        if (!existingMember) (void)engine.ReleasePlayableMember(row, 0);
        return false;
    }
    if (!harken::PlayableTreeExecutor::ServiceActiveChild(
            engine.playableInstances, engine.containerPlayback, nested,
            successor)) {
        if (!existingMember) (void)engine.ReleasePlayableMember(row, 0);
        return false;
    }
    auto& member = engine.MutablePlayableMember(memberSlot);
    const auto startArm = successorPending ? row.QueueFiling().queueSuccessorArm : row.arm;
    const harken::SourceTerminalToken sourceToken{sourceSlot, source->generation};
    const bool sameSource = member.render == source->render && harken::Engine::SameOriginalSingleArm(member.arm, startArm) &&
        member.completion.leafInstance == successor && member.completion.leafEpoch == view.scheduleEpoch &&
        member.completion.source.slot == sourceToken.slot && member.completion.source.generation == sourceToken.generation;
    member.arm = startArm;
    member.render = source->render;
    member.startFrame = successorPending
        ? row.QueueFiling().queueSuccessorSchedule.entryAnchorFrame : row.startFrame;
    member.voice = captured->Share();
    member.leaf = successorPending ? row.QueueSuccessorLeaf() : row.leaf;
    member.release = source->release;
    if (!sameSource)
        engine.SetPlayableMemberCompletion(memberSlot, {successor, view.scheduleEpoch, sourceToken});
    if (ownsQueue) {
        if (!PromoteNestedQueueMemberReferences(engine, row, 1u)) return false;
    } else {
        row.variableControlLeafInstances[0] = successor;
        row.variableControlLeafEpochs[0] = view.scheduleEpoch;
    }
    row.variableControlNestedQueueSuccessorInstance = 0;
    row.variableControlNestedQueueSuccessorEpoch = 0;
    row.variableControlNestedQueueSuccessorOrdinal = 0;
    return true;
}

bool VariableControlDiscreteTargetStarted(
    harken::Engine& engine, const harken::EnginePlayableServiceRow& row,
    std::uint32_t index, std::uint64_t observedAudioSequence) noexcept {
    if (!row.variableControlDiscreteRetargetDecisionCommitted ||
        !row.variableControlDiscreteRetargetApplied ||
        row.variableControlDiscreteRetargetSuperseded ||
        !row.HasFeatureArrays() || index >= row.VariablePayload().variableControlDiscreteRetargetIncomingLeafCount) return false;
    std::size_t slot = 0;
    const auto logicalSlot = row.scheduleStorageBase + index +
        (row.variableControlDiscreteRetargetReplacement
            ? row.variableControlDiscreteTransitionOffset : 0u);
    if (!engine.ResolvePlayableMemberSlot(logicalSlot, &slot)) return false;
    const auto render = engine.ReadPlayableMember(slot).render;
    const auto arm = engine.ReadPlayableMember(slot).arm;
    const auto& member = engine.ReadPlayableMember(slot).completion;
    if (!arm.Valid() || member.leafInstance == 0 || member.leafEpoch == 0 ||
        member.leafInstance != row.VariableControlRetargetIncoming().leaves[index].handle ||
        member.leafEpoch != row.VariableControlRetargetIncoming().leaves[index].epoch) return false;
    const auto* entering = engine.voices.Resolve(render);
    if (entering != nullptr && !entering->timelineGated) return true;
    return member.completedSource.kind == harken::SourceTerminalKind::Natural &&
        member.sourceCompletionSequence != 0 &&
        member.sourceCompletionSequence <= observedAudioSequence &&
        member.completedSource.frame >= engine.ReadPlayableMember(slot).startFrame &&
        member.sourceRender == render && member.sourceStartArm.slot == arm.slot &&
        member.sourceStartArm.generation == arm.generation &&
        member.sourceStartArm.renderSlot == arm.renderSlot &&
        member.sourceStartArm.renderGeneration == arm.renderGeneration;
}

const harken::EnginePlayableServiceRow* FindVariableControlBranch(harken::Engine& engine,
    const harken::EnginePlayableServiceRow& parent, const harken::EnginePlayableServiceRow& descendant) noexcept {
    auto* branch = &descendant;
    for (std::size_t depth = 0; depth < engine.playableServices.size() && branch->parentService.Valid(); ++depth) {
        const auto* owner = engine.ResolvePlayableService(branch->parentService);
        if (owner == &parent) return branch;
        if (owner == nullptr) break;
        branch = owner;
    }
    return nullptr;
}

bool IsContinuousVariableDescendant(const harken::Engine& engine,
    const harken::EnginePlayableServiceRow& row, harken::PlayableInstanceHandle instance,
    std::uint64_t epoch) noexcept {
    if (row.variableControlChildWeightCount == 0 || row.variableControlChildWeightCount > row.variableControlChildCount ||
        instance == 0) return false;
    const auto view = engine.playableInstances.Classify(instance);
    if (!view.live || view.scheduleEpoch != epoch) return false;
    const auto first = row.variableControlChildCount - row.variableControlChildWeightCount;
    for (auto index = first; index < row.variableControlChildCount; ++index) {
        const auto child = row.variableControlChildInstances[index];
        if (engine.playableInstances.Classify(child).scheduleEpoch == row.variableControlChildEpochs[index] &&
            IsPlayableDescendant(engine, instance, child)) return true;
    }
    return false;
}

bool DrainReplacedNestedControllers(
    harken::Engine& engine, harken::EnginePlayableServiceRow& row) noexcept {
    // The continuous side can replace a nested controller as the first
    // discrete branch enters. Its detached service still owns its decisions.
    bool draining = false;
    for (std::uint32_t index = 0; index < row.variableControlNestedVariableControlCount; ++index) {
        const auto& reference = row.variableControlControllers[index].service;
        const auto* source = engine.ResolvePlayableService(reference);
        if (source != nullptr && !source->partitionRetiring && source->variableControlIndependentFrontier &&
            source->phase == harken::EnginePlayableStartPhase::Cancelling &&
            !IsContinuousVariableDescendant(engine, row, reference.owner, reference.epoch)) draining = true;
    }
    if (row.variableControlChildCount <= row.variableControlChildWeightCount) return !draining;
    const auto outgoing = row.variableControlChildInstances[0];
    if (outgoing == 0) return !draining;
    // Initial publication can register a whole tree with its outer owner.
    // Only controllers in the outgoing subtree belong to this replacement.
    for (std::uint32_t cursor = 0; auto* source = engine.NextOccupiedPlayableService(&cursor);) {
        if (source->partitionRetiring) continue;
        // A stopped leaf must not advance its old queue or report a refused
        // start to a wrapper when the parent has selected silence.
        const bool exitingWrapper = OwnsRetargetSubtree(*source) &&
            (!row.variableControlDiscreteRetargetEntering ||
             (source->queueMode && row.VariablePayload().variableControlDiscreteRetargetSourceMemberCount != 0)) &&
            source->ownerInstance == outgoing && source->ownerEpoch == row.variableControlChildEpochs[0];
        if (!source->variableControlIndependentFrontier && !exitingWrapper) continue;
        const auto* branch = FindVariableControlBranch(engine, row, *source);
        if (branch == nullptr || branch->ownerInstance != outgoing ||
            branch->ownerEpoch != row.variableControlChildEpochs[0]) continue;

        if (source->variableControlIndependentFrontier) draining = true;
        if (source->phase == harken::EnginePlayableStartPhase::Cancelling) continue;
        const auto status = harken::StopPlayable(engine, source->rootInstance, 0);
        if (status == harken::PlayableControlStatus::Backpressure) draining = true;
        else if (status != harken::PlayableControlStatus::Ok) {
            engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
            break;
        }
    }
    return !draining;
}

} // namespace harken_api

namespace harken {
using namespace harken_api;

bool PreparedQueueProjection::Resolve(const harken::PlayableWorldViewV1& world,
             const harken::PackPlaybackView* pack, std::uint64_t worldGeneration,
             const harken::EnginePlayableServiceRow& row,
             const harken::ContainerProgramViewV3& program,
             const harken::RandomQueueSeedContext& seed,
             const harken::EffectiveQueueState& current,
             harken::EffectiveQueueState* next, bool allowElision) noexcept {
    const auto configuredRows = static_cast<std::size_t>(engine_.config.maxQueueChildren) + 1u;
    const auto slotLimit = std::max(configuredRows, engine_.queueProjectionScratch.size());
    if (!owned_ || next == nullptr || program.childCount == 0 || program.childCount >= slotLimit) return false;
    if (engine_.queueProjectionScratch.size() < slotLimit)
        engine_.queueProjectionScratch.resize(slotLimit);
    previous_ = current;
    resolved_.states_ = nullptr;
    resolved_.queue_ = row.queueInstance;
    resolved_.world_ = row.Invocation().worldGeneration;
    resolved_.root_ = row.rootInstance;
    resolved_.fingerprint_ = row.QueuePayload().queueProgramSemanticFingerprint;
    resolved_.current_ = current;
    resolved_.completion_ = row.QueuePayload().queueCurrentCompletion;
    const auto finish = [&]() noexcept {
        resolved_.states_ = engine_.queueProjectionScratch.data();
        resolved_.count_ = engine_.queueProjectionCount;
        return true;
    };
    for (;;) {
        const auto count = engine_.queueProjectionCount;
        if (count == engine_.queueProjectionScratch.size() ||
            current.version == UINT64_MAX ||
            count >= UINT64_MAX - current.version ||
            next->version != current.version + count + 1u) return false;
        engine_.queueProjectionScratch[engine_.queueProjectionCount++] = *next;
        if (!allowElision || !harken::IsBoundKnownCompletionPredicate(row.QueuePayload().queueCurrentCompletion) ||
            harken::QueueSuccessorRestartsCycle(previous_, *next) ||
            !CanShareQueueSound(program, previous_, *next)) return finish();
        MaterializedScheduleSet materialized{};
        const auto materializedStatus = pack != nullptr
            ? MaterializeContainerChildSchedule(*pack, program, next->currentChildOrdinal,
                engine_.config.mixRate.SampleRate(), engine_.config.maxKnownScheduleLeaves,
                harken::kSelectionPathNodeCapacity, &materialized)
            : MaterializeContainerChildSchedule(world, program, next->currentChildOrdinal,
                engine_.config.mixRate.SampleRate(), &materialized);
        if (materializedStatus == ScheduleMaterializeStatus::Dynamic) return finish();
        if ((materializedStatus != ScheduleMaterializeStatus::Ok &&
             materializedStatus != ScheduleMaterializeStatus::ZeroWork) ||
            (materialized.leafCount == 0 &&
             !materialized.hasZeroWorkCompletion)) return false;
        if (!CanContinueSameProgramQueueSource(materialized)) return finish();
        const auto& leaf = materialized.leaves[0];
        std::array<std::uint32_t, harken::kSelectionPathNodeCapacity> selected{};
        std::array<VnObjectId, harken::kSelectionPathNodeCapacity> selectedTrackIds{};
        const bool nested = row.queueParentInstance.Valid() ||
            (row.parentService.Valid() && row.queueMode) ||
            (row.variableControlInstance.Valid() && row.variableControlNestedContainerCount != 0);
        const std::uint32_t prefix = nested && row.selectionCount != 0 ? row.selectionCount - 1u : 0u;
        if (prefix + leaf.selectionCount > selected.size()) return false;
        for (std::uint32_t index = 0; index < prefix; ++index)
            selected[index] = row.selectionPath[index].childOrdinal;
        std::copy_n(leaf.selectedOrdinals.begin(), leaf.selectionCount, selected.begin() + prefix);
        std::copy_n(leaf.pathTrackIds.begin(), leaf.selectionCount, selectedTrackIds.begin() + prefix);
        const auto cutStatus = pack != nullptr
            ? engine_.playablePropertyCutScratch.Resolve(*pack, row.root, selected.data(), prefix + leaf.selectionCount,
                selectedTrackIds.data())
            : engine_.playablePropertyCutScratch.Resolve(world, row.root, selected.data(), prefix + leaf.selectionCount,
                selectedTrackIds.data());
        if (cutStatus != harken::ResolvedPlayablePropertyCutStatusV1::Ok) return false;
        const auto& cut = engine_.playablePropertyCutScratch.View();
        harken::PlayableProgramKey key{};
        key.kind = harken::PlayableKindV1::Sound;
        key.stableId = cut.leaf.stableId;
        key.world = worldGeneration;
        key.runtimeSemanticFingerprint = cut.leaf.expectedProgramSemanticFingerprint;
        if (!harken::SamePlayableProgramKey(row.QueuePayload().queueCurrentCompletion.program, key)) return finish();
        harken::EffectiveQueueState reset{};
        harken::EffectiveQueueState following{};
        const harken::ContainerChildProgramViewV2* ignored = nullptr;
        harken::QueueSequenceStepStatus status = harken::QueueSequenceStepStatus::Invalid;
        if (!ResolveSharedQueueFrontier(engine_, program, seed,
                program.mode == harken::ContainerModeV1::RandomQueue, next,
                &reset, &following, &ignored, &status)) return false;
        if (status == harken::QueueSequenceStepStatus::NaturalEnd) return finish();
        if (status != harken::QueueSequenceStepStatus::Successor) return false;
        previous_ = *next;
        *next = following;
    }
}
} // namespace harken
