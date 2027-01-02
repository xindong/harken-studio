#include "CompletionRecords.h"

#include <harken/Harken.h>
#if HARKEN_ENGINE_DEV
#include <harken/HarkenDevelopment.h>
#endif

#include "../CallbackByteSource.h"
#include "../Engine.h"
#include "../EngineNativeBackingEnvelope.h"
#include "../HarkenApiInternal.h"
#include "../PlayableRuntime.h"
#include "../TopologySlotPlan.h"
#include "../action/ActionAdmissionPlan.h"
#include "../action/ActionPublication.h"
#include "../action/ActionReservation.h"
#include "../action/EntryOwnership.h"
#include "../container/ContainerSelection.h"
#include "../container/MusicPlayback.h"
#include "../container/QueueContinuation.h"
#include "../container/QueuePlayback.h"
#include "../container/RandomSequencePlayback.h"
#include "../container/VariableControlPlayback.h"
#include "../playback/ChildHandoff.h"
#include "../schedule/LeafPreparation.h"
#include "../schedule/NativeTransition.h"
#include "FrontierOwnership.h"
#include "PlaybackCancellation.h"
#include "PlaybackPreparation.h"
#include "PlaybackRetirement.h"
#include "PreparationContracts.h"
#include "ServicePreparation.h"
#include "StartPublication.h"
#include "VoiceInstallPlan.h"

#include "harken/media/ExternalMediaRoot.h"
#include "harken/media/PackLogicImage.h"
#include "harken/render/BusActivityPlan.h"

#include <algorithm>
#include <atomic>
#include <cstddef>
#include <tuple>

