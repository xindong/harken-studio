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

#include "QueueContinuation.h"
#include "QueuePlayback.h"
#include "VariableControlPlayback.h"
#include "VariableControlReplacement.h"
#include "VariableControlSettlement.h"
#include "../playback/PlaybackCancellation.h"
#include "../playback/PlaybackOperations.h"
#include "../playback/PlaybackRetirement.h"
#include "../playback/PlaybackTypes.h"
#include "../playback/StartPublication.h"

namespace harken_api {

bool BeginVariableSideCleanup(PlaybackVisit& visit,
        harken::DecisionToken decision,
        harken::ArmGroupToken group,
        const harken::TimelineArmToken* memberArms,
        std::uint32_t count,
        bool committed,
        bool& cleanupStarted) noexcept {
    auto& engine = visit.engine;

        if (count == 0 || !committed || cleanupStarted) {
            return true;
        }
        harken::ArmGroupSnapshot snapshot{};
        if (!engine.armGroups.Capture(group, &snapshot) ||
            snapshot.memberCount != count) {
            return false;
        }
        bool observedTombstone = false;
        for (std::uint32_t index = 0; index < count; ++index) {
            harken::TimelineArmObservation member{};
            if (engine.timelineArms.Observe(memberArms[index], &member) &&
                member.state == harken::ArmState::Tombstoned) {
                observedTombstone = true;
            }
        }
        if (snapshot.state != harken::ArmGroupState::Retiring) {
            if (!observedTombstone) return true;
            if (!engine.armGroups.BeginRetire(group)) {
                return false;
            }
        }
        for (std::uint32_t index = 0; index < count; ++index) {
            harken::TimelineArmObservation member{};
            if (engine.timelineArms.Observe(memberArms[index], &member) &&
                member.state == harken::ArmState::Tombstoned) {
                const bool recorded = engine.armGroups.Tombstone(
                    group, memberArms[index],
                    std::max<std::uint64_t>(
                        1u, member.tombstoneAudioSequence));
                if (recorded &&
                    engine.armGroupTombstoneObservationHookForTest != nullptr &&
                    member.tombstoneAudioSequence != 0 &&
                    member.parentGroup.decision.slot == decision.slot &&
                    member.parentGroup.decision.generation ==
                        decision.generation && member.memberIndex == index) {
                    harken::ArmGroupSnapshot exactGroup{};
                    harken::ArmGroupMemberSnapshot exactMember{};
                    if (engine.armGroups.Capture(group, &exactGroup) &&
                        exactGroup.state == harken::ArmGroupState::Retiring &&
                        exactGroup.parent.slot == decision.slot &&
                        exactGroup.parent.generation == decision.generation &&
                        engine.armGroups.CaptureMember(group, index,
                            &exactMember) && exactMember.tombstoned &&
                        exactMember.token.slot == memberArms[index].slot &&
                        exactMember.token.generation ==
                            memberArms[index].generation &&
                        exactMember.token.renderSlot ==
                            memberArms[index].renderSlot &&
                        exactMember.token.renderGeneration ==
                            memberArms[index].renderGeneration)
                        engine.armGroupTombstoneObservationHookForTest(
                            engine, decision, group, memberArms[index],
                            index, member.tombstoneAudioSequence,
                            engine.armGroupTombstoneObservationContextForTest);
                }
            }
        }
        if (!engine.armGroups.Capture(group, &snapshot) ||
            snapshot.state != harken::ArmGroupState::Retiring ||
            snapshot.memberCount != count) {
            return false;
        }
        if (snapshot.tombstonedCount != count) return true;
        harken::DecisionCommittedSnapshot committedDecision{};
        if (!engine.decisions.CaptureCommitted(decision, &committedDecision) ||
            committedDecision.armGroup.slot != group.slot ||
            committedDecision.armGroup.generation != group.generation ||
            snapshot.parent.slot != decision.slot ||
            snapshot.parent.generation != decision.generation) return false;
        // A failed publication may tombstone every original member before
        // audio applies the committed side. Retire its real Pending decision
        // through the normal invalidation contract first.
        if (committedDecision.audioState == harken::AudioGroupState::Pending) {
            const auto disposition = engine.decisions.Invalidate(decision);
            if (disposition == harken::DecisionInvalidationDisposition::DeferredByFrontier)
                return true;
            if (disposition != harken::DecisionInvalidationDisposition::NewlyInvalidated &&
                disposition != harken::DecisionInvalidationDisposition::AlreadyInvalidated)
                return false;
        }
        const auto retirement = engine.decisions.TryRetire(
            decision, snapshot.maxTombstoneSequence);
        if (retirement == harken::DecisionRetirementDisposition::DeferredByFrontier)
            return true;
        if (retirement != harken::DecisionRetirementDisposition::Retired) {
            return false;
        }
        cleanupStarted = true;
        return true;
    }

bool CancelPreparedVariableSide(PlaybackVisit& visit,
        harken::VariableControlInstanceToken instance,
        harken::VariableControlSide side,
        harken::DecisionToken decision,
        harken::ArmGroupToken& group,
        const harken::TimelineArmToken* memberArms,
        std::uint32_t count,
        bool committed,
        bool& cleanupStarted) noexcept {
    auto& engine = visit.engine;
    auto& row = visit.row;

        if (count == 0 || committed || cleanupStarted) {
            return true;
        }
        // Retirement may already own the side while its transient Start
        // arms still await the audio-reader fence in this same block.
        if (!decision.Valid()) return !group.Valid();
        std::array<harken::TimelineArmObservation, 64> members{};
        if (count > members.size()) return false;
        for (std::uint32_t index = 0; index < count; ++index) {
            if (!engine.timelineArms.Observe(
                    memberArms[index], &members[index]) ||
                members[index].state != harken::ArmState::Tombstoned) {
                return true;
            }
        }
        harken::VariableControlInstanceSnapshot instanceSnapshot{};
        if (!row.InvocationValid() || !engine.variableControlInstances.Capture(instance, &instanceSnapshot) ||
            instanceSnapshot.rootInstance != row.ownerInstance ||
            instanceSnapshot.world != row.Invocation().worldGeneration) return false;
        const auto& actualSide = side == harken::VariableControlSide::Discrete
            ? instanceSnapshot.discrete : instanceSnapshot.continuous;
        if (actualSide.decision.slot != decision.slot || actualSide.decision.generation != decision.generation ||
            (actualSide.state != harken::VariableControlSideState::Pending &&
                actualSide.state != harken::VariableControlSideState::Terminal) ||
            (!engine.decisions.IsOpen(decision) && !engine.decisions.IsCancelled(decision))) return false;
        auto& receipt = side == harken::VariableControlSide::Discrete
            ? row.VariableControlDiscreteGroupCancellation() : row.VariableControlContinuousGroupCancellation();
        bool producerCancelledGroup = !group.Valid() && receipt.group.Valid() &&
            receipt.service == row.identity && receipt.partition.slot == row.partition.slot &&
            receipt.partition.generation == row.partition.generation &&
            engine.playablePartitions.Owns(row.partition, row.identity) &&
            receipt.instance.slot == instance.slot && receipt.instance.generation == instance.generation &&
            receipt.side == side && receipt.decision.slot == decision.slot &&
            receipt.decision.generation == decision.generation && receipt.rootInstance == instanceSnapshot.rootInstance &&
            receipt.serviceRootInstance == row.rootInstance &&
            receipt.ownerInstance == row.ownerInstance && receipt.ownerEpoch == row.ownerEpoch &&
            receipt.invocationGeneration == row.invocationGeneration &&
            receipt.world == row.Invocation().worldGeneration && receipt.firing == row.Invocation().actionFiring &&
            receipt.memberCount == count;
        if (!group.Valid() && !producerCancelledGroup) return false;
        harken::ArmGroupSnapshot groupSnapshot{};
        std::array<harken::ArmGroupMemberSnapshot, 64> groupMembers{};
        if (!producerCancelledGroup) {
            if (!engine.armGroups.Capture(group, &groupSnapshot) ||
                groupSnapshot.parent.slot != decision.slot ||
                groupSnapshot.parent.generation != decision.generation ||
                groupSnapshot.memberCount != count || count > groupMembers.size()) return false;
            for (std::uint32_t index = 0; index < count; ++index) {
                if (!engine.armGroups.CaptureMember(group, index, &groupMembers[index]) ||
                    groupMembers[index].token.slot != memberArms[index].slot ||
                    groupMembers[index].token.generation != memberArms[index].generation ||
                    groupMembers[index].token.renderSlot != memberArms[index].renderSlot ||
                    groupMembers[index].token.renderGeneration != memberArms[index].renderGeneration ||
                    members[index].parentGroup.decision.slot != decision.slot ||
                    members[index].parentGroup.decision.generation != decision.generation ||
                    members[index].memberIndex != index) return false;
            }
            const bool noAudioTombstones = std::all_of(members.begin(), members.begin() + count,
                [](const auto& member) { return member.tombstoneAudioSequence == 0; });
            if (noAudioTombstones) {
                // Stop before the first Pump has no published audio fence.
                // Cancel the actual unpublished group rather than inventing one.
                if (receipt.group.Valid() || groupSnapshot.ackedCount != 0 ||
                    groupSnapshot.tombstonedCount != 0 ||
                    (groupSnapshot.state != harken::ArmGroupState::AwaitingAcks &&
                     groupSnapshot.state != harken::ArmGroupState::Ready) ||
                    actualSide.state != harken::VariableControlSideState::Pending ||
                    !engine.decisions.IsOpen(decision) ||
                    engine.decisions.ResolveFrontierActivation(decision) != nullptr ||
                    engine.decisions.HasFrontierDecisionBinding(decision) ||
                    engine.ResolvePlayableService(harken::EnginePlayableServiceReference{
                        row.identity, row.ownerInstance, row.ownerEpoch, row.invocationGeneration}) != &row ||
                    !engine.playablePartitions.Owns(row.partition, row.identity)) return false;
                for (std::uint32_t index = 0; index < count; ++index) {
                    if (groupMembers[index].acked || groupMembers[index].tombstoned ||
                        !engine.timelineArms.HasUnpublishedTombstoneExact(memberArms[index],
                            {decision}, static_cast<std::uint16_t>(index))) return false;
                }
                const harken::EnginePlayableServiceRow::UnpublishedVariableGroupCancellation next{
                    row.identity, row.partition, instance, side, decision, group,
                    instanceSnapshot.rootInstance, row.rootInstance, row.ownerInstance, row.ownerEpoch,
                    row.invocationGeneration, row.Invocation().worldGeneration, row.Invocation().actionFiring, count};
                if (!engine.armGroups.CancelBeforePublication(group)) return false;
                receipt = next;
                group = {};
                producerCancelledGroup = true;
            } else if (std::any_of(members.begin(), members.begin() + count,
                [](const auto& member) { return member.tombstoneAudioSequence == 0; })) {
                return false;
            }
        }
        bool cancelled = producerCancelledGroup ||
            groupSnapshot.state == harken::ArmGroupState::Retiring ||
            engine.armGroups.BeginRetire(group);
        for (std::uint32_t index = 0;
             index < count && cancelled && !producerCancelledGroup;
             ++index) {
            if (groupMembers[index].tombstoned) continue;
            cancelled = engine.armGroups.Tombstone(
                group, memberArms[index],
                members[index].tombstoneAudioSequence);
        }
        if (!cancelled) return false;
        if (!producerCancelledGroup &&
            (!engine.armGroups.Capture(group, &groupSnapshot) ||
                groupSnapshot.state != harken::ArmGroupState::Retiring ||
                groupSnapshot.tombstonedCount != count)) return false;
        const bool sideCancelled = actualSide.state == harken::VariableControlSideState::Terminal ||
            engine.variableControlInstances.CancelSide(
                instance, side, decision);
        if (!sideCancelled) return false;
        const bool decisionCancelled = engine.decisions.IsCancelled(decision) || engine.decisions.Cancel(decision);
        if (!decisionCancelled) {
            return false;
        }
        cleanupStarted = true;
        receipt = {};
        return true;
    }

void ReclaimVariableSides(PlaybackVisit& visit) noexcept {
    auto& engine = visit.engine;
    auto& row = visit.row;
    auto& observedAudioSequence = visit.observedAudioSequence;
    auto& startedRootSound = visit.startedRootSound;

    const auto reclaimVariableSide = [&](
        bool& cleanupStarted,
        harken::DecisionToken& decision,
        harken::ArmGroupToken& group,
        harken::PreparedGroupToken& pages,
        harken::BankVersionToken& bank,
        bool& committed) {
        ReclaimVariableControlSide(
            engine, cleanupStarted, decision, group, pages, bank,
            committed, observedAudioSequence, row.variableControlInstance);
    };
    if (!startedRootSound) {
        reclaimVariableSide(
            row.variableControlDiscreteCleanupStarted,
            row.variableControlDiscreteDecision,
            row.variableControlDiscreteArmGroup,
            row.variableControlDiscretePages,
            row.variableControlDiscreteBank,
            row.variableControlDiscreteDecisionCommitted);
        reclaimVariableSide(
            row.variableControlContinuousCleanupStarted,
            row.variableControlContinuousDecision,
            row.variableControlContinuousArmGroup,
            row.variableControlContinuousPages,
            row.variableControlContinuousBank,
            row.variableControlContinuousDecisionCommitted);
    }
}

RowStep RetireVariableRetargets(PlaybackVisit& visit) noexcept {
    auto& engine = visit.engine;
    auto& row = visit.row;
    auto& observedAudioSequence = visit.observedAudioSequence;
    auto& startedRootSound = visit.startedRootSound;

    if (!startedRootSound && row.variableControlDiscreteRetargetSourceExited &&
        row.variableControlDiscreteRetargetCleanupStarted &&
        (!row.HasFeatureArrays() || (ReclaimCompletedDecisionGroup(engine, row.VariablePayload().variableControlDiscreteRetargetArmGroup,
                                      observedAudioSequence) &&
        TransferDecisionRetirement(engine, row.VariablePayload().variableControlDiscreteRetargetDecision,
            !row.variableControlDiscreteRetargetDecisionCommitted,
            row.VariablePayload().variableControlDiscreteRetargetArmGroup,
            row.VariablePayload().variableControlDiscreteRetargetTransition)))) {
        if (row.HasFeatureArrays()) {
            const auto activeChild = row.variableControlChildCount == 0
                ? harken::PlayableInstanceHandle{}
                : row.variableControlChildInstances[0];
            if (row.VariablePayload().variableControlDiscreteRetargetIncomingChild != 0 &&
                row.VariablePayload().variableControlDiscreteRetargetIncomingChild !=
                    activeChild) {
                const auto* ownedSchedule = FindDirectScheduleAggregateChild(row,
                    row.VariablePayload().variableControlDiscreteRetargetIncomingChild,
                    row.VariablePayload().variableControlDiscreteRetargetIncomingChildEpoch);
                if (ownedSchedule != nullptr && ownedSchedule->lifecycleOwned) {
                    // Return only the cancelled target aliases. Its native service
                    // retains the tree until sources and read fences have returned.
                    const auto offset = row.variableControlDiscreteRetargetReplacement
                        ? row.variableControlDiscreteTransitionOffset : 0u;
                    engine.ClearPlayableMemberReferences(row.scheduleStorageBase + offset,
                        row.VariablePayload().variableControlDiscreteRetargetTargetMemberCount);
                } else {
                    RetirePlayableInstanceTree(engine,
                        row.VariablePayload().variableControlDiscreteRetargetIncomingChild,
                        harken::PlayableTerminalKind::ParentCancellation);
                }
            }
            for (std::uint32_t index = 0;
                 index < row.VariablePayload().variableControlDiscreteRetargetIncomingNestedVariableControlCount;
                 ++index) {
                if (row.VariableControlRetargetIncoming().controllers[index].service.Valid()) {
                    if (!RetireNestedVariableControlService(engine,
                            row.VariableControlRetargetIncoming().controllers[index].service, true)) {
                        engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
                        return RowStep::Abort;
                    }
                    row.VariableControlRetargetIncoming().controllers[index].instance = {};
                    row.VariableControlRetargetIncoming().controllers[index].decision = {};
                    continue;
                }
                if (row.VariableControlRetargetIncoming().controllers[index].instance.Valid()) {
                    (void)engine.variableControlInstances.Release(
                        row.VariableControlRetargetIncoming().controllers[index].instance);
                    row.VariableControlRetargetIncoming().controllers[index].instance = {};
                }
                const auto nestedDecision =
                    row.VariableControlRetargetIncoming().controllers[index].decision;
                if (nestedDecision.Valid()) {
                    if (!RetireNestedVariableControlDecision(engine, nestedDecision)) {
                        engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
                        return RowStep::Abort;
                    }
                    row.VariableControlRetargetIncoming().controllers[index].decision = {};
                }
            }
            row.VariablePayload().variableControlDiscreteRetargetIncomingNestedVariableControlCount =
                0;
            const harken::ContainerProgramViewV3* program =
                ResolveVariableControlProgram(engine, row);
            row.variableControlDiscreteNextEvaluationFrame =
                row.variableControlDiscreteRetargetSuperseded ||
                        row.VariablePayload().variableControlDiscretePendingDesiredOrdinal != 0
                    ? std::max(
                          row.VariablePayload().variableControlDiscreteRetargetFrame,
                          row.VariablePayload().variableControlDiscretePendingDesiredFrame)
                    : program != nullptr &&
                        row.VariablePayload().variableControlDiscreteRetargetFrame <=
                            UINT64_MAX - program->evaluationPeriodFrames
                    ? row.VariablePayload().variableControlDiscreteRetargetFrame +
                          program->evaluationPeriodFrames
                    : 0;
            row.VariablePayload().variableControlDiscreteRetargetDecision = {};
            row.VariablePayload().variableControlDiscreteRetargetTransition = {};
            row.VariablePayload().variableControlDiscreteRetargetTicket = 0;
            row.VariablePayload().variableControlDiscreteRetargetBank = {};
            row.VariablePayload().variableControlDiscreteRetargetArm = {};
            row.VariablePayload().variableControlDiscreteRetargetEnteringArm = {};
            std::ranges::fill(row.DiscreteRetargetStorage().groupArms, harken::TimelineArmToken{});
            row.VariablePayload().variableControlDiscreteRetargetGroupMemberCount = 0;
            row.VariablePayload().variableControlDiscreteRetargetSourceMemberCount = 0;
            row.VariablePayload().variableControlDiscreteRetargetTargetMemberCount = 0;
            row.VariablePayload().variableControlDiscreteRetargetDesiredChildOrdinal = 0;
            row.VariablePayload().variableControlDiscreteRetargetArmGroup = {};
            row.VariablePayload().variableControlDiscreteRetargetPages = {};
            row.VariableControlDiscreteRetargetSlice() = {};
            row.VariablePayload().variableControlDiscreteRetargetFrame = 0;
            row.VariablePayload().variableControlDiscreteRetargetEndFrame = 0;
            row.VariablePayload().variableControlDiscreteRetargetZeroWorkCompletionFrame = 0;
        } else {
            row.variableControlDiscreteNextEvaluationFrame = 0;
        }
        row.variableControlDiscreteRetargetHasZeroWorkCompletion = false;
        row.variableControlDiscreteRetargetPrepared = false;
        row.variableControlDiscreteRetargetDecisionCommitted = false;
        row.variableControlDiscreteRetargetApplied = false;
        row.variableControlDiscreteRetargetCleanupStarted = false;
        row.variableControlDiscreteRetargetSourceExited = false;
        row.variableControlDiscreteRetargetEntering = false;
        row.variableControlDiscreteRetargetReplacement = false;
        row.variableControlDiscreteRetargetSuperseded = false;
        if (row.HasFeatureArrays()) row.VariableControlDiscreteDeferredSupersedeSlice() = {};
        row.variableControlDiscreteDeferredSupersede = false;
    }
    return RowStep::Proceed;
}

RowStep ServiceDiscreteRetarget(PlaybackVisit& visit) noexcept {
    auto& engine = visit.engine;
    auto& row = visit.row;
    auto& observedAudioSequence = visit.observedAudioSequence;
    auto& startedRootSound = visit.startedRootSound;

    if (!startedRootSound && row.variableControlDiscreteRetargetPrepared &&
        row.HasFeatureArrays() && row.VariablePayload().variableControlDiscreteRetargetDecision.Valid()) {
        visit.requirePublication(
            row.VariablePayload().variableControlDiscreteRetargetEndFrame);
        for (std::uint32_t index = 0;
             index < row.VariablePayload().variableControlDiscreteRetargetTargetMemberCount; ++index) {
            const auto logicalSlot = row.scheduleStorageBase + index +
                (row.variableControlDiscreteRetargetReplacement &&
                 !row.variableControlDiscreteRetargetSourceExited
                    ? row.variableControlDiscreteTransitionOffset : 0u);
            std::size_t slot = 0;
            if (!engine.ResolvePlayableMemberSlot(logicalSlot, &slot)) {
                engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
                break;
            }
            visit.requirePublication(engine.ReadPlayableMember(slot).startFrame);
        }
        const bool discreteAlreadySuperseded =
            row.variableControlDiscreteRetargetSuperseded;
        if (!row.variableControlDiscreteRetargetSuperseded &&
            row.controlLifecycle ==
                harken::PlayableControlLifecycle::Active) {
            const auto supersedePendingCut = [&]() {
                if (!row.variableControlDiscreteRetargetDecisionCommitted) {
                    row.variableControlDiscreteRetargetSuperseded = true;
                    return;
                }
                const harken::ScheduleGroupSliceIdentity identity =
                    row.VariableControlDiscreteRetargetSlice();
                harken::SchedulePageGroupView group{};
                if (!engine.timelinePool.ResolveScheduleGroupSliceProducer(
                        identity, &group) || group.lease == nullptr) {
                    engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
                    return;
                }
                const harken::AudioSliceInvalidateDisposition disposition =
                    group.lease->Invalidate(
                        harken::AudioSliceInvalidateReason::Supersede);
                if (disposition == harken::AudioSliceInvalidateDisposition::
                                       DeferredAfterClaim) {
                    return;
                }
                if (disposition == harken::AudioSliceInvalidateDisposition::
                                       AppliedNeedsLifecycle) {
                    return;
                }
                if (disposition == harken::AudioSliceInvalidateDisposition::
                                       InvalidatedReady ||
                    disposition == harken::AudioSliceInvalidateDisposition::
                                       AlreadyInvalidated) {
                    const auto invalidateDecision = [&]() {
                        if (engine.decisions.TryInvalidatePending(
                                row.VariablePayload().variableControlDiscreteRetargetDecision)) {
                            return true;
                        }
                        harken::DecisionCommittedSnapshot snapshot{};
                        return disposition ==
                                   harken::AudioSliceInvalidateDisposition::
                                       AlreadyInvalidated &&
                               engine.decisions.CaptureCommitted(
                                   row.VariablePayload().variableControlDiscreteRetargetDecision,
                                   &snapshot) &&
                               (snapshot.audioState ==
                                    harken::AudioGroupState::Invalidated ||
                                snapshot.audioState ==
                                    harken::AudioGroupState::
                                        PostStartInvalidated);
                    };
                    if (!invalidateDecision()) {
                        engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
                        return;
                    }
                    if (row.VariablePayload().variableControlDiscreteRetargetTransition.Valid() &&
                        !engine.transitionInstances.InvalidateReady(
                            row.VariablePayload().variableControlDiscreteRetargetTransition)) {
                        harken::TransitionInstanceSnapshot snapshot{};
                        if (!engine.transitionInstances.Capture(
                                row.VariablePayload().variableControlDiscreteRetargetTransition,
                                &snapshot) ||
                            snapshot.state !=
                                harken::TransitionAudibleGateState::Invalidated) {
                            engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
                            return;
                        }
                    }
                    row.variableControlDiscreteRetargetSuperseded = true;
                }
            };
            const harken::ContainerProgramViewV3* program =
                ResolveVariableControlProgram(engine, row);
            if (program == nullptr || program->discreteAxisCount == 0 ||
                program->discreteAxisCount > 32) {
            engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
            } else {
                std::array<VnVariableId, 32> variableIds{};
                for (std::uint32_t axis = 0;
                     axis < program->discreteAxisCount; ++axis) {
                    variableIds[axis] =
                        program->discreteAxes[axis].variableId;
                }
                std::uint64_t newestOrdinal = 0;
                std::uint64_t newestFrame = 0;
                bool captured = true;
                for (std::uint32_t axis = 0;
                     axis < program->discreteAxisCount; ++axis) {
                    float value = 0.0f;
                    std::uint64_t ordinal = 0;
                    std::uint64_t requestedFrame = 0;
                    captured = engine.variables.ScheduledValue(
                                   row.variableControlEmitter,
                                   variableIds[axis], UINT64_MAX, &value,
                                   &ordinal, &requestedFrame) &&
                        captured;
                    if (ordinal != 0 &&
                        (requestedFrame > newestFrame ||
                         (requestedFrame == newestFrame &&
                          ordinal > newestOrdinal))) {
                        newestOrdinal = ordinal;
                        newestFrame = requestedFrame;
                    }
                }
                if (!captured) {
                engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
                } else if (newestOrdinal != 0) {
                    if (newestFrame >
                            row.VariablePayload().variableControlDiscretePendingDesiredFrame ||
                        (newestFrame ==
                             row.VariablePayload().variableControlDiscretePendingDesiredFrame &&
                         newestOrdinal >
                             row.VariablePayload().variableControlDiscretePendingDesiredOrdinal)) {
                        row.VariablePayload().variableControlDiscretePendingDesiredOrdinal =
                            newestOrdinal;
                        row.VariablePayload().variableControlDiscretePendingDesiredFrame =
                            newestFrame;
                    }
                    const harken::ScheduleGroupSliceIdentity identity =
                        row.VariableControlDiscreteRetargetSlice();
                    harken::SchedulePageGroupView group{};
                    if (!engine.timelinePool.ResolveScheduleGroupSliceProducer(
                            identity, &group) || group.lease == nullptr) {
                    engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
                    } else {
                        const harken::AudioSliceLeaseSnapshot lease =
                            group.lease->Capture();
                        if (newestFrame <
                                row.VariablePayload().variableControlDiscreteRetargetFrame &&
                            lease.state == harken::AudioSliceState::Ready) {
                            supersedePendingCut();
                        }
                    }
                }
            }
        }
        if (!discreteAlreadySuperseded &&
            row.variableControlDiscreteRetargetSuperseded) {
            return RowStep::Next;
        }
        std::array<harken::TimelineArmObservation,
                   2u * harken::kMaxKnownScheduleLeaves>
            observations{};
        std::array<bool, 2u * harken::kMaxKnownScheduleLeaves>
            memberObserved{};
        const std::uint32_t memberCount =
            row.VariablePayload().variableControlDiscreteRetargetGroupMemberCount;
        bool allObserved = memberCount <= observations.size();
        for (std::uint32_t index = 0; index < memberCount; ++index) {
            memberObserved[index] = engine.timelineArms.Observe(
                row.DiscreteRetargetStorage().groupArms[index],
                &observations[index]);
            allObserved = memberObserved[index] && allObserved;
        }
        if (row.phase == harken::EnginePlayableStartPhase::Cancelling ||
            row.variableControlDiscreteRetargetSuperseded) {
            const auto incoming = row.VariablePayload().variableControlDiscreteRetargetIncomingChild;
            const auto* ownedSchedule = FindDirectScheduleAggregateChild(row, incoming,
                row.VariablePayload().variableControlDiscreteRetargetIncomingChildEpoch);
            if (ownedSchedule != nullptr && ownedSchedule->lifecycleOwned) {
                auto* target = engine.ResolvePlayableService(ownedSchedule->service);
                if (target != nullptr && !target->partitionRetiring &&
                    target->phase != harken::EnginePlayableStartPhase::Cancelling &&
                    engine.playableInstances.Classify(incoming).live &&
                    harken::StopPlayable(engine, incoming, 0) != harken::PlayableControlStatus::Ok)
                    return RowStep::Next;
            }
            bool allTombstoned = memberCount <= observations.size();
            std::uint64_t maxTombstoneSequence = 0;
            for (std::uint32_t index = 0; index < memberCount; ++index) {
                const harken::TimelineArmToken member =
                    row.DiscreteRetargetStorage().groupArms[index];
                (void)AbortTimelineArm(engine, member);
                const bool isControlArm =
                    row.variableControlDiscreteRetargetReplacement
                        ? index < row.
                              VariablePayload().variableControlDiscreteRetargetSourceMemberCount
                        : member.slot ==
                                  row.VariablePayload().variableControlDiscreteRetargetArm.slot &&
                              member.generation ==
                                  row.VariablePayload().variableControlDiscreteRetargetArm.generation &&
                              (!row.VariablePayload().variableControlDiscreteRetargetEnteringArm.Valid() ||
                               member.slot != row.VariablePayload().variableControlDiscreteRetargetEnteringArm.slot ||
                               member.generation !=
                                   row.VariablePayload().variableControlDiscreteRetargetEnteringArm.generation);
                if (!isControlArm) {
                    std::size_t enteringSlot = row.scheduleStorageBase;
                    if (row.variableControlDiscreteRetargetReplacement) {
                        enteringSlot +=
                            (row.variableControlDiscreteRetargetSourceExited ? 0u :
                                row.variableControlDiscreteTransitionOffset) +
                            index - row.
                                VariablePayload().variableControlDiscreteRetargetSourceMemberCount;
                    } else {
                        enteringSlot += index;
                    }
                    std::size_t physicalSlot = 0;
                    if (!engine.ResolvePlayableMemberSlot(enteringSlot, &physicalSlot)) {
                        engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
                        continue;
                    }
                    const VnVoiceHandle render =
                        row.variableControlDiscreteRetargetEntering
                        ? engine.ReadPlayableMember(physicalSlot).render
                        : 0;
                    if (render != 0) {
                        (void)engine.voices.CancelTimelineBinding(
                            static_cast<std::uint32_t>(render),
                            static_cast<std::uint32_t>(render >> 32));
                    }
                }
                (void)engine.timelineArms.Tombstone(
                    member, std::max<std::uint64_t>(1u, observedAudioSequence));
                harken::TimelineArmObservation cancelled{};
                const bool observed = engine.timelineArms.Observe(
                    member, &cancelled);
                std::uint64_t recordedSequence = 0;
                allTombstoned = allTombstoned && (observed
                    ? cancelled.state == harken::ArmState::Tombstoned
                    : CaptureRecordedMemberTombstone(engine, row.VariablePayload().variableControlDiscreteRetargetDecision,
                        row.VariablePayload().variableControlDiscreteRetargetArmGroup, member, &recordedSequence));
                maxTombstoneSequence = std::max(maxTombstoneSequence, recordedSequence);
                if (observed) {
                    maxTombstoneSequence = std::max(
                        maxTombstoneSequence,
                        cancelled.tombstoneAudioSequence);
                    observations[index] = cancelled;
                }
            }
            if (allTombstoned &&
                !row.variableControlDiscreteRetargetCleanupStarted) {
                if (!row.variableControlDiscreteRetargetDecisionCommitted &&
                    !ReleaseServiceFutureBindings(engine, row.VariablePayload().variableControlDiscreteRetargetDecision,
                        observedAudioSequence, row.VariablePayload().variableControlDiscreteRetargetTransition)) return RowStep::Next;
                (void)engine.armGroups.BeginRetire(
                    row.VariablePayload().variableControlDiscreteRetargetArmGroup);
                for (std::uint32_t index = 0;
                     index < memberCount; ++index) {
                    if (observations[index].tombstoneAudioSequence == 0) continue;
                    (void)engine.armGroups.Tombstone(
                        row.VariablePayload().variableControlDiscreteRetargetArmGroup,
                        row.DiscreteRetargetStorage().groupArms[index],
                        observations[index].tombstoneAudioSequence);
                }
                harken::ArmGroupSnapshot retiringGroup{};
                bool retired = engine.armGroups.Capture(
                    row.VariablePayload().variableControlDiscreteRetargetArmGroup,
                    &retiringGroup) &&
                    retiringGroup.state == harken::ArmGroupState::Retiring &&
                    retiringGroup.tombstonedCount == memberCount;
                bool sideCancelled =
                    row.variableControlDiscreteRetargetSuperseded
                        ? engine.variableControlInstances.
                              CancelPreparedSideAndRestoreCommitted(
                                  row.variableControlInstance,
                                  harken::VariableControlSide::Discrete,
                                  row.VariablePayload().variableControlDiscreteRetargetDecision,
                                  row.variableControlDiscreteDecision)
                        : engine.variableControlInstances.CancelSide(
                              row.variableControlInstance,
                              harken::VariableControlSide::Discrete,
                              row.VariablePayload().variableControlDiscreteRetargetDecision);
                if (!sideCancelled &&
                    row.phase ==
                        harken::EnginePlayableStartPhase::Cancelling) {
                    harken::VariableControlInstanceSnapshot snapshot{};
                    sideCancelled =
                        engine.variableControlInstances.Capture(
                            row.variableControlInstance, &snapshot) &&
                        snapshot.discrete.state ==
                            harken::VariableControlSideState::Committed;
                }
                const bool decisionStopped =
                    row.variableControlDiscreteRetargetDecisionCommitted
                        ? engine.decisions.Retire(
                              row.VariablePayload().variableControlDiscreteRetargetDecision,
                              maxTombstoneSequence)
                        : engine.decisions.Cancel(
                              row.VariablePayload().variableControlDiscreteRetargetDecision);
                bool transitionStopped = true;
                if (row.VariablePayload().variableControlDiscreteRetargetTransition.Valid()) {
                    harken::TransitionInstanceSnapshot snapshot{};
                    transitionStopped =
                        engine.transitionInstances.Capture(
                            row.VariablePayload().variableControlDiscreteRetargetTransition,
                            &snapshot);
                    if (transitionStopped &&
                        snapshot.state ==
                            harken::TransitionAudibleGateState::Replaceable) {
                        transitionStopped =
                            engine.transitionInstances.InvalidateReady(
                                row.VariablePayload().variableControlDiscreteRetargetTransition);
                    }
                    transitionStopped = transitionStopped &&
                        engine.transitionInstances.BeginRetire(
                            row.VariablePayload().variableControlDiscreteRetargetTransition,
                            maxTombstoneSequence);
                }
                retired = retired && sideCancelled && decisionStopped &&
                    transitionStopped;
                if (!retired || maxTombstoneSequence == 0) {
                engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
                } else {
                    row.variableControlDiscreteRetargetCleanupStarted =
                        true;
                    row.variableControlDiscreteRetargetSourceExited = true;
                    if (!row.variableControlDiscreteRetargetSuperseded) {
                        const bool discreteCleanup =
                            BeginVariableSideCleanup(visit,
                                row.variableControlDiscreteDecision,
                                row.variableControlDiscreteArmGroup,
                                row.variableControlInitialArms.Discrete().data(),
                                row.variableControlInitialDiscreteMemberCount,
                                row.variableControlDiscreteDecisionCommitted,
                                row.variableControlDiscreteCleanupStarted);
                        const bool continuousCleanup =
                            BeginVariableSideCleanup(visit,
                                row.variableControlContinuousDecision,
                                row.variableControlContinuousArmGroup,
                                row.variableControlInitialArms.Continuous().data(),
                                row.variableControlInitialContinuousMemberCount,
                                row.variableControlContinuousDecisionCommitted,
                                row.variableControlContinuousCleanupStarted);
                        if (!discreteCleanup || !continuousCleanup) {
                        engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
                        }
                    }
                }
            }
            // Stop can arrive after the applied decision began retirement
            // but before handoff finished draining the previous controller.
            if (allTombstoned && row.variableControlDiscreteRetargetCleanupStarted)
                row.variableControlDiscreteRetargetSourceExited = true;
            return RowStep::Next;
        }
        if (!row.variableControlDiscreteRetargetDecisionCommitted) {
            bool ready = allObserved;
            for (std::uint32_t index = 0;
                 index < memberCount && ready; ++index) {
                ready = observations[index].state ==
                            harken::ArmState::Armed &&
                        observations[index].armedCompletionSequence != 0;
            }
            if (!ready) {
                visit.blockAt(row.VariablePayload().variableControlDiscreteRetargetFrame);
            } else {
                bool acknowledged = true;
                for (std::uint32_t index = 0; index < memberCount;
                     ++index) {
                    acknowledged = engine.armGroups.Acknowledge(
                                       row.VariablePayload().variableControlDiscreteRetargetArmGroup,
                                       row.DiscreteRetargetStorage().groupArms[
                                           index],
                                       observations[index].
                                           armedCompletionSequence) &&
                                   acknowledged;
                }
                harken::ArmGroupSnapshot group{};
                acknowledged = acknowledged &&
                    engine.armGroups.Capture(
                        row.VariablePayload().variableControlDiscreteRetargetArmGroup,
                        &group) &&
                    group.state == harken::ArmGroupState::Ready;
                bool published = acknowledged;
                for (std::uint32_t index = 0;
                     index < memberCount && published; ++index) {
                    published = engine.timelineArms.Publish(
                        row.DiscreteRetargetStorage().groupArms[
                            index]);
                }
                harken::DecisionParticipantRef participant{};
                participant.kind =
                    harken::DecisionParticipantKind::Variable;
                participant.slot = row.variableControlInstance.slot;
                participant.generation =
                    row.variableControlInstance.generation;
                harken::DecisionCommitPayload payload{};
                payload.participants = &participant;
                payload.participantCount = 1;
                payload.pages =
                    row.VariablePayload().variableControlDiscreteRetargetPages;
                payload.armGroup =
                    row.VariablePayload().variableControlDiscreteRetargetArmGroup;
                if (!published || !engine.decisions.Commit(
                        row.VariablePayload().variableControlDiscreteRetargetDecision,
                        payload)) {
                engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
                } else {
                    row.variableControlDiscreteRetargetDecisionCommitted =
                        true;
                }
            }
        }
        if (row.variableControlDiscreteRetargetDecisionCommitted) {
            harken::DecisionCommittedSnapshot decision{};
            if (!engine.decisions.CaptureCommitted(
                    row.VariablePayload().variableControlDiscreteRetargetDecision,
                    &decision)) {
            engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
            } else if (decision.audioState ==
                           harken::AudioGroupState::Admitted ||
                       decision.audioState ==
                           harken::AudioGroupState::PostStartInvalidated) {
                if (!row.variableControlDiscreteRetargetApplied && row.variableControlDiscreteRetargetEntering) {
                    const auto cause = MonitorInitialSelectionCause(row, false);
                    for (std::uint32_t index = 0;
                         index < row.VariablePayload().variableControlDiscreteRetargetTargetMemberCount; ++index) {
                        const auto logical = row.scheduleStorageBase + index +
                            (row.variableControlDiscreteRetargetReplacement &&
                             !row.variableControlDiscreteRetargetSourceExited
                                ? row.variableControlDiscreteTransitionOffset : 0u);
                        std::size_t physical = 0;
                        if (!engine.ResolvePlayableMemberSlot(logical, &physical)) continue;
                        PublishMonitorMemberSelection(engine, physical, cause);
                    }
                }
                row.variableControlDiscreteRetargetApplied = true;
                if (!ObserveRetargetNestedControllerEntry(engine,
                        row.VariableControlRetargetIncoming().controllers.data(),
                        row.VariablePayload().variableControlDiscreteRetargetIncomingNestedVariableControlCount, decision,
                        row.VariableControlDiscreteRetargetEnteringSchedule().entryAnchorFrame,
                        observedAudioSequence, row.VariablePayload().variableControlDiscreteRetargetIncomingChild)) engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
                bool anyTombstoned = memberCount == 0 && decision.lastAudioSequence != 0 &&
                    decision.lastAudioSequence <= observedAudioSequence;
                for (std::uint32_t index = 0;
                     index < memberCount; ++index) {
                    anyTombstoned = anyTombstoned ||
                        (memberObserved[index] &&
                         observations[index].state ==
                             harken::ArmState::Tombstoned);
                }
                if (anyTombstoned &&
                    !row.variableControlDiscreteRetargetCleanupStarted) {
                    harken::ArmGroupSnapshot group{};
                    bool retiring = engine.armGroups.Capture(
                        row.VariablePayload().variableControlDiscreteRetargetArmGroup,
                        &group);
                    if (retiring &&
                        group.state != harken::ArmGroupState::Retiring) {
                        retiring = engine.armGroups.BeginRetire(
                            row.VariablePayload().variableControlDiscreteRetargetArmGroup);
                    }
                    for (std::uint32_t index = 0;
                         index < memberCount && retiring; ++index) {
                        if (memberObserved[index] &&
                            observations[index].state ==
                                harken::ArmState::Tombstoned) {
                            (void)engine.armGroups.Tombstone(
                                row.VariablePayload().variableControlDiscreteRetargetArmGroup,
                                row.DiscreteRetargetStorage().groupArms[
                                    index],
                                observations[index].
                                    tombstoneAudioSequence);
                        }
                    }
                    harken::ArmGroupSnapshot updatedGroup{};
                    const bool captured = retiring &&
                        engine.armGroups.Capture(
                            row.VariablePayload().variableControlDiscreteRetargetArmGroup,
                            &updatedGroup);
                    if (!captured) {
                    engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
                    } else if (updatedGroup.tombstonedCount ==
                               memberCount) {
                        const auto retirementSequence = memberCount == 0
                            ? decision.lastAudioSequence : updatedGroup.maxTombstoneSequence;
                        const bool retired = engine.decisions.Retire(
                            row.VariablePayload().variableControlDiscreteRetargetDecision,
                            retirementSequence);
                        const bool transitionRetired =
                            !row.VariablePayload().variableControlDiscreteRetargetTransition.Valid() ||
                            engine.transitionInstances.BeginRetire(
                                row.VariablePayload().variableControlDiscreteRetargetTransition,
                                retirementSequence);
                        if (!retired || !transitionRetired) {
                        engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
                        } else {
                        row.variableControlDiscreteRetargetCleanupStarted =
                            true;
                        }
                    }
                }
            }
        }
        if (row.variableControlDiscreteRetargetApplied &&
            !row.variableControlDiscreteRetargetSourceExited) {
            if (row.variableControlDiscreteRetargetReplacement) {
                const std::size_t base = row.scheduleStorageBase;
                std::array<std::size_t, harken::kMaxKnownScheduleLeaves> sourceSlots{};
                if (!engine.ResolvePlayableMemberSlots(base,
                        row.VariablePayload().variableControlDiscreteRetargetSourceMemberCount, sourceSlots)) {
                    engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
                    return RowStep::Next;
                }
                bool allSourcesExited = true;
                for (std::uint32_t index = 0;
                     index < row.
                         VariablePayload().variableControlDiscreteRetargetSourceMemberCount;
                     ++index) {
                    allSourcesExited = allSourcesExited &&
                        !engine.voices.IsAlive(
                            engine.ReadPlayableMember(
                                sourceSlots[index]).render);
                }
                const auto incomingView = engine.playableInstances.Classify(
                    row.VariablePayload().variableControlDiscreteRetargetIncomingChild);
                bool allTargetsReady = row.VariablePayload().variableControlDiscreteRetargetTargetMemberCount != 0 ||
                    (incomingView.live && incomingView.scheduleEpoch ==
                        row.VariablePayload().variableControlDiscreteRetargetIncomingChildEpoch);
                for (std::uint32_t index = 0;
                     index < row.
                         VariablePayload().variableControlDiscreteRetargetTargetMemberCount;
                     ++index) {
                    allTargetsReady = allTargetsReady &&
                        VariableControlDiscreteTargetStarted(engine, row, index,
                            observedAudioSequence);
                }
                if (allSourcesExited && allTargetsReady) {
                    if (!DrainReplacedNestedControllers(engine, row)) return RowStep::Next;
                    if (!PromoteVariableControlDiscreteRetargetSubtree(
                            engine, row)) {
                    engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
                    } else {
                        for (std::uint32_t index = 0;
                             index < row.
                                 VariablePayload().variableControlDiscreteRetargetTargetMemberCount;
                             ++index) {
                            const std::size_t currentSlot = base + index;
                            const std::size_t enteringSlot =
                                base +
                                row.variableControlDiscreteTransitionOffset +
                                index;
                            engine.MovePlayableMemberReference(enteringSlot, currentSlot);
                        }
                        // Replacing fewer members must detach the old tail aliases.
                        // Their native services retain source and fence ownership.
                        const auto targetCount = row.VariablePayload().variableControlDiscreteRetargetTargetMemberCount;
                        if (targetCount < row.variableControlDiscreteMemberCount)
                            engine.ClearPlayableMemberReferences(base + targetCount,
                                row.variableControlDiscreteMemberCount - targetCount);
                        row.variableControlDiscreteMemberCount =
                            row.VariablePayload().variableControlDiscreteRetargetTargetMemberCount;
                        row.variableControlDiscreteCurrentChildOrdinal =
                            row.VariablePayload().variableControlDiscreteRetargetDesiredChildOrdinal;
                        row.scheduleLeafCount =
                            row.variableControlDiscreteMemberCount +
                            row.variableControlContinuousMemberCount;
                        if (row.variableControlDiscreteMemberCount == 0) {
                            row.capturedVoice = {};
                            row.usesCapturedVoice = false;
                            row.leaf = {};
                            row.arm = {};
                            row.renderHandle = 0;
                            row.variableControlDiscreteSilent = false;
                            row.variableControlDiscreteRetargetSourceExited = true;
                            return RowStep::Next;
                        }
                        std::size_t firstSlot = 0;
                        if (!engine.ResolvePlayableMemberSlot(base, &firstSlot)) {
                            engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
                            return RowStep::Next;
                        }
                        row.leaf = engine.ReadPlayableMember(firstSlot).leaf;
                        row.arm = engine.ReadPlayableMember(firstSlot).arm;
                        row.renderHandle =
                            engine.ReadPlayableMember(firstSlot).render;
                        row.variableControlDiscreteSilent = false;
                        row.variableControlDiscreteRetargetSourceExited = true;
                    }
                }
            } else if (row.variableControlDiscreteRetargetEntering) {
                const std::size_t base = row.scheduleStorageBase;
                const auto incomingView = engine.playableInstances.Classify(
                    row.VariablePayload().variableControlDiscreteRetargetIncomingChild);
                bool allTargetsReady =
                    row.VariablePayload().variableControlDiscreteRetargetTargetMemberCount != 0 ||
                    (incomingView.live && incomingView.scheduleEpoch ==
                        row.VariablePayload().variableControlDiscreteRetargetIncomingChildEpoch);
                for (std::uint32_t index = 0;
                     index < row.
                         VariablePayload().variableControlDiscreteRetargetTargetMemberCount;
                     ++index) {
                    allTargetsReady = allTargetsReady &&
                        VariableControlDiscreteTargetStarted(engine, row, index,
                            observedAudioSequence);
                }
                if (allTargetsReady) {
                    if (!PromoteVariableControlDiscreteRetargetSubtree(
                            engine, row)) {
                    engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
                    } else {
                        row.variableControlDiscreteMemberCount =
                            row.VariablePayload().variableControlDiscreteRetargetTargetMemberCount;
                        row.variableControlDiscreteCurrentChildOrdinal =
                            row.VariablePayload().variableControlDiscreteRetargetDesiredChildOrdinal;
                        row.scheduleLeafCount =
                            row.variableControlDiscreteMemberCount +
                            row.variableControlContinuousMemberCount;
                        if (row.variableControlDiscreteMemberCount == 0) {
                            row.capturedVoice = {};
                            row.usesCapturedVoice = false;
                            row.leaf = {};
                            row.arm = {};
                            row.renderHandle = 0;
                            row.variableControlDiscreteSilent = false;
                            row.variableControlDiscreteRetargetSourceExited = true;
                            return RowStep::Next;
                        }
                        std::size_t firstSlot = 0;
                        if (!engine.ResolvePlayableMemberSlot(base, &firstSlot)) {
                            engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
                            return RowStep::Next;
                        }
                        row.leaf = engine.ReadPlayableMember(firstSlot).leaf;
                        row.arm = engine.ReadPlayableMember(firstSlot).arm;
                        row.renderHandle =
                            engine.ReadPlayableMember(firstSlot).render;
                        row.variableControlDiscreteSilent = false;
                        row.variableControlDiscreteRetargetSourceExited = true;
                    }
                }
            } else {
                const std::size_t base = row.scheduleStorageBase;
                std::array<std::size_t, harken::kMaxKnownScheduleLeaves> sourceSlots{};
                if (!engine.ResolvePlayableMemberSlots(base,
                        row.VariablePayload().variableControlDiscreteRetargetSourceMemberCount, sourceSlots)) {
                    engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
                    return RowStep::Next;
                }
                bool allSourcesExited =
                    row.VariablePayload().variableControlDiscreteRetargetSourceMemberCount !=
                    0;
                for (std::uint32_t index = 0;
                     index < row.
                         VariablePayload().variableControlDiscreteRetargetSourceMemberCount;
                     ++index) {
                    allSourcesExited = allSourcesExited &&
                        !engine.voices.IsAlive(
                            engine.ReadPlayableMember(
                                sourceSlots[index]).render);
                }
                if (allSourcesExited) {
                    engine.ClearPlayableMemberReferences(base, row.variableControlDiscreteMemberCount);
                    row.variableControlDiscreteMemberCount = 0;
                    row.scheduleLeafCount =
                        row.variableControlContinuousMemberCount;
                    row.variableControlDiscreteSilent = true;
                    row.variableControlDiscreteHasZeroWorkCompletion = false;
                    row.variableControlDiscreteZeroWorkCompletionFrame = 0;
                    RefreshVariableControlZeroWorkCompletion(row);
                    row.variableControlDiscreteRetargetSourceExited = true;
                }
            }
        }
    }
    return RowStep::Proceed;
}

RowStep ReconcileRetargetMembership(PlaybackVisit& visit) noexcept {
    auto& engine = visit.engine;
    auto& row = visit.row;
    auto& observedAudioSequence = visit.observedAudioSequence;
    auto& blockFrames = visit.blockFrames;
    auto& startedRootSound = visit.startedRootSound;
    auto& storageBases = visit.storageBases;

    if (!startedRootSound && !row.variableControlDiscreteRetargetPrepared &&
        row.variableControlInstance.Valid() &&
        row.phase == harken::EnginePlayableStartPhase::Started &&
        row.controlLifecycle ==
            harken::PlayableControlLifecycle::Active &&
        row.variableControlDiscreteNextEvaluationFrame != 0) {
        const harken::ContainerProgramViewV3* program =
            ResolveVariableControlProgram(engine, row);
        const std::uint64_t observedFrame =
            observedAudioSequence > UINT64_MAX / blockFrames
                ? UINT64_MAX
                : observedAudioSequence * blockFrames;
        if (program == nullptr) {
        engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
        } else if (observedFrame >= row.variableControlDiscreteNextEvaluationFrame &&
                   (engine.playableInstances.FirstChild(row.rootInstance) != 0 ||
                    (row.hasZeroWorkCompletion && observedFrame < row.zeroWorkCompletionFrame))) {
            std::array<VnVariableId, 32> variableIds{};
            for (std::uint32_t axis = 0;
                 axis < program->discreteAxisCount && axis < 32; ++axis) {
                variableIds[axis] =
                    program->discreteAxes[axis].variableId;
            }
            const bool pendingDesiredAwaitingWrite =
                row.VariablePayload().variableControlDiscretePendingDesiredOrdinal != 0 &&
                (program->discreteAxisCount == 0 ||
                 program->discreteAxisCount > 32 ||
                 engine.variables.HasPendingBankWrite(
                     row.variableControlEmitter, variableIds.data(),
                     program->discreteAxisCount));
            if (!pendingDesiredAwaitingWrite) {
                const VariableRetargetPrepareStatus status =
                    row.variableControlDiscreteSilent
                    ? PrepareVariableControlDiscreteEntry(
                          engine, row, *program, observedAudioSequence)
                    : PrepareVariableControlDiscreteExit(
                          engine, row, *program, observedAudioSequence);
                if ((status == VariableRetargetPrepareStatus::Prepared ||
                     status == VariableRetargetPrepareStatus::NoChange) &&
                    row.VariablePayload().variableControlDiscretePendingDesiredOrdinal != 0) {
                    row.VariablePayload().variableControlDiscretePendingDesiredOrdinal = 0;
                    row.VariablePayload().variableControlDiscretePendingDesiredFrame = 0;
                }
                if (status == VariableRetargetPrepareStatus::NoChange) {
                    std::uint64_t next = 0;
                    if (!harken::ResolveVariableControlCadenceFrame(
                            row.startFrame,
                            program->evaluationPeriodFrames,
                            observedFrame == UINT64_MAX
                                ? UINT64_MAX
                                : observedFrame + 1u,
                            &next)) {
                    engine.RequireRecreation(program->evaluationPeriodFrames != 0 ? VN_RUNTIME_FAULT_GENERATION_EXHAUSTED : VN_RUNTIME_FAULT_INTERNAL_STATE);
                    } else {
                        row.variableControlDiscreteNextEvaluationFrame = next;
                    }
                } else if (IsFatalRetarget(status)) {
                    engine.RequireRecreation(RetargetFailureCategory(status));
                }
            }
        }
    }
    if (!startedRootSound && row.variableControlRetargetApplied &&
        !row.variableControlRetargetMembershipFinalized &&
        row.HasFeatureArrays() && row.VariablePayload().variableControlRetargetEnvelopeEndFrame != 0) {
        const std::uint64_t observedFrame = observedAudioSequence > UINT64_MAX / blockFrames
            ? UINT64_MAX : observedAudioSequence * blockFrames;
        if (observedFrame >= row.VariablePayload().variableControlRetargetEnvelopeEndFrame) {
            const auto currentBase = storageBases.member + row.variableControlContinuousMemberOffset;
            const auto memberCount = static_cast<std::uint32_t>(row.VariablePayload().variableControlRetargetMembers.size());
            for (std::uint32_t index = 0; index < memberCount; ++index) {
                const auto& member = row.VariablePayload().variableControlRetargetMembers[index];
                const auto& reference = member.reference;
                const bool stored = engine.SetPlayableMemberReference(currentBase + index, reference);
                assert(stored);
                if (!stored) engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
                row.VariablePayload().variableControlMemberWeights[index] = member.pendingWeight;
                const auto leafIndex = row.variableControlDiscreteMemberCount + index;
                row.variableControlLeafInstances[leafIndex] = reference.leaf;
                row.variableControlLeafEpochs[leafIndex] = reference.leafEpoch;
            }
            for (std::uint32_t index = memberCount; index < row.variableControlContinuousMemberCount; ++index)
                engine.ClearPlayableMemberReferences(currentBase + index, 1);
            row.variableControlContinuousMemberCount = memberCount;
            row.scheduleLeafCount = row.variableControlDiscreteMemberCount + memberCount;
            row.VariablePayload().variableControlRetargetLogicalOrdinals.Clear();
            row.VariablePayload().variableControlRetargetLogicalCompletionFrames.Clear();
            row.VariablePayload().variableControlRetargetLogicalCompleted.Clear();
            row.VariablePayload().variableControlRetargetLogicalCount = 0;
            row.variableControlRetargetHasZeroWorkCompletion = false;
            row.VariablePayload().variableControlRetargetZeroWorkCompletionFrame = 0;
            row.variableControlRetargetExitsIssued = true;
            row.variableControlRetargetMembershipFinalized = true;
        }
    }
    if (!startedRootSound && row.variableControlRetargetMembershipFinalized &&
        row.variableControlRetargetCleanupStarted &&
        (!row.HasFeatureArrays() || (ReclaimCompletedDecisionGroup(engine, row.VariablePayload().variableControlRetargetArmGroup,
                                      observedAudioSequence) &&
        TransferDecisionRetirement(engine, row.VariablePayload().variableControlRetargetDecision,
            !row.variableControlRetargetDecisionCommitted, row.VariablePayload().variableControlRetargetArmGroup)))) {
        if (row.HasFeatureArrays()) {
            std::vector<harken::EnginePlayableServiceRow::VariableControlRetargetMember>{}.swap(
                row.VariablePayload().variableControlRetargetMembers);
            const harken::ContainerProgramViewV3* program =
                ResolveVariableControlProgram(engine, row);
            row.VariablePayload().variableControlNextEvaluationFrame =
                row.variableControlRetargetSuperseded ||
                        row.VariablePayload().variableControlDeferredSupersedeBank.Valid()
                    ? row.VariablePayload().variableControlRetargetFrame
                    : program != nullptr &&
                        row.VariablePayload().variableControlRetargetFrame <=
                            UINT64_MAX - program->evaluationPeriodFrames
                    ? row.VariablePayload().variableControlRetargetFrame +
                          program->evaluationPeriodFrames
                    : 0;
            row.VariablePayload().variableControlRetargetDecision = {};
            row.VariablePayload().variableControlRetargetTicket = 0;
            row.VariablePayload().variableControlRetargetBank = {};
            row.VariablePayload().variableControlRetargetArmGroup = {};
            row.VariablePayload().variableControlRetargetPages = {};
            row.VariableControlRetargetSlice() = {};
            row.VariablePayload().variableControlRetargetFrame = 0;
            row.VariablePayload().variableControlRetargetEnvelopeEndFrame = 0;
            row.VariablePayload().variableControlRetargetZeroWorkCompletionFrame = 0;
        }
        row.variableControlRetargetHasZeroWorkCompletion = false;
        if (row.HasFeatureArrays()) {
            row.VariablePayload().variableControlRetargetLogicalOrdinals.Clear();
            row.VariablePayload().variableControlRetargetLogicalCompletionFrames.Clear();
            row.VariablePayload().variableControlRetargetLogicalCompleted.Clear();
            row.VariablePayload().variableControlRetargetLogicalCount = 0;
        }
        row.variableControlRetargetPrepared = false;
        row.variableControlRetargetDecisionCommitted = false;
        row.variableControlRetargetApplied = false;
        row.variableControlRetargetCleanupStarted = false;
        row.variableControlRetargetExitsIssued = false;
        row.variableControlRetargetMembershipFinalized = false;
        row.variableControlRetargetSuperseded = false;
        if (row.HasFeatureArrays()) row.VariableControlDeferredSupersedeSlice() = {};
        row.variableControlDeferredSupersede = false;
    }
    return RowStep::Proceed;
}

RowStep ServiceContinuousRetarget(PlaybackVisit& visit) noexcept {
    auto& engine = visit.engine;
    auto& row = visit.row;
    auto& observedAudioSequence = visit.observedAudioSequence;
    auto& blockFrames = visit.blockFrames;
    auto& startedRootSound = visit.startedRootSound;

    if (!startedRootSound && row.variableControlRetargetPrepared &&
        row.HasFeatureArrays() && row.VariablePayload().variableControlRetargetDecision.Valid()) {
        const auto& retargetMembers = row.VariablePayload().variableControlRetargetMembers;
        const auto memberCount = static_cast<std::uint32_t>(retargetMembers.size());
        std::array<std::size_t, 64> retargetMemberSlots{};
        bool membersValid = memberCount <= retargetMemberSlots.size();
        for (std::uint32_t index = 0; index < memberCount && membersValid; ++index) {
            harken::EnginePlayableServiceRow* owner = nullptr;
            membersValid = engine.ResolvePlayableMember(retargetMembers[index].reference,
                &owner, &retargetMemberSlots[index]);
        }
        if (!membersValid) {
            engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
            return RowStep::Next;
        }
        const auto audioMemberCount = static_cast<std::uint32_t>(std::count_if(
            retargetMembers.begin(), retargetMembers.end(),
            [](const auto& member) { return member.arm.Valid(); }));
        visit.requirePublication(row.VariablePayload().variableControlRetargetFrame);
        const bool continuousAlreadySuperseded =
            row.variableControlRetargetSuperseded;
        if (!row.variableControlRetargetSuperseded &&
            !row.VariablePayload().variableControlDeferredSupersedeBank.Valid() &&
            row.controlLifecycle ==
                harken::PlayableControlLifecycle::Active) {
            const auto supersedePendingCut = [&](harken::BankVersionToken desired) {
                if (!row.variableControlRetargetDecisionCommitted) {
                    row.variableControlRetargetSuperseded = true;
                    return;
                }
                const harken::ScheduleGroupSliceIdentity identity =
                    row.VariableControlRetargetSlice();
                harken::SchedulePageGroupView group{};
                if (!engine.timelinePool.ResolveScheduleGroupSliceProducer(
                        identity, &group) || group.lease == nullptr) {
                    engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
                    return;
                }
                const harken::AudioSliceInvalidateDisposition disposition =
                    group.lease->Invalidate(
                        harken::AudioSliceInvalidateReason::Supersede);
                if (disposition == harken::AudioSliceInvalidateDisposition::
                                       DeferredAfterClaim) {
                    row.VariableControlDeferredSupersedeSlice() = identity;
                    row.VariablePayload().variableControlDeferredSupersedeBank = desired;
                    row.variableControlDeferredSupersede = true;
                    return;
                }
                if (disposition == harken::AudioSliceInvalidateDisposition::
                                       AppliedNeedsLifecycle) {
                    const auto invalidated = engine.decisions.Invalidate(
                        row.VariablePayload().variableControlRetargetDecision);
                    harken::DecisionCommittedSnapshot terminal{};
                    const bool lifecycleComplete =
                        invalidated ==
                            harken::DecisionInvalidationDisposition::
                                NewlyInvalidated ||
                        invalidated ==
                            harken::DecisionInvalidationDisposition::
                                AlreadyInvalidated ||
                        (invalidated ==
                             harken::DecisionInvalidationDisposition::
                                 NotEligible &&
                         engine.decisions.CaptureCommitted(
                             row.VariablePayload().variableControlRetargetDecision,
                             &terminal) &&
                         terminal.audioState ==
                             harken::AudioGroupState::Retired);
                    if (!lifecycleComplete) {
                        engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
                        return;
                    }
                    row.VariablePayload().variableControlDeferredSupersedeBank = desired;
                    return;
                }
                if (disposition == harken::AudioSliceInvalidateDisposition::
                                       InvalidatedReady ||
                    disposition == harken::AudioSliceInvalidateDisposition::
                                       AlreadyInvalidated) {
                    const auto invalidateDecision = [&]() {
                        if (engine.decisions.TryInvalidatePending(
                                row.VariablePayload().variableControlRetargetDecision)) {
                            return true;
                        }
                        harken::DecisionCommittedSnapshot snapshot{};
                        return disposition ==
                                   harken::AudioSliceInvalidateDisposition::
                                       AlreadyInvalidated &&
                               engine.decisions.CaptureCommitted(
                                   row.VariablePayload().variableControlRetargetDecision,
                                   &snapshot) &&
                               (snapshot.audioState ==
                                    harken::AudioGroupState::Invalidated ||
                                snapshot.audioState ==
                                    harken::AudioGroupState::
                                        PostStartInvalidated);
                    };
                    if (!invalidateDecision()) {
                        engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
                        return;
                    }
                    row.variableControlRetargetSuperseded = true;
                }
            };
            const harken::ContainerProgramViewV3* program =
                ResolveVariableControlProgram(engine, row);
            bool completedControlSource = false;
            for (std::uint32_t index = 0; index < memberCount && !row.variableControlRetargetApplied; ++index) {
                const auto physical = retargetMemberSlots[index];
                const auto& source = engine.ReadPlayableMember(physical).completion;
                if (!retargetMembers[index].arm.Valid() ||
                    source.completedSource.kind != harken::SourceTerminalKind::Natural ||
                    source.completedSource.frame > row.VariablePayload().variableControlRetargetFrame ||
                    source.sourceCompletionSequence == 0 || source.sourceCompletionSequence > observedAudioSequence ||
                    source.sourceRender != engine.ReadPlayableMember(physical).render ||
                    !harken::Engine::SameOriginalSingleArm(source.sourceStartArm, engine.ReadPlayableMember(physical).arm) ||
                    !HasPlayableMemberSource(engine, physical)) continue;
                completedControlSource = true;
            }
            if (completedControlSource) {
                supersedePendingCut(row.VariablePayload().variableControlRetargetBank);
            } else if (program == nullptr || program->continuousAxisCount == 0 ||
                program->continuousAxisCount > 32) {
            engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
            } else {
                std::array<VnVariableId, 32> variableIds{};
                std::array<float, 32> values{};
                for (std::uint32_t axis = 0;
                     axis < program->continuousAxisCount; ++axis) {
                    variableIds[axis] =
                        program->continuousAxes[axis].variableId;
                }
                harken::BankVersionToken newest{};
                if (engine.variables.HasPendingBankWrite(
                        row.variableControlEmitter, variableIds.data(),
                        program->continuousAxisCount)) {
                    const harken::ScheduleGroupSliceIdentity identity =
                        row.VariableControlRetargetSlice();
                    harken::SchedulePageGroupView group{};
                    if (!engine.timelinePool.ResolveScheduleGroupSliceProducer(
                            identity, &group) || group.lease == nullptr) {
                    engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
                    } else if (group.lease->Capture().state ==
                               harken::AudioSliceState::Ready) {
                        // A pending write supersedes an unclaimed cut;
                        // claimed or applied cuts remain intact until the
                        // next cadence observes the new bank.
                        supersedePendingCut(
                            row.VariablePayload().variableControlRetargetBank);
                    }
                } else if (engine.variables.CaptureCurrentBank(
                        row.variableControlEmitter,
                        variableIds.data(),
                        program->continuousAxisCount,
                        values.data(), &newest)) {
                    if (newest.slot !=
                            row.VariablePayload().variableControlRetargetBank.slot ||
                        newest.generation <
                            row.VariablePayload().variableControlRetargetBank.generation) {
                    engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
                    } else if (newest.generation >
                               row.VariablePayload().variableControlRetargetBank.generation) {
                        supersedePendingCut(newest);
                    }
                }
            }
        }
        if (!continuousAlreadySuperseded &&
            row.variableControlRetargetSuperseded) {
            return RowStep::Next;
        }
        std::array<harken::TimelineArmObservation, 64> observations{};
        bool allObserved = true;
        for (std::uint32_t index = 0; index < memberCount; ++index) {
            if (!retargetMembers[index].arm.Valid()) continue;
            allObserved = engine.timelineArms.Observe(
                              retargetMembers[index].arm,
                              &observations[index]) &&
                          allObserved;
        }
        if (row.phase == harken::EnginePlayableStartPhase::Cancelling ||
            row.variableControlRetargetSuperseded) {
            bool allTombstoned = true;
            std::uint64_t maxTombstoneSequence =
                audioMemberCount == 0
                    ? std::max<std::uint64_t>(1u, observedAudioSequence)
                    : 0;
            for (std::uint32_t index = 0; index < memberCount; ++index) {
                const harken::TimelineArmToken member =
                    retargetMembers[index].arm;
                if (!member.Valid()) continue;
                (void)AbortTimelineArm(engine, member);
                (void)engine.timelineArms.Tombstone(
                    member, std::max<std::uint64_t>(1u, observedAudioSequence));
                harken::TimelineArmObservation cancelled{};
                const bool observed = engine.timelineArms.Observe(
                    member, &cancelled);
                if (observed) {
                    allTombstoned = allTombstoned &&
                        cancelled.state == harken::ArmState::Tombstoned;
                    maxTombstoneSequence = std::max(
                        maxTombstoneSequence,
                        cancelled.tombstoneAudioSequence);
                    observations[index] = cancelled;
                } else {
                    std::uint64_t recordedSequence = 0;
                    allTombstoned = allTombstoned && CaptureRecordedMemberTombstone(engine,
                        row.VariablePayload().variableControlRetargetDecision, row.VariablePayload().variableControlRetargetArmGroup,
                        member, &recordedSequence);
                    maxTombstoneSequence = std::max(maxTombstoneSequence, recordedSequence);
                }
            }
            if (allTombstoned &&
                !row.variableControlRetargetCleanupStarted) {
                if (!row.variableControlRetargetDecisionCommitted &&
                    !ReleaseServiceFutureBindings(engine, row.VariablePayload().variableControlRetargetDecision,
                        observedAudioSequence, {})) return RowStep::Next;
                harken::ArmGroupSnapshot cancellationGroup{};
                bool retiring = engine.armGroups.Capture(row.VariablePayload().variableControlRetargetArmGroup, &cancellationGroup) &&
                    cancellationGroup.parent.slot == row.VariablePayload().variableControlRetargetDecision.slot &&
                    cancellationGroup.parent.generation == row.VariablePayload().variableControlRetargetDecision.generation &&
                    (cancellationGroup.state == harken::ArmGroupState::Retiring ||
                     engine.armGroups.BeginRetire(row.VariablePayload().variableControlRetargetArmGroup));
                for (std::uint32_t index = 0;
                     index < memberCount && retiring; ++index) {
                    if (!retargetMembers[index].arm.Valid() ||
                        observations[index].tombstoneAudioSequence == 0) continue;
                    std::uint64_t recordedSequence = 0;
                    if (CaptureRecordedMemberTombstone(engine, row.VariablePayload().variableControlRetargetDecision,
                            row.VariablePayload().variableControlRetargetArmGroup, retargetMembers[index].arm,
                            &recordedSequence)) continue;
                    retiring = engine.armGroups.Tombstone(
                        row.VariablePayload().variableControlRetargetArmGroup,
                        retargetMembers[index].arm,
                        observations[index].tombstoneAudioSequence);
                }
                harken::ArmGroupSnapshot retiringGroup{};
                bool retired = retiring && engine.armGroups.Capture(
                    row.VariablePayload().variableControlRetargetArmGroup,
                    &retiringGroup) &&
                    retiringGroup.state == harken::ArmGroupState::Retiring &&
                    retiringGroup.tombstonedCount == audioMemberCount;
                bool sideRestored =
                    engine.variableControlInstances.
                        CancelPreparedSideAndRestoreCommitted(
                            row.variableControlInstance,
                            harken::VariableControlSide::Continuous,
                            row.VariablePayload().variableControlRetargetDecision,
                            row.variableControlContinuousDecision);
                if (!sideRestored &&
                    row.phase ==
                        harken::EnginePlayableStartPhase::Cancelling) {
                    harken::VariableControlInstanceSnapshot snapshot{};
                    sideRestored =
                        engine.variableControlInstances.Capture(
                            row.variableControlInstance, &snapshot) &&
                        snapshot.continuous.state ==
                            harken::VariableControlSideState::Committed;
                }
                const bool decisionStopped =
                    row.variableControlRetargetDecisionCommitted
                        ? engine.decisions.Retire(
                              row.VariablePayload().variableControlRetargetDecision,
                              maxTombstoneSequence)
                        : engine.decisions.Cancel(
                              row.VariablePayload().variableControlRetargetDecision);
                retired = retired && sideRestored && decisionStopped;
                if (!retired || maxTombstoneSequence == 0) {
                engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
                } else {
                    row.variableControlRetargetCleanupStarted = true;
                    row.variableControlRetargetExitsIssued = true;
                    row.variableControlRetargetMembershipFinalized = true;
                    row.scheduleLeafCount =
                        row.variableControlDiscreteMemberCount +
                        row.variableControlContinuousMemberCount;
                    if (!row.variableControlRetargetSuperseded) {
                        const bool discreteCleanup =
                            BeginVariableSideCleanup(visit,
                                row.variableControlDiscreteDecision,
                                row.variableControlDiscreteArmGroup,
                                row.variableControlInitialArms.Discrete().data(),
                                row.variableControlInitialDiscreteMemberCount,
                                row.variableControlDiscreteDecisionCommitted,
                                row.variableControlDiscreteCleanupStarted);
                        const bool continuousCleanup =
                            BeginVariableSideCleanup(visit,
                                row.variableControlContinuousDecision,
                                row.variableControlContinuousArmGroup,
                                row.variableControlInitialArms.Continuous().data(),
                                row.variableControlInitialContinuousMemberCount,
                                row.variableControlContinuousDecisionCommitted,
                                row.variableControlContinuousCleanupStarted);
                        if (!discreteCleanup || !continuousCleanup) {
                        engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
                        }
                    }
                }
            }
            return RowStep::Next;
        }
        if (!row.variableControlRetargetDecisionCommitted) {
            bool ready = allObserved;
            for (std::uint32_t index = 0;
                 index < memberCount && ready; ++index) {
                if (!retargetMembers[index].arm.Valid()) continue;
                ready = observations[index].state ==
                            harken::ArmState::Armed &&
                        observations[index].armedCompletionSequence != 0;
            }
            if (!ready) {
                visit.blockAt(row.VariablePayload().variableControlRetargetFrame);
            } else {
                bool acknowledged = true;
                for (std::uint32_t index = 0; index < memberCount;
                     ++index) {
                    if (!retargetMembers[index].arm.Valid()) continue;
                    acknowledged = engine.armGroups.Acknowledge(
                                       row.VariablePayload().variableControlRetargetArmGroup,
                                       retargetMembers[index].arm,
                                       observations[index].
                                           armedCompletionSequence) &&
                                   acknowledged;
                }
                harken::ArmGroupSnapshot group{};
                acknowledged = acknowledged &&
                    engine.armGroups.Capture(
                        row.VariablePayload().variableControlRetargetArmGroup, &group) &&
                    group.state == harken::ArmGroupState::Ready;
                bool published = acknowledged;
                for (std::uint32_t index = 0;
                     index < memberCount && published; ++index) {
                    if (!retargetMembers[index].arm.Valid()) continue;
                    published = engine.timelineArms.Publish(
                        retargetMembers[index].arm);
                }
                harken::DecisionParticipantRef participant{};
                participant.kind =
                    harken::DecisionParticipantKind::Variable;
                participant.slot = row.variableControlInstance.slot;
                participant.generation =
                    row.variableControlInstance.generation;
                harken::DecisionCommitPayload payload{};
                payload.participants = &participant;
                payload.participantCount = 1;
                payload.pages = row.VariablePayload().variableControlRetargetPages;
                payload.armGroup =
                    row.VariablePayload().variableControlRetargetArmGroup;
                if (!published ||
                    !engine.decisions.Commit(
                        row.VariablePayload().variableControlRetargetDecision,
                        payload)) {
                engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
                } else {
                    row.variableControlRetargetDecisionCommitted = true;
                }
            }
        }
        if (row.variableControlRetargetDecisionCommitted) {
            harken::DecisionCommittedSnapshot decision{};
            if (!engine.decisions.CaptureCommitted(
                    row.VariablePayload().variableControlRetargetDecision, &decision)) {
            engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
            } else if (decision.audioState ==
                           harken::AudioGroupState::Admitted ||
                       decision.audioState ==
                           harken::AudioGroupState::PostStartInvalidated) {
                if (!row.variableControlRetargetApplied) {
                    for (std::uint32_t index = 0; index < row.variableControlChildWeightCount; ++index)
                        row.VariablePayload().variableControlMemberWeights.Children()[index].current = row.VariablePayload().variableControlMemberWeights.Children()[index].pending;
                    row.variableControlRetargetApplied = true;
                    if (!ObserveRetargetNestedControllerEntry(engine,
                            nullptr, 0, decision,
                            row.VariablePayload().variableControlRetargetFrame,
                            observedAudioSequence, 0)) {
                    engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
                    }
                }
                bool allTombstoned = true;
                std::uint64_t maxTombstoneSequence =
                    audioMemberCount == 0
                        ? decision.lastAudioSequence
                        : 0;
                for (std::uint32_t index = 0; index < memberCount;
                     ++index) {
                    const auto member =
                        retargetMembers[index].arm;
                    if (!member.Valid()) continue;
                    if (!engine.timelineArms.Observe(
                            member, &observations[index])) {
                        std::uint64_t recordedSequence = 0;
                        allTombstoned = allTombstoned && CaptureRecordedMemberTombstone(engine,
                            row.VariablePayload().variableControlRetargetDecision, row.VariablePayload().variableControlRetargetArmGroup,
                            member, &recordedSequence);
                        maxTombstoneSequence = std::max(maxTombstoneSequence, recordedSequence);
                        continue;
                    }
                    allTombstoned = allTombstoned &&
                        observations[index].state ==
                            harken::ArmState::Tombstoned;
                    maxTombstoneSequence = std::max(
                        maxTombstoneSequence,
                        observations[index].tombstoneAudioSequence);
                }
                if (allTombstoned &&
                    row.variableControlRetargetMembershipFinalized &&
                    !row.variableControlRetargetCleanupStarted) {
                    harken::ArmGroupSnapshot completedGroup{};
                    bool retiring = engine.armGroups.Capture(row.VariablePayload().variableControlRetargetArmGroup, &completedGroup) &&
                        completedGroup.parent.slot == row.VariablePayload().variableControlRetargetDecision.slot &&
                        completedGroup.parent.generation == row.VariablePayload().variableControlRetargetDecision.generation &&
                        (completedGroup.state == harken::ArmGroupState::Retiring ||
                         engine.armGroups.BeginRetire(row.VariablePayload().variableControlRetargetArmGroup));
                    for (std::uint32_t index = 0;
                         index < memberCount && retiring; ++index) {
                        if (!retargetMembers[index].arm.Valid()) continue;
                        std::uint64_t recordedSequence = 0;
                        if (CaptureRecordedMemberTombstone(engine, row.VariablePayload().variableControlRetargetDecision,
                                row.VariablePayload().variableControlRetargetArmGroup, retargetMembers[index].arm,
                                &recordedSequence)) continue;
                        retiring = engine.armGroups.Tombstone(
                            row.VariablePayload().variableControlRetargetArmGroup,
                            retargetMembers[index].arm,
                            observations[index].
                                tombstoneAudioSequence);
                    }
                    retiring = retiring &&
                        engine.decisions.Retire(
                            row.VariablePayload().variableControlRetargetDecision,
                            maxTombstoneSequence);
                    if (!retiring) {
                    engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
                    } else {
                        row.variableControlRetargetCleanupStarted = true;
                    }
                }
            }
        }
    } else if (row.variableControlInstance.Valid() &&
               row.phase == harken::EnginePlayableStartPhase::Started &&
               row.controlLifecycle ==
                   harken::PlayableControlLifecycle::Active) {
        const harken::ContainerProgramViewV3* program =
            ResolveVariableControlProgram(engine, row);
        const std::uint64_t observedFrame =
            observedAudioSequence > UINT64_MAX / blockFrames
                ? UINT64_MAX
                : observedAudioSequence * blockFrames;
        if (program == nullptr) {
        engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
        } else if (row.VariablePayload().variableControlNextEvaluationFrame != 0 &&
                   observedFrame >= row.VariablePayload().variableControlNextEvaluationFrame &&
                   (engine.playableInstances.FirstChild(row.rootInstance) != 0 ||
                    (row.hasZeroWorkCompletion && observedFrame < row.zeroWorkCompletionFrame))) {
            const VariableRetargetPrepareStatus status =
                PrepareVariableControlRetarget(
                    engine, row, *program, observedAudioSequence);
            if (status == VariableRetargetPrepareStatus::NoChange) {
                std::uint64_t next = 0;
                if (!harken::ResolveVariableControlCadenceFrame(
                        row.startFrame,
                        program->evaluationPeriodFrames,
                        observedFrame == UINT64_MAX
                            ? UINT64_MAX
                            : observedFrame + 1u,
                        &next)) {
                engine.RequireRecreation(program->evaluationPeriodFrames != 0 ? VN_RUNTIME_FAULT_GENERATION_EXHAUSTED : VN_RUNTIME_FAULT_INTERNAL_STATE);
                } else {
                    row.VariablePayload().variableControlNextEvaluationFrame = next;
                }
            } else if (IsFatalRetarget(status)) {
                    engine.RequireRecreation(RetargetFailureCategory(status));
            }
        }
    }
    return RowStep::Proceed;
}

} // namespace harken_api
