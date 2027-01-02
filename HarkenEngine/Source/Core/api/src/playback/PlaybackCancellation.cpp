#include "PlaybackCancellation.h"

#include <harken/Harken.h>
#if HARKEN_ENGINE_DEV
#include <harken/HarkenDevelopment.h>
#endif

#include "../CallbackByteSource.h"
#include "../Engine.h"
#include "../EngineNativeBackingEnvelope.h"
#include "../HarkenApiInternal.h"
#include "../PlayableRuntime.h"
#include "../PrivateVcPageCohortFaultForTest.h"
#include "../TopologySlotPlan.h"
#include "../action/ActionPublication.h"
#include "../action/ActionReservation.h"
#include "../action/ActionSelection.h"
#include "../action/ActionStop.h"
#include "../action/EntryOwnership.h"
#include "../action/ImmediatePlan.h"
#include "../container/ContainerSelection.h"
#include "../container/QueuePlayback.h"
#include "../container/QueueResources.h"
#include "../container/TraversalPlan.h"
#include "../playback/ChildHandoff.h"
#include "../schedule/LeafPreparation.h"
#include "FrontierOwnership.h"
#include "InitialAttempts.h"
#include "PlaybackPreparation.h"
#include "PlaybackRetirement.h"
#include "PreparationContracts.h"
#include "ServicePreparation.h"
#include "StartPublication.h"
#include "StreamPreparation.h"
#include "VoiceInstallPlan.h"

#include "harken/media/ExternalMediaRoot.h"
#include "harken/render/BusActivityPlan.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cassert>
#include <cstddef>
#include <cstring>
#include <memory>
#include <optional>
#include <tuple>
#include <utility>