namespace harken_api {

bool PublishNaturalPlayableCompletion(
    harken::Engine& engine, harken::PlayableInstanceHandle instance,
    std::uint64_t outcomeOrdinal) noexcept {
    auto view = engine.playableInstances.Classify(instance);
    if (!view.live) return false;
    if (view.terminalOutcome.kind == harken::PlayableTerminalKind::None) {
        if (outcomeOrdinal == 0 ||
            !engine.playableInstances.SetTerminalOutcome(
                instance, {harken::PlayableTerminalKind::NaturalCompletion, VN_OK,
                           static_cast<std::uint32_t>(outcomeOrdinal),
                           outcomeOrdinal})) {
            return false;
        }
        view = engine.playableInstances.Classify(instance);
    }
    if (view.terminalOutcome.kind != harken::PlayableTerminalKind::NaturalCompletion ||
        view.terminalOutcome.naturalCompletionOrdinal == 0) {
        return false;
    }
    return view.lifecycle >= harken::PlayableLifecycle::LogicalComplete ||
        engine.playableInstances.AdvanceLifecycle(
            instance, harken::PlayableLifecycle::LogicalComplete);
}

bool ConsumeNaturalContainerChild(
    harken::Engine& engine, harken::PlayableInstanceHandle parent,
    harken::PlayableInstanceHandle child) noexcept {
    // Settle an audible handoff before a short target reports its natural outcome.
    for (std::uint32_t cursor = 0; auto* owner = engine.NextOccupiedPlayableService(&cursor);) {
        if (owner->ownerInstance != parent || !owner->queueMode || !owner->HasFeatureArrays() ||
            !owner->QueuePayload().nativeTransitionPending) continue;
        (void)ServiceNativeQueueMusicTransition(engine, *owner, engine.mixer.BlocksRendered(), nullptr, nullptr);
        if (engine.runtimeRecreateRequired) return false;
        break;
    }
    if (auto* aggregate = FindScheduleAggregateService(engine, parent))
        return ConsumeNaturalScheduleAggregateChild(engine, *aggregate, child);
    const auto childView = engine.playableInstances.Classify(child);
    harken::ContainerPlaybackRow playback{};
    if (!childView.live || !engine.containerPlayback.Capture(parent, &playback)) {
        return false;
    }
    const auto ordinal = childView.terminalOutcome.naturalCompletionOrdinal;
    if (playback.activeChild != child && ordinal != 0 &&
        childView.terminalOutcome.kind == harken::PlayableTerminalKind::NaturalCompletion) {
        for (std::uint32_t cursor = 0; auto* service = engine.NextOccupiedPlayableService(&cursor);) {
            if (service->ownerInstance != parent || service->ownerEpoch != playback.expectedScheduleEpoch ||
                service->scheduleVariableChildren == nullptr) continue;
            if (const auto* future = service->ordinaryChildHandoff.get(); future && childView.parent == parent) {
                for (const auto& ref : future->published) {
                    if (ref.owner != child || ref.epoch != childView.scheduleEpoch) continue;
                    auto* record = FindDirectScheduleAggregateChild(*service, child, childView.scheduleEpoch);
                    return record && harken::Engine::SameSelectionServiceReference(record->service, ref) &&
                        RecordScheduleAggregateOutcome(*record, childView.terminalOutcome, harken::PlayableControlReason::Natural);
                }
            }
            if (auto* retired = FindRetiringQueueChild(*service, child, childView.scheduleEpoch))
                return RecordScheduleAggregateOutcome(*retired, childView.terminalOutcome,
                    harken::PlayableControlReason::Natural);
        }
    }
    if (playback.mode == static_cast<std::uint8_t>(harken::ContainerModeV1::VariableControl)) {
        // VariableControl owns independent memberships, not the single child
        // slot used by Queue and ordinary selection containers.
        const auto parentView = engine.playableInstances.Classify(parent);
        return parentView.live && parentView.scheduleEpoch == playback.expectedScheduleEpoch &&
            childView.parent == parent && ordinal != 0 &&
            childView.terminalOutcome.kind == harken::PlayableTerminalKind::NaturalCompletion &&
            childView.lifecycle >= harken::PlayableLifecycle::LogicalComplete;
    }
    const bool ordinary =
        playback.mode == static_cast<std::uint8_t>(harken::ContainerModeV1::Random) ||
        playback.mode == static_cast<std::uint8_t>(harken::ContainerModeV1::Sequence);
    const auto status = ordinary
        ? harken::PlayableTreeExecutor::ServiceNaturalSelectionOutcome(
              engine.playableInstances, engine.containerPlayback, parent, child,
              childView.scheduleEpoch, ordinal)
        : harken::PlayableTreeExecutor::ServiceChildOutcome(
              engine.playableInstances, engine.containerPlayback, parent, child,
              childView.scheduleEpoch, ordinal);
    return status == harken::ContainerPlaybackTable::ChildOutcomeStatus::Accepted ||
        status == harken::ContainerPlaybackTable::ChildOutcomeStatus::Duplicate;
}

bool OwnsPrivateOrdinaryContinuationSourceTerminal(
    harken::Engine& engine, harken::SourceTerminalToken token,
    const harken::SourceTerminalRecord& source) noexcept {
    auto* resource = engine.ResolveSourceResourceOwner(source.resourceOwner);
    if (resource == nullptr || source.controller != resource->rootInstance) return false;
    for (const auto& scratch : engine.actionPlayScratch) {
        using Phase = harken::EngineFrontierAttemptPhase;
        if (!scratch.directExecution || !scratch.continuationExecution || scratch.queueFutureExecution ||
            (scratch.storage.phase != Phase::Preparing && scratch.storage.phase != Phase::PrivateCommitted &&
             scratch.storage.phase != Phase::CancelPending) ||
            scratch.storage.ownerLedger.TransferredFor(scratch.storage.generation)) continue;
        auto* controller = engine.ResolvePlayableService(scratch.continuationService);
        if (controller == nullptr ||
            controller->partition.slot != scratch.continuationPartition.slot ||
            controller->partition.generation != scratch.continuationPartition.generation ||
            !engine.playablePartitions.Owns(scratch.continuationPartition, controller->identity) ||
            !IsPlayableServiceDescendant(engine, *resource, *controller) ||
            scratch.voiceStartCount > scratch.voiceStarts.size()) continue;
        for (std::uint32_t index = 0; index < scratch.voiceStartCount; ++index) {
            const auto& start = scratch.voiceStarts[index];
            const auto& owner = scratch.voiceStarts.Owners()[index];
            if (owner.engine == &engine && owner.token == &start &&
                start.sourceTerminal.slot == token.slot && start.sourceTerminal.generation == token.generation &&
                source.leaf == start.armPreparation.programGeneration && source.render == start.renderHandle &&
                source.release.slot == start.releaseObserver.slot &&
                source.release.targetSequence == start.releaseObserver.targetSequence) return true;
        }
    }
    return false;
}

// A one-shot wrapper completes with its Sound. The Source may still
// hold the instance tree until the release fence on a later quantum.
static harken::PlayableInstanceHandle CompleteQueueBranch(
    harken::Engine& engine, const harken::EnginePlayableServiceRow& row,
    harken::PlayableInstanceHandle child, std::uint64_t outcomeOrdinal) noexcept {
    if (!row.queueMode || row.parentService.Valid() || row.ownerInstance != row.rootInstance ||
        child == 0 || child == row.ownerInstance) return 0;
    auto view = engine.playableInstances.Classify(child);
    if (!view.live) return 0;
    // Only follow the actual links of a static, single-selection chain.
    auto branch = child;
    for (std::uint32_t depth = 0; view.parent != row.ownerInstance; ++depth) {
        harken::ContainerPlaybackRow playback{};
        if (depth >= harken::kSelectionPathNodeCapacity ||
            !engine.containerPlayback.Capture(view.parent, &playback) ||
            (playback.activeChild ? playback.activeChild : playback.lastConsumedChild) != branch ||
            playback.loopLimit != 1 ||
            (playback.mode != static_cast<std::uint8_t>(harken::ContainerModeV1::Random) &&
             playback.mode != static_cast<std::uint8_t>(harken::ContainerModeV1::Sequence))) return 0;
        branch = view.parent;
        view = engine.playableInstances.Classify(branch);
        if (!view.live) return 0;
    }
    if (view.kind != harken::PlayableKind::Container) return 0;
    harken::ContainerPlaybackRow playback{};
    if (!engine.containerPlayback.Capture(branch, &playback) || playback.loopLimit != 1 ||
        (branch == child && (playback.activeChild != 0 || playback.completedSelections != 1))) return 0;
    harken::ContainerPlaybackRow queue{};
    if (!CompleteScheduledQueueChild(engine, branch, outcomeOrdinal) ||
        (engine.containerPlayback.Capture(row.ownerInstance, &queue) && queue.activeChild == branch &&
         !ConsumeNaturalContainerChild(engine, row.ownerInstance, branch))) {
        engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
        return 0;
    }
    return branch;
}

void RetireEmptyQueueBranch(harken::Engine& engine, const harken::EnginePlayableServiceRow& row,
    harken::PlayableInstanceHandle child, std::uint64_t outcomeOrdinal) noexcept {
    if (!child || engine.playableInstances.FirstChild(child) != 0) return;
    if (const auto branch = CompleteQueueBranch(engine, row, child, outcomeOrdinal))
        (void)RetirePlayableInstanceTree(engine, branch, harken::PlayableTerminalKind::NaturalCompletion);
}

void ObserveVariableControlMemberCompletion(
    harken::Engine& engine,
    std::uint64_t observedAudioSequence) noexcept {
    if (engine.sourceTerminals.OccupiedCount() == 0) return;
    for (std::uint32_t cursor = 0;;) {
        const auto token = engine.sourceTerminals.NextOccupied(&cursor);
        if (!token.Valid()) break;
        auto& source = *engine.sourceTerminals.At(token.slot);
        harken::SourceTerminalPayload payload{};
        bool completed = false;
        auto bypass = harken::SourceTerminalKind::None;
        if (!source.retryAfterMissedEntry) {
            completed = engine.sourceTerminals.Capture(token, observedAudioSequence, &payload);
            bypass = source.bypassResult.load(std::memory_order_acquire);
            if (!completed && bypass == harken::SourceTerminalKind::None) continue;
        }
        // Private replacement sources exit through their original rollback owner.
        if (engine.OwnsPendingOriginalSingleSourceTerminal(token, source) ||
            engine.OwnsPrivatePendingVariableReplacementSourceTerminal(token, source) ||
            OwnsPrivateOrdinaryContinuationSourceTerminal(engine, token, source)) continue;
        const auto leaf = engine.playableInstances.Classify(source.leaf);
        if (!leaf.live) continue;
        auto* const resourceOwner = engine.ResolveSourceResourceOwner(source.resourceOwner);
        if (resourceOwner == nullptr) continue;
        auto& row = *resourceOwner;
        if (row.rootInstance != source.controller || row.phase == harken::EnginePlayableStartPhase::Free)
            continue;
        // A standalone root has no variable group or queued descendant receipt.
        const bool standalone = source.leaf == source.controller && !leaf.parent && row.IsStandaloneSound();
        // Terminal receipts remain authoritative until release. Pending fences
        // and retries stay in the service set after this first wake-up.
        engine.SetPlayableServiceNeedsWork(row, true);
        const auto receipt = completed ? payload.kind : bypass;
        const bool physicalReturn = receipt == harken::SourceTerminalKind::Parked;
        if (source.retryAfterMissedEntry || physicalReturn) {
            if (!source.releaseSeen && engine.voices.ReleaseObserved(source.release)) {
                source.releaseSeen = true;
                source.releaseSeenAt = observedAudioSequence;
            }
            if (!source.releaseSeen || observedAudioSequence <= source.releaseSeenAt)
                continue;
            // A physical return retires only the old producer. The leaf and
            // its parent still own their original logical completion.
            if (physicalReturn) {
                if (auto* member = engine.FindSourcePlayableMember(token, source))
                    engine.SetPlayableMemberSource(*member, {});
            }
            if (!engine.playableInstances.ReleaseSourceRetirementHold(source.leaf) ||
                !engine.sourceTerminals.Release(token))
                engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
            else if (!standalone) engine.ObservePendingVariableSourceTerminalReturn(token, source);
            continue;
        }
        auto result = receipt;
        if (row.controlReason == harken::PlayableControlReason::StopRequested)
            result = harken::SourceTerminalKind::Stop;
        else if (source.ownerResult != harken::SourceTerminalKind::None)
            result = source.ownerResult;
        else if (row.phase == harken::EnginePlayableStartPhase::Cancelling)
            result = harken::SourceTerminalKind::Cancelled;
        const auto terminal = result == harken::SourceTerminalKind::Natural
            ? harken::PlayableTerminalKind::NaturalCompletion
            : result == harken::SourceTerminalKind::Stop
                ? harken::PlayableTerminalKind::RequestedStop
                : harken::SourceFailureResult(result) != VN_OK
                    ? harken::PlayableTerminalKind::Failure
                    : harken::PlayableTerminalKind::ParentCancellation;
        if (leaf.scheduleEpoch != source.acceptedEpoch &&
            terminal == harken::PlayableTerminalKind::NaturalCompletion) continue;
        const auto outcomeOrdinal = completed ? source.completedSequence.load(std::memory_order_relaxed) : 0;
        // Preserve the original source proof before its record and leaf recycle.
        if (auto* record = engine.FindSourcePlayableMember(token, source)) {
            auto& member = record->completion;
            member.completedSource = {result, completed ? payload.frame : 0};
            member.sourceCompletionSequence = outcomeOrdinal;
            member.sourceRender = source.render;
            member.sourceStartArm = record->arm;
            ObservePlayableMemberArm(engine, *record);
        }
        const auto terminalResult = harken::SourceFailureResult(result);
        if (terminal == harken::PlayableTerminalKind::Failure) {
            row.controlLifecycle = harken::PlayableControlLifecycle::FailingSourceActive;
            row.controlReason = harken::PlayableControlReason::StartRefused;
            row.phase = harken::EnginePlayableStartPhase::Cancelling;
            if (row.Invocation().actionTerminalReason == harken::ActionTerminalReason::None) {
                row.Invocation().actionTerminalResult = terminalResult;
                using Failure = harken::SourceTerminalKind;
                using Reason = harken::ActionTerminalReason;
                row.Invocation().actionTerminalReason = result == Failure::Capacity ? Reason::Capacity
                    : result == Failure::StreamReturnTimeout ? Reason::Deadline
                    : result == Failure::IntegrityAbort ? Reason::MediaNotReady : Reason::RuntimeError;
            }
        }
        if (leaf.terminalOutcome.kind == harken::PlayableTerminalKind::None) {
            (void)engine.playableInstances.SetTerminalOutcome(source.leaf,
                {terminal, terminalResult,
                 0, terminal == harken::PlayableTerminalKind::NaturalCompletion
                     ? outcomeOrdinal : 0});
        }
        if (leaf.lifecycle < harken::PlayableLifecycle::LogicalComplete)
            (void)engine.playableInstances.AdvanceLifecycle(source.leaf, harken::PlayableLifecycle::LogicalComplete);
        const auto* scheduleParent = source.leaf == row.ownerInstance
            ? engine.ResolvePlayableService(row.parentService) : nullptr;
        if (scheduleParent != nullptr &&
            !ObserveScheduleAggregateChildBeforeRetire(engine, row, nullptr)) {
            engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
            continue;
        }
        if (((row.queueMode && !row.parentService.Valid()) ||
             (scheduleParent != nullptr && scheduleParent->queueMode)) && completed &&
            terminal == harken::PlayableTerminalKind::NaturalCompletion) {
            harken::ContainerPlaybackRow playback{};
            if (engine.containerPlayback.Capture(leaf.parent, &playback) &&
                playback.activeChild == source.leaf) {
                if (!ConsumeNaturalContainerChild(engine, leaf.parent, source.leaf)) {
                    engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
                    continue;
                }
                // Multiple selected Sounds may finish before control promotes
                // the first one. Follow the receipt's actual wrapper chain.
                if (row.queueMode && leaf.parent != row.ownerInstance && !row.parentService.Valid() &&
                    !row.Invocation().actionFiring && !row.frontierChildService.Valid()) {
                    harken::PlayableWorldViewV1 world{};
                    const harken::ContainerProgramViewV3* program = nullptr;
                    if (ResolveQueueProgram(engine, row, &world, &program) == QueueProgramResolveStatus::Ok &&
                        program && IsStandaloneDirectQueue(row, *program))
                        (void)CompleteQueueBranch(engine, row, leaf.parent, outcomeOrdinal);
                }
            }
        }
        if (row.queueMode && row.parentService.Valid() && completed &&
            terminal == harken::PlayableTerminalKind::NaturalCompletion &&
            !CompleteVariableControlNestedQueueChild(engine, row,
                outcomeOrdinal,
                QueueChildObservation::Playback, source.leaf, source.acceptedEpoch, source.render)) {
engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
            continue;
        }
        if (!source.releaseSeen && engine.voices.ReleaseObserved(source.release)) {
            source.releaseSeen = true;
            source.releaseSeenAt = observedAudioSequence;
        }
        if (!source.releaseSeen || observedAudioSequence <= source.releaseSeenAt) continue;

        if (terminal == harken::PlayableTerminalKind::NaturalCompletion && row.queueMode &&
            row.parentService.Valid() && !row.queueAbortRequested &&
            row.phase != harken::EnginePlayableStartPhase::Cancelling) {
            auto* const record = engine.FindSourcePlayableMember(token, source);
            if (record && !record->primaryOwned && record->programOwners != 0) {
                const auto* bank = row.QueueFiling().queueSuccessorProgramBank;
                while (bank && bank->chain.recorded) {
                    if (bank->programCount == 1 && engine.FindQueueProgramMember(bank, 0) == record) break;
                    bank = bank->chain.following;
                }
                if (bank && bank->chain.recorded) continue;
            }
        }
        // A short successor can finish before the lane returns its last
        // timing receipt. Promotion still needs the original leaf and Source.
        if (terminal == harken::PlayableTerminalKind::NaturalCompletion &&
            row.queueMode && row.parentService.Valid() && row.queueContinuationPrepared &&
            !row.queueAbortRequested && row.phase != harken::EnginePlayableStartPhase::Cancelling &&
            row.variableControlNestedQueueSuccessorInstance == source.leaf &&
            row.variableControlNestedQueueSuccessorEpoch == source.acceptedEpoch &&
            row.QueuePayload().queueSuccessorRenderHandle == source.render &&
            row.QueueFiling().queueDecisionCommitted) {
            harken::QueueInstanceSnapshot queue{};
            if (engine.queueInstances.Capture(row.queueInstance, &queue) &&
                queue.pendingVersion == row.QueueFiling().queueConditional.version &&
                queue.pendingActivation == harken::ConditionalQueueActivation::Activated)
                continue;
        }
        // Drop every membership reference before releasing the original leaf
        // hold. Accepted selection descriptors remain available for retarget.
        if (auto* record = engine.FindSourcePlayableMember(token, source)) {
            engine.SetPlayableMemberSource(*record, {});
            auto& member = record->completion;
            member.resourcesRetired = true;
            member.sourceReleaseSequence = source.releaseSeenAt;
            if (record->primaryOwned) engine.RefreshPlayableMemberOnset(record->physicalSlot);
        }
        const auto originalLeaf = source.leaf;
        const auto controller = source.controller;
        const bool retireAncestors = source.retiring;
        if (!engine.playableInstances.ReleaseSourceRetirementHold(originalLeaf)) {
engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
            continue;
        }
        if (!engine.sourceTerminals.Release(token)) {
            engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
            continue;
        }
        if (!standalone) engine.ObservePendingVariableSourceTerminalReturn(token, source);
        // Ordinary retirement transfers the original subtree and member resources together.
        if (IsOrdinaryContainerStart(row)) continue;
        // A public Sound may carry an authored Stop observer. Its service must
        // capture that observer before retiring the root and completing the Stop.
        if (originalLeaf == controller && !row.parentService.Valid() && !leaf.parent) continue;
        (void)RetirePlayableInstanceTree(engine, originalLeaf, terminal);
        // A native Sound owns its own Source; its parent belongs to another service.
        if (originalLeaf == controller) continue;
        if (!retireAncestors && terminal == harken::PlayableTerminalKind::NaturalCompletion)
            RetireEmptyQueueBranch(engine, row, leaf.parent, outcomeOrdinal);
        auto parent = leaf.parent;
        for (std::uint32_t step = 0; parent != controller && parent != 0 &&
             step < engine.playableInstances.Capacity(); ++step) {
            const auto view = engine.playableInstances.Classify(parent);
            if (!view.live || engine.playableInstances.FirstChild(parent) != 0 ||
                (!retireAncestors && view.kind != harken::PlayableKind::Track &&
                 view.kind != harken::PlayableKind::Segment)) break;
            (void)RetirePlayableInstanceTree(engine, parent, terminal);
            parent = view.parent;
        }
    }
}

bool RestoreDeferredQueueSourceObservation(
    harken::Engine& engine, harken::EnginePlayableServiceRow& row,
    harken::TimelineArmObservation* observation) noexcept {
    std::size_t sourceSlot = 0;
    if (observation != nullptr && row.queueMode && row.queueDeferredNeedsFullPreparation &&
        engine.ResolvePlayableMemberSlot(row.scheduleStorageBase, &sourceSlot) &&
        HasPlayableMemberSource(engine, sourceSlot)) {
        const auto& member = engine.ReadPlayableMember(sourceSlot);
        const auto arm = member.arm;
        if (member.render == row.renderHandle && arm.slot == row.arm.slot &&
            arm.generation == row.arm.generation && arm.renderSlot == row.arm.renderSlot &&
            arm.renderGeneration == row.arm.renderGeneration) {
            const auto& source = member.completion;
            harken::RetiredQueueSourceProof retired{};
            if (source.completedSource.kind == harken::SourceTerminalKind::Natural &&
                source.sourceCompletionSequence != 0 && source.sourceRender == row.renderHandle) {
                const bool knownSource = row.QueuePayload().queueCurrentScheduleLeafCount <= 1u &&
                    harken::IsBoundKnownCompletionPredicate(row.QueuePayload().queueCurrentCompletion);
                // Direct refill and deferred retry use the same release proof.
                // The old member keeps its Source until the resource fence.
                if (!source.resourcesRetired) {
                    harken::PlayableWorldViewV1 world{};
                    const harken::ContainerProgramViewV3* program = nullptr;
                    if (!knownSource || !row.queueSignalOnlyNoOverlap || row.queueNaturalEnd ||
                        row.queueContinuationPrepared || row.queueAbortRequested ||
                        row.controlLifecycle != harken::PlayableControlLifecycle::Active ||
                        ResolveQueueProgram(engine, row, &world, &program) != QueueProgramResolveStatus::Ok ||
                        !program || !IsStandaloneDirectQueue(row, *program)) return false;
                } else if (!source.sourceReleaseSequence ||
                    source.sourceReleaseSequence >= engine.mixer.BlocksRendered()) return false;
                if (knownSource && (!CaptureRetiredQueueSourceProof(engine, row, &retired) ||
                    retired.logicalCompletionSequence != source.sourceCompletionSequence)) return false;
                *observation = {};
                observation->state = harken::ArmState::Tombstoned;
                observation->startedBlockSequence = source.sourceStartedBlockSequence;
                observation->actualStartFrame = source.sourceActualStartFrame;
                observation->logicalCompletionSequence = source.sourceCompletionSequence;
                observation->tombstoneAudioSequence = knownSource
                    ? retired.tombstoneAudioSequence : source.sourceReleaseSequence;
                return true;
            }
            return false;
        }
    }
    if (observation == nullptr || !row.queueMode || !row.queueSignalOnlyNoOverlap ||
        row.queueNaturalEnd ||
        row.controlLifecycle != harken::PlayableControlLifecycle::Active) return false;
    const auto& retained = row.QueueDeferredSource();
    if (!retained.member.service.Valid() && !retained.service.Valid()) return false;
    harken::EnginePlayableServiceRow* owner = nullptr;
    std::size_t slot = 0;
    if (retained.member.service.Valid()) {
        if (!engine.ResolvePlayableMember(retained.member, &owner, &slot)) return false;
    } else owner = engine.ResolvePlayableService(retained.service);
    if (owner != &row ||
        row.arm.slot != retained.arm.slot || row.arm.generation != retained.arm.generation ||
        row.arm.renderSlot != retained.arm.renderSlot ||
        row.arm.renderGeneration != retained.arm.renderGeneration ||
        row.renderHandle != ((static_cast<std::uint64_t>(retained.arm.renderGeneration) << 32) |
                              retained.arm.renderSlot)) return false;
    if (retained.member.service.Valid()) {
        const auto& current = engine.ReadPlayableMemberReference(row.scheduleStorageBase);
        if (current.service.token != retained.member.service.token ||
            current.partitionGeneration != retained.member.partitionGeneration ||
            current.memberOffset != retained.member.memberOffset ||
            current.leaf != retained.member.leaf || current.leafEpoch != retained.member.leafEpoch)
            return false;
    }
    *observation = retained.observation;
    return observation->state == harken::ArmState::Tombstoned &&
        observation->logicalCompletionSequence != 0 && observation->tombstoneAudioSequence != 0;
}

static bool QueueChainMatchesFiling(const harken::EngineQueueProgramBank& bank,
    const harken::EngineQueueFutureFilingLayout& filing) noexcept {
    return bank.chain.conditional.version == filing.queueConditional.version &&
        SameCanonicalDecision(bank.chain.decision, filing.queueDecision);
}

// A receipt settles only the filing it was issued for. The initial filing stays
// comparable while a replacement owns the public alias.
static bool MatchesInitialQueueReceipt(const harken::Engine& engine,
    const harken::EngineImmediateEntryAttempt& attempt,
    const harken::EnginePlayableServiceRow& queue) noexcept {
    if (!queue.queueFirstContinuationLane) return true;
    if (queue.identity != attempt.queueContinuationService ||
        queue.queueInstance.slot != attempt.queueContinuationQueue.slot ||
        queue.queueInstance.generation != attempt.queueContinuationQueue.generation) return false;
    const auto& filing = engine.InitialQueueFilingFuture(queue);
    // Cancellation can retire the conditional before its lane leaves.
    if (queue.phase == harken::EnginePlayableStartPhase::Cancelling &&
        !filing.queueConditional.Valid()) return true;
    if (filing.queueConditional.version != attempt.queueContinuationVersion.version ||
        !SameCanonicalDecision(filing.queueDecision, attempt.queueContinuationMemberDecision)) return false;
    // A Queue settled for a sibling Sound must still be the admitted participant.
    if (engine.HasInitialSoundQueueCohort(attempt) &&
        !engine.MatchesInitialSoundQueueParticipant(attempt, queue, true)) return false;
    // A selected replacement, a returned bank or an unrecorded chain has no
    // original successor to compare.
    const auto* bank = filing.queueSuccessorProgramBank;
    return bank == nullptr || !bank->chain.recorded ||
        !engine.IsOriginalQueueFilingSelected(queue) || QueueChainMatchesFiling(*bank, filing);
}

static bool MatchesPendingInitialQueueReceipts(const harken::Engine& engine,
    const harken::EngineImmediateEntryAttempt& attempt) noexcept {
    if (attempt.initialService.slot >= engine.playableServices.size()) return false;
    const auto& issuer = engine.playableServices[attempt.initialService.slot];
    if (issuer.identity != attempt.initialService ||
        issuer.invocationGeneration != attempt.initialInvocationGeneration) return false;
    // A settled Queue may already have returned its bank and advanced.
    return std::none_of(engine.playableServices.begin(), engine.playableServices.end(),
        [&](const auto& member) {
            return member.queueTimingPending && !member.queueTimingFinalized &&
                member.PendingImmediateCohortRoot() == attempt.root &&
                !MatchesInitialQueueReceipt(engine, attempt, member);
        });
}

static void FinalizeAppliedQueueTiming(harken::Engine& engine,
    const harken::EngineImmediateEntryAttempt& attempt) noexcept {
    if (attempt.initialService.slot >= engine.playableServices.size()) return;
    auto& issuer = engine.playableServices[attempt.initialService.slot];
    if (issuer.identity != attempt.initialService ||
        issuer.PendingImmediateCohortRoot() != attempt.root ||
        issuer.invocationGeneration != attempt.initialInvocationGeneration) return;

    // A Sound can issue the lane for a sibling Queue. Only the Queue owns
    // the filing and can discharge its timing while a reader holds the lane.
    auto* queue = issuer.queueMode ? &issuer : engine.ResolveInitialSoundQueueParticipant(attempt);
    if (queue == nullptr || !queue->queueMode || !queue->HasFeatureArrays()) return;
    const auto& filing = queue->QueueFiling();
    const auto* bank = filing.queueSuccessorProgramBank;
    if (bank != nullptr && bank->chain.recorded && QueueChainMatchesFiling(*bank, filing) &&
        engine.IsOriginalQueueFilingSelected(*queue))
        queue->queueTimingFinalized = true;
}

// A public Stop advances the wrapper epoch while its original child lane
// still owes a receipt. Only that exact cancelled wrapper may supply the
// original epoch. All other parts of the entry must still match.
static bool RestoreStoppedInvocationEpoch(harken::Engine& engine,
    const harken::EnginePlayableServiceRow& root, harken::FrontierOwnerIdentity& owner) noexcept {
    auto parent = root.parentService;
    for (std::size_t depth = 0; parent.Valid() && depth < engine.playableServices.size(); ++depth) {
        const auto* row = engine.ResolvePlayableService(parent);
        if (row == nullptr || row->invocation != root.invocation ||
            row->invocationGeneration != root.invocationGeneration) return false;
        if (row->ownerInstance == owner.invocation) {
            if (row->phase != harken::EnginePlayableStartPhase::Cancelling ||
                row->controlLifecycle != harken::PlayableControlLifecycle::Cancelling ||
                row->controlReason != harken::PlayableControlReason::StopRequested ||
                row->ownerEpoch == 0 || row->ownerEpoch >= owner.invocationEpoch) return false;
            if (owner.parent == owner.invocation) owner.parentEpoch = row->ownerEpoch;
            owner.invocationEpoch = row->ownerEpoch;
            return true;
        }
        parent = row->parentService;
    }
    return false;
}

void ServiceImmediateLaneReceipts(harken::Engine& engine,
    std::uint64_t observedAudioSequence) noexcept {
    for (std::uint32_t index = 0; engine.activeImmediateEntryAttemptCount != 0 &&
         index < engine.immediateEntryAttempts.size();
         ++index) {
        auto& attempt = engine.immediateEntryAttempts[index];
        if (attempt.active && attempt.privateCleanupPhase !=
                harken::InitialQueuePrivateCleanupPhase::None &&
            attempt.privateCleanupPhase !=
                harken::InitialQueuePrivateCleanupPhase::Finished)
            (void)ServicePrivateInitialQueuePinGroupCleanup(engine, attempt);
    }
    engine.timelinePool.SettleInvalidatedImmediateLaneFrontiers(
        [](void* context, std::uint64_t root, std::uint32_t laneSlot,
           std::uint32_t laneGeneration) noexcept {
            const auto& engine = *static_cast<const harken::Engine*>(context);
            for (const auto& row : engine.playableServices) {
                const auto& receiver = row.privateImmediateEntry;
                if (receiver.Valid() && !receiver.commonPinsRetired && receiver.root == root &&
                    receiver.lane.slot == laneSlot && receiver.lane.generation == laneGeneration)
                    return true;
            }
            for (std::uint32_t index = 0;
                 index < engine.immediateEntryAttempts.size(); ++index) {
                const auto& attempt = engine.immediateEntryAttempts[index];
                if (attempt.active && attempt.root == root &&
                    attempt.privateCleanupPhase !=
                        harken::InitialQueuePrivateCleanupPhase::None &&
                    attempt.privateCleanupPhase !=
                        harken::InitialQueuePrivateCleanupPhase::Finished &&
                    attempt.lane.slot == laneSlot &&
                    attempt.lane.generation == laneGeneration) return true;
            }
            return false;
        }, &engine);
    if (engine.activeImmediateEntryAttemptCount == 0) return;
    for (std::uint32_t index = 0; index < engine.immediateEntryAttempts.size(); ++index) {
        auto& attempt = engine.immediateEntryAttempts[index];
        if (!attempt.active) continue;
        if (ServiceOriginalPlainReceipt(engine, attempt, observedAudioSequence)) continue;
        if (attempt.privateCleanupPhase !=
                harken::InitialQueuePrivateCleanupPhase::None &&
            attempt.privateCleanupPhase !=
                harken::InitialQueuePrivateCleanupPhase::Finished) continue;
        const bool privateCleanupFinished = attempt.privateCleanupPhase ==
            harken::InitialQueuePrivateCleanupPhase::Finished;
        if (attempt.producerAbortPending) {
            (void)ServiceAbortingVariableControlProducer(
                engine, attempt, observedAudioSequence);
            continue;
        }
        if (!attempt.lane.Valid()) {
            const harken::EngineFrontierAttemptToken producerToken{attempt.producerSlot, attempt.producerGeneration};
            auto* producer = FindFrontierAttempt(engine, producerToken);
            if (producer != nullptr && engine.OriginalPendingVariableGroupForReprepare(*producer, attempt) != nullptr)
                continue;
            if (attempt.queueFutureCount != 0u) {
                bool released = true;
                auto recordIndex = attempt.queueFutureHead;
                for (std::uint32_t child = 0; child < attempt.queueFutureCount; ++child) {
                    if (recordIndex >= engine.queueFutureRecords.size()) { released = false; break; }
                    auto& record = engine.queueFutureRecords[recordIndex];
                    if (!record.occupied || record.root != attempt.root ||
                        record.attemptGeneration != attempt.generation) { released = false; break; }
                    if (record.descriptor.Valid()) {
                        auto* activation = engine.decisions.ResolveFrontierActivation(record.coordinator);
                        harken::FrontierActivationReceipt receipt{};
                        auto read = activation == nullptr ? harken::FrontierReceiptRead::Stale :
                            activation->Read(record.descriptor.entry, observedAudioSequence, &receipt);
                        if (read == harken::FrontierReceiptRead::InFlight) {
                            harken::SchedulePageGroupView source{};
                            if (engine.timelinePool.ResolveScheduleGroupSliceProducer(record.sourceMember, &source) &&
                                source.lease != nullptr &&
                                source.lease->Capture().state == harken::AudioSliceState::SliceInvalidated) {
                                (void)activation->Cancel(record.descriptor.entry,
                                    harken::AudioSliceInvalidateReason::Cancel);
                                read = activation->Read(record.descriptor.entry, observedAudioSequence, &receipt);
                            }
                        }
                        if (read != harken::FrontierReceiptRead::Ready ||
                            !ReleaseQueueFutureFrontierBindings(engine, record, observedAudioSequence) ||
                            !engine.decisions.ReconcileFrontierActivation(record.coordinator,
                                record.descriptor.entry, observedAudioSequence, &receipt)) {
                            released = false; break;
                        }
                        // Preserve the exact final entry until real disposal.
                        record.descriptor.primary = {};
                    }
                    recordIndex = record.next;
                }
                if (!released || recordIndex != UINT32_MAX) continue;
            }
            if (attempt.queueContinuationCount != 0) {
                bool released = true;
                auto recordIndex = attempt.queueContinuationHead;
                for (std::uint32_t child = 0;
                     child < attempt.queueContinuationCount; ++child) {
                    if (recordIndex >= engine.queueContinuationRecords.size()) {
                        released = false;
                        break;
                    }
                    auto& record = engine.queueContinuationRecords[
                        recordIndex];
                    if (!record.descriptor.Valid()) {
                        recordIndex = record.next;
                        continue;
                    }
                    auto* activation = engine.decisions.ResolveFrontierActivation(
                        record.coordinator);
                    harken::FrontierActivationReceipt receipt{};
                    auto recordRead = activation == nullptr ?
                        harken::FrontierReceiptRead::Stale :
                        activation->Read(record.descriptor.entry,
                            observedAudioSequence, &receipt);
                    if (record.occupied && record.root == attempt.root &&
                        activation != nullptr && attempt.queueContinuationFailed &&
                        recordRead == harken::FrontierReceiptRead::InFlight &&
                        activation->Descriptor().entry == record.descriptor.entry) {
                        (void)activation->Cancel(record.descriptor.entry,
                            harken::AudioSliceInvalidateReason::Cancel);
                        recordRead = activation->Read(record.descriptor.entry,
                            observedAudioSequence, &receipt);
                    }
                    const bool recordReady = record.occupied &&
                        record.root == attempt.root && activation != nullptr &&
                        recordRead == harken::FrontierReceiptRead::Ready;
                    if (!recordReady ||
                        !ReleaseInitialFrontierBindings(engine,
                            record.descriptor.entry, observedAudioSequence)) {
                        released = false;
                        break;
                    }
                    if (!engine.decisions.ReconcileFrontierActivation(
                            record.coordinator, record.descriptor.entry,
                            observedAudioSequence, &receipt)) {
                        released = false;
                        break;
                    }
                    record.descriptor = {};
                    recordIndex = record.next;
                }
                if (!released || recordIndex != UINT32_MAX) continue;
                auto root = std::find_if(engine.playableServices.begin(),
                    engine.playableServices.end(), [&](const auto& member) {
                        return member.identity == attempt.initialService &&
                            member.PendingImmediateCohortRoot() == attempt.root;
                    });
                if (root != engine.playableServices.end() &&
                    root->frontierEntry.Valid() &&
                    !ReleaseInitialFrontierBindings(engine,
                        root->frontierEntry, observedAudioSequence)) continue;
            }
            const auto initialService = std::find_if(
                engine.playableServices.begin(), engine.playableServices.end(),
                [&](const auto& row) {
                    return row.identity == attempt.initialService &&
                        row.PendingImmediateCohortRoot() == attempt.root;
                });
            bool ownedRootFailure = false;
            if (!privateCleanupFinished && attempt.queueContinuationFailed &&
                attempt.producerSlot == UINT32_MAX &&
                attempt.QueueCoordinators().initialQueueCoordinator.Valid()) {
                harken::DecisionCommittedSnapshot decision{};
                if (!engine.decisions.CaptureCommitted(attempt.QueueCoordinators().initialQueueCoordinator, &decision)) continue;
                if (decision.participantCount == 0 && attempt.QueueCoordinators().initialQueueDescriptor.Valid()) {
                    if (!FailedRootQueueCoordinatorOwned(engine, attempt,
                            observedAudioSequence)) continue;
                    ownedRootFailure = true;
                }
            }
            const bool preHandoffFailure = ownedRootFailure || (
                attempt.queueContinuationFailed &&
                initialService != engine.playableServices.end() &&
                !initialService->frontierEntry.Valid());
            if (!privateCleanupFinished &&
                !(preHandoffFailure
                    ? ReleasePreHandoffCommittedInitialQueue(
                        engine, attempt, observedAudioSequence)
                    : ReleaseInitialQueueFrontierBindings(
                        engine, attempt, observedAudioSequence))) continue;
            if (!privateCleanupFinished && attempt.queueContinuationFailed &&
                attempt.queueContinuationQueue.Valid()) {
                harken::QueueInstanceSnapshot queue{};
                if (!engine.queueInstances.Capture(
                        attempt.queueContinuationQueue, &queue)) continue;
                const auto failureReason = attempt.laneFailureReason ==
                        harken::ActionTerminalReason::Capacity
                    ? harken::QueueFailureReason::Capacity
                    : attempt.laneFailureReason ==
                        harken::ActionTerminalReason::Deadline
                    ? harken::QueueFailureReason::Deadline
                    : harken::QueueFailureReason::TargetPreparationFailed;
                const auto invalidation = failureReason ==
                        harken::QueueFailureReason::Capacity
                    ? harken::ConditionalQueueActivation::InvalidatedCapacity
                    : failureReason == harken::QueueFailureReason::Deadline
                    ? harken::ConditionalQueueActivation::InvalidatedDeadline
                    : harken::ConditionalQueueActivation::InvalidatedIdentity;
                if (queue.pendingVersion != 0) {
                    if (!attempt.queueContinuationVersion.Valid() ||
                        !attempt.queueContinuationMemberDecision.Valid() ||
                        queue.pendingVersion !=
                            attempt.queueContinuationVersion.version) continue;
                    if (queue.world !=
                            attempt.QueueCoordinators().queueContinuationDescriptor.worldGeneration ||
                        queue.rootInstance !=
                            attempt.QueueCoordinators().queueContinuationDescriptor.entry.owner.child ||
                        !engine.queueInstances.ProvePendingConditionalIdentity(
                            attempt.queueContinuationQueue,
                            attempt.queueContinuationVersion,
                            attempt.queueContinuationMemberDecision)) continue;
                    if (queue.failurePhase ==
                            harken::QueueFailurePhase::Healthy) {
                        const auto result = engine.queueInstances.FailContainer(
                            attempt.queueContinuationQueue,
                            attempt.queueContinuationVersion,
                            invalidation, failureReason,
                            observedAudioSequence *
                                engine.config.blockFrames);
                        if (result !=
                                harken::QueueFailureDisposition::NewlyFailed &&
                            result !=
                                harken::QueueFailureDisposition::AlreadyFailed)
                            continue;
                    }
                    if (!engine.queueInstances.RetireConditionalForAbort(
                            attempt.queueContinuationQueue,
                            attempt.queueContinuationVersion,
                            attempt.queueContinuationMemberDecision)) continue;
                } else if (queue.failurePhase ==
                        harken::QueueFailurePhase::Healthy) {
                    const auto result =
                        engine.queueInstances.FailContainerBeforeConditional(
                            attempt.queueContinuationQueue, failureReason,
                            observedAudioSequence * engine.config.blockFrames);
                    if (result != harken::QueueFailureDisposition::NewlyFailed &&
                        result != harken::QueueFailureDisposition::AlreadyFailed)
                        continue;
                }
            }
            if (!ReleaseQueueContinuationReaderPins(
                    engine, attempt, observedAudioSequence) ||
                !ReleaseQueueFutureReaderPins(
                    engine, attempt, observedAudioSequence)) continue;
            if (!engine.CancelOriginalQueueLaneGroups(
                    attempt.root, observedAudioSequence)) continue;
            attempt.ClearQueuePrimaryGroups();
            if (!MarkQueueContinuationGroupsCancelled(engine, attempt) ||
                !MarkQueueFutureGroupsCancelled(engine, attempt))
                continue;
            if (!ReleaseInitialQueueCoordinator(engine, attempt)) continue;
            if (HasInitialQueueEntryDecisionOwners(engine, attempt.root) &&
                !ReleaseInitialQueueEntryDecisionOwners(engine,
                    attempt.root)) continue;
            if (privateCleanupFinished) {
                // Actual private rollback has returned every native reader.
                // Route its retained Queue through the normal native failure path.
                const auto& descriptor = attempt.QueueCoordinators().initialQueueDescriptor;
                auto* initial = engine.ResolvePlayableService(attempt.initialService,
                    descriptor.entry.owner.child, descriptor.entry.owner.childEpoch);
                if (initial == nullptr || initial->invocationGeneration != attempt.initialInvocationGeneration ||
                    !initial->BelongsToImmediateCohort(attempt.root) ||
                    !descriptor.Valid() || descriptor.entry.attempt != attempt.generation ||
                    descriptor.entry.owner.serviceSlot != initial->identity.slot ||
                    descriptor.entry.owner.serviceGeneration != initial->identity.generation ||
                    descriptor.entry.owner.child != initial->ownerInstance ||
                    descriptor.entry.owner.childEpoch != initial->ownerEpoch ||
                    descriptor.entry.owner.invocation != initial->rootInstance ||
                    descriptor.worldGeneration != initial->Invocation().worldGeneration ||
                    !engine.playablePartitions.Owns(initial->partition, initial->identity) ||
                    !attempt.privateInitialBindingsReleased ||
                    !attempt.privateInitialCoordinatorRolledBack ||
                    !attempt.privateInitialActivationCancelled ||
                    (attempt.QueueCoordinators().queueContinuationDescriptor.Valid() &&
                     (!attempt.privateContinuationBindingsReleased ||
                      !attempt.privateContinuationCoordinatorRolledBack ||
                      !attempt.privateContinuationActivationCancelled))) continue;
                const auto child = engine.playableInstances.Classify(initial->ownerInstance);
                const auto parent = engine.playableInstances.Classify(child.parent);
                const auto invocation = engine.playableInstances.Classify(initial->rootInstance);
                if (!child.live || child.scheduleEpoch != initial->ownerEpoch ||
                    child.parent != descriptor.entry.owner.parent ||
                    (child.parent == 0 ? descriptor.entry.owner.parentEpoch != 0 :
                     !parent.live || parent.scheduleEpoch != descriptor.entry.owner.parentEpoch) ||
                    !invocation.live ||
                    invocation.scheduleEpoch != descriptor.entry.owner.invocationEpoch) continue;
                if (engine.HasInitialSoundQueueCohort(attempt))
                    initial = engine.ResolveInitialSoundQueueParticipant(attempt);
                if (initial == nullptr || !initial->queueMode || !initial->queueInstance.Valid() ||
                    initial->QueuePayload().privateInitialQueueCurrent != nullptr ||
                    !engine.playablePartitions.Owns(initial->partition, initial->identity)) continue;
                harken::QueueInstanceSnapshot actualQueue{};
                if (!engine.queueInstances.Capture(initial->queueInstance, &actualQueue) ||
                    actualQueue.world != descriptor.worldGeneration ||
                    actualQueue.rootInstance != initial->ownerInstance ||
                    actualQueue.containerStableId != initial->QueueCheckpointKey().containerStableId ||
                    actualQueue.programSemanticFingerprint !=
                        initial->QueueCheckpointKey().programSemanticFingerprint) continue;
                bool voiceReceiptsReady = attempt.privateVoiceCount != 0 &&
                    attempt.privateVoiceCount <= attempt.privateVoices.size();
                for (std::uint32_t voice = 0; voice < attempt.privateVoiceCount &&
                     voiceReceiptsReady; ++voice) {
                    const auto& original = attempt.privateVoices[voice];
                    const auto fence = original.stopQueued ?
                        original.stopQueuedAudioSequence : original.capturedAudioSequence;
                    voiceReceiptsReady = original.rootArmComplete &&
                        engine.voices.ReleaseObserved(original.release) &&
                        engine.voices.Resolve(original.render) == nullptr &&
                        !engine.ledger.OwnerForRender(original.render).live &&
                        observedAudioSequence > fence;
                }
                if (!voiceReceiptsReady) continue;
                if (initial->queueAbortRequested) {
                    // This flag is published only after the native helper succeeds.
                    if (!initial->queueNaturalEnd ||
                        actualQueue.failurePhase == harken::QueueFailurePhase::Healthy) continue;
                } else {
                    if (initial->QueueFiling().queueConditional.Valid() &&
                        (!initial->QueueFiling().queueDecision.Valid() ||
                         !engine.queueInstances.ProvePendingConditionalIdentity(
                            initial->queueInstance, initial->QueueFiling().queueConditional,
                            initial->QueueFiling().queueDecision))) continue;
                    if (observedAudioSequence > UINT64_MAX / engine.config.blockFrames ||
                        !FailQueueForInvalidation(engine, *initial,
                            observedAudioSequence * engine.config.blockFrames,
                            harken::QueueFailureReason::TargetPreparationFailed,
                            harken::ConditionalQueueActivation::InvalidatedIdentity,
                            harken::PlayableControlReason::StartRefused)) continue;
                }
            }
            (void)attempt.gate.Abort(attempt.generation);
            (void)attempt.gate.Retire(attempt.generation);
            engine.SetImmediateEntryAttemptActive(attempt, false);
            attempt.root = 0;
            attempt.producerSlot = UINT32_MAX;
            attempt.producerGeneration = 0;
            ClearPrivateImmediateVcProducerChain(attempt);
            continue;
        }
        harken::ImmediateLaneObservation observation{};
        if (!engine.immediateActionLane.Observe(attempt.lane, &observation)) continue;
        if (observation.committed && !observation.missed && !observation.cancelled) {
            for (harken::Engine::PlayableCohortCursor cursor{};
                 auto* row = engine.NextOccupiedPlayableCohortService(attempt.root, &cursor);) {
                if (row->phase != harken::EnginePlayableStartPhase::PendingImmediateEntry ||
                    !row->pendingImmediateEntry || row->immediateLane.slot != attempt.lane.slot ||
                    row->immediateLane.generation != attempt.lane.generation) continue;
                harken::TimelineArmObservation start{};
                if (!engine.timelineArms.Observe(row->arm, &start) || start.startedBlockSequence == 0 ||
                    start.startedBlockSequence > observedAudioSequence || start.actualStartFrame == UINT64_MAX) continue;
                row->startFrame = start.actualStartFrame;
                row->pendingImmediateEntry = false;
                row->phase = harken::EnginePlayableStartPhase::Filed;
                RebasePendingImmediateStopIntents(engine, *row);
            }
        }
        const bool registered = observation.committed && engine.immediateActionLane.HasRegisteredEntries(
            attempt.lane.slot, attempt.lane.generation);
        if (registered && (!observation.complete ||
            !ReceivePrivateImmediateEntryTerminals(engine, attempt, observedAudioSequence))) continue;
        if (observation.protocolRefused && !registered &&
            !HasPublishedLaneValidationRefusal(
                engine, attempt, observedAudioSequence)) continue;
        if (observation.missed && attempt.laneFailureReason ==
                harken::ActionTerminalReason::None)
            attempt.laneFailureReason = observation.protocolRefused
                ? harken::ActionTerminalReason::RuntimeError
                : observation.arenaCapacityMissed
                ? harken::ActionTerminalReason::Capacity
                : harken::ActionTerminalReason::Deadline;
        if (!observation.committed) {
            if (attempt.privateVcProducerCount != 0) {
                bool pending = false;
                for (const auto& member : engine.playableServices)
                    pending |= member.PendingImmediateCohortRoot() == attempt.root &&
                        member.phase == harken::EnginePlayableStartPhase::PendingImmediateEntry &&
                        member.pendingImmediateEntry;
                if (!pending) {
                    attempt.producerAbortPending = true;
                    (void)ServiceAbortingRegisteredPrivateVcRoot(engine, attempt, observedAudioSequence);
                }
                continue;
            }
            const auto initialService = std::find_if(
                engine.playableServices.begin(), engine.playableServices.end(),
                [&](const auto& row) {
                    return row.identity == attempt.initialService &&
                        row.PendingImmediateCohortRoot() == attempt.root;
                });
            const auto* initialActivation =
                engine.decisions.ResolveFrontierActivation(
                    attempt.QueueCoordinators().initialQueueCoordinator);
            const bool preHandoffCommitted =
                attempt.QueueCoordinators().initialQueueCoordinator.Valid() &&
                initialService != engine.playableServices.end() &&
                !initialService->frontierEntry.Valid() &&
                initialActivation != nullptr &&
                initialActivation->State() !=
                    harken::FrontierReceiptState::Prepared &&
                !engine.decisions.IsOpen(attempt.QueueCoordinators().initialQueueCoordinator);
            if (preHandoffCommitted) {
                attempt.queueContinuationFailed = true;
                if (!ReleaseQueueContinuationReaderPins(
                        engine, attempt, observedAudioSequence) ||
                    !ReleaseQueueFutureReaderPins(
                        engine, attempt, observedAudioSequence) ||
                    !engine.immediateActionLane.Cancel(attempt.lane) ||
                    !engine.RetireOriginalImmediateEntryLane(attempt, observedAudioSequence)) continue;
                MarkPrivateImmediateEntryPinsRetired(engine, attempt.lane);
                attempt.lane = {};
                continue;
            }
            bool hasPendingMember = false;
            for (const auto& member : engine.playableServices)
                hasPendingMember = hasPendingMember ||
                    (member.PendingImmediateCohortRoot() == attempt.root &&
                     member.phase == harken::EnginePlayableStartPhase::PendingImmediateEntry &&
                     member.pendingImmediateEntry);
            if (hasPendingMember) continue;
            if (attempt.producerSlot == UINT32_MAX && attempt.QueueCoordinators().initialQueueCoordinator.Valid() &&
                !attempt.QueueCoordinators().initialQueueDescriptor.Valid()) {
                harken::DecisionCommittedSnapshot decision{};
                if (!engine.decisions.CaptureCommitted(attempt.QueueCoordinators().initialQueueCoordinator, &decision) ||
                    (decision.participantCount == 0 &&
                        !PrivateStoppedRootQueueCoordinatorReady(engine, attempt))) continue;
                if (decision.participantCount == 0) {
                    // Preserve the real private C0 until lane retirement succeeds.
                    if (!engine.immediateActionLane.Cancel(attempt.lane) ||
                        !engine.RetireOriginalImmediateEntryLane(attempt, observedAudioSequence)) continue;
                    MarkPrivateImmediateEntryPinsRetired(engine, attempt.lane);
                    attempt.lane = {};
                    if (!attempt.gate.Abort(attempt.generation)) continue;
                    // The aborted generation retains cancellation authority even
                    // if the caller releases the terminal firing before Pool disposal.
                    continue;
                }
            }
            if (attempt.producerSlot != UINT32_MAX) {
                attempt.producerAbortPending = true;
                (void)ServiceAbortingVariableControlProducer(
                    engine, attempt, observedAudioSequence);
                continue;
            }
            if (!ReleaseQueueContinuationReaderPins(
                    engine, attempt, observedAudioSequence) ||
                !ReleaseQueueFutureReaderPins(
                    engine, attempt, observedAudioSequence) ||
                !engine.CancelOriginalQueueLaneGroups(
                    attempt.root, observedAudioSequence)) continue;
            attempt.ClearQueuePrimaryGroups();
            if (!MarkQueueContinuationGroupsCancelled(engine, attempt) ||
                !MarkQueueFutureGroupsCancelled(engine, attempt))
                continue;
            if (!engine.immediateActionLane.Cancel(attempt.lane) ||
                !engine.RetireOriginalImmediateEntryLane(attempt, observedAudioSequence)) continue;
            MarkPrivateImmediateEntryPinsRetired(engine, attempt.lane);
            attempt.lane = {};
            if (!ReleaseInitialQueueCoordinator(engine, attempt)) continue;
            if (HasInitialQueueEntryDecisionOwners(engine, attempt.root) &&
                !ReleaseInitialQueueEntryDecisionOwners(engine,
                    attempt.root)) continue;
            // An already committed or missed gate needs retirement, not another abort.
            (void)attempt.gate.Abort(attempt.generation);
            if (!attempt.gate.Retire(attempt.generation)) {
                engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
                continue;
            }
            engine.SetImmediateEntryAttemptActive(attempt, false);
            attempt.root = 0;
            attempt.producerSlot = UINT32_MAX;
            attempt.producerGeneration = 0;
            ClearPrivateImmediateVcProducerChain(attempt);
            continue;
        }
        const bool laneInvalidated = observation.missed ||
            (observation.cancelled && !engine.HasSelectedOriginalQueueReplacement(attempt));
        const bool initialQueueContinuationFailed =
            attempt.QueueCoordinators().queueContinuationCoordinator.Valid() && laneInvalidated;
        bool variableControlQueuePending = false;
        bool variableControlQueueFailed = false;
        if (attempt.queueContinuationCount != 0 && observation.complete) {
            auto recordIndex = attempt.queueContinuationHead;
            for (std::uint32_t child = 0;
                 child < attempt.queueContinuationCount; ++child) {
                if (recordIndex >= engine.queueContinuationRecords.size()) {
                    variableControlQueueFailed = true;
                    break;
                }
                const auto& record = engine.queueContinuationRecords[
                    recordIndex];
                auto* activation = engine.decisions.ResolveFrontierActivation(
                    record.coordinator);
                harken::FrontierActivationReceipt receipt{};
                const auto read = activation == nullptr ? harken::FrontierReceiptRead::Stale :
                    activation->Read(record.descriptor.entry, observedAudioSequence, &receipt);
                // A completed lane may already include the next audio block.
                // Keep its members until this pass can observe their receipts.
                if (record.occupied && record.root == attempt.root &&
                    read == harken::FrontierReceiptRead::InFlight &&
                    activation->State() == harken::FrontierReceiptState::AudioFinal) {
                    variableControlQueuePending = true;
                } else if (!record.occupied || record.root != attempt.root ||
                    read != harken::FrontierReceiptRead::Ready ||
                    receipt.outcome != harken::FrontierReceiptOutcome::Applied) {
                    variableControlQueueFailed = true;
                }
                recordIndex = record.next;
            }
            if (recordIndex != UINT32_MAX) variableControlQueueFailed = true;
        }
        const auto stopOwner = std::find_if(engine.playableServices.begin(),
            engine.playableServices.end(), [&](const auto& row) {
                return row.identity == attempt.initialService &&
                    row.invocationGeneration == attempt.initialInvocationGeneration &&
                    row.BelongsToImmediateCohort(attempt.root);
            });
        const bool explicitStop = observation.cancelled && !observation.missed &&
            stopOwner != engine.playableServices.end() &&
            (stopOwner->controlReason == harken::PlayableControlReason::StopRequested ||
                stopOwner->pendingCancellationIntent == 1u);
        if (attempt.queueFutureCount != 0u && observation.complete) {
            auto recordIndex = attempt.queueFutureHead;
            for (std::uint32_t child = 0; child < attempt.queueFutureCount; ++child) {
                if (recordIndex >= engine.queueFutureRecords.size()) {
                    variableControlQueueFailed = true;
                    break;
                }
                const auto& record = engine.queueFutureRecords[recordIndex];
                auto* activation = engine.decisions.ResolveFrontierActivation(record.coordinator);
                harken::FrontierActivationReceipt receipt{};
                harken::DecisionCommittedSnapshot member{};
                harken::SchedulePageGroupView source{}, target{};
                auto read = activation == nullptr ? harken::FrontierReceiptRead::Stale :
                    activation->Read(record.descriptor.entry, observedAudioSequence, &receipt);
                const bool haveMember = engine.decisions.CaptureCommitted(record.memberDecision, &member);
                const auto* service = engine.ResolvePlayableService(record.service,
                    record.ownerInstance, record.ownerEpoch);
                const auto& entry = record.descriptor.entry;
                harken::SchedulePageGroupView prerequisite{};
                const auto* parentActivation = engine.decisions.ResolveFrontierActivation(record.parentEntry.coordinator);
                const bool retainedParent = record.parentEntry.Valid() &&
                    record.bindingArmPinEntry == record.parentEntry && record.parentPin.Valid() &&
                    record.parentPin.Owner() == &engine.decisions &&
                    SameCanonicalDecision(record.parentPin.Token(), record.parentEntry.coordinator) &&
                    parentActivation != nullptr && parentActivation->Descriptor().entry == record.parentEntry &&
                    record.prerequisiteMemberPin.Valid() &&
                    record.prerequisiteMemberPin.Identity() == record.prerequisiteMember &&
                    engine.timelinePool.ResolveScheduleGroupSliceProducer(record.prerequisiteMember, &prerequisite) &&
                    prerequisite.frontier != nullptr && prerequisite.frontier->Valid() &&
                    prerequisite.frontier->role == harken::FrontierGroupRole::EntryMember &&
                    prerequisite.frontier->entry == record.parentEntry &&
                    prerequisite.frontier->operation.group == record.prerequisiteMember &&
                    prerequisite.frontier->operation.owner.Valid() &&
                    prerequisite.frontier->operation.owner.invocation == record.parentEntry.owner.invocation &&
                    prerequisite.frontier->operation.owner.invocationEpoch == record.parentEntry.owner.invocationEpoch;
                harken::FrontierOwnerIdentity expectedOwner{};
                if (service != nullptr && retainedParent && stopOwner != engine.playableServices.end() &&
                    record.parentEntry.owner.serviceSlot == attempt.initialService.slot &&
                    record.parentEntry.owner.serviceGeneration == attempt.initialService.generation &&
                    record.parentEntry.owner.invocation == stopOwner->rootInstance) {
                    const auto& parent = prerequisite.frontier->operation.owner;
                    expectedOwner = {service->ownerInstance, service->ownerEpoch, parent.child,
                        parent.childEpoch, record.parentEntry.owner.invocation, record.parentEntry.owner.invocationEpoch,
                        service->identity.slot, service->identity.generation};
                }
                const bool fullIdentity = record.occupied && record.root == attempt.root &&
                    record.attemptGeneration == attempt.generation && record.descriptor.Valid() &&
                    entry.attempt == attempt.generation &&
                    SameCanonicalDecision(entry.coordinator, record.coordinator) &&
                    entry.owner.child == record.ownerInstance && entry.owner.childEpoch == record.ownerEpoch &&
                    entry.owner.serviceSlot == record.service.slot && entry.owner.serviceGeneration == record.service.generation &&
                    service != nullptr && service->BelongsToImmediateCohort(attempt.root) &&
                    expectedOwner.Valid() && entry.owner == expectedOwner &&
                    service->Invocation().worldGeneration == record.descriptor.worldGeneration &&
                    record.descriptor.primary == record.primaryGroup &&
                    activation != nullptr && activation->Descriptor().entry == entry &&
                    record.sourceMember.Exact() && record.targetMember.Exact() &&
                    SameCanonicalDecision(record.sourceMember.decision, record.memberDecision) &&
                    SameCanonicalDecision(record.targetMember.decision, record.memberDecision) &&
                    record.sourceMember.sliceIndex == 0u && record.targetMember.sliceIndex == 1u && haveMember &&
                    engine.timelinePool.ResolveScheduleGroupSliceProducer(record.sourceMember, &source) &&
                    engine.timelinePool.ResolveScheduleGroupSliceProducer(record.targetMember, &target) &&
                    source.lease != nullptr && target.lease != nullptr;
                if (fullIdentity && read == harken::FrontierReceiptRead::InFlight &&
                    (observation.cancelled || observation.missed)) {
                    // Settle the real cancellation before waiting on its final receipt.
                    const auto cancelled = activation->Cancel(entry,
                        observation.missed && !observation.protocolRefused
                        ? harken::AudioSliceInvalidateReason::Deadline : harken::AudioSliceInvalidateReason::Cancel);
                    read = cancelled == harken::FrontierCancelDisposition::Stale
                        ? harken::FrontierReceiptRead::Stale : activation->Read(entry, observedAudioSequence, &receipt);
                }
                if (record.occupied && record.root == attempt.root &&
                    record.attemptGeneration == attempt.generation && record.descriptor.Valid() &&
                    activation != nullptr && activation->Descriptor().entry == record.descriptor.entry &&
                    (read == harken::FrontierReceiptRead::InFlight ||
                     (haveMember && member.lastAudioSequence > observedAudioSequence))) {
                    variableControlQueuePending = true;
                    recordIndex = record.next;
                    continue;
                }
                if (fullIdentity && explicitStop && read == harken::FrontierReceiptRead::Ready &&
                    receipt.entry == entry &&
                    receipt.outcome == harken::FrontierReceiptOutcome::DefinitivelyNotApplied &&
                    receipt.reason == harken::FrontierReceiptReason::Cancelled &&
                    member.lastAudioSequence <= observedAudioSequence) {
                    recordIndex = record.next;
                    continue;
                }
                if (!record.occupied || record.root != attempt.root ||
                    record.attemptGeneration != attempt.generation || !record.descriptor.Valid() ||
                    activation == nullptr || !(activation->Descriptor().entry == record.descriptor.entry) ||
                    read != harken::FrontierReceiptRead::Ready ||
                    receipt.outcome != harken::FrontierReceiptOutcome::Applied ||
                    receipt.reason != harken::FrontierReceiptReason::None || receipt.audioSequence == 0 ||
                    !haveMember ||
                    member.sliceCount != 2u || member.consumedSlices != 2u ||
                    member.lastAudioSequence <= receipt.audioSequence ||
                    member.lastAudioSequence > observedAudioSequence ||
                    !engine.timelinePool.ResolveScheduleGroupSliceProducer(record.sourceMember, &source) ||
                    !engine.timelinePool.ResolveScheduleGroupSliceProducer(record.targetMember, &target) ||
                    source.lease == nullptr || target.lease == nullptr ||
                    source.lease->Capture().state != harken::AudioSliceState::SliceApplied ||
                    target.lease->Capture().state != harken::AudioSliceState::SliceApplied ||
                    observation.missed || (observation.cancelled && !explicitStop))
                    variableControlQueueFailed = true;
                recordIndex = record.next;
            }
            if (recordIndex != UINT32_MAX) variableControlQueueFailed = true;
        }
        if (variableControlQueuePending) continue;
        attempt.queueContinuationFailed =
            attempt.queueContinuationFailed ||
            initialQueueContinuationFailed || variableControlQueueFailed;
        if (laneInvalidated && (attempt.QueueCoordinators().initialQueueCoordinator.Valid() ||
            attempt.QueueCoordinators().queueContinuationCoordinator.Valid())) {
            const auto cancelEntry = [&](harken::DecisionToken coordinator,
                    const harken::FrontierActivationDescriptor& descriptor) {
                if (!coordinator.Valid() || !descriptor.Valid()) return true;
                auto* activation = engine.decisions.ResolveFrontierActivation(
                    coordinator);
                if (activation == nullptr ||
                    !(activation->Descriptor().entry == descriptor.entry))
                    return false;
                harken::FrontierActivationReceipt receipt{};
                const auto read = activation->Read(descriptor.entry,
                    observedAudioSequence, &receipt);
                if (read == harken::FrontierReceiptRead::Stale) return false;
                if (read == harken::FrontierReceiptRead::Ready) return true;
                const auto result = activation->Cancel(descriptor.entry,
                    observation.missed && !observation.protocolRefused
                        ? harken::AudioSliceInvalidateReason::Deadline
                        : harken::AudioSliceInvalidateReason::Cancel);
                return result != harken::FrontierCancelDisposition::Stale;
            };
            if (!cancelEntry(attempt.QueueCoordinators().initialQueueCoordinator,
                    attempt.QueueCoordinators().initialQueueDescriptor) ||
                !cancelEntry(attempt.QueueCoordinators().queueContinuationCoordinator,
                    attempt.QueueCoordinators().queueContinuationDescriptor)) {
                engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
                continue;
            }
        }
        if (observation.missed || initialQueueContinuationFailed ||
            variableControlQueueFailed) {
            for (auto& member : engine.playableServices) {
                if (member.PendingImmediateCohortRoot() != attempt.root ||
                    member.phase == harken::EnginePlayableStartPhase::Free ||
                    member.phase == harken::EnginePlayableStartPhase::Cancelling) continue;
                if (PrivateImmediateEntryStopPending(member)) continue;
                if (!observation.applied &&
                    !initialQueueContinuationFailed &&
                    !observation.protocolRefused &&
                    !HasFixedImmediateSoundCohort(engine, attempt.root)) {
                    member.phase = harken::EnginePlayableStartPhase::PendingImmediateEntry;
                    member.pendingImmediateEntry = true;
                    SetPendingImmediateEntryWork(engine, member, true);
                    member.pendingImmediateRetry = true;
                } else {
                    member.phase = harken::EnginePlayableStartPhase::Cancelling;
                    member.controlLifecycle = harken::PlayableControlLifecycle::FailingSourceActive;
                    member.controlReason = observation.missed &&
                        !observation.protocolRefused
                        ? harken::PlayableControlReason::Deadline
                        : harken::PlayableControlReason::StartRefused;
                    member.Invocation().actionTerminalResult =
                        observation.missed && !observation.protocolRefused
                            ? VN_BACKPRESSURE
                                           : VN_RUNTIME_RECREATE_REQUIRED;
                    member.Invocation().actionTerminalReason =
                        observation.missed && !observation.protocolRefused
                            ? attempt.laneFailureReason
                            : harken::ActionTerminalReason::RuntimeError;
                    if ((initialQueueContinuationFailed ||
                         variableControlQueueFailed) && member.queueMode) {
                        member.queueAbortRequested = true;
                        member.queueNaturalEnd = true;
                        member.pendingFutureCount = 0;
                        (void)AbortTimelineArm(engine,
                            member.QueueFiling().queueSuccessorArm);
                        for (std::uint32_t arm = 0;
                             arm < member.QueueFiling().queueTransitionGroupArmCount;
                             ++arm)
                            (void)AbortTimelineArm(engine,
                                member.QueueFiling().queueTransitionGroupArms[arm]);
                        const auto successor =
                            member.QueuePayload().queueSuccessorRenderHandle;
                        if (successor != 0 &&
                            engine.voices.IsAlive(successor) &&
                            !engine.ledger.IsTerminating(successor)) {
                            harken::CommandRecord stop{};
                            stop.opcode = harken::kOpcodeStop;
                            stop.payload.stop.handle = successor;
                            if (engine.commands.TryPush(stop))
                                engine.ledger.MarkTerminating(successor);
                        }
                    }
                }
                bool allStopsIssued = true;
                for (std::uint32_t leaf = 0; leaf < std::max(1u, member.scheduleLeafCount); ++leaf) {
                    std::size_t logicalSlot = 0;
                    std::size_t physicalSlot = 0;
                    if (member.scheduleLeafCount > 1u &&
                        !ResolveImmediateInitialMemberSlots(
                            engine, member, leaf, &logicalSlot, &physicalSlot)) {
                        allStopsIssued = false;
                        continue;
                    }
                    const auto arm = member.scheduleLeafCount > 1u
                        ? engine.ReadPlayableMember(physicalSlot).arm : member.arm;
                    const auto render = member.scheduleLeafCount > 1u
                        ? engine.ReadPlayableMember(physicalSlot).render : member.renderHandle;
                    (void)AbortTimelineArm(engine, arm);
                    for (std::uint32_t sourceIndex = 0; sourceIndex < engine.sourceTerminals.Capacity(); ++sourceIndex) {
                        auto* source = engine.sourceTerminals.At(sourceIndex);
                        if (source->occupied && source->render == render)
                            source->retryAfterMissedEntry =
                                member.phase == harken::EnginePlayableStartPhase::
                                    PendingImmediateEntry &&
                                member.pendingImmediateRetry;
                    }
                    if (engine.voices.IsAlive(render) && !engine.ledger.IsTerminating(render)) {
                        harken::CommandRecord stop{};
                        stop.opcode = harken::kOpcodeStop;
                        stop.payload.stop.handle = render;
                        if (engine.commands.TryPush(stop)) engine.ledger.MarkTerminating(render);
                        else allStopsIssued = false;
                    }
                }
                member.pendingImmediateRetryStopIssued = allStopsIssued;
            }
        }
        if (observation.committed && !observation.missed &&
            !observation.cancelled) {
            const bool hasTimingOnlyCurrent = std::any_of(
                engine.playableServices.begin(), engine.playableServices.end(),
                [&](const auto& member) {
                    return member.PendingImmediateCohortRoot() == attempt.root &&
                        IsInitialQueueTimingOnlyCurrent(member);
                });
            if (hasTimingOnlyCurrent) {
                auto root = std::find_if(engine.playableServices.begin(),
                    engine.playableServices.end(), [&](const auto& member) {
                        return member.identity == attempt.initialService &&
                            member.invocationGeneration == attempt.initialInvocationGeneration &&
                            member.BelongsToImmediateCohort(attempt.root);
                    });
                harken::FrontierReceiptRead read =
                    harken::FrontierReceiptRead::Stale;
                harken::FrontierActivationReceipt receipt{};
                bool plainApplied = false;
                bool ancestorStopped = false;
                if (root != engine.playableServices.end() &&
                    HasPlainInitialQueueCurrentLane(attempt, *root)) {
                    bool exact = engine.timelinePool.CaptureImmediateLaneCohortGroups(
                        attempt.root, engine.initialQueueLaneGroupsScratch.data(),
                        engine.initialQueueLaneGroupsScratch.size()) == 0;
                    bool started = false;
                    std::uint32_t currents = 0;
                    for (const auto& current : engine.playableServices) {
                        if (current.PendingImmediateCohortRoot() != attempt.root ||
                            !IsInitialQueueTimingOnlyCurrent(current)) continue;
                        ++currents;
                        exact = ProvePlainInitialQueueCurrentStart(engine, attempt,
                            *root, current, observedAudioSequence, &started) && exact;
                    }
                    if (exact && currents == 1) {
                        plainApplied = observation.complete && observation.applied &&
                            !observation.protocolRefused && started;
                        read = plainApplied ? harken::FrontierReceiptRead::Ready
                            : harken::FrontierReceiptRead::InFlight;
                    }
                } else if (root != engine.playableServices.end() &&
                    root->frontierEntry.Valid()) {
                    auto expectedOwner = NativeEntryOwnerIdentity(engine, *root);
                    if (expectedOwner.Valid() && root->frontierEntry.owner != expectedOwner)
                        ancestorStopped = RestoreStoppedInvocationEpoch(engine, *root, expectedOwner);
                    auto* activation = engine.decisions.ResolveFrontierActivation(
                        root->frontierEntry.coordinator);
                    if (expectedOwner.Valid() && root->frontierEntry.owner == expectedOwner &&
                        activation != nullptr &&
                        activation->Descriptor().entry == root->frontierEntry)
                        read = activation->Read(root->frontierEntry,
                            observedAudioSequence, &receipt);
                }
                const bool applied = plainApplied || (read == harken::FrontierReceiptRead::Ready &&
                    receipt.entry == root->frontierEntry &&
                    receipt.outcome == harken::FrontierReceiptOutcome::Applied &&
                    receipt.audioSequence != 0 &&
                    receipt.reason == harken::FrontierReceiptReason::None);
                if (read == harken::FrontierReceiptRead::Stale)
                    engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
                if (read != harken::FrontierReceiptRead::InFlight) {
                    for (auto& member : engine.playableServices) {
                        if (member.PendingImmediateCohortRoot() != attempt.root ||
                            !IsInitialQueueTimingOnlyCurrent(member)) continue;
                        const bool stopIntent = ancestorStopped ||
                            root == engine.playableServices.end() ||
                            root->pendingCancellationIntent != 0 ||
                            member.pendingCancellationIntent != 0 ||
                            root->phase == harken::EnginePlayableStartPhase::Cancelling ||
                            member.phase == harken::EnginePlayableStartPhase::Cancelling ||
                            root->controlReason ==
                                harken::PlayableControlReason::StopRequested ||
                            member.controlReason ==
                                harken::PlayableControlReason::StopRequested;
                        if (stopIntent) continue;
                        if (applied) {
                            member.queueTimingFinalized = true;
                        } else {
                            member.phase = harken::EnginePlayableStartPhase::Cancelling;
                            member.controlLifecycle =
                                harken::PlayableControlLifecycle::FailingSourceActive;
                            member.controlReason =
                                receipt.reason == harken::FrontierReceiptReason::Deadline
                                    ? harken::PlayableControlReason::Deadline
                                    : harken::PlayableControlReason::StartRefused;
                            member.queueAbortRequested = true;
                        }
                    }
                }
                if (read == harken::FrontierReceiptRead::InFlight) continue;
            }
        }
        if (!observation.complete) continue;
        bool initialQueueApplied = false;
        const bool initialQueue = attempt.producerSlot == UINT32_MAX &&
            attempt.QueueCoordinators().initialQueueCoordinator.Valid();
        if (initialQueue) {
            const auto* activation = engine.decisions.ResolveFrontierActivation(
                attempt.QueueCoordinators().initialQueueCoordinator);
            harken::FrontierActivationReceipt receipt{};
            if (activation == nullptr ||
                !(activation->Descriptor().entry ==
                  attempt.QueueCoordinators().initialQueueDescriptor.entry)) {
                engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
                continue;
            }
            const auto read = activation->Read(attempt.QueueCoordinators().initialQueueDescriptor.entry,
                observedAudioSequence, &receipt);
            // Audio can finish after this service pass captured its completion fence.
            if (read == harken::FrontierReceiptRead::InFlight) continue;
            if (read != harken::FrontierReceiptRead::Ready) {
                engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
                continue;
            }
            initialQueueApplied = receipt.outcome ==
                harken::FrontierReceiptOutcome::Applied &&
                !observation.missed;
            // Both the early settlement and the one after retirement rely on this proof.
            if (initialQueueApplied && !MatchesPendingInitialQueueReceipts(engine, attempt)) {
                engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
                continue;
            }
            if (initialQueueApplied && !attempt.queueContinuationFailed &&
                !observation.protocolRefused && !observation.cancelled)
                FinalizeAppliedQueueTiming(engine, attempt);
        }
        harken::EnginePlayableServiceRow* plainRetryResource = nullptr;
        harken::EnginePlainInitialRetryRetirement retiredPlain{};
        if (observation.missed && !observation.applied && !observation.protocolRefused && !observation.cancelled) {
            auto plainRoot = std::find_if(engine.playableServices.begin(), engine.playableServices.end(),
                [&](const auto& candidate) {
                    return candidate.identity == attempt.initialService && candidate.InvocationValid() &&
                        candidate.invocationGeneration == attempt.initialInvocationGeneration &&
                        candidate.PendingImmediateCohortRoot() == attempt.root;
                });
            if (plainRoot != engine.playableServices.end() && HasPlainInitialQueueCurrentLane(attempt, *plainRoot)) {
                auto* resource = ResolvePlainInitialForwardedResource(engine, *plainRoot, true, true);
                if (resource != nullptr && resource->pendingImmediateRetry && resource->frontierArmPin.Valid() &&
                    HasSingleInitialQueueCurrent(*resource) &&
                    harken::IsBoundKnownCompletionPredicate(resource->QueuePayload().queueCurrentCompletion) &&
                    resource->QueuePayload().queueCurrentScheduleBase < engine.PlayableMemberCount()) {
                    const auto& physical = engine.ReadPlayableMember(resource->QueuePayload().queueCurrentScheduleBase).completion;
                    retiredPlain = {attempt.lane, PlayableServiceReference(*plainRoot),
                        PlayableServiceReference(*resource), attempt.root, resource->arm,
                        resource->QueuePayload().queueCurrentOccurrence, physical.source,
                        resource->QueuePayload().queueCurrentCompletion.owner, resource->QueuePayload().queueCurrentCompletion.program};
                    plainRetryResource = resource;
                }
            }
        }
        if (!engine.RetireOriginalImmediateEntryLane(attempt,
                observedAudioSequence)) continue;
        if (plainRetryResource != nullptr) plainRetryResource->plainInitialRetryRetirement = retiredPlain;
        MarkPrivateImmediateEntryPinsRetired(engine, attempt.lane);
        for (auto& member : engine.playableServices) {
            if (member.immediateLane.slot == attempt.lane.slot &&
                member.immediateLane.generation == attempt.lane.generation)
                member.immediateLane = {};
            if (attempt.originalLaneDemand.groups == 0 && attempt.originalLaneDemand.members == 0 &&
                attempt.entryEventCount == 1 && !attempt.QueueCoordinators().initialQueueCoordinator.Valid() &&
                member.PendingImmediateCohortRoot() == attempt.root &&
                HasSingleInitialQueueCurrent(member) && member.frontierArmPin.Valid() &&
                !member.pendingImmediateRetry &&
                !member.frontierArmPin.Release(observedAudioSequence))
                engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
        }
        attempt.lane = {};
        if (initialQueue) {
            auto root = std::find_if(engine.playableServices.begin(),
                engine.playableServices.end(), [&](const auto& member) {
                    return member.identity == attempt.initialService &&
                        member.PendingImmediateCohortRoot() == attempt.root;
                });
            if (root == engine.playableServices.end()) {
                engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
                continue;
            }
            if (initialQueueApplied) {
                root->queueTimingFinalized = true;
                for (auto& member : engine.playableServices) {
                    if (!member.queueTimingPending ||
                        member.PendingImmediateCohortRoot() != attempt.root)
                        continue;
                    if (member.QueueFiling().queueSuccessorProgramBank != nullptr)
                        member.QueueFiling().queueSuccessorProgramBank->published = true;
                    member.queueTimingFinalized = true;
                }
            } else {
                for (auto& member : engine.playableServices) {
                    if (!member.queueTimingPending ||
                        member.PendingImmediateCohortRoot() != attempt.root)
                        continue;
                    member.phase = harken::EnginePlayableStartPhase::Cancelling;
                    member.controlLifecycle =
                        harken::PlayableControlLifecycle::FailingSourceActive;
                    member.controlReason =
                        harken::PlayableControlReason::StartRefused;
                }
            }
        }
        if (attempt.queueContinuationCount != 0 || attempt.queueFutureCount != 0) {
            auto root = std::find_if(engine.playableServices.begin(),
                engine.playableServices.end(), [&](const auto& member) {
                    return member.identity == attempt.initialService &&
                        member.PendingImmediateCohortRoot() == attempt.root;
                });
            if (root == engine.playableServices.end()) {
                engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
                continue;
            }
            if (!attempt.queueContinuationFailed && !observation.cancelled && !observation.missed) {
                root->queueTimingFinalized = true;
                for (auto& member : engine.playableServices) {
                    if (!member.queueTimingPending ||
                        member.PendingImmediateCohortRoot() != attempt.root)
                        continue;
                    if (member.QueueFiling().queueSuccessorProgramBank != nullptr)
                        member.QueueFiling().queueSuccessorProgramBank->published = true;
                    member.queueTimingFinalized = true;
                }
            }
        }
    }
}

} // namespace harken_api
