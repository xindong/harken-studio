#include "PlaybackRetirement.h"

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
#include "../action/ActionStop.h"
#include "../container/QueuePlayback.h"
#include "../container/QueueResources.h"
#include "../container/RandomSequencePlayback.h"
#include "../playback/ChildHandoff.h"
#include "../schedule/LeafPreparation.h"
#include "../schedule/MaterializedSchedule.h"
#include "FrontierOwnership.h"
#include "PlaybackCancellation.h"
#include "PlaybackPreparation.h"
#include "PreparationContracts.h"
#include "ServicePreparation.h"
#include "SharedStart.h"
#include "StartPublication.h"
#include "VoiceInstallPlan.h"

#include "harken/core/LogicAllocCheckpoint.h"
#include "harken/core/PlayablePropertyCut.h"
#include "harken/media/PackLogicImage.h"
#include "harken/render/BusActivityPlan.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cassert>
#include <cstddef>
#include <memory>
#include <new>
#include <tuple>
#include <utility>

namespace harken_api {

bool CaptureServiceNaturalClipDeadline(
    harken::Engine& engine, const harken::EnginePlayableServiceRow& service,
    harken::EngineNaturalClipDeadline* out,
    harken::EnginePlayableServiceRow** outAggregate = nullptr,
    const harken::EngineActionPlayScratch* privateScheduleOwner = nullptr) noexcept;

bool ReanchorNaturalClipDeadline(
    harken::Engine& engine, harken::EnginePlayableServiceRow& service,
    std::uint64_t oldAnchor, std::uint64_t newAnchor) noexcept;

// A queue's active entry can put every source on child services. Follow its
// committed participants until detachment transfers the actual arm group.
static bool ObserveCancellingQueueEntry(harken::Engine& engine,
    harken::QueueInstanceToken queue, harken::DecisionToken coordinator) noexcept {
    harken::DecisionCommittedSnapshot entry{};
    if (!coordinator.Valid() || !engine.decisions.CaptureCommitted(coordinator, &entry)) return true;
    for (std::uint32_t i = 0; i < entry.participantCount; ++i) {
        harken::DecisionParticipantRef participant{};
        if (!engine.decisions.CaptureCommittedParticipant(coordinator, i, &participant) ||
            participant.kind != harken::DecisionParticipantKind::Subdecision) continue;
        const harken::DecisionToken decision{participant.slot, participant.generation};
        harken::DecisionCommittedSnapshot committed{};
        if (!engine.decisions.HasExclusiveParticipant(decision,
                {harken::DecisionParticipantKind::QueueInstance,
                    queue.slot, queue.generation}) ||
            !engine.decisions.CaptureCommitted(decision, &committed)) continue;
        harken::EngineDecisionRetirement local{};
        local.decision = decision;
        local.group = committed.armGroup;
        harken::ArmGroupSnapshot snapshot{};
        if (engine.armGroups.Capture(local.group, &snapshot) &&
            !ObserveActiveArrivalMembers(engine, local, &snapshot)) return false;
    }
    return true;
}

bool ObserveActiveArrivalsBeforeArmReclaim(harken::Engine& engine) noexcept {
    ObservePlayablePlayback(engine);
    bool complete = true;
    // Transient Start arms retire before their Sound; preserve their actual onset.
    std::uint32_t cursor = 0;
    for (;;) {
        harken::EnginePlayableMemberRecord* resolved = nullptr;
        const auto identity = engine.memberOnsets.Next(harken::RuntimeActivitySet::Active,
            &cursor, [&](std::uint32_t slot) noexcept {
                if (slot < engine.playableMemberRecords.size()) {
                    const auto& record = engine.playableMemberRecords[slot];
                    // Skip only this visit, retaining membership for the next
                    // fresh arm observation and eventual tombstone receipt.
                    if (record.primaryOwned && record.completion.sourceArmTombstoneSequence == 0 &&
                        PlayableMemberArmOnsetUnchanged(engine, record))
                        return harken::Engine::MemberOnsetIdentity{};
                }
                resolved = engine.FindPlayableMemberOnset(slot);
                return resolved != nullptr ? engine.PlayableMemberOnsetIdentity(slot, *resolved)
                    : harken::Engine::MemberOnsetIdentity{};
            });
        if (!identity.Valid()) break;
        auto& record = *resolved;
        ObservePlayableMemberArm(engine, record);
        // Observation only adds receipts; an active onset leaves this set at tombstone.
        if (record.completion.sourceArmTombstoneSequence != 0)
            engine.RefreshPlayableMemberOnset(record.physicalSlot);
    }
    if (engine.retiredMemberProgramCount != 0 || engine.queueProgramBanks.ConstructedCount() != 0) {
        for (auto& record : engine.playableMemberRecords) {
            if (record.occupied && !record.primaryOwned && record.programOwners != 0 &&
                record.completion.sourceArmTombstoneSequence == 0)
                ObservePlayableMemberArm(engine, record);
        }
    }
    if (engine.armGroups.LiveCount() == 0) return complete;
    // Preserve exact member completion before a row-owned group reaches retirement.
    for (std::uint32_t serviceCursor = 0;
         const auto* service = engine.NextOccupiedPlayableService(&serviceCursor);) {
        const auto& row = *service;
        if (row.queueMode && row.phase == harken::EnginePlayableStartPhase::Cancelling) {
            // A signal can already be pending while the initial admission still owns sources.
            const auto original = row.frontierLifetimeEntry.coordinator;
            const auto pending = row.frontierEntry.coordinator;
            if (!ObserveCancellingQueueEntry(engine, row.queueInstance, original) ||
                (!SameCanonicalDecision(pending, original) &&
                    !ObserveCancellingQueueEntry(engine, row.queueInstance, pending))) {
                engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
                complete = false;
            }
        }
        // A native following owns its group until promotion or retirement.
        // Preserve member receipts even while withdrawn Pages await consumption.
        const auto observeFollowing = [&](const harken::EngineScheduleAggregateChild& child) noexcept {
            for (const auto& exit : child.sourceExits) {
                if (exit->queueFollowingFiling == nullptr) continue;
                harken::EngineDecisionRetirement local{};
                local.decision = exit->queueFollowingFiling->queueDecision;
                local.group = exit->queueFollowingFiling->queueArmGroup;
                harken::ArmGroupSnapshot snapshot{};
                if (engine.armGroups.Capture(local.group, &snapshot) &&
                    !ObserveActiveArrivalMembers(engine, local, &snapshot)) {
                    engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
                    complete = false;
                }
            }
        };
        if (row.scheduleAggregate != nullptr) {
            for (const auto& cohort : row.scheduleAggregate->sourceCohorts) {
                for (const auto& side : cohort->sides) {
                    if (!side->decision.Valid() || !side->arms.Valid()) continue;
                    harken::EngineDecisionRetirement local{};
                    local.decision = side->decision;
                    local.group = side->arms;
                    harken::ArmGroupSnapshot snapshot{};
                    if (engine.armGroups.Capture(local.group, &snapshot) &&
                        !ObserveActiveArrivalMembers(engine, local, &snapshot)) {
                        engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
                        complete = false;
                    }
                }
            }
        }
        if (row.scheduleTerminalChild != nullptr) observeFollowing(*row.scheduleTerminalChild);
        if (row.scheduleVariableChildren != nullptr)
            for (const auto& child : *row.scheduleVariableChildren) observeFollowing(child);
        for (auto* head : {row.HasFeatureArrays() ? row.QueueFiling().queueSuccessorProgramBank : nullptr,
                       row.HasFeatureArrays() ? row.QueuePayload().queueRetiringChain : nullptr}) {
            for (auto* bank = head; bank != nullptr; bank = bank->chain.following) {
                if (!bank->chain.recorded) continue;
                harken::EngineDecisionRetirement local{};
                local.decision = bank->chain.decision;
                local.group = bank->chain.group;
                harken::ArmGroupSnapshot snapshot{};
                if (engine.armGroups.Capture(local.group, &snapshot) &&
                    !ObserveActiveArrivalMembers(engine, local, &snapshot)) {
                    engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
                    complete = false;
                }
            }
        }
        const std::pair<harken::DecisionToken, harken::ArmGroupToken> groups[] = {
            {row.initialQueueEntryDecision, row.HasFeatureArrays() ? row.QueuePayload().queueInitialLaneArmGroup : harken::ArmGroupToken{}},
            {row.HasFeatureArrays() ? row.QueueFiling().queueDecision : harken::DecisionToken{},
             row.HasFeatureArrays() ? row.QueueFiling().queueArmGroup : harken::ArmGroupToken{}},
            {row.queueArrivalDecision, row.HasFeatureArrays() ? row.QueuePayload().queueArrivalArmGroup : harken::ArmGroupToken{}},
            {row.variableControlDiscreteDecision, row.variableControlDiscreteArmGroup},
            {row.variableControlContinuousDecision, row.variableControlContinuousArmGroup},
            {row.HasFeatureArrays() ? row.VariablePayload().variableControlRetargetDecision : harken::DecisionToken{}, row.HasFeatureArrays() ? row.VariablePayload().variableControlRetargetArmGroup : harken::ArmGroupToken{}},
            {row.HasFeatureArrays() ? row.VariablePayload().variableControlDiscreteRetargetDecision : harken::DecisionToken{}, row.HasFeatureArrays() ? row.VariablePayload().variableControlDiscreteRetargetArmGroup : harken::ArmGroupToken{}},
        };
        std::array<harken::ArmGroupToken, std::size(groups)> observedGroups{};
        std::size_t observedGroupCount = 0;
        for (const auto& [decision, group] : groups) {
            if (!decision.Valid() || !group.Valid()) continue;
            const auto sameGroup = [group](harken::ArmGroupToken other) noexcept {
                return other.Valid() && other.slot == group.slot &&
                    other.generation == group.generation;
            };
            if (std::any_of(observedGroups.begin(),
                    observedGroups.begin() + observedGroupCount, sameGroup))
                continue;
            harken::EngineDecisionRetirement local{};
            local.decision = decision;
            local.group = group;
            harken::ArmGroupSnapshot snapshot{};
            if (engine.armGroups.Capture(local.group, &snapshot)) {
                observedGroups[observedGroupCount++] = group;
                if (row.HasFeatureArrays() &&
                    group.slot == row.QueueFiling().queueArmGroup.slot &&
                    group.generation == row.QueueFiling().queueArmGroup.generation &&
                    snapshot.parent.slot == row.initialQueueEntryDecision.slot &&
                    snapshot.parent.generation ==
                        row.initialQueueEntryDecision.generation)
                    local.decision = row.initialQueueEntryDecision;
                harken::DecisionCommittedSnapshot committed{};
                const bool committedOwner = engine.decisions.CaptureCommitted(
                    local.decision, &committed);
                if ((committedOwner && !sameGroup(committed.armGroup)) ||
                    !ObserveActiveArrivalMembers(engine, local, &snapshot)) {
                    engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
                    complete = false;
                }
            }
        }
    }
    // Selected Reset replaces the row's future aliases. Its retained original
    // group still needs the actual member tombstones before the Arm slots retire.
    if (engine.originalQueueReplacementCount != 0) {
        for (std::uint32_t index = 0; index < engine.originalQueueReplacementHolders.size(); ++index) {
            const auto& held = engine.originalQueueReplacementHolders[index];
            if (held.phase < harken::Engine::OriginalQueueReplacementHolder::Phase::Selected ||
                !held.oldFuture.queueArmGroup.Valid()) continue;
            harken::ArmGroupSnapshot snapshot{};
            if (!engine.armGroups.Capture(held.oldFuture.queueArmGroup, &snapshot)) continue;
            harken::EngineDecisionRetirement original{};
            original.decision = held.oldFuture.queueDecision;
            original.group = held.oldFuture.queueArmGroup;
            if (!ObserveActiveArrivalMembers(engine, original, &snapshot)) {
                engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
                complete = false;
            }
        }
    }
    for (std::uint32_t slot = 0, count = engine.decisions.ConstructedRowCount();
         slot < count; ++slot) {
        const auto& record = engine.decisionRetirements[slot];
        if (!record.decision.Valid() ||
            (record.phase != harken::EngineDecisionOwnershipPhase::ActiveArrival &&
             record.phase != harken::EngineDecisionOwnershipPhase::ActiveSource)) continue;
        harken::ArmGroupSnapshot snapshot{};
        if (!ObserveActiveArrivalMembers(engine, record, &snapshot)) {
            engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
            complete = false;
        }
    }
    return complete;
}

bool ReleaseServiceFutureBindings(harken::Engine& engine, harken::DecisionToken decision,
    std::uint64_t observed, harken::TransitionInstanceToken transition) noexcept {
    if (!engine.decisions.HasFrontierDecisionBinding(decision)) return true;
    auto& groups = engine.timelineGroupCaptureScratch;
    const auto count = engine.timelinePool.CaptureLiveScheduleGroups(groups.data(), groups.size());
    if (count > groups.size()) return false;
    const auto matches = [&](const harken::SchedulePageGroupView& group) {
        return group.identity.decision.slot == decision.slot && group.identity.decision.generation == decision.generation &&
            group.frontier != nullptr && group.frontier->role == harken::FrontierGroupRole::Future &&
            (group.frontier->variableSide.Valid() || group.frontier->queueConditional.Valid());
    };
    bool future = false;
    for (std::size_t index = 0; index < count; ++index) {
        const auto& group = groups[index];
        if (!matches(group)) continue;
        future = true;
        const auto state = group.lease->Capture().state;
        if (state != harken::AudioSliceState::SliceApplied && state != harken::AudioSliceState::SliceInvalidated)
            return false;
    }
    if (!future) return false;
    for (std::size_t index = 0; index < count; ++index) {
        const auto& group = groups[index];
        if (!matches(group)) continue;
        for (std::uint32_t member = 0; member < group.memberCount; ++member) {
            const auto arm = group.members[member];
            if (arm.slot >= engine.initialFrontierArmPins.size()) return false;
            auto& owned = engine.initialFrontierArmPins[arm.slot];
            // A retry can outlive a released arm. Slot reuse proves that the
            // old reader has returned. Never release the next generation's pin.
            if (!owned.pin.Valid() || owned.arm.generation != arm.generation) continue;
            if (!(owned.entry == group.frontier->entry) ||
                owned.arm.renderSlot != arm.renderSlot || owned.arm.renderGeneration != arm.renderGeneration ||
                !owned.pin.Release(observed)) return false;
            owned.arm = {};
            owned.entry = {};
        }
        if (!engine.timelinePool.FrontierMemberBindingDetached(group.identity, group.frontier->entry, observed) &&
            !engine.timelinePool.DetachScheduleGroupFrontier(group.identity, observed)) return false;
    }
    if (transition.Valid() && !engine.transitionInstances.ReleaseFrontierBinding(transition)) return false;
    return engine.decisions.ReleaseFrontierDecisionBinding(decision);
}

bool ServiceDecisionRetirement(
    harken::Engine& engine, harken::EngineDecisionRetirement& record,
    std::uint64_t observed) noexcept {
    if (!record.decision.Valid()) return true;
    if (record.currentRelease.Valid() && !engine.voices.ReleaseObserved(record.currentRelease)) return false;
    if (!engine.decisions.Contains(record.decision)) {
        if (record.canonicalQueue || record.group.Valid() || record.transition.Valid()) return false;
        record = {};
        return true;
    }
    if (record.phase == harken::EngineDecisionOwnershipPhase::ActiveArrival ||
        record.phase == harken::EngineDecisionOwnershipPhase::ActiveSource) {
        if (record.cancelled && !engine.decisions.IsCancelled(record.decision)) {
            if (!ReleaseServiceFutureBindings(engine, record.decision, observed, record.transition) ||
                !engine.decisions.Cancel(record.decision)) return false;
        }
        if (record.canonicalQueue) {
            harken::DecisionCommittedSnapshot decision{};
            harken::ArmGroupSnapshot group{};
            harken::TransitionInstanceSnapshot transition{};
            const auto* const bank = record.programBank;
            // Immutable table identity and the held Bank establish ownership
            // before member observation can mutate any retirement state.
            if (record.cancelled || !record.group.Valid() || !record.transition.Valid() ||
                bank == nullptr || !bank->occupied || !bank->published ||
                !engine.decisions.CaptureCommitted(record.decision, &decision) ||
                decision.sliceCount != 2 || decision.armGroup.slot != record.group.slot ||
                decision.armGroup.generation != record.group.generation ||
                decision.transitionGate.slot != record.transition.slot ||
                decision.transitionGate.generation != record.transition.generation ||
                bank->transition.slot != record.transition.slot ||
                bank->transition.generation != record.transition.generation ||
                !std::any_of(bank->groups.begin(), bank->groups.end(), [&](auto token) noexcept {
                    return token.slot == record.group.slot && token.generation == record.group.generation;
                }) || !engine.armGroups.Capture(record.group, &group) || group.memberCount != 2 ||
                !SameCanonicalDecision(group.parent, record.decision) ||
                !engine.transitionInstances.Capture(record.transition, &transition)) return false;
        }
        harken::ArmGroupSnapshot snapshot{};
        if (!ObserveActiveArrivalMembers(engine, record, &snapshot) ||
            snapshot.state != harken::ArmGroupState::Retiring ||
            snapshot.memberCount != snapshot.tombstonedCount) return false;
        auto sequence = snapshot.maxTombstoneSequence;
        if (snapshot.memberCount == 0) {
            // Logical arrivals have no Source tombstone. Use their actual Page
            // consumption (or completed cancellation detachment) as the fence.
            if (!SameCanonicalDecision(snapshot.parent, record.decision) || snapshot.ackedCount != 0) return false;
            if (record.cancelled) {
                if (!engine.decisions.IsCancelled(record.decision) ||
                    !ReleaseServiceFutureBindings(engine, record.decision, observed, record.transition)) return false;
                sequence = observed;
            } else {
                harken::DecisionCommittedSnapshot decision{};
                if (!engine.decisions.CaptureCommitted(record.decision, &decision) ||
                    decision.armGroup.slot != record.group.slot || decision.armGroup.generation != record.group.generation ||
                    (record.transition.Valid() && (decision.transitionGate.slot != record.transition.slot ||
                        decision.transitionGate.generation != record.transition.generation)) ||
                    decision.sliceCount == 0 || decision.lastAudioSequence > observed) return false;
                if (decision.consumedSlices == decision.sliceCount) sequence = decision.lastAudioSequence;
                else {
                    const auto state = decision.audioState;
                    if ((state != harken::AudioGroupState::Invalidated && state != harken::AudioGroupState::DeadlineInvalidated &&
                         state != harken::AudioGroupState::PostStartInvalidated && state != harken::AudioGroupState::PostStartDeadlineInvalidated) ||
                        !ReleaseServiceFutureBindings(engine, record.decision, observed, record.transition)) return false;
                    sequence = observed;
                }
            }
        }
        if (sequence == 0) return false;
        if (record.transition.Valid()) {
            harken::TransitionInstanceSnapshot transition{};
            if (!engine.transitionInstances.Capture(record.transition, &transition)) return false;
            if (transition.state == harken::TransitionAudibleGateState::Replaceable &&
                !engine.transitionInstances.InvalidateReady(record.transition)) return false;
            if (!record.canonicalQueue || transition.state != harken::TransitionAudibleGateState::Retired) {
                if (!engine.transitionInstances.BeginRetire(record.transition, sequence)) return false;
            } else if (transition.retiredAtAudioSequence == 0 || transition.retiredAtAudioSequence > observed) return false;
        }
        if (!record.cancelled) {
            (void)engine.decisions.Invalidate(record.decision);
            if (!engine.decisions.Retire(record.decision, sequence)) return false;
        } else if (!engine.decisions.IsCancelled(record.decision)) return false;
        record.retirementAudioSequence = sequence;
        record.phase = harken::EngineDecisionOwnershipPhase::Retiring;
    }
    DisarmAuthoredStopDecision(engine, record.decision);
    if (!ReleaseServiceFutureBindings(engine, record.decision, observed, record.transition)) return false;
    if (record.canonicalQueue) {
        auto* const bank = record.programBank;
        if (bank == nullptr || !bank->occupied || CanonicalQueueBankHasReaders(engine, *bank) ||
            engine.decisions.HasFrontierDecisionBinding(record.decision) ||
            engine.decisions.ResolveFrontierActivation(record.decision) != nullptr) return false;
        if (record.group.Valid() && !std::any_of(bank->groups.begin(), bank->groups.end(),
                [&](auto group) noexcept { return group.slot == record.group.slot &&
                    group.generation == record.group.generation; })) return false;
        if (record.transition.Valid() && (bank->transition.slot != record.transition.slot ||
                bank->transition.generation != record.transition.generation)) return false;
        harken::TimelineTransactionProgramRef program{};
        if (!engine.decisions.CaptureFrontierControlProgram(record.decision, &program) ||
            (program.program != nullptr && (engine.timelinePool.HasProgramReference(program) ||
                engine.timelinePlanner.HasProgramReference(program)))) return false;
        if (record.cancelled) {
            // The canonical transfer proved zero readers before actual Cancel.
            // Cancelled rows cannot acquire or clone any new Future pin.
            if (!engine.decisions.IsCancelled(record.decision)) return false;
        } else {
            harken::DecisionCommittedSnapshot decision{};
            if (!engine.decisions.CaptureCommitted(record.decision, &decision) ||
                decision.futurePinCount != 0 || decision.lastAudioSequence > observed ||
                (record.group.Valid() && (decision.armGroup.slot != record.group.slot ||
                    decision.armGroup.generation != record.group.generation)) ||
                (record.transition.Valid() && (decision.transitionGate.slot != record.transition.slot ||
                    decision.transitionGate.generation != record.transition.generation))) return false;
            if (record.retirementAudioSequence == 0) {
                harken::ArmGroupSnapshot group{};
                if (!record.group.Valid() || !engine.armGroups.Capture(record.group, &group) ||
                    group.parent.slot != record.decision.slot || group.parent.generation != record.decision.generation ||
                    group.state != harken::ArmGroupState::Retiring || group.memberCount != group.tombstonedCount ||
                    group.maxTombstoneSequence == 0 || group.maxTombstoneSequence > observed) return false;
                (void)engine.decisions.Invalidate(record.decision);
                if (!engine.decisions.Retire(record.decision, group.maxTombstoneSequence)) return false;
                record.retirementAudioSequence = group.maxTombstoneSequence;
            }
        }
    }
    if (record.group.Valid()) {
        harken::ArmGroupSnapshot snapshot{};
        const bool captured = engine.armGroups.Capture(record.group, &snapshot);
        if (record.canonicalQueue && (!captured ||
                snapshot.parent.slot != record.decision.slot || snapshot.parent.generation != record.decision.generation ||
                snapshot.state != harken::ArmGroupState::Retiring || snapshot.memberCount != snapshot.tombstonedCount ||
                snapshot.maxTombstoneSequence == 0 || snapshot.maxTombstoneSequence > observed)) return false;
        if (captured && !engine.armGroups.Reclaim(record.group, observed)) return false;
        record.group = {};
    }
    if (record.transition.Valid()) {
        harken::TransitionInstanceSnapshot snapshot{};
        const bool captured = engine.transitionInstances.Capture(record.transition, &snapshot);
        if (record.canonicalQueue && (!captured || snapshot.state != harken::TransitionAudibleGateState::Retired ||
                snapshot.retiredAtAudioSequence == 0 || snapshot.retiredAtAudioSequence > observed)) return false;
        if (captured && !engine.transitionInstances.Reclaim(record.transition, observed)) return false;
        record.transition = {};
    }
    if (!record.cancelled && record.retirementAudioSequence == 0) {
        (void)engine.decisions.Invalidate(record.decision);
        if (observed == 0 || !engine.decisions.Retire(record.decision, observed)) return false;
        record.retirementAudioSequence = observed;
    }
    if (const auto* activation = engine.decisions.ResolveFrontierActivation(record.decision)) {
        harken::SchedulePageGroupView primary{};
        if (engine.timelinePool.ResolveScheduleGroupSliceProducer(activation->Descriptor().primary, &primary))
            return false;
    }
    harken::TimelineTransactionProgramRef controlProgram{};
    if (!engine.decisions.CaptureFrontierControlProgram(
            record.decision, &controlProgram)) return false;
    if (controlProgram.program != nullptr &&
        (engine.timelinePool.HasProgramReference(controlProgram) ||
         engine.timelinePlanner.HasProgramReference(controlProgram))) return false;
    auto* const privateBank = record.programBank != nullptr && !record.programBank->published
        ? record.programBank : nullptr;
    if (privateBank != nullptr && (engine.OriginalQueueBankHasExternalOwners(*privateBank) ||
            CanonicalQueueBankHasReaders(engine, *privateBank))) return false;
    const bool reclaimed = record.cancelled
        ? engine.decisions.ReclaimCancelled(record.decision)
        : engine.decisions.ReclaimRetired(record.decision);
    if (reclaimed) {
        if (privateBank != nullptr) {
            // Only this logic producer can issue a bank loan or reservation.
            const bool reset = ResetQueueProgramBank(engine, *privateBank);
            assert(reset);
            (void)reset;
        }
        record = {};
    }
    return reclaimed;
}

bool TransferDecisionRetirement(
    harken::Engine& engine, harken::DecisionToken decision, bool cancelled,
    harken::ArmGroupToken group, harken::TransitionInstanceToken transition,
    harken::EngineQueueProgramBank* programBank,
    const harken::DecisionReserveRequest* canonicalRequest,
    harken::VoiceReleaseObserver currentRelease) noexcept {
    if (canonicalRequest != nullptr) {
        harken::ArmGroupSnapshot groupProof{};
        harken::TransitionInstanceSnapshot transitionProof{};
        harken::DecisionCommittedSnapshot decisionProof{};
        const bool committed = engine.decisions.CaptureCommitted(decision, &decisionProof);
        const auto& request = *canonicalRequest;
        const bool cancellation = engine.decisions.MatchesOpenReservation(decision, request) ||
            engine.decisions.MatchesCancelledReservation(decision, request);
        if (!decision.Valid() || !group.Valid() || !transition.Valid() || request.sliceCount != 2 ||
            request.transitionGate.slot != transition.slot || request.transitionGate.generation != transition.generation ||
            (!committed && !cancellation) || cancelled == committed ||
            (committed && (decisionProof.futurePinCount != 0 || decisionProof.world != request.world ||
                decisionProof.transport != request.transport || decisionProof.ticket.sequence != request.ticket.sequence ||
                decisionProof.continuationGeneration != request.expectedContinuationGeneration || decisionProof.sliceCount != 2 ||
                decisionProof.armGroup.slot != group.slot || decisionProof.armGroup.generation != group.generation ||
                decisionProof.transitionGate.slot != transition.slot || decisionProof.transitionGate.generation != transition.generation)) ||
            !engine.armGroups.Capture(group, &groupProof) || groupProof.parent.slot != decision.slot ||
            groupProof.parent.generation != decision.generation ||
            !engine.transitionInstances.Capture(transition, &transitionProof) || programBank == nullptr || !programBank->occupied ||
            programBank->transition.slot != transition.slot || programBank->transition.generation != transition.generation ||
            !std::any_of(programBank->groups.begin(), programBank->groups.end(), [&](auto candidate) noexcept {
                return candidate.slot == group.slot && candidate.generation == group.generation; })) return false;
    }
    harken::ArmGroupSnapshot groupSnapshot{};
    if (group.Valid() && !engine.armGroups.Capture(group, &groupSnapshot)) group = {};
    harken::TransitionInstanceSnapshot transitionSnapshot{};
    if (transition.Valid() && !engine.transitionInstances.Capture(transition, &transitionSnapshot)) transition = {};
    if (!decision.Valid()) return !group.Valid() && !transition.Valid();
    if (decision.slot >= engine.decisionRetirements.size()) return false;
    if (!engine.decisions.Contains(decision)) return !group.Valid() && !transition.Valid();
    if (cancelled) {
        if (!engine.decisions.IsOpen(decision) && !engine.decisions.IsCancelled(decision)) return false;
    } else {
        harken::DecisionCommittedSnapshot committed{};
        if (!engine.decisions.CaptureCommitted(decision, &committed)) return false;
    }
    auto& record = engine.decisionRetirements[decision.slot];
    if (record.decision.Valid()) {
        return record.phase == harken::EngineDecisionOwnershipPhase::Retiring &&
            record.decision.slot == decision.slot && record.decision.generation == decision.generation &&
            record.cancelled == cancelled && record.canonicalQueue == (canonicalRequest != nullptr) &&
            (!group.Valid() || (record.group.slot == group.slot && record.group.generation == group.generation)) &&
            (!transition.Valid() || (record.transition.slot == transition.slot &&
                                    record.transition.generation == transition.generation)) &&
            (programBank == nullptr || record.programBank == programBank);
    }
    if (group.Valid()) {
        harken::ArmGroupSnapshot snapshot{};
        if (!engine.armGroups.Capture(group, &snapshot) ||
            snapshot.state != harken::ArmGroupState::Retiring ||
            snapshot.tombstonedCount != snapshot.memberCount) return false;
    }
    if (cancelled && engine.decisions.IsOpen(decision) && !engine.decisions.Cancel(decision)) return false;
    record.decision = decision;
    record.cancelled = cancelled;
    record.group = group;
    record.transition = transition;
    record.programBank = programBank;
    record.canonicalQueue = canonicalRequest != nullptr;
    record.currentRelease = currentRelease;
    (void)ServiceDecisionRetirement(engine, record, engine.mixer.BlocksRendered());
    return true;
}

bool ValidateFrontierQueueInitialDecision(void* opaque) noexcept {
    auto* context = static_cast<harken::EngineFrontierQueueInitialDecisionContext*>(opaque);
    if (context == nullptr || context->current == nullptr || context->current->engine == nullptr) return false;
    auto& current = *context->current;
    auto& engine = *current.engine;
    auto* parent = FindFrontierAttempt(engine, context->parent);
    auto* row = engine.ResolvePlayableService(current.service);
    return parent != nullptr && context->queueIndex < parent->frontierQueueCount &&
        context->queueIndex < parent->storage.frontierQueues.size() &&
        &parent->storage.frontierQueues[context->queueIndex].current == &current &&
        &current.initialDecisionContext == context && current.canonicalInitial &&
        row != nullptr && row->QueuePayload().privateInitialQueueCurrent == &current &&
        row->BelongsToImmediateCohort(current.canonicalRoot) &&
        row->Invocation().worldGeneration == current.canonicalRequest.world &&
        row->partition.slot == current.canonicalPartition.slot &&
        row->partition.generation == current.canonicalPartition.generation &&
        engine.playablePartitions.Owns(current.canonicalPartition, row->identity) &&
        SameCanonicalDecision(row->QueueFiling().queueDecision, current.canonicalDecision) &&
        SameCanonicalDecision(row->initialQueueEntryDecision, current.canonicalDecision);
}

bool CommitFrontierQueueInitialDecision(void* opaque, std::uint64_t ticket) noexcept {
    if (!ValidateFrontierQueueInitialDecision(opaque)) return false;
    const auto& current = *static_cast<harken::EngineFrontierQueueInitialDecisionContext*>(opaque)->current;
    return current.canonicalProgress == harken::EngineInitialQueueDecisionProgress::PrivateOpen &&
        current.decisionCommitted && !current.decision.Valid() && current.canonicalTicket == ticket &&
        current.engine->decisions.MatchesOpenReservation(current.canonicalDecision, current.canonicalRequest);
}

void ReleaseVariableControlOccupancy(
    harken::Engine& engine, harken::EnginePlayableServiceRow& row,
    std::uint64_t observedAudioSequence) noexcept {
    const auto dropArm = [&](harken::TimelineArmToken token) {
        if (!token.Valid()) {
            return;
        }
        (void)AbortTimelineArm(engine, token);
        (void)engine.timelineArms.RequestCancelAppliedAudioSlice(token);
        (void)engine.timelineArms.Tombstone(token, observedAudioSequence);
    };
    for (std::uint32_t index = 0;
         index < row.variableControlInitialDiscreteMemberCount; ++index) {
        dropArm(row.variableControlInitialArms.Discrete()[index]);
    }
    for (std::uint32_t index = 0; index < row.variableControlInitialContinuousMemberCount; ++index)
        dropArm(row.variableControlInitialArms.Continuous()[index]);
    if (row.HasFeatureArrays()) {
        for (const auto& member : row.VariablePayload().variableControlRetargetMembers) dropArm(member.arm);
        for (std::uint32_t index = 0;
             index < row.VariablePayload().variableControlDiscreteRetargetGroupMemberCount;
             ++index) {
            dropArm(row.DiscreteRetargetStorage().groupArms[index]);
        }
        dropArm(row.VariablePayload().variableControlDiscreteRetargetArm);
        dropArm(row.VariablePayload().variableControlDiscreteRetargetEnteringArm);
    }

    const auto retireGroupMember = [&](harken::ArmGroupToken group, harken::TimelineArmToken arm) {
        harken::TimelineArmObservation member{};
        const auto tombstone = engine.timelineArms.Observe(arm, &member) && member.tombstoneAudioSequence != 0
            ? member.tombstoneAudioSequence : observedAudioSequence;
        (void)engine.armGroups.Tombstone(group, arm, std::max<std::uint64_t>(1u, tombstone));
    };
    const auto retireGroupMembers =
        [&](harken::ArmGroupToken group, const harken::TimelineArmToken* members,
            std::uint32_t count) {
            if (!group.Valid()) {
                return;
            }
            (void)engine.armGroups.BeginRetire(group);
            for (std::uint32_t index = 0; index < count; ++index) {
                retireGroupMember(group, members[index]);
            }
        };
    retireGroupMembers(row.variableControlDiscreteArmGroup,
                       row.variableControlInitialArms.Discrete().data(),
                       row.variableControlInitialDiscreteMemberCount);
    retireGroupMembers(
        row.variableControlContinuousArmGroup,
        row.variableControlInitialArms.Continuous().data(),
        row.variableControlInitialContinuousMemberCount);
    if (row.HasFeatureArrays()) {
        if (row.VariablePayload().variableControlRetargetArmGroup.Valid()) {
            (void)engine.armGroups.BeginRetire(row.VariablePayload().variableControlRetargetArmGroup);
            for (const auto& member : row.VariablePayload().variableControlRetargetMembers)
                retireGroupMember(row.VariablePayload().variableControlRetargetArmGroup, member.arm);
        }
        retireGroupMembers(row.VariablePayload().variableControlDiscreteRetargetArmGroup,
                           row.HasFeatureArrays() ? row.DiscreteRetargetStorage().groupArms.data() : nullptr,
                           row.VariablePayload().variableControlDiscreteRetargetGroupMemberCount);
    }

    const auto retireDecision = [&](harken::DecisionToken decision,
                                    bool committed) {
        if (!decision.Valid()) {
            return;
        }
        if (committed) {
            (void)engine.decisions.Invalidate(decision);
            if (observedAudioSequence != 0) (void)engine.decisions.Retire(decision, observedAudioSequence);
        } else {
            (void)engine.decisions.Cancel(decision);
        }
    };
    if (row.variableControlInstance.Valid()) {
        if (row.variableControlDiscreteDecision.Valid()) {
            (void)engine.variableControlInstances.CancelSide(
                row.variableControlInstance,
                harken::VariableControlSide::Discrete,
                row.variableControlDiscreteDecision);
        }
        if (row.variableControlContinuousDecision.Valid()) {
            (void)engine.variableControlInstances.CancelSide(
                row.variableControlInstance,
                harken::VariableControlSide::Continuous,
                row.variableControlContinuousDecision);
        }
        if (row.VariablePayload().variableControlDiscreteRetargetDecision.Valid()) {
            (void)engine.variableControlInstances.CancelSide(
                row.variableControlInstance,
                harken::VariableControlSide::Discrete,
                row.VariablePayload().variableControlDiscreteRetargetDecision);
        }
        if (row.VariablePayload().variableControlRetargetDecision.Valid()) {
            (void)engine.variableControlInstances.CancelSide(
                row.variableControlInstance,
                harken::VariableControlSide::Continuous,
                row.VariablePayload().variableControlRetargetDecision);
        }
    }
    retireDecision(row.variableControlDiscreteDecision,
                   row.variableControlDiscreteDecisionCommitted);
    retireDecision(row.variableControlContinuousDecision,
                   row.variableControlContinuousDecisionCommitted);
    if (row.HasFeatureArrays()) {
        retireDecision(row.VariablePayload().variableControlRetargetDecision,
                       row.variableControlRetargetDecisionCommitted);
        retireDecision(row.VariablePayload().variableControlDiscreteRetargetDecision,
                       row.variableControlDiscreteRetargetDecisionCommitted);
        if (row.VariablePayload().variableControlDiscreteRetargetTransition.Valid()) {
            harken::TransitionInstanceSnapshot snapshot{};
            if (engine.transitionInstances.Capture(
                    row.VariablePayload().variableControlDiscreteRetargetTransition, &snapshot) &&
                snapshot.state == harken::TransitionAudibleGateState::Replaceable) {
                (void)engine.transitionInstances.InvalidateReady(
                    row.VariablePayload().variableControlDiscreteRetargetTransition);
            }
            (void)engine.transitionInstances.BeginRetire(
                row.VariablePayload().variableControlDiscreteRetargetTransition,
                observedAudioSequence);
        }
    }

    row.variableControlDiscreteCleanupStarted = true;
    row.variableControlContinuousCleanupStarted = true;
    row.variableControlRetargetCleanupStarted = true;
    row.variableControlDiscreteRetargetCleanupStarted = true;
    row.variableControlDiscreteRetargetSourceExited = true;
    ReclaimVariableControlSide(
        engine, row.variableControlDiscreteCleanupStarted,
        row.variableControlDiscreteDecision,
        row.variableControlDiscreteArmGroup, row.variableControlDiscretePages,
        row.variableControlDiscreteBank,
        row.variableControlDiscreteDecisionCommitted,
        observedAudioSequence, row.variableControlInstance);
    ReclaimVariableControlSide(
        engine, row.variableControlContinuousCleanupStarted,
        row.variableControlContinuousDecision,
        row.variableControlContinuousArmGroup,
        row.variableControlContinuousPages, row.variableControlContinuousBank,
        row.variableControlContinuousDecisionCommitted,
        observedAudioSequence, row.variableControlInstance);
    if (row.HasFeatureArrays()) {
        ReclaimVariableControlSide(
            engine, row.variableControlRetargetCleanupStarted,
            row.VariablePayload().variableControlRetargetDecision, row.VariablePayload().variableControlRetargetArmGroup,
            row.VariablePayload().variableControlRetargetPages, row.VariablePayload().variableControlRetargetBank,
            row.variableControlRetargetDecisionCommitted,
            observedAudioSequence, row.variableControlInstance);
        ReclaimVariableControlSide(
            engine, row.variableControlDiscreteRetargetCleanupStarted,
            row.VariablePayload().variableControlDiscreteRetargetDecision,
            row.VariablePayload().variableControlDiscreteRetargetArmGroup,
            row.VariablePayload().variableControlDiscreteRetargetPages,
            row.VariablePayload().variableControlDiscreteRetargetBank,
            row.variableControlDiscreteRetargetDecisionCommitted,
            observedAudioSequence, row.variableControlInstance,
            &row.VariablePayload().variableControlDiscreteRetargetTransition);
    }
}

bool RetireNestedVariableControlDecision(
    harken::Engine& engine, harken::DecisionToken decision) noexcept {
    if (!decision.Valid()) return false;
    if (!engine.decisions.Contains(decision)) return true;
    const auto& record = engine.decisionRetirements[decision.slot];
    if (record.decision.Valid()) {
        return record.decision.generation == decision.generation;
    }
    const bool cancelled = engine.decisions.Cancel(decision);
    return TransferDecisionRetirement(engine, decision, cancelled);
}

bool ClearTimelineVoiceInstallationAfterNativeEnd(harken::Engine& engine,
    VnVoiceHandle render, harken::TimelineArmToken arm,
    std::uint64_t observedAudioSequence) noexcept {
    if (render == 0) return true;
    if (!arm.Valid()) return false;
    const auto originalRender =
        (static_cast<std::uint64_t>(arm.renderGeneration) << 32) | arm.renderSlot;
    if (render != originalRender) return false;
    harken::EngineTimelineVoiceInstallIdentity installation{};
    if (!engine.CaptureTimelineVoiceInstallIdentity(render, &installation)) return true;
    if (!harken::OriginalSourceSubmissionRegistry::SameToken(installation.startArm, arm)) return true;
    if (!installation.releaseObserver.Valid() ||
        !engine.voices.ReleaseObserved(installation.releaseObserver) ||
        engine.voices.IsAlive(render) ||
        engine.originalSourceSubmissions.HasOriginalVoice(arm)) return false;
    if (const auto* source = engine.originalSourceSubmissions.Find(arm)) {
        if (source->State() != harken::OriginalSourceSubmissionRegistry::Phase::Disposed) return false;
    }
    harken::TimelineArmObservation nativeEnd{};
    if (engine.timelineArms.Observe(arm, &nativeEnd)) {
        if (nativeEnd.state != harken::ArmState::Tombstoned ||
            nativeEnd.tombstoneAudioSequence == UINT64_MAX ||
            observedAudioSequence <= nativeEnd.tombstoneAudioSequence ||
            !ObserveActiveArrivalsBeforeArmReclaim(engine)) return false;
        // Native reclaim also waits for original lifetime and all reader returns.
        if (!engine.timelineArms.Reclaim(arm, observedAudioSequence) &&
            engine.timelineArms.Observe(arm, &nativeEnd)) return false;
    }
    return engine.ClearOriginalTimelineVoiceInstallIdentity(
        render, installation.releaseObserver, arm);
}

bool CaptureScheduleSourceFailureOwner(harken::Engine& engine,
    const harken::EnginePlayableServiceRow& source,
    harken::EngineScheduleAggregateChild& child) noexcept {
    if (!source.sourceCohortFailureOwner.Valid() || source.controlReason != harken::PlayableControlReason::StartRefused) {
        child.sourceCohortFailureOwner = {};
        return true;
    }
    const auto* owner = engine.ResolvePlayableService(source.sourceCohortFailureOwner);
    if (!harken::Engine::SameSelectionServiceReference(child.service, PlayableServiceReference(source)) ||
        owner == nullptr || owner->invocation != source.invocation ||
        owner->invocationGeneration != source.invocationGeneration ||
        !IsPlayableServiceDescendant(engine, source, *owner)) return false;
    child.sourceCohortFailureOwner = source.sourceCohortFailureOwner;
    return true;
}

bool ReleaseQueueSoundChildCompletion(harken::Engine& engine, harken::EnginePlayableServiceRow& source,
    std::uint64_t observed) noexcept {
    auto* parent = engine.ResolvePlayableService(source.parentService);
    if (parent == nullptr || !parent->queueMode) return true;
    auto* child = FindDirectScheduleAggregateChild(*parent, source.ownerInstance, source.ownerEpoch);
    if (child == nullptr || !child->lifecycleOwned || !child->queueCompletionOwner.Valid()) return true;
    auto& payload = parent->QueuePayload();
    const bool current = payload.queueCurrentCompositeOwner.slot == child->queueCompletionOwner.slot &&
        payload.queueCurrentCompositeOwner.generation == child->queueCompletionOwner.generation;
    if (current && payload.nativeTransitionPending && !payload.nativeTransitionApplied) return false;
    const auto renderOwner = engine.ledger.OwnerForRender(child->queueCompletionRender);
    if (child->queueLeafCompletion.owner.kind != harken::CompletionOwnerKind::None) {
        if (renderOwner.live && !engine.ledger.ClearCompletionMutationExact(renderOwner.ledgerSlot,
                {child->queueCompletionLeaf, child->queueLeafCompletion.owner})) return false;
        child->queueLeafCompletion = {};
    }
    if (!engine.compositeCompletionOwners.Release(child->queueCompletionOwner, engine.timelineOccurrences, observed))
        return false;
    if (payload.queueCurrentCompositeOwner.slot == child->queueCompletionOwner.slot &&
        payload.queueCurrentCompositeOwner.generation == child->queueCompletionOwner.generation)
        payload.queueCurrentCompositeOwner = {};
    child->queueCompletionOwner = {};
    return true;
}

bool RetireNestedVariableControlService(
    harken::Engine& engine, harken::EnginePlayableServiceReference& reference,
    bool allowPreparedBorrowedFrontierCancellation,
    const harken::EngineActionPlayScratch* privateVariableControlOwner) noexcept {
    auto* service = engine.ResolvePlayableService(reference);
    if (service == nullptr) {
        if (!reference.Valid()) return true;
        // A slot generation advances only after its previous partition is released.
        if (reference.token.slot >= engine.playableServices.size() ||
            engine.playableServices[reference.token.slot].identity.generation <= reference.token.generation ||
            engine.playableInstances.Classify(reference.owner).live) return false;
        reference = {};
        return true;
    }
    if (service->partitionRetiring) {
        if (privateVariableControlOwner != nullptr) {
            if (ResetPlayableStartRow(engine, *service, privateVariableControlOwner) !=
                PlayableStartResetResult::Released) return false;
        }
        reference = {};
        return true;
    }
    // An independent controller transfers its own groups with its Decisions.
    // The parent only releases its reference after that lifecycle has retired.
    const bool ownsIndependentFrontier =
        service->variableControlDiscreteDecisionCommitted ||
        service->variableControlContinuousDecisionCommitted ||
        service->variableControlDiscreteArmGroup.Valid() ||
        service->variableControlContinuousArmGroup.Valid() ||
        service->controlLifecycle == harken::PlayableControlLifecycle::Active;
    if (service->variableControlIndependentFrontier &&
        (!allowPreparedBorrowedFrontierCancellation || ownsIndependentFrontier)) {
        return false;
    }
    const auto retireSide = [&](harken::VariableControlSide side, harken::DecisionToken& decision) {
        if (!decision.Valid()) return true;
        if (service->variableControlInstance.Valid()) {
            (void)engine.variableControlInstances.CancelSide(service->variableControlInstance, side, decision);
        }
        if (!RetireNestedVariableControlDecision(engine, decision)) return false;
        decision = {};
        return true;
    };
    if (!retireSide(harken::VariableControlSide::Discrete, service->variableControlDiscreteDecision) ||
        !retireSide(harken::VariableControlSide::Continuous, service->variableControlContinuousDecision)) return false;
    if (service->variableControlInstance.Valid()) {
        if (!engine.variableControlInstances.Release(service->variableControlInstance)) return false;
        service->variableControlInstance = {};
    }
    if (engine.playablePartitions.Published(service->partition, service->identity)) {
        service->partitionRetiring = engine.playablePartitions.BeginRetirement(
            service->partition, service->identity, engine.mixer.BlocksRendered());
        service->phase = harken::EnginePlayableStartPhase::Cancelling;
        if (!service->partitionRetiring) return false;
        if (privateVariableControlOwner != nullptr &&
            ResetPlayableStartRow(engine, *service, privateVariableControlOwner) !=
                PlayableStartResetResult::Released) return false;
    } else {
        if (ResetPlayableStartRow(engine, *service, privateVariableControlOwner) !=
            PlayableStartResetResult::Released)
            return false;
    }
    reference = {};
    return true;
}

bool ReleaseVariableControlStart(
    harken::Engine& engine,
    harken::EnginePlayableServiceRow& row,
    const harken::EngineActionPlayScratch* privateVariableControlOwner = nullptr) noexcept {
    for (std::uint32_t index = 0;
         index < row.variableControlNestedVariableControlCount; ++index) {
        if (row.variableControlControllers[index].service.Valid()) {
            if (!RetireNestedVariableControlService(engine,
                    row.variableControlControllers[index].service, false,
                    privateVariableControlOwner)) return false;
            row.variableControlControllers[index].instance = {};
            row.variableControlControllers[index].decision = {};
            continue;
        }
        if (row.variableControlControllers[index].instance.Valid() &&
            row.variableControlControllers[index].decision.Valid()) {
            (void)engine.variableControlInstances.CancelSide(
                row.variableControlControllers[index].instance,
                row.variableControlControllers[index].continuous
                    ? harken::VariableControlSide::Continuous
                    : harken::VariableControlSide::Discrete,
                row.variableControlControllers[index].decision);
        }
        if (row.variableControlControllers[index].decision.Valid()) {
            if (!RetireNestedVariableControlDecision(
                    engine, row.variableControlControllers[index].decision)) {
engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
                return false;
            }
            row.variableControlControllers[index].decision = {};
        }
        if (row.variableControlControllers[index].instance.Valid()) {
            (void)engine.variableControlInstances.Release(
                row.variableControlControllers[index].instance);
            row.variableControlControllers[index].instance = {};
        }
    }
    row.variableControlNestedVariableControlCount = 0;
    if (row.variableControlInstance.Valid()) {
        if (!engine.variableControlInstances.Release(row.variableControlInstance)) return false;
        row.variableControlInstance = {};
    }
    if (!row.frontierLifetimePin.Release()) return false;
    row.frontierLifetimeEntry = {};
    return true;
}

PlayableStartResetResult ResetPlayableStartRow(
    harken::Engine& engine,
    harken::EnginePlayableServiceRow& row,
    const harken::EngineActionPlayScratch* privateVariableControlOwner) noexcept {
    if (!row.sourceStartLanes.empty()) return PlayableStartResetResult::Deferred;
    if (row.scheduleAggregate != nullptr && !row.scheduleAggregate->sourceCohorts.empty() &&
        !ServiceScheduleSourceCohorts(engine, row, true, nullptr)) return PlayableStartResetResult::Deferred;
    if (row.scheduleCohortSource != nullptr &&
        !engine.ReturnScheduleCohortSourceAfterPhysicalRelease(row.scheduleCohortSource->arm))
        return PlayableStartResetResult::Deferred;
    if (row.scheduleCohortSource != nullptr && row.scheduleCohortSource->retention != nullptr &&
        !row.scheduleCohortSource->source.Valid() && !row.scheduleCohortSource->body.Valid())
        row.scheduleCohortSource->retention->service.Return();
    if (row.HasFeatureArrays() && row.QueuePayload().nativeTransitionPending) return PlayableStartResetResult::Deferred;
    if (row.scheduleAggregate != nullptr && row.scheduleAggregate->committed &&
        !row.scheduleAggregate->ChildrenReleased()) return PlayableStartResetResult::Deferred;
    if (row.scheduleTerminalChild != nullptr && row.scheduleTerminalChild->lifecycleOwned &&
        (!row.scheduleTerminalChild->resourcesReleased || !row.scheduleTerminalChild->naturalClipDeadline.Empty() ||
         !row.scheduleTerminalChild->sourceExits.empty() || !row.scheduleTerminalChild->QueueCompletionReleased()))
        return PlayableStartResetResult::Deferred;
    if (row.scheduleVariableChildren != nullptr) {
        for (const auto& child : *row.scheduleVariableChildren)
            if (child.lifecycleOwned && (!child.resourcesReleased || !child.naturalClipDeadline.Empty() ||
                !child.sourceExits.empty() || !child.QueueCompletionReleased()))
                return PlayableStartResetResult::Deferred;
    }
    if ((row.HasFeatureArrays() && (row.QueuePayload().queueRetiringChain != nullptr ||
         row.QueuePayload().queueLookaheadRollbackOccurrence.generation != 0)) ||
        OriginalPlainSourceBackingHeld(engine, row)) return PlayableStartResetResult::Deferred;
    if (row.privateImmediateEntry.Valid() && !row.privateImmediateEntry.commonPinsRetired)
        return PlayableStartResetResult::Deferred;
    if (engine.playablePartitions.CommitProofHeld(row.partition, row.identity) ||
        std::any_of(engine.actionPlayScratch.begin(), engine.actionPlayScratch.end(),
            [&row](const auto& scratch) noexcept {
                const auto& context = scratch.variableControlOwnerContext;
                return context.OriginalService() == &row && context.serviceCommitProof.Valid();
            })) return PlayableStartResetResult::Deferred;
    if (row.HasFeatureArrays() && row.QueuePayload().privateInitialQueueCurrent != nullptr)
        return PlayableStartResetResult::Deferred;
    if (row.ordinaryStartCancelFault)
        return PlayableStartResetResult::Deferred;
    if (row.publishedDeferredStoppingGeneration != 0) {
        const auto slot = row.publishedDeferredStoppingSlot;
        if (privateVariableControlOwner == nullptr ||
            !engine.actionPlayStorage.IsConstructed(slot) ||
            &engine.actionPlayStorage[slot] != &privateVariableControlOwner->storage ||
            privateVariableControlOwner->storage.generation !=
                row.publishedDeferredStoppingGeneration ||
            privateVariableControlOwner->storage.phase !=
                harken::EngineFrontierAttemptPhase::PublishedStopping ||
            !privateVariableControlOwner->storage.deferredContainerOwner.active ||
            privateVariableControlOwner->storage.deferredContainerOwner.service != row.identity ||
            privateVariableControlOwner->storage.deferredContainerOwner.partition.slot !=
                row.partition.slot ||
            privateVariableControlOwner->storage.deferredContainerOwner.partition.generation !=
                row.partition.generation ||
            privateVariableControlOwner->storage.deferredContainerOwner.invocationGeneration !=
                row.invocationGeneration)
            return PlayableStartResetResult::Deferred;
    }
    if (row.privateOrdinaryDeferredRollbackGeneration != 0) {
        const auto slot = row.privateOrdinaryDeferredRollbackSlot;
        if (privateVariableControlOwner == nullptr ||
            !engine.actionPlayStorage.IsConstructed(slot) ||
            &engine.actionPlayStorage[slot] != &privateVariableControlOwner->storage ||
            privateVariableControlOwner->storage.generation !=
                row.privateOrdinaryDeferredRollbackGeneration ||
            !privateVariableControlOwner->storage.ordinaryDeferredRollback.active ||
            privateVariableControlOwner->storage.phase !=
                harken::EngineFrontierAttemptPhase::CancelPending)
            return PlayableStartResetResult::Deferred;
    }
    if (row.privateVariableControlRollbackGeneration != 0) {
        const auto slot = row.privateVariableControlRollbackSlot;
        if (privateVariableControlOwner == nullptr ||
            !engine.actionPlayStorage.IsConstructed(slot) ||
            &engine.actionPlayStorage[slot] != &privateVariableControlOwner->storage ||
            privateVariableControlOwner->storage.generation !=
                row.privateVariableControlRollbackGeneration ||
            privateVariableControlOwner->storage.phase !=
                harken::EngineFrontierAttemptPhase::CancelPending)
            return PlayableStartResetResult::Deferred;
    }
    if (row.nativeEntryDependency != nullptr) {
        if (row.frontierEntry.Valid() || HasPendingNativeScheduleChildren(row) ||
            !ReleaseNativeEntryDependency(row, engine.mixer.BlocksRendered()))
            return PlayableStartResetResult::Deferred;
    }
    if (!row.variableControlInstance.Valid() && row.frontierLifetimePin.Valid()) {
        if (row.frontierEntry.Valid() || !row.frontierLifetimePin.Release())
            return PlayableStartResetResult::Deferred;
        row.frontierLifetimeEntry = {};
    }
    if (!row.partition.Valid()) {
        assert(row.phase == harken::EnginePlayableStartPhase::Free && !row.actionPrepared);
        return PlayableStartResetResult::Released;
    }
    const auto completedSequence = engine.mixer.BlocksRendered();
    const bool published = engine.playablePartitions.Published(row.partition, row.identity);
    if (published && row.immediateLane.Valid()) {
        row.partitionRetiring = true;
        (void)engine.playablePartitions.DeferRetirement(row.partition, row.identity, completedSequence);
        return PlayableStartResetResult::Deferred;
    }
    if (PlayableMemberStorageHasReaders(engine, row))
        return PlayableStartResetResult::Deferred;
    if (published && !engine.playablePartitions.CanRelease(row.partition, row.identity, completedSequence)) {
        row.partitionRetiring = true;
        (void)engine.playablePartitions.DeferRetirement(
            row.partition, row.identity, completedSequence);
        return PlayableStartResetResult::Deferred;
    }
    const PlayableStorageBases bases =
        StorageBasesForRow(engine, row);
    // Single Sound services keep their installation in the row itself.
    const auto memberCount = engine.playableMemberRecords.ConstructedCount() == 0
        ? std::size_t{0} : engine.playableStorage.memberStride;
    for (std::size_t index = 0; index <= memberCount; ++index) {
        const auto render = index == 0 ? row.renderHandle :
            engine.ReadPlayableMember(bases.member + index - 1u).render;
        harken::EngineTimelineVoiceInstallIdentity installation{};
        if (engine.CaptureTimelineVoiceInstallIdentity(render, &installation) &&
            !engine.voices.ReleaseObserved(installation.releaseObserver)) {
            if (published) {
                if (!engine.playablePartitions.BeginRetirement(
                        row.partition, row.identity, completedSequence)) {
                    engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
                    return PlayableStartResetResult::Fault;
                }
                row.partitionRetiring = true;
                (void)engine.playablePartitions.DeferRetirement(
                    row.partition, row.identity, completedSequence);
            }
            return PlayableStartResetResult::Deferred;
        }
    }
    if (published && !ReleaseQueueSoundChildCompletion(engine, row, completedSequence))
        return PlayableStartResetResult::Deferred;
    // Structural loans preserve final storage; they do not refresh audio fences.
    if (!engine.ClosePendingVariableGroupForService(row))
        return PlayableStartResetResult::Deferred;
    if (!engine.CanReclaimOriginalPlayableServiceStorage(row)) {
        engine.ObserveOriginalPreparingStorageWait(row);
        return PlayableStartResetResult::Deferred;
    }
    if (row.queueMode && !row.parentService.Valid()) {
        // Earlier Queue members may have left the current directory already.
        // Their installation stays authoritative until the real native End.
        const auto count = std::min<std::size_t>(
            engine.timelineVoiceInstallIdentities.size(), engine.voices.ConstructedSlotCount());
        for (std::size_t index = 0; index < count; ++index) {
            const auto& installation = engine.timelineVoiceInstallIdentities[index];
            if (installation.renderHandle != 0 && installation.rootInstance == row.rootInstance &&
                !ClearTimelineVoiceInstallationAfterNativeEnd(engine, installation.renderHandle,
                    installation.startArm, completedSequence)) return PlayableStartResetResult::Deferred;
        }
    }
    if (row.HasFeatureArrays() && row.QueuePayload().queueUnplacedCredit.Valid()) {
        if (row.QueuePayload().queueUnplacedCredit.epoch == engine.timelinePool.Epoch() &&
            !engine.timelinePool.CancelUnplacedBatchCredit(
                &row.QueuePayload().queueUnplacedCredit)) {
            engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
            return PlayableStartResetResult::Fault;
        }
        row.QueuePayload().queueUnplacedCredit = {};
        row.QueuePayload().queueUnplacedDemand = {};
        row.QueuePayload().queueUnplacedDemandCredit = {};
    }
    if (row.HasFeatureArrays()) {
        if (row.queueCurrentProgramBorrowed)
            row.QueuePayload().queueCurrentProgramBank = nullptr;
        else if (!CancelQueueProgramBank(engine, row.QueuePayload().queueCurrentProgramBank))
            return PlayableStartResetResult::Deferred;
    }
    row.queueCurrentProgramBorrowed = false;
    if (row.HasFeatureArrays()) row.QueuePayload().queueCurrentPrograms = {};
    if (row.HasFeatureArrays()) {
        if (!CancelQueueProgramBank(engine, row.QueueFiling().queueSuccessorProgramBank))
            return PlayableStartResetResult::Deferred;
        row.QueueFiling().queueSuccessorPrograms = {};
    }
    if (row.Invocation().serviceCount == 1 &&
        !row.Invocation().originalPackLease.Valid() &&
        !engine.InvocationBorrowsOriginalDeferredPack(row.Invocation()) &&
        row.Invocation().packLease.leaseToken != 0) {
        auto* deferred = privateVariableControlOwner == nullptr ? nullptr :
            const_cast<harken::EngineActionPlayStorage::DeferredContainerOwner*>(
                &privateVariableControlOwner->storage.deferredContainerOwner);
        if (deferred != nullptr && deferred->active) {
            using Lease = harken::EngineActionPlayStorage::DeferredContainerOwner::LeaseDisposition;
            if (deferred->attemptGeneration !=
                    privateVariableControlOwner->storage.generation ||
                row.Invocation().packLease.leaseToken !=
                    deferred->targetLease.leaseToken ||
                deferred->lease == Lease::Released) {
                deferred->fault = true;
                engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
                return PlayableStartResetResult::Fault;
            }
            if (deferred->lease == Lease::RowOwns) {
                if (engine.ReleasePackIdentityLease(row.Invocation().packLease) != VN_OK) {
                    deferred->fault = true;
                    engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
                    return PlayableStartResetResult::Fault;
                }
                deferred->lease = Lease::Released;
            }
        } else if (engine.ReleasePackIdentityLease(row.Invocation().packLease) != VN_OK) {
            engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
            return PlayableStartResetResult::Fault;
        }
        row.Invocation().packLease = {};
        row.Invocation().packPlaybackView = {};
    }
    for (std::uint32_t index = 0; index < row.memberPrograms.size(); ++index)
        if (!engine.ReleaseMemberProgram(row, index)) return PlayableStartResetResult::Deferred;
    (void)engine.ClearTimelineVoiceInstallIdentity(row.renderHandle);
    for (std::size_t index = 0; index < row.members.size();
         ++index) {
        const auto render =
            engine.ReadPlayableMember(bases.member + index).render;
        (void)engine.ClearTimelineVoiceInstallIdentity(render);
        if (!engine.ReleasePlayableMember(row, static_cast<std::uint32_t>(index))) {
            engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
            return PlayableStartResetResult::Fault;
        }
    }
    if (!ObserveScheduleAggregateChildBeforeRetire(engine, row, privateVariableControlOwner)) {
        engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
        return PlayableStartResetResult::Fault;
    }
    if (auto* parent = engine.ResolvePlayableService(row.parentService))
        engine.SetPlayableServiceNeedsWork(*parent, true);
    const bool released = engine.ReclaimOriginalPlayableServiceStorage(
        row, completedSequence, published);
    if (!released) {
        engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
        return PlayableStartResetResult::Fault;
    }
    engine.ClearPlayableMemberRelations(row);
    for (auto& record : engine.variableControlRetargetPrograms)
        if (record.service == row.identity) record = {};
    auto& invocation = row.Invocation();
    assert(invocation.serviceCount != 0);
    if (--invocation.serviceCount == 0) {
        engine.EndOriginalPreparingInvocationStorage(invocation);
        if (invocation.originalPackLease.Valid()) {
            auto* deferred = privateVariableControlOwner == nullptr ? nullptr :
                const_cast<harken::EngineActionPlayStorage::DeferredContainerOwner*>(
                    &privateVariableControlOwner->storage.deferredContainerOwner);
            if (deferred != nullptr && deferred->active) {
                using Lease = harken::EngineActionPlayStorage::DeferredContainerOwner::LeaseDisposition;
                if (deferred->attemptGeneration != privateVariableControlOwner->storage.generation ||
                    deferred->invocationGeneration != invocation.generation ||
                    deferred->service != row.identity ||
                    deferred->partition.slot != row.partition.slot ||
                    deferred->partition.generation != row.partition.generation ||
                    deferred->lease != Lease::RowOwns ||
                    !engine.OriginalPackIdentityLeaseMatches(invocation.originalPackLease,
                        deferred->targetLease)) {
                    deferred->fault = true;
                    engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
                    return PlayableStartResetResult::Fault;
                }
            }
            if (engine.ReleaseOriginalPackIdentityLease(invocation.originalPackLease) != VN_OK) {
                engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
                return PlayableStartResetResult::Fault;
            }
            if (deferred != nullptr && deferred->active)
                deferred->lease = harken::EngineActionPlayStorage::DeferredContainerOwner::LeaseDisposition::Released;
            invocation.packLease = {};
            invocation.packPlaybackView = {};
        }
        const auto generation = invocation.generation;
        const auto slot = invocation.slot;
        invocation = {};
        invocation.slot = slot;
        invocation.quarantined = generation == UINT64_MAX;
        invocation.generation = invocation.quarantined ? UINT64_MAX : generation + 1u;
    }
    SetPendingImmediateEntryWork(engine, row, false);
    engine.SetPlayableServiceOccupied(row, false);
    row.invocationGeneration = invocation.generation;
    if (row.identity.generation == UINT64_MAX) {
        row.quarantined = true;
    } else {
        ++row.identity.generation;
    }
    if (row.scheduleCohortSource != nullptr) {
        auto& source = *row.scheduleCohortSource;
        assert(!source.source.Valid() && !source.body.Valid());
        source.arm = {};
        source.release = {};
        source.sourceIdentity = 0;
    }
    row.Reset();
    return PlayableStartResetResult::Released;
}

bool HasRetainedImmediateRetryCleanup(const harken::Engine& engine,
    const harken::EnginePlayableServiceRow& row) noexcept {
    const auto& held = engine.timelineStartScratch.retryCleanup;
    return held.active && row.InvocationValid() && held.cohort == row.PendingImmediateCohortRoot() &&
        held.service.invocationGeneration == row.invocationGeneration;
}

bool ObserveRetiredRetrySource(harken::Engine& engine,
    const harken::EngineImmediateRetryCleanup& held,
    const harken::EnginePlayableServiceRow& row) noexcept {
    if (!held.source.Valid()) return held.render == 0;
    const auto base = engine.playableStorage.MemberBase(row.partition.slot);
    if (!row.partition.Valid() || !engine.playablePartitions.Owns(row.partition, row.identity) ||
        !row.HasFeatureArrays() || row.QueuePayload().queueCurrentScheduleLeafCount != 1 || row.QueuePayload().queueCurrentScheduleBase < base ||
        row.QueuePayload().queueCurrentScheduleBase - base >= engine.playableStorage.memberStride ||
        row.QueuePayload().queueCurrentScheduleBase >= engine.PlayableMemberCount()) return false;
    const auto& physical = engine.ReadPlayableMember(row.QueuePayload().queueCurrentScheduleBase).completion;
    const auto* source = engine.sourceTerminals.At(held.source.slot);
    const bool generationRetired = source != nullptr &&
        (held.source.generation == UINT32_MAX
            ? source->generation == UINT32_MAX && source->quarantined
            : source->generation == held.source.generation + 1u);
    return generationRetired && !source->occupied && source->render == held.render &&
        physical.leafInstance != 0 && physical.leafEpoch != 0 &&
        source->leaf == physical.leafInstance && source->acceptedEpoch == physical.leafEpoch &&
        source->controller == row.rootInstance &&
        engine.ResolveSourceResourceOwner(source->resourceOwner) == &row &&
        source->release.slot == held.release.slot &&
        source->release.targetSequence == held.release.targetSequence &&
        engine.voices.ReleaseObserved(held.release);
}

bool ServiceRetainedImmediateRetryCleanup(harken::Engine& engine) noexcept {
    auto& scratch = engine.timelineStartScratch;
    auto& held = scratch.retryCleanup;
    if (!held.active) return true;
    auto* row = engine.ResolvePlayableService(held.service);
    if (!scratch.occupied || row == nullptr || !HasRetainedImmediateRetryCleanup(engine, *row) ||
        row->QueuePayload().queueCurrentOccurrence.slot != held.occurrence.slot ||
        row->QueuePayload().queueCurrentOccurrence.generation != held.occurrence.generation ||
        !harken::SameCompletionOwner(row->QueuePayload().queueCurrentCompletion.owner, held.owner) ||
        !harken::SamePlayableProgramKey(row->QueuePayload().queueCurrentCompletion.program, held.program)) {
        engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
        return false;
    }
    auto& start = scratch.starts[0];
    if (held.mutationBound) {
        if (!engine.ledger.ClearCompletionMutationExact(held.ledgerSlot, {held.occurrence, held.owner})) return false;
        held.mutationBound = false;
    }
    if (held.newPinGranted) {
        if (!engine.timelineOccurrences.RollbackCompletionOwnerPinExact(held.occurrence, held.owner)) return false;
        held.newPinGranted = false;
        held.ownerWithdrawn = true;
    }
    const bool disposed = start.prepared ? CancelPreparedTimelineVoiceStart(engine, &start) :
        start.renderHandle == 0 || RollbackCommittedTimelineVoiceStart(engine, &start);
    held.sourceReleased = held.sourceReleased || ObserveRetiredRetrySource(engine, held, *row);
    harken::CompletionOwnerRef actualOwner{};
    if (!disposed || !held.ownerWithdrawn || !held.sourceReleased ||
        engine.timelineOccurrences.CaptureCompletionOwner(held.occurrence, &actualOwner) ||
        engine.timelineOccurrences.CompletionProgressOf(held.occurrence) != nullptr ||
        engine.voices.IsAlive(held.render) || engine.ledger.OwnerForRender(held.render).live) return false;
    row->QueuePayload().queueCurrentCompletion = {};
    held = {};
    scratch.occupied = false;
    return true;
}

// The serialized producer retains these Source identities from the actual
// Queue successor factory. Cleanup issues no new Source or frontier rights.
bool ClearQueueSuccessorInstallationAfterNativeEnd(
    harken::Engine& engine, const harken::EnginePlayableServiceRow& row,
    std::uint64_t observedAudioSequence) noexcept {
    if (!row.HasFeatureArrays()) return !row.queueMode;
    const auto clear = [&](VnVoiceHandle render, harken::TimelineArmToken arm) noexcept {
        return ClearTimelineVoiceInstallationAfterNativeEnd(engine, render, arm, observedAudioSequence);
    };
    if (!clear(row.QueuePayload().queueSuccessorRenderHandle, row.QueueFiling().queueSuccessorArm)) return false;
    for (std::uint32_t index = 0; index < row.QueueFiling().queueSuccessorScheduleLeafCount; ++index) {
        const auto* member = engine.FindQueueSuccessorMember(row, index);
        if (member == nullptr || !clear(member->render, member->arm)) return false;
    }
    return true;
}

harken::PlayableInstanceHandle OrdinaryOutgoingSubtree(
    const harken::Engine& engine, const harken::EnginePlayableServiceRow& row,
    harken::PlayableInstanceHandle parent) noexcept {
    auto node = row.activeLeafInstance;
    for (std::uint32_t step = 0;
         node != 0 && step < engine.playableInstances.Capacity(); ++step) {
        const auto view = engine.playableInstances.Classify(node);
        if (!view.live) break;
        if (view.parent == parent) return node;
        node = view.parent;
    }
    // Source retirement can reclaim a short leaf before the service transfers
    // its resource ticket. The consumed child receipt retains that exact root.
    harken::ContainerPlaybackRow playback{};
    const auto parentView = engine.playableInstances.Classify(parent);
    const bool hasPlayback = parentView.live && engine.containerPlayback.Capture(parent, &playback);
    if (hasPlayback &&
        playback.expectedScheduleEpoch == parentView.scheduleEpoch &&
        playback.activeChild == 0 && playback.lastConsumedChild != 0 &&
        playback.lastConsumedChildEpoch != 0 && playback.lastConsumedOutcomeOrdinal != 0 &&
        !engine.playableInstances.Classify(playback.lastConsumedChild).live) {
        return playback.lastConsumedChild;
    }
    // Parent cancellation can retire a source before its resource service.
    // The exact released source receipt still identifies the final ticket.
    std::uint64_t cancellingChildEpoch = 0;
    if (hasPlayback && row.phase == harken::EnginePlayableStartPhase::Cancelling) {
        if (playback.activeChild == row.activeLeafInstance)
            cancellingChildEpoch = playback.activeChildEpoch;
        else if (playback.activeChild == 0 && playback.lastConsumedChild == row.activeLeafInstance &&
                 playback.lastConsumedOutcomeOrdinal != 0)
            cancellingChildEpoch = playback.lastConsumedChildEpoch;
    }
    const bool cancellingChild = cancellingChildEpoch != 0;
    if (parent == row.rootInstance && (!parentView.live || cancellingChild) &&
        row.activeLeafInstance != 0 &&
        !engine.playableInstances.Classify(row.activeLeafInstance).live &&
        engine.playablePartitions.Owns(row.partition, row.identity)) {
        const auto memberCount = row.scheduleLeafCount != 0 ? row.scheduleLeafCount
            : row.HasFeatureArrays() && row.QueuePayload().queueCurrentProgramBank != nullptr && row.QueuePayload().queueCurrentPrograms.count == 1 ? 1u : 0u;
        for (std::uint32_t index = 0; index < memberCount; ++index) {
            std::size_t slot = 0;
            if (!engine.ResolvePlayableMemberSlot(row.scheduleStorageBase + index, &slot)) break;
            const auto& member = engine.ReadPlayableMember(slot).completion;
            const auto arm = engine.ReadPlayableMember(slot).arm;
            if (member.leafInstance == row.activeLeafInstance && member.leafEpoch != 0 &&
                (!parentView.live || cancellingChildEpoch == member.leafEpoch) &&
                member.resourcesRetired && member.completedSource.kind != harken::SourceTerminalKind::None &&
                member.sourceRender != 0 && member.sourceRender == engine.ReadPlayableMember(slot).render &&
                member.sourceStartArm.Valid() && member.sourceStartArm.slot == arm.slot &&
                member.sourceStartArm.generation == arm.generation &&
                member.sourceStartArm.renderSlot == arm.renderSlot &&
                member.sourceStartArm.renderGeneration == arm.renderGeneration) return member.leafInstance;
        }
    }
    return 0;
}

void ReleaseOrdinaryTicketStorage(harken::Engine& engine,
                                  std::uint32_t slot) noexcept {
    auto& source = engine.ordinaryRetiringSources[slot];
    if (source.committed) --engine.ordinaryRetiringSourceCount;
    auto resource = source.firstLeafResource;
    for (std::uint32_t count = 0;
         resource != UINT32_MAX && count < source.leafCount; ++count) {
        auto& leaf = engine.ordinaryRetiringLeaves[resource];
        const auto next = leaf.nextResource;
        leaf = {};
        resource = next;
    }
    source = {};
}

static void ReleaseSubtreeRetirementHolds(
    harken::Engine& engine, harken::PlayableInstanceHandle subtree) noexcept {
    // The count includes ending holders until native retirement finishes.
    if (engine.originalSingleCurrentCount == 0) return;
    for (auto& current : engine.originalSingleCurrentHolders) {
        const auto original = current.retirementHold.OriginalHandle();
        if (current.retirementHold.Valid() && IsPlayableDescendant(engine, original, subtree))
            engine.ReleaseOriginalSingleRetirementHold(original);
    }
}

void ServiceOrdinaryRetiringSources(harken::Engine& engine) noexcept {
    if (engine.ordinaryRetiringSourceCount == 0) return;
    for (auto& source : engine.ordinaryRetiringSources) {
        if (!source.committed || source.resourcesReleased) continue;
        bool exited = true;
        auto resource = source.firstLeafResource;
        for (std::uint32_t count = 0; count < source.leafCount; ++count) {
            auto& leaf = engine.ordinaryRetiringLeaves[resource];
            if (!leaf.exitSeen && engine.voices.ReleaseObserved(leaf.releaseObserver)) {
                leaf.exitSeenAt = engine.mixer.BlocksRendered();
                leaf.exitSeen = true;
            }
            exited = exited && leaf.exitSeen &&
                     engine.mixer.BlocksRendered() > leaf.exitSeenAt;
            resource = leaf.nextResource;
        }
        if (!exited) continue;
        const auto sequence = engine.mixer.BlocksRendered();
        if (source.queueCurrent != nullptr) {
            auto& queue = *source.queueCurrent;
            if (harken::IsBoundKnownCompletionPredicate(queue.completion)) {
                if (!ClearQueueCompletionOwner(engine, queue.render, queue.completion)) continue;
                queue.completion = {};
            }
            if (queue.decision.Valid()) {
                if (!TransferDecisionRetirement(engine, queue.decision, true)) continue;
                queue.decision = {};
            }
            if (queue.retiringOccurrence.generation != 0 &&
                ((queue.retiringOwner.kind != harken::CompletionOwnerKind::None &&
                  !engine.timelineOccurrences.CompletionOwnerReleaseFencePassed(queue.retiringOccurrence, sequence)) ||
                 !TryReleaseOccurrenceAfterFence(engine, queue.retiringOccurrence, sequence))) continue;
            queue.retiringOwner = {};
        }
        bool mirrorsCleared = true;
        resource = source.firstLeafResource;
        for (std::uint32_t count = 0; count < source.leafCount; ++count) {
            auto& leaf = engine.ordinaryRetiringLeaves[resource];
            if (leaf.completion.owner.kind != harken::CompletionOwnerKind::None) {
                const auto owner = engine.ledger.OwnerForRender(leaf.render);
                if (!owner.live || engine.ledger.ClearCompletionMutationExact(
                        owner.ledgerSlot, {leaf.occurrence, leaf.completion.owner})) {
                    leaf.completion = {};
                } else mirrorsCleared = false;
            }
            resource = leaf.nextResource;
        }
        if (!mirrorsCleared) continue;
        if (source.compositeOwner.Valid() &&
            !engine.compositeCompletionOwners.Release(
                source.compositeOwner, engine.timelineOccurrences, sequence)) {
            continue;
        }
        source.compositeOwner = {};
        bool released = true;
        resource = source.firstLeafResource;
        for (std::uint32_t count = 0; count < source.leafCount; ++count) {
            auto& leaf = engine.ordinaryRetiringLeaves[resource];
            (void)engine.timelinePlanner.CompleteRollingAbort(leaf.arm);
            (void)DropTimelineArm(engine, leaf.arm, sequence);
            released = TryReleaseOccurrenceAfterFence(
                engine, leaf.occurrence, sequence) && released;
            resource = leaf.nextResource;
        }
        source.resourcesReleased = TryReleaseOccurrenceAfterFence(
            engine, source.parentOccurrence, sequence) && released;
    }
    for (std::uint32_t slot = 0;
         slot < engine.ordinaryRetiringSources.size(); ++slot) {
        auto& source = engine.ordinaryRetiringSources[slot];
        if (!source.committed || !source.resourcesReleased) continue;
        bool pendingDescendant = false;
        for (const auto& other : engine.ordinaryRetiringSources) {
            if (other.committed && !other.resourcesReleased &&
                other.root == source.root &&
                IsPlayableDescendant(engine, other.subtree, source.subtree)) {
                pendingDescendant = true;
                break;
            }
        }
        if (pendingDescendant) continue;
        if (engine.playableInstances.Classify(source.subtree).live) {
            // This original Source ticket has completed its real physical and
            // resource tails. End the exact Core hold before its final tree call.
            ReleaseSubtreeRetirementHolds(engine, source.subtree);
            (void)harken::PlayableTreeExecutor::RetirePlayableTreeBottomUp(
                engine.playableInstances, engine.containerPlayback,
                source.subtree, source.terminalKind);
        }
        if (engine.playableInstances.Classify(source.subtree).live) {
            continue;
        }
        if (source.queueCurrent != nullptr) {
            bool installationsReleased = true;
            auto resource = source.firstLeafResource;
            for (std::uint32_t count = 0; count < source.leafCount; ++count) {
                const auto& leaf = engine.ordinaryRetiringLeaves[resource];
                installationsReleased = ClearTimelineVoiceInstallationAfterNativeEnd(engine,
                    leaf.render, leaf.arm, engine.mixer.BlocksRendered()) && installationsReleased;
                resource = leaf.nextResource;
            }
            if (!installationsReleased) continue;
        }
        ReleaseOrdinaryTicketStorage(engine, slot);
    }
}

bool CancelPreparedLoopMember(harken::Engine& engine, const harken::EnginePlayableServiceRow& row,
    harken::EnginePreparedLoopSound& next, bool onlyUnclaimed) noexcept {
    const auto* member = engine.FindQueueProgramMember(next.bank, 0);
    if (member == nullptr) return false;
    bool newlyCancelled = false;
    (void)engine.timelineArms.RequestCancel(member->arm, &newlyCancelled);
    if (onlyUnclaimed && !newlyCancelled && next.selection) return false;
    // The generation remains readable until the frozen page has finished.
    next.bank->cancelledStartGeneration.store(next.bank->schedules[0].runtimeProgram.programGeneration,
        std::memory_order_release);
    if (newlyCancelled && next.transaction.Valid()) {
        const auto& program = next.bank->schedules[0];
        harken::OrdinaryStartTransactionIdentity identity{};
        identity.transactionId = program.transactionId;
        identity.ownerInstance = program.ownerInstance;
        identity.ownerScheduleEpoch = program.ownerInstanceScheduleEpoch;
        identity.program = program.runtimeProgram;
        identity.arm = member->arm;
        identity.startFrame = member->startFrame;
        identity.serviceSlot = row.identity.slot;
        identity.serviceGeneration = row.identity.generation;
        const auto result = engine.timelinePool.CancelUnpublishedOrdinaryStartExact(next.transaction, identity);
        if (result == harken::OrdinaryStartCancelResult::ProtocolViolation)
            engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
    }
    if (newlyCancelled && next.selection) {
        if (engine.selectionMemory.CancelDelta(next.selection) != harken::SelectionMemoryStatusV1::Ok)
            engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
        else next.selection = {};
    }
    return newlyCancelled || !next.selection;
}

void CancelUnheardPreparedLoopSound(harken::Engine& engine, harken::EnginePlayableServiceRow& row) noexcept {
    if (!row.HasFeatureArrays()) return;
    if (auto* current = row.QueuePayload().queueCurrentProgramBank) {
        const auto program = row.schedule.runtimeProgram;
        if (program.program != nullptr && program.program->cancelledStartGeneration == &current->cancelledStartGeneration)
            current->cancelledStartGeneration.store(program.programGeneration, std::memory_order_release);
    }
    for (auto* next = &row.PreparedLoopSound(); next->bank != nullptr; next = &next->bank->followingLoopSound)
        CancelPreparedLoopMember(engine, row, *next);
}

void CancelPreparedLoopSubtree(harken::Engine& engine, harken::EnginePlayableServiceRow& root) noexcept {
    const auto cancel = [&](harken::EnginePlayableServiceRow& row) {
        if (row.runtimeProgram.cancelledStartGeneration == &row.cancelledStartGeneration &&
            IsPlayableServiceDescendant(engine, row, root)) {
            // Remove only the exact unpublished transaction. Frozen pages still
            // reference this program and observe Stop via its generation.
            row.cancelledStartGeneration.store(row.runtimeProgram.generation, std::memory_order_release);
            if (CaptureOrdinaryUnpublishedStartProof(engine, row))
                (void)ServiceOrdinaryUnpublishedStartExit(engine, row);
        }
        if (row.HasFeatureArrays() && (row.PreparedLoopSound().bank != nullptr ||
            row.QueuePayload().queueCurrentProgramBank != nullptr) && IsPlayableServiceDescendant(engine, row, root))
            CancelUnheardPreparedLoopSound(engine, row);
    };
    if (root.IsStandaloneSound()) {
        cancel(root);
        return;
    }
    for (std::uint32_t cursor = 0; auto* row = engine.NextOccupiedPlayableService(&cursor);) {
        cancel(*row);
    }
}

bool PreparedLoopOwnsRender(const harken::EnginePlayableServiceRow& row, VnVoiceHandle render) noexcept {
    for (auto* bank = row.HasFeatureArrays() ? row.PreparedLoopSound().bank : nullptr;
         bank != nullptr; bank = bank->followingLoopSound.bank) {
        const auto arm = bank->schedules[0].armToken;
        if (arm.renderSlot == static_cast<std::uint32_t>(render) && arm.renderGeneration == render >> 32)
            return true;
    }
    return false;
}

bool RetirePreparedLoopMember(harken::Engine& engine, harken::EnginePlayableServiceRow& row,
    harken::EnginePreparedLoopSound& next, const harken::EnginePlayableMemberRecord& member,
    harken::PlayableTerminalKind terminalKind) noexcept {
    const auto child = member.completion.leafInstance;
    OrdinaryRetirementReservation retiring{engine};
    if (!retiring.Prepare(row, child, terminalKind, &member)) return false;
    auto& source = engine.ordinaryRetiringSources[retiring.slot];
    try { source.queueCurrent = std::make_unique<harken::EngineOrdinaryRetiringSource::QueueCurrent>(); }
    catch (const std::bad_alloc&) {
        harken::detail::RecordCurrentLogicAllocFailure(harken::detail::LogicAllocSite::EngineStorage);
        return false;
    }
    source.queueCurrent->bank = next.bank;
    retiring.Commit(row);
    next = std::exchange(next.bank->followingLoopSound, {});
    return true;
}

bool OrdinaryRootReleaseReady(harken::Engine& engine,
                              harken::EnginePlayableServiceRow& row) noexcept {
    if (!IsOrdinaryContainerStart(row)) return true;
    ServiceOrdinaryRetiringSources(engine);
    const auto terminalKind =
            row.controlReason == harken::PlayableControlReason::StopRequested
                ? harken::PlayableTerminalKind::RequestedStop
                : row.controlReason == harken::PlayableControlReason::ContentRevision
                    ? harken::PlayableTerminalKind::ReplacementReset
                    : (row.controlReason == harken::PlayableControlReason::StartRefused ||
                       row.controlReason == harken::PlayableControlReason::Deadline)
                        ? harken::PlayableTerminalKind::Failure
                        : harken::PlayableTerminalKind::NaturalCompletion;

    while (row.HasFeatureArrays() && row.PreparedLoopSound().bank != nullptr) {
        auto& next = row.PreparedLoopSound();
        const auto* member = engine.FindQueueProgramMember(next.bank, 0);
        if (member == nullptr) return false;
        CancelUnheardPreparedLoopSound(engine, row);
        if (!engine.voices.ReleaseObserved(member->release)) return false;
        harken::TimelineArmObservation observed{};
        const bool observedNow = engine.timelineArms.Observe(member->arm, &observed);
        const bool started = (observedNow && observed.startedBlockSequence != 0) ||
            (member->completion.sourceRender == member->render &&
             harken::Engine::SameOriginalSingleArm(member->completion.sourceStartArm, member->arm) &&
             member->completion.sourceStartedBlockSequence != 0);
        if (next.selection) {
            const auto result = started ? engine.selectionMemory.CommitHead(next.selection)
                : engine.selectionMemory.CancelDelta(next.selection);
            if (result != harken::SelectionMemoryStatusV1::Ok) return false;
            next.selection = {};
        }
        if (!RetirePreparedLoopMember(engine, row, next, *member, terminalKind)) return false;
    }
    if (!row.ordinaryFinalSourceTransferred && row.releaseObserver.Valid()) {
        OrdinaryRetirementReservation transfer{engine};
        if (!transfer.Prepare(row, OrdinaryOutgoingSubtree(
                engine, row, row.rootInstance), terminalKind)) return false;
        transfer.Commit(row);
        row.ordinaryFinalSourceTransferred = true;
        ServiceOrdinaryRetiringSources(engine);
    }
    return std::none_of(engine.ordinaryRetiringSources.begin(),
                        engine.ordinaryRetiringSources.end(),
        [&](const harken::EngineOrdinaryRetiringSource& source) {
            return source.root == row.rootInstance;
        });
}

bool OrdinaryOwnsCompletionBinding(
    const harken::Engine& engine, const harken::EnginePlayableServiceRow& row,
    VnVoiceHandle render, const harken::CompletionMutationBinding& binding) noexcept {
    if (!IsOrdinaryContainerStart(row)) return false;
    const auto matches = [&](VnVoiceHandle expectedRender,
                             harken::OccurrenceToken occurrence,
                             const harken::KnownCompletionPredicateV1& completion) {
        harken::CompletionOwnerRef owner{};
        return render == expectedRender &&
            completion.owner.kind != harken::CompletionOwnerKind::None &&
            harken::SameCompletionMutationBinding(
                binding, {occurrence, completion.owner}) &&
            engine.timelineOccurrences.CaptureCompletionOwner(occurrence, &owner) &&
            harken::SameCompletionOwner(owner, completion.owner);
    };
    for (const auto& source : engine.ordinaryRetiringSources) {
        if (!source.committed || source.root != row.rootInstance) continue;
        auto resource = source.firstLeafResource;
        for (std::uint32_t count = 0; count < source.leafCount; ++count) {
            const auto& leaf = engine.ordinaryRetiringLeaves[resource];
            if (matches(leaf.render, leaf.occurrence, leaf.completion)) return true;
            resource = leaf.nextResource;
        }
    }
    if (row.containerLoopOwnsScheduleResources) {
        for (std::uint32_t index = 0; index < row.scheduleLeafCount; ++index) {
            const auto& member = engine.ReadLogicalPlayableMember(row.scheduleStorageBase + index);
            if (matches(member.render, member.occurrence, member.nativeCompletion)) return true;
        }
    }
    return false;
}

bool OrdinaryOwnsRetiringRender(const harken::Engine& engine,
                                const harken::EnginePlayableServiceRow& row,
                                VnVoiceHandle render) noexcept {
    for (const auto& source : engine.ordinaryRetiringSources) {
        if (!source.committed || source.root != row.rootInstance) continue;
        auto resource = source.firstLeafResource;
        for (std::uint32_t count = 0; count < source.leafCount; ++count) {
            const auto& leaf = engine.ordinaryRetiringLeaves[resource];
            if (leaf.render == render) return true;
            resource = leaf.nextResource;
        }
    }
    return false;
}

bool ReleaseContainerLoopScheduleResources(
    harken::Engine& engine, harken::EnginePlayableServiceRow& row,
    std::uint64_t observedAudioSequence) noexcept {
    if (!row.containerLoopOwnsScheduleResources) return true;
    const std::size_t memberBase = row.scheduleStorageBase;
    const std::uint32_t count = row.scheduleLeafCount;
    if (count == 0 || memberBase + count > engine.PlayableMemberCount()) {
engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
        return false;
    }
    bool mirrorsCleared = true;
    for (std::uint32_t index = 0; index < count; ++index) {
        auto* member = engine.FindLogicalPlayableMember(memberBase + index);
        if (member == nullptr) return false;
        const auto renderOwner = engine.ledger.OwnerForRender(member->render);
        auto& completion = member->nativeCompletion;
        if (completion.owner.kind == harken::CompletionOwnerKind::None) continue;
        if (!renderOwner.live ||
            engine.ledger.ClearCompletionMutationExact(
                renderOwner.ledgerSlot,
                {member->occurrence, completion.owner})) {
            completion = {};
        } else {
            mirrorsCleared = false;
        }
    }
    if (!mirrorsCleared) return false;
    if (row.containerLoopCompositeOwner.Valid() &&
        !engine.compositeCompletionOwners.Release(
            row.containerLoopCompositeOwner, engine.timelineOccurrences,
            observedAudioSequence)) {
        return false;
    }
    row.containerLoopCompositeOwner = {};
    for (std::uint32_t index = 0; index < count; ++index) {
        const auto& member = engine.ReadLogicalPlayableMember(memberBase + index);
        (void)engine.timelinePlanner.CompleteRollingAbort(member.arm);
        (void)DropTimelineArm(engine, member.arm, observedAudioSequence);
    }
    bool occurrencesReleased = true;
    for (std::uint32_t index = 0; index < count; ++index) {
        auto& occurrence = engine.MutableLogicalPlayableMember(memberBase + index).occurrence;
        occurrencesReleased = TryReleaseOccurrenceAfterFence(
                                  engine, occurrence,
                                  observedAudioSequence) &&
            occurrencesReleased;
    }
    occurrencesReleased = TryReleaseOccurrenceAfterFence(
                              engine, row.containerLoopOccurrence,
                              observedAudioSequence) &&
        occurrencesReleased;
    if (!occurrencesReleased) return false;
    row.containerLoopOwnsScheduleResources = false;
    return true;
}

bool RetirePlayableInstanceTree(harken::Engine& engine,
                                harken::PlayableInstanceHandle handle,
                                harken::PlayableTerminalKind terminalKind) noexcept {
#if HARKEN_ENGINE_DEV
    // The timeline pass observes playback in frame order. A settled root has
    // no descendants and no remaining events to capture before slot reuse.
    if (!engine.playableInstances.RootSoundPlaybackObserved(handle))
        ObservePlayablePlayback(engine);
#endif
    const auto retire = [&](auto& source) {
        source.retiring = true;
        if (terminalKind == harken::PlayableTerminalKind::RequestedStop)
            source.ownerResult = harken::SourceTerminalKind::Stop;
        else if (terminalKind == harken::PlayableTerminalKind::Failure)
            source.ownerResult = harken::SourceTerminalKind::ProducerFailure;
        else if (terminalKind != harken::PlayableTerminalKind::NaturalCompletion)
            source.ownerResult = harken::SourceTerminalKind::Cancelled;
    };
    const auto view = engine.playableInstances.Classify(handle);
    if (view.live && view.kind == harken::PlayableKind::Sound && !view.firstChild) {
        // Source terminal storage is keyed by the exact leaf instance slot.
        const auto slot = engine.playableInstances.SourceRetirementSlot(handle);
        auto* source = engine.sourceTerminals.At(slot);
        if (source && source->occupied && source->leaf == handle) retire(*source);
    } else {
        for (std::uint32_t cursor = 0;;) {
            const auto token = engine.sourceTerminals.NextOccupied(&cursor);
            if (!token.Valid()) break;
            auto& source = *engine.sourceTerminals.At(token.slot);
            if (IsPlayableDescendant(engine, source.leaf, handle)) retire(source);
        }
    }
    // The complete real retirement call ends the native self-loan hold. It
    // then repeats every existing child, Source, unlink and foreign-loan gate.
    ReleaseSubtreeRetirementHolds(engine, handle);
    const bool retired = harken::PlayableTreeExecutor::RetirePlayableTreeBottomUp(
        engine.playableInstances, engine.containerPlayback, handle, terminalKind);
    if (retired) engine.ServiceOriginalSingleRetiredInstallations();
    return retired;
}

harken::EnginePlayableServiceRow* FindScheduleAggregateService(
    harken::Engine& engine, harken::PlayableInstanceHandle instance) noexcept {
    for (std::uint32_t cursor = 0; auto* row = engine.NextOccupiedPlayableService(&cursor);) {
        if (row->scheduleAggregate != nullptr && row->ownerInstance == instance &&
            row->rootInstance == instance && row->InvocationValid()) return row;
    }
    return nullptr;
}

harken::EngineScheduleAggregateChild* FindDirectScheduleAggregateChild(
    harken::EnginePlayableServiceRow& aggregate,
    harken::PlayableInstanceHandle instance, std::uint64_t epoch,
    std::uint32_t stableLeafOrdinal) noexcept {
    harken::EngineScheduleAggregateChild* found = nullptr;
    const auto accept = [&](harken::EngineScheduleAggregateChild& child) {
        if (child.service.owner != instance || child.service.epoch != epoch) return true;
        if (found != nullptr) return false;
        found = &child;
        return true;
    };
    if (stableLeafOrdinal != 0 && aggregate.scheduleAggregate != nullptr &&
        aggregate.scheduleAggregate->ordinary == nullptr &&
        aggregate.scheduleTerminalChild == nullptr && aggregate.scheduleVariableChildren == nullptr &&
        (aggregate.root.kind == harken::PlayableKindV1::Track ||
         aggregate.root.kind == harken::PlayableKindV1::Segment)) {
        // Native clip ordinals are one-based positions within each immutable
        // batch. Reuse that navigation; the caller still validates service identity.
        const auto atOrdinal = [&](auto& children) noexcept {
            return stableLeafOrdinal > children.size() || accept(children[stableLeafOrdinal - 1u]);
        };
        auto& state = *aggregate.scheduleAggregate;
        if (!atOrdinal(state.children)) return nullptr;
        if (state.music != nullptr)
            for (auto& batch : state.music->batches)
                if (!atOrdinal(batch->children)) return nullptr;
        if (state.trackRepeat != nullptr)
            for (auto& batch : state.trackRepeat->batches)
                if (!atOrdinal(batch->children)) return nullptr;
        if (found != nullptr) return found;
    }
    if (aggregate.scheduleAggregate != nullptr) {
        if (!aggregate.scheduleAggregate->VisitChildren(accept)) return nullptr;
    }
    if (aggregate.scheduleTerminalChild != nullptr && !accept(*aggregate.scheduleTerminalChild)) return nullptr;
    if (aggregate.scheduleVariableChildren != nullptr) {
        for (auto& child : *aggregate.scheduleVariableChildren)
            if (!accept(child)) return nullptr;
    }
    return found;
}

bool RecordScheduleAggregateOutcome(
    harken::EngineScheduleAggregateChild& child,
    const harken::PlayableTerminalOutcome& outcome,
    harken::PlayableControlReason reason) noexcept {
    if (outcome.kind == harken::PlayableTerminalKind::None ||
        (outcome.kind == harken::PlayableTerminalKind::NaturalCompletion &&
         outcome.naturalCompletionOrdinal == 0)) return false;
    if (child.logicalComplete) {
        return child.outcome.kind == outcome.kind &&
            child.outcome.resultCode == outcome.resultCode &&
            child.outcome.reasonCode == outcome.reasonCode &&
            child.outcome.naturalCompletionOrdinal == outcome.naturalCompletionOrdinal;
    }
    child.outcome = outcome;
    child.reason = reason;
    child.logicalComplete = true;
    return true;
}

bool MatchesPrivateScheduleSuccessorIdentity(
    harken::Engine& engine, const harken::EnginePlayableServiceRow& row,
    const harken::EnginePlayableServiceRow& parent,
    const harken::EngineActionPlayScratch* scratch) noexcept {
    if (scratch != nullptr && scratch->pendingScheduleChild != nullptr) {
        if (scratch->initialForestPublication && !IsInitialQueueRootForest(engine, *scratch) &&
            !IsScheduleSourceNativeForest(engine, *scratch) &&
            (!scratch->nativeEntryForestRoot || !scratch->nativeEntryDomain ||
             scratch->queueSignalEntryOwner.Valid() ||
             scratch->initialNativeForestOwner.slot != scratch->continuationScheduleAttempt.slot ||
             scratch->initialNativeForestOwner.generation != scratch->continuationScheduleAttempt.generation ||
             !harken::Engine::SameSelectionServiceReference(scratch->nativeEntrySeedService,
                 scratch->continuationService) ||
             engine.ResolvePlayableService(scratch->nativeEntrySeedService) != &parent ||
             parent.nativeEntryDependency == nullptr ||
             parent.nativeEntryDependency->coordinatorPin.Owner() != &engine.decisions ||
             !SameCanonicalDecision(parent.nativeEntryDependency->coordinatorPin.Token(),
                 parent.nativeEntryDependency->entry.coordinator) ||
             !MatchesNativeEntryDependency(engine, *parent.nativeEntryDependency, parent))) return false;
        if (!scratch->directExecution || !scratch->continuationExecution ||
            scratch->queueFutureExecution || scratch->row != &row ||
            FindFrontierAttempt(engine, scratch->continuationScheduleAttempt) != scratch ||
            !MatchesPendingScheduleEntryParent(engine, *scratch, parent) ||
            scratch->continuationScheduleChild == nullptr || !row.InvocationValid() ||
            !harken::Engine::SameSelectionServiceReference(row.parentService, scratch->continuationService) ||
            row.invocation != parent.invocation || row.invocationGeneration != parent.invocationGeneration ||
            !engine.playablePartitions.Owns(row.partition, row.identity) ||
            engine.playablePartitions.Published(row.partition, row.identity)) return false;
        const auto& record = *scratch->continuationScheduleChild;
        const auto actual = engine.playableInstances.Classify(row.ownerInstance);
        return !record.lifecycleOwned && !record.pendingEntry &&
            harken::Engine::SameSelectionServiceReference(record.service, PlayableServiceReference(row)) &&
            engine.ResolvePlayableService(record.service) == &row &&
            (!actual.live || (actual.parent == parent.ownerInstance && actual.scheduleEpoch == row.ownerEpoch));
    }
    if (scratch == nullptr || !scratch->directExecution || !scratch->continuationExecution ||
        !scratch->initialForestPublication || scratch->queueFutureExecution ||
        scratch->row != &row ||
        ((scratch->variableControl || scratch->variableControlCommitted) &&
            (!parent.queueMode || !scratch->initialQueueSignalAdmission ||
             !scratch->queueSignalEntryOwner.Valid() ||
             FindFrontierAttempt(engine, scratch->queueSignalEntryOwner) != scratch ||
             !harken::Engine::SameSelectionServiceReference(
                 scratch->initialQueueSignalAdmission->service, scratch->continuationService))) ||
        FindFrontierAttempt(engine, scratch->continuationScheduleAttempt) != scratch ||
        scratch->continuationScheduleChild == nullptr || !row.InvocationValid() ||
        !parent.InvocationValid() || (!parent.queueMode && !parent.variableControlInstance.Valid()) ||
        engine.ResolvePlayableService(scratch->continuationService) != &parent ||
        !engine.playablePartitions.Owns(scratch->continuationPartition, parent.identity) ||
        scratch->continuationPartition.slot != parent.partition.slot ||
        scratch->continuationPartition.generation != parent.partition.generation ||
        scratch->continuationParentSnapshot.instance != parent.ownerInstance ||
        scratch->continuationParentSnapshot.expectedScheduleEpoch != parent.ownerEpoch ||
        !harken::Engine::SameSelectionServiceReference(row.parentService, scratch->continuationService) ||
        row.invocation != parent.invocation || row.invocationGeneration != parent.invocationGeneration ||
        !engine.playablePartitions.Owns(row.partition, row.identity) ||
        engine.playablePartitions.Published(row.partition, row.identity)) return false;
    const auto& record = *scratch->continuationScheduleChild;
    if (record.lifecycleOwned || parent.scheduleTerminalChild.get() == &record ||
        !harken::Engine::SameSelectionServiceReference(record.service, PlayableServiceReference(row)) ||
        engine.ResolvePlayableService(record.service) != &row) return false;
    if (parent.scheduleVariableChildren != nullptr)
        for (const auto& published : *parent.scheduleVariableChildren)
            if (&published == &record) return false;
    const auto parentView = engine.playableInstances.Classify(parent.ownerInstance);
    const auto childView = engine.playableInstances.Classify(row.ownerInstance);
    return parentView.live && parentView.kind == harken::PlayableKind::Container &&
        parentView.scheduleEpoch == parent.ownerEpoch &&
        (!childView.live || (childView.parent == parent.ownerInstance &&
            childView.scheduleEpoch == row.ownerEpoch));
}

bool MatchesPrivateScheduleSuccessorPreparation(
    harken::Engine& engine, const harken::EnginePlayableServiceRow& row,
    const harken::EnginePlayableServiceRow& parent,
    const harken::EngineActionPlayScratch* scratch) noexcept {
    if (scratch == nullptr ||
        (scratch->storage.phase != harken::EngineFrontierAttemptPhase::Preparing &&
         scratch->storage.phase != harken::EngineFrontierAttemptPhase::PrivateCommitted) ||
        !MatchesPrivateScheduleSuccessorIdentity(engine, row, parent, scratch)) return false;
    if (scratch->pendingScheduleChild == nullptr && !parent.queueMode) {
        harken::VariableControlInstanceSnapshot controller{};
        if (!engine.variableControlInstances.Capture(parent.variableControlInstance, &controller) ||
            controller.rootInstance != parent.ownerInstance ||
            controller.world != parent.Invocation().worldGeneration ||
            parent.variableControlAcceptedEpoch != parent.ownerEpoch ||
            parent.root.kind != harken::PlayableKindV1::Container ||
            controller.containerStableId != parent.root.stableId ||
            controller.programSemanticFingerprint != parent.root.expectedProgramSemanticFingerprint) return false;
    }
    const auto child = engine.playableInstances.Classify(row.ownerInstance);
    if (child.live) return true;
    const auto& tree = scratch->playableTreeExecutor;
    for (std::size_t index = 0; index < tree.PreparedInstanceCensusCount(); ++index) {
        const auto* token = tree.PreparedInstanceCensusToken(index);
        if (token != nullptr && token->Handle() == row.ownerInstance)
            return engine.playableInstances.OwnsPrepared(*token) &&
                token->ScheduleEpoch() == row.ownerEpoch && token->Parent() == parent.ownerInstance;
    }
    return false;
}

bool MatchesPrivateScheduleSuccessorCancellation(
    harken::Engine& engine, const harken::EnginePlayableServiceRow& row,
    const harken::EnginePlayableServiceRow& parent,
    const harken::EngineActionPlayScratch* scratch) noexcept {
    return scratch != nullptr && scratch->storage.phase == harken::EngineFrontierAttemptPhase::CancelPending &&
        MatchesPrivateScheduleSuccessorIdentity(engine, row, parent, scratch);
}

bool IsTransportResetCancellation(const harken::EnginePlayableServiceRow& row) noexcept {
    return row.phase == harken::EnginePlayableStartPhase::Cancelling &&
        row.controlReason == harken::PlayableControlReason::None && row.InvocationValid() &&
        row.Invocation().actionTerminalReason == harken::ActionTerminalReason::TransportReset;
}

bool ObserveScheduleAggregateChildBeforeRetire(
    harken::Engine& engine, const harken::EnginePlayableServiceRow& row,
    const harken::EngineActionPlayScratch* privateScheduleOwner) noexcept {
    auto* parent = engine.ResolvePlayableService(row.parentService);
    if (parent == nullptr) return true;
    const bool aggregateOwns = parent->scheduleAggregate != nullptr && parent->scheduleAggregate->committed;
    const bool terminalOwns = parent->scheduleTerminalChild != nullptr && parent->scheduleTerminalChild->lifecycleOwned;
    auto* child = FindDirectScheduleAggregateChild(*parent, row.ownerInstance, row.ownerEpoch);
    if (child == nullptr) return (!aggregateOwns && !terminalOwns) ||
        MatchesPrivateScheduleSuccessorCancellation(engine, row, *parent, privateScheduleOwner);
    if (!harken::Engine::SameSelectionServiceReference(child->service, PlayableServiceReference(row))) return false;
    if (!aggregateOwns && !child->lifecycleOwned) return true;
    if (child->logicalComplete) return child->outcome.kind == harken::PlayableTerminalKind::NaturalCompletion ||
        CaptureScheduleSourceFailureOwner(engine, row, *child);
    const auto view = engine.playableInstances.Classify(row.ownerInstance);
    if (view.live && view.parent != parent->ownerInstance) return false;
    if (!view.live && row.phase != harken::EnginePlayableStartPhase::Cancelling) return false;
    auto outcome = view.terminalOutcome;
    if (outcome.kind == harken::PlayableTerminalKind::None) {
        // Cancellation has no Source-natural receipt; preserve its actual terminal cause.
        const bool transportReset = IsTransportResetCancellation(row);
        if (row.controlReason == harken::PlayableControlReason::Natural ||
            (row.controlReason == harken::PlayableControlReason::None && !transportReset)) return false;
        outcome.kind = transportReset ? harken::PlayableTerminalKind::ReplacementReset
            : row.controlReason == harken::PlayableControlReason::StopRequested
            ? harken::PlayableTerminalKind::RequestedStop
            : row.controlReason == harken::PlayableControlReason::ContentRevision
                ? harken::PlayableTerminalKind::ReplacementReset
                : harken::PlayableTerminalKind::Failure;
        outcome.resultCode = transportReset || outcome.kind == harken::PlayableTerminalKind::RequestedStop
            ? VN_OK : VN_RUNTIME_RECREATE_REQUIRED;
        outcome.reasonCode = static_cast<std::uint32_t>(row.controlReason);
    }
    if (view.live && view.scheduleEpoch != child->service.epoch &&
        row.phase != harken::EnginePlayableStartPhase::Cancelling) return false;
    const auto reason = outcome.kind == harken::PlayableTerminalKind::NaturalCompletion
        ? harken::PlayableControlReason::Natural : row.controlReason;
    const bool recorded = (reason != harken::PlayableControlReason::StartRefused ||
            CaptureScheduleSourceFailureOwner(engine, row, *child)) &&
        RecordScheduleAggregateOutcome(*child, outcome, reason);
    if (recorded) engine.SetPlayableServiceNeedsWork(*parent, true);
    return recorded;
}

bool RetirePlayableRoot(harken::Engine& engine,
                         harken::EnginePlayableServiceRow& row,
                         const harken::EngineActionPlayScratch* privateVariableControlOwner) noexcept {
    if (row.HasFeatureArrays() && row.QueuePayload().nativeTransitionPending) return false;
    if (row.partitionRetiring)
        return privateVariableControlOwner == nullptr ||
            ResetPlayableStartRow(engine, row, privateVariableControlOwner) ==
                PlayableStartResetResult::Released;
    if (row.scheduleAggregate != nullptr && row.scheduleAggregate->committed &&
        !row.scheduleAggregate->ChildrenReleased()) return false;
    if (row.scheduleTerminalChild != nullptr && row.scheduleTerminalChild->lifecycleOwned &&
        (!row.scheduleTerminalChild->resourcesReleased || !row.scheduleTerminalChild->naturalClipDeadline.Empty() ||
         !row.scheduleTerminalChild->sourceExits.empty() || !row.scheduleTerminalChild->QueueCompletionReleased()))
        return false;
    if (row.scheduleVariableChildren != nullptr) {
        for (const auto& child : *row.scheduleVariableChildren)
            if (child.lifecycleOwned && (!child.resourcesReleased || !child.naturalClipDeadline.Empty() ||
                !child.sourceExits.empty() || !child.QueueCompletionReleased()))
                return false;
    }
    if (!ObserveScheduleAggregateChildBeforeRetire(engine, row, privateVariableControlOwner)) {
        engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
        return false;
    }
    if (!OrdinaryRootReleaseReady(engine, row)) return false;
    // Child services retain their tree until source tickets and storage fences are released.
    if (!row.IsStandaloneSound()) {
        for (const auto& child : engine.playableServices) {
            if (child.ordinaryLifecycleOwned && !child.variableControlInstance.Valid() &&
                !child.partitionRetiring && engine.ResolvePlayableService(child.parentService) == &row) return false;
        }
    }
    const bool publicOwner = !row.parentService.Valid();
    const harken::PlayableInstanceHandle treeRoot =
        publicOwner && row.Invocation().schedulePublicRoot != 0
            ? row.Invocation().schedulePublicRoot
            : publicOwner && row.Invocation().variableControlOuterRootInstance != 0
            ? row.Invocation().variableControlOuterRootInstance
            : row.rootInstance;
    const harken::PlayableInstanceView owner =
        engine.playableInstances.Classify(treeRoot);
    harken::PlayableRetirementObserver stopObserver{};
    bool retired = !owner.live;
    if (owner.live) {
        (void)engine.playableInstances.AdvanceLifecycle(
            treeRoot, harken::PlayableLifecycle::LogicalComplete);
        (void)engine.playableInstances.AdvanceLifecycle(
            treeRoot, harken::PlayableLifecycle::AudibleRetiring);
        if (publicOwner) (void)engine.playableInstances.CaptureRetirementObserver(
            treeRoot, &stopObserver);
        const harken::PlayableTerminalKind terminalKind =
            IsTransportResetCancellation(row) ? harken::PlayableTerminalKind::ReplacementReset
            : row.controlReason == harken::PlayableControlReason::StopRequested
                ? harken::PlayableTerminalKind::RequestedStop
                : row.controlReason == harken::PlayableControlReason::
                          ContentRevision
                      ? harken::PlayableTerminalKind::ReplacementReset
                      : (row.controlReason == harken::PlayableControlReason::StartRefused ||
                         row.controlReason == harken::PlayableControlReason::Deadline)
                            ? harken::PlayableTerminalKind::Failure
                            : harken::PlayableTerminalKind::NaturalCompletion;
        (void)RetirePlayableInstanceTree(engine, treeRoot, terminalKind);
        retired = !engine.playableInstances.Classify(treeRoot).live;
#if defined(HARKEN_TEST_CORE_INJECTION)
        if (retired && publicOwner && engine.playableRetirementHookForTest != nullptr)
            engine.playableRetirementHookForTest(row, treeRoot, terminalKind, engine.playableRetirementContextForTest);
#endif
    }
    if (!retired) {
        return false;
    }
    // The tree can retire before its bound VariableControl side releases.
    // Keep the public notification until that cleanup succeeds on reentry.
    if (publicOwner && stopObserver.actionFiring != 0)
        row.Invocation().pendingStopRetirement = stopObserver;
    // The VariableControl row is released only after the complete playable
    // subtree has retired.  This keeps its root authority valid while child
    // schedules and tails are being invalidated.
    if (!ReleaseVariableControlStart(engine, row,
            privateVariableControlOwner)) return false;
    if (row.ordinaryStartTransaction.Valid() &&
        PlayableMemberStorageHasReaders(engine, row))
        return false;
    if (publicOwner &&
        row.Invocation().actionTerminalReason == harken::ActionTerminalReason::None) {
        switch (row.controlReason) {
        case harken::PlayableControlReason::None:
        case harken::PlayableControlReason::Natural:
        case harken::PlayableControlReason::StopRequested:
            row.Invocation().actionTerminalResult = VN_OK;
            row.Invocation().actionTerminalReason = harken::ActionTerminalReason::Natural;
            break;
        case harken::PlayableControlReason::MediaMissing:
            row.Invocation().actionTerminalResult = VN_BAD_STREAM_FILE;
            row.Invocation().actionTerminalReason =
                harken::ActionTerminalReason::MediaNotReady;
            break;
        case harken::PlayableControlReason::ContentRevision:
            row.Invocation().actionTerminalResult = VN_UNKNOWN_ID;
            row.Invocation().actionTerminalReason = harken::ActionTerminalReason::TargetGone;
            break;
        case harken::PlayableControlReason::StartRefused:
            row.Invocation().actionTerminalResult = VN_RUNTIME_RECREATE_REQUIRED;
            row.Invocation().actionTerminalReason =
                harken::ActionTerminalReason::RuntimeError;
            break;
        case harken::PlayableControlReason::Deadline:
            row.Invocation().actionTerminalResult = VN_BACKPRESSURE;
            row.Invocation().actionTerminalReason = harken::ActionTerminalReason::Deadline;
            break;
        }
    }
    if (publicOwner && retired && row.Invocation().actionFiring != 0 &&
        !row.playableNotificationDone) {
        if (!engine.actionFirings.CompletePlayable(
                row.Invocation().actionFiring, row.Invocation().actionExecutionOrdinal,
                row.Invocation().actionTerminalResult,
                row.Invocation().actionTerminalReason)) {
            engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
            return false;
        }
        row.playableNotificationDone = true;
    }
    if (publicOwner && row.Invocation().pendingStopRetirement.actionFiring != 0) {
        const auto pending = row.Invocation().pendingStopRetirement;
        if (!engine.actionFirings.CompleteAuthoredStop(
                pending.actionFiring, pending.actionExecutionOrdinal)) {
engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
        } else row.Invocation().pendingStopRetirement = {};
    }
    if (engine.playablePartitions.Published(row.partition, row.identity)) {
        row.partitionRetiring = engine.playablePartitions.BeginRetirement(
            row.partition, row.identity, engine.mixer.BlocksRendered());
        if (!row.partitionRetiring) engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
    } else {
        if (ResetPlayableStartRow(engine, row, privateVariableControlOwner) !=
            PlayableStartResetResult::Released)
            return false;
    }
    return true;
}

bool NaturalClipServiceOwnerCurrent(
    harken::Engine& engine, const harken::EnginePlayableServiceRow& service) noexcept {
    if (engine.ResolvePlayableService(PlayableServiceReference(service)) != &service) return false;
    const auto view = engine.playableInstances.Classify(service.ownerInstance);
    // The issued service retains the original prepared owner's accepted epoch.
    return view.live ? view.scheduleEpoch == service.ownerEpoch
                     : engine.playableInstances.IsPrepared(service.ownerInstance);
}

bool TryResolveScheduleAggregateChild(
    harken::Engine& engine, const harken::EnginePlayableServiceRow& row,
    harken::EngineScheduleAggregateChild** outChild,
    harken::EnginePlayableServiceRow** outAggregate,
    const harken::EngineActionPlayScratch* privateScheduleOwner) noexcept {
    if (outChild == nullptr || outAggregate == nullptr) return false;
    *outChild = nullptr;
    *outAggregate = nullptr;
    const auto* current = &row;
    for (std::size_t depth = 0; depth < engine.playableServices.size(); ++depth) {
        if (!NaturalClipServiceOwnerCurrent(engine, *current)) return false;
        if (!current->parentService.Valid())
            return harken::Engine::SameSelectionServiceReference(current->parentService, {});
        auto* parent = engine.ResolvePlayableService(current->parentService);
        if (parent == nullptr || !NaturalClipServiceOwnerCurrent(engine, *parent) ||
            parent->invocation != row.invocation ||
            parent->invocationGeneration != row.invocationGeneration) return false;
        if (parent->scheduleAggregate != nullptr || parent->scheduleTerminalChild != nullptr ||
            parent->scheduleVariableChildren != nullptr) {
            harken::EngineScheduleAggregateChild* found = nullptr;
            const auto reference = PlayableServiceReference(*current);
            const auto accept = [&](harken::EngineScheduleAggregateChild& child) {
                if (!harken::Engine::SameSelectionServiceReference(child.service, reference)) return true;
                if (found != nullptr) return false;
                found = &child;
                return true;
            };
            if (parent->scheduleAggregate != nullptr) {
                if (!parent->scheduleAggregate->VisitChildren(accept)) return false;
            }
            if (parent->scheduleTerminalChild != nullptr && !accept(*parent->scheduleTerminalChild))
                return false;
            if (parent->scheduleVariableChildren != nullptr) {
                for (auto& child : *parent->scheduleVariableChildren) {
                    // A reused owner must not conceal a stale typed service identity.
                    if (child.service.owner == reference.owner &&
                        !harken::Engine::SameSelectionServiceReference(child.service, reference)) return false;
                    if (!accept(child)) return false;
                }
            }
            if (found == nullptr && privateScheduleOwner != nullptr &&
                MatchesPrivateScheduleSuccessorPreparation(engine, *current, *parent, privateScheduleOwner))
                found = privateScheduleOwner->continuationScheduleChild.get();
            if (found != nullptr) {
                *outChild = found;
                *outAggregate = parent;
                return true;
            }
            // Aggregate and wrapper records cover every direct service edge.
            // Variable records cover only typed Track/Segment branches; native
            // siblings continue through the actual parent to inherit its clip.
            if (parent->scheduleAggregate != nullptr || parent->scheduleTerminalChild != nullptr) return false;
        }
        current = parent;
    }
    return false;
}

bool PrepareInheritedSourceExits(harken::Engine& engine, const harken::EnginePlayableServiceRow& service,
    VnVoiceHandle voice, harken::VoiceReleaseObserver release,
    const harken::EngineActionPlayScratch* privateScheduleOwner) noexcept {
    const auto* current = &service;
    try {
        for (std::size_t depth = 0; current != nullptr && depth < engine.playableServices.size(); ++depth) {
            harken::EngineScheduleAggregateChild* child = nullptr;
            harken::EnginePlayableServiceRow* parent = nullptr;
            if (!TryResolveScheduleAggregateChild(engine, *current, &child, &parent, privateScheduleOwner)) return false;
            if (child == nullptr) return true;
            for (auto& exit : child->sourceExits) {
                if (engine.decisions.ReadFrontierSliceDependency(exit->control.dependency) ==
                    harken::FrontierSliceDependencyStatus::Rejected) continue;
                auto binding = std::make_unique<harken::EngineSourceExit::Voice>();
                binding->binding.source = &exit->control;
                binding->binding.renderSlot = static_cast<std::uint32_t>(voice);
                binding->binding.renderGeneration = static_cast<std::uint32_t>(voice >> 32);
                binding->release = release;
                binding->binding.release = release;
                exit->voices.push_back(std::move(binding));
                if (!engine.voices.PrepareSourceExit(voice, exit->voices.back()->binding)) return false;
            }
            current = parent;
        }
    } catch (const std::bad_alloc&) { harken::detail::RecordCurrentLogicAllocFailure(harken::detail::LogicAllocSite::EngineStorage); return false; }
    return current == nullptr;
}

bool MusicSourceExitDue(harken::Engine& engine, const harken::EngineSourceExit& exit,
    std::uint64_t observed) noexcept {
    return exit.control.stop && !exit.cancellationAccepted &&
        observed >= exit.control.stopFrame / engine.config.blockFrames +
            (exit.control.stopFrame % engine.config.blockFrames != 0) &&
        engine.decisions.ReadFrontierSliceDependency(exit.control.dependency) ==
            harken::FrontierSliceDependencyStatus::Applied;
}

// A following transition can outlive the page ring. Once the pinned Decision
// records consumption it no longer needs that page. Release still checks the
// original audio reader fence, and the Decision stays pinned until retirement.
static void ReleaseConsumedQueuePages(harken::Engine& engine, harken::EngineSourceExit& exit,
    std::uint64_t observed) noexcept {
    if (exit.reader.Valid() &&
        engine.decisions.ReadFrontierSliceDependency(exit.control.dependency) ==
            harken::FrontierSliceDependencyStatus::Applied)
        (void)exit.reader.Release(observed);
    if (!exit.sourceAdmissionReader.Valid() || !exit.sourceAdmissionLifetime.Valid()) return;
    const auto& admission = exit.sourceAdmissionReader.Identity();
    const auto token = exit.sourceAdmissionLifetime.Token();
    harken::DecisionCommittedSnapshot arrived{};
    if (token.slot == admission.decision.slot && token.generation == admission.decision.generation &&
        engine.decisions.CaptureCommitted(token, &arrived) && arrived.consumedSlices > admission.sliceIndex)
        (void)exit.sourceAdmissionReader.Release(observed);
}

void ServiceDueMusicSourceExits(harken::Engine& engine, std::uint64_t observed) noexcept {
    if (!engine.playableServiceWork.Any(harken::RuntimeActivitySet::NextBlock)) return;
    // Stop only the exact outgoing occurrence. Keep descriptors and child
    // records stable here; their ordinary retirement pass owns reclamation.
    bool hasExits = false;
    const auto visit = [&](harken::EnginePlayableServiceRow& parent, auto& child) noexcept {
        hasExits = hasExits || !child.sourceExits.empty();
        for (auto& exit : child.sourceExits) {
            if (exit->queueChain.recorded && exit->queueReceiver.CanRetire())
                ReleaseConsumedQueuePages(engine, *exit, observed);
            if (!MusicSourceExitDue(engine, *exit, observed)) continue;
            const auto& identity = exit->control.source;
            auto* source = engine.ResolvePlayableService({identity.serviceSlot, identity.serviceGeneration},
                identity.child, identity.childEpoch);
            if (source == nullptr) continue;
            if (identity.parent != parent.ownerInstance || identity.parentEpoch != parent.ownerEpoch ||
                !harken::Engine::SameSelectionServiceReference(child.service, PlayableServiceReference(*source)) ||
                !harken::Engine::SameSelectionServiceReference(source->parentService, PlayableServiceReference(parent)) ||
                source->invocation != parent.invocation || source->invocationGeneration != parent.invocationGeneration) {
                engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
                continue;
            }
            const auto status = harken::StopPlayable(engine, source->rootInstance, exit->control.fade ? 0 : 5);
            if (status == harken::PlayableControlStatus::Ok) exit->cancellationAccepted = true;
            else if (status != harken::PlayableControlStatus::Backpressure)
                engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
        }
        return true;
    };
    for (std::uint32_t cursor = 0; auto* parent = engine.NextPlayableServiceSourceExit(&cursor);) {
        hasExits = false;
        if (parent->scheduleTerminalChild != nullptr) visit(*parent, *parent->scheduleTerminalChild);
        if (parent->scheduleAggregate != nullptr)
            parent->scheduleAggregate->VisitChildren([&](auto& child) { return visit(*parent, child); });
        if (parent->scheduleVariableChildren != nullptr)
            for (auto& child : *parent->scheduleVariableChildren) visit(*parent, child);
        if (!hasExits) engine.SetPlayableServiceSourceExits(*parent, false);
    }
}

bool MusicSourceExitRetryPending(harken::Engine& engine, const harken::EnginePlayableServiceRow& row,
    std::uint64_t observed) noexcept {
    std::uint32_t cursor = 0;
    if (!row.parentService.Valid() || engine.NextPlayableServiceSourceExit(&cursor) == nullptr) return false;
    const auto* current = &row;
    for (std::size_t depth = 0; current != nullptr && depth < engine.playableServices.size(); ++depth) {
        harken::EngineScheduleAggregateChild* child = nullptr;
        harken::EnginePlayableServiceRow* parent = nullptr;
        if (!TryResolveScheduleAggregateChild(engine, *current, &child, &parent, nullptr) || child == nullptr) return false;
        for (const auto& exit : child->sourceExits)
            if (MusicSourceExitDue(engine, *exit, observed)) return true;
        current = parent;
    }
    return false;
}

void ServiceSourceExits(harken::Engine& engine, harken::EngineScheduleAggregateChild& child) noexcept {
    const auto completed = engine.mixer.BlocksRendered();
    std::erase_if(child.sourceExits, [&](auto& exit) noexcept {
        if (exit->queueFollowingFiling != nullptr || !exit->queueReceiver.CanRetire()) return false;
        if (!exit->lifetime.Valid())
            return !engine.runtimeRecreateRequired && !exit->reader.Valid() &&
                (!exit->queueChain.sourceReader.Valid() || exit->queueChain.sourceReader.Release(completed)) &&
                (!exit->sourceAdmissionReader.Valid() || exit->sourceAdmissionReader.Release(completed)) &&
                (!exit->sourceAdmissionLifetime.Valid() || exit->sourceAdmissionLifetime.Release());
        const auto status = engine.decisions.ReadFrontierSliceDependency(exit->control.dependency);
        if (status == harken::FrontierSliceDependencyStatus::Pending) return false;
        if (exit->reader.Valid() && !exit->reader.Release(completed)) return false;
        const auto token = exit->lifetime.Token();
        if (engine.decisions.HasFrontierDecisionBinding(token)) return false;
        harken::DecisionCommittedSnapshot snapshot{};
        const bool retired = engine.decisions.CaptureCommitted(token, &snapshot) &&
            snapshot.audioState == harken::AudioGroupState::Retired;
        if (!retired && !engine.decisions.IsCancelled(token)) return false;
        if (exit->queueChain.sourceReader.Valid() && !exit->queueChain.sourceReader.Release(completed)) return false;
        if (exit->sourceAdmissionReader.Valid() && !exit->sourceAdmissionReader.Release(completed)) return false;
        if (exit->sourceAdmissionLifetime.Valid() && !exit->sourceAdmissionLifetime.Release()) return false;
        if (status == harken::FrontierSliceDependencyStatus::Applied && !child.resourcesReleased) return false;
        for (const auto& voice : exit->voices) {
            if (status == harken::FrontierSliceDependencyStatus::Rejected && voice->initial) continue;
            const auto detached = voice->binding.detachedAudioSequence.load(std::memory_order_acquire);
            if (!engine.voices.ReleaseObserved(voice->release) && (detached == 0 || completed <= detached)) return false;
        }
        return exit->lifetime.Release();
    });
}

bool PrepareMusicSourceFade(harken::Engine& engine, const harken::EnginePlayableServiceRow& source,
    const harken::EnginePlayableServiceRow& controller, std::uint64_t start, std::uint64_t end,
    const harken::CurveLUT& curve, bool fade, bool stop,
    std::unique_ptr<harken::EngineSourceExit>& out, std::uint64_t elapsedFrames) noexcept {
    try {
        auto exit = std::make_unique<harken::EngineSourceExit>();
        const auto& entry = controller.frontierLifetimeEntry;
        exit->control.decisions = &engine.decisions;
        exit->control.source = {source.ownerInstance, source.ownerEpoch, controller.ownerInstance, controller.ownerEpoch,
            entry.owner.invocation, entry.owner.invocationEpoch, source.identity.slot, source.identity.generation};
        exit->control.fadeStartFrame = start;
        exit->control.fadeElapsedFrames = elapsedFrames;
        exit->control.stopFrame = end;
        exit->control.fade = fade;
        exit->control.stop = stop;
        exit->control.curve = curve;
        for (std::uint32_t index = 0; index < engine.sourceTerminals.Capacity(); ++index) {
            const auto* terminal = engine.sourceTerminals.At(index);
            if (terminal == nullptr || !terminal->occupied || engine.voices.ReleaseObserved(terminal->release)) continue;
            const auto& resource = terminal->resourceOwner;
            auto* owner = engine.ResolvePlayableService({resource.serviceSlot, resource.serviceGeneration},
                resource.instance, resource.epoch);
            if (owner == nullptr || owner->invocation != source.invocation ||
                owner->invocationGeneration != source.invocationGeneration ||
                !IsPlayableServiceDescendant(engine, *owner, source)) continue;
            auto voice = std::make_unique<harken::EngineSourceExit::Voice>();
            voice->initial = true;
            voice->release = terminal->release;
            voice->binding.release = terminal->release;
            voice->binding.source = &exit->control;
            voice->binding.renderSlot = static_cast<std::uint32_t>(terminal->render);
            voice->binding.renderGeneration = static_cast<std::uint32_t>(terminal->render >> 32);
            exit->initialVoices.push_back(&voice->binding);
            exit->voices.push_back(std::move(voice));
        }
        exit->control.initialVoices = exit->initialVoices;
        out = std::move(exit);
        return true;
    } catch (const std::bad_alloc&) { harken::detail::RecordCurrentLogicAllocFailure(harken::detail::LogicAllocSite::EngineStorage); return false; }
}

std::uint64_t NaturalClipArrangingEpoch(
    harken::Engine& engine, const harken::EnginePlayableServiceRow& service,
    harken::PlayableInstanceHandle arranging) noexcept {
    if (arranging == 0) return 0;
    const auto* current = &service;
    for (std::size_t depth = 0; current != nullptr && depth < engine.playableServices.size(); ++depth) {
        if (!NaturalClipServiceOwnerCurrent(engine, *current)) return 0;
        if (current->ownerInstance == arranging) return current->ownerEpoch;
        if (!current->parentService.Valid()) {
            if (!harken::Engine::SameSelectionServiceReference(current->parentService, {})) return 0;
            break;
        }
        const auto* parent = engine.ResolvePlayableService(current->parentService);
        if (parent == nullptr || parent->invocation != service.invocation ||
            parent->invocationGeneration != service.invocationGeneration) return 0;
        current = parent;
    }
    // A live schedule host can own instance edges without its own service row.
    auto instance = service.ownerInstance;
    for (std::size_t depth = 0; instance != 0 && depth < engine.playableInstances.Capacity(); ++depth) {
        const auto view = engine.playableInstances.Classify(instance);
        if (!view.live) return 0;
        if (instance == arranging) return view.scheduleEpoch;
        instance = view.parent;
    }
    return 0;
}

bool CaptureServiceNaturalClipDeadline(
    harken::Engine& engine, const harken::EnginePlayableServiceRow& service,
    harken::EngineNaturalClipDeadline* out,
    harken::EnginePlayableServiceRow** outAggregate,
    const harken::EngineActionPlayScratch* privateScheduleOwner) noexcept {
    if (out == nullptr) return false;
    *out = {};
    if (outAggregate != nullptr) *outAggregate = nullptr;
    harken::EngineScheduleAggregateChild* child = nullptr;
    harken::EnginePlayableServiceRow* aggregate = nullptr;
    if (!TryResolveScheduleAggregateChild(engine, service, &child, &aggregate, privateScheduleOwner)) return false;
    if (child == nullptr) return true;
    if (outAggregate != nullptr) *outAggregate = aggregate;
    *out = child->naturalClipDeadline;
    if (out->Empty()) return true;
    const auto* key = engine.timelineOccurrences.KeyOf(out->occurrence);
    const auto* content = engine.ResolvePlayableService(child->service);
    return key != nullptr && content != nullptr && out->occurrenceEpoch != 0 &&
        out->arrangingEpoch != 0 && out->frame != UINT64_MAX &&
        engine.timelineOccurrences.ScheduleEpochOf(out->occurrence) == out->occurrenceEpoch &&
        NaturalClipArrangingEpoch(engine, *content, key->arrangingInstance) == out->arrangingEpoch;
}

bool BindNaturalClipDeadline(
    harken::Engine& engine, harken::EnginePlayableServiceRow& service,
    harken::OccurrenceToken occurrence, std::uint64_t endFrame,
    const harken::EngineActionPlayScratch* privateScheduleOwner) noexcept {
    if (endFrame == UINT64_MAX) return false;
    harken::EngineScheduleAggregateChild* child = nullptr;
    harken::EnginePlayableServiceRow* aggregate = nullptr;
    if (!TryResolveScheduleAggregateChild(engine, service, &child, &aggregate, privateScheduleOwner) ||
        child == nullptr || !harken::Engine::SameSelectionServiceReference(
            child->service, PlayableServiceReference(service)) ||
        child->logicalComplete || child->resourcesReleased) return false;
    const auto* key = engine.timelineOccurrences.KeyOf(occurrence);
    if (key == nullptr) return false;
    harken::EngineNaturalClipDeadline deadline{};
    deadline.occurrence = occurrence;
    deadline.occurrenceEpoch = engine.timelineOccurrences.ScheduleEpochOf(occurrence);
    deadline.arrangingEpoch = NaturalClipArrangingEpoch(engine, service, key->arrangingInstance);
    deadline.frame = endFrame;
    if (deadline.occurrenceEpoch == 0 || deadline.arrangingEpoch == 0) return false;
    const auto& previous = child->naturalClipDeadline;
    if (!previous.Empty() &&
        (previous.occurrence.slot != deadline.occurrence.slot ||
         previous.occurrence.generation != deadline.occurrence.generation ||
         previous.occurrenceEpoch != deadline.occurrenceEpoch ||
         previous.arrangingEpoch != deadline.arrangingEpoch || previous.frame != deadline.frame)) return false;
    child->naturalClipDeadline = deadline;
    return true;
}

bool CaptureInheritedNaturalClipDeadline(
    harken::Engine& engine, const harken::EnginePlayableServiceRow* service,
    harken::PlayableInstanceHandle instance, harken::EngineNaturalClipDeadline* out,
    const harken::EngineActionPlayScratch* privateScheduleOwner) noexcept {
    if (out == nullptr) return false;
    *out = {};
    const auto collect = [&](const harken::EngineNaturalClipDeadline& value) {
        if (!value.Empty() && (out->Empty() || value.frame < out->frame)) *out = value;
    };
    if (service != nullptr) {
        const auto* current = service;
        for (std::size_t depth = 0; depth < engine.playableServices.size(); ++depth) {
            harken::EngineNaturalClipDeadline value{};
            harken::EnginePlayableServiceRow* aggregate = nullptr;
            if (!CaptureServiceNaturalClipDeadline(engine, *current, &value, &aggregate, privateScheduleOwner)) return false;
            collect(value);
            if (aggregate == nullptr) return true;
            // The aggregate may itself be the content of an outer clip.
            current = aggregate;
        }
        return false;
    }
    // Use actual live ancestry only; a prepared caller must supply its issued service.
    for (std::size_t depth = 0; instance != 0 && depth < engine.playableInstances.Capacity(); ++depth) {
        const auto view = engine.playableInstances.Classify(instance);
        if (!view.live) return false;
        for (const auto& candidate : engine.playableServices) {
            if (candidate.ownerInstance != instance || candidate.ownerEpoch != view.scheduleEpoch) continue;
            harken::EngineNaturalClipDeadline value{};
            if (!CaptureInheritedNaturalClipDeadline(engine, &candidate, instance, &value, privateScheduleOwner)) return false;
            collect(value);
        }
        instance = view.parent;
    }
    return instance == 0;
}

harken::NaturalClipStartStatus LimitInheritedNaturalClipDuration(
    harken::Engine& engine, const harken::EnginePlayableServiceRow* service,
    harken::PlayableInstanceHandle instance, std::uint64_t onset,
    std::uint64_t* duration,
    const harken::EngineActionPlayScratch* privateScheduleOwner) noexcept {
    if (duration == nullptr) return harken::NaturalClipStartStatus::Invalid;
    harken::EngineNaturalClipDeadline deadline{};
    if (!CaptureInheritedNaturalClipDeadline(engine, service, instance, &deadline, privateScheduleOwner))
        return harken::NaturalClipStartStatus::Invalid;
    if (deadline.Empty()) return harken::NaturalClipStartStatus::Unbounded;
    if (onset >= deadline.frame) return harken::NaturalClipStartStatus::Ended;
    *duration = std::min(*duration, deadline.frame - onset);
    return *duration == 0 ? harken::NaturalClipStartStatus::Ended : harken::NaturalClipStartStatus::WithinClip;
}

bool ReanchorNaturalClipDeadline(
    harken::Engine& engine, harken::EnginePlayableServiceRow& service,
    std::uint64_t oldAnchor, std::uint64_t newAnchor) noexcept {
    harken::EngineScheduleAggregateChild* child = nullptr;
    harken::EnginePlayableServiceRow* aggregate = nullptr;
    if (!TryResolveScheduleAggregateChild(engine, service, &child, &aggregate)) return false;
    if (child == nullptr || !harken::Engine::SameSelectionServiceReference(
            child->service, PlayableServiceReference(service))) return true;
    harken::EngineNaturalClipDeadline deadline{};
    if (!CaptureServiceNaturalClipDeadline(engine, service, &deadline, nullptr)) return false;
    if (deadline.Empty()) return true;
    if (deadline.frame < oldAnchor || deadline.frame - oldAnchor >= UINT64_MAX - newAnchor) return false;
    child->naturalClipDeadline.frame = newAnchor + (deadline.frame - oldAnchor);
    if (aggregate != nullptr) engine.SetPlayableServiceNeedsWork(*aggregate, true);
    return true;
}

harken::PlayableInstanceHandle PublicPlayableInstance(
    const harken::EnginePlayableServiceRow& row) noexcept {
    return row.Invocation().schedulePublicRoot != 0
               ? row.Invocation().schedulePublicRoot
               : row.Invocation().variableControlOuterRootInstance != 0
                   ? row.Invocation().variableControlOuterRootInstance
                   : row.rootInstance;
}

void CatchUpTimelineWindowIfSilent(harken::Engine& engine) noexcept;

void ReleaseAdmissionOccupancyAndRetire(
    harken::Engine& engine,
    harken::EnginePlayableServiceRow& row,
    std::uint64_t observedAudioSequence) noexcept {
    if (!OrdinaryRootReleaseReady(engine, row)) return;
    if (!ReleaseQueueStopOccupancy(engine, row, observedAudioSequence)) return;
    ReleaseVariableControlOccupancy(engine, row, observedAudioSequence);
    if (row.HasFeatureArrays()) {
        (void)TryReleaseOccurrenceAfterFence(
            engine, row.QueuePayload().queueCurrentOccurrence, observedAudioSequence);
        if (row.HasFeatureArrays()) {
            (void)TryReleaseOccurrenceAfterFence(
                engine, row.QueueFiling().queueSuccessorOccurrence, observedAudioSequence);
        }
        (void)TryReleaseOccurrenceAfterFence(
            engine, row.QueuePayload().queueRetiringOccurrence, observedAudioSequence);
        (void)TryReleaseOccurrenceAfterFence(
            engine, row.QueuePayload().queueAbortedSuccessorOccurrence, observedAudioSequence);
    }
    if (!ReleaseContainerLoopScheduleResources(
            engine, row, observedAudioSequence)) {
        return;
    }
    if (row.HasFeatureArrays() && (row.QueuePayload().queueCurrentOccurrence.generation != 0 ||
        (row.HasFeatureArrays() && row.QueueFiling().queueSuccessorOccurrence.generation != 0) ||
        row.QueuePayload().queueRetiringOccurrence.generation != 0 ||
        row.QueuePayload().queueAbortedSuccessorOccurrence.generation != 0)) {
        return;
    }
    if (!row.selectionCommitted) {
        CancelPlayableSelections(engine, row);
    }
    if (RetirePlayableRoot(engine, row)) {
        CatchUpTimelineWindowIfSilent(engine);
    }
}

void CatchUpTimelineWindow(
    harken::Engine& engine, std::uint64_t needFrame,
    const harken::EnginePlayableServiceRow* self) noexcept {
    for (const auto& attempt : engine.actionPlayStorage) {
        const auto& owner = attempt.ordinaryDeferredRollback;
        if (owner.active && !owner.rowReleased &&
            owner.startFrame <= needFrame) return;
    }
    if (engine.timelinePool.WindowEndFrame() > needFrame) {
        return;
    }
    const bool foreignLive = std::any_of(
        engine.playableServices.begin(), engine.playableServices.end(),
        [&](const harken::EnginePlayableServiceRow& candidate) {
            return &candidate != self &&
                   candidate.phase != harken::EnginePlayableStartPhase::Free &&
                   !(candidate.partitionRetiring &&
                     !engine.playableInstances.Classify(candidate.rootInstance).live &&
                     !PlayableMemberStorageHasReaders(engine, candidate));
        });
    if (foreignLive) {
        return;
    }
    const std::uint64_t sequence = engine.mixer.BlocksRendered();
    if (DropLiveScheduleGroupMemberArms(engine, sequence, false, nullptr) !=
        QueueCancellationLeaseStatus::Clear) return;
    engine.timelinePool.DropPreparedOccupancy();
    while (engine.timelinePool.WindowEndFrame() <= needFrame) {
        engine.timelinePool.ConsumerFrontier().store(
            engine.timelinePool.WindowStartQuantum() +
            engine.timelinePool.PageCount());
        const std::uint64_t before = engine.timelinePool.WindowStartFrame();
        (void)engine.timelinePool.Advance();
        if (engine.timelinePool.WindowStartFrame() == before) {
            break;
        }
    }
    engine.timelinePlanner.PublishThrough(
        std::min(needFrame, engine.timelinePool.WindowEndFrame()));
}

void CatchUpTimelineWindowIfSilent(harken::Engine& engine) noexcept {
    const std::uint32_t blockFrames = engine.config.blockFrames;
    const std::uint64_t sequence = engine.mixer.BlocksRendered();
    const std::uint64_t nowFrame =
        blockFrames == 0 || sequence > UINT64_MAX / blockFrames
            ? UINT64_MAX
            : sequence * blockFrames;
    const std::uint64_t leadFrames =
        static_cast<std::uint64_t>(engine.timelinePool.PublishLeadQuanta()) *
        (blockFrames == 0 ? 1u : blockFrames);
    const std::uint64_t futureFrame =
        nowFrame > UINT64_MAX - leadFrames ? UINT64_MAX
                                           : nowFrame + leadFrames;
    const auto needFrame = std::max(futureFrame, engine.timelinePool.PublishCutoffFrame());
    if (engine.timelinePool.WindowEndFrame() > needFrame) return;
    for (const auto& row : engine.playableServices) {
        if (row.phase != harken::EnginePlayableStartPhase::Free &&
            engine.voices.IsAlive(row.renderHandle)) return;
    }
    CatchUpTimelineWindow(engine, needFrame);
}

bool AcceptedVariableControlAlive(
    harken::Engine& engine, harken::EnginePlayableServiceRow& row) noexcept {
    const bool naturalDrain = row.controlReason == harken::PlayableControlReason::Natural &&
        (row.controlLifecycle == harken::PlayableControlLifecycle::LogicalComplete ||
         row.controlLifecycle == harken::PlayableControlLifecycle::AudibleRetiring);
    if (!row.variableControlInstance.Valid() ||
        (!naturalDrain && row.controlLifecycle != harken::PlayableControlLifecycle::Preparing &&
         row.controlLifecycle != harken::PlayableControlLifecycle::Active)) return false;
    harken::VariableControlInstanceSnapshot control{};
    const auto controller = engine.playableInstances.Classify(row.rootInstance);
    bool valid = controller.live && controller.kind == harken::PlayableKind::Container &&
        engine.variableControlInstances.Capture(row.variableControlInstance, &control) &&
        control.rootInstance == row.rootInstance && control.world == row.Invocation().worldGeneration &&
        row.variableControlAcceptedEpoch != 0 &&
        row.variableControlAcceptedEpoch == controller.scheduleEpoch &&
        row.root.kind == harken::PlayableKindV1::Container &&
        control.containerStableId == row.root.stableId &&
        control.programSemanticFingerprint != 0 &&
        (row.root.expectedProgramSemanticFingerprint == 0 ||
         row.root.expectedProgramSemanticFingerprint == control.programSemanticFingerprint);
    const auto publicRoot = PublicPlayableInstance(row);
    auto node = row.rootInstance;
    bool reachedRoot = false;
    for (std::uint32_t step = 0; valid && node != 0 &&
         step < engine.playableInstances.Capacity(); ++step) {
        const auto view = engine.playableInstances.Classify(node);
        if (!view.live) { valid = false; break; }
        const auto* aggregate = FindScheduleAggregateService(engine, node);
        const bool ordinaryAggregate = node != row.rootInstance &&
            view.kind == harken::PlayableKind::Container && aggregate != nullptr &&
            aggregate->scheduleAggregate->ordinary != nullptr &&
            (aggregate->scheduleAggregate->ordinary->mode == static_cast<std::uint8_t>(harken::ContainerModeV1::Random) ||
             aggregate->scheduleAggregate->ordinary->mode == static_cast<std::uint8_t>(harken::ContainerModeV1::Sequence));
        if (view.kind == harken::PlayableKind::Track || view.kind == harken::PlayableKind::Segment || ordinaryAggregate) {
            if (aggregate == nullptr || !aggregate->scheduleAggregate->committed ||
                aggregate->ownerEpoch != view.scheduleEpoch ||
                (view.lifecycle != harken::PlayableLifecycle::Active &&
                 !(naturalDrain && view.terminalOutcome.kind == harken::PlayableTerminalKind::NaturalCompletion &&
                   view.lifecycle >= harken::PlayableLifecycle::LogicalComplete))) {
                valid = false;
                break;
            }
        } else {
            harken::ContainerPlaybackRow playback{};
            if (view.kind != harken::PlayableKind::Container ||
                !engine.containerPlayback.Capture(node, &playback) ||
                playback.expectedScheduleEpoch != view.scheduleEpoch ||
                (node == row.rootInstance &&
                 (playback.mode != static_cast<std::uint8_t>(harken::ContainerModeV1::VariableControl) ||
                  (naturalDrain
                      ? ((playback.phase != harken::ContainerPlaybackPhase::LogicalComplete &&
                          playback.phase != harken::ContainerPlaybackPhase::AudibleRetiring) ||
                         view.terminalOutcome.kind != harken::PlayableTerminalKind::NaturalCompletion ||
                         view.terminalOutcome.naturalCompletionOrdinal == 0)
                      : playback.phase != harken::ContainerPlaybackPhase::Active)))) {
                valid = false;
                break;
            }
        }
        if (node == publicRoot) {
            reachedRoot = row.Invocation().schedulePublicRoot != 0
                ? view.scheduleEpoch == row.Invocation().schedulePublicRootEpoch
                : row.Invocation().variableControlOuterRootInstance == 0 ||
                    view.scheduleEpoch == row.Invocation().variableControlOuterRootEpoch;
            break;
        }
        node = view.parent;
    }
    if (valid && reachedRoot) return true;
    row.controlLifecycle = harken::PlayableControlLifecycle::FailingSourceActive;
    row.controlReason = harken::PlayableControlReason::StartRefused;
    row.phase = harken::EnginePlayableStartPhase::Cancelling;
    WakePlayableServiceTree(engine, row);
    return false;
}

void ReclaimSilentStartOccupancy(harken::Engine& engine) noexcept {
    const std::uint32_t blockFrames = engine.config.blockFrames;
    const std::uint64_t sequence = engine.mixer.BlocksRendered();
    const std::uint64_t nowFrame =
        blockFrames == 0 || sequence > UINT64_MAX / blockFrames
            ? UINT64_MAX
            : sequence * blockFrames;
    for (harken::EnginePlayableServiceRow& row : engine.playableServices) {
        if (row.phase == harken::EnginePlayableStartPhase::Free) {
            continue;
        }
        if (row.parentService.Valid() || row.partitionRetiring || row.scheduleAggregate != nullptr) continue;
        // A filed Action can finish its first voice before control observes
        // the start. Its receipt and any Queue handoff still need settlement.
        if (row.queueTimingPending ||
            (row.phase == harken::EnginePlayableStartPhase::Filed &&
             row.controlLifecycle == harken::PlayableControlLifecycle::Preparing &&
             row.InvocationValid() && row.Invocation().actionFiring != 0)) continue;
        if (row.queueMode &&
            row.controlLifecycle ==
                harken::PlayableControlLifecycle::Active &&
            (row.queueContinuationPrepared || row.queueInstance.Valid())) {
            continue;
        }
        if (row.controlLifecycle == harken::PlayableControlLifecycle::Active) {
            harken::OrdinaryContainerNavigation navigation{};
            if (CaptureOrdinaryContainerNavigation(engine.playableInstances, engine.containerPlayback, row, navigation)) continue;
        }
        if (nowFrame <= row.startFrame) {
            continue;
        }
        if (AcceptedVariableControlAlive(engine, row)) {
            continue;
        }
        bool voiceLive = engine.voices.IsAlive(row.renderHandle);
        const std::size_t base = row.scheduleStorageBase;
        const std::uint32_t span =
            row.variableControlInstance.Valid()
                ? std::max<std::uint32_t>(
                      row.variableControlDiscreteMemberCount,
                      row.variableControlContinuousMemberCount == 0
                          ? 0u
                          : row.variableControlContinuousMemberOffset +
                                row.variableControlContinuousMemberCount)
                : row.scheduleLeafCount;
        for (std::uint32_t index = 0; !voiceLive && index < span; ++index) {
            if (base + index >= engine.PlayableMemberCount()) {
                break;
            }
            voiceLive =
                engine.voices.IsAlive(
                    engine.ReadPlayableMember(base + index).render);
        }
        if (voiceLive) {
            continue;
        }
        ReleaseAdmissionOccupancyAndRetire(engine, row, sequence);
    }
    bool anyVoice = false;
    for (const harken::EnginePlayableServiceRow& row : engine.playableServices) {
        if (row.phase == harken::EnginePlayableStartPhase::Free) {
            continue;
        }
        if (engine.voices.IsAlive(row.renderHandle)) {
            anyVoice = true;
            break;
        }
    }
    if (anyVoice) {
        return;
    }
    const std::uint64_t leadFrames =
        static_cast<std::uint64_t>(engine.timelinePool.PublishLeadQuanta()) *
        (blockFrames == 0 ? 1u : blockFrames);
    const std::uint64_t futureFrame =
        nowFrame > UINT64_MAX - leadFrames ? UINT64_MAX
                                           : nowFrame + leadFrames;
    CatchUpTimelineWindow(
        engine,
        std::max(futureFrame, engine.timelinePool.PublishCutoffFrame()));
}

void FailUnstartedPlayable(harken::Engine& engine,
                           harken::EnginePlayableServiceRow& row) noexcept {
    CancelPlayableSelections(engine, row);
    RetirePlayableRoot(engine, row);
}

} // namespace harken_api