namespace harken_api {

void RecordDecisionMemberTombstone(
    harken::Engine& engine, harken::TimelineArmToken token,
    const harken::TimelineArmObservation& member) noexcept {
    if (!member.parentGroup.Valid() || member.state != harken::ArmState::Tombstoned ||
        member.tombstoneAudioSequence == 0) return;
    const auto decision = member.parentGroup.decision;
    const auto record = [&](harken::DecisionToken candidate, harken::ArmGroupToken group) {
        if (!group.Valid() || candidate.slot != decision.slot || candidate.generation != decision.generation) return;
        harken::ArmGroupSnapshot owner{};
        harken::ArmGroupMemberSnapshot exactMember{};
        if (!engine.armGroups.Capture(group, &owner) ||
            owner.parent.slot != decision.slot ||
            owner.parent.generation != decision.generation ||
            !engine.armGroups.CaptureMember(group, member.memberIndex, &exactMember) ||
            exactMember.token.slot != token.slot ||
            exactMember.token.generation != token.generation ||
            exactMember.token.renderSlot != token.renderSlot ||
            exactMember.token.renderGeneration != token.renderGeneration) return;
        (void)engine.armGroups.BeginRetire(group);
        [[maybe_unused]] const bool recorded = engine.armGroups.Tombstone(
            group, token, member.tombstoneAudioSequence);
#if defined(HARKEN_TEST_CORE_INJECTION)
        if (recorded && engine.armGroupTombstoneObservationHookForTest != nullptr) {
            harken::ArmGroupSnapshot snapshot{};
            harken::ArmGroupMemberSnapshot exact{};
            if (engine.armGroups.Capture(group, &snapshot) &&
                snapshot.state == harken::ArmGroupState::Retiring &&
                snapshot.parent.slot == decision.slot &&
                snapshot.parent.generation == decision.generation &&
                engine.armGroups.CaptureMember(group, member.memberIndex, &exact) &&
                exact.tombstoned && exact.token.slot == token.slot &&
                exact.token.generation == token.generation &&
                exact.token.renderSlot == token.renderSlot &&
                exact.token.renderGeneration == token.renderGeneration)
                engine.armGroupTombstoneObservationHookForTest(
                    engine, decision, group, token, member.memberIndex,
                    member.tombstoneAudioSequence,
                    engine.armGroupTombstoneObservationContextForTest);
        }
#endif
    };
    harken::DecisionCommittedSnapshot committed{};
    if (engine.decisions.CaptureCommitted(decision, &committed)) record(decision, committed.armGroup);
    if (decision.slot < engine.decisionRetirements.size()) {
        const auto& transferred = engine.decisionRetirements[decision.slot];
        record(transferred.decision, transferred.group);
    }
    for (const auto& row : engine.playableServices) {
        const auto recordFollowing = [&](const harken::EngineScheduleAggregateChild& child) noexcept {
            for (const auto& exit : child.sourceExits)
                if (exit->queueFollowingFiling != nullptr)
                    record(exit->queueFollowingFiling->queueDecision, exit->queueFollowingFiling->queueArmGroup);
        };
        if (row.scheduleAggregate != nullptr)
            for (const auto& cohort : row.scheduleAggregate->sourceCohorts)
                for (const auto& side : cohort->sides) record(side->decision, side->arms);
        if (row.scheduleTerminalChild != nullptr) recordFollowing(*row.scheduleTerminalChild);
        if (row.scheduleVariableChildren != nullptr)
            for (const auto& child : *row.scheduleVariableChildren) recordFollowing(child);
        if (row.HasFeatureArrays()) record(row.initialQueueEntryDecision, row.QueuePayload().queueInitialLaneArmGroup);
        // An initial Queue decision may still be Open when publication fails.
        // Its actual group can already be held in the current or arrival slot.
        if (row.HasFeatureArrays()) record(row.initialQueueEntryDecision, row.QueueFiling().queueArmGroup);
        if (row.HasFeatureArrays()) record(row.initialQueueEntryDecision, row.QueuePayload().queueArrivalArmGroup);
        if (row.HasFeatureArrays()) record(row.QueueFiling().queueDecision, row.QueueFiling().queueArmGroup);
        if (row.HasFeatureArrays()) record(row.queueArrivalDecision, row.QueuePayload().queueArrivalArmGroup);
        record(row.variableControlDiscreteDecision, row.variableControlDiscreteArmGroup);
        record(row.variableControlContinuousDecision, row.variableControlContinuousArmGroup);
        if (row.HasFeatureArrays()) {
            record(row.VariablePayload().variableControlRetargetDecision, row.VariablePayload().variableControlRetargetArmGroup);
            record(row.VariablePayload().variableControlDiscreteRetargetDecision, row.VariablePayload().variableControlDiscreteRetargetArmGroup);
        }
    }
}

bool CaptureRecordedMemberTombstone(harken::Engine& engine, harken::DecisionToken decision,
    harken::ArmGroupToken group, harken::TimelineArmToken token, std::uint64_t* sequence) noexcept {
    harken::ArmGroupSnapshot snapshot{};
    if (sequence == nullptr || !engine.armGroups.Capture(group, &snapshot) ||
        snapshot.parent.slot != decision.slot || snapshot.parent.generation != decision.generation ||
        snapshot.state != harken::ArmGroupState::Retiring || snapshot.maxTombstoneSequence == 0) return false;
    for (std::uint32_t index = 0; index < snapshot.memberCount; ++index) {
        harken::ArmGroupMemberSnapshot member{};
        if (engine.armGroups.CaptureMember(group, index, &member) && member.tombstoned &&
            member.token.slot == token.slot && member.token.generation == token.generation &&
            member.token.renderSlot == token.renderSlot && member.token.renderGeneration == token.renderGeneration) {
            *sequence = snapshot.maxTombstoneSequence;
            return true;
        }
    }
    return false;
}

bool DropTimelineArm(
    harken::Engine& engine, harken::TimelineArmToken token,
    std::uint64_t observedAudioSequence,
    const harken::EnginePlayableServiceRow* owner) noexcept {
    if (!token.Valid()) {
        return true;
    }
    if (const auto* source = engine.originalSourceSubmissions.Find(token)) {
        const auto phase = source->State();
        if (phase == harken::OriginalSourceSubmissionRegistry::Phase::Published ||
            phase == harken::OriginalSourceSubmissionRegistry::Phase::ConsumerOwned ||
            phase == harken::OriginalSourceSubmissionRegistry::Phase::CleanupPending) {
            // The actual queued owner now completes physical disposal and Core.
            return engine.timelineArms.RequestCancel(token);
        }
        if (!engine.originalSourceSubmissions.WithdrawUnpublished(token)) return false;
        // This native receipt exists only after the original unpublished range
        // was cancelled and its physical Voice really returned. No audio block
        // owned that Source, so its producer tombstone has no audio fence.
        if (engine.originalSourceSubmissions.OriginalUnpublishedDisposition(token) != nullptr)
            observedAudioSequence = 0;

    }
    if (!engine.ReturnOriginalSingleSourcePreparationAfterPhysicalRelease(token)) return false;
    if (!engine.ReturnPendingVariableLeafSourceAfterPhysicalRelease(token)) return false;
    // A schedule cohort is installed on a child service. Only the exact
    // standalone arm can rule out a cohort loan without a global lookup.
    const bool standalone = owner && owner->IsStandaloneSound() && !owner->scheduleCohortSource &&
        harken::OriginalSourceSubmissionRegistry::SameToken(owner->arm, token);
    if (!standalone && !engine.ReturnScheduleCohortSourceAfterPhysicalRelease(token)) return false;
    harken::ArmState state = harken::ArmState::Free;
    if (!engine.timelineArms.State(token, &state)) {
        return true;
    }
    // Voice starts installed into a committed-out scratch slot may still
    // retain a Prepared arm when a later batch-level validation refuses the
    // action. Release that producer reservation directly before applying the
    // published-arm cancellation protocol.
    if (state == harken::ArmState::Prepared) {
        return engine.timelineArms.CancelPrepared(token) ||
               !engine.timelineArms.State(token, &state);
    }
    bool ok = true;
    if (state != harken::ArmState::CancelRequested &&
        state != harken::ArmState::Tombstoned) {
        ok = AbortTimelineArm(engine, token);
        if (!ok && !engine.timelineArms.State(token, &state)) return true;
    }
    if (engine.timelineArms.State(token, &state) &&
        state != harken::ArmState::Tombstoned) {
        if (!engine.timelineArms.RequestCancelAppliedAudioSlice(token) &&
            (!engine.timelineArms.State(token, &state) ||
             state != harken::ArmState::CancelRequested)) {
            ok = false;
        }
    }
    if (engine.timelineArms.State(token, &state) &&
        state != harken::ArmState::Tombstoned) {
        if (!engine.timelineArms.Tombstone(token, observedAudioSequence) &&
            (!engine.timelineArms.State(token, &state) ||
             state != harken::ArmState::Tombstoned)) {
            ok = false;
        }
    }
    if (!engine.timelineArms.State(token, &state)) return true;
    if (state == harken::ArmState::Tombstoned) {
        harken::TimelineArmObservation member{};
        if (engine.timelineArms.Observe(token, &member)) RecordDecisionMemberTombstone(engine, token, member);
        (void)engine.timelineArms.Reclaim(token, observedAudioSequence);
        return true;
    }
    return false && ok;
}

bool IsPlayableServiceDescendant(
    harken::Engine& engine, const harken::EnginePlayableServiceRow& candidate,
    const harken::EnginePlayableServiceRow& owner) noexcept {
    const auto* current = &candidate;
    for (std::size_t depth = 0; depth < engine.playableServices.size() && current != nullptr; ++depth) {
        if (current == &owner) return true;
        current = current->parentService.Valid()
            ? engine.ResolvePlayableService(current->parentService) : nullptr;
    }
    return false;
}

bool MatchesPrivateVcProducerService(harken::Engine& engine,
    const harken::EnginePlayableServiceRow& candidate,
    const harken::EnginePlayableServiceRow& producer) noexcept {
    if (!producer.InvocationValid() || !candidate.InvocationValid() ||
        candidate.invocation != producer.invocation ||
        candidate.invocationGeneration != producer.invocationGeneration ||
        candidate.Invocation().actionFiring != producer.Invocation().actionFiring) return false;
    const auto* current = &candidate;
    for (std::size_t depth = 0; depth < engine.playableServices.size(); ++depth) {
        if (!current->InvocationValid() || current->invocation != producer.invocation ||
            current->invocationGeneration != producer.invocationGeneration) return false;
        if (current == &producer) return true;
        if (!current->parentService.Valid()) return false;
        current = engine.ResolvePlayableService(current->parentService);
        if (current == nullptr) return false;
    }
    return false;
}

bool CompleteDeferredPlayableCancellation(harken::Engine& engine,
    harken::EnginePlayableServiceRow& row, std::uint64_t observed) noexcept {
    if (!row.variableControlDeferredCancellation) return true;
    const auto identity = row.variableControlDeferredCancellationSlice;
    // A claimed slice can be aborted before application when its bucket loses
    // cancellation arbitration. It will never publish consumedSlices.
    if (engine.timelinePool.IsInvalidatedScheduleGroupAudioReadComplete(
            identity, row.variableControlDeferredCancellationReasonBit, observed)) {
        row.variableControlDeferredCancellation = false;
        row.variableControlDeferredCancellationSlice = {};
        row.variableControlDeferredCancellationReasonBit = 0;
        return true;
    }
    harken::DecisionCommittedSnapshot decision{};
    if (!engine.decisions.CaptureCommitted(identity.decision, &decision)) {
engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
        return false;
    }
    if (decision.sliceCount <= identity.sliceIndex || decision.consumedSlices <= identity.sliceIndex ||
        decision.lastAudioSequence <= identity.absoluteQuantum || observed < decision.lastAudioSequence)
        return false;
    if (decision.audioState != harken::AudioGroupState::Admitted &&
        decision.audioState != harken::AudioGroupState::AudioClaimed &&
        decision.audioState != harken::AudioGroupState::PostStartInvalidated) return false;
    harken::SchedulePageGroupView group{};
    if (engine.timelinePool.ResolveScheduleGroupSliceProducer(identity, &group)) {
        if (group.lease == nullptr) return false;
        const auto lease = group.lease->Capture();
        if (lease.state != harken::AudioSliceState::SliceApplied ||
            (lease.pendingReasonBits & row.variableControlDeferredCancellationReasonBit) == 0) return false;
        if (group.sourceControlCount != 0 && group.sourceControlCount < group.memberCount &&
            decision.transitionGate.Valid()) {
            harken::TransitionInstanceSnapshot gate{};
            if (!engine.transitionInstances.Capture(decision.transitionGate, &gate) ||
                gate.state != harken::TransitionAudibleGateState::Locked || observed <= gate.lockBlock) return false;
        }
        if (lease.invalidateAfterSlice) {
            harken::AudioSliceInvalidateReason reason{};
            if (!group.lease->ConsumePostSliceInvalidation(&reason)) return false;
        }
    } else if (decision.consumedSlices != decision.sliceCount ||
               decision.audioState == harken::AudioGroupState::AudioClaimed) {
        return false;
    }
    row.variableControlDeferredCancellation = false;
    row.variableControlDeferredCancellationSlice = {};
    row.variableControlDeferredCancellationReasonBit = 0;
    return true;
}

bool QueueChainOwnsDecision(const harken::EnginePlayableServiceRow& row, harken::DecisionToken decision) noexcept {
    for (auto* head : {row.HasFeatureArrays() ? row.QueueFiling().queueSuccessorProgramBank : nullptr,
                       row.HasFeatureArrays() ? row.QueuePayload().queueRetiringChain : nullptr})
    for (auto* bank = head; bank != nullptr; bank = bank->chain.following) {
        const auto& future = bank->chain;
        if (!future.recorded) continue;
        for (const auto owned : {future.decision, future.successorDecision})
            if (owned.Valid() && owned.slot == decision.slot && owned.generation == decision.generation) return true;
    }
    return false;
}

bool QueueChainOwnsRender(const harken::EnginePlayableServiceRow& row, VnVoiceHandle render,
    const harken::CompletionMutationBinding* binding) noexcept {
    for (auto* head : {row.HasFeatureArrays() ? row.QueueFiling().queueSuccessorProgramBank : nullptr,
                       row.HasFeatureArrays() ? row.QueuePayload().queueRetiringChain : nullptr})
    for (auto* bank = head; bank != nullptr; bank = bank->chain.following) {
        const auto& future = bank->chain;
        if (future.recorded && future.render == render && (binding == nullptr ||
            harken::SameCompletionMutationBinding(*binding, {future.occurrence, future.completion.owner}))) return true;
    }
    return false;
}

void RequestPlayableArmCancellation(harken::Engine& engine, harken::TimelineArmToken arm) noexcept {
    if (!AbortTimelineArm(engine, arm) && !engine.timelineArms.RequestCancelStartedVoice(arm))
        (void)engine.timelineArms.RequestCancelAppliedAudioSlice(arm);
}

QueueCancellationLeaseStatus DropLiveScheduleGroupMemberArms(
    harken::Engine& engine, std::uint64_t observedAudioSequence,
    bool ownedOnly, harken::EnginePlayableServiceRow* owner,
    bool reclaimArms,
    harken::AudioSliceInvalidateReason reason,
    bool guardOnly) noexcept {
    const auto rowOwnsDecision = [&](const harken::EnginePlayableServiceRow& row,
                                     harken::DecisionToken token) {
        const harken::DecisionToken owned[] = {
            row.frontierEntry.coordinator,
            row.HasFeatureArrays() ? row.QueueFiling().queueDecision : harken::DecisionToken{},
            row.queueSuccessorDecision,
            row.queueArrivalDecision,
            row.initialQueueEntryDecision,
            row.variableControlDiscreteDecision,
            row.variableControlContinuousDecision,
            row.HasFeatureArrays() ? row.VariablePayload().variableControlDiscreteRetargetDecision : harken::DecisionToken{},
            row.HasFeatureArrays() ? row.VariablePayload().variableControlRetargetDecision : harken::DecisionToken{},
        };
        for (const harken::DecisionToken candidate : owned) {
            if (candidate.Valid() && candidate.slot == token.slot &&
                candidate.generation == token.generation) {
                return true;
            }
        }
        if (QueueChainOwnsDecision(row, token)) return true;
        if (token.Valid() && token.slot < engine.decisionRetirements.size()) {
            const auto& transferred = engine.decisionRetirements[token.slot];
            if ((transferred.phase == harken::EngineDecisionOwnershipPhase::ActiveArrival ||
                 transferred.phase == harken::EngineDecisionOwnershipPhase::ActiveSource) &&
                transferred.rootInstance != 0 && transferred.rootScheduleEpoch != 0 &&
                transferred.decision.slot == token.slot &&
                transferred.decision.generation == token.generation &&
                ((transferred.rootInstance == row.ownerInstance &&
                  transferred.rootScheduleEpoch == row.ownerEpoch) ||
                 (transferred.rootInstance == row.Invocation().variableControlOuterRootInstance &&
                  transferred.rootScheduleEpoch == row.Invocation().variableControlOuterRootEpoch))) {
                return true;
            }
        }
        return false;
    };
    if (owner != nullptr && owner->variableControlDeferredCancellation)
        return QueueCancellationLeaseStatus::Deferred;
    const auto ownsDecision = [&](harken::DecisionToken token) {
        if (!ownedOnly || owner == nullptr || !token.Valid()) {
            return !ownedOnly && token.Valid();
        }
        for (const harken::EnginePlayableServiceRow& candidate :
             engine.playableServices) {
            if (candidate.phase == harken::EnginePlayableStartPhase::Free) {
                continue;
            }
            if (IsPlayableServiceDescendant(engine, candidate, *owner) &&
                rowOwnsDecision(candidate, token)) {
                return true;
            }
        }
        return false;
    };
    auto& groups = engine.timelineGroupCaptureScratch;
    const std::size_t captured = engine.timelinePool.CaptureLiveScheduleGroups(
        groups.data(), groups.size());
    if (captured > groups.size()) {
engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
        return QueueCancellationLeaseStatus::Failed;
    }
    // Ring order is not dependency order when a Decision crosses the wrap.
    std::sort(groups.begin(), groups.begin() + captured, [](const auto& a, const auto& b) {
        return std::tie(a.identity.decision.slot, a.identity.decision.generation, a.identity.sliceIndex) <
            std::tie(b.identity.decision.slot, b.identity.decision.generation, b.identity.sliceIndex);
    });
#if defined(HARKEN_TEST_CORE_INJECTION)
    if (engine.cancellationPrescanHookForTest != nullptr)
        engine.cancellationPrescanHookForTest(engine, engine.cancellationPrescanContextForTest);
#endif
    for (std::size_t index = 0; index < captured; ++index) {
        const auto& group = groups[index];
        if (ownedOnly && !ownsDecision(group.identity.decision)) continue;
        // Open, cancelled and retired decisions cannot be claimed by audio.
        // Their pool rows still need cancellation before shared arms move.
        if (!engine.decisions.Contains(group.identity.decision) ||
            engine.decisions.IsOpen(group.identity.decision) ||
            engine.decisions.IsCancelled(group.identity.decision)) {
            if (group.lease == nullptr) return QueueCancellationLeaseStatus::Failed;
            const auto disposition = group.lease->Invalidate(reason);
            if (disposition != harken::AudioSliceInvalidateDisposition::InvalidatedReady &&
                disposition != harken::AudioSliceInvalidateDisposition::AlreadyInvalidated)
                return QueueCancellationLeaseStatus::Failed;
            continue;
        }
        harken::DecisionCommittedSnapshot decision{};
        harken::SchedulePageGroupView checked{};
        if (group.lease == nullptr || !engine.decisions.CaptureCommitted(group.identity.decision, &decision) ||
            !decision.pages.Valid() || group.identity.sliceIndex >= decision.sliceCount ||
            !engine.timelinePool.ResolveScheduleGroupSliceProducer(group.identity, &checked) ||
            checked.lease != group.lease || checked.members != group.members) {
            return QueueCancellationLeaseStatus::Failed;
        }
        if (group.identity.sliceIndex >= decision.consumedSlices) {
            for (std::uint16_t prior = decision.consumedSlices; prior < group.identity.sliceIndex; ++prior) {
                const bool found = std::any_of(groups.begin(), groups.begin() + index, [&](const auto& candidate) {
                    return candidate.identity.decision.slot == group.identity.decision.slot &&
                        candidate.identity.decision.generation == group.identity.decision.generation &&
                        candidate.identity.sliceIndex == prior;
                });
                if (!found) {
                    return QueueCancellationLeaseStatus::Failed;
                }
            }
        }
        const auto disposition = group.lease->Invalidate(reason);
        const bool appliedWithoutCompletedBlock =
            disposition == harken::AudioSliceInvalidateDisposition::AppliedNeedsLifecycle &&
            (decision.consumedSlices <= group.identity.sliceIndex ||
             decision.lastAudioSequence <= group.identity.absoluteQuantum ||
             engine.mixer.BlocksRendered() < decision.lastAudioSequence);
        if (disposition == harken::AudioSliceInvalidateDisposition::DeferredAfterClaim || appliedWithoutCompletedBlock) {
            if (owner != nullptr) {
                if (owner->variableControlDeferredCancellation) return QueueCancellationLeaseStatus::Deferred;
                owner->variableControlDeferredCancellationSlice = group.identity;
                owner->variableControlDeferredCancellationReasonBit = 1u << static_cast<unsigned>(reason);
                owner->variableControlDeferredCancellation = true;
            }
            return QueueCancellationLeaseStatus::Deferred;
        }
        if (disposition == harken::AudioSliceInvalidateDisposition::InvalidReason)
            return QueueCancellationLeaseStatus::Failed;
    }
    if (guardOnly) return QueueCancellationLeaseStatus::Clear;
    // No shared member is touched before all owned Decisions win arbitration.
    for (std::size_t index = 0; index < captured; ++index) {
        const auto& group = groups[index];
        if (ownedOnly && !ownsDecision(group.identity.decision)) continue;
        if (group.members == nullptr) {
            continue;
        }
        for (std::uint16_t member = 0; member < group.memberCount; ++member) {
            if (reclaimArms) {
                const auto arm = group.members[member];
                const auto render = (static_cast<std::uint64_t>(arm.renderGeneration) << 32) | arm.renderSlot;
                const auto* voice = engine.voices.Resolve(render);
                if (voice != nullptr && voice->timelineGated &&
                    !engine.voices.CancelTimelineBinding(arm.renderSlot, arm.renderGeneration))
                    return QueueCancellationLeaseStatus::Deferred;
                DropTimelineArm(engine, group.members[member],
                                observedAudioSequence);
            } else {
                // The slice lease has released its whole-slice claim. Audible
                // voices still require the owner's Stop command and release fence.
                RequestPlayableArmCancellation(engine, group.members[member]);
            }
        }
    }
    return QueueCancellationLeaseStatus::Clear;
}

bool CanAbortQueueSourceArm(
    harken::Engine& engine,
    const harken::EnginePlayableServiceRow& row) noexcept {
    for (std::uint32_t index = 0;
         index < row.QueueFiling().queueSourceControlArmCount; ++index) {
        harken::TimelineArmObservation arm{};
        if (!engine.timelineArms.Observe(
                row.QueueFiling().queueTransitionGroupArms[index], &arm) ||
            arm.state != harken::ArmState::AudioClaimed) {
            continue;
        }
        harken::TransitionInstanceSnapshot transition{};
        if (!row.QueueFiling().queueTransition.Valid() ||
            !engine.transitionInstances.Capture(
                row.QueueFiling().queueTransition, &transition) ||
            transition.state !=
                harken::TransitionAudibleGateState::Locked ||
            engine.mixer.BlocksRendered() <= transition.lockBlock) {
            return false;
        }
    }
    return true;
}

QueueCancellationLeaseStatus GuardQueueCancellationSlices(
    harken::Engine& engine,
    const harken::EnginePlayableServiceRow& row,
    harken::AudioSliceInvalidateReason reason,
    bool apply) noexcept {
    if (!row.queueContinuationPrepared ||
        !row.QueueFiling().queueDecisionCommitted ||
        !row.QueueFiling().queueDecision.Valid()) {
        return QueueCancellationLeaseStatus::Clear;
    }
    if (engine.config.blockFrames == 0) {
        return QueueCancellationLeaseStatus::Failed;
    }
    harken::DecisionCommittedSnapshot decision{};
    if (!engine.decisions.CaptureCommitted(row.QueueFiling().queueDecision, &decision) ||
        decision.sliceCount == 0 || decision.sliceCount > 2) {
        return QueueCancellationLeaseStatus::Failed;
    }

    // A same-key replacement retains its slices after removing the transition.
    // Read their exact pool identities instead of reconstructing them from fades.
    auto& groups = engine.timelineGroupCaptureScratch;
    const auto groupCount = engine.timelinePool.CaptureLiveScheduleGroups(groups.data(), groups.size());
    if (groupCount > groups.size()) return QueueCancellationLeaseStatus::Failed;
    for (std::size_t index = 0; index < groupCount; ++index) {
        const auto& group = groups[index];
        if ((group.identity.decision.slot != row.QueueFiling().queueDecision.slot ||
             group.identity.decision.generation != row.QueueFiling().queueDecision.generation) &&
            !QueueChainOwnsDecision(row, group.identity.decision)) continue;
        harken::DecisionCommittedSnapshot actual{};
        if (!engine.decisions.CaptureCommitted(group.identity.decision, &actual) ||
            group.identity.sliceIndex >= actual.sliceCount) return QueueCancellationLeaseStatus::Failed;
        harken::AudioSliceLease* lease = group.lease;
        if (lease == nullptr) {
            return QueueCancellationLeaseStatus::Failed;
        }
        const harken::AudioSliceLeaseSnapshot snapshot = lease->Capture();
        if (snapshot.state != harken::AudioSliceState::Ready &&
            snapshot.state != harken::AudioSliceState::SliceClaimed) {
            continue;
        }
        if (snapshot.state == harken::AudioSliceState::SliceClaimed &&
            !apply) {
            return QueueCancellationLeaseStatus::Deferred;
        }
        if (!apply) {
            continue;
        }
        const harken::AudioSliceInvalidateDisposition disposition =
            lease->Invalidate(reason);
        if (disposition ==
            harken::AudioSliceInvalidateDisposition::DeferredAfterClaim) {
            return QueueCancellationLeaseStatus::Deferred;
        }
        if (disposition !=
                harken::AudioSliceInvalidateDisposition::InvalidatedReady &&
            disposition !=
                harken::AudioSliceInvalidateDisposition::AlreadyInvalidated &&
            disposition !=
                harken::AudioSliceInvalidateDisposition::AppliedNeedsLifecycle) {
            return QueueCancellationLeaseStatus::Failed;
        }
    }
    return QueueCancellationLeaseStatus::Clear;
}

bool AbortQueueSourceArm(
    harken::Engine& engine,
    const harken::EnginePlayableServiceRow& row) noexcept {
    bool aborted = true;
    for (std::uint32_t index = 0;
         index < row.QueueFiling().queueSourceControlArmCount; ++index) {
        const harken::TimelineArmToken token =
            row.QueueFiling().queueTransitionGroupArms[index];
        if (AbortTimelineArm(engine, token)) continue;
        harken::TimelineArmObservation arm{};
        if (!engine.timelineArms.Observe(token, &arm)) {
            if (engine.armGroups.HasPublishedMemberTombstone(row.QueueFiling().queueArmGroup,
                    row.QueueFiling().queueDecision, token, engine.mixer.BlocksRendered())) continue;
            aborted = false;
            continue;
        }
        if (arm.state == harken::ArmState::Tombstoned) continue;
        aborted =
            (arm.state == harken::ArmState::AudioClaimed &&
             CanAbortQueueSourceArm(engine, row) &&
             engine.timelineArms.RequestCancelAppliedAudioSlice(token)) &&
            aborted;
    }
    return aborted;
}

bool IsTimelyTimelineArmAck(harken::ArmState state,
                            std::uint64_t completionSequence,
                            std::uint64_t observedAudioSequence,
                            std::uint64_t startQuantum) noexcept {
    return state == harken::ArmState::Armed && completionSequence != 0 &&
           completionSequence <=
               std::min(observedAudioSequence, startQuantum);
}

bool IsActionTimelineArmPublicationFresh(
    harken::ActionFiringHandle actionFiring, std::uint64_t startFrame,
    std::uint64_t blockFrames,
    std::uint64_t observedAudioSequence) noexcept {
    return actionFiring == 0 ||
           (blockFrames != 0 &&
            observedAudioSequence <= startFrame / blockFrames);
}

harken::PlayableInstanceHandle AuthoredStopPublicRoot(
    harken::Engine& engine, harken::PlayableInstanceHandle instance) noexcept {
    for (const auto& candidate : engine.playableServices) {
        if (candidate.rootInstance != instance ||
            (candidate.phase == harken::EnginePlayableStartPhase::Free && !candidate.actionPrepared)) continue;
        const auto* service = &candidate;
        for (std::size_t depth = 0; depth < engine.playableServices.size(); ++depth) {
            if (!service->parentService.Valid()) {
                return service->Invocation().variableControlOuterRootInstance != 0
                    ? service->Invocation().variableControlOuterRootInstance : service->rootInstance;
            }
            service = engine.ResolvePlayableService(service->parentService);
            if (service == nullptr) return 0;
        }
        return 0;
    }
    return instance;
}

std::uint32_t FindAuthoredStopOperation(
    harken::Engine& engine, harken::PlayableInstanceHandle root) noexcept {
    root = AuthoredStopPublicRoot(engine, root);
    for (std::uint32_t slot = 0; slot < engine.authoredStopRoots.size(); ++slot) {
        const auto& record = engine.authoredStopRoots[slot];
        if (record.committed && record.operation && !record.applied &&
            record.operation->Identity().root == root &&
            record.operation->Active(record.operation->Identity())) {
            return slot;
        }
    }
    return UINT32_MAX;
}

void ResetAuthoredStopResource(harken::EngineAuthoredStopResource& resource) noexcept {
    assert(resource.originalControlHeader.State() == harken::CommandQueue::OriginalRangeState::Empty);
    assert(!resource.originalControlOrigin.Valid());
    assert(!resource.originalPlainSelected || resource.originalPlainReferencesReturned);
    const auto generation = resource.generation;
    std::destroy_at(&resource);
    std::construct_at(&resource);
    resource.generation = generation;
}

bool CancelPreparedAuthoredStop(
    harken::Engine& engine, harken::EnginePreparedAuthoredStop& prepared) noexcept {
    while (prepared.resourceCount != 0) {
        const auto slot = prepared.firstResource;
        if (slot >= engine.authoredStopResources.size()) return false;
        auto& resource = engine.authoredStopResources[slot];
        resource.nativeControlCommit.Release();
        if (resource.transactions.Valid() &&
            !engine.timelinePool.CancelPreparedTransactionBatch(&resource.transactions)) return false;
        if (resource.originalPlainSelected) {
            if (!ReturnOriginalPlainStopReference(engine, resource, engine.mixer.BlocksRendered())) return false;
            const auto range = resource.originalControlHeader.State();
            if (range == harken::CommandQueue::OriginalRangeState::Prepared ||
                range == harken::CommandQueue::OriginalRangeState::Published) {
                if (resource.arm.Valid()) (void)AbortTimelineArm(engine, resource.arm);
                return false;
            }
            if (!resource.ReturnOriginalControlHeaderAfterDisposition()) return false;
            if (resource.arm.Valid()) {
                harken::ArmState state{};
                if (engine.timelineArms.State(resource.arm, &state)) {
                    if (state == harken::ArmState::Prepared) {
                        if (!engine.timelineArms.CancelPrepared(resource.arm)) return false;
                    } else {
                        const auto completed = engine.mixer.BlocksRendered();
                        if (completed == 0 || !DropTimelineArm(engine, resource.arm, completed) ||
                            engine.timelineArms.State(resource.arm, &state)) return false;
                    }
                }
            }
        } else if (resource.arm.Valid() && !engine.timelineArms.CancelPrepared(resource.arm)) return false;
        if (resource.fence && !resource.fence->DisarmAndReleaseDecisionPin()) return false;
        const auto next = resource.nextResource;
        ResetAuthoredStopResource(resource);
        prepared.firstResource = next;
        --prepared.resourceCount;
    }
    if (prepared.ownsOperation) {
        if (prepared.operationSlot >= engine.authoredStopRoots.size()) return false;
        auto& root = engine.authoredStopRoots[prepared.operationSlot];
        if (root.operation && root.operation->Cancel() == harken::AuthoredStopCancelDisposition::DeferredApplying)
            return false;
        if (root.cancellation.Valid() && !engine.playableInstances.CancelDelayedCancellation(&root.cancellation)) return false;
        root.operation.reset();
        root.controlCause = {};
    }
    prepared = {};
    return true;
}

harken::TimelineArmTable::PendingAuthoredControlInput OriginalPlainControlInput(
    harken::Engine& engine, const harken::EngineAuthoredStopResource& resource) noexcept {
    if (resource.operationSlot >= engine.authoredStopRoots.size()) return {};
    const auto& root = engine.authoredStopRoots[resource.operationSlot];
    return {root.operation ? &*root.operation : nullptr,
        {resource.runtime.generation, &resource.runtime}, resource.events.data(),
        resource.originalPlainEventCapacity, root.fadeStartFrame,
        resource.originalPlainSource, resource.installation.target};
}

bool CaptureOriginalPlainStopSource(harken::Engine& engine,
    harken::EngineAuthoredStopResource& resource,
    const harken::EngineActionPlayScratch& prepared) noexcept {
    const auto* row = prepared.row;
    if (!prepared.prepared || row == nullptr || !row->actionPrepared ||
        !row->pendingImmediateEntry || row->queueMode || row->parentService.Valid() ||
        row->variableControlIndependentFrontier || !row->identity.Valid() ||
        !row->partition.Valid() || !row->InvocationValid() || prepared.voiceStartCount != 1 ||
        !engine.playablePartitions.Owns(row->partition, row->identity)) return false;
    const auto& start = prepared.voiceStarts[0];
    harken::TimelineArmObservation observation{};
    const auto* submission = engine.originalSourceSubmissions.Find(start.arm);
    if (!start.prepared || !start.voiceOwnershipHeld || !start.ledgerOwnershipHeld ||
        !start.armOwnershipHeld || start.renderHandle != row->renderHandle ||
        !harken::OriginalSourceSubmissionRegistry::SameToken(start.arm, row->arm) ||
        !engine.timelineArms.Observe(start.arm, &observation) ||
        observation.state != harken::ArmState::Prepared || submission == nullptr ||
        !engine.originalSourceSubmissions.HasOriginalVoice(start.arm)) return false;
    resource.originalPlainService = row->identity;
    resource.originalPlainPartition = row->partition;
    resource.originalPlainInvocation = row->invocationGeneration;
    resource.originalPlainOwner = row->ownerInstance;
    resource.originalPlainOwnerEpoch = row->ownerEpoch;
    resource.originalPlainSource = start.arm;
    resource.originalPlainSubmission = submission;
    resource.originalPlainCohort = row->PendingImmediateCohortRoot();
    resource.originalPlainSelected = true;
    return true;
}

bool CaptureNativeQueueResetStopSource(harken::Engine& engine,
    harken::EngineAuthoredStopResource& resource,
    const harken::EngineActionQueueReplacementScratch& prepared) noexcept {
    const auto* holder = engine.OriginalQueueReplacementFor(prepared);
    const auto* row = prepared.row;
    if (holder == nullptr || holder->phase != harken::Engine::OriginalQueueReplacementHolder::Phase::Frozen ||
        !holder->executionPrepared || !prepared.prepared || prepared.sameProgramKey ||
        prepared.successorLeafCount != 1 || row == nullptr || !row->InvocationValid() ||
        !engine.playablePartitions.Owns(row->partition, row->identity) ||
        resource.operationSlot >= engine.authoredStopRoots.size()) return false;
    const auto& start = prepared.successorStarts[0];
    const auto& operation = engine.authoredStopRoots[resource.operationSlot].operation;
    harken::TimelineArmObservation arm{};
    const auto* submission = engine.originalSourceSubmissions.Find(start.arm);
    if (!operation || !start.prepared || !start.voiceOwnershipHeld || !start.ledgerOwnershipHeld ||
        !start.armOwnershipHeld || !engine.timelineArms.Observe(start.arm, &arm) ||
        arm.state != harken::ArmState::Prepared || submission == nullptr ||
        !engine.HasOriginalSingleLedgerCommit(start)) return false;
    resource.nativeQueueReplacement = prepared.nativeReplacement;
    resource.nativeReplacementDomain = holder->domain.RootObservation();
    resource.originalPlainService = row->identity;
    resource.originalPlainPartition = row->partition;
    resource.originalPlainInvocation = row->invocationGeneration;
    resource.originalPlainOwner = row->ownerInstance;
    resource.originalPlainOwnerEpoch = row->ownerEpoch;
    resource.originalPlainSource = start.arm;
    resource.originalPlainSubmission = submission;
    resource.originalPlainCohort = operation->Identity().actionFiring;
    resource.originalPlainSelected = true;
    return true;
}

bool CancelDirectFrontierAttempt(harken::Engine& engine,
    harken::EngineActionPlayScratch& scratch) noexcept {
    auto& ledger = scratch.storage.ownerLedger;
    if (!BeginCancellingFrontierAttempt(engine, scratch)) return false;
    harken::MonitorControlCause cause{};
    if (scratch.cancellationCauseAccepted)
        RecordPreparedControlCause(engine, scratch, scratch.cancellationCause);
    else if (scratch.row != nullptr && CaptureServiceControlCause(engine, *scratch.row, &cause))
        RecordPreparedControlCause(engine, scratch, cause);
    // A schedule child can have a complete owner ledger while the command
    // reservation still belongs to the preparer.
    const bool withdrawExposure = !scratch.frontierOwnerLedgerComplete ||
        scratch.directCommandsReserved ||
        scratch.queueCurrentStartTransactions.Valid() || !scratch.queueCurrentDeferredStarts.empty() ||
        (scratch.initialForestPublication &&
         (scratch.frontierDescriptor.entry.Valid() || scratch.initialQueueSignalAdmission != nullptr ||
          !scratch.initialSourceAdmissions.empty()));
    const auto cancelLocal = [&](auto& owner, auto cancel) noexcept {
        return ledger.Registered(&owner) || cancel(&owner);
    };
    if (withdrawExposure &&
        !cancelLocal(scratch.directExposureOwnerContext, CancelPreparedDirectExposureOwner)) return false;
    if (!scratch.frontierOwnerLedgerComplete) {
        // Preparation owns only the outputs it could not register. The ledger
        // keeps the rest in dependency order, including across a refused cancel.
        for (std::uint32_t index = scratch.queueFutureAttemptCount; index-- > 0;)
            if (!CancelQueueFutureAttemptOwner(&scratch.storage.queueFutureOwners[index])) return false;
        // A root queue can be refused before the initial owner ledger is built,
        // just like a schedule child. Roll back the actual factory reservations.
        if (scratch.row != nullptr && scratch.row->queueMode) {
            if (scratch.queueDecision.Valid() && scratch.queueDecisionOwnerContext.reservation == nullptr) {
                scratch.queueDecisionOwnerContext.table = &engine.decisions;
                scratch.queueDecisionOwnerContext.reservation = &scratch.queueDecision;
            }
            if (scratch.queueInstance.Valid() && scratch.queueInstanceOwnerContext.prepared == nullptr) {
                scratch.queueInstanceOwnerContext = {&engine.queueInstances, &scratch.queueInstance,
                    &scratch.queueInstanceCommitted,
#if defined(HARKEN_TEST_CORE_INJECTION)
                    &engine.actionQueueInstanceOwnerCancelAttemptsForTest,
#endif
                    false};
                scratch.queueInstanceOwnerContext.engine = &engine;
                scratch.queueInstanceOwnerContext.service = scratch.row;
            }
            if (!scratch.actionResourceOwnerContext.scratch)
                scratch.actionResourceOwnerContext = {&engine, &scratch, scratch.row};
            if (!CancelPreparedActionResourceOwner(&scratch.actionResourceOwnerContext) ||
                !CancelPreparedQueueCompletionBindings(engine, scratch)) return false;
            for (std::uint32_t index = scratch.queueSuccessorVoiceStartCount; index-- > 0;) {
                auto& voice = scratch.queueSuccessorVoiceStarts[index];
                auto& owner = scratch.queueSuccessorVoiceStarts.Owners()[index];
                if (owner.token == nullptr) {
                    owner.engine = &engine;
                    owner.token = &voice;
                }
                if (!CancelPreparedTimelineVoiceOwner(&owner)) return false;
            }
            const auto prepareCompositeRollback = [&](auto& context, auto& token, bool& prepared) noexcept {
                if (prepared && context.pool == nullptr)
                    context = {&engine.compositeCompletionOwners, &token, &engine.timelineOccurrences, &prepared, false};
            };
            prepareCompositeRollback(scratch.queueSuccessorCompositeOwnerContext,
                scratch.queueSuccessorCompositeOwner, scratch.queueSuccessorCompositeOwnerPrepared);
            prepareCompositeRollback(scratch.queueCurrentCompositeOwnerContext,
                scratch.queueCurrentCompositeOwner, scratch.queueCurrentCompositeOwnerPrepared);
            const auto prepareOccurrenceRollback = [&](auto& context, auto& token, bool& prepared) noexcept {
                if (context.token == nullptr)
                    context = {&engine.timelineOccurrences, &token, &prepared, nullptr, engine.mixer.BlocksRendered()};
            };
            if (!CancelPreparedCompositeOwner(&scratch.queueSuccessorCompositeOwnerContext)) return false;
            for (std::uint32_t index = scratch.queueSuccessorLeafOccurrenceCount; index-- > 0;) {
                auto& context = scratch.queueSuccessorLeafOccurrenceOwnerContexts[index];
                prepareOccurrenceRollback(context, scratch.queueSuccessorLeafOccurrences[index],
                    scratch.queueSuccessorLeafOccurrencesPrepared[index]);
                if (!CancelPreparedOccurrenceOwner(&context)) return false;
            }
            prepareOccurrenceRollback(scratch.queueSuccessorOccurrenceOwnerContext,
                scratch.queueSuccessorOccurrence, scratch.queueSuccessorOccurrencePrepared);
            if (!CancelPreparedOccurrenceOwner(&scratch.queueSuccessorOccurrenceOwnerContext)) return false;
            for (std::uint32_t index = 0; index < scratch.queueCurrentLeafOccurrenceCount; ++index)
                prepareOccurrenceRollback(scratch.queueCurrentLeafOccurrenceOwnerContexts[index],
                    scratch.queueCurrentLeafOccurrences[index], scratch.queueCurrentLeafOccurrencesPrepared[index]);
            prepareOccurrenceRollback(scratch.queueCurrentOccurrenceOwnerContext,
                scratch.queueCurrentOccurrence, scratch.queueCurrentOccurrencePrepared);
        }
        for (std::uint32_t index = scratch.voiceStartCount; index-- > 0;) {
            auto& voice = scratch.voiceStarts[index];
            auto& owner = scratch.voiceStarts.Owners()[index];
            if (ledger.Registered(&owner)) continue;
            if (owner.engine != nullptr || owner.token != nullptr) {
                if (owner.engine != &engine || owner.token != &voice ||
                    !CancelPreparedTimelineVoiceOwner(&owner)) return false;
            } else {
                // Preparation can fail before registration. Return the actual
                // factory output rather than accepting an empty owner callback.
                if (owner.committed ||
                    (voice.prepared && !CancelPreparedTimelineVoiceStart(engine, &voice))) return false;
                if (voice.renderHandle != 0 || voice.arm.Valid() || voice.sourceTerminal.Valid()) return false;
            }
        }
        if (!cancelLocal(scratch.queueCurrentCompositeOwnerContext, CancelPreparedCompositeOwner)) return false;
        for (std::uint32_t index = scratch.queueCurrentLeafOccurrenceCount; index-- > 0;)
            if (!cancelLocal(scratch.queueCurrentLeafOccurrenceOwnerContexts[index], CancelPreparedOccurrenceOwner)) return false;
        for (std::uint32_t index = scratch.frontierQueueCount; index-- > 0;) {
            auto& queue = scratch.storage.frontierQueues[index];
            if (!queue.current.canonicalInitial) continue;
            if (!CancelFrontierQueueBindings(&queue.binding) ||
                !CancelFrontierQueueCurrentOwner(&queue.current) ||
                !CancelFrontierQueueInitialDecision(&queue.current.initialDecisionContext)) return false;
        }
        if (!cancelLocal(scratch.queueCurrentOccurrenceOwnerContext, CancelPreparedOccurrenceOwner) ||
            !CancelPreparedQueueInstanceOwner(&scratch.queueInstanceOwnerContext) ||
            !CancelPreparedQueueInstanceOwner(&scratch.queueParentInstanceOwnerContext) ||
            !CancelPreparedDecisionOwner(&scratch.queueDecisionOwnerContext)) return false;
        for (std::uint32_t index = scratch.directSelectionOwnerCount; index-- > 0;)
            if (!cancelLocal(scratch.directSelectionOwnerContexts[index], CancelPreparedDirectSelectionOwner)) return false;
        for (std::uint32_t index = scratch.selectionPlayCount; index-- > 0;)
            if (!cancelLocal(scratch.selectionOwnerContexts[index], CancelPreparedSelectionOwner)) return false;
        if (!scratch.storage.musicSelection.CancelPrepared(engine.selectionMemory)) return false;
    }
    if (scratch.pendingScheduleChild != nullptr && scratch.row != nullptr &&
        !scratch.row->queueMode && !scratch.row->variableControlInstance.Valid() &&
        scratch.row->ordinaryStartTransaction.Valid() && !scratch.row->ordinaryStartPageRemoved) {
        auto& row = *scratch.row;
        const auto program = row.schedule.runtimeProgram;
        if ((engine.timelinePool.HasProgramReference(program) || engine.timelinePlanner.HasProgramReference(program)) &&
            !CaptureOrdinaryUnpublishedStartProof(engine, row)) return false;
        if (!ServiceOrdinaryUnpublishedStartExit(engine, row)) return false;
    }
    if (!ledger.Cancel(scratch.storage.generation)) return false;
    if (!scratch.playableTreeExecutor.RollbackCommitted(engine.playableInstances)) return false;
    if (!ReleaseCancelledFrontierServices(engine, scratch)) return false;
    if (!CancelQueueProgramBank(engine, scratch.frontierProgramBank)) return false;
    if ((!scratch.continuationExecution || scratch.initialForestPublication || scratch.pendingScheduleChild != nullptr) && scratch.row != nullptr &&
        scratch.row->partition.Valid())
        if (ResetPlayableStartRow(engine, *scratch.row, &scratch) !=
            PlayableStartResetResult::Released)
            return false;
    return ResetImmediateActionPlayScratch(engine, &scratch);
}

bool CancelQueueFutureAttempt(
    harken::Engine& engine, harken::EngineFrontierAttemptToken token) noexcept {
    auto* scratch = FindFrontierAttempt(engine, token);
    if (scratch == nullptr || !scratch->queueFutureExecution ||
        FindFrontierAttempt(engine, scratch->queueFutureParent) == nullptr ||
        engine.ResolvePlayableService(scratch->continuationService) != scratch->row ||
        !engine.playablePartitions.Owns(scratch->continuationPartition, scratch->continuationService.token) ||
        scratch->row->partition.slot != scratch->continuationPartition.slot ||
        scratch->row->partition.generation != scratch->continuationPartition.generation ||
        !BeginCancellingFrontierAttempt(engine, *scratch)) return false;
    ReleasePreparedTimelineVoiceProofs(*scratch);
    const auto* parent = FindFrontierAttempt(engine, scratch->queueFutureParent);
    harken::MonitorControlCause cause{};
    if (scratch->cancellationCauseAccepted)
        RecordPreparedControlCause(engine, *scratch, scratch->cancellationCause);
    else if (parent->cancellationCauseAccepted)
        RecordPreparedControlCause(engine, *scratch, parent->cancellationCause);
    else if (CaptureServiceControlCause(engine, *scratch->row, &cause))
        RecordPreparedControlCause(engine, *scratch, cause);
    if (!CancelPreparedActionResourceOwner(&scratch->actionResourceOwnerContext) ||
        !CancelPreparedQueueCompletionBindings(engine, *scratch)) return false;
    // Contexts exist before registration, so partial ledgers retain all owners.
    for (std::uint32_t index = scratch->queueSuccessorVoiceStartCount; index-- > 0;)
        if (!CancelPreparedTimelineVoiceOwner(&scratch->queueSuccessorVoiceStarts.Owners()[index])) return false;
    if (!CancelPreparedCompositeOwner(&scratch->queueSuccessorCompositeOwnerContext)) return false;
    for (std::uint32_t index = scratch->queueSuccessorLeafOccurrenceCount; index-- > 0;)
        if (!CancelPreparedOccurrenceOwner(&scratch->queueSuccessorLeafOccurrenceOwnerContexts[index])) return false;
    if (!CancelPreparedOccurrenceOwner(&scratch->queueSuccessorOccurrenceOwnerContext) ||
        !CancelPreparedDecisionOwner(&scratch->queueSuccessorDecisionOwnerContext) ||
        !scratch->storage.ownerLedger.Cancel(scratch->storage.generation)) return false;
    if (!CancelPreparedMemberStorage(engine, scratch->queueFutureMemberBase, scratch->queueFutureMemberCount,
            scratch->queueFutureMemberSlots.Snapshot(), scratch->queueFuturePriorMemberReferences.Snapshot())) return false;
    scratch->queueFutureMemberCount = 0;
    scratch->pendingVariableReplacementTopology.ReturnOriginalLifetimes();
    if (!scratch->playableTreeExecutor.RollbackCommitted(engine.playableInstances) ||
        !ReleaseCancelledFrontierServices(engine, *scratch)) return false;
    auto*& bank = scratch->row->QueueFiling().queueSuccessorProgramBank;
    if (bank != scratch->queueFutureProgramBank || (bank != nullptr && bank->published)) return false;
    if (scratch->queueFutureCanonicalCurrent != nullptr) {
        auto& current = *scratch->queueFutureCanonicalCurrent;
        if (current.canonicalResourceBank != bank) return false;
        // The parent owns the bank until source and Decision exit complete.
    } else {
        if (!CancelQueueProgramBank(engine, bank)) return false;
        scratch->row->QueueFiling().queueSuccessorPrograms = {};
    }
    scratch->queueFutureProgramBank = nullptr;
    return ResetImmediateActionPlayScratch(engine, scratch);
}

bool ValidateQueueFutureAttemptOwner(void* opaque) noexcept {
    const auto* context =
        static_cast<harken::EngineQueueFutureAttemptOwnerContext*>(opaque);
    if (context == nullptr || context->engine == nullptr) return false;
    auto* parent = FindFrontierAttempt(*context->engine, context->parent);
    auto* child = FindFrontierAttempt(*context->engine, context->child);
    return parent != nullptr && child != nullptr && child->queueFutureExecution &&
        child->queueFutureParent.slot == context->parent.slot &&
        child->queueFutureParent.generation == context->parent.generation &&
        child->storage.phase == harken::EngineFrontierAttemptPhase::Preparing &&
        child->playableTreeExecutor.Validate();
}

// Append real Future roots only after the parent's native graph publication.
// The exact child owner retains cancellation until the Action command Head.
bool PublishCommittedQueueFutureRootLinks(harken::Engine& engine,
    harken::EngineActionPlayScratch& parent) noexcept {
    if (parent.queueFutureAttemptCount == 0) return true;
    if (parent.queueFutureAttemptCount > parent.storage.queueFutureAttempts.size() ||
        parent.queueFutureAttemptCount > parent.storage.queueFutureOwners.size()) return false;
    const auto parentToken = parent.storage.queueFutureOwners[0].parent;
    if (parentToken.generation != parent.storage.generation ||
        FindFrontierAttempt(engine, parentToken) != &parent) return false;
    for (std::uint32_t index = 0; index < parent.queueFutureAttemptCount; ++index) {
        const auto token = parent.storage.queueFutureAttempts[index];
        auto& owner = parent.storage.queueFutureOwners[index];
        if (!owner.rootLinkDeferred) continue;
        auto* child = FindFrontierAttempt(engine, token);
        if (owner.engine != &engine || !owner.committed || child == nullptr ||
            owner.parent.slot != parentToken.slot || owner.parent.generation != parentToken.generation ||
            owner.child.slot != token.slot || owner.child.generation != token.generation ||
            !child->queueFutureExecution || child->queueFutureParent.slot != parentToken.slot ||
            child->queueFutureParent.generation != parentToken.generation ||
            child->storage.phase != harken::EngineFrontierAttemptPhase::PrivateCommitted ||
            child->row == nullptr || parent.row == nullptr ||
            engine.ResolvePlayableService(child->continuationService) != child->row ||
            child->continuationPartition.slot != child->row->partition.slot ||
            child->continuationPartition.generation != child->row->partition.generation ||
            owner.originalParentLinks == nullptr ||
            child->row->invocation != parent.row->invocation ||
            child->row->invocationGeneration != parent.row->invocationGeneration ||
            parent.playableTreeExecutor.ParentLinkProofHeld()) return false;
        const auto& root = child->variableControlNestedQueueSuccessor;
        const auto actual = engine.playableInstances.Classify(root.Handle());
        const auto actualParent = engine.playableInstances.Classify(root.Parent());
        if (root.Handle() == 0 || root.Parent() != child->row->ownerInstance ||
            !actual.live || actual.parent != root.Parent() || actual.scheduleEpoch != root.ScheduleEpoch() ||
            !actualParent.live || actualParent.scheduleEpoch != child->row->ownerEpoch ||
            !engine.playableInstances.PublishPreparedLink(root.Handle())) return false;
        owner.rootLinkDeferred = false;
        owner.originalParentLinks = nullptr;
    }
    return true;
}

bool CommitQueueFutureAttemptOwner(
    void* opaque, std::uint64_t ticket) noexcept {
    auto* context =
        static_cast<harken::EngineQueueFutureAttemptOwnerContext*>(opaque);
    if (!ValidateQueueFutureAttemptOwner(opaque)) return false;
    auto* child = FindFrontierAttempt(*context->engine, context->child);
    if (child == nullptr || child->row == nullptr) return false;
    auto& engine = *context->engine;
    auto& row = *child->row;
    auto& successor = row.QueueFiling().queueSuccessorProgramPlane == 0 ? row.schedule : row.QueueFiling().queueSuccessorSchedule;
    const auto* commitParent = FindFrontierAttempt(engine, context->parent);
    if (commitParent == nullptr) return false;
    const bool publishLinks = !commitParent->playableTreeExecutor.DefersCurrentCommitLinks() ||
        IsEmptySameProgramQueueFuture(*child);
    if (!StampQueueSuccessorPrograms(row.QueueFiling(), child->queueSuccessorVoiceStartCount, ticket)) return false;
    successor.transactionId = ticket;
    row.QueueFiling().queueSourceSchedule.transactionId = ticket;
    if (child->queueFutureProgramBank != nullptr) {
        if (row.QueueFiling().queueSuccessorProgramBank != child->queueFutureProgramBank) return false;
    }
    if (!child->playableTreeExecutor.Commit(
            context->engine->playableInstances, ticket, publishLinks) ||
        (publishLinks && !PublishCommittedQueueFutureRootLinks(engine, *child))) return false;
    const auto& root = child->variableControlNestedQueueSuccessor;
    if (root.Handle() != 0 && root.Parent() != 0) {
        auto* parent = FindFrontierAttempt(engine, context->parent);
        if (parent == nullptr || parent->row == nullptr || root.Parent() != row.ownerInstance)
            return false;
        const auto* originalLinks = parent->playableTreeExecutor.OriginalPreparedParentLinks(
            engine.playableInstances);
        if (context->originalParentLinks != nullptr) {
            // The Prepared-phase factory authenticated this exact immutable
            // native graph before activation consumed its separate proofs.
            if (originalLinks != context->originalParentLinks) return false;
            context->rootLinkDeferred = true;
        } else if (originalLinks != nullptr ||
            !engine.playableInstances.PublishPreparedLink(root.Handle())) return false;
    }
    child->storage.phase = harken::EngineFrontierAttemptPhase::PrivateCommitted;
    context->committed = true;
    return true;
}

bool CancelQueueFutureAttemptOwner(void* opaque) noexcept {
    auto* context =
        static_cast<harken::EngineQueueFutureAttemptOwnerContext*>(opaque);
    if (context == nullptr || context->engine == nullptr) return false;
    if (!context->child.Valid()) return true;
    const bool cancelled = CancelQueueFutureAttempt(*context->engine, context->child);
    if (cancelled) {
        auto* parent = FindFrontierAttempt(*context->engine, context->parent);
        if (parent == nullptr) return false;
        for (std::uint32_t index = 0; index < parent->queueFutureAttemptCount; ++index) {
            auto& token = parent->storage.queueFutureAttempts[index];
            if (token.slot == context->child.slot && token.generation == context->child.generation)
                token = {};
        }
        context->child = {};
        context->committed = false;
        context->rootLinkDeferred = false;
        context->originalParentLinks = nullptr;
    }
    return cancelled;
}

bool SameVariableControlRollbackService(
    const harken::EnginePlayableServiceReference& left,
    const harken::EnginePlayableServiceReference& right) noexcept {
    return left.token == right.token && left.owner == right.owner &&
        left.epoch == right.epoch &&
        left.invocationGeneration == right.invocationGeneration;
}

bool SameVariableControlRollbackMember(
    const harken::EnginePlayableMemberReference& left,
    const harken::EnginePlayableMemberReference& right) noexcept {
    return SameVariableControlRollbackService(left.service, right.service) &&
        left.partitionGeneration == right.partitionGeneration &&
        left.memberOffset == right.memberOffset && left.leaf == right.leaf &&
        left.leafEpoch == right.leafEpoch &&
        left.authoredChildOrdinal == right.authoredChildOrdinal;
}

bool BeginVariableControlPrivateRollback(harken::Engine& engine,
    harken::EngineActionPlayScratch& scratch) noexcept {
    auto& storage = scratch.storage;
    using Stage = harken::EngineActionPlayStorage::VariableControlRollbackStage;
    if (storage.variableControlRollbackStage == Stage::ParentReleased) return true;
    if (storage.variableControlRollbackSnapshotCaptured) return true;
    const auto fail = [&]() noexcept {
        engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
        return false;
    };
    if (scratch.frontierServiceCount > storage.frontierServices.size()) return fail();
    if (storage.phase != harken::EngineFrontierAttemptPhase::CancelPending ||
        storage.generation == 0) return fail();
    const auto attemptSlot = engine.actionPlayStorage.IndexOf(storage);
    if (attemptSlot == UINT32_MAX) return fail();
    auto* parent = scratch.row;
    if (parent == nullptr) {
        for (const auto& child : scratch.variableControlNestedServices)
            if (child.Valid()) return fail();
        for (std::uint32_t index = 0; index < scratch.frontierServiceCount; ++index)
            if (storage.frontierServices[index].service.Valid()) return fail();
        storage.variableControlRollbackSnapshotCaptured = true;
        storage.variableControlRollbackStage = Stage::Captured;
        return true;
    }
    const auto parentReference = PlayableServiceReference(*parent);
    auto& deferred = storage.deferredContainerOwner;
    if (deferred.active) {
        if (deferred.attemptGeneration != storage.generation ||
            (deferred.service.Valid() && deferred.service != parent->identity) ||
            (deferred.partition.Valid() &&
             (deferred.partition.slot != parent->partition.slot ||
              deferred.partition.generation != parent->partition.generation)) ||
            (deferred.invocationGeneration != 0 &&
             deferred.invocationGeneration != parent->invocationGeneration))
            return fail();
        deferred.service = parent->identity;
        deferred.partition = parent->partition;
        deferred.invocationGeneration = parent->invocationGeneration;
        deferred.earliestFrame = parent->startFrame;
        deferred.rollbackRequested = true;
    }
    if (!parentReference.Valid() || !parent->partition.Valid() ||
        !parent->VariablePayload().variableControlRetargetMembers.empty() ||
        engine.ResolvePlayableService(parentReference) != parent ||
        !engine.playablePartitions.Owns(parent->partition, parent->identity))
        return fail();
    const auto parentBase = engine.playableStorage.MemberBase(parent->partition.slot);
    const auto memberStride = engine.playableStorage.memberStride;
    if (parent->privateVariableControlRollbackGeneration != 0 &&
        (parent->privateVariableControlRollbackSlot != attemptSlot ||
         parent->privateVariableControlRollbackGeneration != storage.generation))
        return fail();
    // Both nested controllers and frontier Queue services belong to this attempt.
    // Visit stable caller storage without allocating a second ownership collection.
    const auto visitOwned = [&](auto&& visitor) noexcept {
        for (const auto& reference : scratch.variableControlNestedServices)
            if (reference.Valid() && !SameVariableControlRollbackService(reference, parentReference) &&
                !visitor(reference)) return false;
        for (std::uint32_t index = 0; index < scratch.frontierServiceCount; ++index) {
            const auto& reference = storage.frontierServices[index].service;
            if (reference.Valid() && !SameVariableControlRollbackService(reference, parentReference) &&
                !visitor(reference)) return false;
        }
        return true;
    };
    if (!visitOwned([&](const auto& reference) noexcept {
            auto* child = engine.ResolvePlayableService(reference);
            if (reference.token.slot == parentReference.token.slot || child == nullptr ||
                child->invocation != parent->invocation ||
                reference.invocationGeneration != parentReference.invocationGeneration ||
                !child->partition.Valid() ||
                !engine.playablePartitions.Owns(child->partition, child->identity) ||
                (child->privateVariableControlRollbackGeneration != 0 &&
                 (child->privateVariableControlRollbackSlot != attemptSlot ||
                  child->privateVariableControlRollbackGeneration != storage.generation))) return false;
            return visitOwned([&](const auto& other) noexcept {
                return reference.token.slot != other.token.slot ||
                    SameVariableControlRollbackService(reference, other);
            });
        })) return fail();
    if (parentBase > engine.PlayableMemberCount() ||
        memberStride > engine.PlayableMemberCount() - parentBase ||
        storage.variableControlRollbackEdges.size() < memberStride)
        return fail();
    std::uint32_t edgeCount = 0;
    for (std::size_t offset = 0; offset < memberStride; ++offset) {
        const auto& member = engine.ReadPlayableMemberReference(parentBase + offset);
        bool matched = false;
        if (!visitOwned([&](const auto& childReference) noexcept {
            if (member.service.token.slot != childReference.token.slot) return true;
            auto* child = engine.ResolvePlayableService(childReference);
            if (!SameVariableControlRollbackService(member.service, childReference) ||
                child == nullptr || member.partitionGeneration != child->partition.generation) return false;
            matched = true;
            return true;
        })) return fail();
        if (matched && ++edgeCount > storage.variableControlRollbackEdges.size()) return fail();
    }
    // All identities, ownership, aliases and capacity are proven before any marker.
    parent->privateVariableControlRollbackSlot = attemptSlot;
    parent->privateVariableControlRollbackGeneration = storage.generation;
    (void)visitOwned([&](const auto& reference) noexcept {
        auto* child = engine.ResolvePlayableService(reference);
        child->privateVariableControlRollbackSlot = attemptSlot;
        child->privateVariableControlRollbackGeneration = storage.generation;
        return true;
    });
    storage.variableControlRollbackParent = parentReference;
    storage.variableControlRollbackParentPartition = parent->partition;
    storage.variableControlRollbackEdgeCount = 0;
    for (std::size_t offset = 0; offset < memberStride; ++offset) {
        const auto& member = engine.ReadPlayableMemberReference(parentBase + offset);
        bool captured = false;
        (void)visitOwned([&](const auto& childReference) noexcept {
            if (captured || !SameVariableControlRollbackService(member.service, childReference)) return true;
            auto* child = engine.ResolvePlayableService(childReference);
            storage.variableControlRollbackEdges[storage.variableControlRollbackEdgeCount++] =
                {parentBase + offset, member, child->partition, false};
            captured = true;
            return true;
        });
    }
    if (storage.variableControlRollbackEdgeCount != edgeCount) return fail();
    storage.variableControlRollbackSnapshotCaptured = true;
    storage.variableControlRollbackStage = Stage::Captured;
#if defined(HARKEN_TEST_PACK_RESOURCE_OBSERVATION)
    harken::detail::ObserveVariableRollbackSnapshotForTest(engine, scratch);
#endif
    return true;
}

bool VariableControlRollbackHasMappingReaders(
    harken::Engine& engine, const harken::EnginePlayableServiceRow& row) noexcept {
    if (engine.RetiredMemberProgramsHoldService(row)) return true;
    if (row.frontierEntry.Valid() || row.immediateLane.Valid()) {
        return true;
    }
    if (row.schedule.runtimeProgram.program != nullptr &&
        (engine.timelinePool.HasProgramReference(row.schedule.runtimeProgram) ||
         engine.timelinePlanner.HasProgramReference(row.schedule.runtimeProgram))) {
        return true;
    }
    if (engine.sourceTerminals.OccupiedCount() != 0) {
        for (std::uint32_t index = 0; index < engine.sourceTerminals.Capacity(); ++index) {
            const auto& source = *engine.sourceTerminals.At(index);
            if (source.occupied && source.resourceOwner.serviceSlot == row.identity.slot &&
                source.resourceOwner.serviceGeneration == row.identity.generation) {
                return true;
            }
        }
    }
    const auto bases = StorageBasesForRow(engine, row);
    for (std::uint32_t index = 0; index < row.memberPrograms.size(); ++index) {
        if (!row.memberPrograms[index].Valid()) continue;
        const auto* record = engine.FindMemberProgram(row, index);
        if (record == nullptr || engine.timelinePool.HasProgramReference(record->schedule.runtimeProgram) ||
            engine.timelinePlanner.HasProgramReference(record->schedule.runtimeProgram)) {
            return true;
        }
    }
    if (engine.VariableControlRetargetProgramsHaveReaders(row.identity)) return true;
    for (std::size_t index = 0; index < engine.playableStorage.memberStride; ++index) {
        const auto slot = bases.member + index;
        if (engine.ReadPlayableMember(slot).completion.leafInstance == 0) continue;
        const auto& release = engine.ReadPlayableMember(slot).release;
        if (release.Valid() && !engine.voices.ReleaseObserved(release)) {
            return true;
        }
        if (TimelineArmHasStorageReaders(engine, engine.ReadPlayableMember(slot).arm)) return true;
    }
    return false;
}

bool DetachVariableControlPrivateRollbackEdges(harken::Engine& engine,
    harken::EngineActionPlayScratch& scratch) noexcept {
    auto& storage = scratch.storage;
    using Stage = harken::EngineActionPlayStorage::VariableControlRollbackStage;
    if (!storage.variableControlRollbackSnapshotCaptured ||
        storage.variableControlRollbackStage != Stage::Captured ||
        storage.variableControlRollbackEdgeCount > storage.variableControlRollbackEdges.size()) {
        engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
        return false;
    }
    if (!storage.variableControlRollbackParent.Valid()) return true;
    auto* parent = engine.ResolvePlayableService(storage.variableControlRollbackParent);
    if (parent == nullptr || parent != scratch.row ||
        parent->partition.slot != storage.variableControlRollbackParentPartition.slot ||
        parent->partition.generation != storage.variableControlRollbackParentPartition.generation ||
        !engine.playablePartitions.Owns(parent->partition, parent->identity)) {
        engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
        return false;
    }
    const auto parentBase = engine.playableStorage.MemberBase(parent->partition.slot);
    if (parentBase > engine.PlayableMemberCount() ||
        engine.playableStorage.memberStride > engine.PlayableMemberCount() - parentBase) {
        engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
        return false;
    }
    for (std::uint32_t index = 0; index < storage.variableControlRollbackEdgeCount; ++index) {
        const auto& edge = storage.variableControlRollbackEdges[index];
        if (edge.logicalSlot < parentBase ||
            edge.logicalSlot - parentBase >= engine.playableStorage.memberStride) {
            engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
            return false;
        }
        const auto& current = engine.ReadPlayableMemberReference(edge.logicalSlot);
        if (edge.detached ? !SameVariableControlRollbackMember(
                current, harken::EnginePlayableMemberReference{})
                          : !SameVariableControlRollbackMember(current, edge.reference)) {
            engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
            return false;
        }
        auto* child = engine.ResolvePlayableService(edge.reference.service);
        if (child == nullptr || child->partition.slot != edge.childPartition.slot ||
            child->partition.generation != edge.childPartition.generation ||
            !engine.playablePartitions.Owns(child->partition, child->identity)) {
            engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
            return false;
        }
        if (VariableControlRollbackHasMappingReaders(engine, *child)) return false;
    }
    if (VariableControlRollbackHasMappingReaders(engine, *parent)) {
        return false;
    }
    for (const auto& reference : scratch.variableControlNestedServices) {
        if (!reference.Valid()) continue;
        auto* child = engine.ResolvePlayableService(reference);
        if (child == nullptr) {
            engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
            return false;
        }
        if (VariableControlRollbackHasMappingReaders(engine, *child)) {
            return false;
        }
    }
    for (std::uint32_t index = 0; index < storage.variableControlRollbackEdgeCount; ++index) {
        auto& edge = storage.variableControlRollbackEdges[index];
        if (edge.detached) continue;
        engine.ClearPlayableMemberReferences(edge.logicalSlot, 1);
        edge.detached = true;
    }
    return true;
}

void ForgetReleasedVariableControlRollbackChild(
    harken::EngineActionPlayScratch& scratch,
    const harken::EnginePlayableServiceReference& child) noexcept {
    auto& storage = scratch.storage;
    std::uint32_t retained = 0;
    for (std::uint32_t index = 0; index < storage.variableControlRollbackEdgeCount; ++index) {
        const auto edge = storage.variableControlRollbackEdges[index];
        if (SameVariableControlRollbackService(edge.reference.service, child)) continue;
        storage.variableControlRollbackEdges[retained++] = edge;
    }
    storage.variableControlRollbackEdgeCount = retained;
}

bool ReleaseVariableControlRollbackNestedServices(harken::Engine& engine,
    harken::EngineActionPlayScratch& scratch) noexcept {
    // The cancelled ledger no longer borrows frontier context addresses.
    // Remove authenticated aliases before nested Reset clears their references.
    if (scratch.storage.variableControlRollbackSnapshotCaptured &&
        scratch.storage.variableControlRollbackStage ==
            harken::EngineActionPlayStorage::VariableControlRollbackStage::Captured) {
        if (scratch.frontierServiceCount > scratch.storage.frontierServices.size()) return false;
        for (std::uint32_t index = 0; index < scratch.frontierServiceCount; ++index) {
            const auto& frontier = scratch.storage.frontierServices[index].service;
            for (const auto& nested : scratch.variableControlNestedServices) {
                if (!nested.Valid() || frontier.token.slot != nested.token.slot) continue;
                auto* service = engine.ResolvePlayableService(nested);
                if (!SameVariableControlRollbackService(frontier, nested) || service == nullptr ||
                    !engine.playablePartitions.Owns(service->partition, service->identity)) {
                    engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
                    return false;
                }
            }
        }
        std::uint32_t retained = 0;
        for (std::uint32_t index = 0; index < scratch.frontierServiceCount; ++index) {
            const auto& frontier = scratch.storage.frontierServices[index];
            bool alias = false;
            for (const auto& nested : scratch.variableControlNestedServices)
                alias |= nested.Valid() && SameVariableControlRollbackService(frontier.service, nested);
            if (!alias) scratch.storage.frontierServices[retained++] = frontier;
        }
        scratch.frontierServiceCount = retained;
    }
    for (auto& reference : scratch.variableControlNestedServices) {
        if (!reference.Valid()) continue;
        for (std::uint32_t index = 0;
             index < scratch.storage.variableControlRollbackEdgeCount; ++index) {
            const auto& edge = scratch.storage.variableControlRollbackEdges[index];
            if (SameVariableControlRollbackService(edge.reference.service, reference) &&
                !edge.detached) return false;
        }
        auto* service = engine.ResolvePlayableService(reference);
        if (service == nullptr) {
            engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
            return false;
        }
        if (ResetPlayableStartRow(engine, *service, &scratch) !=
            PlayableStartResetResult::Released) return false;
        ForgetReleasedVariableControlRollbackChild(scratch, reference);
        reference = {};
    }
    return true;
}

bool ReconcileRetiredVariableControlRollbackNestedServices(
    harken::Engine& engine, harken::EngineActionPlayScratch& scratch) noexcept {
    for (auto& reference : scratch.variableControlNestedServices) {
        if (!reference.Valid() || engine.ResolvePlayableService(reference) != nullptr) continue;
        if (reference.token.slot >= engine.playableServices.size() ||
            engine.playableServices[reference.token.slot].identity.generation <=
                reference.token.generation) {
            engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
            return false;
        }
        for (std::uint32_t index = 0;
             index < scratch.storage.variableControlRollbackEdgeCount; ++index) {
            const auto& edge = scratch.storage.variableControlRollbackEdges[index];
            if (SameVariableControlRollbackService(edge.reference.service, reference) &&
                !edge.detached) {
                engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
                return false;
            }
        }
        ForgetReleasedVariableControlRollbackChild(scratch, reference);
        reference = {};
    }
    return true;
}

bool FinishDeferredContainerRollbackOwner(
    harken::Engine& engine, harken::EngineActionPlayScratch& scratch) noexcept {
    auto& owner = scratch.storage.deferredContainerOwner;
    using Lease = harken::EngineActionPlayStorage::DeferredContainerOwner::LeaseDisposition;
    if (!owner.active || owner.fault ||
        owner.attemptGeneration != scratch.storage.generation ||
        scratch.storage.variableControlRollbackStage !=
            harken::EngineActionPlayStorage::VariableControlRollbackStage::ParentReleased)
        return false;
    owner.resourcesReleased = true;
    if (!owner.allowFinalization) return true;
    harken::ActionFiringStepResult step{};
    if (!engine.actionFirings.CaptureStep(owner.firing, owner.stepIndex, &step) ||
        step.state == harken::ActionStepState::AwaitingMaterialization) return false;
    if (!owner.leaseReleased) {
        if (owner.lease == Lease::RecordOwns) {
            if (scratch.packLease.leaseToken != 0 &&
                scratch.packLease.leaseToken != owner.targetLease.leaseToken) {
                owner.fault = true;
                engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
                return false;
            }
            if (!ReleaseImmediateActionPlayableLease(engine, &scratch, false)) {
                if (!engine.runtimeRecreateRequired &&
                    engine.HasObservedOriginalPreparingStorageWait(scratch.storage)) return false;
                owner.fault = true;
                engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
                return false;
            }
            if (engine.ReleaseOriginalDeferredPack(owner.recordToken, owner.targetLease) != VN_OK) {
                owner.fault = true;
                engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
                return false;
            }
            owner.lease = Lease::Released;
        }
        if (owner.lease != Lease::Released) return false;
        owner.leaseReleased = true;
    }
    if (!owner.poolReleased) {
        if (!engine.timelineDeferred.Release(owner.poolToken)) return false;
        owner.poolReleased = true;
    }
    if (!owner.recordFinalized) {
        if (!engine.actionDeferredRecords.FinalizeClaim(owner.recordToken)) return false;
        engine.ForgetFinalizedOriginalDeferredPack(owner.recordToken);
        owner.recordFinalized = true;
    }
    if (!owner.firingCountDischarged) {
        const auto before = engine.actionFirings.OwnedDeferredCount(owner.firing);
        if (before == 0) return false;
        const bool completed = engine.actionFirings.ReleaseDeferred(owner.firing);
        const auto after = engine.actionFirings.OwnedDeferredCount(owner.firing);
        if (after != before - 1u) {
            owner.fault = true;
            engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
            return false;
        }
        owner.firingCountDischarged = true;
        if (!completed) {
            owner.fault = true;
            engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
            return false;
        }
    }
    owner.active = false;
    return ResetImmediateActionPlayScratch(engine, &scratch);
}

bool FinishVariableControlPrivateRollback(harken::Engine& engine,
    harken::EngineActionPlayScratch& scratch, const ImmediateActionPlan* plan) noexcept {
    auto& storage = scratch.storage;
    using Stage = harken::EngineActionPlayStorage::VariableControlRollbackStage;
    if (storage.variableControlRollbackStage != Stage::ParentReleased) return false;
    if (storage.deferredContainerOwner.active)
        return FinishDeferredContainerRollbackOwner(engine, scratch);
    if (scratch.packLeaseOrigin ==
            harken::EngineActionPlayScratch::PackLeaseProvenance::DeferredRecordBorrowed &&
        !scratch.storage.deferredContainerOwner.active) {
        // The record owns this lease. The separate deferred finalizer must
        // establish that it still owns the token before this attempt can exit.
        engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
        return false;
    }
    if (scratch.packLeaseProvenance ==
        harken::EngineActionPlayScratch::PackLeaseProvenance::ScratchAcquired) {
        if (!ReleaseImmediateActionPlayableLease(engine, &scratch, plan)) return false;
        scratch.packLeaseProvenance =
            harken::EngineActionPlayScratch::PackLeaseProvenance::None;
        scratch.packLeaseOrigin =
            harken::EngineActionPlayScratch::PackLeaseProvenance::None;
    } else if (scratch.packLeaseProvenance ==
        harken::EngineActionPlayScratch::PackLeaseProvenance::RowOwned) {
        if (scratch.packLeaseOwned || scratch.packLease.leaseToken != 0) {
            engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
            return false;
        }
    }
    if (scratch.packLeaseBorrowed && !scratch.packLeaseOwned &&
        !ReleaseImmediateActionPlayableLease(engine, &scratch, false)) return false;
    return ResetImmediateActionPlayScratch(engine, &scratch);
}

bool RetirePrivateUnboundInitialVariableControlArms(
    harken::Engine& engine, harken::EngineActionPlayScratch& scratch) noexcept {
    auto& storage = scratch.storage;
    const auto& held = scratch.privateInitialVcPageCohort;
    if (storage.initialVcUnboundRetirementConsumed)
        return CompletedPrivateVcArmRetirement(engine, scratch);
    if (scratch.row == nullptr || scratch.row->pendingImmediateEntry ||
        !held.pageBatchSelected || held.pageBatchConsumed ||
        held.backing != harken::EngineActionPlayScratch::PrivateInitialVcPageCohort::Backing::Page ||
        held.pageBatchCancelledAttemptGeneration != storage.generation ||
        storage.initialVcExactCommandAttemptGeneration != storage.generation ||
        storage.initialVcExactCommandCount == 0 || scratch.queueTransactions.Valid() ||
        scratch.initialFrontierSideCount != 2 || scratch.variableControlInitialCommittedSliceCount != 2 ||
        scratch.voiceStartCount != 2 || storage.retiredInitialVcAttemptGeneration != 0 ||
        storage.retiredInitialVcArms.size() < 2 ||
        engine.decisions.ResolveFrontierActivation(scratch.frontierCoordinator) != nullptr ||
        scratch.initialCommandBase > storage.initialVcExactCommandCount ||
        scratch.initialCommandCount > storage.initialVcExactCommandCount - scratch.initialCommandBase ||
        storage.initialVcExactCommandCount > engine.actionPlayCommandScratch.size()) return false;
    const auto sameArm = [](const harken::TimelineArmToken& a, const harken::TimelineArmToken& b) noexcept {
        return a.slot == b.slot && a.generation == b.generation &&
            a.renderSlot == b.renderSlot && a.renderGeneration == b.renderGeneration;
    };
    std::array<harken::TimelineArmToken, 2> arms{};
    std::uint32_t offset = scratch.initialCommandBase;
    const auto end = offset + scratch.initialCommandCount;
    for (std::size_t i = 0; i < 2; ++i) {
        const auto& side = storage.initialFrontierSides[i];
        auto* service = engine.ResolvePlayableService(side.service);
        harken::SchedulePageGroupView group{};
        if (service == nullptr || !service->InvocationValid() ||
            service->invocation != scratch.row->invocation ||
            service->invocationGeneration != scratch.row->invocationGeneration ||
            !engine.playablePartitions.Owns(service->partition, service->identity) ||
            !engine.timelinePool.MatchesCommittedScheduleGroupSlice(
                scratch.variableControlInitialCommittedSlices[i], side.group) ||
            !engine.timelinePool.ResolveScheduleGroupSliceProducer(side.group, &group) ||
            group.memberCount != 1 || group.members == nullptr ||
            side.decision.slot != group.identity.decision.slot ||
            side.decision.generation != group.identity.decision.generation) return false;
        arms[i] = group.members[0];
        std::size_t foundSlot = SIZE_MAX;
        for (std::uint32_t leaf = 0; leaf < service->scheduleLeafCount; ++leaf) {
            std::size_t logical = 0, physical = 0;
            if (!ResolveImmediateInitialMemberSlots(engine, *service, leaf, &logical, &physical) ||
                physical >= engine.PlayableMemberCount()) return false;
            if (!sameArm(engine.ReadPlayableMember(physical).arm, arms[i])) continue;
            if (foundSlot != SIZE_MAX) return false;
            foundSlot = physical;
        }
        if (foundSlot == SIZE_MAX || engine.ReadPlayableMember(foundSlot).startFrame != held.frame)
            return false;
    }
    std::array<bool, 2> matched{};
    for (std::uint32_t leaf = 0; leaf < scratch.voiceStartCount; ++leaf) {
        const auto& prepared = scratch.voiceStarts[leaf];
        if (prepared.commandCount == 0 || prepared.commandCount > end - offset ||
            prepared.commandCount > prepared.commands.size()) return false;
        const auto& head = engine.actionPlayCommandScratch[offset];
        if (head.opcode != harken::kOpcodePlay ||
            head.payload.play.batch.batchKind != harken::PlayLedBatchKind::TimelineArm ||
            head.payload.play.batch.batchVersion != harken::kPlayLedBatchVersion ||
            head.payload.play.batch.batchCommandCount != prepared.commandCount) return false;
        std::size_t member = SIZE_MAX;
        for (std::size_t i = 0; i < 2; ++i) {
            const auto packed = (static_cast<std::uint64_t>(arms[i].generation) << 32) | arms[i].slot;
            const auto render = (static_cast<std::uint64_t>(arms[i].renderGeneration) << 32) | arms[i].renderSlot;
            if (head.payload.play.handle == render && head.payload.play.batch.armToken == packed &&
                sameArm(prepared.arm, arms[i])) member = i;
        }
        if (member == SIZE_MAX || matched[member]) return false;
        for (std::uint32_t index = 0; index < prepared.commandCount; ++index)
            if (std::memcmp(&engine.actionPlayCommandScratch[offset + index], &prepared.commands[index],
                    sizeof(harken::CommandRecord)) != 0) return false;
        matched[member] = true;
        offset += prepared.commandCount;
    }
    if (offset != end || !matched[0] || !matched[1]) return false;
    harken::PrivateUnboundPageArmRetirementProof proof{};
    if (!engine.timelinePool.ProvePrivateUnboundPageArmRetirement(
            scratch.variableControlInitialCommittedSlices[0], scratch.variableControlInitialCommittedSlices[1],
            engine.timelineArms, arms, held.frame, &proof)) return false;
    harken::ScheduledTransactionPool::ConsumePrivateUnboundPageArmRetirement(std::move(proof));
    for (std::size_t i = 0; i < 2; ++i) storage.retiredInitialVcArms[i] = arms[i];
    storage.retiredInitialVcArmCount = 2;
    storage.retiredInitialVcAttemptGeneration = storage.generation;
    storage.initialVcUnboundRetirementConsumed = true;
    return true;
}

bool PreparePrivateInitialVariableControlArmRetirement(
    harken::Engine& engine, harken::EngineActionPlayScratch& scratch) noexcept {
    if (scratch.storage.initialVcExactCommandAttemptGeneration !=
            scratch.storage.generation ||
        scratch.storage.initialVcExactCommandCount == 0 ||
        scratch.row == nullptr ||
        scratch.initialFrontierSideCount == 0 ||
        !scratch.frontierDescriptor.entry.Valid()) return false;
    auto& storage = scratch.storage;
    if (storage.retiredInitialVcAttemptGeneration != 0) {
        if (storage.retiredInitialVcAttemptGeneration != storage.generation ||
            storage.retiredInitialVcArmCount == 0) return false;
        for (std::uint32_t index = 0;
             index < storage.retiredInitialVcArmCount; ++index) {
            harken::ArmState state{};
            if (engine.timelineArms.State(storage.retiredInitialVcArms[index],
                                          &state)) return false;
        }
        return true;
    }
    if (storage.initialVcExactCommandCount > engine.actionPlayCommandScratch.size() ||
        scratch.initialFrontierSideCount > storage.initialFrontierSides.size())
        return false;
    const auto sameArm = [](const harken::TimelineArmToken& a,
                            const harken::TimelineArmToken& b) noexcept {
        return a.slot == b.slot && a.generation == b.generation &&
               a.renderSlot == b.renderSlot &&
               a.renderGeneration == b.renderGeneration;
    };
    std::size_t memberCount = 0;
    for (std::uint32_t sideIndex = 0;
         sideIndex < scratch.initialFrontierSideCount; ++sideIndex) {
        const auto& side = storage.initialFrontierSides[sideIndex];
        auto* service = engine.ResolvePlayableService(side.service);
        harken::SchedulePageGroupView group{};
        harken::ScheduleExactGroupSnapshot exact{};
        const bool foundGroup = engine.timelinePool.ResolveScheduleGroupSliceProducer(
            side.group, &group);
        const bool foundExact = engine.timelinePool.CaptureExactScheduleGroup(
            side.group, &exact);
        if (service == nullptr || !service->partition.Valid() ||
            service->invocation != scratch.row->invocation ||
            service->invocationGeneration !=
                scratch.row->invocationGeneration ||
            !engine.playablePartitions.Owns(service->partition,
                                             service->identity) ||
            !side.group.Exact() ||
            side.group.backing != harken::ScheduleGroupBacking::Page ||
            !foundGroup || !foundExact ||
            !(group.identity == side.group) || group.memberCount == 0 ||
            group.members == nullptr || group.frontier == nullptr ||
            group.lease == nullptr || exact.memberCount != group.memberCount ||
            exact.page.frozen || exact.page.publishCutoffFrame != 0 ||
            exact.pageStamp != UINT64_MAX ||
            exact.emptyPageStamp != UINT64_MAX ||
            exact.lastAudioSequence != 0 ||
            exact.readerPins != (exact.frontierPinsOwned ? 1u : 0u) ||
            exact.frontierDependents != 0 ||
            exact.effectiveLease.state != harken::AudioSliceState::Ready ||
            group.frontier->role != harken::FrontierGroupRole::EntryMember ||
            !(group.frontier->entry == scratch.frontierDescriptor.entry) ||
            !(group.frontier->primary == scratch.frontierDescriptor.primary) ||
            !(group.frontier->operation.group == side.group) ||
            group.frontier->operation.owner.serviceSlot !=
                service->identity.slot ||
            group.frontier->operation.owner.serviceGeneration !=
                service->identity.generation ||
            group.frontier->operation.owner.invocation !=
                scratch.frontierDescriptor.entry.owner.invocation ||
            group.frontier->operation.owner.invocationEpoch !=
                scratch.frontierDescriptor.entry.owner.invocationEpoch ||
            group.memberCount > storage.pendingInitialVcRetirement.size() -
                                    memberCount) return false;
        for (std::uint16_t member = 0; member < group.memberCount; ++member) {
            const auto arm = group.members[member];
            std::size_t foundSlot = SIZE_MAX;
            for (std::uint32_t leaf = 0; leaf < service->scheduleLeafCount;
                 ++leaf) {
                std::size_t logicalSlot = 0;
                std::size_t physicalSlot = 0;
                if (!ResolveImmediateInitialMemberSlots(engine, *service, leaf,
                        &logicalSlot, &physicalSlot) ||
                    physicalSlot >= engine.PlayableMemberCount())
                    return false;
                if (!sameArm(engine.ReadPlayableMember(physicalSlot).arm, arm))
                    continue;
                if (foundSlot != SIZE_MAX) return false;
                foundSlot = physicalSlot;
            }
            if (foundSlot == SIZE_MAX ||
                arm.slot >= engine.initialFrontierArmPins.size()) return false;
            auto& owned = engine.initialFrontierArmPins[arm.slot];
            const auto* row = engine.timelineArms.Resolve(arm);
            if (row == nullptr ||
                row->frontierReaderPins.load(std::memory_order_acquire) !=
                    (owned.pin.Valid() ? 1u : 0u) ||
                (owned.pin.Valid() &&
                 (!sameArm(owned.arm, arm) ||
                  !(owned.entry == scratch.frontierDescriptor.entry))) ||
                row->frontierAdmission != group.frontier ||
                row->frontierAdmissionLease != group.lease ||
                row->frontierActiveLease.load(std::memory_order_acquire) !=
                    nullptr ||
                row->frontierLastReadSequence.load(std::memory_order_acquire) !=
                    0) return false;
            const std::uint64_t packed =
                (static_cast<std::uint64_t>(arm.generation) << 32) | arm.slot;
            const VnVoiceHandle render =
                (static_cast<std::uint64_t>(arm.renderGeneration) << 32) |
                arm.renderSlot;
            std::uint32_t matchingPlay = 0;
            for (std::uint32_t commandIndex = 0;
                 commandIndex < storage.initialVcExactCommandCount; ++commandIndex) {
                const auto& command =
                    engine.actionPlayCommandScratch[commandIndex];
                if (command.opcode != harken::kOpcodePlay ||
                    command.payload.play.batch.batchKind !=
                        harken::PlayLedBatchKind::TimelineArm) continue;
                if (command.payload.play.handle == render ||
                    command.payload.play.batch.armToken == packed) {
                    if (command.payload.play.handle != render ||
                        command.payload.play.batch.armToken != packed ||
                        command.payload.play.batch.batchVersion !=
                            harken::kPlayLedBatchVersion ||
                        command.payload.play.batch.batchCommandCount == 0)
                        return false;
                    ++matchingPlay;
                }
            }
            if (matchingPlay != 1) return false;
            storage.pendingInitialVcRetirement[memberCount++] = {
                arm, {side.decision}, member,
                engine.ReadPlayableMember(foundSlot).startFrame,
                group.frontier, group.lease, &owned.pin};
        }
    }
    if (memberCount == 0 ||
        memberCount > storage.pendingInitialVcRows.size() ||
        memberCount > storage.retiredInitialVcArms.size()) return false;
    if (!engine.timelineArms.BeginUnpublishedPendingRetirement(
            storage.pendingInitialVcRetirement.data(), memberCount,
            storage.pendingInitialVcRows.data(),
            storage.pendingInitialVcRows.size(), &storage.initialVcRetirementProof)) return false;
    storage.initialVcRetirementEntry = scratch.frontierDescriptor.entry;
    storage.initialVcRetirementPrimary = scratch.frontierDescriptor.primary;
    storage.initialVcRetirementDecisionsOpen = false;
    return true;
}

bool FinishPrivateInitialVariableControlArmRetirement(
    harken::Engine& engine, harken::EngineActionPlayScratch& scratch) noexcept {
    auto& storage = scratch.storage;
    if (!storage.initialVcRetirementProof.Valid() || !storage.initialVcRetirementDecisionsOpen ||
        storage.initialVcRetirementEntry != scratch.frontierDescriptor.entry ||
        storage.initialVcRetirementPrimary != scratch.frontierDescriptor.primary ||
        !engine.decisions.IsOpen(scratch.frontierCoordinator)) return false;
    const auto memberCount = storage.initialVcRetirementProof.Count();
    if (!engine.timelineArms.FinishUnpublishedPendingRetirement(&storage.initialVcRetirementProof))
        return false;
    for (std::size_t index = 0; index < memberCount; ++index) {
        storage.retiredInitialVcArms[index] =
            storage.pendingInitialVcRetirement[index].arm;
        auto& owned = engine.initialFrontierArmPins[storage.retiredInitialVcArms[index].slot];
        owned.arm = {};
        owned.entry = {};
    }
    storage.retiredInitialVcArmCount = static_cast<std::uint32_t>(memberCount);
    storage.retiredInitialVcAttemptGeneration = storage.generation;
    return true;
}

bool CancelLedgerOwnedVariableControlInitial(harken::Engine& engine,
    harken::EngineActionPlayScratch& scratch, const ImmediateActionPlan* plan,
    ImmediateActionReleaseWait* wait) noexcept {
    ReleasePreparedTimelineVoiceProofs(scratch);
    if (plan != nullptr && plan->playCommandsCancelledUnpublished &&
        plan->reservedCohortAttempt == nullptr) {
        scratch.storage.initialVcExactCommandAttemptGeneration =
            scratch.storage.generation;
        scratch.storage.initialVcExactCommandCount = plan->playCommandCount;
    }
    if (!scratch.storage.ownerLedger.Cancel(scratch.storage.generation) ||
        !engine.ClosePendingVariableGroupsForAttempt(scratch.storage)) return false;
    if (!scratch.playableTreeExecutor.RollbackCommitted(engine.playableInstances)) {
        return false;
    }
    if (!DetachVariableControlPrivateRollbackEdges(engine, scratch)) {
        return false;
    }
    if (!ReleaseVariableControlRollbackNestedServices(engine, scratch)) {
        return false;
    }
    scratch.variableControlTreeTokensAdopted = false;
    scratch.variableControlOuterTreeTokensAdopted = false;
    if (!ReleaseCancelledFrontierServices(engine, scratch)) {
        return false;
    }
    if (scratch.row != nullptr) {
        const auto reset = ResetPlayableStartRow(engine, *scratch.row, &scratch);
        if (reset != PlayableStartResetResult::Released) {
            if (reset == PlayableStartResetResult::Deferred && wait != nullptr)
                *wait = ImmediateActionReleaseWait::DeferredContainerCleanup;
            return false;
        }
    }
    scratch.row = nullptr;
    scratch.storage.variableControlRollbackStage =
        harken::EngineActionPlayStorage::VariableControlRollbackStage::ParentReleased;
    const bool finished = FinishVariableControlPrivateRollback(engine, scratch, plan);
    return finished;
}

bool CaptureFullyPrivateAbortVoices(harken::Engine& engine,
    harken::EngineImmediateEntryAttempt& attempt,
    bool allowPublished = false) noexcept {
    if (attempt.producerAbortVoicesCaptured) return true;
    std::uint32_t captured = 0;
    for (std::uint32_t slot = 0; slot < engine.sourceTerminals.Capacity(); ++slot) {
        const auto* source = engine.sourceTerminals.At(slot);
        if (!source->occupied) continue;
        const auto* service = engine.ResolveSourceResourceOwner(
            source->resourceOwner);
        if (service == nullptr ||
            !service->BelongsToImmediateCohort(attempt.root) ||
            service->invocationGeneration != attempt.initialInvocationGeneration ||
            service->rootInstance != source->controller ||
            service->ownerInstance != source->resourceOwner.instance ||
            service->ownerEpoch != source->resourceOwner.epoch) continue;
        harken::EngineTimelineVoiceInstallIdentity installation{};
        const auto owner = engine.ledger.OwnerForRender(source->render);
        harken::TimelineArmObservation arm{};
        const bool installLive = engine.CaptureTimelineVoiceInstallIdentity(
            source->render, &installation);
        const bool armLive = installLive &&
            engine.timelineArms.Observe(installation.startArm, &arm);
        if (captured >= attempt.privateVoices.size() ||
            !installLive ||
            !installation.startArm.Valid() ||
            !installation.releaseObserver.Valid() ||
            installation.releaseObserver.slot != source->release.slot ||
            installation.releaseObserver.targetSequence !=
                source->release.targetSequence ||
            !armLive ||
            (arm.state != harken::ArmState::Armed &&
             arm.state != harken::ArmState::CancelRequested &&
             (!allowPublished || arm.state != harken::ArmState::Published)) ||
            !owner.live ||
            owner.visibility != harken::VoiceLedger::PublicVisibility::
                PlayableOwnedInternal ||
            owner.parent.internalToken != installation.rootInstance)
            return false;
        auto& voice = attempt.privateVoices[captured++];
        voice = {};
        voice.render = source->render;
        voice.rootInstance = installation.rootInstance;
        voice.leafInstance = source->leaf;
        voice.startArm = installation.startArm;
        voice.release = source->release;
        voice.source = {slot, source->generation};
        voice.service = service->identity;
        voice.serviceEpoch = service->ownerEpoch;
        voice.capturedAudioSequence = engine.mixer.BlocksRendered();
    }
    if (captured == 0) return false;
    attempt.privateVoiceCount = captured;
    attempt.producerAbortVoicesCaptured = true;
    return true;
}

bool CaptureRetiredPendingVariableAbortVoices(harken::Engine& engine,
    harken::EngineImmediateEntryAttempt& attempt, harken::EngineActionPlayScratch& producer,
    const harken::Engine::OriginalPendingVariableGroupHolder* preflight) noexcept {
    if (preflight == nullptr && attempt.producerAbortVoicesCaptured) return true;
    const auto* group = preflight != nullptr ? preflight
        : engine.OriginalPendingVariableGroupForRetirementAbort(producer, attempt);
    if (group == nullptr || group->leafCount != producer.voiceStartCount ||
        group->leafCount != producer.row->scheduleLeafCount ||
        group->leafCount + group->futureSourceCount > attempt.privateVoices.size()) return false;
    std::uint32_t count = 0;
    const auto capture = [&](const harken::EnginePreparedTimelineVoiceStart& start,
        harken::EnginePlayableServiceReference service, harken::PlayableInstanceHandle leaf) noexcept {
        if (!engine.PendingVariableRetiredSourceMatches(start) || start.prepared ||
            !service.Valid() || leaf == 0 || start.armPreparation.programGeneration != leaf) return false;
        const auto index = count++;
        if (preflight != nullptr) return true;
        auto& voice = attempt.privateVoices[index];
        voice = {};
        voice.render = start.renderHandle;
        voice.rootInstance = group->root.OriginalHandle();
        voice.leafInstance = leaf;
        voice.startArm = start.arm;
        voice.release = start.releaseObserver;
        voice.source = start.sourceTerminal;
        voice.service = service.token;
        voice.serviceEpoch = service.epoch;
        voice.capturedAudioSequence = engine.mixer.BlocksRendered();
        voice.armCancelRequested = true;
        return true;
    };
    for (std::uint32_t index = 0; index < group->leafCount; ++index) {
        const auto& start = producer.voiceStarts[index];
        if (!harken::OriginalSourceSubmissionRegistry::SameToken(start.arm, group->leafArms[index]) ||
            !capture(start, group->reference, start.armPreparation.programGeneration)) return false;
    }
    for (const auto& original : engine.pendingVariableFutureSources) {
        if (original.group != group) continue;
        const auto* queue = engine.ResolvePlayableService(original.service);
        harken::SourceTerminalToken terminal{};
        if (queue == nullptr || !queue->InvocationValid() || &queue->Invocation() != producer.row->invocation ||
            queue->partition.slot != original.partition.slot || queue->partition.generation != original.partition.generation ||
            queue->queueInstance.slot != original.queue.slot || queue->queueInstance.generation != original.queue.generation ||
            !engine.CapturePendingVariableRetiredFutureTerminal(original, &terminal)) return false;
        // The Queue owns transferred future starts; their old scratch is no longer an issuer.
        const auto index = count++;
        if (preflight != nullptr) continue;
        auto& voice = attempt.privateVoices[index];
        voice = {};
        voice.render = harken::OriginalSourceSubmissionRegistry::RenderOf(original.arm);
        voice.rootInstance = group->root.OriginalHandle();
        voice.leafInstance = original.programGeneration;
        voice.startArm = original.arm;
        voice.release = original.release;
        voice.source = terminal;
        voice.service = original.service.token;
        voice.serviceEpoch = original.service.epoch;
        voice.capturedAudioSequence = engine.mixer.BlocksRendered();
        voice.armCancelRequested = true;
    }
    // Inspect active issuers, including partial starts beyond their published counts.
    for (const auto& scratch : engine.actionPlayScratch) {
        if (scratch.storage.phase == harken::EngineFrontierAttemptPhase::Free) continue;
        const auto sameInvocation = [&](const harken::EnginePlayableServiceRow* row) noexcept {
            return row != nullptr && row->invocation == producer.row->invocation &&
                row->invocationGeneration == producer.row->invocationGeneration;
        };
        const auto* continuation = engine.ResolvePlayableService(scratch.continuationService);
        const auto* replacement = engine.ResolvePlayableService(scratch.pendingVariableReplacementService);
        if (!sameInvocation(scratch.row) && !sameInvocation(continuation) && !sameInvocation(replacement) &&
            !engine.OriginalPreparingStorageBelongsToInvocation(scratch.storage, *producer.row->invocation)) continue;
        if (scratch.row != nullptr &&
            (!engine.MatchesOriginalPlayableServiceStorage(*scratch.row) || !scratch.row->InvocationValid())) return false;
        if (!scratch.storage.ownerLedger.TransferredFor(scratch.storage.generation) ||
            !scratch.playableTreeExecutor.PublishedOwnershipTransferred() ||
            scratch.playableTreeExecutor.InstanceCommitProofsHeld() || scratch.playableTreeExecutor.ParentLinkProofHeld() ||
            scratch.playableTreeExecutor.ContainerCommitProofsHeld())
            return false;
        for (std::size_t node = 0; node < scratch.playableTreeExecutor.PreparedInstanceCensusCount(); ++node) {
            const auto* instance = scratch.playableTreeExecutor.PreparedInstanceCensusToken(node);
            if (instance == nullptr || instance->Valid()) return false;
        }
        const auto containerLimit = scratch.playableTreeExecutor.ContainerReservationCount() +
            harken::PreparedPlayableTreeStep::kAdoptedReservationCapacity;
        for (std::size_t node = 0; node < containerLimit; ++node) {
            const auto* container = scratch.playableTreeExecutor.PreparedContainerToken(node);
            if (container == nullptr) break;
            if (container->Valid()) return false;
        }
        const auto matches = [&](const auto& starts) noexcept {
            for (std::size_t index = 0; index < starts.size(); ++index) {
                const auto& start = starts[index];
                const bool held = start.prepared || start.arm.Valid() || start.renderHandle != 0 || start.sourceTerminal.Valid() ||
                    start.ledgerSlot != UINT32_MAX || start.voiceOwnershipHeld || start.ledgerOwnershipHeld || start.armOwnershipHeld ||
                    start.initialVariableReadUse.Valid() || start.completionProgressBound || start.inheritedStopCommitted ||
                    start.inheritedStop.ownsOperation || start.inheritedStop.operationSlot != UINT32_MAX ||
                    start.inheritedStop.firstResource != UINT32_MAX || start.inheritedStop.resourceCount != 0 ||
                    std::any_of(start.effectOwnershipHeld.begin(), start.effectOwnershipHeld.end(), [](bool effect) { return effect; });
                if (!held) continue;
                if (&scratch != &producer || index >= group->leafCount || &start != &producer.voiceStarts[index] ||
                    !harken::OriginalSourceSubmissionRegistry::SameToken(start.arm, group->leafArms[index]) ||
                    !engine.PendingVariableRetiredSourceMatches(start)) return false;
                const auto& owner = producer.voiceStarts.Owners()[index];
                if (owner.engine != &engine || owner.token != &start || !owner.committed || start.prepared) return false;
            }
            return true;
        };
        if (!matches(scratch.voiceStarts) || !matches(scratch.queueSuccessorVoiceStarts)) return false;
        for (const auto side : scratch.VoiceOwnerContextSides()) {
            for (const auto& owner : side) {
                if (!owner.committed && !owner.armCommitProof.Valid() && !owner.ledgerCommitProof.Valid() &&
                    !owner.voiceCommitProof.Valid() && !owner.HasEffectCommitProofs()) continue;
                std::uint32_t matches = 0;
                for (std::uint32_t index = 0; index < group->leafCount; ++index)
                    matches += &scratch == &producer && &owner == &producer.voiceStarts.Owners()[index] &&
                        owner.engine == &engine && owner.token == &producer.voiceStarts[index] && owner.committed &&
                        engine.PendingVariableRetiredSourceMatches(producer.voiceStarts[index]);
                if (matches != 1) return false;
            }
        }
    }
    // An unrelated live Source in this same invocation cannot disappear from the census.
    for (std::uint32_t slot = 0; slot < engine.sourceTerminals.Capacity(); ++slot) {
        const auto& source = *engine.sourceTerminals.At(slot);
        if (!source.occupied) continue;
        const auto* service = engine.ResolveSourceResourceOwner(source.resourceOwner);
        if (source.controller != group->root.OriginalHandle() &&
            (service == nullptr || service->invocation != producer.row->invocation)) continue;
        if (service == nullptr || !service->InvocationValid() || !engine.voices.ReleaseObserved(source.release)) return false;
        std::uint32_t matches = 0;
        for (std::uint32_t index = 0; index < group->leafCount; ++index) {
            const auto& start = producer.voiceStarts[index];
            matches += source.render == start.renderHandle && source.leaf == start.armPreparation.programGeneration &&
                source.release.slot == start.releaseObserver.slot && source.release.targetSequence == start.releaseObserver.targetSequence &&
                start.sourceTerminal.slot == slot && start.sourceTerminal.generation == source.generation;
        }
        for (const auto& original : engine.pendingVariableFutureSources) {
            if (original.group != group) continue;
            harken::SourceTerminalToken terminal{};
            if (!engine.CapturePendingVariableRetiredFutureTerminal(original, &terminal)) return false;
            matches += source.render == harken::OriginalSourceSubmissionRegistry::RenderOf(original.arm) &&
                source.leaf == original.programGeneration && service->identity == original.service.token &&
                source.release.slot == original.release.slot && source.release.targetSequence == original.release.targetSequence &&
                terminal.slot == slot && terminal.generation == source.generation;
        }
        if (matches != 1) return false;
    }
    if (count != group->leafCount + group->futureSourceCount || count == 0) return false;
    if (preflight != nullptr) return true;
    attempt.privateVoiceCount = count;
    attempt.producerAbortVoicesCaptured = true;
    return true;
}

std::optional<harken::EngineQueueLaneRecordView> BorrowQueueLaneRecord(
    harken::Engine& engine, bool continuation, std::uint32_t index) noexcept {
    if (continuation) {
        if (index >= engine.queueContinuationRecords.size() || !engine.queueContinuationRecords[index].occupied)
            return std::nullopt;
        return harken::EngineQueueLaneRecordView(engine.queueContinuationRecords[index]);
    }
    if (index >= engine.queueFutureRecords.size() || !engine.queueFutureRecords[index].occupied) return std::nullopt;
    return harken::EngineQueueLaneRecordView(engine.queueFutureRecords[index]);
}

bool ProveUnboundInitialVariableQueueRecord(
    harken::Engine& engine, const harken::EngineImmediateEntryAttempt& attempt,
    const harken::EngineActionPlayScratch& producer,
    const harken::EngineQueueLaneRecordView& record, bool continuation) noexcept {
    const bool canonical = !continuation;
    if (!engine.immediateActionLane.OwnsNeverCommitted(
            attempt.lane, attempt.root) ||
        producer.row == nullptr ||
        producer.storage.phase !=
            harken::EngineFrontierAttemptPhase::PrivateCommitted)
        return false;
    const auto* holder = engine.ResolvePlayableService(
        record.service, record.ownerInstance, record.ownerEpoch);
    if (holder == nullptr) return false;
    const auto owner = engine.playableInstances.Classify(holder->ownerInstance);
    const auto parent = engine.playableInstances.Classify(owner.parent);
    const auto root = engine.playableInstances.Classify(producer.row->rootInstance);
    const harken::FrontierOwnerIdentity expectedOwner{holder->ownerInstance, holder->ownerEpoch,
        owner.parent, owner.parent == 0 ? 0 : parent.scheduleEpoch,
        producer.row->rootInstance, root.scheduleEpoch, holder->identity.slot, holder->identity.generation};
    if (!record.occupied || record.generation == 0 ||
        record.root != attempt.root ||
        record.attemptGeneration != attempt.generation ||
        !record.descriptor.Valid() || !record.primaryGroup.Exact() ||
        !(record.descriptor.primary == record.primaryGroup) ||
        record.descriptor.entry.attempt != attempt.generation ||
        record.descriptor.entry.coordinator.slot != record.coordinator.slot ||
        record.descriptor.entry.coordinator.generation !=
            record.coordinator.generation ||
        record.primaryGroup.backing !=
            harken::ScheduleGroupBacking::ImmediateLane ||
        !owner.live || owner.scheduleEpoch != holder->ownerEpoch || !root.live ||
        (owner.parent != 0 && !parent.live) || !expectedOwner.Valid() ||
        !(record.descriptor.entry.owner == expectedOwner) || !holder->InvocationValid() ||
        !IsPlayableServiceDescendant(engine, *holder, *producer.row) ||
        !holder->BelongsToImmediateCohort(attempt.root) ||
        holder->invocation != producer.row->invocation ||
        holder->invocationGeneration != producer.row->invocationGeneration ||
        holder->queueFirstContinuationLane != continuation ||
        (canonical && (!holder->QueuePayload().canonicalInitialQueueDecision.Valid() ||
            !SameCanonicalDecision(holder->QueuePayload().canonicalInitialQueueDecision, record.memberDecision) ||
            !SameCanonicalDecision(record.initialDecision, record.memberDecision))) ||
        holder->queueInstance.slot != record.queue.slot ||
        holder->queueInstance.generation != record.queue.generation ||
        holder->QueueFiling().queueDecision.slot != record.memberDecision.slot ||
        holder->QueueFiling().queueDecision.generation != record.memberDecision.generation ||
        record.coordinatorArmGroupPrepared ||
        record.coordinatorReservation.Valid() ||
        !record.coordinatorArmGroup.Valid() ||
        !engine.decisions.Contains(record.coordinator) ||
        engine.decisions.ResolveFrontierActivation(record.coordinator) !=
            nullptr ||
        engine.decisions.HasFrontierDecisionBinding(record.coordinator))
        return false;

    harken::DecisionCommittedSnapshot decision{};
    harken::DecisionParticipantRef participant{};
    harken::ArmGroupSnapshot arms{};
    harken::SchedulePageGroupView primary{};
    if (!engine.decisions.CaptureCommitted(record.coordinator, &decision) ||
        decision.audioState != harken::AudioGroupState::Pending ||
        decision.consumedSlices != 0 || decision.lastAudioSequence != 0 ||
        decision.futurePinCount != 0 ||
        decision.ticket.sequence != producer.row->ticket ||
        decision.world != record.descriptor.worldGeneration ||
        decision.transport != record.primaryGroup.transportEpoch ||
        decision.continuationGeneration != attempt.generation ||
        decision.sliceCount != 1 || decision.participantCount != 1 ||
        decision.pages.slot != record.primaryGroup.committedRow ||
        decision.pages.generation !=
            record.primaryGroup.rowClaimGeneration ||
        decision.armGroup.slot != record.coordinatorArmGroup.slot ||
        decision.armGroup.generation !=
            record.coordinatorArmGroup.generation ||
        !engine.decisions.CaptureCommittedParticipant(
            record.coordinator, 0, &participant) ||
        participant.kind != harken::DecisionParticipantKind::Subdecision ||
        participant.slot != record.memberDecision.slot ||
        participant.generation != record.memberDecision.generation ||
        !engine.armGroups.Capture(record.coordinatorArmGroup, &arms) ||
        arms.state != harken::ArmGroupState::Ready ||
        arms.parent.slot != record.coordinator.slot ||
        arms.parent.generation != record.coordinator.generation ||
        arms.memberCount != 0 || arms.tombstonedCount != 0 ||
        !engine.timelinePool.PrivateScheduleGroupBindable(
            record.primaryGroup) ||
        !engine.timelinePool.ResolveScheduleGroupSliceProducer(
            record.primaryGroup, &primary) ||
        primary.frontier != nullptr || primary.lease == nullptr ||
        primary.memberCount != 0 || primary.sourceControlCount != 0)
        return false;

    return true;
}

bool ProveUnboundInitialVariableControlAbort(
    harken::Engine& engine, const harken::EngineImmediateEntryAttempt& attempt,
    harken::EngineActionPlayScratch& producer,
    const harken::Engine::OriginalPendingVariableGroupHolder* retiredPreflight) noexcept {
    const bool continuation = attempt.queueContinuationCount == 1 && attempt.queueFutureCount == 0;
    const bool canonical = attempt.queueContinuationCount == 0 && attempt.queueFutureCount == 1;
    if (!continuation && !canonical) return false;
    auto borrowed = BorrowQueueLaneRecord(engine, continuation,
        continuation ? attempt.queueContinuationHead : attempt.queueFutureHead);
    if (!borrowed || borrowed->next != UINT32_MAX ||
        !ProveUnboundInitialVariableQueueRecord(engine, attempt, producer, *borrowed, continuation)) return false;
    const auto& record = *borrowed;
    const auto* holder = engine.ResolvePlayableService(record.service, record.ownerInstance, record.ownerEpoch);
    if (holder == nullptr || holder->invocationGeneration != attempt.initialInvocationGeneration) return false;
    const auto* retired = retiredPreflight != nullptr ? retiredPreflight : attempt.producerAbortRetiredSources
        ? engine.OriginalPendingVariableGroupForRetirementAbort(producer, attempt) : nullptr;
    if (attempt.producerAbortRetiredSources && retired == nullptr) return false;
    if (retired != nullptr) {
        if (!engine.PendingVariableGroupSourcesSettled(*retired)) return false;
        for (const auto& original : engine.pendingVariableQueueNativeOrigins) {
            if (original.group != retired) continue;
            const auto* service = engine.ResolvePlayableService(original.service);
            if (original.disposed || original.scope.cohortRoot != attempt.root ||
                original.attemptGeneration != attempt.generation || service == nullptr ||
                service->partition.slot != original.partition.slot || service->partition.generation != original.partition.generation ||
                service->queueInstance.slot != original.queue.slot || service->queueInstance.generation != original.queue.generation ||
                original.identity.committedRow >= engine.originalQueueGroupHolders.size() ||
                !engine.timelinePool.PrivateScheduleGroupBindable(original.identity) ||
                !engine.timelinePool.IsOriginalQueueFutureGroupRegistrationFor(
                    engine.originalQueueGroupHolders[original.identity.committedRow], original.identity, attempt.root) ||
                !engine.MatchesPendingVariableRetiredNativeScope(*retired, original.identity,
                    original.scope.cohortRoot, original.scope.provisionalAnchorFrame, original.scope.input))
                return false;
        }
    }
    auto& groups = engine.initialQueueLaneGroupsScratch;
    const auto count = retired != nullptr
        ? engine.timelinePool.CaptureLiveImmediateLaneCohortGroups(attempt.root, groups.data(), groups.size())
        : engine.timelinePool.CaptureImmediateLaneCohortGroups(attempt.root, groups.data(), groups.size());
    if (count == 0 || count > groups.size()) return false;
    bool foundPrimary = false;
    std::uint32_t retiredSounds = 0;
    std::array<harken::TimelineArmToken, 2u * harken::kMaxKnownScheduleLeaves> retiredArms{};
    for (std::size_t index = 0; index < count; ++index) {
        const auto& group = groups[index];
        if (retired == nullptr && (group.laneSlot != attempt.lane.slot ||
            group.laneGeneration != attempt.lane.generation))
            return false;
        foundPrimary |= group.identity == record.primaryGroup;
        harken::SchedulePageGroupView view{};
        if (!engine.timelinePool.ResolveScheduleGroupSliceProducer(
                group.identity, &view)) return false;
        if (retired != nullptr) {
            std::uint32_t matches = 0;
            harken::ScheduleGroupSliceInput expectedScope{};
            std::uint64_t expectedAnchor = producer.row->startFrame;
            for (const auto& original : engine.pendingVariableQueueNativeOrigins) {
                if (original.group != retired || original.identity != group.identity) continue;
                if (original.scope.input.memberCount != view.memberCount ||
                    original.scope.input.sourceControlCount != view.sourceControlCount) return false;
                ++matches;
                expectedScope = original.scope.input;
                expectedAnchor = original.scope.provisionalAnchorFrame;
            }
            const bool queueScope = matches != 0;
            const bool bound = group.laneSlot == attempt.lane.slot && group.laneGeneration == attempt.lane.generation;
            const bool unbound = group.laneSlot == UINT32_MAX && group.laneGeneration == 0;
            if (!bound && (queueScope || !unbound)) return false;
            if (group.identity == producer.frontierDescriptor.primary) {
                harken::DecisionReserveRequest input{};
                input.ticket.sequence = producer.row->ticket;
                input.world = producer.row->Invocation().worldGeneration;
                input.transport = producer.continuationTransportEpoch;
                input.expectedContinuationGeneration = producer.storage.generation;
                input.sliceCount = 1;
                harken::ArmGroupSnapshot coordinator{};
                harken::FrontierOwnerIdentity owner{};
                if (view.memberCount != 0 || view.sourceControlCount != 0 ||
                    producer.continuationTransportEpoch != engine.timelinePool.Epoch() ||
                    !SameCanonicalDecision(group.identity.decision, producer.frontierCoordinator) ||
                    !engine.decisions.MatchesOpenReservation(producer.frontierCoordinator, input) ||
                    !engine.armGroups.Capture(producer.frontierCoordinatorGroup, &coordinator) ||
                    coordinator.memberCount != 0 || !SameCanonicalDecision(coordinator.parent, producer.frontierCoordinator) ||
                    !CapturePrivateInitialVcPreparedOwner(engine, producer, &owner) ||
                    producer.frontierDescriptor.entry.owner != owner ||
                    !SameCanonicalDecision(producer.frontierDescriptor.entry.coordinator, producer.frontierCoordinator) ||
                    producer.frontierDescriptor.entry.attempt != producer.storage.generation ||
                    producer.frontierDescriptor.programGeneration != producer.storage.generation ||
                    producer.frontierDescriptor.worldGeneration != input.world ||
                    producer.frontierDescriptor.worldSemanticFingerprint != producer.row->root.expectedProgramSemanticFingerprint)
                    return false;
                expectedScope.executeFrame = producer.row->startFrame;
                expectedScope.decision = producer.frontierCoordinator;
                ++matches;
            }
            const auto sideMatches = [&](const harken::EnginePlayableServiceRow& service,
                const harken::VariableControlInstanceTable::OriginalInitialSideReceipt& receipt,
                harken::VariableControlSide side) noexcept {
                const bool discrete = side == harken::VariableControlSide::Discrete;
                const auto native = discrete ? service.InitialLaneDiscreteGroup() : service.InitialLaneContinuousGroup();
                if (!(native == group.identity)) return true;
                const auto decision = discrete ? service.variableControlDiscreteDecision : service.variableControlContinuousDecision;
                const auto armGroup = discrete ? service.variableControlDiscreteArmGroup : service.variableControlContinuousArmGroup;
                const auto members = discrete ? service.variableControlInitialDiscreteMemberCount : service.variableControlInitialContinuousMemberCount;
                harken::ArmGroupSnapshot arms{};
                if (!service.InvocationValid() || service.invocation != producer.row->invocation ||
                    !engine.MatchesOriginalPlayableServiceStorage(service) || view.memberCount != members ||
                    view.sourceControlCount != 0 || !SameCanonicalDecision(group.identity.decision, decision) ||
                    !engine.armGroups.Capture(armGroup, &arms) || arms.memberCount != members ||
                    !SameCanonicalDecision(arms.parent, decision) ||
                    !engine.MatchesPendingVariableRetiredInitialSide(*retired, service, receipt, side)) return false;
                for (std::uint16_t member = 0; member < view.memberCount; ++member) {
                    const auto expected = discrete ? service.variableControlInitialArms.Discrete()[member]
                        : service.variableControlInitialArms.Continuous()[member];
                    harken::ArmGroupMemberSnapshot actual{};
                    harken::TimelineArmObservation observation{};
                    if (!harken::OriginalSourceSubmissionRegistry::SameToken(view.members[member], expected) ||
                        !engine.armGroups.CaptureMember(armGroup, member, &actual) ||
                        !harken::OriginalSourceSubmissionRegistry::SameToken(actual.token, expected) ||
                        !engine.timelineArms.Observe(expected, &observation) || observation.memberIndex != member ||
                        !SameCanonicalDecision(observation.parentGroup.decision, decision)) return false;
                }
                expectedScope = {};
                expectedScope.executeFrame = producer.row->startFrame;
                expectedScope.decision = decision;
                expectedScope.members = discrete ? service.variableControlInitialArms.Discrete().data()
                    : service.variableControlInitialArms.Continuous().data();
                expectedScope.memberCount = static_cast<std::uint16_t>(members);
                ++matches;
                return true;
            };
            if (!sideMatches(*producer.row, retired->initialSides[0], harken::VariableControlSide::Discrete) ||
                !sideMatches(*producer.row, retired->initialSides[1], harken::VariableControlSide::Continuous)) return false;
            for (std::uint32_t side = 0; side < retired->nestedInitialSideCount; ++side) {
                const auto& saved = retired->nestedInitialSides[side];
                if (!(saved.group == group.identity)) continue;
                const auto* service = engine.ResolvePlayableService(saved.service);
                if (service == nullptr || !sideMatches(*service, saved.original, saved.side)) return false;
            }
            if (matches != 1) return false;
            if (!engine.MatchesPendingVariableRetiredNativeScope(*retired, group.identity,
                    attempt.root, expectedAnchor, expectedScope)) return false;
        }
        for (std::uint16_t member = 0; member < view.memberCount;
             ++member) {
            harken::ArmState state = harken::ArmState::Free;
            if (!engine.timelineArms.State(view.members[member], &state)) return false;
            if (retired != nullptr && member >= view.sourceControlCount) {
                if (state != harken::ArmState::Tombstoned ||
                    !engine.PendingVariableGroupHasRetiredArm(*retired, view.members[member])) return false;
                // Every saved sound belongs to exactly one actual native member.
                std::uint32_t matches = 0;
                for (std::size_t other = 0; other < count; ++other) {
                    harken::SchedulePageGroupView census{};
                    if (!engine.timelinePool.ResolveScheduleGroupSliceProducer(groups[other].identity, &census)) return false;
                    for (std::uint16_t sound = census.sourceControlCount; sound < census.memberCount; ++sound)
                        matches += harken::OriginalSourceSubmissionRegistry::SameToken(
                            census.members[sound], view.members[member]);
                }
                const auto expectedMatches = canonical && harken::Engine::SameOriginalSingleArm(view.members[member], holder->QueueFiling().queueSuccessorArm) ? 2u : 1u;
                if (matches != expectedMatches) return false;
                const bool seen = std::any_of(retiredArms.begin(), retiredArms.begin() + retiredSounds,
                    [&](const auto& arm) { return harken::Engine::SameOriginalSingleArm(arm, view.members[member]); });
                if (!seen) {
                    if (retiredSounds >= retiredArms.size()) return false;
                    retiredArms[retiredSounds++] = view.members[member];
                }
            } else if (retired != nullptr && member < view.sourceControlCount) {
                harken::TimelineArmObservation control{};
                if (!holder->QueueFiling().queueTransition.Valid() || view.sourceControlCount != 1 ||
                    !harken::Engine::SameOriginalSingleArm(view.members[member], holder->QueuePayload().queueSourceArm) ||
                    !engine.timelineArms.Observe(view.members[member], &control) || control.startedBlockSequence != 0 ||
                    (state != harken::ArmState::Armed && state != harken::ArmState::CancelRequested &&
                     state != harken::ArmState::Tombstoned)) return false;
            } else if (
                (state != harken::ArmState::Armed &&
                 state != harken::ArmState::CancelRequested))
                return false;
        }
    }
    return foundPrimary && (retired == nullptr || retiredSounds == retired->leafCount + retired->futureSourceCount);
}

void MarkAbortingVariableControlMembers(harken::Engine& engine,
    harken::EngineImmediateEntryAttempt& attempt,
    bool preserveCancellation) noexcept {
    for (auto& member : engine.playableServices) {
        if (member.PendingImmediateCohortRoot() != attempt.root ||
            !member.pendingImmediateEntry ||
            (member.phase != harken::EnginePlayableStartPhase::PendingImmediateEntry &&
             member.phase != harken::EnginePlayableStartPhase::Cancelling))
            continue;
        const bool alreadyCancelling = member.phase == harken::EnginePlayableStartPhase::Cancelling;
        for (std::uint32_t leaf = 0; leaf < member.scheduleLeafCount; ++leaf) {
            std::size_t logicalSlot = 0;
            std::size_t physicalSlot = 0;
            if (!ResolveImmediateInitialMemberSlots(
                    engine, member, leaf, &logicalSlot, &physicalSlot)) continue;
            const auto* program = ResolveInitialMemberProgram(
                engine, logicalSlot);
            if (program != nullptr)
                (void)AbortTimelineArm(engine, program->armToken);
        }
        member.pendingImmediateEntry = false;
        member.phase = harken::EnginePlayableStartPhase::Cancelling;
        // Stop/reset already chose a terminal disposition; only end the wait.
        if (alreadyCancelling || (preserveCancellation && (member.pendingCancellationIntent != 0 ||
            member.Invocation().actionTerminalReason != harken::ActionTerminalReason::None))) continue;
        member.controlLifecycle =
            harken::PlayableControlLifecycle::FailingSourceActive;
        member.controlReason = harken::PlayableControlReason::StartRefused;
        member.Invocation().actionTerminalResult =
            attempt.producerFailureCapacity ? VN_BACKPRESSURE
                                            : VN_RUNTIME_RECREATE_REQUIRED;
        member.Invocation().actionTerminalReason =
            attempt.producerFailureCapacity
                ? harken::ActionTerminalReason::Capacity
                : harken::ActionTerminalReason::RuntimeError;
    }
    attempt.producerAbortMembersMarked = true;
}

bool ServiceFullyPrivateAbortVoices(harken::Engine& engine,
    harken::EngineImmediateEntryAttempt& attempt,
    std::uint64_t observedAudioSequence) noexcept {
    for (std::uint32_t index = 0; index < attempt.privateVoiceCount; ++index) {
        auto& voice = attempt.privateVoices[index];
        if (voice.armCancelRequested) continue;
        harken::ArmState state = harken::ArmState::Free;
        if (!engine.timelineArms.State(voice.startArm, &state)) return false;
        if (state == harken::ArmState::Armed &&
            !engine.timelineArms.RequestCancel(voice.startArm)) return false;
        if (state != harken::ArmState::Armed &&
            state != harken::ArmState::CancelRequested &&
            state != harken::ArmState::Tombstoned) return false;
        voice.armCancelRequested = true;
    }
    if (!attempt.producerAbortMembersMarked)
        MarkAbortingVariableControlMembers(engine, attempt, attempt.producerAbortPendingVariableStop);
    for (std::uint32_t index = 0; index < attempt.privateVoiceCount; ++index) {
        auto& voice = attempt.privateVoices[index];
        if (voice.stopQueued || engine.voices.ReleaseObserved(voice.release))
            continue;
        if (!engine.voices.IsAlive(voice.render)) continue;
        if (engine.ledger.IsTerminating(voice.render)) {
            voice.stopQueued = true;
            voice.stopQueuedAudioSequence = observedAudioSequence;
            continue;
        }
#if defined(HARKEN_TEST_CORE_INJECTION)
        if (engine.forceInitialQueuePrivateStopPushFailureAtForTest == index) {
            harken::CommandRecord filler{};
            filler.opcode = harken::kOpcodeStop;
            filler.payload.stop.handle = UINT64_MAX;
            while (engine.commands.FreeSlots() > 0) {
                if (!engine.commands.TryPush(filler)) return false;
            }
            engine.forceInitialQueuePrivateStopRetrySequenceForTest =
                observedAudioSequence;
            engine.forceInitialQueuePrivateStopPushFailureAtForTest =
                UINT32_MAX - 1u;
        } else if (engine.forceInitialQueuePrivateStopPushFailureAtForTest ==
                   UINT32_MAX - 1u) {
            if (observedAudioSequence <=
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
        const auto* source = engine.sourceTerminals.Resolve(voice.source);
        const auto* member = source == nullptr ? nullptr : engine.ResolveSourceResourceOwner(source->resourceOwner);
        harken::MonitorControlCause cause{};
        if (member != nullptr && source->leaf == voice.leafInstance && source->render == voice.render &&
            source->release.slot == voice.release.slot && source->release.targetSequence == voice.release.targetSequence &&
            CaptureServiceControlCause(engine, *member, &cause)) {
            RecordPlayableControlTree(engine, voice.leafInstance, cause);
            MarkObservedPlayableVoiceTerminating(engine, voice.render, cause);
        } else engine.ledger.MarkTerminating(voice.render);
        voice.stopQueued = true;
        voice.stopQueuedAudioSequence = observedAudioSequence;
    }
    for (std::uint32_t index = 0; index < attempt.privateVoiceCount; ++index) {
        const auto& voice = attempt.privateVoices[index];
        const auto fence = voice.stopQueued
            ? voice.stopQueuedAudioSequence : voice.capturedAudioSequence;
        if (!engine.voices.ReleaseObserved(voice.release) ||
            engine.voices.IsAlive(voice.render) ||
            observedAudioSequence <= fence ||
            engine.ledger.OwnerForRender(voice.render).live ||
            engine.sourceTerminals.Resolve(voice.source) != nullptr ||
            engine.playableInstances.HasSourceRetirementHold(voice.leafInstance))
            return false;
    }
    return true;
}

bool CancelPartialPublishedVariableControlExposureOwner(
    harken::Engine& engine, harken::EngineImmediateEntryAttempt& attempt,
    harken::EngineActionPlayScratch& producer,
    std::uint64_t observedAudioSequence) noexcept {
    auto& context = producer.variableControlExposureOwnerContext;
    if (context.engine != &engine || context.scratch != &producer ||
        context.row == nullptr) return false;
    auto& scratch = producer;
    const auto coordinator = scratch.frontierCoordinator;
    if (!coordinator.Valid() ||
        scratch.frontierDescriptor.entry.coordinator.slot != coordinator.slot ||
        scratch.frontierDescriptor.entry.coordinator.generation !=
            coordinator.generation) return false;
    if (!attempt.partialInitialActivationRemoved) {
        const auto* activation =
            engine.decisions.ResolveFrontierActivation(coordinator);
        if (activation == nullptr ||
            activation->State() != harken::FrontierReceiptState::Prepared ||
            !(activation->Descriptor().entry ==
                scratch.frontierDescriptor.entry) ||
            !ReleaseInitialFrontierBindings(engine,
                scratch.frontierDescriptor.entry, observedAudioSequence,
                &scratch)) return false;
        for (std::uint32_t index = 0;
             index < scratch.initialFrontierSideCount; ++index) {
            auto* service = engine.ResolvePlayableService(
                scratch.storage.initialFrontierSides[index].service);
            if (service == nullptr) return false;
            if (!service->frontierLifetimeEntry.Valid()) continue;
            if (!(service->frontierLifetimeEntry ==
                    scratch.frontierDescriptor.entry) ||
                !service->frontierLifetimePin.Release()) return false;
            service->frontierLifetimeEntry = {};
        }
        if (!engine.decisions.CancelPreparedFrontierActivation(
                coordinator)) return false;
        attempt.partialInitialActivationRemoved = true;
    }
    if (scratch.frontierCoordinatorGroup.Valid()) {
        harken::ArmGroupSnapshot group{};
        if (!engine.armGroups.Capture(scratch.frontierCoordinatorGroup,
                &group) || group.parent.slot != coordinator.slot ||
            group.parent.generation != coordinator.generation ||
            group.memberCount != 0 || group.tombstonedCount != 0 ||
            (group.state != harken::ArmGroupState::Retiring &&
             !engine.armGroups.BeginRetire(
                 scratch.frontierCoordinatorGroup)) ||
            !engine.armGroups.Reclaim(scratch.frontierCoordinatorGroup,
                observedAudioSequence)) return false;
        scratch.frontierCoordinatorGroup = {};
    }
    harken::EngineActionPlayScratch::PreparedDirectExposureOwnerContext
        exposure{&engine, &scratch};
    if (!CancelPreparedDirectExposureOwnerImpl(&exposure, true)) return false;
    while (scratch.variableControlInitialCommittedSliceCount != 0) {
        auto& slice = scratch.variableControlInitialCommittedSlices[
            scratch.variableControlInitialCommittedSliceCount - 1u];
        if (!engine.timelinePool.RollbackCommittedScheduleGroupSlice(
                &slice)) return false;
        --scratch.variableControlInitialCommittedSliceCount;
    }
    if (!CancelPreparedQueueCompletionBindings(engine, scratch) ||
        !TransferDecisionRetirement(engine, coordinator, false)) return false;
    scratch.frontierCoordinator = {};
    return true;
}

bool ReleaseQueueFutureFrontierBindings(harken::Engine& engine,
    harken::EngineQueueFutureRecord& record,
    std::uint64_t observedAudioSequence) noexcept {
    if (record.occupied && record.exitedFutureBindings == 15u &&
        !record.bindingArmPinEntry.Valid() && !record.sourceTransitionBinding.Valid()) return true;
    if (!record.occupied || !record.sourceMember.Exact() || !record.targetMember.Exact() ||
        !record.primaryGroup.Exact() || !record.descriptor.Valid() ||
        record.descriptor.entry.coordinator.slot != record.coordinator.slot ||
        record.descriptor.entry.coordinator.generation != record.coordinator.generation ||
        !(record.descriptor.primary == record.primaryGroup) || record.primaryGroup.sliceIndex != 0u) return false;
    if (!record.bindingArmPinEntry.Valid()) {
        if (record.exitedFutureBindings != 0u || record.sourceTransitionBinding.Valid() ||
            !engine.decisions.Contains(record.coordinator) || !engine.decisions.Contains(record.memberDecision) ||
            engine.decisions.HasFrontierDecisionBinding(record.memberDecision) ||
            record.sourceMember.decision.slot != record.memberDecision.slot ||
            record.sourceMember.decision.generation != record.memberDecision.generation ||
            record.targetMember.decision.slot != record.memberDecision.slot ||
            record.targetMember.decision.generation != record.memberDecision.generation ||
            record.sourceMember.sliceIndex != 0u || record.targetMember.sliceIndex != 1u ||
            record.primaryGroup.decision.slot != record.coordinator.slot ||
            record.primaryGroup.decision.generation != record.coordinator.generation) return false;
        auto& captured = engine.initialQueueLaneGroupsScratch;
        const auto count = engine.timelinePool.CaptureImmediateLaneCohortGroups(
            record.root, captured.data(), captured.size());
        if (count > captured.size()) return false;
        const harken::ScheduleGroupSliceIdentity identities[]{
            record.sourceMember, record.targetMember, record.primaryGroup};
        for (std::uint32_t index = 0; index < 3u; ++index) {
            const auto& identity = identities[index];
            const auto matches = std::count_if(captured.begin(), captured.begin() + count,
                [&](const auto& candidate) { return candidate.identity == identity; });
            harken::SchedulePageGroupView group{};
            if (matches != 1 || identity.backing != harken::ScheduleGroupBacking::ImmediateLane ||
                identity.transportEpoch != engine.timelinePool.Epoch() ||
                !engine.timelinePool.PrivateScheduleGroupBindable(identity) ||
                !engine.timelinePool.ResolveScheduleGroupSliceProducer(identity, &group) ||
                (group.frontier != nullptr && group.frontier->Valid()) ||
                (index < 2u && (group.memberCount != 2u || group.sourceControlCount != 1u)) ||
                (index == 2u && (group.memberCount != 0u || group.sourceControlCount != 0u))) return false;
        }
        return true;
    }
    const harken::ScheduleGroupSliceIdentity members[]{record.sourceMember, record.targetMember};
    harken::SchedulePageGroupView groups[2]{};
    for (std::uint32_t slice = 0; slice < 2u; ++slice) {
        if ((record.exitedFutureBindings & (1u << slice)) != 0) continue;
        if (!engine.timelinePool.ResolveScheduleGroupSliceProducer(members[slice], &groups[slice]) ||
            groups[slice].identity.decision.slot != record.memberDecision.slot ||
            groups[slice].identity.decision.generation != record.memberDecision.generation ||
            groups[slice].memberCount != 2u || groups[slice].sourceControlCount != 1u) return false;
        const auto* binding = groups[slice].frontier;
        if (binding != nullptr && binding->Valid() &&
            (!(binding->entry == record.descriptor.entry) ||
             !(binding->primary == record.primaryGroup) ||
             binding->queueInitial.slot != record.queue.slot ||
             binding->queueInitial.generation != record.queue.generation ||
             binding->role != (slice == 0u ? harken::FrontierGroupRole::EntryMember :
                 harken::FrontierGroupRole::Future))) return false;
        for (std::uint32_t index = 0; index < groups[slice].memberCount; ++index) {
            const auto arm = groups[slice].members[index];
            if (arm.slot >= engine.initialFrontierArmPins.size()) return false;
            const auto& owned = engine.initialFrontierArmPins[arm.slot];
            if (owned.pin.Valid() && (!(owned.entry == record.bindingArmPinEntry) ||
                owned.arm.slot != arm.slot || owned.arm.generation != arm.generation ||
                owned.arm.renderSlot != arm.renderSlot ||
                owned.arm.renderGeneration != arm.renderGeneration)) return false;
        }
    }
    for (std::uint32_t phase = 0; phase < 2u; ++phase) {
        const auto slice = 1u - phase;
        if ((record.exitedFutureBindings & (1u << slice)) != 0) continue;
        const auto& group = groups[slice];
        for (std::uint32_t index = 0; index < group.memberCount; ++index) {
            const auto arm = group.members[index];
            auto& owned = engine.initialFrontierArmPins[arm.slot];
            if (!owned.pin.Valid()) continue;
            if (!owned.pin.Release(observedAudioSequence)) return false;
            owned.arm = {};
            owned.entry = {};
        }
        if ((record.exitedFutureBindings & (1u << slice)) == 0) {
            if (group.frontier != nullptr && group.frontier->Valid() &&
                !engine.timelinePool.DetachScheduleGroupFrontier(group.identity, observedAudioSequence))
                return false;
            record.exitedFutureBindings |= 1u << slice;
        }
    }
    harken::SchedulePageGroupView primary{};
    if ((record.exitedFutureBindings & 4u) == 0) {
        if (!engine.timelinePool.ResolveScheduleGroupSliceProducer(record.primaryGroup, &primary)) return false;
        if (primary.frontier != nullptr && primary.frontier->Valid() &&
            !engine.timelinePool.DetachScheduleGroupFrontier(record.primaryGroup, observedAudioSequence))
            return false;
        record.exitedFutureBindings |= 4u;
    }
    if (record.sourceTransitionBinding.Valid()) {
        if (!engine.transitionInstances.ReleaseFrontierBinding(record.sourceTransitionBinding)) return false;
        record.sourceTransitionBinding = {};
    }
    if (engine.decisions.HasFrontierDecisionBinding(record.memberDecision) &&
        !engine.decisions.ReleaseFrontierDecisionBinding(record.memberDecision)) return false;
    record.bindingArmPinEntry = {};
    record.exitedFutureBindings |= 8u;
    return true;
}

bool CaptureRegisteredPrivateVcAbortVoices(harken::Engine& engine,
    harken::EngineImmediateEntryAttempt& attempt) noexcept {
    if (attempt.producerAbortVoicesCaptured) return true;
    std::uint32_t captured = 0;
    std::uint64_t expected = 0;
    auto token = attempt.privateVcProducerHead;
    for (std::uint32_t entry = 0; entry < attempt.privateVcProducerCount; ++entry) {
        const auto* producer = FindFrontierAttempt(engine, token);
        if (producer == nullptr) return false;
        const auto& held = producer->privateInitialVcPageCohort;
        if (held.laneMemberCount == 0 || held.laneMemberCount > held.laneMemberManifests.size()) return false;
        const auto capture = [&](harken::TimelineArmToken start,
            const harken::EnginePlayableServiceRow* originalOwner) noexcept {
            const auto render = harken::OriginalSourceSubmissionRegistry::RenderOf(start);
            const auto* native = engine.timelineArms.Resolve(start);
            harken::EngineTimelineVoiceInstallIdentity installation{};
            harken::TimelineArmObservation arm{};
            if (captured >= attempt.privateVoices.size() ||
                !engine.CaptureTimelineVoiceInstallIdentity(render, &installation) ||
                !harken::OriginalSourceSubmissionRegistry::SameToken(installation.startArm, start) ||
                native == nullptr || !(installation.target == native->target) ||
                !engine.timelineArms.Observe(start, &arm) ||
                (arm.state != harken::ArmState::PendingApply && arm.state != harken::ArmState::Armed &&
                 arm.state != harken::ArmState::Published && arm.state != harken::ArmState::CancelRequested &&
                 arm.state != harken::ArmState::Tombstoned)) return false;
            std::uint32_t sourceSlot = UINT32_MAX;
            for (std::uint32_t index = 0; index < engine.sourceTerminals.Capacity(); ++index) {
                const auto* source = engine.sourceTerminals.At(index);
                if (!source->occupied || source->render != render) continue;
                if (sourceSlot != UINT32_MAX) return false;
                sourceSlot = index;
            }
            if (sourceSlot == UINT32_MAX) return false;
            const auto* source = engine.sourceTerminals.At(sourceSlot);
            const auto* service = engine.ResolveSourceResourceOwner(source->resourceOwner);
            const auto owner = engine.ledger.OwnerForRender(render);
            if (service == nullptr || (originalOwner != nullptr && service != originalOwner) ||
                !service->BelongsToImmediateCohort(attempt.root) ||
                service->invocationGeneration != held.rootProducerInvocationGeneration ||
                service->rootInstance != source->controller ||
                service->ownerInstance != source->resourceOwner.instance ||
                service->ownerEpoch != source->resourceOwner.epoch ||
                !installation.releaseObserver.Valid() ||
                installation.releaseObserver.slot != source->release.slot ||
                installation.releaseObserver.targetSequence != source->release.targetSequence ||
                !owner.live || owner.visibility != harken::VoiceLedger::PublicVisibility::PlayableOwnedInternal ||
                owner.parent.internalToken != installation.rootInstance) return false;
            if (held.laneAcceptedOriginals) {
                if (start.slot >= engine.pendingVariableLeafSources.size() || producer->row == nullptr ||
                    (producer->row->identity.slot >= engine.acceptedPendingVariableGroups.size())) return false;
                const auto& original = engine.pendingVariableLeafSources[start.slot];
                const auto& group = engine.acceptedPendingVariableGroups[producer->row->identity.slot];
                // A tree's installation root and its resource service controller
                // are distinct. Authenticate each against its original owner.
                if (original.group != &group || !engine.MatchesPendingVariableSourceAssociation(original) ||
                    !harken::OriginalSourceSubmissionRegistry::SameToken(original.arm, start) ||
                    source->leaf != original.programGeneration || native->programGeneration != original.programGeneration ||
                    owner.parent.previewHandle != 0 || owner.parent.internalToken != original.parent ||
                    original.physicalRelease.slot != source->release.slot ||
                    original.physicalRelease.targetSequence != source->release.targetSequence) return false;
            } else if (source->controller != installation.rootInstance) return false;
            for (std::uint32_t prior = 0; prior < captured; ++prior) {
                const auto& voice = attempt.privateVoices[prior];
                if (voice.render == render || voice.source.slot == sourceSlot ||
                    (voice.startArm.slot == start.slot && voice.startArm.generation == start.generation)) return false;
            }
            auto& voice = attempt.privateVoices[captured++];
            voice = {};
            voice.render = render;
            voice.rootInstance = installation.rootInstance;
            voice.leafInstance = source->leaf;
            voice.startArm = start;
            voice.release = source->release;
            voice.source = {sourceSlot, source->generation};
            voice.service = service->identity;
            voice.serviceEpoch = service->ownerEpoch;
            voice.capturedAudioSequence = engine.mixer.BlocksRendered();
            return true;
        };
        if (held.laneAcceptedOriginals) {
            if (producer->row == nullptr || (producer->row->identity.slot >= engine.acceptedPendingVariableGroups.size()))
                return false;
            const auto& group = engine.acceptedPendingVariableGroups[producer->row->identity.slot];
            if (group.engine != &engine || !group.accepted || !group.producer.Valid() ||
                group.reference.token != producer->row->identity ||
                group.reference.owner != producer->row->ownerInstance || group.reference.epoch != producer->row->ownerEpoch ||
                group.reference.invocationGeneration != producer->row->invocationGeneration ||
                group.leafCount != producer->voiceStartCount || group.leafCount > group.leafArms.size() ||
                !engine.MatchesPendingVariableGroupRetirementFutureCensus(group)) return false;
            expected += static_cast<std::uint64_t>(group.leafCount) + group.futureSourceCount;
            for (std::uint32_t leaf = 0; leaf < group.leafCount; ++leaf) {
                const auto& arm = group.leafArms[leaf];
                if (!engine.MatchesPendingVariableGroupLeaf(group, leaf) ||
                    !harken::OriginalSourceSubmissionRegistry::SameToken(arm, producer->voiceStarts[leaf].arm) ||
                    !capture(arm, nullptr)) return false;
            }
            std::uint32_t futures = 0;
            for (const auto& original : engine.pendingVariableFutureSources) {
                if (original.group != &group) continue;
                const auto* queue = engine.ResolvePlayableService(original.service);
                if (++futures > group.futureSourceCount || queue == nullptr ||
                    queue->invocation != producer->row->invocation ||
                    !engine.MatchesPendingVariableGroupFutureSource(original) || !capture(original.arm, queue)) return false;
            }
            if (futures != group.futureSourceCount) return false;
        } else {
            expected += held.laneMemberCount;
            for (std::uint32_t member = 0; member < held.laneMemberCount; ++member) {
                const auto& manifest = held.laneMemberManifests[member];
                const auto* native = engine.timelineArms.Resolve(manifest.arm);
                if (native == nullptr || !(native->target == manifest.target) ||
                    !capture(manifest.arm, nullptr)) return false;
            }
        }
        token = held.rootProducerNext;
    }
    if (token.Valid() || captured == 0 || captured != expected) return false;
    attempt.privateVoiceCount = captured;
    attempt.producerAbortVoicesCaptured = true;
    return true;
}

bool ObserveRegisteredPrivateVcInvalidatedGroups(harken::Engine& engine,
    const harken::EngineImmediateEntryAttempt& attempt) noexcept {
    auto& groups = engine.initialQueueLaneGroupsScratch;
    const auto count = engine.timelinePool.CaptureLiveImmediateLaneCohortGroups(
        attempt.root, groups.data(), groups.size());
    if (count == 0 || count > groups.size() || count != attempt.originalLaneDemand.groups) return false;
    for (std::size_t index = 0; index < count; ++index) {
        const auto& group = groups[index];
        if (group.laneSlot != attempt.lane.slot || group.laneGeneration != attempt.lane.generation)
            return false;
        std::uint32_t matches = 0;
        const harken::FrontierEntryReceiptRef* originalEntry = nullptr;
        auto token = attempt.privateVcProducerHead;
        for (std::uint32_t entry = 0; entry < attempt.privateVcProducerCount; ++entry) {
            const auto* producer = FindFrontierAttempt(engine, token);
            if (producer == nullptr) return false;
            const auto& held = producer->privateInitialVcPageCohort;
            if (held.laneAcceptedOriginals) {
                if (producer->row == nullptr || (producer->row->identity.slot >= engine.acceptedPendingVariableGroups.size()))
                    return false;
                const auto& original = engine.acceptedPendingVariableGroups[producer->row->identity.slot];
                if (original.engine != &engine || !original.accepted ||
                    original.nestedInitialSideCount > original.nestedInitialSides.size()) return false;
                const auto outer = [&](const harken::ScheduleGroupSliceIdentity& identity) {
                    if (group.identity == identity) { ++matches; originalEntry = &held.laneEntry; }
                };
                outer(producer->frontierDescriptor.primary);
                outer(producer->row->InitialLaneDiscreteGroup());
                outer(producer->row->InitialLaneContinuousGroup());
                for (std::uint32_t side = 0; side < original.nestedInitialSideCount; ++side)
                    outer(original.nestedInitialSides[side].group);
                for (const auto& origin : engine.pendingVariableQueueNativeOrigins) {
                    if (origin.group != &original || !(origin.identity == group.identity)) continue;
                    if (origin.disposed || origin.attemptGeneration != attempt.generation ||
                        origin.scope.cohortRoot != attempt.root) return false;
                    const bool continuation = origin.recordKind ==
                        harken::Engine::OriginalPendingVariableQueueNativeOrigin::RecordKind::Continuation;
                    auto record = BorrowQueueLaneRecord(engine, continuation, origin.recordSlot);
                    if (!record || record->generation != origin.recordGeneration || record->next != origin.recordNext ||
                        record->root != attempt.root || record->attemptGeneration != attempt.generation ||
                        record->service != origin.service.token || record->ownerInstance != origin.service.owner ||
                        record->ownerEpoch != origin.service.epoch || !record->descriptor.Valid()) return false;
                    ++matches;
                    originalEntry = &record->descriptor.entry;
                    // The initial Queue slice participates directly in its parent entry.
                    if (origin.role == harken::Engine::OriginalPendingVariableQueueNativeOrigin::Role::Current)
                        originalEntry = &held.laneEntry;
                }
                token = held.rootProducerNext;
                continue;
            }
            const bool primary = group.identity == producer->frontierDescriptor.primary;
            matches += primary;
            if (primary) originalEntry = &held.laneEntry;
            std::uint32_t memberBase = 0;
            for (const auto& side : held.descriptors) {
                if (side.memberCount == 0 || memberBase >= held.laneMemberCount ||
                    side.memberCount > held.laneMemberCount - memberBase) return false;
                if (group.identity == held.laneMemberManifests[memberBase].group) {
                    ++matches;
                    originalEntry = &held.laneEntry;
                }
                memberBase += side.memberCount;
            }
            if (memberBase != held.laneMemberCount) return false;
            token = held.rootProducerNext;
        }
        harken::SchedulePageGroupView actual{};
        if (matches != 1 || !engine.timelinePool.ResolveScheduleGroupSliceProducer(group.identity, &actual) ||
            actual.lease == nullptr || actual.frontier == nullptr || !actual.frontier->Valid() ||
            originalEntry == nullptr || !(actual.frontier->entry == *originalEntry) ||
            !(actual.frontier->operation.group == group.identity) ||
            actual.lease->Capture().state != harken::AudioSliceState::SliceInvalidated) return false;
        for (std::size_t prior = 0; prior < index; ++prior)
            if (groups[prior].identity == group.identity) return false;
    }
    return true;
}

bool DischargeRegisteredPrivateVcPublishedFrontier(harken::Engine& engine,
    harken::EngineActionPlayScratch& producer, std::uint64_t completed) noexcept {
    if (!WithdrawUnpublishedSourceLoansBeforeExposure(engine, producer)) return false;
    auto& held = producer.privateInitialVcPageCohort;
    const auto coordinator = held.laneEntry.coordinator;
    if (!coordinator.Valid()) return false;
    if (!held.rootActivationDischarged) {
        auto* activation = engine.decisions.ResolveFrontierActivation(coordinator);
        if (activation == nullptr || !(activation->Descriptor().entry == held.laneEntry) ||
            !ReleaseInitialFrontierBindings(engine, held.laneEntry, completed, &producer)) return false;
        for (std::uint32_t index = 0; index < producer.initialFrontierSideCount; ++index) {
            auto* service = engine.ResolvePlayableService(producer.storage.initialFrontierSides[index].service);
            if (service == nullptr) return false;
            if (!service->frontierLifetimeEntry.Valid()) continue;
            if (!(service->frontierLifetimeEntry == held.laneEntry) ||
                !service->frontierLifetimePin.Release()) return false;
            service->frontierLifetimeEntry = {};
        }
        if (activation->State() == harken::FrontierReceiptState::Prepared) {
            if (!engine.decisions.CancelPreparedFrontierActivation(coordinator)) return false;
        } else {
            harken::FrontierActivationReceipt receipt{};
            if (activation->Read(held.laneEntry, completed, &receipt) != harken::FrontierReceiptRead::Ready ||
                receipt.outcome != harken::FrontierReceiptOutcome::DefinitivelyNotApplied ||
                !engine.decisions.ReconcileFrontierActivation(coordinator, held.laneEntry, completed, &receipt))
                return false;
        }
        held.rootActivationDischarged = true;
    }
    if (!held.rootSideDecisionsInvalidated) {
        // The root never applied, but each original side was committed before
        // Arm publication. Invalidate those Decisions after the real bindings
        // and root activation have discharged, before ordinary row retirement.
        for (std::uint32_t index = 0; index < producer.initialFrontierSideCount; ++index) {
            const auto& side = producer.storage.initialFrontierSides[index];
            const auto* service = engine.ResolvePlayableService(side.service);
            harken::DecisionCommittedSnapshot decision{};
            harken::DecisionParticipantRef participant{};
            harken::ArmGroupSnapshot group{};
            if (service == nullptr || !service->InvocationValid() ||
                !service->variableControlInstance.Valid() ||
                !SameCanonicalDecision(side.decision, side.group.decision) ||
                !engine.decisions.CaptureCommitted(side.decision, &decision) ||
                decision.world != service->Invocation().worldGeneration ||
                decision.ticket.sequence != service->ticket ||
                decision.participantCount != 1 ||
                !engine.decisions.CaptureCommittedParticipant(side.decision, 0, &participant) ||
                participant.kind != harken::DecisionParticipantKind::Variable ||
                participant.slot != service->variableControlInstance.slot ||
                participant.generation != service->variableControlInstance.generation ||
                decision.armGroup.slot != side.armGroup.slot ||
                decision.armGroup.generation != side.armGroup.generation ||
                !engine.armGroups.Capture(side.armGroup, &group) ||
                !SameCanonicalDecision(group.parent, side.decision) ||
                (decision.audioState != harken::AudioGroupState::Pending &&
                 decision.audioState != harken::AudioGroupState::Invalidated)) return false;
            const auto disposition = engine.decisions.Invalidate(side.decision);
            if (disposition != harken::DecisionInvalidationDisposition::NewlyInvalidated &&
                disposition != harken::DecisionInvalidationDisposition::AlreadyInvalidated) return false;
            if (!engine.decisions.CaptureCommitted(side.decision, &decision) ||
                decision.audioState != harken::AudioGroupState::Invalidated) return false;
#if defined(HARKEN_TEST_TIMELINE_CAPACITY_OVERRIDE)
            if (index == 0 && engine.forcePrivateVcRootSideInvalidationRetryForTest) {
                engine.forcePrivateVcRootSideInvalidationRetryForTest = false;
                return false;
            }
#endif
        }
        held.rootSideDecisionsInvalidated = true;
    }
    if (producer.frontierCoordinatorGroup.Valid()) {
        harken::ArmGroupSnapshot group{};
        if (!engine.armGroups.Capture(producer.frontierCoordinatorGroup, &group) ||
            group.parent.slot != coordinator.slot || group.parent.generation != coordinator.generation ||
            group.memberCount != 0 || group.tombstonedCount != 0 ||
            (group.state != harken::ArmGroupState::Retiring &&
             !engine.armGroups.BeginRetire(producer.frontierCoordinatorGroup)) ||
            !engine.armGroups.Reclaim(producer.frontierCoordinatorGroup, completed)) return false;
        producer.frontierCoordinatorGroup = {};
    }
    if (producer.frontierCoordinator.Valid()) {
        harken::DecisionCommittedSnapshot decision{};
        if (producer.frontierCoordinator.slot != coordinator.slot ||
            producer.frontierCoordinator.generation != coordinator.generation ||
            !engine.decisions.CaptureCommitted(coordinator, &decision) ||
            !TransferDecisionRetirement(engine, coordinator, false)) return false;
        producer.frontierCoordinator = {};
    }
    return true;
}

bool CancelRegisteredPrivateVcPublishedExposure(harken::Engine& engine,
    harken::EngineActionPlayScratch& producer, std::uint64_t completed) noexcept {
    if (!DischargeRegisteredPrivateVcPublishedFrontier(engine, producer, completed)) return false;
    harken::EngineActionPlayScratch::PreparedDirectExposureOwnerContext exposure{&engine, &producer};
    if (!CancelPreparedDirectExposureOwnerImpl(&exposure, true)) return false;
    while (producer.variableControlInitialCommittedSliceCount != 0) {
        auto& slice = producer.variableControlInitialCommittedSlices[
            producer.variableControlInitialCommittedSliceCount - 1u];
        if (!engine.timelinePool.RollbackCommittedScheduleGroupSlice(&slice)) return false;
        --producer.variableControlInitialCommittedSliceCount;
    }
    return CancelPreparedQueueCompletionBindings(engine, producer);
}

bool CaptureRegisteredPrivateVcAbortQueues(harken::Engine& engine,
    harken::EngineActionPlayScratch& producer, harken::EngineImmediateEntryAttempt& attempt) noexcept {
    using Origin = harken::Engine::OriginalPendingVariableQueueNativeOrigin;
    if (!producer.privateInitialVcPageCohort.laneAcceptedOriginals) return true;
    if (producer.row == nullptr || (producer.row->identity.slot >= engine.acceptedPendingVariableGroups.size())) return false;
    auto& group = engine.acceptedPendingVariableGroups[producer.row->identity.slot];
    auto& saved = group.boundAbort;
    if (saved.captured)
        return saved.attempt == &attempt && saved.attemptGeneration == attempt.generation &&
            saved.storage == &producer.storage && saved.storageGeneration == producer.storage.generation;
    if (group.engine != &engine || !group.accepted || group.RepreparePending() ||
        group.reference.token != producer.row->identity || group.reference.owner != producer.row->ownerInstance ||
        group.reference.epoch != producer.row->ownerEpoch ||
        group.reference.invocationGeneration != producer.row->invocationGeneration ||
        !engine.MatchesPendingVariableQueueNativeOrigins(group)) return false;
    saved.queueCount = 0;
    for (const auto& origin : engine.pendingVariableQueueNativeOrigins) {
        if (origin.group != &group || origin.role != Origin::Role::Primary) continue;
        const bool continuation = origin.recordKind == Origin::RecordKind::Continuation;
        if ((!continuation && origin.recordKind != Origin::RecordKind::Future) || origin.disposed ||
            origin.attemptGeneration != attempt.generation || origin.scope.cohortRoot != attempt.root ||
            saved.queueCount >= saved.queues.size()) return false;
        auto record = BorrowQueueLaneRecord(engine, continuation, origin.recordSlot);
        auto* queue = engine.ResolvePlayableService(origin.service);
        QueueStopRetirementIdentity identity{};
        if (!record || queue == nullptr || record->generation != origin.recordGeneration ||
            record->next != origin.recordNext || record->primaryGroup != origin.identity ||
            record->root != attempt.root || record->attemptGeneration != attempt.generation ||
            record->service != origin.service.token || record->ownerInstance != origin.service.owner ||
            record->ownerEpoch != origin.service.epoch || queue->invocation != producer.row->invocation ||
            !CaptureQueueStopRetirementIdentity(engine, *queue, identity)) return false;
        auto& captured = saved.queues[saved.queueCount++];
        captured = {};
        captured.service = origin.service;
        captured.recordSlot = origin.recordSlot;
        captured.recordGeneration = origin.recordGeneration;
        captured.recordNext = origin.recordNext;
        captured.continuation = continuation;
        captured.initialDecision = identity.initialDecision;
        captured.initialGroup = identity.initialGroup;
        captured.canonicalInitial = identity.canonicalInitial;
        captured.initialCommitted = identity.initialCommitted;
        captured.initialTransferred = identity.initialTransferred;
    }
    saved.attempt = &attempt;
    saved.attemptGeneration = attempt.generation;
    saved.storage = &producer.storage;
    saved.storageGeneration = producer.storage.generation;
    saved.captured = true;
    return true;
}

bool DischargeRegisteredPrivateVcAbortQueueReaders(harken::Engine& engine,
    harken::EngineActionPlayScratch& producer, harken::EngineImmediateEntryAttempt& attempt,
    std::uint64_t completed) noexcept {
    if (!producer.privateInitialVcPageCohort.laneAcceptedOriginals) return true;
    auto& saved = engine.acceptedPendingVariableGroups[producer.row->identity.slot].boundAbort;
    if (!saved.captured || saved.attempt != &attempt || saved.attemptGeneration != attempt.generation ||
        saved.storage != &producer.storage || saved.storageGeneration != producer.storage.generation ||
        saved.queueCount > saved.queues.size()) return false;
    for (std::uint32_t index = 0; index < saved.queueCount; ++index) {
        auto& captured = saved.queues[index];
        if (captured.readersReturned) continue;
        auto record = BorrowQueueLaneRecord(engine, captured.continuation, captured.recordSlot);
        auto* queue = engine.ResolvePlayableService(captured.service);
        if (!record || queue == nullptr || record->generation != captured.recordGeneration ||
            record->next != captured.recordNext || record->service != captured.service.token ||
            record->ownerInstance != captured.service.owner || record->ownerEpoch != captured.service.epoch ||
            record->root != attempt.root || record->attemptGeneration != attempt.generation) return false;
        if (record->descriptor.Valid()) {
            const auto entry = record->descriptor.entry;
            const bool bindings = captured.continuation
                ? ReleaseInitialFrontierBindings(engine, entry, completed)
                : ReleaseQueueFutureFrontierBindings(engine, *record->future, completed);
            if (!bindings) return false;
            auto* activation = engine.decisions.ResolveFrontierActivation(record->coordinator);
            if (activation == nullptr || !(activation->Descriptor().entry == entry)) return false;
            if (activation->State() == harken::FrontierReceiptState::Prepared) {
                if (!engine.decisions.CancelPreparedFrontierActivation(record->coordinator)) return false;
            } else {
                harken::FrontierActivationReceipt receipt{};
                auto read = activation->Read(entry, completed, &receipt);
                if (read == harken::FrontierReceiptRead::InFlight) {
                    (void)activation->Cancel(entry, harken::AudioSliceInvalidateReason::Cancel);
                    read = activation->Read(entry, completed, &receipt);
                }
                if (read != harken::FrontierReceiptRead::Ready ||
                    receipt.outcome != harken::FrontierReceiptOutcome::DefinitivelyNotApplied ||
                    !engine.decisions.ReconcileFrontierActivation(record->coordinator, entry, completed, &receipt)) return false;
            }
            if (record->continuation != nullptr) record->continuation->abortRetireCommittedCoordinator = true;
            if (engine.decisions.ResolveFrontierActivation(record->coordinator) != nullptr) record->descriptor.primary = {};
            else record->descriptor = {};
        }
        if (queue->frontierLifetimePin.Valid()) {
            if (!(queue->frontierLifetimeEntry == producer.privateInitialVcPageCohort.laneEntry) ||
                !queue->frontierLifetimePin.Release()) return false;
            queue->frontierLifetimeEntry = {};
        } else if (queue->frontierLifetimeEntry.Valid()) return false;
        captured.readersReturned = true;
    }
    return true;
}

bool ServiceRegisteredPrivateVcAbortQueueTails(harken::Engine& engine,
    harken::EngineActionPlayScratch& producer, harken::EngineImmediateEntryAttempt& attempt,
    std::uint64_t completed) noexcept {
    if (!producer.privateInitialVcPageCohort.laneAcceptedOriginals) return true;
    auto& group = engine.acceptedPendingVariableGroups[producer.row->identity.slot];
    auto& saved = group.boundAbort;
    if (!saved.captured || saved.attempt != &attempt || saved.attemptGeneration != attempt.generation ||
        saved.storage != &producer.storage || saved.storageGeneration != producer.storage.generation ||
        attempt.queueContinuationCount != 0 || attempt.queueFutureCount != 0 || saved.queueCount > saved.queues.size()) return false;
    for (const auto& origin : engine.pendingVariableQueueNativeOrigins)
        if (origin.group == &group && !origin.disposed) return false;
    for (std::uint32_t index = 0; index < saved.queueCount; ++index) {
        auto& captured = saved.queues[index];
        auto* queue = engine.ResolvePlayableService(captured.service);
        if (queue == nullptr || !captured.readersReturned) return false;
        captured.recordReturned = true;
        if (!captured.controlReturned) {
            if (!ReleaseQueueStopNativeOccupancy(engine, *queue, completed)) return false;
            captured.controlReturned = true;
        }
        if (!captured.physicalReturned) {
            if (!ReleaseQueueStopPhysicalArms(engine, *queue, completed)) return false;
            captured.physicalReturned = true;
        }
        if (!captured.decisionsReturned) {
            const QueueStopRetirementIdentity identity{captured.initialDecision, captured.initialGroup,
                captured.canonicalInitial, captured.initialCommitted, captured.initialTransferred};
            if (!TransferQueueStopDecisions(engine, *queue, identity, completed)) return false;
            captured.decisionsReturned = true;
        }
        if (!captured.factoriesReturned) {
            if (!ReleaseQueueStopFactories(engine, *queue, completed)) return false;
            captured.factoriesReturned = true;
        }
        if (!TryReleaseOccurrenceAfterFence(engine, queue->QueuePayload().queueCurrentOccurrence, completed) ||
            !TryReleaseOccurrenceAfterFence(engine, queue->QueueFiling().queueSuccessorOccurrence, completed) ||
            !TryReleaseOccurrenceAfterFence(engine, queue->QueuePayload().queueRetiringOccurrence, completed) ||
            !TryReleaseOccurrenceAfterFence(engine, queue->QueuePayload().queueAbortedSuccessorOccurrence, completed)) return false;
    }
    return true;
}

bool ServiceAbortingRegisteredPrivateVcRoot(harken::Engine& engine,
    harken::EngineImmediateEntryAttempt& attempt, std::uint64_t completed) noexcept {
    if (engine.RegisteredPendingVariableCohortRepreparePending(attempt))
        return engine.CancelRegisteredPendingVariableCohortReprepare(attempt);
    const auto count = attempt.privateVcProducerCount;
    if (!attempt.active || !attempt.producerAbortPending || count == 0 ||
        count > engine.actionPlayScratch.size() || !attempt.privateVcProducerHead.Valid() ||
        attempt.QueueCoordinators().initialQueueCoordinator.Valid()) return false;
    const auto close = [&]() noexcept {
        auto token = attempt.privateVcProducerHead;
        for (std::uint32_t entry = 0; entry < count; ++entry) {
            auto* producer = FindFrontierAttempt(engine, token);
            if (producer == nullptr || producer->row == nullptr) return false;
            auto& closing = producer->pendingVariableCohortClose;
            const auto& held = producer->privateInitialVcPageCohort;
            if (!closing.loan.Valid() || closing.attempt != &attempt || closing.generation != attempt.generation ||
                held.rootProducerGeneration != attempt.generation || held.cohortRoot != attempt.root ||
                held.attemptGeneration != producer->storage.generation || held.laneEntryOrdinal != entry ||
                !held.rootExposureReleased || !engine.MatchesOriginalPlayableServiceStorage(*producer->row)) return false;
            token = held.rootProducerNext;
        }
        if (token.Valid()) return false;
        auto* head = FindFrontierAttempt(engine, attempt.privateVcProducerHead);
        token = head->privateInitialVcPageCohort.rootProducerNext;
        for (std::uint32_t entry = 1; entry < count; ++entry) {
            auto* producer = FindFrontierAttempt(engine, token);
            if (producer == nullptr) return false;
            auto& closing = producer->pendingVariableCohortClose;
            if (!closing.groupReturned) {
                if (!engine.acceptedPendingVariableGroups[producer->row->identity.slot].Close(engine)) return false;
                closing.groupReturned = true;
            }
            token = producer->privateInitialVcPageCohort.rootProducerNext;
        }
        if (token.Valid() || !engine.acceptedPendingVariableGroups[head->row->identity.slot].Close(engine)) return false;
        token = attempt.privateVcProducerHead;
        for (std::uint32_t entry = 0; entry < count; ++entry) {
            auto* producer = FindFrontierAttempt(engine, token);
            if (producer == nullptr) return false;
            auto& held = producer->privateInitialVcPageCohort;
            const auto next = held.rootProducerNext;
            auto& closing = producer->pendingVariableCohortClose;
            closing.loan.Return();
            closing.attempt = nullptr;
            closing.generation = 0;
            closing.nextStorage = nullptr;
            closing.groupReturned = false;
            held.rootProducerNext = {};
            held.rootProducerGeneration = 0;
            held.rootProducerPartition = {};
            held.rootProducerInvocationGeneration = 0;
            producer->storage.phase = producer->storage.originalPendingVariableProducer.ReclaimReady()
                ? harken::EngineFrontierAttemptPhase::Free : harken::EngineFrontierAttemptPhase::PublishedGroupReclaim;
            token = next;
        }
        engine.SetImmediateEntryAttemptActive(attempt, false);
        attempt.root = 0;
        attempt.producerSlot = UINT32_MAX;
        attempt.producerGeneration = 0;
        ClearPrivateImmediateVcProducerChain(attempt);
        attempt.producerAbortPending = false;
        attempt.producerAbortFullyPrivate = false;
        attempt.producerAbortPartialArmPublished = false;
        attempt.producerAbortVoicesCaptured = false;
        attempt.producerAbortPrivateTailReady = false;
        attempt.producerAbortMembersMarked = false;
        attempt.producerAbortClosing = false;
        attempt.producerAbortPendingVariableStop = false;
        attempt.producerExposureReleased = false;
        attempt.producerFailureCapacity = false;
        attempt.privateVoiceCount = 0;
        return true;
    };
    if (attempt.producerAbortClosing) return close();
    const auto cancelCapturedArm = [&](harken::EnginePrivateInitialQueueVoice& voice) noexcept {
        if (voice.armCancelRequested) return true;
        harken::ArmState state{};
        if (!engine.timelineArms.State(voice.startArm, &state)) return false;
        if (state == harken::ArmState::PendingApply || state == harken::ArmState::Armed ||
            state == harken::ArmState::Published) {
            if (!engine.timelineArms.RequestCancel(voice.startArm)) return false;
        } else if (state != harken::ArmState::CancelRequested &&
                   state != harken::ArmState::Tombstoned) return false;
        voice.armCancelRequested = true;
        return true;
    };
    if (attempt.lane.Valid()) {
        // Stop can capture the voices before abort servicing. Capture the
        // queue ownership independently, while the original lane is intact.
        auto token = attempt.privateVcProducerHead;
        std::uint64_t queueCount = 0;
        for (std::uint32_t entry = 0; entry < count; ++entry) {
            auto* producer = FindFrontierAttempt(engine, token);
            if (producer == nullptr || !CaptureRegisteredPrivateVcAbortQueues(engine, *producer, attempt)) return false;
            if (producer->privateInitialVcPageCohort.laneAcceptedOriginals)
                queueCount += engine.acceptedPendingVariableGroups[producer->row->identity.slot].boundAbort.queueCount;
            token = producer->privateInitialVcPageCohort.rootProducerNext;
        }
        if (token.Valid() || queueCount != static_cast<std::uint64_t>(attempt.queueContinuationCount) + attempt.queueFutureCount)
            return false;
        harken::ImmediateLaneObservation observation{};
        if (!MatchesPrivateImmediateVcProducerChain(engine, attempt, true) ||
            !engine.immediateActionLane.Observe(attempt.lane, &observation) || observation.committed ||
            !CaptureRegisteredPrivateVcAbortVoices(engine, attempt) ||
            !engine.immediateActionLane.Cancel(attempt.lane) ||
            !engine.immediateActionLane.OwnsNeverCommitted(attempt.lane, attempt.root)) return false;
        // Native installation commands and their read uses are already public,
        // even when the shared scheduling lane has never been committed.
        for (std::uint32_t index = 0; index < attempt.privateVoiceCount; ++index) {
            auto& voice = attempt.privateVoices[index];
            if (!cancelCapturedArm(voice)) return false;
        }
        if (attempt.privateVcPoolPublished) {
            auto token = attempt.privateVcProducerHead;
            for (std::uint32_t entry = 0; entry < count; ++entry) {
                const auto* producer = FindFrontierAttempt(engine, token);
                if (producer == nullptr) return false;
                const auto& identity = producer->privateInitialVcPageCohort.laneEntry;
                auto* activation = engine.decisions.ResolveFrontierActivation(identity.coordinator);
                if (activation == nullptr || !(activation->Descriptor().entry == identity)) return false;
                if (activation->State() != harken::FrontierReceiptState::Prepared) {
                    harken::FrontierActivationReceipt receipt{};
                    auto read = activation->Read(identity, completed, &receipt);
                    if (read == harken::FrontierReceiptRead::InFlight) {
                        (void)activation->Cancel(identity, harken::AudioSliceInvalidateReason::Cancel);
                        read = activation->Read(identity, completed, &receipt);
                    }
                    if (read != harken::FrontierReceiptRead::Ready ||
                        receipt.outcome != harken::FrontierReceiptOutcome::DefinitivelyNotApplied) return false;
                }
                token = producer->privateInitialVcPageCohort.rootProducerNext;
            }
            if (token.Valid()) return false;
        }
        if ((attempt.privateVcPoolPublished || attempt.producerAbortPartialArmPublished) &&
            !ObserveRegisteredPrivateVcInvalidatedGroups(engine, attempt)) return false;
        if (!engine.RetireOriginalImmediateEntryLane(attempt, completed)) return false;
        MarkPrivateImmediateEntryPinsRetired(engine, attempt.lane);
        attempt.lane = {};
    }
    if (!ReleaseQueueContinuationReaderPins(engine, attempt, completed) ||
        !ReleaseQueueFutureReaderPins(engine, attempt, completed)) return false;
    auto token = attempt.privateVcProducerHead;
    for (std::uint32_t entry = 0; entry < count; ++entry) {
        auto* producer = FindFrontierAttempt(engine, token);
        if (producer == nullptr) return false;
        auto& held = producer->privateInitialVcPageCohort;
        if (held.rootProducerGeneration != attempt.generation || held.cohortRoot != attempt.root ||
            held.attemptGeneration != token.generation || held.laneEntryOrdinal != entry) return false;
        if (!DischargeRegisteredPrivateVcAbortQueueReaders(engine, *producer, attempt, completed)) return false;
        if (!held.rootExposureReleased) {
            // A producer commits its frontier before any Arm is published.
            // Its real committed identity, including a discharged activation,
            // determines retirement independently of the cohort's publish flags.
            harken::DecisionCommittedSnapshot coordinator{};
            const bool committedFrontier = held.rootActivationDischarged ||
                engine.decisions.CaptureCommitted(held.laneEntry.coordinator, &coordinator);
            const bool released = committedFrontier
                ? DischargeRegisteredPrivateVcPublishedFrontier(engine, *producer, completed)
                : CancelPreparedVariableControlExposureOwner(&producer->variableControlExposureOwnerContext);
            if (!released) return false;
            if (!committedFrontier) held.rootExposureReleased = true;
        }
        token = held.rootProducerNext;
    }
    if (token.Valid()) return false;
    if (!attempt.producerAbortPrivateTailReady) {
        if (!engine.CancelOriginalQueueLaneGroups(attempt.root, completed) ||
            !MarkQueueContinuationGroupsCancelled(engine, attempt) || !MarkQueueFutureGroupsCancelled(engine, attempt) ||
            !ReleaseQueueContinuationRecords(engine, attempt) || !ReleaseQueueFutureRecords(engine, attempt)) return false;
        attempt.producerAbortPrivateTailReady = true;
    }
    for (std::uint32_t index = 0; index < attempt.privateVoiceCount; ++index) {
        auto& voice = attempt.privateVoices[index];
        if (!cancelCapturedArm(voice)) return false;
    }
    if (!attempt.producerAbortMembersMarked)
        MarkAbortingVariableControlMembers(engine, attempt, attempt.producerAbortPendingVariableStop);
    if (!ServiceFullyPrivateAbortVoices(engine, attempt, completed)) return false;
    for (std::uint32_t index = 0; index < attempt.privateVoiceCount; ++index)
        if (!engine.ReturnPendingVariableLeafSourceAfterPhysicalRelease(attempt.privateVoices[index].startArm)) return false;
    token = attempt.privateVcProducerHead;
    for (std::uint32_t entry = 0; entry < count; ++entry) {
        auto* producer = FindFrontierAttempt(engine, token);
        if (producer == nullptr || !ServiceRegisteredPrivateVcAbortQueueTails(engine, *producer, attempt, completed)) return false;
        auto& held = producer->privateInitialVcPageCohort;
        if (!held.rootExposureReleased) {
            if (!CancelRegisteredPrivateVcPublishedExposure(engine, *producer, completed)) return false;
            held.rootExposureReleased = true;
        }
        token = held.rootProducerNext;
    }
    if (token.Valid()) return false;
    const auto gateState = attempt.gate.Observe(attempt.generation);
    if (gateState == harken::ImmediateEntryAttemptState::Preparing ||
        gateState == harken::ImmediateEntryAttemptState::Finalizing) {
        if (!attempt.gate.Abort(attempt.generation)) return false;
    } else if (gateState != harken::ImmediateEntryAttemptState::Committed &&
               gateState != harken::ImmediateEntryAttemptState::Missed &&
               gateState != harken::ImmediateEntryAttemptState::Aborted) return false;
    if (!attempt.gate.Retire(attempt.generation)) return false;
    token = attempt.privateVcProducerHead;
    for (std::uint32_t entry = 0; entry < count; ++entry) {
        auto* producer = FindFrontierAttempt(engine, token);
        if (producer == nullptr || producer->row == nullptr) return false;
        auto* ordinary = engine.PendingOrdinarySelectionFor(producer->storage);
        auto* prepared = engine.PreparedPendingVariableGroupFor(producer->storage);
        if (ordinary == nullptr || !engine.ClosePendingOrdinarySelection(*ordinary) ||
            prepared == nullptr || !prepared->Close(engine) || !producer->storage.initialSelectionBatch.Cancel()) return false;
        auto& closing = producer->pendingVariableCohortClose;
        if (!closing.loan.Valid()) {
            if (!engine.BorrowOriginalPendingVariableProducer(producer->storage.originalPendingVariableProducer,
                    producer->storage, *producer->row, &closing.loan)) return false;
            closing.attempt = &attempt;
            closing.generation = attempt.generation;
            const auto next = producer->privateInitialVcPageCohort.rootProducerNext;
            const auto* successor = next.Valid() ? FindFrontierAttempt(engine, next) : nullptr;
            closing.nextStorage = successor == nullptr ? nullptr : &successor->storage;
        }
        token = producer->privateInitialVcPageCohort.rootProducerNext;
    }
    if (token.Valid()) return false;
    attempt.producerAbortClosing = true;
    return close();
}

bool ServiceAbortingVariableControlProducer(harken::Engine& engine,
    harken::EngineImmediateEntryAttempt& attempt,
    std::uint64_t observedAudioSequence) noexcept {
    if (attempt.privateVcProducerCount != 0)
        return ServiceAbortingRegisteredPrivateVcRoot(engine, attempt, observedAudioSequence);
    if (!attempt.active || !attempt.producerAbortPending ||
        attempt.producerSlot == UINT32_MAX) return false;
    const auto root = attempt.root;
    const harken::EngineFrontierAttemptToken token{
        attempt.producerSlot, attempt.producerGeneration};
    auto* producer = FindFrontierAttempt(engine, token);
    if (producer == nullptr) return false;
    if (producer->row != nullptr && (producer->row->identity.slot < engine.acceptedPendingVariableGroups.size())) {
        auto& group = engine.acceptedPendingVariableGroups[producer->row->identity.slot];
        harken::MonitorControlCause cause{};
        const bool controlled = CaptureServiceControlCause(engine, *producer->row, &cause);
        if (controlled) {
            RecordServiceControlCause(engine, *producer->row, cause);
            RecordPreparedControlCause(engine, *producer, cause);
        }
        if (group.RepreparePending() &&
            (group.reference.token != producer->row->identity ||
             group.reference.owner != producer->row->ownerInstance ||
             group.reference.epoch != producer->row->ownerEpoch ||
             group.reference.invocationGeneration != producer->row->invocationGeneration ||
             !engine.CancelPendingVariableGroupChildren(group, controlled ? &cause : nullptr))) return false;
    }
    if (attempt.privateVcProducerCount != 0 && attempt.lane.Valid() &&
        (attempt.privateVcProducerCount != 1 ||
         !MatchesPrivateImmediateVcProducerChain(engine, attempt, true))) return false;
    // Failure before binding still owns a committed, never-exposed continuation.
    // Use the exact native cohort proof before releasing any of its dependencies.
    const bool unboundContinuation = attempt.queueContinuationCount == 1 &&
        attempt.queueFutureCount == 0 &&
        engine.immediateActionLane.OwnsNeverCommitted(attempt.lane, attempt.root) &&
        attempt.queueContinuationHead < engine.queueContinuationRecords.size() &&
        engine.decisions.ResolveFrontierActivation(
            engine.queueContinuationRecords[attempt.queueContinuationHead].coordinator) == nullptr;
    if ((attempt.producerAbortMirrorPreActivation || unboundContinuation) &&
        !attempt.producerAbortMirrorProved) {
        if (!ProveUnboundInitialVariableControlAbort(
                engine, attempt, *producer)) return false;
        attempt.producerAbortMirrorProved = true;
        attempt.producerAbortFullyPrivate = true;
    }
    if (attempt.producerAbortFullyPrivate &&
        !(attempt.producerAbortRetiredSources
            ? CaptureRetiredPendingVariableAbortVoices(engine, attempt, *producer)
            : CaptureFullyPrivateAbortVoices(engine, attempt))) return false;
    if (attempt.producerAbortPartialArmPublished &&
        !CaptureFullyPrivateAbortVoices(engine, attempt, true)) return false;
#if defined(HARKEN_TEST_CORE_INJECTION)
    if (attempt.producerAbortPartialArmPublished &&
        engine.initialQueuePartialPublishAbortHookForTest != nullptr)
        engine.initialQueuePartialPublishAbortHookForTest(engine, attempt,
            engine.initialQueuePartialPublishAbortContextForTest);
#endif
    if (attempt.lane.Valid()) {
        if (!engine.immediateActionLane.Cancel(attempt.lane)) return false;
        if (attempt.producerAbortPartialArmPublished) {
            for (std::uint32_t index = 0; index < attempt.privateVoiceCount; ++index) {
                auto& voice = attempt.privateVoices[index];
                if (voice.armCancelRequested) continue;
                harken::ArmState state = harken::ArmState::Free;
                if (!engine.timelineArms.State(voice.startArm, &state) ||
                    (state != harken::ArmState::Published &&
                     state != harken::ArmState::Armed &&
                     state != harken::ArmState::CancelRequested &&
                     state != harken::ArmState::Tombstoned) ||
                    !engine.timelineArms.RequestCancel(voice.startArm)) return false;
                voice.armCancelRequested = true;
            }
        }
        if (!engine.RetireOriginalImmediateEntryLane(attempt,
                observedAudioSequence)) return false;
        MarkPrivateImmediateEntryPinsRetired(engine, attempt.lane);
        attempt.lane = {};
    }
    if (!attempt.producerAbortPrivateTailReady) {
        if (!attempt.producerAbortMirrorProved || !attempt.producerAbortMirrorHoldersReleased) {
            if (!ReleaseQueueContinuationReaderPins(engine, attempt, observedAudioSequence) ||
                !ReleaseQueueFutureReaderPins(engine, attempt, observedAudioSequence)) return false;
            const auto releaseHolderPin = [&](harken::EnginePlayableServiceToken serviceToken,
                                              harken::PlayableInstanceHandle owner,
                                              std::uint64_t epoch) {
                auto* holder = engine.ResolvePlayableService(serviceToken, owner, epoch);
                if (holder == nullptr || holder->PendingImmediateCohortRoot() != root)
                    return false;
                if (!holder->frontierLifetimePin.Valid())
                    return !holder->frontierLifetimeEntry.Valid();
                if (!(holder->frontierLifetimeEntry == producer->frontierDescriptor.entry) ||
                    !holder->frontierLifetimePin.Release())
                    return false;
                holder->frontierLifetimeEntry = {};
                return true;
            };
            auto continuationIndex = attempt.queueContinuationHead;
            for (std::uint32_t count = 0; count < attempt.queueContinuationCount; ++count) {
                if (continuationIndex >= engine.queueContinuationRecords.size())
                    return false;
                auto& record = engine.queueContinuationRecords[continuationIndex];
                if (!record.occupied || record.root != root ||
                    record.attemptGeneration != attempt.generation) return false;
                if (record.descriptor.Valid()) {
                    if (attempt.producerAbortPartialArmPublished) {
                        if (!ReleaseInitialFrontierBindings(engine,
                                record.descriptor.entry,
                                observedAudioSequence) ||
                            !engine.decisions.CancelPreparedFrontierActivation(
                                record.coordinator)) return false;
                        record.abortRetireCommittedCoordinator = true;
                    } else if (!attempt.producerAbortMirrorProved &&
                        !engine.decisions.IsOpen(record.coordinator)) {
                        const bool canRollback =
                            engine.decisions.CanRollbackPreparedFrontierDecision(
                                record.coordinator, record.coordinator);
                        const bool bindingsReleased = canRollback &&
                            ReleaseInitialFrontierBindings(engine,
                                record.descriptor.entry, observedAudioSequence);
                        const bool rolledBack = bindingsReleased &&
                            engine.decisions.RollbackPreparedFrontierDecision(
                                record.coordinator, record.coordinator);
                        if (!rolledBack) return false;
                    }
                    if (!attempt.producerAbortMirrorProved &&
                        !attempt.producerAbortPartialArmPublished &&
                        !engine.decisions.CancelPreparedFrontierActivation(record.coordinator)) return false;
                    record.descriptor = {};
                }
                if (!releaseHolderPin(record.service, record.ownerInstance, record.ownerEpoch)) return false;
                continuationIndex = record.next;
            }
            if (continuationIndex != UINT32_MAX) return false;
            auto futureIndex = attempt.queueFutureHead;
            for (std::uint32_t count = 0; count < attempt.queueFutureCount; ++count) {
                if (futureIndex >= engine.queueFutureRecords.size())
                    return false;
                auto& record = engine.queueFutureRecords[futureIndex];
                if (!record.occupied || record.root != root ||
                    record.attemptGeneration != attempt.generation ||
                    (record.descriptor.Valid() &&
                     !ReleaseQueueFutureFrontierBindings(engine, record, observedAudioSequence)) ||
                    !releaseHolderPin(record.service, record.ownerInstance, record.ownerEpoch))
                    return false;
                if (record.descriptor.Valid()) {
                    auto* activation = engine.decisions.ResolveFrontierActivation(record.coordinator);
                    if (activation == nullptr) {
                        if (!engine.decisions.Contains(record.coordinator) ||
                            (record.bindingArmPinEntry.Valid() && record.exitedFutureBindings != 15u)) return false;
                        record.descriptor = {};
                        futureIndex = record.next;
                        continue;
                    }
                    if (!(activation->Descriptor().entry == record.descriptor.entry)) return false;
                    if (activation->State() == harken::FrontierReceiptState::Prepared) {
                        if (!engine.decisions.IsOpen(record.coordinator) &&
                            !engine.decisions.RollbackPreparedFrontierDecision(
                                record.coordinator, record.coordinator)) return false;
                        if (!engine.decisions.CancelPreparedFrontierActivation(record.coordinator)) return false;
                    } else {
                        harken::FrontierActivationReceipt receipt{};
                        auto read = activation->Read(record.descriptor.entry, observedAudioSequence, &receipt);
                        if (read == harken::FrontierReceiptRead::InFlight) {
                            (void)activation->Cancel(record.descriptor.entry, harken::AudioSliceInvalidateReason::Cancel);
                            read = activation->Read(record.descriptor.entry, observedAudioSequence, &receipt);
                        }
                        if (read != harken::FrontierReceiptRead::Ready ||
                            !engine.decisions.ReconcileFrontierActivation(record.coordinator,
                                record.descriptor.entry, observedAudioSequence, &receipt)) return false;
                    }
                    // Prepared cancellation can remove the activation;
                    // reconciled final receipts retain their exact entry.
                    if (engine.decisions.ResolveFrontierActivation(record.coordinator) != nullptr)
                        record.descriptor.primary = {};
                    else record.descriptor = {};
                }
                futureIndex = record.next;
            }
            if (futureIndex != UINT32_MAX)
                return false;
            if (!attempt.producerExposureReleased) {
                if (producer->row != nullptr &&
                    (producer->row->identity.slot < engine.acceptedPendingVariableGroups.size())) {
                    auto& group = engine.acceptedPendingVariableGroups[producer->row->identity.slot];
                    if (group.leafRetirement ==
                            harken::Engine::OriginalPendingVariableGroupHolder::LeafRetirement::Settled) {
                        // The original Lane has ended and cannot publish this old census.
                        // Return its storage loans before ordinary Arm reclamation waits on them.
                        if (group.reference.token != producer->row->identity ||
                            group.reference.owner != producer->row->ownerInstance ||
                            group.reference.epoch != producer->row->ownerEpoch ||
                            group.reference.invocationGeneration != producer->row->invocationGeneration ||
                            !engine.ReturnPendingVariableGroupRetiredLeafStorage(group)) return false;
                    }
                }
                const bool exposureReleased = attempt.producerAbortPartialArmPublished
                    ? CancelPartialPublishedVariableControlExposureOwner(
                        engine, attempt, *producer, observedAudioSequence)
                    : CancelPreparedVariableControlExposureOwner(
                        &producer->variableControlExposureOwnerContext);
                if (!exposureReleased) return false;
                attempt.producerExposureReleased = true;
            }
            if (attempt.producerAbortMirrorProved)
                attempt.producerAbortMirrorHoldersReleased = true;
        }
        if (!attempt.producerAbortMirrorProved || !attempt.producerAbortMirrorGroupsCancelled) {
            if (!engine.CancelOriginalQueueLaneGroups(root, observedAudioSequence)) {
                return false;
            }
            if (!MarkQueueContinuationGroupsCancelled(engine, attempt) ||
                !MarkQueueFutureGroupsCancelled(engine, attempt)) {
                return false;
            }
            if (attempt.producerAbortMirrorProved)
                attempt.producerAbortMirrorGroupsCancelled = true;
        }
        if (!ReleaseQueueContinuationRecords(engine, attempt) ||
            !ReleaseQueueFutureRecords(engine, attempt)) {
            return false;
        }
        if (attempt.producerAbortFullyPrivate ||
            attempt.producerAbortPartialArmPublished)
            attempt.producerAbortPrivateTailReady = true;
    }
    if (attempt.producerAbortFullyPrivate ||
        attempt.producerAbortPartialArmPublished) {
        if (!ServiceFullyPrivateAbortVoices(engine, attempt, observedAudioSequence))
            return false;
    } else {
        MarkAbortingVariableControlMembers(engine, attempt, attempt.producerAbortPendingVariableStop);
    }
    if (attempt.producerAbortFullyPrivate || attempt.producerAbortPartialArmPublished) {
        if (attempt.producerAbortRetiredSources) {
            // TransferFrontierAttempt already handed the tree and ledger to stable services.
            // Finish the retained current Voice contexts while their exact receipts still exist.
            if (!producer->storage.ownerLedger.Empty()) return false;
            for (std::uint32_t index = 0; index < producer->voiceStartCount; ++index) {
                auto& owner = producer->voiceStarts.Owners()[index];
                if (owner.engine != &engine || owner.token != &producer->voiceStarts[index] ||
                    !CancelPreparedTimelineVoiceOwner(&owner)) return false;
            }
        }
        if (!engine.ClosePendingVariableGroupsForAttempt(producer->storage)) return false;
    } else if (!producer->storage.originalPendingVariableProducer.ReclaimReady()) {
        return false;
    }
    producer->storage.phase = harken::EngineFrontierAttemptPhase::Free;
    (void)attempt.gate.Abort(attempt.generation);
    (void)attempt.gate.Retire(attempt.generation);
    engine.SetImmediateEntryAttemptActive(attempt, false);
    attempt.root = 0;
    attempt.producerSlot = UINT32_MAX;
    attempt.producerGeneration = 0;
    ClearPrivateImmediateVcProducerChain(attempt);
    attempt.producerAbortPending = false;
    attempt.producerExposureReleased = false;
    attempt.producerAbortFullyPrivate = false;
    attempt.producerAbortRetiredSources = false;
    attempt.producerAbortPartialArmPublished = false;
    attempt.partialInitialActivationRemoved = false;
    attempt.producerAbortVoicesCaptured = false;
    attempt.producerAbortPrivateTailReady = false;
    attempt.producerAbortMembersMarked = false;
    attempt.producerAbortPendingVariableStop = false;
    attempt.producerAbortMirrorPreActivation = false;
    attempt.producerAbortMirrorProved = false;
    attempt.producerAbortMirrorHoldersReleased = false;
    attempt.producerAbortMirrorGroupsCancelled = false;
    attempt.privateVoiceCount = 0;
    attempt.producerFailureCapacity = false;
    return true;
}

bool HasPublishedLaneValidationRefusal(
    harken::Engine& engine, const harken::EngineImmediateEntryAttempt& attempt,
    std::uint64_t observedAudioSequence) noexcept {
    harken::ImmediateLaneValidationRefusalSnapshot refusal{};
    if (!engine.immediateActionLane.CapturePublishedValidationRefusal(
            attempt.lane, observedAudioSequence, &refusal) ||
        refusal.root != attempt.root) return false;
    for (std::uint32_t offset = 0; offset < refusal.groupCount; ++offset) {
        harken::ImmediateLaneGroupRef declared{};
        harken::SchedulePageGroupView group{};
        if (!engine.immediateActionLane.CapturePublishedValidationRefusalGroup(
                attempt.lane, observedAudioSequence,
                refusal.bucketOrdinal, offset, &declared) ||
            declared.dueQuantum == UINT64_MAX ||
            declared.dueQuantum != refusal.dueQuantum ||
            (refusal.sourceWaitSequence == 0
                ? declared.dueQuantum + 1u != refusal.audioSequence
                : refusal.sourceWaitSequence <= declared.dueQuantum ||
                    refusal.sourceWaitSequence > refusal.audioSequence ||
                    declared.dueQuantum >= refusal.audioSequence) ||
            !engine.timelinePool.ResolveScheduleGroupSliceProducer(
                declared.identity, &group) || group.frontier == nullptr ||
            !group.frontier->Valid() ||
            group.frontier->operation.group != declared.identity ||
            engine.config.blockFrames == 0 ||
            group.frontier->operation.order.executeFrame / engine.config.blockFrames != declared.dueQuantum)
            return false;
        if (group.frontier->role != harken::FrontierGroupRole::Coordinator)
            continue;
        const auto& entry = group.frontier->entry;
        const auto* activation = engine.decisions.ResolveFrontierActivation(
            entry.coordinator);
        harken::FrontierActivationReceipt receipt{};
        if (activation == nullptr || activation->Descriptor().entry != entry ||
            activation->Descriptor().primary != declared.identity ||
            activation->Read(entry, observedAudioSequence, &receipt) !=
                harken::FrontierReceiptRead::Ready || receipt.entry != entry ||
            receipt.outcome !=
                harken::FrontierReceiptOutcome::DefinitivelyNotApplied) return false;
        if (receipt.origin == harken::FrontierReceiptOrigin::Audio) {
            if (receipt.audioSequence != refusal.audioSequence ||
                receipt.audioSequence == 0 ||
                receipt.reason == harken::FrontierReceiptReason::None ||
                receipt.audioSequence > observedAudioSequence) return false;
        } else if (receipt.origin != harken::FrontierReceiptOrigin::LogicBeforeAudio ||
            receipt.audioSequence != 0 ||
            group.lease == nullptr ||
            group.lease->Capture().state != harken::AudioSliceState::SliceInvalidated ||
            (receipt.reason != harken::FrontierReceiptReason::Cancelled &&
             receipt.reason != harken::FrontierReceiptReason::Deadline)) {
            return false;
        }
    }
    return true;
}

} // namespace harken_api
