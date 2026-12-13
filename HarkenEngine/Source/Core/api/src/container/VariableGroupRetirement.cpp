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

#include "../action/ActionAdmissionPlan.h"
#include "../action/ActionStop.h"
#include "../action/EntryOwnership.h"
#include "PendingVariableControl.h"
#include "QueueResources.h"
#include "VariableControlInitial.h"
#include "../playback/PlaybackCancellation.h"
#include "../playback/PlaybackPreparation.h"
#include "../playback/PlaybackRetirement.h"
#include "../playback/PlaybackTypes.h"

namespace harken_api {}
using namespace harken_api;

namespace harken {
bool Engine::MatchesPrivatePendingVariableQueueEntries(const EngineActionPlayScratch& child,
    const EngineImmediateEntryAttempt& attempt, const PrivateImmediateLanePlacementProof& placement,
    std::uint32_t* eventCount, std::uint32_t* memberCount) noexcept {
    if (eventCount == nullptr || memberCount == nullptr || child.row == nullptr ||
        child.pendingVariableReplacementQueueLaneCount > child.pendingVariableReplacementQueueLanes.size()) return false;
    *eventCount = 0;
    *memberCount = 0;
    const auto& outer = child.frontierDescriptor;
    std::uint32_t controlCount = 1;
    for (std::uint32_t control = 0; control < child.pendingVariableReplacementControlCount; ++control)
        controlCount += child.pendingVariableReplacementControls[control].decision.Valid();
    std::uint32_t continuationCount = 0;
    for (std::uint32_t index = 0; index < child.pendingVariableReplacementQueueLaneCount; ++index) {
        const auto& owned = child.pendingVariableReplacementQueueLanes[index];
        const auto continuationOrdinal = continuationCount;
        continuationCount += owned.continuation ? 1u : 0u;
        if (owned.natural) {
            auto borrowed = BorrowQueueLaneRecord(*this, owned.continuation, owned.recordIndex);
            if (!borrowed || owned.queueIndex >= child.frontierQueueCount ||
                owned.groupCount != (owned.continuation ? 4u : 3u) || !owned.activationPrepared ||
                !owned.coordinatorCommitted || !owned.decisionBound[1] || !owned.decisionCommitted[1] ||
                (owned.continuation && (!owned.decisionBound[0] || !owned.decisionCommitted[0])) ||
                std::any_of(owned.groupBound.begin(), owned.groupBound.begin() + owned.groupCount,
                    [](bool bound) { return !bound; })) return false;
            const auto& record = *borrowed;
            const auto* holder = ResolvePlayableService(child.storage.frontierQueues[owned.queueIndex].service);
            const auto* activation = decisions.ResolveFrontierActivation(record.coordinator);
            FrontierOwnerIdentity owner{};
            if (holder == nullptr || record.service != holder->identity || record.ownerInstance != holder->ownerInstance ||
                record.ownerEpoch != holder->ownerEpoch || record.generation != owned.recordGeneration ||
                record.root != attempt.root || record.attemptGeneration != attempt.generation ||
                record.coordinatorReservation.Valid() || record.coordinatorArmGroupPrepared ||
                !record.prerequisiteMemberPin.Valid() || record.prerequisiteMemberPin.Identity() != record.prerequisiteMember ||
                !record.descriptor.Valid() || record.descriptor.initialVariables.Valid() ||
                record.descriptor.expectedMemberCount != 1u || record.descriptor.expectedEntryEventCount != 2u ||
                record.descriptor.primary != record.primaryGroup || activation == nullptr ||
                activation->State() != FrontierReceiptState::Prepared || activation->Descriptor() != record.descriptor ||
                !CapturePendingVariableReplacementQueueOwner(child, *holder, &owner)) return false;
            std::array<SchedulePageGroupView, 4> natives{};
            for (std::uint32_t native = 0; native < owned.groupCount; ++native) {
                const auto identity = child.pendingVariableReplacementGroups[owned.groupOffset + native];
                if (!timelinePool.MatchesPrivateImmediateLaneGroupPlacement(identity, immediateActionLane, placement) ||
                    !timelinePool.PrivateImmediateLaneFrontierRollbackReady(identity) ||
                    !timelinePool.ResolveScheduleGroupSliceProducer(identity, &natives[native]) ||
                    natives[native].frontier == nullptr || natives[native].lease == nullptr ||
                    natives[native].lease->Capture().state != AudioSliceState::Ready) return false;
            }
            const auto& primary = *natives[0].frontier;
            const auto sourceIndex = owned.continuation ? 2u : 1u;
            const auto& prelude = natives[sourceIndex];
            const auto& target = natives[sourceIndex + 1u];
            if (natives[0].identity != record.primaryGroup || natives[0].memberCount != 0 ||
                primary.entry != record.descriptor.entry || primary.primary != record.primaryGroup ||
                primary.prerequisite != outer.entry || primary.prerequisiteMember != record.prerequisiteMember ||
                primary.operation.order != record.descriptor.order || primary.operation.owner != owner ||
                prelude.identity != record.conditionalMember || target.identity != record.targetMember ||
                prelude.memberCount != 2u || target.memberCount != 2u ||
                prelude.sourceControlCount != 1u || target.sourceControlCount != 1u) return false;
            if (!owned.continuation) {
                const auto& original = *record.future;
                SchedulePageGroupView parent{};
                if (!original.parentPin.Valid() || original.parentPin.Owner() != &decisions ||
                    !SameCanonicalDecision(original.parentPin.Token(), outer.entry.coordinator) ||
                    original.parentEntry != outer.entry || original.bindingArmPinEntry != outer.entry ||
                    !timelinePool.ResolveScheduleGroupSliceProducer(record.prerequisiteMember, &parent) ||
                    parent.frontier == nullptr || !parent.frontier->variableSide.Valid() ||
                    parent.frontier->entry != outer.entry || parent.frontier->operation.owner.child != owner.parent ||
                    parent.frontier->operation.owner.childEpoch != owner.parentEpoch) return false;
            } else if (natives[1].identity != record.prerequisiteMember || natives[1].memberCount != 0 ||
                natives[1].frontier->entry != outer.entry || natives[1].frontier->operation.owner != owner) return false;
            const auto committed = [&](DecisionToken decision, const SchedulePageGroupView& native, ArmGroupToken group,
                std::uint16_t slices, DecisionParticipantKind kind, std::uint32_t slot, std::uint64_t generation) noexcept {
                DecisionCommittedSnapshot snapshot{};
                DecisionParticipantRef participant{};
                ArmGroupSnapshot arms{};
                return decisions.CaptureCommitted(decision, &snapshot) && snapshot.commit == DecisionCommitState::Committed &&
                    snapshot.ticket.sequence == child.row->ticket && snapshot.world == outer.worldGeneration &&
                    snapshot.transport == timelinePool.Epoch() && snapshot.sliceCount == slices &&
                    snapshot.audioState == AudioGroupState::Pending && snapshot.consumedSlices == 0 && snapshot.lastAudioSequence == 0 &&
                    snapshot.pages.slot == native.identity.committedRow && snapshot.pages.generation == native.identity.rowClaimGeneration &&
                    snapshot.armGroup.slot == group.slot && snapshot.armGroup.generation == group.generation && snapshot.participantCount == 1 &&
                    decisions.CaptureCommittedParticipant(decision, 0u, &participant) && participant.kind == kind &&
                    participant.slot == slot && participant.generation == generation && armGroups.Capture(group, &arms) &&
                    SameCanonicalDecision(arms.parent, decision) && arms.memberCount == native.memberCount &&
                    arms.ackedCount == 0 && arms.tombstonedCount == 0 && arms.maxTombstoneSequence == 0;
            };
            if (!committed(record.memberDecision, prelude, holder->QueueFiling().queueArmGroup, 2u,
                    DecisionParticipantKind::QueueInstance, record.queue.slot, record.queue.generation) ||
                !committed(record.coordinator, natives[0], record.coordinatorArmGroup, 1u,
                    DecisionParticipantKind::Subdecision, record.memberDecision.slot, record.memberDecision.generation) ||
                (owned.continuation && !committed(record.initialDecision, natives[1], holder->QueuePayload().queueInitialLaneArmGroup, 1u,
                    DecisionParticipantKind::QueueInstance, record.queue.slot, record.queue.generation))) return false;
            const auto* original = ResolveOriginalQueueConditionalBaseline(this, queueInstances, record.queue);
            PrivatePendingQueueFrontierBinding controlBinding, targetBinding;
            if (original == nullptr ||
                !queueInstances.CapturePrivatePendingFrontierBinding(*original, originalQueueLifetimeHolders[record.queue.slot],
                    *prelude.frontier, timelinePool, transitionInstances, &controlBinding, target.frontier, &compositeCompletionOwners) ||
                !queueInstances.CapturePrivatePendingFrontierBinding(*original, originalQueueLifetimeHolders[record.queue.slot],
                    *target.frontier, timelinePool, transitionInstances, &targetBinding, prelude.frontier, &compositeCompletionOwners)) return false;
            std::uint32_t initialEvents = 0, controllers = 0, controls = 0, starts = 0, fades = 0;
            for (std::uint32_t ordinal = 0; ordinal < child.pendingVariableReplacementPlacedEventCount; ++ordinal) {
                ImmediateLaneEvent event{};
                if (!immediateActionLane.CapturePrivatePlacedEvent(placement, ordinal, &event)) return false;
                const auto& key = event.event;
                if (owned.continuation && key.frontier.group == record.prerequisiteMember && !key.armToken.Valid()) {
                    if (event.relativeFrame != 0 || key.frontier.entry != outer.entry || key.frontier.owner != owner) return false;
                    ++initialEvents;
                    continue;
                }
                if (key.frontier.entry != record.descriptor.entry) continue;
                if (!key.armToken.Valid()) {
                    if (key.frontier.group != record.primaryGroup || key.executeFrame != record.descriptor.order.executeFrame ||
                        key.frontier.entryEventOrdinal != 0u || key.frontier.operationEventCount != 2u) return false;
                    ++controllers;
                    continue;
                }
                const auto* program = key.program.program;
                if (program == nullptr || program->payloads == nullptr || key.payload >= program->payloadCount ||
                    key.armToken.slot >= initialFrontierArmPins.size()) return false;
                const auto& payload = program->payloads[key.payload];
                const auto& pin = initialFrontierArmPins[key.armToken.slot];
                if (!SameOriginalSingleArm(pin.arm, key.armToken) ||
                    pin.entry != (owned.continuation ? record.descriptor.entry : outer.entry)) return false;
                if (key.frontier.group == record.conditionalMember) {
                    if (!timelineArms.PrivatePendingQueueFrontierControlReady(pin.pin, key.armToken, *prelude.frontier,
                            *prelude.lease, timelinePool, decisions, controlBinding,
                            originalQueueGroupHolders[prelude.identity.committedRow], originalQueueGroupHolders[outer.primary.committedRow],
                            immediateActionLane, placement, ordinal)) return false;
                    const auto render = (static_cast<std::uint64_t>(key.armToken.renderGeneration) << 32) | key.armToken.renderSlot;
                    std::uint32_t matches = 0;
                    for (std::uint32_t leaf = 0; leaf < child.voiceStartCount; ++leaf) {
                        const auto& current = child.voiceStarts[leaf];
                        if (((static_cast<std::uint64_t>(current.arm.renderGeneration) << 32) | current.arm.renderSlot) != render) continue;
                        const auto& mirror = child.pendingVariableReplacementLeaves[leaf];
                        if (mirror.target != payload.target || current.arm.slot >= pendingVariableLeafSources.size() ||
                            !pendingVariableLeafSources[current.arm.slot].source.Valid() ||
                            !pendingVariableLeafSources[current.arm.slot].body.Valid()) return false;
                        ++matches;
                    }
                    if (matches != 1u) return false;
                    ++controls;
                } else if (key.frontier.group == record.targetMember) {
                    if (payload.kind == TimelineEventKind::Envelope) {
                        if (payload.envelopeDirection != TimelineEnvelopeDirection::FadeIn || payload.reserved != 0u ||
                            key.executeFrame != target.frontier->operation.order.executeFrame) return false;
                        ++fades;
                        continue;
                    }
                    if (payload.kind != TimelineEventKind::Start || key.armToken.slot >= pendingVariableLeafSources.size() ||
                        !timelineArms.PrivatePendingQueueFrontierStartReady(pin.pin, key.armToken, *target.frontier, *target.lease,
                            timelinePool, decisions, targetBinding, originalQueueGroupHolders[target.identity.committedRow],
                            originalQueueGroupHolders[outer.primary.committedRow], immediateActionLane, placement, ordinal)) return false;
                    const auto& source = pendingVariableLeafSources[key.armToken.slot];
                    if (!originalSourceSubmissions.MatchesEntryBoundInitialGroupSourcePair(source.source, source.body,
                            preparedVoiceCommandBatchProof, key.armToken, source.sourceIdentity, key.executeFrame,
                            *target.frontier, *target.lease)) return false;
                    ++starts;
                } else return false;
            }
            if (initialEvents != (owned.continuation ? 1u : 0u) || controllers != 1u || controls != 1u || starts != 1u || fades > 1u)
                return false;
            *eventCount += initialEvents + controllers + controls + starts + fades;
            *memberCount += 4u;
            continue;
        }
        if (!owned.continuation || owned.recordIndex >= queueContinuationRecords.size() ||
            owned.queueIndex >= child.frontierQueueCount || !owned.activationPrepared || !owned.coordinatorCommitted ||
            std::any_of(owned.groupBound.begin(), owned.groupBound.begin() + owned.groupCount, [](bool bound) { return !bound; }) ||
            std::any_of(owned.decisionBound.begin(), owned.decisionBound.end(), [](bool bound) { return !bound; }) ||
            std::any_of(owned.decisionCommitted.begin(), owned.decisionCommitted.end(), [](bool committed) { return !committed; })) return false;
        const auto& record = queueContinuationRecords[owned.recordIndex];
        const auto* holder = ResolvePlayableService(child.storage.frontierQueues[owned.queueIndex].service);
        const auto* activation = decisions.ResolveFrontierActivation(record.coordinator);
        FrontierOwnerIdentity owner{};
        if (holder == nullptr || record.service != holder->identity || record.ownerInstance != holder->ownerInstance ||
            record.ownerEpoch != holder->ownerEpoch || !record.occupied || record.generation != owned.recordGeneration ||
            record.root != attempt.root || record.attemptGeneration != attempt.generation ||
            record.coordinatorReservation.Valid() || record.coordinatorArmGroupPrepared || !record.prerequisiteMemberPin.Valid() ||
            !record.descriptor.Valid() || record.descriptor.initialVariables.Valid() ||
            record.descriptor.expectedMemberCount != 1 ||
            (holder->QueueFiling().queueTransition.Valid() ? record.descriptor.expectedEntryEventCount < 2 :
                record.descriptor.expectedEntryEventCount != 1) ||
            record.descriptor.primary != record.primaryGroup || record.descriptor.entry.coordinator.slot != record.coordinator.slot ||
            record.descriptor.entry.coordinator.generation != record.coordinator.generation ||
            activation == nullptr || activation->State() != FrontierReceiptState::Prepared || activation->Descriptor() != record.descriptor ||
            !decisions.MatchesPreparedFrontierActivationPool(record.descriptor.entry, timelinePool) ||
            !CapturePendingVariableReplacementQueueOwner(child, *holder, &owner)) return false;
        std::array<SchedulePageGroupView, 3> natives{};
        const std::array<ScheduleGroupSliceIdentity, 3> identities{record.primaryGroup, record.prerequisiteMember, record.conditionalMember};
        for (std::uint32_t native = 0; native < natives.size(); ++native) {
            if (owned.groupOffset + native >= child.pendingVariableReplacementGroups.size() ||
                identities[native] != child.pendingVariableReplacementGroups[owned.groupOffset + native] ||
                !timelinePool.MatchesPrivateImmediateLaneGroupPlacement(identities[native], immediateActionLane, placement) ||
                !timelinePool.PrivateImmediateLaneFrontierRollbackReady(identities[native]) ||
                !timelinePool.ResolveScheduleGroupSliceProducer(identities[native], &natives[native]) ||
                natives[native].frontier == nullptr || natives[native].lease == nullptr ||
                natives[native].lease->Capture().state != AudioSliceState::Ready || natives[native].sourceControlCount != 0) return false;
        }
        const auto& primary = *natives[0].frontier;
        const auto& initial = *natives[1].frontier;
        const auto& conditional = *natives[2].frontier;
        if (primary.role != FrontierGroupRole::Coordinator || primary.entry != record.descriptor.entry || primary.primary != record.primaryGroup ||
            primary.prerequisite != outer.entry || primary.prerequisiteMember != record.prerequisiteMember ||
            primary.operation.order != record.descriptor.order || primary.operation.owner != owner || natives[0].memberCount != 0 ||
            initial.role != FrontierGroupRole::EntryMember || initial.entry != outer.entry || initial.primary != outer.primary ||
            initial.operation.kind != FrontierOperationKind::Entry || initial.operation.owner != owner || natives[1].memberCount != 0 ||
            conditional.entry != record.descriptor.entry || conditional.primary != record.primaryGroup ||
            conditional.operation.owner != owner || conditional.operation.order.executeFrame != record.descriptor.order.executeFrame) return false;
        const auto validateDecision = [&](DecisionToken decision, const ScheduleGroupSliceIdentity& identity, ArmGroupToken group,
            DecisionParticipantKind kind, std::uint32_t slot, std::uint64_t generation, std::uint16_t members) noexcept {
            DecisionCommittedSnapshot committed{};
            DecisionParticipantRef participant{};
            ArmGroupSnapshot arms{};
            return decisions.CaptureCommitted(decision, &committed) && committed.commit == DecisionCommitState::Committed &&
                committed.ticket.sequence == child.row->ticket && committed.world == outer.worldGeneration &&
                committed.transport == timelinePool.Epoch() && committed.sliceCount == 1 &&
                committed.audioState == AudioGroupState::Pending && committed.consumedSlices == 0 && committed.lastAudioSequence == 0 &&
                committed.pages.slot == identity.committedRow && committed.pages.generation == identity.rowClaimGeneration &&
                committed.armGroup.slot == group.slot && committed.armGroup.generation == group.generation && committed.participantCount == 1 &&
                decisions.CaptureCommittedParticipant(decision, 0, &participant) && participant.kind == kind &&
                participant.slot == slot && participant.generation == generation && armGroups.Capture(group, &arms) &&
                SameCanonicalDecision(arms.parent, decision) && arms.memberCount == members && arms.ackedCount == 0 &&
                arms.tombstonedCount == 0 && arms.maxTombstoneSequence == 0 &&
                arms.state == (members == 0 ? ArmGroupState::Ready : ArmGroupState::AwaitingAcks);
        };
        DecisionParticipantRef participant{};
        if (!validateDecision(record.initialDecision, record.prerequisiteMember, holder->QueuePayload().queueInitialLaneArmGroup,
                DecisionParticipantKind::QueueInstance, record.queue.slot, record.queue.generation, 0) ||
            !validateDecision(record.memberDecision, record.conditionalMember, holder->QueueFiling().queueArmGroup,
                DecisionParticipantKind::QueueInstance, record.queue.slot, record.queue.generation, natives[2].memberCount) ||
            !validateDecision(record.coordinator, record.primaryGroup, record.coordinatorArmGroup,
                DecisionParticipantKind::Subdecision, record.memberDecision.slot, record.memberDecision.generation, 0) ||
            !decisions.CaptureCommittedParticipant(outer.entry.coordinator, controlCount - 1u + continuationOrdinal, &participant) ||
            participant.kind != DecisionParticipantKind::Subdecision || participant.slot != record.initialDecision.slot ||
            participant.generation != record.initialDecision.generation) return false;
        std::uint32_t initialEvents = 0, nextEvents = 0, starts = 0, targetEvents = 0;
        const auto* original = ResolveOriginalQueueConditionalBaseline(this, queueInstances, record.queue);
        PrivatePendingQueueFrontierBinding queueBinding;
        if (original == nullptr || !queueInstances.CapturePrivatePendingFrontierBinding(*original,
                originalQueueLifetimeHolders[record.queue.slot], conditional, timelinePool, transitionInstances, &queueBinding)) return false;
        for (std::uint32_t ordinal = 0; ordinal < child.pendingVariableReplacementPlacedEventCount; ++ordinal) {
            ImmediateLaneEvent event{};
            if (!immediateActionLane.CapturePrivatePlacedEvent(placement, ordinal, &event)) return false;
            const auto& key = event.event;
            if (key.frontier.group == record.prerequisiteMember && !key.armToken.Valid()) {
                if (event.relativeFrame != 0 || key.frontier.entry != outer.entry || key.frontier.owner != owner ||
                    key.frontier.entryEventOrdinal != controlCount + continuationOrdinal || key.program.program != initial.operation.program ||
                    key.program.programGeneration != initial.operation.programGeneration) return false;
                ++initialEvents;
            } else if (key.frontier.group == record.primaryGroup && !key.armToken.Valid()) {
                if (key.frontier.entry != record.descriptor.entry || key.frontier.owner != owner ||
                    key.executeFrame != record.descriptor.order.executeFrame || key.frontier.entryEventOrdinal != 0) return false;
                ++nextEvents;
            } else if (key.frontier.entry == record.descriptor.entry && key.armToken.Valid()) {
                if (key.frontier.group != record.conditionalMember || key.armToken.slot >= initialFrontierArmPins.size() ||
                    key.armToken.slot >= pendingVariableLeafSources.size()) return false;
                const auto* program = key.program.program;
                if (program == nullptr || program->payloads == nullptr || key.payload >= program->payloadCount) return false;
                const auto& payload = program->payloads[key.payload];
                ++targetEvents;
                if (payload.kind == TimelineEventKind::Envelope) {
                    if (!holder->QueueFiling().queueTransition.Valid() || payload.envelopeDirection != TimelineEnvelopeDirection::FadeIn ||
                        key.executeFrame != conditional.operation.order.executeFrame || payload.reserved != 0) return false;
                    continue;
                }
                if (payload.kind != TimelineEventKind::Start) return false;
                const auto& pin = initialFrontierArmPins[key.armToken.slot];
                const auto& source = pendingVariableLeafSources[key.armToken.slot];
                if (!SameOriginalSingleArm(pin.arm, key.armToken) || pin.entry != record.descriptor.entry) return false;
                if (!timelineArms.PrivatePendingQueueFrontierStartReady(pin.pin, key.armToken, conditional, *natives[2].lease, timelinePool, decisions,
                        queueBinding, originalQueueGroupHolders[record.conditionalMember.committedRow],
                        originalQueueGroupHolders[outer.primary.committedRow], immediateActionLane, placement, ordinal)) return false;
                if (source.group != nullptr || source.cut.Valid() || source.domain != OriginalPendingVariableLeafSource::Domain::Unbound ||
                    source.parent != holder->rootInstance || source.programGeneration != key.program.programGeneration ||
                    !SameOriginalSingleArm(source.arm, key.armToken) || source.preparedStartFrame != key.executeFrame) return false;
                if (!originalSourceSubmissions.MatchesEntryBoundInitialGroupSourcePair(source.source, source.body,
                        preparedVoiceCommandBatchProof, key.armToken, source.sourceIdentity, key.executeFrame, conditional, *natives[2].lease)) return false;
                ++starts;
            }
        }
        if (initialEvents != 1 || nextEvents != 1 || starts != natives[2].memberCount) return false;
        if (holder->QueueFiling().queueTransition.Valid() && record.descriptor.expectedEntryEventCount != nextEvents + targetEvents) return false;
        *eventCount += initialEvents + nextEvents + targetEvents;
        *memberCount += starts;
    }
    return true;
}

bool Engine::CancelPrivatePendingVariableQueueEntries(EngineActionPlayScratch& child) noexcept {
    for (std::uint32_t index = 0; index < child.pendingVariableReplacementQueueLaneCount; ++index) {
        auto& owned = child.pendingVariableReplacementQueueLanes[index];
        if (owned.natural) {
            auto borrowed = BorrowQueueLaneRecord(*this, owned.continuation, owned.recordIndex);
            if (!borrowed) return false;
            auto& record = *borrowed;
            auto* holder = ResolvePlayableService(record.service, record.ownerInstance, record.ownerEpoch);
            if (holder == nullptr || record.generation != owned.recordGeneration) return false;
            if (holder->frontierLifetimePin.Valid()) {
                if (holder->frontierLifetimeEntry != child.frontierDescriptor.entry ||
                    !holder->frontierLifetimePin.Release()) return false;
                holder->frontierLifetimeEntry = {};
            }
            if (owned.coordinatorCommitted) {
                if (!decisions.RollbackPreparedFrontierDecision(record.coordinator, record.coordinator)) return false;
                owned.coordinatorCommitted = false;
            }
            const auto sourceIndex = owned.continuation ? 2u : 1u;
            std::array<SchedulePageGroupView, 2> pair{};
            const bool needsPair = owned.decisionCommitted[1] ||
                std::any_of(holder->QueueFiling().queueTransitionGroupArms.begin(), holder->QueueFiling().queueTransitionGroupArms.begin() + 2u,
                    [&](TimelineArmToken arm) { return arm.Valid() && arm.slot < initialFrontierArmPins.size() &&
                        initialFrontierArmPins[arm.slot].pin.Valid(); });
            if (needsPair) {
                for (std::uint32_t slice = 0; slice < 2u; ++slice) {
                    if (!owned.groupBound[sourceIndex + slice]) continue;
                    if (!timelinePool.ResolveScheduleGroupSliceProducer(
                            child.pendingVariableReplacementGroups[owned.groupOffset + sourceIndex + slice], &pair[slice]) ||
                        pair[slice].frontier == nullptr || pair[slice].lease == nullptr) return false;
                }
                if (owned.decisionCommitted[1]) {
                    const auto* original = ResolveOriginalQueueConditionalBaseline(this, queueInstances, record.queue);
                    PrivatePendingQueueFrontierBinding binding;
                    if (pair[1].frontier == nullptr || original == nullptr ||
                        !queueInstances.CapturePrivatePendingFrontierBinding(*original, originalQueueLifetimeHolders[record.queue.slot],
                            *pair[1].frontier, timelinePool, transitionInstances, &binding, pair[0].frontier, &compositeCompletionOwners) ||
                        !decisions.RollbackPrivatePendingQueueFrontierDecision(*pair[1].frontier, timelinePool, binding)) return false;
                    owned.decisionCommitted[1] = false;
                    holder->QueueFiling().queueDecisionCommitted = false;
                }
                for (std::uint32_t member = 0; member < 2u; ++member) {
                    const auto arm = holder->QueueFiling().queueTransitionGroupArms[member];
                    if (!arm.Valid() || arm.slot >= initialFrontierArmPins.size()) return false;
                    auto& pin = initialFrontierArmPins[arm.slot];
                    if (!pin.pin.Valid()) continue;
                    if (!SameOriginalSingleArm(pin.arm, arm) ||
                        pin.entry != (owned.continuation ? record.descriptor.entry : child.frontierDescriptor.entry)) return false;
                    const auto* row = timelineArms.Resolve(arm);
                    if (row == nullptr) return false;
                    if (row->frontierAdmission != nullptr) {
                        const auto slice = member == 0u ? 0u : 1u;
                        const auto* original = ResolveOriginalQueueConditionalBaseline(this, queueInstances, record.queue);
                        PrivatePendingQueueFrontierBinding binding;
                        if (original == nullptr || pair[slice].frontier == nullptr || pair[1u - slice].frontier == nullptr ||
                            !queueInstances.CapturePrivatePendingFrontierBinding(*original, originalQueueLifetimeHolders[record.queue.slot],
                                *pair[slice].frontier, timelinePool, transitionInstances, &binding,
                                pair[1u - slice].frontier, &compositeCompletionOwners) ||
                            !timelineArms.UnbindPrivatePendingQueueFrontierAdmission(pin.pin, *pair[slice].frontier,
                                *pair[slice].lease, timelinePool, decisions, binding)) return false;
                    } else if (!pin.pin.Release(0)) return false;
                    pin.arm = {};
                    pin.entry = {};
                }
            }
            if (owned.decisionCommitted[0]) {
                SchedulePageGroupView initial{};
                if (!timelinePool.ResolveScheduleGroupSliceProducer(record.prerequisiteMember, &initial) ||
                    initial.frontier == nullptr || !decisions.RollbackPreparedFrontierDecision(record.initialDecision,
                        child.frontierDescriptor.entry.coordinator, initial.frontier)) return false;
                owned.decisionCommitted[0] = false;
            }
            for (std::uint32_t slice = 0; slice < 2u; ++slice) {
                const auto native = sourceIndex + 1u - slice;
                if (!owned.groupBound[native]) continue;
                if (!timelinePool.DetachScheduleGroupFrontier(child.pendingVariableReplacementGroups[owned.groupOffset + native], 0)) return false;
                owned.groupBound[native] = false;
            }
            if (owned.groupBound[0]) {
                if (!timelinePool.DetachScheduleGroupFrontier(record.primaryGroup, 0)) return false;
                owned.groupBound[0] = false;
            }
            if (owned.continuation && owned.groupBound[1]) {
                if (!timelinePool.DetachScheduleGroupFrontier(record.prerequisiteMember, 0)) return false;
                owned.groupBound[1] = false;
            }
            if (record.sourceTransitionBinding.Valid()) {
                if (!transitionInstances.ReleaseFrontierBinding(record.sourceTransitionBinding)) return false;
                record.sourceTransitionBinding = {};
            }
            for (std::uint32_t member = 0; member < 2u; ++member) {
                if (!owned.decisionBound[member]) continue;
                if (!decisions.ReleaseFrontierDecisionBinding(member == 0u ? record.initialDecision : record.memberDecision)) return false;
                owned.decisionBound[member] = false;
            }
            if (owned.activationPrepared) {
                if (!decisions.FrontierActivationBindingsDetached(record.descriptor.entry, timelinePool, 0) ||
                    !decisions.CancelPreparedFrontierActivation(record.coordinator)) return false;
                owned.activationPrepared = false;
            }
            if (record.future != nullptr) record.future->bindingArmPinEntry = {};
            continue;
        }
        if (!owned.continuation || owned.recordIndex >= queueContinuationRecords.size()) return false;
        auto& record = queueContinuationRecords[owned.recordIndex];
        auto* holder = ResolvePlayableService(record.service, record.ownerInstance, record.ownerEpoch);
        if (!record.occupied || record.generation != owned.recordGeneration || holder == nullptr) return false;
        if (holder->frontierLifetimePin.Valid()) {
            if (holder->frontierLifetimeEntry != child.frontierDescriptor.entry || holder->frontierLifetimePin.Owner() != &decisions ||
                !SameCanonicalDecision(holder->frontierLifetimePin.Token(), child.pendingVariableReplacementEntry.coordinator) ||
                !holder->frontierLifetimePin.Release()) return false;
            holder->frontierLifetimeEntry = {};
        }
        if (owned.coordinatorCommitted) {
            if (!decisions.RollbackPreparedFrontierDecision(record.coordinator, record.coordinator)) return false;
            owned.coordinatorCommitted = false;
        }
        SchedulePageGroupView conditional{};
        PrivatePendingQueueFrontierBinding queueBinding;
        if (owned.groupBound[2]) {
            const auto* original = ResolveOriginalQueueConditionalBaseline(this, queueInstances, record.queue);
            if (original == nullptr || !timelinePool.ResolveScheduleGroupSliceProducer(record.conditionalMember, &conditional) ||
                conditional.frontier == nullptr || conditional.lease == nullptr ||
                !queueInstances.CapturePrivatePendingFrontierBinding(*original, originalQueueLifetimeHolders[record.queue.slot],
                    *conditional.frontier, timelinePool, transitionInstances, &queueBinding)) return false;
        }
        if (owned.decisionCommitted[1]) {
            if (!queueBinding.Valid() || !decisions.RollbackPrivatePendingQueueFrontierDecision(*conditional.frontier, timelinePool, queueBinding))
                return false;
            owned.decisionCommitted[1] = false;
            holder->QueueFiling().queueDecisionCommitted = false;
        }
        if (owned.decisionCommitted[0]) {
            SchedulePageGroupView initial{};
            if (!timelinePool.ResolveScheduleGroupSliceProducer(record.prerequisiteMember, &initial) || initial.frontier == nullptr ||
                !decisions.RollbackPreparedFrontierDecision(record.initialDecision,
                    child.pendingVariableReplacementEntry.coordinator, initial.frontier)) return false;
            owned.decisionCommitted[0] = false;
        }
        if (owned.groupBound[2]) {
            for (std::uint16_t member = 0; member < conditional.memberCount; ++member) {
                if (conditional.members == nullptr) return false;
                const auto arm = conditional.members[member];
                if (arm.slot >= initialFrontierArmPins.size()) return false;
                auto& pin = initialFrontierArmPins[arm.slot];
                if (!pin.pin.Valid()) continue;
                if (!SameOriginalSingleArm(pin.arm, arm) || pin.entry != record.descriptor.entry) return false;
                const auto* native = timelineArms.Resolve(arm);
                if (native == nullptr) return false;
                if (native->frontierAdmission != nullptr) {
                    if (native->frontierAdmission != conditional.frontier ||
                        !timelineArms.UnbindPrivatePendingQueueFrontierAdmission(pin.pin, *conditional.frontier,
                            *conditional.lease, timelinePool, decisions, queueBinding)) return false;
                } else if (!pin.pin.Release(0)) return false;
                pin.arm = {};
                pin.entry = {};
            }
        }
        for (std::uint32_t native : {2u, 0u, 1u}) {
            if (!owned.groupBound[native]) continue;
            if (!timelinePool.DetachScheduleGroupFrontier(child.pendingVariableReplacementGroups[owned.groupOffset + native], 0)) return false;
            owned.groupBound[native] = false;
        }
        if (record.sourceTransitionBinding.Valid()) {
            if (!transitionInstances.ReleaseFrontierBinding(record.sourceTransitionBinding)) return false;
            record.sourceTransitionBinding = {};
        }
        for (std::uint32_t member = 0; member < 2u; ++member) {
            if (!owned.decisionBound[member]) continue;
            if (!decisions.ReleaseFrontierDecisionBinding(member == 0 ? record.initialDecision : record.memberDecision)) return false;
            owned.decisionBound[member] = false;
        }
        if (owned.activationPrepared) {
            if (!decisions.FrontierActivationBindingsDetached(record.descriptor.entry, timelinePool, 0) ||
                !decisions.CancelPreparedFrontierActivation(record.coordinator)) return false;
            owned.activationPrepared = false;
        }
    }
    return true;
}

bool Engine::BindPrivatePendingVariableQueueEntries(EngineActionPlayScratch& child,
    const EngineImmediateEntryAttempt& attempt, const PrivateImmediateLanePlacementProof& placement) noexcept {
    const auto observe = [&](unsigned stage) noexcept {
#if defined(HARKEN_TEST_PACK_RESOURCE_OBSERVATION)
        if (privateInitialVcLaneTransferHookForTest != nullptr)
            privateInitialVcLaneTransferHookForTest(*this, child, stage, privateInitialVcLaneTransferContextForTest);
#endif
    };
    const auto& outer = child.frontierDescriptor;
    const auto& row = *child.row;
    for (std::uint32_t index = 0; index < child.pendingVariableReplacementQueueLaneCount; ++index) {
        auto& owned = child.pendingVariableReplacementQueueLanes[index];
        auto borrowed = BorrowQueueLaneRecord(*this, owned.continuation, owned.recordIndex);
        if (!borrowed || owned.queueIndex >= child.frontierQueueCount) return false;
        auto& record = *borrowed;
        auto* holder = ResolvePlayableService(child.storage.frontierQueues[owned.queueIndex].service);
        QueueInstanceSnapshot queue{};
        FrontierOwnerIdentity owner{};
        if (holder == nullptr || record.service != holder->identity || record.ownerInstance != holder->ownerInstance ||
            record.ownerEpoch != holder->ownerEpoch || !record.occupied || record.generation != owned.recordGeneration ||
            record.root != attempt.root || record.attemptGeneration != attempt.generation ||
            holder->queueFirstContinuationLane != owned.continuation ||
            holder->QueueFiling().queueSourceControlArmCount != (owned.natural ? 1u : 0u) ||
            !SameCanonicalDecision(record.initialDecision, holder->initialQueueEntryDecision) ||
            !SameCanonicalDecision(record.memberDecision, holder->QueueFiling().queueDecision) ||
            (owned.continuation && !record.prerequisiteMemberPin.Valid()) || !queueInstances.Capture(record.queue, &queue) ||
            !CapturePendingVariableReplacementQueueOwner(child, *holder, &owner)) return false;
        const auto findControl = [&](const ScheduleGroupSliceIdentity& identity, ImmediateLaneEvent* out) noexcept {
            bool found = false;
            for (std::uint32_t ordinal = 0; ordinal < child.pendingVariableReplacementPlacedEventCount; ++ordinal) {
                ImmediateLaneEvent event{};
                if (!immediateActionLane.CapturePrivatePlacedEvent(placement, ordinal, &event)) return false;
                if (event.event.frontier.group != identity || event.event.armToken.Valid()) continue;
                if (found) return false;
                *out = event;
                found = true;
            }
            return found;
        };
        ImmediateLaneEvent initialEvent{}, nextEvent{};
        if (!findControl(record.primaryGroup, &nextEvent) ||
            (owned.continuation && (!findControl(record.prerequisiteMember, &initialEvent) ||
                initialEvent.relativeFrame != 0 || initialEvent.event.frontier.entry != outer.entry ||
                initialEvent.event.frontier.owner != owner)) || nextEvent.event.frontier.entry != record.descriptor.entry ||
            nextEvent.event.executeFrame != record.descriptor.order.executeFrame) return false;
        EngineActionPlayScratch* future = nullptr;
        if (owned.continuation) {
        FrontierGroupBinding initial{};
        initial.role = FrontierGroupRole::EntryMember;
        initial.entry = outer.entry;
        initial.primary = outer.primary;
        initial.operation.kind = initialEvent.event.frontier.kind;
        initial.operation.owner = owner;
        initial.operation.group = record.prerequisiteMember;
        initial.operation.transport = timelinePool.Epoch();
        initial.operation.world = outer.worldGeneration;
        initial.operation.order = {initialEvent.event.executeFrame, initialEvent.event.logicCommitSequence,
            initialEvent.event.executionOrdinal, initialEvent.event.eventIndex, initialEvent.event.transactionOrdinal,
            initialEvent.event.subeventPhase, initialEvent.event.rowSequence};
        initial.operation.program = initialEvent.event.program.program;
        initial.operation.programGeneration = initialEvent.event.program.programGeneration;
        initial.queueInitial = {record.queue.slot, record.queue.generation, queue.logicMirror.version,
            queue.programSemanticFingerprint};
        if (owner != outer.entry.owner && (owner.parent != outer.entry.owner.child ||
                owner.parentEpoch != outer.entry.owner.childEpoch)) {
            std::uint32_t matches = 0;
            for (std::uint32_t control = 0; control < child.pendingVariableReplacementControlCount; ++control) {
                const auto* service = ResolvePlayableService(child.pendingVariableReplacementControls[control].service);
                if (service == nullptr || service->ownerInstance != owner.parent || service->ownerEpoch != owner.parentEpoch) continue;
                SchedulePageGroupView parent{};
                if (!timelinePool.ResolveScheduleGroupSliceProducer(child.pendingVariableReplacementGroups[control + 1u], &parent) ||
                    parent.frontier == nullptr || !parent.frontier->variableSide.Valid() ||
                    !initial.queueDescendant.Freeze(child.pendingVariableReplacementGroups[control + 1u], parent.frontier->variableSide)) return false;
                ++matches;
            }
            if (matches != 1) return false;
        }
        if (!timelinePool.BindScheduleGroupFrontier(record.prerequisiteMember, initial)) return false;
        owned.groupBound[1] = true;
        SchedulePageGroupView native{};
        if (!timelinePool.ResolveScheduleGroupSliceProducer(record.prerequisiteMember, &native) || native.frontier == nullptr ||
            native.lease == nullptr || native.memberCount != 0 ||
            !queueInstances.BindFrontierInitial(record.queue, *native.frontier, timelinePool) ||
            !decisions.BindFrontierDecision(record.initialDecision, *native.frontier, timelinePool)) return false;
        owned.decisionBound[0] = true;
        for (std::uint32_t candidate = 0; candidate < child.queueFutureAttemptCount; ++candidate) {
            auto* entry = FindFrontierAttempt(*this, child.storage.queueFutureAttempts[candidate]);
            if (entry == nullptr) return false;
            if (entry->continuationService.token != record.service) continue;
            if (future != nullptr || entry->row != holder) return false;
            future = entry;
        }
        if (future == nullptr || future->queueSuccessorVoiceStartCount + holder->QueueFiling().queueSourceControlArmCount !=
            holder->QueueFiling().queueTransitionGroupArmCount) return false;
        if (future->queueInitialLaneArmGroupPrepared) {
            if (!armGroups.CommitPrepared(future->queueInitialLaneArmGroup)) return false;
            future->queueInitialLaneArmGroupPrepared = false;
        }
        const DecisionParticipantRef participant{DecisionParticipantKind::QueueInstance, record.queue.slot, record.queue.generation};
        DecisionCommitPayload payload{};
        payload.participants = &participant;
        payload.participantCount = 1;
        payload.pages = {static_cast<std::uint32_t>(record.prerequisiteMember.committedRow),
            record.prerequisiteMember.rowClaimGeneration};
        payload.armGroup = holder->QueuePayload().queueInitialLaneArmGroup;
        if (!decisions.Commit(record.initialDecision, payload)) return false;
        owned.decisionCommitted[0] = true;
        } else {
            const auto& current = child.storage.frontierQueues[owned.queueIndex].current;
            if (!current.canonicalInitial || current.leafCount != 1u || current.voices[0] == nullptr) return false;
            std::uint32_t sourceIndex = UINT32_MAX;
            for (std::uint32_t leaf = 0; leaf < child.voiceStartCount; ++leaf) {
                if (&child.voiceStarts[leaf] != current.voices[0]) continue;
                if (sourceIndex != UINT32_MAX) return false;
                sourceIndex = leaf;
            }
            if (sourceIndex == UINT32_MAX) return false;
            const auto controlIndex = child.pendingVariableReplacementLeaves[sourceIndex].controlIndex;
            if (controlIndex >= child.pendingVariableReplacementControlCount) return false;
            const auto& control = child.pendingVariableReplacementControls[controlIndex];
            const auto* service = ResolvePlayableService(control.service);
            const auto& source = child.voiceStarts[sourceIndex];
            SchedulePageGroupView parent{};
            const auto identity = child.pendingVariableReplacementGroups[controlIndex + 1u];
            if (service == nullptr || service->ownerInstance != owner.parent || service->ownerEpoch != owner.parentEpoch ||
                !control.decision.Valid() || source.renderHandle != current.canonicalSourceRender ||
                !(source.armPreparation.target == current.canonicalSourceTarget) ||
                !SameCanonicalDecision(source.armPreparation.parentGroup.decision, control.decision) ||
                !timelinePool.ResolveScheduleGroupSliceProducer(identity, &parent) || parent.frontier == nullptr ||
                !parent.frontier->variableSide.Valid() || parent.frontier->entry != outer.entry) return false;
            record.prerequisiteMember = identity;
            auto& original = *record.future;
            if (original.parentPin.Valid() || record.prerequisiteMemberPin.Valid() ||
                !decisions.AcquireFuturePin(outer.entry.coordinator, &original.parentPin) ||
                !timelinePool.AcquireScheduleGroupReader(record.prerequisiteMember, &record.prerequisiteMemberPin)) return false;
            original.parentEntry = outer.entry;
            original.bindingArmPinEntry = outer.entry;
        }
        if (!decisions.CommitPreparedReservation(&record.coordinatorReservation, row.ticket, &record.coordinator) ||
            !decisions.PrepareFrontierActivation(record.coordinator, record.descriptor, timelinePool)) return false;
        owned.activationPrepared = true;
        if (!armGroups.CommitPrepared(record.coordinatorArmGroup)) return false;
        record.coordinatorArmGroupPrepared = false;
        FrontierGroupBinding primary{};
        primary.role = FrontierGroupRole::Coordinator;
        primary.entry = record.descriptor.entry;
        primary.prerequisite = outer.entry;
        primary.prerequisiteMember = record.prerequisiteMember;
        primary.primary = record.primaryGroup;
        primary.operation.kind = nextEvent.event.frontier.kind;
        primary.operation.owner = owner;
        primary.operation.group = record.primaryGroup;
        primary.operation.transport = timelinePool.Epoch();
        primary.operation.world = record.descriptor.worldGeneration;
        primary.operation.order = record.descriptor.order;
        if (!timelinePool.BindScheduleGroupFrontier(record.primaryGroup, primary)) return false;
        owned.groupBound[0] = true;
        if (owned.natural) {
            if (record.continuation != nullptr) record.continuation->version = {queue.pendingVersion};
            TransitionInstanceSnapshot transition{};
            if (!transitionInstances.Capture(holder->QueueFiling().queueTransition, &transition) ||
                transition.state != TransitionAudibleGateState::Replaceable || transition.retiredAtAudioSequence != 0 ||
                transition.audibleFrame != record.descriptor.order.executeFrame) return false;
            std::array<SchedulePageGroupView, 2> pair{};
            const std::array<ScheduleGroupSliceIdentity, 2> identities{record.conditionalMember, record.targetMember};
            for (std::uint32_t slice = 0; slice < 2u; ++slice) {
                FrontierGroupBinding binding{};
                binding.role = slice == 0u ? FrontierGroupRole::EntryMember : FrontierGroupRole::Future;
                binding.entry = record.descriptor.entry;
                binding.primary = record.primaryGroup;
                binding.operation.kind = FrontierOperationKind::Dependent;
                binding.operation.owner = owner;
                binding.operation.order = {holder->QueuePayload().queueUnplacedGroupFrames[(owned.continuation ? 1u : 0u) + slice],
                    row.ticket, row.Invocation().actionExecutionOrdinal, index + 1u, index + 1u,
                    slice == 0u ? 30u : 40u, nextEvent.event.rowSequence + slice + 1u};
                if (!CapturePendingVariableQueueTimingOrdinal(*holder, binding.operation.order.executeFrame,
                        &binding.operation.order.executionOrdinal)) return false;
                binding.operation.group = identities[slice];
                binding.operation.transport = timelinePool.Epoch();
                binding.operation.world = outer.worldGeneration;
                binding.transition = {holder->QueueFiling().queueTransition.slot, holder->QueueFiling().queueTransition.generation, transition.audibleFrame};
                const FrontierQueueConditionalIdentity conditional{record.queue.slot, record.queue.generation,
                    queue.logicMirror.version, queue.pendingVersion, holder->QueuePayload().queueCurrentOccurrence, holder->QueueFiling().queueSuccessorOccurrence};
                if (owned.continuation) binding.queueConditional = conditional;
                else {
                    binding.queueInitial = {record.queue.slot, record.queue.generation, queue.logicMirror.version,
                        queue.programSemanticFingerprint};
                    if (slice == 1u) {
                        if (!SameCanonicalDecision(holder->QueuePayload().canonicalInitialQueueDecision, record.memberDecision)) return false;
                        binding.canonicalInitialCompletion = true;
                        binding.queueInitialCompletion = conditional;
                    }
                }
                const auto nativeIndex = (owned.continuation ? 2u : 1u) + slice;
                if (!timelinePool.BindScheduleGroupFrontier(identities[slice], binding)) return false;
                owned.groupBound[nativeIndex] = true;
                if (!timelinePool.ResolveScheduleGroupSliceProducer(identities[slice], &pair[slice]) ||
                    pair[slice].frontier == nullptr || pair[slice].lease == nullptr || pair[slice].memberCount != 2u ||
                    pair[slice].sourceControlCount != 1u ||
                    !(owned.continuation ?
                        queueInstances.BindFrontierConditional(record.queue, *pair[slice].frontier, timelinePool) :
                        slice != 0u || queueInstances.BindFrontierInitial(record.queue, *pair[slice].frontier, timelinePool)) ||
                    !decisions.BindFrontierDecision(record.memberDecision, *pair[slice].frontier, timelinePool)) return false;
                owned.decisionBound[1] = true;
                if (slice == 0u) {
                    if (record.sourceTransitionBinding.Valid() ||
                        !transitionInstances.BindFrontier(holder->QueueFiling().queueTransition, *pair[slice].frontier, timelinePool)) return false;
                    record.sourceTransitionBinding = holder->QueueFiling().queueTransition;
#if defined(HARKEN_TEST_TIMELINE_CAPACITY_OVERRIDE)
                    if (detail::RefusePendingVariablePrepareForTest(*this, child,
                            detail::PendingVariablePrepareStageForTest::QueuePreludeBound, index)) return false;
#endif
                }
            }
            const DecisionParticipantRef participant{DecisionParticipantKind::QueueInstance, record.queue.slot, record.queue.generation};
            DecisionCommitPayload payload{};
            payload.participants = &participant;
            payload.participantCount = 1u;
            payload.pages = {static_cast<std::uint32_t>(record.conditionalMember.committedRow), record.conditionalMember.rowClaimGeneration};
            payload.armGroup = holder->QueueFiling().queueArmGroup;
            if (!decisions.Commit(record.memberDecision, payload)) return false;
            owned.decisionCommitted[1] = true;
            holder->QueueFiling().queueDecisionCommitted = true;
            const auto* original = ResolveOriginalQueueConditionalBaseline(this, queueInstances, record.queue);
            if (original == nullptr) return false;
            for (std::uint32_t member = 0; member < 2u; ++member) {
                const auto arm = holder->QueueFiling().queueTransitionGroupArms[member];
                const auto slice = member == 0u ? 0u : 1u;
                const auto& native = pair[slice];
                PrivatePendingQueueFrontierBinding queueBinding;
                if (native.members == nullptr || !SameOriginalSingleArm(native.members[member], arm) ||
                    arm.slot >= initialFrontierArmPins.size() ||
                    !queueInstances.CapturePrivatePendingFrontierBinding(*original, originalQueueLifetimeHolders[record.queue.slot],
                        *native.frontier, timelinePool, transitionInstances, &queueBinding, pair[1u - slice].frontier,
                        &compositeCompletionOwners)) return false;
                auto& pin = initialFrontierArmPins[arm.slot];
                if (pin.pin.Valid() || !timelineArms.PinFrontierReader(arm, &pin.pin)) return false;
                pin.arm = arm;
                pin.entry = owned.continuation ? record.descriptor.entry : outer.entry;
                if (!timelineArms.BindFrontierAdmission(arm, *native.frontier, *native.lease)) return false;
                std::uint32_t eventOrdinal = UINT32_MAX;
                for (std::uint32_t ordinal = 0; ordinal < child.pendingVariableReplacementPlacedEventCount; ++ordinal) {
                    ImmediateLaneEvent event{};
                    if (!immediateActionLane.CapturePrivatePlacedEvent(placement, ordinal, &event)) return false;
                    if (!SameOriginalSingleArm(event.event.armToken, arm)) continue;
                    const auto* program = event.event.program.program;
                    if (program == nullptr || program->payloads == nullptr || event.event.payload >= program->payloadCount) return false;
                    const auto kind = program->payloads[event.event.payload].kind;
                    if (member == 0u ? kind != TimelineEventKind::Envelope : kind != TimelineEventKind::Start) continue;
                    if (eventOrdinal != UINT32_MAX) return false;
                    eventOrdinal = ordinal;
                }
                if (eventOrdinal == UINT32_MAX || !(member == 0u ?
                    timelineArms.BindPrivatePendingQueueFrontierControl(pin.pin, *native.frontier, *native.lease,
                        timelinePool, decisions, queueBinding, originalQueueGroupHolders[identities[slice].committedRow],
                        originalQueueGroupHolders[outer.primary.committedRow], immediateActionLane, placement, eventOrdinal) :
                    timelineArms.BindPrivatePendingQueueFrontierStart(pin.pin, *native.frontier, *native.lease,
                        timelinePool, decisions, queueBinding, originalQueueGroupHolders[identities[slice].committedRow],
                        originalQueueGroupHolders[outer.primary.committedRow], immediateActionLane, placement, eventOrdinal))) return false;
#if defined(HARKEN_TEST_TIMELINE_CAPACITY_OVERRIDE)
                if (member == 0u && detail::RefusePendingVariablePrepareForTest(*this, child,
                        detail::PendingVariablePrepareStageForTest::QueueSourceControlBound, index)) return false;
#endif
            }
            const DecisionParticipantRef subdecision{DecisionParticipantKind::Subdecision, record.memberDecision.slot, record.memberDecision.generation};
            payload.participants = &subdecision;
            payload.pages = {static_cast<std::uint32_t>(record.primaryGroup.committedRow), record.primaryGroup.rowClaimGeneration};
            payload.armGroup = record.coordinatorArmGroup;
            if (!decisions.Commit(record.coordinator, payload)) return false;
            owned.coordinatorCommitted = true;
            observe(615);
            continue;
        }
        FrontierGroupBinding conditional{};
        conditional.role = FrontierGroupRole::EntryMember;
        conditional.entry = record.descriptor.entry;
        conditional.primary = record.primaryGroup;
        conditional.operation.kind = FrontierOperationKind::Dependent;
        conditional.operation.owner = owner;
        conditional.operation.order = {record.descriptor.order.executeFrame, row.ticket,
            row.Invocation().actionExecutionOrdinal, index + 1u, index + 1u, 11u, nextEvent.event.rowSequence + 1u};
        if (!CapturePendingVariableQueueTimingOrdinal(*holder, conditional.operation.order.executeFrame,
                &conditional.operation.order.executionOrdinal)) return false;
        conditional.operation.group = record.conditionalMember;
        conditional.operation.transport = timelinePool.Epoch();
        conditional.operation.world = record.descriptor.worldGeneration;
        conditional.queueConditional = {record.queue.slot, record.queue.generation, queue.logicMirror.version,
            queue.pendingVersion, holder->QueuePayload().queueCurrentOccurrence, holder->QueueFiling().queueSuccessorOccurrence};
        if (holder->QueueFiling().queueTransition.Valid()) {
            TransitionInstanceSnapshot transition{};
            if (!transitionInstances.Capture(holder->QueueFiling().queueTransition, &transition) ||
                transition.state != TransitionAudibleGateState::Replaceable || transition.retiredAtAudioSequence != 0 ||
                transition.audibleFrame != record.descriptor.order.executeFrame) return false;
            conditional.transition = {holder->QueueFiling().queueTransition.slot, holder->QueueFiling().queueTransition.generation, transition.audibleFrame};
        }
        record.continuation->version = {queue.pendingVersion};
        if (!timelinePool.BindScheduleGroupFrontier(record.conditionalMember, conditional)) return false;
        owned.groupBound[2] = true;
        SchedulePageGroupView native{};
        if (!timelinePool.ResolveScheduleGroupSliceProducer(record.conditionalMember, &native) || native.frontier == nullptr ||
            native.lease == nullptr || native.memberCount != future->queueSuccessorVoiceStartCount || native.sourceControlCount != 0 ||
            !queueInstances.BindFrontierConditional(record.queue, *native.frontier, timelinePool)) return false;
        if (holder->QueueFiling().queueTransition.Valid()) {
            if (record.sourceTransitionBinding.Valid() ||
                !transitionInstances.BindFrontier(holder->QueueFiling().queueTransition, *native.frontier, timelinePool)) return false;
            record.sourceTransitionBinding = holder->QueueFiling().queueTransition;
        }
        if (!decisions.BindFrontierDecision(record.memberDecision, *native.frontier, timelinePool)) return false;
        owned.decisionBound[1] = true;
        const DecisionParticipantRef participant{DecisionParticipantKind::QueueInstance, record.queue.slot, record.queue.generation};
        DecisionCommitPayload payload{};
        payload.participants = &participant;
        payload.participantCount = 1;
        payload.pages = {static_cast<std::uint32_t>(record.conditionalMember.committedRow), record.conditionalMember.rowClaimGeneration};
        payload.armGroup = holder->QueueFiling().queueArmGroup;
        if (!decisions.Commit(record.memberDecision, payload)) return false;
        owned.decisionCommitted[1] = true;
        holder->QueueFiling().queueDecisionCommitted = true;
        const auto* original = ResolveOriginalQueueConditionalBaseline(this, queueInstances, record.queue);
        PrivatePendingQueueFrontierBinding queueBinding;
        if (original == nullptr || !queueInstances.CapturePrivatePendingFrontierBinding(*original,
                originalQueueLifetimeHolders[record.queue.slot], *native.frontier, timelinePool, transitionInstances, &queueBinding) ||
            record.conditionalMember.committedRow >= originalQueueGroupHolders.size() || outer.primary.committedRow >= originalQueueGroupHolders.size())
            return false;
        for (std::uint32_t member = 0; member < future->queueSuccessorVoiceStartCount; ++member) {
            const auto arm = future->queueSuccessorVoiceStarts[member].arm;
            if (native.members == nullptr || !SameOriginalSingleArm(native.members[member], arm) ||
                arm.slot >= initialFrontierArmPins.size()) return false;
            auto& pin = initialFrontierArmPins[arm.slot];
            if (pin.pin.Valid() || !timelineArms.PinFrontierReader(arm, &pin.pin)) return false;
            pin.arm = arm;
            pin.entry = record.descriptor.entry;
            if (!timelineArms.BindFrontierAdmission(arm, *native.frontier, *native.lease)) return false;
            std::uint32_t eventOrdinal = UINT32_MAX;
            for (std::uint32_t ordinal = 0; ordinal < child.pendingVariableReplacementPlacedEventCount; ++ordinal) {
                ImmediateLaneEvent event{};
                if (!immediateActionLane.CapturePrivatePlacedEvent(placement, ordinal, &event)) return false;
                if (!SameOriginalSingleArm(event.event.armToken, arm)) continue;
                const auto* program = event.event.program.program;
                if (program == nullptr || program->payloads == nullptr || event.event.payload >= program->payloadCount) return false;
                if (program->payloads[event.event.payload].kind != TimelineEventKind::Start) continue;
                if (eventOrdinal != UINT32_MAX) return false;
                eventOrdinal = ordinal;
            }
            if (eventOrdinal == UINT32_MAX || !timelineArms.BindPrivatePendingQueueFrontierStart(pin.pin,
                    *native.frontier, *native.lease, timelinePool, decisions, queueBinding,
                    originalQueueGroupHolders[record.conditionalMember.committedRow], originalQueueGroupHolders[outer.primary.committedRow],
                    immediateActionLane, placement, eventOrdinal)) return false;
        }
        const DecisionParticipantRef subdecision{DecisionParticipantKind::Subdecision, record.memberDecision.slot, record.memberDecision.generation};
        payload.participants = &subdecision;
        payload.pages = {static_cast<std::uint32_t>(record.primaryGroup.committedRow), record.primaryGroup.rowClaimGeneration};
        payload.armGroup = record.coordinatorArmGroup;
        if (!decisions.Commit(record.coordinator, payload)) return false;
        owned.coordinatorCommitted = true;
        observe(615);
    }
    return true;
}

bool Engine::BindPrivatePendingVariableGroupEntry(EngineActionPlayScratch& producer,
    const EngineImmediateEntryAttempt& attempt, const PrivateImmediateLanePlacementProof& placement) noexcept {
    if (pendingVariableGroupReplacementActive) return false;
    auto* group = OriginalPendingVariableGroupForReprepare(producer, attempt);
    const auto* original = OriginalPrivateCommittedPendingVariableGroupChildren(producer, attempt, placement);
    if (group == nullptr || original == nullptr) return false;
    auto& child = *FindFrontierAttempt(*this, group->reprepare_.replacementChildren);
    auto& owned = child.pendingVariableReplacementEntry;
    auto& descriptor = child.frontierDescriptor;
    auto& row = *producer.row;
    if (owned.coordinator.Valid() || !child.pendingVariableReplacementCoordinator.Valid() ||
        !descriptor.Valid() || !(descriptor.primary == child.pendingVariableReplacementGroups[0])) return false;
    descriptor.initialVariables = group->cut;
    std::array<FrontierGroupBinding, EngineActionPlayScratch::kPendingVariableReplacementControlCapacity + 1u> bindings{};
    std::uint32_t controlOrdinal = 0;
    for (std::uint32_t slot = 0; slot <= child.pendingVariableReplacementControlCount; ++slot) {
        const auto& nativeGroup = child.pendingVariableReplacementGroups[slot];
        if (!nativeGroup.Valid()) continue;
        const auto decision = slot == 0 ? child.pendingVariableReplacementCoordinator.Token()
            : child.pendingVariableReplacementControls[slot - 1u].decision;
        FrontierOwnerIdentity owner = descriptor.entry.owner;
        if (slot != 0 && (!MatchesPendingVariableReplacementControl(child, *group, slot - 1u) ||
            !CapturePendingVariableReplacementControlOwner(child, slot - 1u, &owner))) return false;
        const auto* control = decisions.PrepareFrontierControlProgram(decision, producer.storage.generation);
        if (control == nullptr || !SameCanonicalDecision(nativeGroup.decision, decision)) return false;
        ImmediateLaneEvent selected{};
        bool found = false;
        for (std::uint32_t ordinal = 0; ordinal < child.pendingVariableReplacementPlacedEventCount; ++ordinal) {
            ImmediateLaneEvent event{};
            if (!immediateActionLane.CapturePrivatePlacedEvent(placement, ordinal, &event)) return false;
            if (!(event.event.frontier.group == nativeGroup) || event.event.armToken.Valid()) continue;
            if (found || event.futureGroupedStart || event.relativeFrame != 0 ||
                event.event.program.program != control || event.event.program.programGeneration != control->generation ||
                !(event.event.frontier.entry == descriptor.entry) ||
                event.event.frontier.owner != owner ||
                event.event.frontier.kind != FrontierOperationKind::Entry ||
                event.event.frontier.entryEventOrdinal != controlOrdinal ||
                event.event.logicCommitSequence != row.ticket ||
                event.event.executionOrdinal != row.Invocation().actionExecutionOrdinal ||
                event.event.ownerInstanceHandle != owner.child ||
                event.event.ownerInstanceScheduleEpoch != owner.childEpoch) return false;
            selected = event;
            found = true;
        }
        if (!found) return false;
        ++controlOrdinal;
        auto& binding = bindings[slot];
        binding.role = slot == 0 ? FrontierGroupRole::Coordinator : FrontierGroupRole::EntryMember;
        binding.entry = descriptor.entry;
        binding.primary = descriptor.primary;
        binding.operation.kind = FrontierOperationKind::Entry;
        binding.operation.owner = owner;
        const auto& event = selected.event;
        binding.operation.order = {descriptor.order.executeFrame, event.logicCommitSequence, event.executionOrdinal,
            event.eventIndex, event.transactionOrdinal, event.subeventPhase, event.rowSequence};
        binding.operation.group = nativeGroup;
        binding.operation.transport = timelinePool.Epoch();
        binding.operation.world = descriptor.worldGeneration;
        if (slot == 0) {
            if (!(binding.operation.order == descriptor.order)) return false;
            binding.initialVariables = descriptor.initialVariables;
        } else {
            VariableControlActivationProof proof{};
            const auto& ownerControl = child.pendingVariableReplacementControls[slot - 1u];
            if (!variableControlInstances.ProveActivation(ownerControl.instance, decision, &proof) ||
                proof.side != ownerControl.side || proof.bank.slot != ownerControl.bank.slot ||
                proof.bank.generation != ownerControl.bank.generation) return false;
            binding.operation.program = control;
            binding.operation.programGeneration = producer.storage.generation;
            binding.variableSide = {proof.instance.slot, proof.instance.generation,
                static_cast<std::uint8_t>(proof.side), proof.sideGeneration, proof.bank.slot, proof.bank.generation};
        }
    }
    const auto currentQueues = std::count_if(child.pendingVariableReplacementQueueLanes.begin(),
        child.pendingVariableReplacementQueueLanes.begin() + child.pendingVariableReplacementQueueLaneCount,
        [](const auto& queue) { return queue.continuation; });
    if (controlOrdinal + currentQueues != descriptor.expectedMemberCount + 1u) return false;
    owned.coordinator = child.pendingVariableReplacementCoordinator.Token();
    owned.coordinatorInput = child.pendingVariableReplacementCoordinator.OriginalRequest();
    owned.coordinatorBaseline = ResolveOriginalSingleDecisionBaseline(this, decisions, owned.coordinator);
    owned.ticket = row.ticket;
    if (owned.coordinatorBaseline == nullptr ||
        !decisions.MatchesOriginalDecisionFactory(*owned.coordinatorBaseline, owned.coordinatorInput)) return false;
    DecisionToken committed{};
    if (!decisions.CommitPreparedReservation(&child.pendingVariableReplacementCoordinator, row.ticket, &committed))
        return false;
    owned.ticketIssued = true;
    if (!SameCanonicalDecision(committed, owned.coordinator) ||
        !decisions.PrepareFrontierActivation(owned.coordinator, descriptor, timelinePool)) return false;
    owned.activationPrepared = true;
    if (!timelinePool.BindScheduleGroupFrontier(descriptor.primary, bindings[0])) return false;
    owned.primaryBound = true;
    for (std::uint32_t side = 0; side < child.pendingVariableReplacementControlCount; ++side) {
        const auto& identity = child.pendingVariableReplacementGroups[side + 1u];
        if (!identity.Valid()) continue;
        SchedulePageGroupView native{};
        if (!timelinePool.BindScheduleGroupFrontier(identity, bindings[side + 1u])) return false;
        owned.groupBound[side] = true;
        if (!timelinePool.ResolveScheduleGroupSliceProducer(identity, &native) || native.frontier == nullptr ||
            native.lease == nullptr ||
            !variableControlInstances.BindFrontierSide(child.pendingVariableReplacementControls[side].instance,
                *native.frontier, timelinePool)) return false;
        owned.sideBound[side] = true;
#if defined(HARKEN_TEST_TIMELINE_CAPACITY_OVERRIDE)
        if (side == 1u && detail::ConsumePrivateVcSecondSideFailureForTest()) return false;
#endif
        if (!decisions.BindFrontierDecision(identity.decision, *native.frontier, timelinePool)) return false;
        owned.decisionBound[side] = true;
        std::array<TimelineArmToken, kMaxKnownScheduleLeaves> members{};
        std::uint16_t memberCount = 0;
        for (std::uint32_t index = 0; index < child.pendingVariableReplacementLeafCount; ++index) {
            const auto& leaf = child.pendingVariableReplacementLeaves[index];
            if (leaf.controlIndex != side) continue;
            const auto arm = child.voiceStarts[index].arm;
            TimelineArmObservation observation{};
            if (memberCount >= members.size() || memberCount >= native.memberCount || native.members == nullptr ||
                leaf.nativeMemberOrdinal != memberCount ||
                !OriginalSourceSubmissionRegistry::SameToken(native.members[memberCount], arm) ||
                !timelineArms.Observe(arm, &observation) || observation.state != ArmState::PendingApply ||
                !SameCanonicalDecision(observation.parentGroup.decision, identity.decision) ||
                observation.memberIndex != memberCount || observation.startedBlockSequence != 0) return false;
            members[memberCount++] = arm;
        }
        if (memberCount != native.memberCount) return false;
        if (side < 2u) {
            if (!armGroups.Reserve(identity.decision, members.data(), memberCount, &owned.sideGroups[side])) return false;
        } else {
            const auto& control = child.pendingVariableReplacementControls[side];
            ArmGroupSnapshot held{};
            if (!armGroups.Capture(control.armGroup, &held) || !SameCanonicalDecision(held.parent, identity.decision) ||
                held.memberCount != memberCount || held.ackedCount != 0 || held.tombstonedCount != 0 ||
                held.maxTombstoneSequence != 0) return false;
            owned.sideGroups[side] = control.armGroup;
        }
        const auto& variable = native.frontier->variableSide;
        const DecisionParticipantRef participant{DecisionParticipantKind::Variable, variable.slot, variable.generation};
        DecisionCommitPayload payload{};
        payload.participants = &participant;
        payload.participantCount = 1;
        payload.pages = {static_cast<std::uint32_t>(identity.committedRow), identity.rowClaimGeneration};
        payload.armGroup = owned.sideGroups[side];
        if (!decisions.Commit(identity.decision, payload)) return false;
        owned.sideCommitted[side] = true;
    }
    if (!BindPrivatePendingVariableQueueEntries(child, attempt, placement)) return false;
    if (!armGroups.Reserve(owned.coordinator, nullptr, 0, &owned.coordinatorGroup)) return false;
    std::array<DecisionParticipantRef, EngineActionPlayScratch::kPendingVariableReplacementControlCapacity +
        EngineActionPlayScratch::kPendingVariableReplacementQueueCapacity> participants{};
    std::uint32_t participantCount = 0;
    for (std::uint32_t side = 0; side < child.pendingVariableReplacementControlCount; ++side) {
        if (!owned.decisionBound[side]) continue;
        const auto decision = child.pendingVariableReplacementGroups[side + 1u].decision;
        participants[participantCount++] = {DecisionParticipantKind::Subdecision, decision.slot, decision.generation};
    }
    for (std::uint32_t index = 0; index < child.pendingVariableReplacementQueueLaneCount; ++index) {
        const auto& queue = child.pendingVariableReplacementQueueLanes[index];
        if (!queue.continuation) continue;
        if (!queue.decisionCommitted[0] || queue.recordIndex >= queueContinuationRecords.size()) return false;
        const auto decision = queueContinuationRecords[queue.recordIndex].initialDecision;
        participants[participantCount++] = {DecisionParticipantKind::Subdecision, decision.slot, decision.generation};
    }
    if (participantCount != descriptor.expectedMemberCount) return false;
    DecisionCommitPayload payload{};
    payload.participants = participants.data();
    payload.participantCount = participantCount;
    payload.pages = {static_cast<std::uint32_t>(descriptor.primary.committedRow), descriptor.primary.rowClaimGeneration};
    payload.armGroup = owned.coordinatorGroup;
    if (!decisions.Commit(owned.coordinator, payload)) return false;
    owned.coordinatorCommitted = true;
#if defined(HARKEN_TEST_TIMELINE_CAPACITY_OVERRIDE)
    if (detail::RefusePendingVariablePrepareForTest(*this, child,
            detail::PendingVariablePrepareStageForTest::BoundSides, 0)) return false;
    if (detail::ConsumePrivateVcEntryReadUseFailureForTest()) return false;
#endif
    if (!variables.PrepareFrontierEntryReadUse(group->cut, decisions, timelinePool, descriptor)) return false;
    owned.entryReadUsePrepared = true;
    for (std::uint32_t index = 0; index < child.voiceStartCount; ++index) {
        const auto arm = child.voiceStarts[index].arm;
        const auto side = child.pendingVariableReplacementLeaves[index].controlIndex;
        SchedulePageGroupView native{};
        if (arm.slot >= initialFrontierArmPins.size() || !owned.sideCommitted[side] ||
            !timelinePool.ResolveScheduleGroupSliceProducer(child.pendingVariableReplacementGroups[side + 1u], &native) ||
            native.frontier == nullptr || native.lease == nullptr) return false;
        auto& pin = initialFrontierArmPins[arm.slot];
        if (pin.pin.Valid() || !timelineArms.PinFrontierReader(arm, &pin.pin)) return false;
        pin.arm = arm;
        pin.entry = descriptor.entry;
        owned.armPinned[index] = true;
#if defined(HARKEN_TEST_TIMELINE_CAPACITY_OVERRIDE)
        if (detail::ConsumePrivateVcArmAdmissionFailureForTest(true)) return false;
#endif
        if (!timelineArms.BindFrontierAdmission(arm, *native.frontier, *native.lease)) return false;
        owned.admissionBound[index] = true;
#if defined(HARKEN_TEST_TIMELINE_CAPACITY_OVERRIDE)
        if (detail::ConsumePrivateVcArmAdmissionFailureForTest(false)) return false;
#endif
    }
    for (std::uint32_t index = 0; index < child.voiceStartCount; ++index) {
        const auto arm = child.voiceStarts[index].arm;
        const auto side = child.pendingVariableReplacementLeaves[index].controlIndex;
        SchedulePageGroupView native{};
        if (!timelinePool.ResolveScheduleGroupSliceProducer(child.pendingVariableReplacementGroups[side + 1u], &native) ||
            native.frontier == nullptr || native.lease == nullptr) return false;
        std::uint32_t selected = UINT32_MAX;
        for (std::uint32_t ordinal = 0; ordinal < child.pendingVariableReplacementPlacedEventCount; ++ordinal) {
            ImmediateLaneEvent event{};
            if (!immediateActionLane.CapturePrivatePlacedEvent(placement, ordinal, &event)) return false;
            if (!SameOriginalSingleArm(event.event.armToken, arm)) continue;
            if (selected != UINT32_MAX) return false;
            selected = ordinal;
        }
        if (selected == UINT32_MAX || !timelineArms.BindPrivatePendingFrontierStart(initialFrontierArmPins[arm.slot].pin,
                *native.frontier, *native.lease, timelinePool, decisions, immediateActionLane, placement, selected)) return false;
    }
    return true;
}

bool Engine::CancelPrivatePendingVariableGroupEntry(OriginalPendingVariableGroupHolder& group,
    EngineActionPlayScratch& child) noexcept {
    auto& owned = child.pendingVariableReplacementEntry;
    if (!owned.coordinator.Valid()) return !child.pendingVariableReplacementPublicationPin.Valid();
    if (child.pendingVariableReplacementControlCount > owned.groupBound.size() ||
        child.pendingVariableReplacementControlCount >= child.pendingVariableReplacementGroups.size()) return false;
    const auto& descriptor = child.frontierDescriptor;
    if (!SameCanonicalDecision(owned.coordinator, descriptor.entry.coordinator) ||
        owned.coordinatorBaseline == nullptr ||
        ResolveOriginalSingleDecisionBaseline(this, decisions, owned.coordinator) != owned.coordinatorBaseline ||
        !decisions.MatchesOriginalDecisionFactory(*owned.coordinatorBaseline, owned.coordinatorInput)) return false;
    // Preserve every Decision and admission until the native frontier claims return.
    if (owned.primaryBound && !timelinePool.PrivateImmediateLaneFrontierRollbackReady(descriptor.primary)) return false;
    for (std::uint32_t side = 0; side < child.pendingVariableReplacementControlCount; ++side) {
        if (owned.groupBound[side] && !timelinePool.PrivateImmediateLaneFrontierRollbackReady(
                child.pendingVariableReplacementGroups[side + 1u])) return false;
    }
    auto& publicationPin = child.pendingVariableReplacementPublicationPin;
    if (publicationPin.Valid() && (publicationPin.Owner() != &decisions ||
        !SameCanonicalDecision(publicationPin.Token(), owned.coordinator) || !publicationPin.Release())) return false;
    for (std::uint32_t index = 0; index < child.variableControlNestedVariableControlCount; ++index) {
        auto* service = ResolvePlayableService(child.variableControlNestedServices[index]);
        if (service == nullptr) return false;
        if (!service->frontierLifetimePin.Valid()) continue;
        if (service->frontierLifetimeEntry != descriptor.entry || service->frontierLifetimePin.Owner() != &decisions ||
            !SameCanonicalDecision(service->frontierLifetimePin.Token(), owned.coordinator) ||
            !service->frontierLifetimePin.Release()) return false;
        service->frontierLifetimeEntry = {};
    }
    if (owned.coordinatorCommitted) {
        if (!decisions.RollbackPreparedFrontierDecision(owned.coordinator, owned.coordinator)) return false;
        owned.coordinatorCommitted = false;
    }
    if (!CancelPrivatePendingVariableQueueEntries(child)) return false;
    for (std::uint32_t side = 0; side < child.pendingVariableReplacementControlCount; ++side) {
        const auto& identity = child.pendingVariableReplacementGroups[side + 1u];
        if (owned.sideCommitted[side]) {
            SchedulePageGroupView native{};
            if (!owned.groupBound[side] || !owned.decisionBound[side] ||
                !timelinePool.ResolveScheduleGroupSliceProducer(identity, &native) || native.frontier == nullptr ||
                !decisions.RollbackPreparedFrontierDecision(identity.decision, owned.coordinator, native.frontier)) return false;
            owned.sideCommitted[side] = false;
        }
    }
    for (std::uint32_t index = 0; index < child.voiceStartCount; ++index) {
        if (!owned.armPinned[index]) continue;
        const auto arm = child.voiceStarts[index].arm;
        if (arm.slot >= initialFrontierArmPins.size()) return false;
        auto& pin = initialFrontierArmPins[arm.slot];
        if (!pin.pin.Valid() || !SameOriginalSingleArm(pin.arm, arm) || !(pin.entry == descriptor.entry)) return false;
        if (owned.admissionBound[index]) {
            const auto side = child.pendingVariableReplacementLeaves[index].controlIndex;
            SchedulePageGroupView native{};
            if (!timelinePool.ResolveScheduleGroupSliceProducer(child.pendingVariableReplacementGroups[side + 1u], &native) ||
                native.frontier == nullptr || native.lease == nullptr ||
                !timelineArms.UnbindPrivatePendingFrontierAdmission(pin.pin, *native.frontier, *native.lease,
                    timelinePool, decisions)) return false;
            owned.admissionBound[index] = false;
        } else if (!pin.pin.Release(0)) return false;
        pin.arm = {};
        pin.entry = {};
        owned.armPinned[index] = false;
    }
    for (std::uint32_t side = 0; side < child.pendingVariableReplacementControlCount; ++side) {
        const auto& identity = child.pendingVariableReplacementGroups[side + 1u];
        if (owned.sideBound[side]) {
            SchedulePageGroupView native{};
            const auto* activation = decisions.ResolveFrontierActivation(owned.coordinator);
            if (!owned.groupBound[side] || activation == nullptr ||
                !timelinePool.ResolveScheduleGroupSliceProducer(identity, &native) || native.frontier == nullptr ||
                !MatchesPendingVariableReplacementBoundSide(child, group, side, *native.frontier)) return false;
            if (side < 2u && !variableControlInstances.UnbindPrivateInitialFrontierSide(group.initialSides[side],
                    *native.frontier, timelinePool, decisions)) return false;
            owned.sideBound[side] = false;
        }
        if (owned.groupBound[side]) {
            if (!timelinePool.DetachScheduleGroupFrontier(identity, 0)) return false;
            owned.groupBound[side] = false;
        }
    }
    for (std::uint32_t side = 0; side < child.pendingVariableReplacementControlCount; ++side) {
        const auto& identity = child.pendingVariableReplacementGroups[side + 1u];
        if (owned.decisionBound[side]) {
            if (!decisions.ReleaseFrontierDecisionBinding(identity.decision)) return false;
            owned.decisionBound[side] = false;
        }
    }
    if (owned.primaryBound) {
        if (!timelinePool.DetachScheduleGroupFrontier(descriptor.primary, 0)) return false;
        owned.primaryBound = false;
    }
    if (owned.entryReadUsePrepared) {
        if (!variables.CancelPreparedFrontierEntryReadUse(descriptor.entry)) return false;
        owned.entryReadUsePrepared = false;
    }
    if (owned.activationPrepared) {
        if (!decisions.FrontierActivationBindingsDetached(descriptor.entry, timelinePool, 0) ||
            !decisions.CancelPreparedFrontierActivation(owned.coordinator)) return false;
        owned.activationPrepared = false;
    }
    return true;
}

bool Engine::CancelPendingVariableGroupChildren(OriginalPendingVariableGroupHolder& group,
    const MonitorControlCause* cause) noexcept {
    const auto token = group.reprepare_.replacementChildren;
    if (!token.Valid()) return true;
    if (group.reprepare_.cohortHead != nullptr) {
        if (group.reprepare_.attempt == nullptr) return false;
        auto* candidate = FindImmediateEntryAttempt(*this, group.reprepare_.attempt->root);
        if (candidate != group.reprepare_.attempt || !CancelRegisteredPendingVariableCohortLane(*candidate)) return false;
    }
    auto* child = FindFrontierAttempt(*this, token);
    if (group.engine != this || child == nullptr ||
        child->pendingVariableReplacementService.token != group.reference.token ||
        child->pendingVariableReplacementService.owner != group.reference.owner ||
        child->pendingVariableReplacementService.epoch != group.reference.epoch ||
        child->pendingVariableReplacementService.invocationGeneration != group.reference.invocationGeneration ||
        child->pendingVariableReplacementCut != group.cut ||
        !actionPlayScratch.IsConstructed(child->pendingVariableReplacementProducer.slot) ||
        &actionPlayScratch[child->pendingVariableReplacementProducer.slot].storage != group.reprepare_.storage ||
        child->pendingVariableReplacementProducer.generation != group.reprepare_.storageGeneration ||
        child->pendingVariableReplacementEntryGeneration != group.reprepare_.attemptGeneration ||
        (child->storage.phase != EngineFrontierAttemptPhase::PendingVariableChildren &&
         child->storage.phase != EngineFrontierAttemptPhase::PendingVariableChildrenSourcesCommitting &&
         child->storage.phase != EngineFrontierAttemptPhase::PendingVariableChildrenSourcesPrivateCommitted &&
         child->storage.phase != EngineFrontierAttemptPhase::PendingVariableChildrenCancelPending)) return false;
    if (cause != nullptr) RecordPreparedControlCause(*this, *child, *cause);
    else if (child->cancellationCauseAccepted)
        RecordPreparedControlCause(*this, *child, child->cancellationCause);
    if (child->cancellationCauseAccepted) {
        for (std::uint32_t index = 0; index < child->pendingVariableReplacementTopology.nodeCount; ++index) {
            const auto& node = child->pendingVariableReplacementTopology.nodes[index];
            if (playableInstances.IsOriginalLifetimeCurrent(node.original) &&
                !MonitorSourceFinishedIndependently(*this, node.original.OriginalHandle()))
                playableInstances.RecordControlCause(node.original.OriginalHandle(), child->cancellationCause);
        }
    }
    child->storage.phase = EngineFrontierAttemptPhase::PendingVariableChildrenCancelPending;
    child->row = nullptr;
    if (group.reprepare_.attempt == nullptr || !OwnsImmediateEntryAttemptStorage(*group.reprepare_.attempt)) return false;
    auto* attempt = FindImmediateEntryAttempt(*this, group.reprepare_.attempt->root);
    if (attempt != group.reprepare_.attempt || attempt->generation != child->pendingVariableReplacementEntryGeneration)
        return false;
    const auto returnLane = [&]() noexcept {
    if (child->pendingVariableReplacementLane.Valid()) {
        if (attempt->lane.slot != child->pendingVariableReplacementLane.slot ||
            attempt->lane.generation != child->pendingVariableReplacementLane.generation) return false;
        if (immediateActionLane.PrivatePinGroupCount(attempt->lane) != 0)
            (void)immediateActionLane.ReleasePrivatePinGroupOwnership(attempt->lane, timelinePool);
        if (!immediateActionLane.Cancel(attempt->lane) ||
            !RetireOriginalImmediateEntryLane(*attempt, mixer.BlocksRendered())) return false;
        attempt->lane = {};
        child->pendingVariableReplacementLane = {};
    }
    return true;
    };
    if (immediateActionLane.PrivatePinGroupCount(attempt->lane) != 0) {
        if (!returnLane() || !CancelPrivatePendingVariableGroupEntry(group, *child)) return false;
    } else if (!CancelPrivatePendingVariableGroupEntry(group, *child) || !returnLane()) return false;
    if (!ReturnPendingVariableReplacementQueueLaneReaders(*child, *attempt)) return false;
    if (std::any_of(child->pendingVariableReplacementGroups.begin(), child->pendingVariableReplacementGroups.end(),
            [](const auto& nativeGroup) { return nativeGroup.Valid(); })) {
        auto& census = initialQueueLaneGroupsScratch;
        const auto count = timelinePool.CaptureLiveImmediateLaneCohortGroups(attempt->root, census.data(), census.size());
        if (count > census.size() || count > child->pendingVariableReplacementGroups.size()) return false;
        for (std::size_t index = 0; index < count; ++index)
            if (std::count(child->pendingVariableReplacementGroups.begin(), child->pendingVariableReplacementGroups.end(),
                    census[index].identity) != 1) return false;
        if (!CancelOriginalQueueLaneGroups(attempt->root, mixer.BlocksRendered())) return false;
        if (!CancelPendingVariableReplacementQueueLaneRecords(*child, *attempt)) return false;
        std::fill(child->pendingVariableReplacementGroups.begin(), child->pendingVariableReplacementGroups.end(),
            ScheduleGroupSliceIdentity{});
    }
    if (!CancelPendingVariableReplacementQueueLaneRecords(*child, *attempt)) return false;
    auto& entry = child->pendingVariableReplacementEntry;
    for (std::uint32_t side = 0; side < 2u; ++side) {
        if (!entry.sideGroups[side].Valid()) continue;
        ArmGroupSnapshot arms{};
        if (!armGroups.Capture(entry.sideGroups[side], &arms)) return false;
        std::uint16_t expectedCount = 0;
        for (std::uint32_t index = 0; index < child->pendingVariableReplacementLeafCount; ++index) {
            const auto& leaf = child->pendingVariableReplacementLeaves[index];
            if (leaf.controlIndex != side) continue;
            const auto& start = child->voiceStarts[index];
            ArmGroupMemberSnapshot member{};
            if (leaf.nativeMemberOrdinal != expectedCount ||
                !SameCanonicalDecision(arms.parent, start.armPreparation.parentGroup.decision) ||
                !armGroups.CaptureMember(entry.sideGroups[side], expectedCount++, &member) ||
                !OriginalSourceSubmissionRegistry::SameToken(member.token, start.arm)) return false;
        }
        if (arms.memberCount != expectedCount || arms.ackedCount != 0 || arms.tombstonedCount != 0 ||
            arms.state != (expectedCount == 0 ? ArmGroupState::Ready : ArmGroupState::AwaitingAcks) ||
            !armGroups.CancelBeforePublication(entry.sideGroups[side])) return false;
        entry.sideGroups[side] = {};
    }
    if (entry.coordinatorGroup.Valid()) {
        ArmGroupSnapshot arms{};
        if (!armGroups.Capture(entry.coordinatorGroup, &arms) ||
            !SameCanonicalDecision(arms.parent, entry.coordinator) || arms.memberCount != 0 ||
            arms.state != ArmGroupState::Ready ||
            !armGroups.CancelBeforePublication(entry.coordinatorGroup)) return false;
        entry.coordinatorGroup = {};
    }
    for (std::uint32_t index = 2; index < child->pendingVariableReplacementControlCount; ++index) {
        auto& control = child->pendingVariableReplacementControls[index];
        if (!control.armGroup.Valid()) continue;
        ArmGroupSnapshot arms{};
        if (!armGroups.Capture(control.armGroup, &arms) ||
            !SameCanonicalDecision(arms.parent, control.decision) ||
            arms.memberCount != control.nativeMemberCount || arms.ackedCount != 0 || arms.tombstonedCount != 0 ||
            arms.state != (arms.memberCount == 0 ? ArmGroupState::Ready : ArmGroupState::AwaitingAcks)) return false;
        std::uint16_t count = 0;
        for (std::uint32_t leafIndex = 0; leafIndex < child->voiceStartCount; ++leafIndex) {
            const auto& leaf = child->pendingVariableReplacementLeaves[leafIndex];
            if (leaf.controlIndex != index) continue;
            ArmGroupMemberSnapshot member{};
            if (leaf.nativeMemberOrdinal != count ||
                !armGroups.CaptureMember(control.armGroup, count++, &member) ||
                !OriginalSourceSubmissionRegistry::SameToken(member.token, child->voiceStarts[leafIndex].arm)) return false;
        }
        if (count != control.nativeMemberCount || !armGroups.CancelBeforePublication(control.armGroup)) return false;
        control.armGroup = {};
        entry.sideGroups[index] = {};
    }
    if (entry.ticketIssued) {
        auto input = entry.coordinatorInput;
        input.ticket.sequence = entry.ticket;
        if (decisions.MatchesOpenReservation(entry.coordinator, input) && !decisions.Cancel(entry.coordinator))
            return false;
        if (!decisions.MatchesCancelledReservation(entry.coordinator, input) ||
            !decisions.ReclaimCancelled(entry.coordinator, entry.coordinatorBaseline)) return false;
        entry = {};
    }
    if (child->pendingVariableReplacementCoordinator.Valid() &&
        !decisions.CancelPreparedReservation(&child->pendingVariableReplacementCoordinator)) return false;
    entry = {};
    child->frontierDescriptor = {};
    ReleasePreparedTimelineVoiceProofs(*child);
    if (child->directCommandsReserved) {
        if (preparedVoiceCommandBatchProof.Valid() &&
            !commands.PreparedBatchMatches(preparedVoiceCommandBatchProof, &child->directCommandReservation,
                child->pendingVariableReplacementCommandCount)) return false;
        if (!commands.CancelReservedBatchExact(&child->directCommandReservation)) return false;
        preparedVoiceCommandBatchProof.Release();
        child->directCommandsReserved = false;
    }
    if (!child->storage.ownerLedger.Cancel(child->storage.generation) ||
        !CancelUncommittedNestedVariableControlInitialResources(*this, *child)) return false;
    for (std::uint32_t index = child->voiceStartCount; index-- > 0;)
        if (child->voiceStarts[index].prepared && !CancelPreparedTimelineVoiceStart(*this, &child->voiceStarts[index])) return false;
    for (std::uint32_t index = 0; index < child->pendingVariableReplacementTopology.nodeCount; ++index)
        child->pendingVariableReplacementTopology.nodes[index].original.Release();
    if (!child->playableTreeExecutor.RollbackCommitted(playableInstances)) return false;
    if (child->storage.initialSelection.preparation.mode == EngineSelectionPreparationMode::PendingReplacement) {
        if (child->storage.initialSelection.preparation.replacementOwner != &group.initialSelectionBatch ||
            !group.initialSelectionBatch.CancelReplacement()) return false;
    } else {
        for (std::uint32_t index = child->selectionPlayCount; index-- > 0;)
            if (child->selectionPlays[index].Valid() &&
                selectionMemory.CancelPreparedPlay(&child->selectionPlays[index]) != SelectionMemoryStatusV1::Ok) return false;
    }
    for (std::uint32_t index = 0; index < child->variableControlChildCount; ++index)
        if (child->variableControlChildren[index].Valid() &&
            !playableInstances.CancelPrepared(&child->variableControlChildren[index])) return false;
    for (std::uint32_t index = 0; index < child->variableControlLeafChildCount; ++index)
        if (child->variableControlLeafChildren[index].Valid() &&
            !playableInstances.CancelPrepared(&child->variableControlLeafChildren[index])) return false;
    for (std::uint32_t index = 0; index < child->voiceStartCount; ++index) {
        auto& leaf = child->pendingVariableReplacementLeaves[index];
        if (!leaf.storageReference.service.Valid()) continue;
        EnginePlayableServiceRow* owner = nullptr;
        std::size_t slot = 0;
        if (!ResolvePlayableMember(leaf.storageReference, &owner, &slot)) return false;
        const auto offset = leaf.storageReference.memberOffset;
        if (offset >= playableStorage.currentEventStride || offset >= playableStorage.initialProgramStride ||
            timelinePool.HasProgramReference(leaf.program) ||
            timelinePlanner.HasProgramReference(leaf.program)) return false;
        if (!ReleaseMemberProgram(*owner, offset)) return false;
        if (!ReleasePlayableMember(*owner, offset)) return false;
        leaf.storageReference = {};
    }
    if (!ReleaseCancelledFrontierServices(*this, *child)) return false;
    for (auto& reference : child->variableControlNestedServices) {
        if (reference.Valid() &&
            !RetireNestedVariableControlService(*this, reference, true, child)) return false;
    }
    for (auto& lifetime : child->pendingVariableReplacementSideLifetimes) lifetime.Release();
    if (!variables.ResetPrivatePendingVariableGroupCut(*this,
            actionPlayScratch[child->pendingVariableReplacementProducer.slot], *attempt)) return false;
    if (!ResetImmediateActionPlayScratch(*this, child)) return false;
    group.reprepare_.replacementChildren = {};
    return true;
}

bool Engine::RegisteredPendingVariableCohortRepreparePending(
    const EngineImmediateEntryAttempt& attempt) noexcept {
    if (!OwnsImmediateEntryAttemptStorage(attempt) || !attempt.active ||
        attempt.privateVcProducerCount == 0 || !actionPlayScratch.IsConstructed(attempt.privateVcProducerHead.slot)) return false;
    const auto& producer = actionPlayScratch[attempt.privateVcProducerHead.slot];
    if (producer.storage.generation != attempt.privateVcProducerHead.generation || producer.row == nullptr ||
        (producer.row->identity.slot >= acceptedPendingVariableGroups.size())) return false;
    const auto& group = acceptedPendingVariableGroups[producer.row->identity.slot];
    return group.reprepare_.cohortHead == &group && group.reprepare_.engine == this &&
        group.reprepare_.attempt == &attempt && group.reprepare_.attemptGeneration == attempt.generation &&
        group.reprepare_.cohortPhase != OriginalPendingVariableGroupHolder::InitialReprepare::CohortPhase::None;
}

bool Engine::MatchesRegisteredPendingVariableCohortReprepare(const EngineActionPlayScratch& producer,
    const EngineImmediateEntryAttempt& attempt) noexcept {
    if (!RegisteredPendingVariableCohortRepreparePending(attempt) ||
        attempt.privateVcProducerCount > actionPlayScratch.size()) return false;
    const auto& headProducer = actionPlayScratch[attempt.privateVcProducerHead.slot];
    const auto& head = acceptedPendingVariableGroups[headProducer.row->identity.slot];
    if (head.reprepare_.cohortCount != attempt.privateVcProducerCount) return false;
    auto token = attempt.privateVcProducerHead;
    std::uint32_t matches = 0;
    for (std::uint32_t index = 0; index < attempt.privateVcProducerCount; ++index) {
        const auto* actual = FindFrontierAttempt(*this, token);
        if (actual == nullptr || actual->row == nullptr ||
            (actual->row->identity.slot >= acceptedPendingVariableGroups.size())) return false;
        const auto& row = *actual->row;
        const auto& group = acceptedPendingVariableGroups[row.identity.slot];
        const auto& issued = group.reprepare_;
        const auto& original = actual->storage.originalPendingVariableProducer;
        const auto service = group.service.FactoryReference();
        const auto next = actual->privateInitialVcPageCohort.rootProducerNext;
        if (group.engine != this || !group.accepted || !group.cut.Valid() || !group.producer.Valid() ||
            issued.engine != this || issued.storage != &actual->storage || issued.attempt != &attempt ||
            issued.storageGeneration != actual->storage.generation || issued.attemptGeneration != attempt.generation ||
            issued.producerMarker != original.marker_ || issued.cut != group.cut ||
            issued.cohortHead != &head || issued.cohortOrdinal != index ||
            issued.cohortCount != attempt.privateVcProducerCount ||
            issued.cohortNext.slot != next.slot || issued.cohortNext.generation != next.generation ||
            group.producer.original_ != &original || group.producer.marker_ != original.marker_ ||
            original.engine_ != this || original.storage_ != &actual->storage || original.service_ != &row ||
            original.storageGeneration_ != actual->storage.generation || original.invocation_ != row.invocation ||
            original.reference_.token != row.identity || original.reference_.owner != row.ownerInstance ||
            original.reference_.epoch != row.ownerEpoch ||
            original.reference_.invocationGeneration != row.invocationGeneration ||
            !MatchesOriginalPlayableServiceLifetime(group.service) || service.token != row.identity ||
            service.owner != row.ownerInstance || service.epoch != row.ownerEpoch ||
            service.invocationGeneration != row.invocationGeneration || !row.InvocationValid() ||
            row.Invocation().actionFiring != attempt.root || row.PendingImmediateCohortRoot() != attempt.root ||
            !playableInstances.IsOriginalLifetimePinFor(group.root, row.rootInstance) ||
            !playableInstances.IsOriginalLifetimeCurrent(group.root)) return false;
        const auto* successor = next.Valid() ? FindFrontierAttempt(*this, next) : nullptr;
        if ((next.Valid() && successor == nullptr) ||
            issued.cohortNextStorage != (successor == nullptr ? nullptr : &successor->storage)) return false;
        matches += actual == &producer;
        token = next;
    }
    return matches == 1 && !token.Valid();
}

bool Engine::BeginRegisteredPendingVariableCohortReprepare(EngineImmediateEntryAttempt& attempt,
    const PrivateImmediateLanePlacementProof& placement, bool reserveForReplacement, bool* waiting) noexcept {
    using Initial = OriginalPendingVariableGroupHolder::InitialReprepare;
    if (waiting != nullptr) *waiting = false;
    if (RegisteredPendingVariableCohortRepreparePending(attempt) ||
        !MatchesPrivateImmediateVcProducerChain(*this, attempt, true) ||
        !immediateActionLane.IsPrivatePlacementProofFor(placement, attempt.lane, attempt.root)) return false;
    auto token = attempt.privateVcProducerHead;
    for (std::uint32_t index = 0; index < attempt.privateVcProducerCount; ++index) {
        auto* producer = FindFrontierAttempt(*this, token);
        if (producer == nullptr || producer->row == nullptr) return false;
        auto* group = OriginalPendingVariableGroupForPlacement(*producer, attempt, placement);
        const auto& row = *producer->row;
        if (group == nullptr) return false;
        if (group->RepreparePending() || group->leafRetirement !=
                OriginalPendingVariableGroupHolder::LeafRetirement::None) return false;
        if (!variables.OriginalPendingVariableGroupUsesMatch(*this, *producer, attempt, placement)) return false;
        if (row.Invocation().variableControlOuterRootInstance != 0) return false;
        if (!MatchesPendingVariableGroupTopology(*group, row) || group->leafCount != producer->voiceStartCount ||
            group->leafCount != row.scheduleLeafCount ||
            group->leafCount > group->leafArms.size()) return false;
        if (!CanBeginPendingVariableGroupReprepare(*producer, attempt, placement, false)) return false;
        for (std::uint32_t leaf = 0; leaf < group->leafCount; ++leaf) {
            if (!MatchesPendingVariableGroupLeaf(*group, leaf)) return false;
            const auto& source = pendingVariableLeafSources[group->leafArms[leaf].slot];
            const auto* arm = timelineArms.Resolve(source.arm);
            const auto child = playableInstances.Classify(row.variableControlLeafInstances[leaf]);
            if (arm == nullptr || !arm->pendingImmediateStart || arm->startBound ||
                arm->startedBlockSequence.load(std::memory_order_acquire) != 0 ||
                arm->frontierOperation.Valid() || arm->frontierAdmission != nullptr ||
                arm->frontierAdmissionLease != nullptr || arm->frontierActiveLease.load(std::memory_order_acquire) != nullptr ||
                !originalSourceSubmissions.IsOriginalInstalledSourceCurrent(source.source, source.sourceIdentity) ||
                !voices.IsOriginalSourceBodyCurrent(source.body) || !child.live || child.kind != PlayableKind::Sound ||
                child.firstChild != 0 || child.scheduleEpoch != row.variableControlLeafEpochs[leaf]) return false;
        }
        token = producer->privateInitialVcPageCohort.rootProducerNext;
    }
    if (token.Valid()) return false;
    for (const auto& row : playableServices) {
        if (row.phase == EnginePlayableStartPhase::Free || row.PendingImmediateCohortRoot() != attempt.root) continue;
        std::uint32_t matches = 0;
        token = attempt.privateVcProducerHead;
        for (std::uint32_t index = 0; index < attempt.privateVcProducerCount; ++index) {
            const auto* producer = FindFrontierAttempt(*this, token);
            if (producer == nullptr) return false;
            matches += producer->row == &row ||
                std::any_of(producer->variableControlNestedServices.begin(),
                    producer->variableControlNestedServices.begin() + producer->variableControlNestedVariableControlCount,
                    [&](const auto& reference) { return ResolvePlayableService(reference) == &row; }) ||
                std::any_of(producer->storage.frontierServices.begin(),
                    producer->storage.frontierServices.begin() + producer->frontierServiceCount,
                    [&](const auto& owner) { return ResolvePlayableService(owner.service) == &row; });
            token = producer->privateInitialVcPageCohort.rootProducerNext;
        }
        if (matches != 1 || token.Valid()) return false;
    }
    auto& census = initialQueueLaneGroupsScratch;
    const auto count = timelinePool.CaptureLiveImmediateLaneCohortGroups(attempt.root, census.data(), census.size());
    if (count > census.size() || count != attempt.originalLaneDemand.groups) return false;
    for (std::size_t index = 0; index < count; ++index) {
        const auto& identity = census[index].identity;
        SchedulePageGroupView native{};
        std::uint32_t matches = 0;
        std::uint32_t queueMatches = 0;
        token = attempt.privateVcProducerHead;
        for (std::uint32_t member = 0; member < attempt.privateVcProducerCount; ++member) {
            const auto* producer = FindFrontierAttempt(*this, token);
            if (producer == nullptr || producer->row == nullptr) return false;
            matches += identity == producer->frontierDescriptor.primary;
            matches += identity == producer->row->InitialLaneDiscreteGroup();
            matches += identity == producer->row->InitialLaneContinuousGroup();
            const auto& group = acceptedPendingVariableGroups[producer->row->identity.slot];
            for (std::uint32_t side = 0; side < group.nestedInitialSideCount; ++side)
                matches += identity == group.nestedInitialSides[side].group;
            for (const auto& origin : pendingVariableQueueNativeOrigins) {
                if (origin.group != &group || origin.identity != identity) continue;
                ++matches;
                ++queueMatches;
            }
            token = producer->privateInitialVcPageCohort.rootProducerNext;
        }
        if (matches != 1 || token.Valid() || !identity.Exact() || identity.committedRow >= originalQueueGroupHolders.size() ||
            !timelinePool.IsOriginalQueueFutureGroupRegistrationFor(originalQueueGroupHolders[identity.committedRow], identity, attempt.root) ||
            !timelinePool.PrivateScheduleGroupBindable(identity) ||
            !timelinePool.ResolveScheduleGroupSliceProducer(identity, &native) || native.frontier != nullptr ||
            native.lease == nullptr || native.lease->Capture().state != AudioSliceState::Ready ||
            (queueMatches == 0 && native.sourceControlCount != 0) || census[index].laneSlot != attempt.lane.slot ||
            census[index].laneGeneration != attempt.lane.generation) return false;
        for (std::size_t prior = 0; prior < index; ++prior)
            if (census[prior].identity == identity) return false;
    }
    auto* headProducer = FindFrontierAttempt(*this, attempt.privateVcProducerHead);
    if (reserveForReplacement && !ReserveRegisteredPendingVariableNativeBacking(attempt, waiting)) return false;
    // Capture the entire original census before any retirement can recycle its leaves.
    token = attempt.privateVcProducerHead;
    for (std::uint32_t index = 0; index < attempt.privateVcProducerCount; ++index) {
        auto* producer = FindFrontierAttempt(*this, token);
        if (producer == nullptr || producer->row == nullptr) return false;
        auto& group = acceptedPendingVariableGroups[producer->row->identity.slot];
        if (!CapturePendingVariableGroupRetiredMemberStorage(group, *producer->row)) return false;
        token = producer->privateInitialVcPageCohort.rootProducerNext;
    }
    if (token.Valid()) return false;
    auto& head = acceptedPendingVariableGroups[headProducer->row->identity.slot];
    token = attempt.privateVcProducerHead;
    for (std::uint32_t index = 0; index < attempt.privateVcProducerCount; ++index) {
        auto& producer = *FindFrontierAttempt(*this, token);
        auto& group = acceptedPendingVariableGroups[producer.row->identity.slot];
        auto& issued = group.reprepare_;
        issued.engine = this;
        issued.storage = &producer.storage;
        issued.attempt = &attempt;
        issued.storageGeneration = producer.storage.generation;
        issued.attemptGeneration = attempt.generation;
        issued.producerMarker = producer.storage.originalPendingVariableProducer.marker_;
        issued.cut = group.cut;
        issued.lane = attempt.lane;
        issued.demand = attempt.originalLaneDemand;
        issued.cohortHead = &head;
        issued.cohortOrdinal = index;
        issued.cohortCount = attempt.privateVcProducerCount;
        issued.cohortNext = producer.privateInitialVcPageCohort.rootProducerNext;
        const auto* next = issued.cohortNext.Valid() ? FindFrontierAttempt(*this, issued.cohortNext) : nullptr;
        issued.cohortNextStorage = next == nullptr ? nullptr : &next->storage;
        issued.cohortPhase = Initial::CohortPhase::Captured;
        issued.phase = Initial::Phase::CohortCaptured;
        issued.reserveForReplacement = reserveForReplacement;
        group.reselectionRequested = true;
        if (!placement.CaptureAnchorFrame(&group.nextSelectionFrame)) return false;
        token = issued.cohortNext;
    }
    return MatchesRegisteredPendingVariableCohortReprepare(*headProducer, attempt);
}

bool Engine::ServiceRegisteredPendingVariableCohortReprepare(EngineImmediateEntryAttempt& attempt) noexcept {
    using Initial = OriginalPendingVariableGroupHolder::InitialReprepare;
    if (!RegisteredPendingVariableCohortRepreparePending(attempt)) return false;
    auto* headProducer = FindFrontierAttempt(*this, attempt.privateVcProducerHead);
    if (headProducer == nullptr || !MatchesRegisteredPendingVariableCohortReprepare(*headProducer, attempt)) return false;
    auto& head = acceptedPendingVariableGroups[headProducer->row->identity.slot];
    auto& root = head.reprepare_;
    const auto completed = mixer.BlocksRendered();
    if (root.cohortPhase == Initial::CohortPhase::Captured) {
        PrivateImmediateLanePlacementProof placement;
        std::uint64_t anchor = 0;
        if (!immediateActionLane.TryPlace(attempt.lane, ActionImmediateStartFrame(*this),
                std::max(1u, config.publishLeadQuanta), &anchor, &placement)) return false;
        bool ready = true;
        auto token = attempt.privateVcProducerHead;
        for (std::uint32_t index = 0; index < attempt.privateVcProducerCount; ++index) {
            auto& producer = *FindFrontierAttempt(*this, token);
            auto& group = acceptedPendingVariableGroups[producer.row->identity.slot];
            if (group.reprepare_.phase == Initial::Phase::CohortCaptured) {
                const auto retired = RequestPendingVariableGroupLeafRetirement(producer, attempt, placement);
                if (retired == PendingVariableGroupLeafRetirementResult::Refused) return false;
                if (retired != PendingVariableGroupLeafRetirementResult::Settled) ready = false;
                else if (!BeginPendingVariableGroupReprepare(producer, attempt, placement)) return false;
            }
            ready &= group.reprepare_.phase == Initial::Phase::Issued;
            token = group.reprepare_.cohortNext;
        }
        if (!ready || token.Valid()) return false;
        // Every old source has acknowledged retirement before releasing the shared lane.
        placement.Release();
        if (attempt.lane.slot != root.lane.slot || attempt.lane.generation != root.lane.generation ||
            !immediateActionLane.Cancel(attempt.lane)) return false;
        root.cohortPhase = Initial::CohortPhase::LaneCancelRequested;
    }
    if (root.cohortPhase == Initial::CohortPhase::LaneCancelRequested) {
        if (attempt.lane.slot != root.lane.slot || attempt.lane.generation != root.lane.generation ||
            !RetireOriginalImmediateEntryLane(attempt, completed)) return false;
        MarkPrivateImmediateEntryPinsRetired(*this, attempt.lane);
        attempt.lane = {};
        root.cohortPhase = Initial::CohortPhase::LaneReturned;
    }
    if (root.cohortPhase == Initial::CohortPhase::LaneReturned) {
        auto readers = attempt.privateVcProducerHead;
        for (std::uint32_t index = 0; index < attempt.privateVcProducerCount; ++index) {
            auto* producer = FindFrontierAttempt(*this, readers);
            if (producer == nullptr || producer->row == nullptr) return false;
            auto& group = acceptedPendingVariableGroups[producer->row->identity.slot];
            if (group.reprepare_.phase != Initial::Phase::Issued ||
                !ReturnPendingVariableQueueReprepareReaders(*producer, attempt, group)) return false;
            readers = group.reprepare_.cohortNext;
        }
        if (readers.Valid()) return false;
        auto& census = initialQueueLaneGroupsScratch;
        const auto count = timelinePool.CaptureLiveImmediateLaneCohortGroups(attempt.root, census.data(), census.size());
        if (count > census.size() || count > root.demand.groups) return false;
        for (std::size_t index = 0; index < count; ++index) {
            const auto& identity = census[index].identity;
            std::uint32_t matches = 0;
            auto token = attempt.privateVcProducerHead;
            for (std::uint32_t member = 0; member < attempt.privateVcProducerCount; ++member) {
                auto& producer = *FindFrontierAttempt(*this, token);
                auto& group = acceptedPendingVariableGroups[producer.row->identity.slot];
                if (group.reprepare_.phase != Initial::Phase::Issued ||
                    !variables.CanReleaseReadCut(group.cut)) return false;
                matches += static_cast<std::uint32_t>(std::count(group.reprepare_.nativeGroups.begin(),
                    group.reprepare_.nativeGroups.end(), identity));
                token = group.reprepare_.cohortNext;
            }
            if (matches != 1 || identity.committedRow >= originalQueueGroupHolders.size() ||
                !timelinePool.IsOriginalQueueFutureGroupRegistrationFor(
                    originalQueueGroupHolders[identity.committedRow], identity, attempt.root)) return false;
        }
        if (!CancelOriginalQueueLaneGroups(attempt.root, completed)) return false;
        if (!ReturnPendingVariableQueueReprepareRecords(attempt)) return false;
        auto token = attempt.privateVcProducerHead;
        for (std::uint32_t index = 0; index < attempt.privateVcProducerCount; ++index) {
            auto& producer = *FindFrontierAttempt(*this, token);
            auto& group = acceptedPendingVariableGroups[producer.row->identity.slot];
            group.reprepare_.cohortPhase = Initial::CohortPhase::GroupsReturned;
            group.reprepare_.phase = Initial::Phase::LaneReturned;
            token = group.reprepare_.cohortNext;
        }
    }
    bool ready = true;
    auto token = attempt.privateVcProducerHead;
    for (std::uint32_t index = 0; index < attempt.privateVcProducerCount; ++index) {
        auto& producer = *FindFrontierAttempt(*this, token);
        auto& group = acceptedPendingVariableGroups[producer.row->identity.slot];
        if (!group.ReprepareReady() && !ServicePendingVariableGroupReprepare(producer, attempt)) ready = false;
        token = group.reprepare_.cohortNext;
    }
    return ready && !token.Valid();
}

bool Engine::CancelRegisteredPendingVariableCohortReprepare(EngineImmediateEntryAttempt& attempt) noexcept {
    using Initial = OriginalPendingVariableGroupHolder::InitialReprepare;
    auto* head = FindFrontierAttempt(*this, attempt.privateVcProducerHead);
    if (!attempt.producerAbortPending || head == nullptr || head->row == nullptr ||
        (head->row->identity.slot >= acceptedPendingVariableGroups.size())) return false;
    auto& originalHead = acceptedPendingVariableGroups[head->row->identity.slot];
    if (originalHead.reprepare_.cohortPhase != Initial::CohortPhase::Closing) {
        if (!CancelRegisteredPendingVariableCohortLane(attempt)) return false;
        auto candidate = attempt.privateVcProducerHead;
        for (std::uint32_t index = 0; index < attempt.privateVcProducerCount; ++index) {
            auto* producer = FindFrontierAttempt(*this, candidate);
            if (producer == nullptr || !MatchesRegisteredPendingVariableCohortReprepare(*producer, attempt)) return false;
            auto& group = acceptedPendingVariableGroups[producer->row->identity.slot];
            MonitorControlCause cause{};
            const bool controlled = CaptureServiceControlCause(*this, *producer->row, &cause);
            if (controlled) {
                RecordServiceControlCause(*this, *producer->row, cause);
                RecordPreparedControlCause(*this, *producer, cause);
            }
            if (!CancelPendingVariableGroupChildren(group, controlled ? &cause : nullptr)) return false;
            candidate = group.reprepare_.cohortNext;
        }
        if (!ServiceRegisteredPendingVariableCohortReprepare(attempt)) return false;
        // Keep the complete chain and its parent epochs until all old loans have returned.
        auto token = attempt.privateVcProducerHead;
        for (std::uint32_t index = 0; index < attempt.privateVcProducerCount; ++index) {
            auto* producer = FindFrontierAttempt(*this, token);
            if (producer == nullptr || !MatchesRegisteredPendingVariableCohortReprepare(*producer, attempt)) return false;
            auto& group = acceptedPendingVariableGroups[producer->row->identity.slot];
            auto* prepared = PreparedPendingVariableGroupFor(producer->storage);
            if (group.reprepare_.replacementChildren.Valid() || prepared == nullptr || !prepared->Empty()) return false;
            if (!producer->privateInitialVcPageCohort.rootExposureReleased &&
                !CancelPreparedVariableControlExposureOwner(&producer->variableControlExposureOwnerContext)) return false;
            producer->privateInitialVcPageCohort.rootExposureReleased = true;
            auto& closing = producer->pendingVariableCohortClose;
            if (!closing.loan.Valid()) {
                if (!BorrowOriginalPendingVariableProducer(producer->storage.originalPendingVariableProducer,
                        producer->storage, *producer->row, &closing.loan)) return false;
                closing.attempt = &attempt;
                closing.generation = attempt.generation;
                closing.nextStorage = group.reprepare_.cohortNextStorage;
            }
            token = group.reprepare_.cohortNext;
        }
        if (token.Valid()) return false;
        const auto gate = attempt.gate.Observe(attempt.generation);
        if ((gate != ImmediateEntryAttemptState::Aborted && !attempt.gate.Abort(attempt.generation)) ||
            !attempt.gate.Retire(attempt.generation)) return false;
        originalHead.reprepare_.cohortPhase = Initial::CohortPhase::Closing;
    }
    auto token = attempt.privateVcProducerHead;
    for (std::uint32_t index = 0; index < attempt.privateVcProducerCount; ++index) {
        const auto* producer = FindFrontierAttempt(*this, token);
        if (producer == nullptr || producer->row == nullptr) return false;
        const auto& row = *producer->row;
        const auto& closing = producer->pendingVariableCohortClose;
        const auto& original = producer->storage.originalPendingVariableProducer;
        const auto& held = producer->privateInitialVcPageCohort;
        const auto* next = held.rootProducerNext.Valid() ? FindFrontierAttempt(*this, held.rootProducerNext) : nullptr;
        if (!closing.loan.Valid() || closing.loan.original_ != &original || closing.loan.marker_ != original.marker_ ||
            closing.attempt != &attempt || closing.generation != attempt.generation ||
            original.engine_ != this || original.storage_ != &producer->storage || original.service_ != producer->row ||
            original.storageGeneration_ != producer->storage.generation ||
            original.invocation_ != row.invocation || original.reference_.token != row.identity ||
            original.reference_.owner != row.ownerInstance || original.reference_.epoch != row.ownerEpoch ||
            original.reference_.invocationGeneration != row.invocationGeneration ||
            !MatchesOriginalPlayableServiceStorage(row) ||
            held.rootProducerGeneration != attempt.generation || held.cohortRoot != attempt.root ||
            held.rootProducerPartition.slot != row.partition.slot ||
            held.rootProducerPartition.generation != row.partition.generation ||
            held.rootProducerInvocationGeneration != row.invocationGeneration ||
            held.laneEntryOrdinal != index || !held.rootExposureReleased ||
            (held.rootProducerNext.Valid() && next == nullptr) ||
            closing.nextStorage != (next == nullptr ? nullptr : &next->storage)) return false;
        token = held.rootProducerNext;
    }
    if (token.Valid()) return false;
    // The head holds the continuation until every other actual group has closed.
    token = head->privateInitialVcPageCohort.rootProducerNext;
    for (std::uint32_t index = 1; index < attempt.privateVcProducerCount; ++index) {
        auto* producer = FindFrontierAttempt(*this, token);
        if (producer == nullptr) return false;
        auto& closing = producer->pendingVariableCohortClose;
        if (!closing.groupReturned) {
            if (!acceptedPendingVariableGroups[producer->row->identity.slot].Close(*this)) return false;
            closing.groupReturned = true;
        }
        token = producer->privateInitialVcPageCohort.rootProducerNext;
    }
    if (token.Valid() || !originalHead.Close(*this)) return false;
    MarkAbortingVariableControlMembers(*this, attempt, attempt.producerAbortPendingVariableStop);
    token = attempt.privateVcProducerHead;
    for (std::uint32_t index = 0; index < attempt.privateVcProducerCount; ++index) {
        auto* producer = FindFrontierAttempt(*this, token);
        if (producer == nullptr) return false;
        auto& held = producer->privateInitialVcPageCohort;
        const auto next = held.rootProducerNext;
        producer->pendingVariableCohortClose.loan.Return();
        producer->pendingVariableCohortClose.attempt = nullptr;
        producer->pendingVariableCohortClose.generation = 0;
        producer->pendingVariableCohortClose.nextStorage = nullptr;
        producer->pendingVariableCohortClose.groupReturned = false;
        held.rootProducerNext = {};
        held.rootProducerGeneration = 0;
        held.rootProducerPartition = {};
        held.rootProducerInvocationGeneration = 0;
        producer->storage.phase = producer->storage.originalPendingVariableProducer.ReclaimReady()
            ? EngineFrontierAttemptPhase::Free : EngineFrontierAttemptPhase::PublishedGroupReclaim;
        token = next;
    }
    SetImmediateEntryAttemptActive(attempt, false);
    attempt.root = 0;
    attempt.producerSlot = UINT32_MAX;
    attempt.producerGeneration = 0;
    ClearPrivateImmediateVcProducerChain(attempt);
    attempt.producerAbortPending = false;
    attempt.producerAbortPendingVariableStop = false;
    attempt.producerAbortMembersMarked = false;
    return true;
}

bool Engine::CanBeginPendingVariableQueueReprepare(EngineActionPlayScratch& scratch,
    const EngineImmediateEntryAttempt& attempt, const OriginalPendingVariableGroupHolder& group,
    bool settled, std::array<TimelineArmObservation, kMaxKnownScheduleLeaves>* outObservations) noexcept {
    using Origin = OriginalPendingVariableQueueNativeOrigin;
    if (scratch.row == nullptr || group.queueNativeOriginCount == 0 ||
        group.nestedInitialSideCount > group.nestedInitialSides.size() ||
        attempt.QueueCoordinators().initialQueueCoordinator.Valid() || attempt.queueContinuationService.Valid() ||
        !MatchesPendingVariableGroupTopology(group, *scratch.row, settled) ||
        !MatchesPendingVariableGroupRetirementFutureCensus(group) ||
        !MatchesPendingVariableQueueNativeOrigins(group) || !MatchesPendingVariableQueueRecordChains(attempt) ||
        (settled && !PendingVariableGroupSourcesSettled(group))) return false;
    const auto recordOwnersMatch = [&](const auto& records, Origin::RecordKind kind) noexcept {
        for (std::uint32_t slot = 0; slot < records.size(); ++slot) {
            const auto& record = records[slot];
            if (!record.occupied || record.root != attempt.root || record.attemptGeneration != attempt.generation) continue;
            std::uint32_t owners = 0;
            for (const auto& origin : pendingVariableQueueNativeOrigins) {
                if (origin.role != Origin::Role::Primary || origin.recordKind != kind || origin.recordSlot != slot ||
                    origin.group == nullptr || origin.scope.cohortRoot != attempt.root ||
                    origin.attemptGeneration != attempt.generation) continue;
                const auto* holder = origin.group;
                if (origin.disposed || origin.recordGeneration != record.generation || origin.recordNext != record.next ||
                    origin.attemptGeneration != attempt.generation || origin.identity != record.primaryGroup ||
                    origin.service.token != record.service || origin.service.owner != record.ownerInstance ||
                    origin.service.epoch != record.ownerEpoch || holder->engine != this || !holder->accepted) return false;
                bool participant = holder == &group;
                auto producerToken = attempt.privateVcProducerHead;
                for (std::uint32_t index = 0; index < attempt.privateVcProducerCount; ++index) {
                    auto* producer = FindFrontierAttempt(*this, producerToken);
                    if (producer == nullptr) return false;
                    participant |= OriginalPendingVariableGroupForProducer(*producer, attempt) == holder;
                    producerToken = producer->privateInitialVcPageCohort.rootProducerNext;
                }
                if (producerToken.Valid() || !participant) return false;
                ++owners;
            }
            if (owners != 1) return false;
        }
        return true;
    };
    if (!recordOwnersMatch(queueContinuationRecords, Origin::RecordKind::Continuation) ||
        !recordOwnersMatch(queueFutureRecords, Origin::RecordKind::Future)) return false;
    std::uint32_t queueCount = 0;
    for (const auto& primary : pendingVariableQueueNativeOrigins) {
        if (primary.group != &group || primary.role != Origin::Role::Primary) continue;
        const bool continuation = primary.recordKind == Origin::RecordKind::Continuation;
        if ((!continuation && primary.recordKind != Origin::RecordKind::Future) ||
            ++queueCount > EngineActionPlayScratch::kPendingVariableReplacementQueueCapacity ||
            queueCount > group.reprepare_.queues.size()) return false;
        auto borrowed = BorrowQueueLaneRecord(*this, continuation, primary.recordSlot);
        if (!borrowed || !ProveUnboundInitialVariableQueueRecord(*this, attempt, scratch, *borrowed, continuation)) return false;
        const auto& record = *borrowed;
        const auto* queue = ResolvePlayableService(primary.service);
        if (queue == nullptr || record.generation != primary.recordGeneration || record.next != primary.recordNext ||
            record.service != primary.service.token || record.ownerInstance != primary.service.owner ||
            record.ownerEpoch != primary.service.epoch || !IsPlayableServiceDescendant(*this, *queue, *scratch.row) ||
            !playablePartitions.Owns(queue->partition, queue->identity) || queue->QueueFiling().queueSameProgramKey ||
            queue->QueuePayload().queueArrivalTransition.Valid() || queue->QueuePayload().queueArrivalSourceControlArmCount != 0 ||
            queue->QueuePayload().queueArrivalArm.Valid() || queue->QueuePayload().queueArrivalArmGroup.Valid() || queue->queueArrivalDecision.Valid() ||
            queue->QueuePayload().privateInitialQueueCurrent != nullptr || queue->queueFirstContinuationLane != continuation ||
            !record.conditionalMember.Exact() ||
            record.sourceTransitionBinding.Valid() ||
            (continuation && (!record.prerequisiteMember.Exact() ||
                !timelinePool.IsScheduleGroupReaderFor(record.prerequisiteMemberPin, record.prerequisiteMember))) ||
            queue->QueuePayload().queueUnplacedGroupCount != (continuation ? (record.targetMember.Exact() ? 3u : 2u) : 2u) ||
            queue->QueuePayload().queueInitialCurrentDelayedCount > queue->QueuePayload().queueInitialCurrentDelayedArms.size() ||
            queue->QueueFiling().queueTransitionGroupArmCount > queue->QueueFiling().queueTransitionGroupArms.size() ||
            queue->QueueFiling().queueSourceControlArmCount > queue->QueueFiling().queueTransitionGroupArmCount ||
            (queue->QueueFiling().queueSourceControlArmCount != 0 && !queue->QueueFiling().queueTransition.Valid())) return false;
        // Canonical parent bindings are acquired only by final entry preparation.
        if (!continuation && (record.future == nullptr || !record.targetMember.Exact() ||
            record.prerequisiteMember != ScheduleGroupSliceIdentity{} || record.prerequisiteMemberPin.Valid() ||
            record.future->bindingArmPinEntry != FrontierEntryReceiptRef{} ||
            record.future->exitedFutureBindings != 0 || record.future->parentPin.Valid() ||
            record.future->parentPin.Owner() != nullptr || record.future->parentEntry != FrontierEntryReceiptRef{}))
            return false;
        std::uint32_t futureSounds = 0;
        for (const auto& source : pendingVariableFutureSources)
            futureSounds += source.group == &group && ResolvePlayableService(source.service) == queue;
        if (queue->QueueFiling().queueTransitionGroupArmCount != futureSounds + queue->QueueFiling().queueSourceControlArmCount) return false;
        std::array<std::uint32_t, 3> roles{};
        for (const auto& origin : pendingVariableQueueNativeOrigins) {
            if (origin.group != &group || origin.service.token != primary.service.token) continue;
            if (origin.disposed || origin.recordKind != primary.recordKind || origin.recordSlot != primary.recordSlot ||
                origin.recordGeneration != record.generation || origin.recordNext != record.next ||
                origin.attemptGeneration != attempt.generation || ResolvePlayableService(origin.service) != queue ||
                origin.partition.slot != queue->partition.slot || origin.partition.generation != queue->partition.generation ||
                origin.queue.slot != queue->queueInstance.slot || origin.queue.generation != queue->queueInstance.generation ||
                origin.scope.cohortRoot != attempt.root || origin.scope.selectedFutureDomain != 0 ||
                origin.identity.committedRow >= originalQueueGroupHolders.size() ||
                !timelinePool.IsOriginalQueueFutureGroupRegistrationFor(
                    originalQueueGroupHolders[origin.identity.committedRow], origin.identity, attempt.root) ||
                (settled ? !MatchesPendingVariableRetiredNativeScope(group, origin.identity, origin.scope.cohortRoot,
                    origin.scope.provisionalAnchorFrame, origin.scope.input)
                    : !originalQueueGroupHolders[origin.identity.committedRow].MatchesOriginalScope(
                        origin.scope.cohortRoot, origin.scope.provisionalAnchorFrame, origin.scope.input, timelineArms))) return false;
            const auto role = static_cast<std::uint32_t>(origin.role);
            if (role >= roles.size()) return false;
            ++roles[role];
            const bool current = origin.role == Origin::Role::Current;
            const bool isPrimary = origin.role == Origin::Role::Primary;
            if ((isPrimary && origin.identity != record.primaryGroup) ||
                (current && (!continuation || origin.identity != record.prerequisiteMember)) ||
                (!isPrimary && !current && origin.identity != record.conditionalMember && origin.identity != record.targetMember)) return false;
            const auto frameIndex = isPrimary ? (continuation ? 1u : 0u)
                : current ? 0u : origin.identity.sliceIndex + (continuation ? 1u : 0u);
            const auto members = isPrimary ? 0u : current ? queue->QueuePayload().queueInitialCurrentDelayedCount : queue->QueueFiling().queueTransitionGroupArmCount;
            const auto controls = isPrimary || current ? 0u : queue->QueueFiling().queueSourceControlArmCount;
            const auto* arms = current ? queue->QueuePayload().queueInitialCurrentDelayedArms.data() : queue->QueueFiling().queueTransitionGroupArms.data();
            if (frameIndex >= queue->QueuePayload().queueUnplacedGroupCount ||
                origin.scope.input.executeFrame != queue->QueuePayload().queueUnplacedGroupFrames[frameIndex] ||
                origin.scope.input.memberCount != members || origin.scope.input.sourceControlCount != controls ||
                (isPrimary || current ? origin.identity.sliceIndex != 0 : origin.identity.sliceIndex >=
                    queue->QueuePayload().queueUnplacedGroupCount - (continuation ? 1u : 0u))) return false;
            for (std::uint32_t member = 0; member < members; ++member) {
                if (!SameOriginalSingleArm(origin.scope.input.members[member], arms[member])) return false;
                if (member < controls) {
                    TimelineArmObservation control{};
                    ArmGroupMemberSnapshot actual{};
                    if (!timelineArms.Observe(arms[member], &control) || control.startedBlockSequence != 0 ||
                        !SameCanonicalDecision(control.parentGroup.decision, queue->QueueFiling().queueDecision) || control.memberIndex != member ||
                        !armGroups.CaptureMember(queue->QueueFiling().queueArmGroup, member, &actual) ||
                        !SameOriginalSingleArm(actual.token, arms[member]) ||
                        (control.state != ArmState::Armed && control.state != ArmState::CancelRequested &&
                         control.state != ArmState::Tombstoned)) return false;
                }
            }
        }
        if (roles[0] != 1 || roles[1] != (continuation ? 1u : 0u) ||
            roles[2] != queue->QueuePayload().queueUnplacedGroupCount - (continuation ? 1u : 0u)) return false;
    }
    if (queueCount == 0) return false;
    // Accepted future factories have transferred to this Queue; their old slots cannot issue cleanup rights.
    for (std::uint32_t index = 0; index < scratch.queueFutureAttemptCount; ++index) {
        if (index >= scratch.storage.queueFutureAttempts.size() || index >= scratch.storage.queueFutureOwners.size() ||
            scratch.storage.queueFutureAttempts[index].Valid() || scratch.storage.queueFutureOwners[index].engine != nullptr)
            return false;
        const auto& owner = scratch.storage.queueFutureOwners[index];
        if (owner.parent.Valid() || owner.child.Valid() || owner.committed || owner.rootLinkDeferred ||
            owner.originalParentLinks != nullptr) return false;
    }
    for (const auto& node : pendingVariableFutureNodes) {
        if (node.group != &group) continue;
        const auto* previous = FindFrontierAttempt(*this, node.preparation);
        if (previous != nullptr && previous->storage.phase != EngineFrontierAttemptPhase::Free) return false;
    }
    // Authenticate the outer factory before retiring any of its current Sources.
    DecisionReserveRequest coordinatorInput{};
    coordinatorInput.ticket.sequence = scratch.row->ticket;
    coordinatorInput.world = scratch.row->Invocation().worldGeneration;
    coordinatorInput.transport = timelinePool.Epoch();
    coordinatorInput.expectedContinuationGeneration = scratch.storage.generation;
    coordinatorInput.sliceCount = 1;
    ArmGroupSnapshot coordinator{};
    if (!scratch.frontierDescriptor.primary.Exact() ||
        !decisions.MatchesOpenReservation(scratch.frontierCoordinator, coordinatorInput) ||
        decisions.ResolveFrontierActivation(scratch.frontierCoordinator) != nullptr ||
        decisions.HasFrontierDecisionBinding(scratch.frontierCoordinator) ||
        !armGroups.Capture(scratch.frontierCoordinatorGroup, &coordinator) || coordinator.memberCount != 0 ||
        !SameCanonicalDecision(coordinator.parent, scratch.frontierCoordinator)) return false;
    std::uint32_t nativeCount = 1u + group.queueNativeOriginCount + group.nestedInitialSideCount;
    for (std::uint32_t side = 0; side < 2; ++side) {
        const auto decision = side == 0 ? scratch.row->variableControlDiscreteDecision : scratch.row->variableControlContinuousDecision;
        const auto bank = side == 0 ? scratch.row->variableControlDiscreteBank : scratch.row->variableControlContinuousBank;
        const auto armGroup = side == 0 ? scratch.row->variableControlDiscreteArmGroup : scratch.row->variableControlContinuousArmGroup;
        const auto native = side == 0 ? scratch.row->InitialLaneDiscreteGroup() : scratch.row->InitialLaneContinuousGroup();
        if (!bank.Valid()) {
            if (decision.Valid() || armGroup.Valid() || native.Valid()) return false;
            continue;
        }
        if (!variableControlInstances.MatchesOriginalInitialSideReceipt(group.initialSides[side],
                scratch.row->variableControlInstance, side == 0 ? VariableControlSide::Discrete : VariableControlSide::Continuous,
                decision, bank)) return false;
        if (!decision.Valid()) {
            if (armGroup.Valid() || native.Valid()) return false;
            continue;
        }
        auto current = group.initialDecisionInputs[side];
        current.ticket.sequence = scratch.row->ticket;
        const auto* baseline = ResolveOriginalSingleDecisionBaseline(this, decisions, decision);
        ArmGroupSnapshot arms{};
        if (baseline == nullptr || !decisions.MatchesOriginalDecisionFactory(*baseline, group.initialDecisionInputs[side]) ||
            !decisions.MatchesOpenReservation(decision, current) || decisions.ResolveFrontierActivation(decision) != nullptr ||
            decisions.HasFrontierDecisionBinding(decision) || !native.Exact() || !armGroups.Capture(armGroup, &arms) ||
            !SameCanonicalDecision(arms.parent, decision) || arms.memberCount != (side == 0
                ? scratch.row->variableControlInitialDiscreteMemberCount : scratch.row->variableControlInitialContinuousMemberCount))
            return false;
        ++nativeCount;
    }
    auto& census = initialQueueLaneGroupsScratch;
    const auto actualNativeCount = timelinePool.CaptureLiveImmediateLaneCohortGroups(attempt.root, census.data(), census.size());
    if (actualNativeCount > census.size() || (attempt.privateVcProducerCount == 0 ? actualNativeCount != nativeCount
        : actualNativeCount != attempt.originalLaneDemand.groups)) return false;
    for (std::size_t index = 0; index < actualNativeCount; ++index) {
        const auto identity = census[index].identity;
        std::uint32_t matches = identity == scratch.frontierDescriptor.primary;
        matches += identity == scratch.row->InitialLaneDiscreteGroup();
        matches += identity == scratch.row->InitialLaneContinuousGroup();
        for (std::uint32_t side = 0; side < group.nestedInitialSideCount; ++side)
            matches += identity == group.nestedInitialSides[side].group;
        for (const auto& origin : pendingVariableQueueNativeOrigins)
            matches += origin.group == &group && origin.identity == identity;
        if (matches > 1 || (attempt.privateVcProducerCount == 0 && matches != 1)) return false;
    }
    std::array<TimelineArmObservation, kMaxKnownScheduleLeaves> observations{};
    for (std::uint32_t leaf = 0; leaf < group.leafCount; ++leaf) {
        auto& observation = observations[leaf];
        if (!timelineArms.Observe(group.leafArms[leaf], &observation) || observation.startedBlockSequence != 0 ||
            !observation.parentGroup.Valid()) return false;
        ArmGroupToken parent{};
        std::uint32_t parents = 0;
        const auto match = [&](DecisionToken decision, ArmGroupToken arms) noexcept {
            if (decision.Valid() && SameCanonicalDecision(observation.parentGroup.decision, decision)) {
                parent = arms;
                ++parents;
            }
        };
        match(scratch.row->variableControlDiscreteDecision, scratch.row->variableControlDiscreteArmGroup);
        match(scratch.row->variableControlContinuousDecision, scratch.row->variableControlContinuousArmGroup);
        for (std::uint32_t side = 0; side < group.nestedInitialSideCount; ++side)
            match(group.nestedInitialSides[side].decision, group.nestedInitialSides[side].armGroup);
        ArmGroupMemberSnapshot member{};
        if (parents != 1 || !armGroups.CaptureMember(parent, observation.memberIndex, &member) ||
            !SameOriginalSingleArm(member.token, group.leafArms[leaf]) ||
            (settled ? observation.state != ArmState::Tombstoned || observation.tombstoneAudioSequence == 0 ||
                !originalSourceSubmissions.PendingInstalledSourceRetirementSettled(group.leafRetirementReceipts[leaf], group.leafArms[leaf])
                : !MatchesPendingVariableGroupLeaf(group, leaf))) return false;
    }
    if (outObservations != nullptr) *outObservations = observations;
    return true;
}

bool Engine::BeginPendingVariableQueueReprepare(EngineActionPlayScratch& scratch,
    const EngineImmediateEntryAttempt& attempt, OriginalPendingVariableGroupHolder& group) noexcept {
    if (!CanBeginPendingVariableQueueReprepare(scratch, attempt, group, true)) return false;
    auto& issued = group.reprepare_;
    issued.queueCount = 0;
    for (const auto& primary : pendingVariableQueueNativeOrigins) {
    if (primary.group != &group || primary.role != OriginalPendingVariableQueueNativeOrigin::Role::Primary) continue;
    const bool continuation = primary.recordKind == OriginalPendingVariableQueueNativeOrigin::RecordKind::Continuation;
    const auto recordSlot = primary.recordSlot;
    auto borrowed = BorrowQueueLaneRecord(*this, continuation, recordSlot);
    if (!borrowed) return false;
    const auto& record = *borrowed;
    auto* queue = ResolvePlayableService(record.service, record.ownerInstance, record.ownerEpoch);
    QueueStopRetirementIdentity identity{};
    if (queue == nullptr || !CaptureQueueStopRetirementIdentity(*this, *queue, identity)) return false;
    for (const auto& source : pendingVariableFutureSources) {
        if (source.group != &group) continue;
        TimelineArmObservation arm{};
        ArmGroupMemberSnapshot member{};
        ArmGroupSnapshot arms{};
        if (ResolvePlayableService(source.service) != queue) continue;
        if (!timelineArms.Observe(source.arm, &arm) || arm.state != ArmState::Tombstoned ||
            arm.tombstoneAudioSequence == 0 || arm.startedBlockSequence != 0 ||
            !SameCanonicalDecision(arm.parentGroup.decision, queue->QueueFiling().queueDecision) ||
            arm.memberIndex != source.memberIndex ||
            !armGroups.Capture(queue->QueueFiling().queueArmGroup, &arms) ||
            !SameCanonicalDecision(arms.parent, queue->QueueFiling().queueDecision) ||
            (arms.state != ArmGroupState::Retiring && !armGroups.BeginRetire(queue->QueueFiling().queueArmGroup)) ||
            !armGroups.CaptureMember(queue->QueueFiling().queueArmGroup, source.memberIndex, &member) ||
            !SameOriginalSingleArm(member.token, source.arm) ||
            (!member.tombstoned && !armGroups.Tombstone(queue->QueueFiling().queueArmGroup, source.arm, arm.tombstoneAudioSequence)))
            return false;
    }
    if (issued.queueCount >= issued.queues.size()) return false;
    auto& captured = issued.queues[issued.queueCount++];
    captured = {};
    captured.service = PlayableServiceReference(*queue);
    captured.recordSlot = recordSlot;
    captured.recordGeneration = record.generation;
    captured.recordNext = record.next;
    captured.continuation = continuation;
    captured.initialDecision = identity.initialDecision;
    captured.initialGroup = identity.initialGroup;
    captured.canonicalInitial = identity.canonicalInitial;
    captured.initialCommitted = identity.initialCommitted;
    captured.initialTransferred = identity.initialTransferred;
    }
    return true;
}

bool Engine::ReturnPendingVariableQueueReprepareReaders(EngineActionPlayScratch& scratch,
    EngineImmediateEntryAttempt& attempt, OriginalPendingVariableGroupHolder& group) noexcept {
    auto& issued = group.reprepare_;
    if (issued.queueCount > issued.queues.size()) return false;
    for (std::uint32_t index = 0; index < issued.queueCount; ++index) {
    auto& captured = issued.queues[index];
    if (!captured.service.Valid()) return false;
    if (captured.readersReturned) continue;
    auto* queue = ResolvePlayableService(captured.service);
    auto borrowed = BorrowQueueLaneRecord(*this, captured.continuation, captured.recordSlot);
    if (queue == nullptr || !borrowed) return false;
    const auto& record = *borrowed;
    if (record.generation != captured.recordGeneration || record.next != captured.recordNext ||
        record.service != captured.service.token || record.ownerInstance != captured.service.owner ||
        record.ownerEpoch != captured.service.epoch || record.root != attempt.root ||
        record.attemptGeneration != attempt.generation) return false;
    if (record.prerequisiteMemberPin.Valid() && !record.prerequisiteMemberPin.Release(mixer.BlocksRendered())) return false;
    if (record.future != nullptr) {
        if (record.future->parentPin.Valid() && !record.future->parentPin.Release()) return false;
        record.future->parentEntry = {};
    }
    if (queue->frontierLifetimePin.Valid()) {
        if (!(queue->frontierLifetimeEntry == scratch.frontierDescriptor.entry) || !queue->frontierLifetimePin.Release())
            return false;
        queue->frontierLifetimeEntry = {};
    } else if (queue->frontierLifetimeEntry.Valid()) return false;
    captured.readersReturned = true;
    }
    return true;
}

bool Engine::ReturnPendingVariableQueueReprepareRecords(EngineImmediateEntryAttempt& attempt) noexcept {
    using Captured = OriginalPendingVariableGroupHolder::QueueRetirement;
    for (auto& group : acceptedPendingVariableGroups) {
        if (group.engine != this || group.reprepare_.attempt != &attempt) continue;
        if (group.reprepare_.attemptGeneration != attempt.generation ||
            group.reprepare_.queueCount > group.reprepare_.queues.size()) return false;
        for (std::uint32_t index = 0; index < group.reprepare_.queueCount; ++index)
            if (!group.reprepare_.queues[index].readersReturned) return false;
        for (const auto& origin : pendingVariableQueueNativeOrigins)
            if (origin.group == &group && !origin.disposed) return false;
    }
    // Pop the actual shared chain once and preserve each successful owner's prefix.
    for (const bool continuation : {true, false}) {
        auto& count = continuation ? attempt.queueContinuationCount : attempt.queueFutureCount;
        auto& head = continuation ? attempt.queueContinuationHead : attempt.queueFutureHead;
        while (count != 0) {
            Captured* owner = nullptr;
            for (auto& group : acceptedPendingVariableGroups) {
                if (group.engine != this || group.reprepare_.attempt != &attempt ||
                    group.reprepare_.attemptGeneration != attempt.generation) continue;
                for (std::uint32_t index = 0; index < group.reprepare_.queueCount; ++index) {
                    auto& saved = group.reprepare_.queues[index];
                    if (saved.recordReturned || saved.continuation != continuation || saved.recordSlot != head) continue;
                    if (owner != nullptr) return false;
                    owner = &saved;
                }
            }
            auto borrowed = BorrowQueueLaneRecord(*this, continuation, head);
            if (owner == nullptr || !borrowed) return false;
            auto& record = *borrowed;
            if (!record.occupied || record.generation != owner->recordGeneration || record.next != owner->recordNext ||
                record.service != owner->service.token || record.ownerInstance != owner->service.owner ||
                record.ownerEpoch != owner->service.epoch || record.root != attempt.root ||
                record.attemptGeneration != attempt.generation || record.prerequisiteMemberPin.Valid() ||
                record.sourceTransitionBinding.Valid()) return false;
            record.primaryGroup = {};
            record.prerequisiteMember = {};
            record.conditionalMember = {};
            record.targetMember = {};
            if (!(continuation ? ReleaseQueueContinuationHeadRecord(*this, attempt) : ReleaseQueueFutureHeadRecord(*this, attempt)))
                return false;
            owner->recordReturned = true;
        }
        if (head != UINT32_MAX) return false;
    }
    return true;
}

bool Engine::ServicePendingVariableQueueReprepare(EngineActionPlayScratch& scratch,
    EngineImmediateEntryAttempt& attempt, OriginalPendingVariableGroupHolder& group) noexcept {
    auto& issued = group.reprepare_;
    if (issued.queueCount > issued.queues.size()) return false;
    if (issued.queueCount == 0) return true;
    if (!ReturnPendingVariableQueueReprepareRecords(attempt)) return false;
    if (!ReturnPendingVariableGroupRetiredLeafStorage(group)) return false;
    for (std::uint32_t index = 0; index < issued.queueCount; ++index) {
    auto& captured = issued.queues[index];
    auto* queue = ResolvePlayableService(captured.service);
    if (queue == nullptr || !captured.readersReturned) return false;
    const auto completed = mixer.BlocksRendered();
    for (const auto& origin : pendingVariableQueueNativeOrigins)
        if (origin.group == &group && !origin.disposed) return false;
    if (!captured.recordReturned) return false;
    if (!captured.controlReturned) {
        for (std::uint32_t member = 0; member < queue->QueueFiling().queueSourceControlArmCount; ++member) {
            const auto arm = queue->QueueFiling().queueTransitionGroupArms[member];
            TimelineArmObservation observation{};
            ArmGroupMemberSnapshot native{};
            ArmGroupSnapshot arms{};
            if (!armGroups.Capture(queue->QueueFiling().queueArmGroup, &arms) || !SameCanonicalDecision(arms.parent, queue->QueueFiling().queueDecision) ||
                !armGroups.CaptureMember(queue->QueueFiling().queueArmGroup, member, &native) || !SameOriginalSingleArm(native.token, arm)) return false;
            if (timelineArms.Observe(arm, &observation)) {
                if (observation.startedBlockSequence != 0 ||
                    !SameCanonicalDecision(observation.parentGroup.decision, queue->QueueFiling().queueDecision) || observation.memberIndex != member ||
                    (observation.state != ArmState::Armed && observation.state != ArmState::CancelRequested &&
                     observation.state != ArmState::Tombstoned) || !DropTimelineArm(*this, arm, completed)) return false;
                if (timelineArms.Observe(arm, &observation) &&
                    (observation.state != ArmState::Tombstoned || observation.tombstoneAudioSequence == 0)) return false;
            } else if (!native.tombstoned) return false;
            if (!armGroups.CaptureMember(queue->QueueFiling().queueArmGroup, member, &native) || !native.tombstoned ||
                !SameOriginalSingleArm(native.token, arm) || !armGroups.Capture(queue->QueueFiling().queueArmGroup, &arms) ||
                arms.state != ArmGroupState::Retiring || arms.maxTombstoneSequence == 0) return false;
        }
        captured.controlReturned = true;
    }
    if (!captured.physicalReturned) {
        const auto clearCompletion = [&](VnVoiceHandle render, KnownCompletionPredicateV1& completion) noexcept {
            if (completion.owner.kind != CompletionOwnerKind::SingleQueue) return true;
            if (!ClearQueueCompletionOwner(*this, render, completion)) return false;
            completion = {};
            return true;
        };
        if (!clearCompletion(queue->renderHandle, queue->QueuePayload().queueCurrentCompletion) ||
            !clearCompletion(queue->QueuePayload().queueSuccessorRenderHandle, queue->QueueFiling().queueSuccessorCompletion)) return false;
        for (const auto& source : pendingVariableFutureSources) {
            if (source.group != &group) continue;
            if (ResolvePlayableService(source.service) != queue) continue;
            if (source.retained || !source.retirement.StorageReturned() || !DropTimelineArm(*this, source.arm, completed)) return false;
            TimelineArmObservation arm{};
            if (timelineArms.Observe(source.arm, &arm) || voices.Resolve(OriginalSourceSubmissionRegistry::RenderOf(source.arm)) != nullptr ||
                !voices.ReleaseObserved(source.release)) return false;
        }
        if (!ClearQueueSuccessorInstallationAfterNativeEnd(*this, *queue, completed)) return false;
        if (queue->QueueFiling().queueConditional.Valid()) {
            QueueInstanceSnapshot instance{};
            if (!queueInstances.Capture(queue->queueInstance, &instance) ||
                (instance.pendingVersion != 0 && !queueInstances.RetireConditionalForAbort(
                    queue->queueInstance, queue->QueueFiling().queueConditional, queue->QueueFiling().queueDecision))) return false;
            queue->QueueFiling().queueConditional = {};
        }
        captured.physicalReturned = true;
    }
    if (!captured.decisionsReturned) {
        const QueueStopRetirementIdentity identity{captured.initialDecision, captured.initialGroup,
            captured.canonicalInitial, captured.initialCommitted, captured.initialTransferred};
        if (!TransferQueueStopDecisions(*this, *queue, identity, completed)) return false;
        captured.decisionsReturned = true;
    }
    if (!captured.factoriesReturned) {
        if (!ReleaseQueueStopFactories(*this, *queue, completed)) return false;
        captured.factoriesReturned = true;
    }
    if (!TryReleaseOccurrenceAfterFence(*this, queue->QueuePayload().queueCurrentOccurrence, completed) ||
        !TryReleaseOccurrenceAfterFence(*this, queue->QueueFiling().queueSuccessorOccurrence, completed) ||
        !TryReleaseOccurrenceAfterFence(*this, queue->QueuePayload().queueRetiringOccurrence, completed) ||
        !TryReleaseOccurrenceAfterFence(*this, queue->QueuePayload().queueAbortedSuccessorOccurrence, completed)) return false;
    }
    return true;
}

bool Engine::ServicePendingVariableGroupReprepare(EngineActionPlayScratch& scratch,
    EngineImmediateEntryAttempt& attempt) noexcept {
    auto* group = OriginalPendingVariableGroupForReprepare(scratch, attempt);
    if (group == nullptr || pendingVariableGroupReplacementActive) return false;
    auto& issued = group->reprepare_;
    auto& row = *scratch.row;
    using Phase = OriginalPendingVariableGroupHolder::InitialReprepare::Phase;
    const auto completed = mixer.BlocksRendered();
    const bool registered = issued.cohortHead != nullptr &&
        MatchesRegisteredPendingVariableCohortReprepare(scratch, attempt);
    if (issued.cohortHead != nullptr && (!registered ||
        issued.cohortPhase != OriginalPendingVariableGroupHolder::InitialReprepare::CohortPhase::GroupsReturned)) return false;
    if (!registered && issued.phase == Phase::Issued) {
        if (attempt.lane.slot != issued.lane.slot || attempt.lane.generation != issued.lane.generation ||
            !immediateActionLane.Cancel(attempt.lane) ||
            !RetireOriginalImmediateEntryLane(attempt, completed)) return false;
        MarkPrivateImmediateEntryPinsRetired(*this, attempt.lane);
        attempt.lane = {};
        issued.phase = Phase::LaneReturned;
    }
    if (attempt.lane.Valid()) return false;
    if (issued.phase == Phase::LaneReturned) {
        if (!ReturnPendingVariableQueueReprepareReaders(scratch, attempt, *group)) return false;
        // The sealed native group census is the authority for domain cancellation.
        auto& captures = initialQueueLaneGroupsScratch;
        const auto count = timelinePool.CaptureLiveImmediateLaneCohortGroups(attempt.root,
            captures.data(), captures.size());
        if (count > captures.size() || count > issued.nativeGroupCount) return false;
        for (std::size_t index = 0; index < count; ++index) {
            const auto& identity = captures[index].identity;
            if (std::count(issued.nativeGroups.begin(), issued.nativeGroups.end(), identity) != 1 ||
                identity.committedRow >= originalQueueGroupHolders.size() ||
                !timelinePool.IsOriginalQueueFutureGroupRegistrationFor(
                    originalQueueGroupHolders[identity.committedRow], identity, attempt.root)) return false;
        }
        if (!registered && !CancelOriginalQueueLaneGroups(attempt.root, completed)) return false;
        for (std::uint32_t side = 0; side < 2u + group->nestedInitialSideCount; ++side) {
            if (issued.armGroupsReturned[side]) continue;
            const auto original = issued.armGroups[side];
            auto* owner = &row;
            bool discrete = side == 0;
            if (side >= 2u) {
                const auto& captured = group->nestedInitialSides[side - 2u];
                owner = ResolvePlayableService(captured.service);
                discrete = captured.side == VariableControlSide::Discrete;
                if (owner == nullptr) return false;
            }
            auto& actual = discrete ? owner->variableControlDiscreteArmGroup : owner->variableControlContinuousArmGroup;
            if (original.Valid()) {
                ArmGroupSnapshot arms{};
                if (actual.slot != original.slot || actual.generation != original.generation ||
                    !armGroups.Capture(original, &arms) || arms.state != ArmGroupState::Retiring ||
                    arms.parent.slot != issued.decisions[side].slot ||
                    arms.parent.generation != issued.decisions[side].generation ||
                    arms.tombstonedCount != arms.memberCount ||
                    !armGroups.Reclaim(original, completed)) return false;
                actual = {};
            } else if (actual.Valid()) return false;
            issued.armGroupsReturned[side] = true;
        }
        if (!issued.coordinatorGroupReturned) {
            ArmGroupSnapshot arms{};
            if (scratch.frontierCoordinatorGroup.slot != issued.coordinatorGroup.slot ||
                scratch.frontierCoordinatorGroup.generation != issued.coordinatorGroup.generation ||
                !armGroups.Capture(issued.coordinatorGroup, &arms) || arms.memberCount != 0 ||
                arms.parent.slot != issued.coordinator.slot || arms.parent.generation != issued.coordinator.generation ||
                (arms.state != ArmGroupState::Retiring && !armGroups.BeginRetire(issued.coordinatorGroup)) ||
                !armGroups.Reclaim(issued.coordinatorGroup, completed)) return false;
            scratch.frontierCoordinatorGroup = {};
            issued.coordinatorGroupReturned = true;
        }
        if (!issued.coordinatorReturned) {
            if (scratch.frontierCoordinator.slot != issued.coordinator.slot ||
                scratch.frontierCoordinator.generation != issued.coordinator.generation ||
                decisions.ResolveFrontierActivation(issued.coordinator) != nullptr ||
                decisions.HasFrontierDecisionBinding(issued.coordinator)) return false;
            if (decisions.MatchesOpenReservation(issued.coordinator, issued.coordinatorInput) &&
                !decisions.Cancel(issued.coordinator)) return false;
            auto* baseline = ResolveOriginalSingleDecisionBaseline(this, decisions, issued.coordinator);
            if (!decisions.MatchesCancelledReservation(issued.coordinator, issued.coordinatorInput) ||
                !decisions.ReclaimCancelled(issued.coordinator, baseline)) return false;
            scratch.frontierCoordinator = {};
            scratch.frontierCoordinatorCancelled = false;
            issued.coordinatorReturned = true;
        }
        row.InitialLaneDiscreteGroup() = {};
        row.InitialLaneContinuousGroup() = {};
        for (std::uint32_t index = 0; index < group->nestedInitialSideCount; ++index) {
            auto& captured = group->nestedInitialSides[index];
            auto* owner = ResolvePlayableService(captured.service);
            if (owner == nullptr) return false;
            auto& decision = captured.side == VariableControlSide::Discrete
                ? owner->variableControlDiscreteDecision : owner->variableControlContinuousDecision;
            if (!captured.sideReturned) {
                if (!SameCanonicalDecision(decision, captured.decision) ||
                    !variableControlInstances.MatchesOriginalInitialSideReceipt(captured.original,
                        captured.instance, captured.side, captured.decision, captured.bank) ||
                    !variableControlInstances.CancelSide(captured.instance, captured.side, captured.decision)) return false;
                captured.sideReturned = true;
            }
            if (!captured.decisionReturned) {
                auto current = captured.input;
                current.ticket.sequence = row.ticket;
                auto* baseline = ResolveOriginalSingleDecisionBaseline(this, decisions, captured.decision);
                if (baseline == nullptr || !decisions.MatchesOriginalDecisionFactory(*baseline, captured.input)) return false;
                if (decisions.MatchesOpenReservation(captured.decision, current) && !decisions.Cancel(captured.decision)) return false;
                if (!decisions.MatchesCancelledReservation(captured.decision, current) ||
                    !decisions.ReclaimCancelled(captured.decision, baseline)) return false;
                decision = {};
                captured.decisionReturned = true;
            }
            if (captured.side == VariableControlSide::Discrete) {
                owner->InitialLaneDiscreteGroup() = {};
                owner->variableControlDiscretePages = {};
                owner->variableControlDiscreteBank = {};
            } else {
                owner->InitialLaneContinuousGroup() = {};
                owner->variableControlContinuousPages = {};
                owner->variableControlContinuousBank = {};
            }
        }
        scratch.frontierDescriptor = {};
        issued.phase = Phase::GroupsReturned;
    }
    if (issued.phase == Phase::GroupsReturned) {
        if (!ServicePendingVariableQueueReprepare(scratch, attempt, *group)) return false;
        for (std::uint32_t leaf = 0; leaf < group->leafCount; ++leaf) {
            if (!originalSourceSubmissions.ReturnPendingInstalledSourceRetirementStorage(
                    group->leafRetirementReceipts[leaf], group->leafArms[leaf])) return false;
            if (group->leafRetained[leaf]) {
                if (!MatchesPendingVariableGroupLeaf(*group, leaf)) return false;
                ReturnPendingVariableLeafSource(pendingVariableLeafSources[group->leafArms[leaf].slot]);
            }
            if (!DropTimelineArm(*this, group->leafArms[leaf], completed)) return false;
            TimelineArmObservation arm{};
            if (timelineArms.Observe(group->leafArms[leaf], &arm)) return false;
        }
        for (std::uint32_t index = 0; index < group->topology_.nodeCount; ++index)
            group->topology_.nodes[index].loan.Release();
        for (std::uint32_t child = 0; child < issued.childCount; ++child) {
            if (issued.childrenReturned[child]) continue;
            const auto actual = playableInstances.Classify(issued.children[child]);
            if (actual.live && (actual.parent != row.ownerInstance ||
                actual.scheduleEpoch != issued.childEpochs[child])) return false;
            if (!RetirePlayableInstanceTree(*this, issued.children[child], PlayableTerminalKind::ReplacementReset) ||
                playableInstances.Classify(issued.children[child]).live) return false;
            issued.childrenReturned[child] = true;
        }
        issued.phase = Phase::ChildrenReturned;
    }
    if (issued.phase == Phase::ChildrenReturned) {
        const auto bases = StorageBasesForRow(*this, row);
        for (std::uint32_t index = 0; index < group->leafCount; ++index) {
            const auto& original = issued.members[index];
            EnginePlayableServiceRow* owner = nullptr;
            std::size_t slot = 0;
            if (original.logicalSlot >= PlayableMemberCount() ||
                !ResolvePlayableMember(original.reference, &owner, &slot) ||
                !IsPlayableServiceDescendant(*this, *owner, row) ||
                slot != original.physicalSlot) return false;
            const auto& reference = ReadPlayableMemberReference(original.logicalSlot);
            const auto& member = ReadPlayableMember(slot).completion;
            const auto* record = ResolveMemberProgram(original.reference);
            if (record == nullptr || owner->memberPrograms[original.reference.memberOffset] != original.program)
                return false;
            const auto& schedule = record->schedule;
            TimelineArmObservation arm{};
            if (reference.service.token != original.reference.service.token ||
                reference.service.owner != original.reference.service.owner ||
                reference.service.epoch != original.reference.service.epoch ||
                reference.service.invocationGeneration != original.reference.service.invocationGeneration ||
                reference.partitionGeneration != original.reference.partitionGeneration ||
                reference.memberOffset != original.reference.memberOffset || reference.leaf != original.reference.leaf ||
                reference.leafEpoch != original.reference.leafEpoch ||
                reference.authoredChildOrdinal != original.reference.authoredChildOrdinal ||
                !SameOriginalSingleArm(ReadPlayableMember(slot).arm, original.arm) ||
                ReadPlayableMember(slot).render != original.render ||
                ReadPlayableMember(slot).release.slot != original.release.slot ||
                ReadPlayableMember(slot).release.targetSequence != original.release.targetSequence ||
                member.source.Valid() || !member.resourcesRetired ||
                sourceTerminals.Resolve(original.source) != nullptr || !voices.ReleaseObserved(original.release) ||
                timelineArms.Observe(original.arm, &arm) || playableInstances.Classify(original.reference.leaf).live ||
                timelinePool.HasProgramReference(schedule.runtimeProgram) ||
                timelinePlanner.HasProgramReference(schedule.runtimeProgram)) return false;
        }
        auto& held = scratch.privateInitialVcPageCohort;
        if (registered && held.sequence != 0) {
            if (!(held.lanePrimary == issued.nativeGroups[0]) ||
                !(held.laneSides[0] == issued.nativeGroups[1]) ||
                !(held.laneSides[1] == issued.nativeGroups[2]) || held.LaneTransferHeld() ||
                scratch.variableControlInitialCommittedSliceCount != 0) return false;
            for (std::uint32_t side = 0; side < scratch.initialFrontierSideCount; ++side) {
                const auto& actual = scratch.storage.initialFrontierSides[side];
                if (std::count(issued.nativeGroups.begin() + 1, issued.nativeGroups.end(), actual.group) != 1)
                    return false;
            }
        }
        // Nested controllers hold logical mirrors of the same physical members.
        // Prove their entire original side census before detaching any mirror.
        for (std::uint32_t side = 0; side < group->nestedInitialSideCount; ++side) {
            const auto& captured = group->nestedInitialSides[side];
            auto* controller = ResolvePlayableService(captured.service);
            if (controller == nullptr || !captured.sideReturned || !captured.decisionReturned ||
                &controller->Invocation() != &row.Invocation() ||
                !IsPlayableServiceDescendant(*this, *controller, row)) return false;
            const bool discrete = captured.side == VariableControlSide::Discrete;
            const auto count = discrete ? controller->variableControlDiscreteMemberCount
                : controller->variableControlContinuousMemberCount;
            const auto offset = discrete ? 0u : controller->variableControlContinuousMemberOffset;
            const auto controllerBases = StorageBasesForRow(*this, *controller);
            if ((discrete ? count > controller->variableControlInitialArms.Discrete().size()
                    : count > controller->variableControlInitialArms.Continuous().size()) ||
                count != captured.memberCount || offset > playableStorage.memberStride ||
                count > playableStorage.memberStride - offset) return false;
            for (std::uint32_t memberIndex = 0; memberIndex < count; ++memberIndex) {
                EnginePlayableMemberReference mirror{};
                EnginePlayableServiceRow* owner = nullptr;
                std::size_t slot = 0;
                if (!CapturePlayableMemberReference(*controller, controllerBases.member + offset + memberIndex, &mirror) ||
                    !ResolvePlayableMember(mirror, &owner, &slot) ||
                    !IsPlayableServiceDescendant(*this, *owner, *controller)) return false;
                const auto arm = discrete ? controller->variableControlInitialArms.Discrete()[memberIndex]
                    : controller->variableControlInitialArms.Continuous()[memberIndex];
                if (std::count_if(issued.members.begin(), issued.members.begin() + group->leafCount,
                        [&](const auto& original) {
                            const auto& reference = original.reference;
                            return slot == original.physicalSlot && SameOriginalSingleArm(arm, original.arm) &&
                                mirror.service.token == reference.service.token &&
                                mirror.service.owner == reference.service.owner &&
                                mirror.service.epoch == reference.service.epoch &&
                                mirror.service.invocationGeneration == reference.service.invocationGeneration &&
                                mirror.partitionGeneration == reference.partitionGeneration &&
                                mirror.memberOffset == reference.memberOffset && mirror.leaf == reference.leaf &&
                                mirror.leafEpoch == reference.leafEpoch;
                        }) != 1) return false;
            }
        }
        for (std::uint32_t side = 0; side < group->nestedInitialSideCount; ++side) {
            const auto& captured = group->nestedInitialSides[side];
            const auto& controller = *ResolvePlayableService(captured.service);
            const auto controllerBases = StorageBasesForRow(*this, controller);
            const auto offset = captured.side == VariableControlSide::Discrete
                ? 0u : controller.variableControlContinuousMemberOffset;
            for (std::uint32_t memberIndex = 0; memberIndex < captured.memberCount; ++memberIndex)
                ClearPlayableMemberReferences(controllerBases.member + offset + memberIndex, 1);
        }
        // The entire old census is returned before any of its storage is reused.
        for (std::uint32_t index = 0; index < group->leafCount; ++index) {
            const auto& original = issued.members[index];
            const auto slot = original.physicalSlot;
            const auto offset = original.reference.memberOffset;
            EnginePlayableServiceRow* owner = nullptr;
            std::size_t resolvedSlot = 0;
            if (!ResolvePlayableMember(original.reference, &owner, &resolvedSlot) || resolvedSlot != slot)
                return false;
            if (offset >= owner->memberPrograms.size() || owner->memberPrograms[offset] != original.program)
                return false;
            if (!ReleaseMemberProgram(*owner, offset)) return false;
            if (!ReleasePlayableMember(*owner, offset)) return false;
            ClearPlayableMemberReferences(original.logicalSlot, 1);
            const auto logicalOffset = original.logicalSlot - bases.member;
            if (logicalOffset >= row.variableControlContinuousMemberOffset &&
                logicalOffset - row.variableControlContinuousMemberOffset < row.VariablePayload().variableControlMemberWeights.size())
                row.VariablePayload().variableControlMemberWeights[logicalOffset - row.variableControlContinuousMemberOffset] = {};
        }
        if (registered && held.sequence != 0) {
            // These exact native groups and Arms have already returned through the continuation.
            held.lanePrimary = {};
            held.laneSides = {};
            held.coordinator = {};
            held.coordinatorGroup = {};
            held.sequence = 0;
            for (std::uint32_t side = 0; side < scratch.initialFrontierSideCount; ++side)
                scratch.storage.initialFrontierSides[side] = {};
            scratch.initialFrontierSideCount = 0;
        }
        issued.phase = Phase::MemberStorageReturned;
    }
    if (issued.phase == Phase::MemberStorageReturned) {
        const auto& topology = group->topology_;
        if (!topology.sealed || topology.nodeCount > topology.nodes.size() ||
            scratch.variableControlNestedVariableControlCount > scratch.variableControlNestedServices.size() ||
            scratch.frontierServiceCount > scratch.storage.frontierServices.size()) return false;
        // Authenticate parent-first census order before retiring any service.
        for (std::uint32_t index = 0; index < topology.nodeCount; ++index) {
            const auto& node = topology.nodes[index];
            if (node.parent != row.ownerInstance && std::count_if(topology.nodes.begin(),
                    topology.nodes.begin() + index, [&](const auto& parent) {
                        return parent.handle == node.parent;
                    }) != 1) return false;
        }
        for (std::uint32_t index = 0; index < scratch.variableControlNestedVariableControlCount; ++index) {
            const auto& reference = scratch.variableControlNestedServices[index];
            if (reference.Valid() && std::count_if(topology.nodes.begin(),
                    topology.nodes.begin() + topology.nodeCount, [&](const auto& node) {
                        return node.handle == reference.owner && node.epoch == reference.epoch;
                    }) != 1) return false;
        }
        // Child and parent services may be different kinds; retire their union
        // in reverse original tree order while each live parent remains resolvable.
        for (std::uint32_t nodeIndex = topology.nodeCount; nodeIndex-- > 0;) {
            const auto& node = topology.nodes[nodeIndex];
            EnginePlayableServiceReference* original = nullptr;
            bool nestedControl = false;
            for (std::uint32_t index = 0; index < scratch.variableControlNestedVariableControlCount; ++index) {
                auto& reference = scratch.variableControlNestedServices[index];
                if (!reference.Valid() || reference.owner != node.handle || reference.epoch != node.epoch) continue;
                if (original != nullptr) return false;
                original = &reference;
                nestedControl = true;
            }
            for (std::uint32_t index = 0; index < scratch.frontierServiceCount; ++index) {
                auto& reference = scratch.storage.frontierServices[index].service;
                if (!reference.Valid() || reference.owner != node.handle || reference.epoch != node.epoch) continue;
                if (original != nullptr) return false;
                original = &reference;
            }
            if (original == nullptr) continue;
            auto& reference = *original;
            auto* service = ResolvePlayableService(reference);
            if (service != nullptr && (&service->Invocation() != &row.Invocation() ||
                    !IsPlayableServiceDescendant(*this, *service, row))) return false;
            if (!nestedControl) {
                if (!RetireNestedVariableControlService(*this, reference, false, &scratch)) return false;
                continue;
            }
            if (service == nullptr) {
                if (!RetireNestedVariableControlService(*this, reference, true, &scratch)) return false;
                continue;
            }
            if (service->variableControlDiscreteDecision.Valid() ||
                service->variableControlContinuousDecision.Valid() || service->variableControlDiscreteArmGroup.Valid() ||
                service->variableControlContinuousArmGroup.Valid()) return false;
            for (std::uint32_t side = 0; side < group->nestedInitialSideCount; ++side) {
                auto& captured = group->nestedInitialSides[side];
                if (captured.service.token != reference.token) continue;
                if (!captured.sideReturned || !captured.decisionReturned) return false;
                captured.original.Release();
            }
            if (service->variableControlInstance.Valid() && !variableControlInstances.Release(service->variableControlInstance))
                return false;
            service->variableControlInstance = {};
            service->scheduleLeafCount = service->pendingFutureCount = 0;
            service->variableControlDiscreteMemberCount = service->variableControlContinuousMemberCount = 0;
            service->variableControlInitialDiscreteMemberCount = service->variableControlInitialContinuousMemberCount = 0;
            if (!RetireNestedVariableControlService(*this, reference, true, &scratch)) return false;
        }
        if (issued.queueCount != 0) {
            if (issued.queueCount > issued.queues.size()) return false;
            for (std::uint32_t index = 0; index < issued.queueCount; ++index) {
                const auto& queue = issued.queues[index];
                if (!queue.readersReturned || !queue.recordReturned || !queue.controlReturned || !queue.physicalReturned ||
                    !queue.decisionsReturned || !queue.factoriesReturned || ResolvePlayableService(queue.service) != nullptr)
                    return false;
            }
            for (const auto& node : pendingVariableFutureNodes)
                if (node.group == group && (!node.disposed || playableInstances.Classify(node.handle).live)) return false;
            for (const auto& source : pendingVariableFutureSources) {
                if (source.group != group) continue;
                TimelineArmObservation arm{};
                if (source.retained || !source.retirement.StorageReturned() ||
                    !originalSourceSubmissions.PendingInstalledSourceTerminalReturned(source.retirement, source.arm) ||
                    timelineArms.Observe(source.arm, &arm) || !voices.ReleaseObserved(source.release) ||
                    voices.Resolve(OriginalSourceSubmissionRegistry::RenderOf(source.arm)) != nullptr) return false;
            }
            for (const auto& origin : pendingVariableQueueNativeOrigins)
                if (origin.group == group && !origin.disposed) return false;
        }
        issued.phase = Phase::MembersReturned;
    }
    return issued.phase == Phase::MembersReturned;
}

} // namespace harken
