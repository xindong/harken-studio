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
#include "../action/EntryOwnership.h"
#include "PendingVariableControl.h"
#include "SelectionControl.h"
#include "VariableControlInitial.h"
#include "../playback/PlaybackCancellation.h"
#include "../playback/PlaybackPreparation.h"
#include "../playback/PlaybackTypes.h"

namespace harken_api {}
using namespace harken_api;

namespace harken {
const EngineActionPlayScratch* Engine::OriginalStagedPendingVariableCohortChildren(
    EngineActionPlayScratch& producer, const EngineImmediateEntryAttempt& attempt) noexcept {
    auto* group = OriginalPendingVariableGroupForReprepare(producer, attempt);
    if (group == nullptr) return nullptr;
    const auto* child = FindFrontierAttempt(*this, group->reprepare_.replacementChildren);
    if (child == nullptr || !MatchesFinishedPendingVariableCohortSides(*child, producer, attempt) ||
        child->storage.phase != EngineFrontierAttemptPhase::PendingVariableChildren ||
        child->directCommandsReserved ||
        child->voiceStartCount > child->voiceStarts.size() ||
        !MatchesPendingVariableReplacementTopology(*child, false) ||
        child->voiceStartCount != child->pendingVariableReplacementLeafCount) return nullptr;
    const auto& row = *producer.row;
    const std::array<DecisionToken, 2> sides{row.variableControlDiscreteDecision, row.variableControlContinuousDecision};
    const auto* links = child->playableTreeExecutor.OriginalPreparedParentLinks(playableInstances);
    if (child->variableControlChildCount == 0 ? !PendingVariableReplacementEmptyCensus(*child) : links == nullptr)
        return nullptr;
    std::array<std::uint16_t, 2> members{};
    std::array<std::uint16_t, EngineActionPlayScratch::kPendingVariableReplacementControlCapacity> nativeMembers{};
    std::uint32_t commandsCount = 0;
    for (std::uint32_t index = 0; index < child->voiceStartCount; ++index) {
        const auto& start = child->voiceStarts[index];
        const auto& leaf = child->pendingVariableReplacementLeaves[index];
        const auto& owner = child->voiceStarts.Owners()[index];
        if (leaf.side != VariableControlSide::Discrete && leaf.side != VariableControlSide::Continuous) return nullptr;
        const auto side = leaf.side == VariableControlSide::Discrete ? 0u : 1u;
        if (!MatchesPendingVariableReplacementControl(*child, *group, leaf.controlIndex)) return nullptr;
        const auto& control = child->pendingVariableReplacementControls[leaf.controlIndex];
        if (!start.prepared || owner.engine != this || owner.token != &start || owner.committed ||
            !owner.armCommitProof.Valid() || !owner.voiceCommitProof.Valid() || !owner.EffectsProved() ||
            (HasOriginalQueueLedgerCommit(start) ? owner.ledgerCommitProof.Valid()
                : !ledger.MatchesPreparedPlayableCommit(owner.ledgerCommitProof, start.ledgerPreparation)) ||
            start.arm.slot >= pendingVariableLeafSources.size() ||
            !MatchesPendingVariableReplacementMemberStorage(*child, index) ||
            leaf.memberOrdinal != members[side]++ || !SameCanonicalDecision(leaf.weight.decision, sides[side]) ||
            leaf.nativeMemberOrdinal != nativeMembers[leaf.controlIndex]++ ||
            !SameCanonicalDecision(start.armPreparation.parentGroup.decision, control.decision) ||
            start.armPreparation.memberIndex != leaf.nativeMemberOrdinal ||
            start.commandCount > actionPlayCommandScratch.size() - commandsCount) return nullptr;
        commandsCount += start.commandCount;
        const auto& source = pendingVariableLeafSources[start.arm.slot];
        const auto* terminal = sourceTerminals.Resolve(start.sourceTerminal);
        EnginePlayableServiceRow* resource = nullptr;
        std::size_t slot = 0;
        if (!ResolvePlayableMember(leaf.storageReference, &resource, &slot)) return nullptr;
        if (source.group != nullptr || source.cut.Valid() || source.parent != row.ownerInstance ||
            source.programGeneration != child->variableControlLeafHandles[index] ||
            source.preparedStartFrame != child->pendingVariableReplacementAnchorFrame + leaf.authoredOffset ||
            !SameOriginalSingleArm(source.arm, start.arm) || !source.source.Valid() || !source.body.Valid() ||
            terminal == nullptr || terminal->leaf != leaf.storageReference.leaf ||
            terminal->acceptedEpoch != leaf.storageReference.leafEpoch || terminal->render != start.renderHandle ||
            terminal->release.slot != start.releaseObserver.slot ||
            terminal->release.targetSequence != start.releaseObserver.targetSequence ||
            terminal->controller != resource->rootInstance || ResolveSourceResourceOwner(terminal->resourceOwner) != resource ||
            !playableInstances.MatchesPreparedOriginalAncestry(*links, source.programGeneration, row.ownerInstance) ||
            !variables.MatchesPreparedTimelineReadUse(start.initialVariableReadUse, group->cut, start.renderHandle,
                owner.armCommitProof, originalSourceSubmissions, leaf.authoredOffset)) return nullptr;
        for (std::uint32_t prior = 0; prior < index; ++prior)
            if (child->voiceStarts[prior].arm.slot == start.arm.slot ||
                child->voiceStarts[prior].renderHandle == start.renderHandle ||
                (child->voiceStarts[prior].initialVariableReadUse.slot == start.initialVariableReadUse.slot &&
                 child->voiceStarts[prior].initialVariableReadUse.generation == start.initialVariableReadUse.generation))
                return nullptr;
    }
    if (child->queueFutureAttemptCount > child->storage.queueFutureAttempts.size()) return nullptr;
    const auto addCommands = [&](const EngineActionPlayScratch& future) noexcept {
        if (future.queueSuccessorVoiceStartCount > future.queueSuccessorVoiceStarts.size()) return false;
        for (std::uint32_t voice = 0; voice < future.queueSuccessorVoiceStartCount; ++voice) {
            const auto& start = future.queueSuccessorVoiceStarts[voice];
            if (!start.prepared || !ValidatePreparedTimelineVoiceStartRoutingV1(*this, start) ||
                start.commandCount > actionPlayCommandScratch.size() - commandsCount) return false;
            commandsCount += start.commandCount;
        }
        if (future.queueSourceCommandCount > actionPlayCommandScratch.size() - commandsCount) return false;
        commandsCount += future.queueSourceCommandCount;
        return true;
    };
    if (!addCommands(*child)) return nullptr;
    for (std::uint32_t index = 0; index < child->queueFutureAttemptCount; ++index) {
        const auto* future = FindFrontierAttempt(*this, child->storage.queueFutureAttempts[index]);
        if (future == nullptr || !future->queueFutureExecution ||
            FindFrontierAttempt(*this, future->queueFutureParent) != child || !addCommands(*future)) return nullptr;
    }
    return commandsCount == child->pendingVariableReplacementCommandCount ? child : nullptr;
}

bool Engine::MatchesPendingVariableReplacementBatch(const EngineActionPlayScratch& child,
    const EngineActionPlayScratch& producer, const EngineImmediateEntryAttempt& attempt) noexcept {
    if (!MatchesPendingVariableReplacementProducer(child, producer, attempt)) return false;
    if (attempt.privateVcProducerCount == 0) {
        if (child.pendingVariableReplacementCommandCount == 0)
            return child.voiceStartCount == 0 && !child.directCommandsReserved && !preparedVoiceCommandBatchProof.Valid();
        return child.directCommandsReserved && commands.PreparedBatchMatches(preparedVoiceCommandBatchProof,
            &child.directCommandReservation, child.pendingVariableReplacementCommandCount);
    }
    if (child.directCommandsReserved || !MatchesRegisteredPendingVariableCohortReprepare(producer, attempt))
        return false;
    const auto* head = FindFrontierAttempt(*this, attempt.privateVcProducerHead);
    if (head == nullptr || head->row == nullptr) return false;
    const auto& root = acceptedPendingVariableGroups[head->row->identity.slot].reprepare_;
    if (root.replacementCommandCount == 0 ? root.replacementCommandsReserved || preparedVoiceCommandBatchProof.Valid()
        : !root.replacementCommandsReserved || !commands.PreparedBatchMatches(preparedVoiceCommandBatchProof,
            &root.replacementCommandReservation, root.replacementCommandCount)) return false;
    auto token = attempt.privateVcProducerHead;
    std::uint32_t count = 0;
    bool found = false;
    for (std::uint32_t index = 0; index < attempt.privateVcProducerCount; ++index) {
        const auto* member = FindFrontierAttempt(*this, token);
        if (member == nullptr || !MatchesRegisteredPendingVariableCohortReprepare(*member, attempt)) return false;
        const auto& group = acceptedPendingVariableGroups[member->row->identity.slot];
        const auto* prepared = FindFrontierAttempt(*this, group.reprepare_.replacementChildren);
        if (prepared != nullptr) {
            if (!MatchesPendingVariableReplacementProducer(*prepared, *member, attempt) ||
                prepared->pendingVariableReplacementCut != group.cut || prepared->directCommandsReserved ||
                prepared->pendingVariableReplacementCommandCount > root.replacementCommandCount - count) return false;
            count += prepared->pendingVariableReplacementCommandCount;
            found |= prepared == &child && member == &producer;
        } else if (group.reprepare_.replacementChildren.Valid() || member->row->pendingCancellationIntent == 0) return false;
        token = group.reprepare_.cohortNext;
    }
    return !token.Valid() && found && count == root.replacementCommandCount;
}

bool Engine::MatchesPendingVariableReplacementLane(const EngineActionPlayScratch& child,
    const EngineActionPlayScratch& producer, const EngineImmediateEntryAttempt& attempt) noexcept {
    if (!MatchesPendingVariableReplacementProducer(child, producer, attempt) || !attempt.lane.Valid() ||
        child.pendingVariableReplacementLane.slot != attempt.lane.slot ||
        child.pendingVariableReplacementLane.generation != attempt.lane.generation) return false;
    if (attempt.privateVcProducerCount == 0)
        return child.pendingVariableReplacementPlacedEventCount == child.pendingVariableReplacementDemand.events;
    if (!MatchesRegisteredPendingVariableCohortReprepare(producer, attempt)) return false;
    const auto* head = FindFrontierAttempt(*this, attempt.privateVcProducerHead);
    const auto& root = acceptedPendingVariableGroups[head->row->identity.slot].reprepare_;
    if (root.replacementLane.slot != attempt.lane.slot || root.replacementLane.generation != attempt.lane.generation ||
        root.replacementDemand.events == 0 || root.replacementDemand.events > pendingImmediateLaneEventsScratch.size() ||
        child.pendingVariableReplacementPlacedEventCount != root.replacementDemand.events) return false;
    ImmediateLaneDemand total{};
    auto token = attempt.privateVcProducerHead;
    for (std::uint32_t index = 0; index < attempt.privateVcProducerCount; ++index) {
        const auto* member = FindFrontierAttempt(*this, token);
        if (member == nullptr || !MatchesRegisteredPendingVariableCohortReprepare(*member, attempt)) return false;
        const auto& group = acceptedPendingVariableGroups[member->row->identity.slot];
        const auto* candidate = FindFrontierAttempt(*this, group.reprepare_.replacementChildren);
        if (candidate != nullptr) {
            const auto& demand = candidate->pendingVariableReplacementDemand;
            if (!MatchesPendingVariableReplacementProducer(*candidate, *member, attempt) ||
                candidate->pendingVariableReplacementLane.slot != attempt.lane.slot ||
                candidate->pendingVariableReplacementLane.generation != attempt.lane.generation ||
                candidate->pendingVariableReplacementPlacedEventCount != root.replacementDemand.events ||
                demand.events > root.replacementDemand.events - total.events ||
                demand.groups > root.replacementDemand.groups - total.groups ||
                demand.members > root.replacementDemand.members - total.members ||
                demand.buckets > root.replacementDemand.buckets - total.buckets) return false;
            total.events += demand.events;
            total.groups += demand.groups;
            total.members += demand.members;
            total.buckets += demand.buckets;
        } else if (group.reprepare_.replacementChildren.Valid() || member->row->pendingCancellationIntent == 0) return false;
        token = group.reprepare_.cohortNext;
    }
    return !token.Valid() && total.events == root.replacementDemand.events && total.groups == root.replacementDemand.groups &&
        total.members == root.replacementDemand.members && total.buckets == root.replacementDemand.buckets;
}

bool Engine::PrepareRegisteredPendingVariableCohortCommandBatch(EngineImmediateEntryAttempt& attempt) noexcept {
    if (pendingVariableGroupReplacementActive || preparedVoiceCommandBatchProof.Valid() || attempt.lane.Valid() ||
        attempt.producerAbortPending) return false;
    auto* head = FindFrontierAttempt(*this, attempt.privateVcProducerHead);
    if (head == nullptr || !MatchesRegisteredPendingVariableCohortReprepare(*head, attempt)) return false;
    auto& root = acceptedPendingVariableGroups[head->row->identity.slot].reprepare_;
    if (root.replacementCommandsReserved || root.replacementCommandCount != 0) return false;
    auto token = attempt.privateVcProducerHead;
    std::uint32_t count = 0;
    for (std::uint32_t index = 0; index < attempt.privateVcProducerCount; ++index) {
        auto* producer = FindFrontierAttempt(*this, token);
        if (producer == nullptr || !MatchesRegisteredPendingVariableCohortReprepare(*producer, attempt)) return false;
        const auto& group = acceptedPendingVariableGroups[producer->row->identity.slot];
        if (!group.ReprepareReady()) return false;
        if (producer->row->pendingCancellationIntent != 0) {
            if (group.reprepare_.replacementChildren.Valid()) return false;
        } else {
            const auto* child = OriginalStagedPendingVariableCohortChildren(*producer, attempt);
            if (child == nullptr) return false;
            for (std::uint32_t leaf = 0; leaf < child->voiceStartCount; ++leaf) {
                const auto& start = child->voiceStarts[leaf];
                if (start.commandCount == 0 || start.commandCount > start.commands.size() ||
                    start.commandCount > actionPlayCommandScratch.size() - count) return false;
                const auto& source = pendingVariableLeafSources[start.arm.slot];
                const auto& header = start.commands[0];
                // Reject a foreign header before it can overwrite the native Source body.
                if (header.opcode != kOpcodePlay ||
                    !SameOriginalSingleArm(OriginalSourceSubmissionRegistry::TokenOf(header), start.arm) ||
                    header.payload.play.batch.batchCommandCount != start.commandCount ||
                    !originalSourceSubmissions.IsOriginalSourceLifetimePinFor(source.source, start.arm) ||
                    !voices.IsOriginalSourceBodyLifetimePinFor(source.body, start.arm,
                        header.payload.play.sourceIdentity)) return false;
                std::copy_n(start.commands.begin(), start.commandCount, actionPlayCommandScratch.begin() + count);
                count += start.commandCount;
            }
            if (!AppendPreparedQueueFutureCommands(*this, *child, count)) return false;
        }
        token = group.reprepare_.cohortNext;
    }
    if (token.Valid()) return false;
    if (count == 0) return true;
    if (!AdmitCommandBatch(*this, count) ||
        !commands.ReserveBatch(count, &root.replacementCommandReservation)) return false;
    root.replacementCommandsReserved = true;
    root.replacementCommandCount = count;
    if (!PrepareVoiceCommandBatch(*this, &root.replacementCommandReservation,
            {actionPlayCommandScratch.data(), count})) {
        commands.CancelReservedBatch(&root.replacementCommandReservation);
        preparedVoiceCommandBatchProof.Release();
        root.replacementCommandsReserved = false;
        root.replacementCommandCount = 0;
        return false;
    }
    const auto refuse = [&]() noexcept {
        (void)CancelRegisteredPendingVariableCohortCommandBatch(attempt);
        return false;
    };
    token = attempt.privateVcProducerHead;
    for (std::uint32_t index = 0; index < attempt.privateVcProducerCount; ++index) {
        auto& producer = *FindFrontierAttempt(*this, token);
        const auto& group = acceptedPendingVariableGroups[producer.row->identity.slot];
        auto* child = FindFrontierAttempt(*this, group.reprepare_.replacementChildren);
        if (child != nullptr) {
            if (!MatchesPendingVariableReplacementBatch(*child, producer, attempt) ||
                !PreparePendingReplacementQueueCurrentFactoryOutputs(*this, *child, producer, attempt)) return refuse();
            for (std::uint32_t leaf = 0; leaf < child->voiceStartCount; ++leaf) {
                const auto& start = child->voiceStarts[leaf];
                const auto& owner = child->voiceStarts.Owners()[leaf];
                const auto& source = pendingVariableLeafSources[start.arm.slot];
                if (!originalSourceSubmissions.MatchesPreparedInitialGroupSourcePair(source.source, source.body,
                        owner.armCommitProof, owner.voiceCommitProof, start.voicePreparation,
                        preparedVoiceCommandBatchProof, start.arm, source.sourceIdentity)) return refuse();
            }
        }
        token = group.reprepare_.cohortNext;
    }
    return !token.Valid() ? true : refuse();
}

bool Engine::CancelRegisteredPendingVariableCohortCommandBatch(const EngineImmediateEntryAttempt& attempt) noexcept {
    auto* head = FindFrontierAttempt(*this, attempt.privateVcProducerHead);
    if (head == nullptr || !MatchesRegisteredPendingVariableCohortReprepare(*head, attempt)) return false;
    auto& root = acceptedPendingVariableGroups[head->row->identity.slot].reprepare_;
    if (!root.replacementCommandsReserved) return root.replacementCommandCount == 0;
    if (!commands.PreparedBatchMatches(preparedVoiceCommandBatchProof,
            &root.replacementCommandReservation, root.replacementCommandCount)) return false;
    auto token = attempt.privateVcProducerHead;
    for (std::uint32_t index = 0; index < attempt.privateVcProducerCount; ++index) {
        auto* producer = FindFrontierAttempt(*this, token);
        if (producer == nullptr || !MatchesRegisteredPendingVariableCohortReprepare(*producer, attempt)) return false;
        const auto& group = acceptedPendingVariableGroups[producer->row->identity.slot];
        auto* child = FindFrontierAttempt(*this, group.reprepare_.replacementChildren);
        if (child != nullptr) {
            if (!MatchesPendingVariableReplacementProducer(*child, *producer, attempt)) return false;
            ReleasePreparedTimelineVoiceProofs(*child);
        } else if (group.reprepare_.replacementChildren.Valid()) return false;
        token = group.reprepare_.cohortNext;
    }
    if (token.Valid() || !commands.CancelReservedBatchExact(&root.replacementCommandReservation)) return false;
    preparedVoiceCommandBatchProof.Release();
    root.replacementCommandsReserved = false;
    root.replacementCommandCount = 0;
    return true;
}

bool Engine::CanClosePendingVariableCohortGroup(const OriginalPendingVariableGroupHolder& group) noexcept {
    const auto& abort = group.boundAbort;
    if (abort.captured) {
        if (abort.attempt == nullptr || !abort.attempt->producerAbortClosing ||
            abort.attemptGeneration != abort.attempt->generation || abort.storage == nullptr ||
            abort.storageGeneration != abort.storage->generation || abort.queueCount > abort.queues.size()) return false;
        for (std::uint32_t index = 0; index < abort.queueCount; ++index) {
            const auto& queue = abort.queues[index];
            if (!queue.readersReturned || !queue.recordReturned || !queue.controlReturned ||
                !queue.physicalReturned || !queue.decisionsReturned || !queue.factoriesReturned) return false;
        }
    }
    const auto& issued = group.reprepare_;
    if (issued.replacementCommandsReserved || issued.replacementCommandCount != 0 ||
        issued.replacementLane.Valid() || issued.replacementDemand.events != 0) return false;
    if (issued.cohortHead == nullptr) return true;
    const auto& head = *issued.cohortHead;
    if (&group == &head) {
        for (const auto& other : acceptedPendingVariableGroups)
            if (&other != &group && other.engine == this && other.reprepare_.engine == this &&
                other.reprepare_.cohortHead == &group) return false;
    }
    return head.engine == this && head.reprepare_.cohortHead == &head &&
        head.reprepare_.cohortPhase == OriginalPendingVariableGroupHolder::InitialReprepare::CohortPhase::Closing &&
        !head.reprepare_.replacementCommandsReserved && head.reprepare_.replacementCommandCount == 0 &&
        !head.reprepare_.replacementLane.Valid() && head.reprepare_.replacementDemand.events == 0;
}

bool Engine::CapturePendingVariableReplacementQueueOwner(const EngineActionPlayScratch& child,
    const EnginePlayableServiceRow& service, FrontierOwnerIdentity* out) noexcept {
    const auto* outer = ResolvePlayableService(child.pendingVariableReplacementService);
    const auto& topology = child.pendingVariableReplacementTopology;
    if (out == nullptr || outer == nullptr || &service.Invocation() != &outer->Invocation() ||
        !topology.sealed || topology.nodeCount > topology.nodes.size()) return false;
    const auto invocation = playableInstances.Classify(outer->rootInstance);
    if (!invocation.live) return false;
    const auto end = topology.nodes.begin() + topology.nodeCount;
    const auto owner = std::find_if(topology.nodes.begin(), end,
        [&](const auto& node) { return node.handle == service.ownerInstance; });
    if (owner == end || owner->epoch != service.ownerEpoch || owner->kind != PlayableKind::Container ||
        !playableInstances.IsOriginalLifetimeCurrent(owner->original) ||
        std::count_if(topology.nodes.begin(), end,
            [&](const auto& node) { return node.handle == service.ownerInstance; }) != 1) return false;
    std::uint64_t parentEpoch = 0;
    if (owner->parent == outer->ownerInstance) {
        const auto parent = playableInstances.Classify(outer->ownerInstance);
        if (!parent.live || parent.scheduleEpoch != outer->ownerEpoch) return false;
        parentEpoch = outer->ownerEpoch;
    } else {
        const auto ancestor = std::find_if(topology.nodes.begin(), end,
            [&](const auto& node) { return node.handle == owner->parent; });
        if (ancestor == end || !playableInstances.IsOriginalLifetimeCurrent(ancestor->original) ||
            std::count_if(topology.nodes.begin(), end,
                [&](const auto& node) { return node.handle == owner->parent; }) != 1) return false;
        parentEpoch = ancestor->epoch;
    }
    const FrontierOwnerIdentity identity{service.ownerInstance, service.ownerEpoch, owner->parent, parentEpoch,
        outer->rootInstance, invocation.scheduleEpoch, service.identity.slot, service.identity.generation};
    if (!identity.Valid()) return false;
    *out = identity;
    return true;
}

bool Engine::PreparePendingVariableReplacementQueueLaneGroups(EngineActionPlayScratch& child,
    EngineActionPlayScratch& producer, EngineImmediateEntryAttempt& attempt) noexcept {
    if (!MatchesPendingVariableReplacementProducer(child, producer, attempt) ||
        !child.prepared || child.storage.phase != EngineFrontierAttemptPhase::PendingVariableChildren ||
        child.pendingVariableReplacementQueueLaneCount != 0 || attempt.lane.Valid() ||
        child.frontierQueueCount > child.storage.frontierQueues.size() ||
        child.frontierQueueCount > child.pendingVariableReplacementQueueLanes.size()) return false;
    for (std::uint32_t index = 0; index < child.frontierQueueCount; ++index) {
        auto& queue = child.storage.frontierQueues[index];
        if (!MatchesPendingVariableReplacementQueueIssuer(child, queue, attempt.root, attempt.generation)) return false;
        auto* holder = ResolvePlayableService(queue.service);
        if (holder == nullptr || &holder->Invocation() != &producer.row->Invocation() ||
            holder->PendingImmediateCohortRoot() != attempt.root || holder->queueTimingFinalized) return false;
        if (!holder->queueTimingPending || IsInitialQueueTimingOnlyCurrent(*holder)) continue;
        const bool continuation = holder->queueFirstContinuationLane;
        const bool natural = holder->QueueFiling().queueSourceControlArmCount == 1u;
        const auto groupCount = continuation && natural ? 3u : 2u;
        if (holder->QueuePayload().queueUnplacedGroupCount != groupCount ||
            (natural ? !holder->QueueFiling().queueTransition.Valid() || holder->QueueFiling().queueTransitionGroupArmCount != 2u :
                holder->QueueFiling().queueSourceControlArmCount != 0u || !continuation) ||
            holder->queueInitialCohortEntryFrame != child.pendingVariableReplacementAnchorFrame ||
            holder->QueuePayload().queueUnplacedGroupFrames[0] < child.pendingVariableReplacementAnchorFrame ||
            holder->QueuePayload().queueUnplacedGroupFrames[1] <= holder->QueuePayload().queueUnplacedGroupFrames[0]) return false;
        std::uint32_t futureMatches = 0;
        for (std::uint32_t futureIndex = 0; futureIndex < child.queueFutureAttemptCount; ++futureIndex) {
            auto* future = FindFrontierAttempt(*this, child.storage.queueFutureAttempts[futureIndex]);
            if (future == nullptr || futureIndex >= child.storage.queueFutureOwners.size()) return false;
            if (future->continuationService.token != holder->identity) continue;
            const auto& owner = child.storage.queueFutureOwners[futureIndex];
            if (owner.engine != this || owner.committed || owner.child.slot != child.storage.queueFutureAttempts[futureIndex].slot ||
                owner.child.generation != future->storage.generation ||
                owner.parent.slot != actionPlayScratch.IndexOf(child) ||
                owner.parent.generation != child.storage.generation ||
                future->queueFutureParent.slot != owner.parent.slot || future->queueFutureParent.generation != owner.parent.generation ||
                future->continuationService.owner != holder->ownerInstance ||
                future->continuationService.epoch != holder->ownerEpoch ||
                future->continuationService.invocationGeneration != holder->invocationGeneration ||
                future->continuationPartition.slot != holder->partition.slot ||
                future->continuationPartition.generation != holder->partition.generation ||
                future->queueFuturePreparedQueue != &queue.prepared || !future->prepared ||
                future->storage.phase != EngineFrontierAttemptPhase::Preparing) return false;
            ++futureMatches;
        }
        if (futureMatches != 1) return false;
        const auto offset = child.pendingVariableReplacementControlCount + 1u +
            4u * child.pendingVariableReplacementQueueLaneCount;
        if (offset + groupCount + 1u > child.pendingVariableReplacementGroups.size()) return false;
        auto& owned = child.pendingVariableReplacementQueueLanes[child.pendingVariableReplacementQueueLaneCount];
        owned.queueIndex = index;
        owned.groupOffset = static_cast<std::uint32_t>(offset);
        owned.groupCount = groupCount + 1u;
        owned.continuation = continuation;
        owned.natural = natural;
        auto* continuationRecord = continuation ? AcquireQueueContinuationRecord(*this, attempt, *holder) : nullptr;
        auto* futureRecord = continuation ? nullptr : AcquireQueueFutureRecord(*this, attempt, *holder);
        if (continuation ? continuationRecord == nullptr : futureRecord == nullptr) { owned = {}; return false; }
        owned.recordIndex = continuation ? static_cast<std::uint32_t>(continuationRecord - queueContinuationRecords.data())
            : queueFutureRecords.IndexOf(futureRecord);
        owned.recordGeneration = continuation ? continuationRecord->generation : futureRecord->generation;
        ++child.pendingVariableReplacementQueueLaneCount;
        auto& reservation = continuation ? continuationRecord->coordinatorReservation : futureRecord->coordinatorReservation;
        auto& armGroup = continuation ? continuationRecord->coordinatorArmGroup : futureRecord->coordinatorArmGroup;
        auto& prepared = continuation ? continuationRecord->coordinatorArmGroupPrepared : futureRecord->coordinatorArmGroupPrepared;
        auto& primary = continuation ? continuationRecord->primaryGroup : futureRecord->primaryGroup;
        DecisionReserveRequest request{};
        request.world = holder->Invocation().worldGeneration;
        request.transport = timelinePool.Epoch();
        request.expectedContinuationGeneration = attempt.generation;
        request.sliceCount = 1;
        if (!PrepareOriginalQueueDecisionReservation(request, &reservation) ||
            !armGroups.Prepare(reservation.Token(), nullptr, 0, &armGroup)) return false;
        prepared = true;
        ScheduleGroupSliceInput input{};
        input.executeFrame = holder->QueuePayload().queueUnplacedGroupFrames[continuation ? 1u : 0u];
        input.decision = reservation.Token();
        input.immediateEntry = {&attempt.gate, attempt.generation};
        if (!ReserveOriginalQueueLaneGroup(attempt.root, child.pendingVariableReplacementAnchorFrame,
                input, timelineArms, &child.pendingVariableReplacementGroups[offset])) return false;
        primary = child.pendingVariableReplacementGroups[offset];
        for (std::uint32_t slice = 0; slice < groupCount; ++slice) {
            const bool initial = continuation && slice == 0;
            input = {};
            input.executeFrame = holder->QueuePayload().queueUnplacedGroupFrames[slice];
            input.decision = initial ? holder->initialQueueEntryDecision
                : continuation ? holder->QueueFiling().queueDecision : holder->initialQueueEntryDecision;
            input.sliceIndex = static_cast<std::uint16_t>(initial ? 0u : continuation ? slice - 1u : slice);
            input.members = initial ? holder->QueuePayload().queueInitialCurrentDelayedArms.data() : holder->QueueFiling().queueTransitionGroupArms.data();
            const auto members = initial ? holder->QueuePayload().queueInitialCurrentDelayedCount : holder->QueueFiling().queueTransitionGroupArmCount;
            if (members > UINT16_MAX || holder->QueueFiling().queueSourceControlArmCount > UINT16_MAX) return false;
            input.memberCount = static_cast<std::uint16_t>(members);
            input.sourceControlCount = initial ? 0u : static_cast<std::uint16_t>(holder->QueueFiling().queueSourceControlArmCount);
            input.immediateEntry = {&attempt.gate, attempt.generation};
            auto& native = child.pendingVariableReplacementGroups[offset + slice + 1u];
            if (!ReserveOriginalQueueLaneGroup(attempt.root, child.pendingVariableReplacementAnchorFrame,
                    input, timelineArms, &native)) return false;
            if (continuation) {
                (initial ? continuationRecord->prerequisiteMember : slice == 1u ?
                    continuationRecord->conditionalMember : continuationRecord->targetMember) = native;
                if (initial && !timelinePool.AcquireScheduleGroupReader(native,
                        &continuationRecord->prerequisiteMemberPin)) return false;
            } else (slice == 0 ? futureRecord->sourceMember : futureRecord->targetMember) = native;
        }
    }
    return true;
}

bool Engine::ReturnPendingVariableReplacementQueueLaneReaders(EngineActionPlayScratch& child,
    EngineImmediateEntryAttempt& attempt) noexcept {
    if (child.pendingVariableReplacementQueueLaneCount > child.pendingVariableReplacementQueueLanes.size()) return false;
    for (std::uint32_t index = 0; index < child.pendingVariableReplacementQueueLaneCount; ++index) {
        const auto& owned = child.pendingVariableReplacementQueueLanes[index];
        if (owned.queueIndex >= child.frontierQueueCount || owned.groupCount < 3u || owned.groupCount > 4u ||
            owned.groupOffset + owned.groupCount > child.pendingVariableReplacementGroups.size())
            return false;
        const auto service = child.storage.frontierQueues[owned.queueIndex].service;
        const auto release = [&](auto& record) noexcept {
            return record.occupied && record.generation == owned.recordGeneration && record.root == attempt.root &&
                record.attemptGeneration == attempt.generation && record.service == service.token &&
                record.ownerInstance == service.owner && record.ownerEpoch == service.epoch &&
                (!record.coordinator.Valid() || (decisions.IsOpen(record.coordinator) &&
                    decisions.ResolveFrontierActivation(record.coordinator) == nullptr)) &&
                (!record.coordinatorReservation.Valid() ||
                 decisions.ResolveFrontierActivation(record.coordinatorReservation.Token()) == nullptr) &&
                (!record.prerequisiteMemberPin.Valid() || record.prerequisiteMemberPin.Release(0));
        };
        if (owned.continuation ? owned.recordIndex >= queueContinuationRecords.size() || !release(queueContinuationRecords[owned.recordIndex])
            : owned.recordIndex >= queueFutureRecords.size() || !release(queueFutureRecords[owned.recordIndex])) return false;
        if (!owned.continuation) {
            auto& record = queueFutureRecords[owned.recordIndex];
            if (record.parentPin.Valid() && !record.parentPin.Release()) return false;
        }
    }
    return true;
}

bool Engine::CancelPendingVariableReplacementQueueLaneRecords(EngineActionPlayScratch& child,
    EngineImmediateEntryAttempt& attempt) noexcept {
    if (!ReturnPendingVariableReplacementQueueLaneReaders(child, attempt)) return false;
    while (child.pendingVariableReplacementQueueLaneCount != 0) {
        auto& owned = child.pendingVariableReplacementQueueLanes[child.pendingVariableReplacementQueueLaneCount - 1u];
        for (std::uint32_t native = 0; native < owned.groupCount; ++native) {
            const auto& identity = child.pendingVariableReplacementGroups[owned.groupOffset + native];
            SchedulePageGroupView live{};
            if (identity.Valid() && (timelinePool.ResolveScheduleGroupSliceProducer(identity, &live) ||
                    identity.committedRow >= originalQueueGroupHolders.size() || originalQueueGroupHolders[identity.committedRow].Valid()))
                return false;
        }
        const auto cancel = [&](auto& records, std::uint32_t& head, std::uint32_t& count) noexcept {
            auto& record = records[owned.recordIndex];
            if (record.sourceTransitionBinding.Valid()) return false;
            auto* link = &head;
            std::uint32_t traversed = 0;
            while (*link != owned.recordIndex && *link != UINT32_MAX && traversed++ < count) {
                if (*link >= records.size() || !records[*link].occupied || records[*link].root != attempt.root ||
                    records[*link].attemptGeneration != attempt.generation) return false;
                link = &records[*link].next;
            }
            if (*link != owned.recordIndex || count == 0) return false;
            if (record.coordinatorArmGroupPrepared) {
                if (!armGroups.CancelPrepared(record.coordinatorArmGroup)) return false;
                record.coordinatorArmGroupPrepared = false;
                record.coordinatorArmGroup = {};
            }
            if (record.coordinatorReservation.Valid() && !decisions.CancelPreparedReservation(&record.coordinatorReservation))
                return false;
            if (record.coordinator.Valid()) {
                if (owned.activationPrepared || owned.coordinatorCommitted ||
                    std::any_of(owned.groupBound.begin(), owned.groupBound.end(), [](bool bound) { return bound; }) ||
                    std::any_of(owned.decisionBound.begin(), owned.decisionBound.end(), [](bool bound) { return bound; })) return false;
                if (record.coordinatorArmGroup.Valid()) {
                    if (!armGroups.CancelBeforePublication(record.coordinatorArmGroup)) return false;
                    record.coordinatorArmGroup = {};
                }
                auto* baseline = ResolveOriginalSingleDecisionBaseline(this, decisions, record.coordinator);
                if (baseline == nullptr || (decisions.IsOpen(record.coordinator) && !decisions.Cancel(record.coordinator)) ||
                    !decisions.ReclaimCancelled(record.coordinator, baseline)) return false;
                record.coordinator = {};
            }
            *link = record.next;
            --count;
            record.primaryGroup = {};
            record.prerequisiteMember = {};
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
            return true;
        };
        if (owned.continuation ? !cancel(queueContinuationRecords, attempt.queueContinuationHead, attempt.queueContinuationCount)
            : !cancel(queueFutureRecords, attempt.queueFutureHead, attempt.queueFutureCount)) return false;
        if (owned.continuation) {
            auto& record = queueContinuationRecords[owned.recordIndex];
            record.conditionalMember = {};
            record.targetMember = {};
            record.version = {};
            record.failed = false;
            record.abortRetireCommittedCoordinator = false;
        } else {
            auto& record = queueFutureRecords[owned.recordIndex];
            record.sourceMember = {};
            record.targetMember = {};
        }
        for (std::uint32_t native = 0; native < owned.groupCount; ++native)
            child.pendingVariableReplacementGroups[owned.groupOffset + native] = {};
        owned = {};
        --child.pendingVariableReplacementQueueLaneCount;
    }
    return true;
}

bool Engine::PreparePendingVariableGroupLaneEvents(EngineActionPlayScratch& producer,
    EngineImmediateEntryAttempt& attempt, std::uint32_t firstEvent) noexcept {
    const auto* scope = activePendingVariableGroupReplacement_;
    auto* group = OriginalPendingVariableGroupForReprepare(producer, attempt);
    auto* child = group == nullptr ? nullptr : FindFrontierAttempt(*this, group->reprepare_.replacementChildren);
    const bool registered = attempt.privateVcProducerCount != 0;
    if (group == nullptr || child == nullptr || !group->ReprepareReady() || attempt.lane.Valid() ||
        (registered ? !MatchesFinishedPendingVariableCohortSides(*child, producer, attempt) :
        (!pendingVariableGroupReplacementActive || scope == nullptr ||
        scope->group_ != group || scope->producer_ != &producer || scope->attempt_ != &attempt ||
        scope->producerGeneration_ != producer.storage.generation || scope->attemptGeneration_ != attempt.generation ||
        scope->cut_ != group->cut))) return false;
    if (child->storage.phase != EngineFrontierAttemptPhase::PendingVariableChildren ||
        !child->prepared || child->row != producer.row || child->pendingVariableReplacementCut != group->cut ||
        !MatchesPendingVariableReplacementProducer(*child, producer, attempt) ||
        child->pendingVariableReplacementLane.Valid() || child->pendingVariableReplacementCoordinator.Valid() ||
        child->pendingVariableReplacementLeafCount != child->voiceStartCount ||
        child->voiceStartCount > child->pendingVariableReplacementLeaves.size()) return false;
    const auto& row = *producer.row;
    const std::array<DecisionToken, 2> sides{row.variableControlDiscreteDecision, row.variableControlContinuousDecision};
    const auto anchor = child->pendingVariableReplacementAnchorFrame;
    const auto nextSides = registered ? sides : scope->next_;
    std::array<std::uint16_t, EngineActionPlayScratch::kPendingVariableReplacementControlCapacity> counts{};
    std::array<std::array<TimelineArmToken, kMaxKnownScheduleLeaves>, 2> arms{};
    std::array<TimelineTransactionProgramRef, EngineActionPlayScratch::kPendingVariableReplacementControlCapacity> controls{};
    if (child->pendingVariableReplacementControlCount < 2u ||
        child->pendingVariableReplacementControlCount > counts.size() ||
        child->pendingVariableReplacementControlCount > child->pendingVariableReplacementControls.size() ||
        child->pendingVariableReplacementControlCount >= child->pendingVariableReplacementGroups.size()) return false;
    for (std::uint32_t index = 0; index < child->voiceStartCount; ++index) {
        const auto& mirror = child->pendingVariableReplacementLeaves[index];
        const auto side = mirror.side == VariableControlSide::Discrete ? 0u : 1u;
        const auto controlIndex = mirror.controlIndex;
        if ((!registered && (!scope->sides_[side] || !(*scope->held_)[side].Valid() ||
            !(*scope->proofs_)[side].Valid() || !SameCanonicalDecision((*scope->proofs_)[side].Token(), nextSides[side]))) ||
            !MatchesPendingVariableReplacementControl(*child, *group, controlIndex) ||
            !MatchesPendingVariableReplacementMemberStorage(*child, index) ||
            child->pendingVariableReplacementAnchorFrame != anchor || mirror.nativeMemberOrdinal != counts[controlIndex] ||
            !SameCanonicalDecision(child->voiceStarts[index].armPreparation.parentGroup.decision,
                child->pendingVariableReplacementControls[controlIndex].decision) ||
            child->voiceStarts[index].armPreparation.memberIndex != counts[controlIndex]) return false;
        if (controlIndex < 2u) arms[controlIndex][counts[controlIndex]] = child->voiceStarts[index].arm;
        ++counts[controlIndex];
    }
    std::uint32_t sideCount = 0;
    for (std::uint32_t index = 0; index < child->pendingVariableReplacementControlCount; ++index) {
        auto& control = child->pendingVariableReplacementControls[index];
        if (!control.decision.Valid()) {
            if (index >= 2u || counts[index] != 0) return false;
            continue;
        }
        if (!MatchesPendingVariableReplacementControl(*child, *group, index) ||
            !decisions.CaptureFrontierControlProgram(control.decision, &controls[index]) ||
            controls[index].program == nullptr || controls[index].programGeneration != producer.storage.generation)
            return false;
        if (index >= 2u) {
            SchedulePageGroupView native{};
            ArmGroupSnapshot held{};
            if (!SameCanonicalDecision(child->pendingVariableReplacementGroups[index + 1u].decision, control.decision) ||
                !timelinePool.ResolveScheduleGroupSliceProducer(child->pendingVariableReplacementGroups[index + 1u], &native) ||
                native.memberCount != counts[index] || counts[index] != control.nativeMemberCount ||
                !armGroups.Capture(control.armGroup, &held) ||
                !SameCanonicalDecision(held.parent, control.decision) || held.memberCount != counts[index] ||
                held.ackedCount != 0 || held.tombstonedCount != 0 || held.maxTombstoneSequence != 0) return false;
            for (std::uint32_t leaf = 0; leaf < child->voiceStartCount; ++leaf) {
                const auto& mirror = child->pendingVariableReplacementLeaves[leaf];
                if (mirror.controlIndex != index) continue;
                ArmGroupMemberSnapshot member{};
                if (native.members == nullptr || mirror.nativeMemberOrdinal >= native.memberCount ||
                    !armGroups.CaptureMember(control.armGroup, mirror.nativeMemberOrdinal, &member) ||
                    member.acked || member.tombstoned ||
                    !SameOriginalSingleArm(native.members[mirror.nativeMemberOrdinal], child->voiceStarts[leaf].arm) ||
                    !SameOriginalSingleArm(member.token, child->voiceStarts[leaf].arm)) return false;
            }
        } else control.nativeMemberCount = counts[index];
        ++sideCount;
    }
    const auto refuse = []() noexcept { return false; };
    for (std::uint32_t side = 0; side < nextSides.size(); ++side) {
        if (!nextSides[side].Valid()) continue;
        if (registered) continue;
        const auto* baseline = ResolveOriginalSingleDecisionBaseline(this, decisions, nextSides[side]);
        if (baseline == nullptr || !baseline->Borrow(&child->pendingVariableReplacementSideLifetimes[side]))
            return refuse();
    }
    DecisionReserveRequest coordinatorInput{};
    coordinatorInput.world = row.Invocation().worldGeneration;
    coordinatorInput.transport = timelinePool.Epoch();
    coordinatorInput.expectedContinuationGeneration = producer.storage.generation;
    coordinatorInput.sliceCount = 1;
    if (!PrepareOriginalDecisionReservation(coordinatorInput, &child->pendingVariableReplacementCoordinator))
        return refuse();
    const auto coordinator = child->pendingVariableReplacementCoordinator.Token();
    const auto* coordinatorProgram = decisions.PrepareFrontierControlProgram(coordinator, producer.storage.generation);
    if (coordinatorProgram == nullptr) return refuse();
    auto& groups = child->pendingVariableReplacementGroups;
    ScheduleGroupSliceInput input{};
    input.executeFrame = anchor;
    input.decision = coordinator;
    input.immediateEntry = {&attempt.gate, attempt.generation};
    if (!ReserveOriginalQueueLaneGroup(attempt.root, anchor, input, timelineArms, &groups[0])) return refuse();
    for (std::uint32_t side = 0; side < nextSides.size(); ++side) {
        if (!nextSides[side].Valid()) continue;
        input.decision = nextSides[side];
        input.members = arms[side].data();
        input.memberCount = counts[side];
        if (!ReserveOriginalQueueLaneGroup(attempt.root, anchor, input, timelineArms, &groups[side + 1u]))
            return refuse();
    }
    if (!PreparePendingVariableReplacementQueueLaneGroups(*child, producer, attempt)) return refuse();
    std::uint32_t currentQueues = 0, queueGroups = 0;
    for (std::uint32_t index = 0; index < child->pendingVariableReplacementQueueLaneCount; ++index) {
        const auto& owned = child->pendingVariableReplacementQueueLanes[index];
        currentQueues += owned.continuation;
        queueGroups += owned.groupCount;
    }
    std::uint32_t eventCount = 1u + sideCount + child->voiceStartCount + currentQueues;
    std::uint32_t memberCount = child->voiceStartCount;
    const auto owner = playableInstances.Classify(row.ownerInstance);
    const auto parent = playableInstances.Classify(owner.parent);
    const auto root = playableInstances.Classify(row.rootInstance);
    const FrontierOwnerIdentity identity{row.ownerInstance, row.ownerEpoch,
        owner.parent, owner.parent == 0 ? 0 : parent.scheduleEpoch, row.rootInstance, root.scheduleEpoch,
        row.identity.slot, row.identity.generation};
    auto& descriptor = child->frontierDescriptor;
    descriptor = {};
    descriptor.initialMediaWaitAllowed = producer.frontierDescriptor.initialMediaWaitAllowed;
    descriptor.entry = {coordinator, producer.storage.generation, identity};
    descriptor.primary = groups[0];
    descriptor.worldGeneration = row.Invocation().worldGeneration;
    descriptor.worldSemanticFingerprint = row.root.expectedProgramSemanticFingerprint;
    descriptor.programGeneration = coordinatorProgram->generation;
    descriptor.expectedMemberCount = sideCount + currentQueues;
    auto& events = pendingImmediateLaneEventsScratch;
    if (firstEvent > events.size() || eventCount > events.size() - firstEvent) return refuse();
    std::uint32_t written = 0;
    const auto addEvent = [&](TimelineTransactionProgramRef program, TimelineArmToken arm,
        const ScheduleGroupSliceIdentity& nativeGroup, const FrontierOwnerIdentity& controlOwner,
        const EngineActionPlayScratch::PendingVariableReplacementLeaf* leaf) {
        auto& lane = events[firstEvent + written];
        lane = {};
        lane.relativeFrame = leaf == nullptr ? 0 : leaf->authoredOffset;
        lane.futureGroupedStart = lane.relativeFrame != 0;
        lane.armProgramGeneration = leaf == nullptr ? 0 : leaf->program.programGeneration;
        auto& event = lane.event;
        event.logicCommitSequence = row.ticket;
        event.executionOrdinal = row.Invocation().actionExecutionOrdinal;
        event.eventIndex = written;
        event.transactionOrdinal = written;
        event.subeventPhase = leaf == nullptr ? 10u : 20u;
        event.rowSequence = written + 1u;
        event.armToken = arm;
        event.frontier.kind = lane.futureGroupedStart ? FrontierOperationKind::Dependent : FrontierOperationKind::Entry;
        event.frontier.entry = descriptor.entry;
        event.frontier.owner = controlOwner;
        event.frontier.group = nativeGroup;
        event.frontier.transport = timelinePool.Epoch();
        event.frontier.world = descriptor.worldGeneration;
        event.frontier.operationEventCount = 1;
        event.frontier.entryEventOrdinal = descriptor.expectedEntryEventCount;
        if (!lane.futureGroupedStart) ++descriptor.expectedEntryEventCount;
        event.transactionId = row.ticket;
        event.program = program;
        event.ownerInstanceHandle = leaf == nullptr ? controlOwner.child : leaf->storageReference.leaf;
        event.ownerInstanceScheduleEpoch = leaf == nullptr ? controlOwner.childEpoch : leaf->storageReference.leafEpoch;
        event.frozenTxnValid = true;
        ++written;
    };
    addEvent({coordinatorProgram->generation, coordinatorProgram}, {}, groups[0], identity, nullptr);
    std::array<FrontierOwnerIdentity, EngineActionPlayScratch::kPendingVariableReplacementControlCapacity> identities{};
    for (std::uint32_t index = 0; index < child->pendingVariableReplacementControlCount; ++index) {
        const auto& control = child->pendingVariableReplacementControls[index];
        if (!control.decision.Valid()) continue;
        if (!CapturePendingVariableReplacementControlOwner(*child, index, &identities[index])) return refuse();
        addEvent(controls[index], {}, groups[index + 1u], identities[index], nullptr);
    }
    for (std::uint32_t index = 0; index < child->pendingVariableReplacementQueueLaneCount; ++index) {
        const auto& owned = child->pendingVariableReplacementQueueLanes[index];
        if (!owned.continuation) continue;
        if (owned.recordIndex >= queueContinuationRecords.size()) return refuse();
        const auto& record = queueContinuationRecords[owned.recordIndex];
        const auto* holder = ResolvePlayableService(record.service, record.ownerInstance, record.ownerEpoch);
        FrontierOwnerIdentity queueOwner{};
        const auto* control = decisions.PrepareFrontierControlProgram(record.initialDecision, attempt.generation);
        if (holder == nullptr || control == nullptr || firstEvent + written >= events.size() ||
            !CapturePendingVariableReplacementQueueOwner(*child, *holder, &queueOwner)) return refuse();
        addEvent({control->generation, control}, {}, record.prerequisiteMember, queueOwner, nullptr);
    }
    for (std::uint32_t index = 0; index < child->voiceStartCount; ++index) {
        const auto& leaf = child->pendingVariableReplacementLeaves[index];
        addEvent(leaf.program, child->voiceStarts[index].arm,
            groups[leaf.controlIndex + 1u], identities[leaf.controlIndex], &leaf);
    }
    const auto& event = events[firstEvent].event;
    descriptor.order = {anchor, event.logicCommitSequence, event.executionOrdinal, event.eventIndex,
        event.transactionOrdinal, event.subeventPhase, event.rowSequence};
    for (std::uint32_t queueIndex = 0; queueIndex < child->pendingVariableReplacementQueueLaneCount; ++queueIndex) {
        const auto& owned = child->pendingVariableReplacementQueueLanes[queueIndex];
        auto borrowed = BorrowQueueLaneRecord(*this, owned.continuation, owned.recordIndex);
        if (!borrowed) return refuse();
        auto& record = *borrowed;
        auto* holder = ResolvePlayableService(record.service, record.ownerInstance, record.ownerEpoch);
        if (holder == nullptr || !record.coordinatorReservation.Valid() || record.coordinator.Valid() ||
            record.generation != owned.recordGeneration || record.root != attempt.root ||
            record.attemptGeneration != attempt.generation ||
            (owned.continuation && !record.prerequisiteMemberPin.Valid()) ||
            holder->QueuePayload().queueUnplacedGroupFrames[owned.continuation ? 1u : 0u] <= anchor) return refuse();
        const auto* control = decisions.PrepareFrontierControlProgram(record.coordinatorReservation.Token(), attempt.generation);
        FrontierOwnerIdentity queueOwner{};
        if (control == nullptr || !CapturePendingVariableReplacementQueueOwner(*child, *holder, &queueOwner)) return refuse();
        auto& next = record.descriptor;
        next = {};
        next.entry = {record.coordinatorReservation.Token(), attempt.generation, queueOwner};
        next.primary = record.primaryGroup;
        next.worldGeneration = holder->Invocation().worldGeneration;
        next.worldSemanticFingerprint = holder->root.expectedProgramSemanticFingerprint;
        next.programGeneration = control->generation;
        next.expectedMemberCount = 1;
        next.expectedEntryEventCount = owned.natural ? 2u : 1u;
        next.order = {holder->QueuePayload().queueUnplacedGroupFrames[owned.continuation ? 1u : 0u], row.ticket, row.Invocation().actionExecutionOrdinal,
            0, 0, 10, firstEvent + written + 1u};
        if (!CapturePendingVariableQueueTimingOrdinal(*holder, next.order.executeFrame,
                &next.order.executionOrdinal)) return refuse();
        if (!next.Valid() || firstEvent + written >= events.size()) return refuse();
        auto& controller = events[firstEvent + written++];
        controller = {};
        controller.relativeFrame = next.order.executeFrame - anchor;
        auto& key = controller.event;
        key.logicCommitSequence = row.ticket;
        key.executionOrdinal = next.order.executionOrdinal;
        key.subeventPhase = 10;
        key.rowSequence = next.order.rowSequence;
        key.transactionId = row.ticket;
        key.program = {control->generation, control};
        key.ownerInstanceHandle = queueOwner.child;
        key.ownerInstanceScheduleEpoch = queueOwner.childEpoch;
        key.frozenTxnValid = true;
        key.frontier.kind = FrontierOperationKind::Entry;
        key.frontier.entry = next.entry;
        key.frontier.owner = queueOwner;
        key.frontier.group = next.primary;
        key.frontier.transport = timelinePool.Epoch();
        key.frontier.world = next.worldGeneration;
        key.frontier.entryEventOrdinal = 0;
        key.frontier.operationEventCount = next.expectedEntryEventCount;
        auto* bank = holder->QueueFiling().queueSuccessorProgramBank;
        if (bank == nullptr || !bank->occupied || bank->published || bank->programCount > bank->schedules.size()) return refuse();
        std::uint32_t starts = 0, targetEvents = 0, sourceEvents = 0;
        for (std::uint32_t programIndex = 0; programIndex < bank->programCount; ++programIndex) {
            const auto& schedule = bank->schedules[programIndex];
            const auto* program = schedule.runtimeProgram.program;
            if ((schedule.eventCount != 1 && schedule.eventCount != 2) || schedule.events == nullptr ||
                program == nullptr || program->payloads == nullptr || program->role != TimelineProgramRole::Voice) return refuse();
            for (std::uint32_t eventIndex = 0; eventIndex < schedule.eventCount; ++eventIndex) {
            const auto& frozen = schedule.events[eventIndex];
            if (frozen.frameOffsetFromEntry < 0 || frozen.payload >= program->payloadCount) return refuse();
            const auto* payload = &program->payloads[frozen.payload];
            const bool startEvent = eventIndex == 0 && payload->kind == TimelineEventKind::Start;
            const bool fadeEvent = eventIndex == 1 && payload->kind == TimelineEventKind::Envelope &&
                payload->envelopeDirection == TimelineEnvelopeDirection::FadeIn && holder->QueueFiling().queueTransition.Valid();
            const bool sourceEvent = owned.natural &&
                schedule.runtimeProgram.programGeneration == holder->QueueFiling().queueSourceSchedule.runtimeProgram.programGeneration &&
                schedule.runtimeProgram.program == holder->QueueFiling().queueSourceSchedule.runtimeProgram.program &&
                SameOriginalSingleArm(schedule.armToken, holder->QueueFiling().queueTransitionGroupArms[0]) && schedule.eventCount == 1 &&
                eventIndex == 0 && payload->kind == TimelineEventKind::Envelope &&
                payload->envelopeDirection == TimelineEnvelopeDirection::FadeOut &&
                payload->reserved == kTimelineEventTransientControlArm;
            if ((!startEvent && !fadeEvent && !sourceEvent) || firstEvent + written >= events.size()) return refuse();
            TimelineEventPayload* originalPayload = nullptr;
            for (std::uint32_t payloadIndex = 0; payloadIndex < bank->eventCount; ++payloadIndex)
                if (&bank->payloads[payloadIndex] == payload) originalPayload = &bank->payloads[payloadIndex];
            if (originalPayload == nullptr || (!sourceEvent && originalPayload->reserved != 0 &&
                    originalPayload->reserved != kTimelineEventTransientStartArm)) return refuse();
            if (!sourceEvent && holder->QueueFiling().queueTransition.Valid() && owned.continuation) {
                if (originalPayload->reserved != 0) return refuse();
            } else if (startEvent) originalPayload->reserved = kTimelineEventTransientStartArm;
            const auto offset = static_cast<std::uint64_t>(frozen.frameOffsetFromEntry);
            if (offset > UINT64_MAX - schedule.entryAnchorFrame) return refuse();
            const auto absoluteExecute = schedule.entryAnchorFrame + offset;
            if (absoluteExecute < anchor || absoluteExecute < next.order.executeFrame) return refuse();
            const auto relative = absoluteExecute - anchor;
            auto& lane = events[firstEvent + written++];
            lane = {};
            lane.relativeFrame = relative;
            lane.futureGroupedStart = startEvent;
            lane.armProgramGeneration = schedule.runtimeProgram.programGeneration;
            auto& start = lane.event;
            start.logicCommitSequence = row.ticket;
            start.executionOrdinal = frozen.executionOrdinal;
            start.eventIndex = frozen.eventIndex;
            start.transactionOrdinal = frozen.transactionOrdinal;
            start.subeventPhase = frozen.subeventPhase;
            start.rowSequence = firstEvent + written;
            start.armToken = frozen.armToken;
            start.program = schedule.runtimeProgram;
            start.payload = frozen.payload;
            start.transactionId = schedule.transactionId;
            start.ownerInstanceHandle = schedule.ownerInstance;
            start.ownerInstanceScheduleEpoch = schedule.ownerInstanceScheduleEpoch;
            start.authoredFadeOutCandidate = frozen.authoredFadeOutCandidate;
            start.frozenTxnValid = true;
            start.frontier.kind = FrontierOperationKind::Dependent;
            start.frontier.entry = next.entry;
            start.frontier.owner = queueOwner;
            start.frontier.group = owned.natural && !sourceEvent ? record.targetMember : record.conditionalMember;
            start.frontier.transport = timelinePool.Epoch();
            start.frontier.world = next.worldGeneration;
            start.frontier.entryEventOrdinal = sourceEvent ? 1u : owned.natural ? targetEvents :
                holder->QueueFiling().queueTransition.Valid() ? 1u + targetEvents : targetEvents;
            start.frontier.operationEventCount = sourceEvent ? 2u :
                owned.natural ? schedule.eventCount : 1u;
            sourceEvents += sourceEvent;
            targetEvents += !sourceEvent;
            starts += startEvent;
            }
        }
        if (sourceEvents != (owned.natural ? 1u : 0u) ||
            starts + sourceEvents != holder->QueueFiling().queueTransitionGroupArmCount || starts != 1) return refuse();
        if (holder->QueueFiling().queueTransition.Valid() && !owned.natural) {
            next.expectedEntryEventCount = 1u + targetEvents;
            for (std::uint32_t ordinal = firstEvent; ordinal < firstEvent + written; ++ordinal)
                if (events[ordinal].event.frontier.entry == next.entry)
                    events[ordinal].event.frontier.operationEventCount = next.expectedEntryEventCount;
        }
        eventCount += 1u + targetEvents + sourceEvents;
        memberCount += owned.natural ? 4u : starts;
    }
    child->pendingVariableReplacementDemand = {eventCount,
        1u + sideCount + queueGroups, memberCount, eventCount};
    return written == eventCount && descriptor.Valid();
}

bool Engine::DeclarePendingVariableGroupLane(EngineActionPlayScratch& child,
    EngineImmediateEntryAttempt& attempt, std::uint32_t placedEventCount) noexcept {
    child.pendingVariableReplacementLane = attempt.lane;
    child.pendingVariableReplacementPlacedEventCount = placedEventCount;
    for (std::uint32_t slot = 0; slot <= child.pendingVariableReplacementControlCount; ++slot) {
        const auto& nativeGroup = child.pendingVariableReplacementGroups[slot];
        if (nativeGroup.Valid() &&
            (!timelinePool.BindImmediateLaneGroupOwner(nativeGroup, immediateActionLane,
                attempt.root, attempt.lane.slot, attempt.lane.generation) ||
             !immediateActionLane.DeclareGroup(attempt.lane, {nativeGroup, 0}))) return false;
    }
    for (std::uint32_t index = 0; index < child.voiceStartCount; ++index) {
        const auto& leaf = child.pendingVariableReplacementLeaves[index];
        ImmediateLaneMemberManifest member{};
        if (leaf.controlIndex >= child.pendingVariableReplacementControlCount) return false;
        member.group = child.pendingVariableReplacementGroups[leaf.controlIndex + 1u];
        member.arm = child.voiceStarts[index].arm;
        member.memberIndex = leaf.nativeMemberOrdinal;
        member.future = leaf.authoredOffset != 0;
        member.relativeFrame = leaf.authoredOffset;
        member.programGeneration = leaf.program.programGeneration;
        member.target = leaf.target;
        member.ownerInstance = leaf.storageReference.leaf;
        member.ownerEpoch = leaf.storageReference.leafEpoch;
        if (!immediateActionLane.DeclareMember(attempt.lane, member)) return false;
    }
    for (std::uint32_t index = 0; index < child.pendingVariableReplacementQueueLaneCount; ++index) {
        const auto& owned = child.pendingVariableReplacementQueueLanes[index];
        auto borrowed = BorrowQueueLaneRecord(*this, owned.continuation, owned.recordIndex);
        if (!borrowed) return false;
        const auto& record = *borrowed;
        auto* holder = ResolvePlayableService(record.service, record.ownerInstance, record.ownerEpoch);
        if (holder == nullptr || record.generation != owned.recordGeneration || !record.descriptor.Valid()) return false;
        for (std::uint32_t native = 0; native < owned.groupCount; ++native) {
            const auto& identity = child.pendingVariableReplacementGroups[owned.groupOffset + native];
            const auto executeFrame = native == 0u ? record.descriptor.order.executeFrame :
                holder->QueuePayload().queueUnplacedGroupFrames[native - 1u];
            if (executeFrame < child.pendingVariableReplacementAnchorFrame) return false;
            const auto relative = executeFrame - child.pendingVariableReplacementAnchorFrame;
            if (!timelinePool.BindImmediateLaneGroupOwner(identity, immediateActionLane,
                    attempt.root, attempt.lane.slot, attempt.lane.generation) ||
                !immediateActionLane.DeclareGroup(attempt.lane, {identity, relative})) return false;
        }
        std::uint32_t members = 0;
        for (std::uint32_t eventIndex = 0; eventIndex < placedEventCount; ++eventIndex) {
            const auto& event = pendingImmediateLaneEventsScratch[eventIndex];
            if (event.event.frontier.entry != record.descriptor.entry || !event.event.armToken.Valid()) continue;
            const auto* program = event.event.program.program;
            if (program == nullptr || program->payloads == nullptr ||
                event.event.payload >= program->payloadCount) return false;
            const auto& payload = program->payloads[event.event.payload];
            const bool sourceEvent = owned.natural && payload.kind == TimelineEventKind::Envelope &&
                payload.envelopeDirection == TimelineEnvelopeDirection::FadeOut;
            if (payload.kind == TimelineEventKind::Envelope && !sourceEvent) continue;
            const auto declare = [&](ImmediateLaneMemberKind kind, const ScheduleGroupSliceIdentity& group,
                const ScheduleGroupSliceIdentity& related, std::uint16_t ordinal, std::uint16_t span) noexcept {
                ImmediateLaneMemberManifest member{};
                member.kind = kind;
                member.group = group;
                member.relatedGroup = related;
                member.arm = event.event.armToken;
                member.memberIndex = ordinal;
                member.eventSpanCount = span;
                member.relativeFrame = event.relativeFrame;
                member.programGeneration = event.armProgramGeneration;
                member.target = payload.target;
                member.ownerInstance = event.event.ownerInstanceHandle;
                member.ownerEpoch = event.event.ownerInstanceScheduleEpoch;
                return immediateActionLane.DeclareMember(attempt.lane, member);
            };
            if (owned.natural) {
                if (sourceEvent) {
                    if (event.futureGroupedStart ||
                        !declare(ImmediateLaneMemberKind::CurrentEventSpan, record.conditionalMember, {}, 0u, 1u) ||
                        !declare(ImmediateLaneMemberKind::HistoricalSourceCompletion, record.targetMember,
                            record.conditionalMember, 0u, 1u)) return false;
                } else {
                    if (payload.kind != TimelineEventKind::Start || !event.futureGroupedStart ||
                        !declare(ImmediateLaneMemberKind::FrozenFutureTarget, record.conditionalMember,
                            record.targetMember, 1u, static_cast<std::uint16_t>(program->payloadCount)) ||
                        !declare(ImmediateLaneMemberKind::CurrentEventSpan, record.targetMember, {}, 1u,
                            static_cast<std::uint16_t>(program->payloadCount))) return false;
                }
                ++members;
                continue;
            }
            if (payload.kind != TimelineEventKind::Start || !event.futureGroupedStart) return false;
            ImmediateLaneMemberManifest member{};
            member.group = record.conditionalMember;
            member.arm = event.event.armToken;
            member.memberIndex = static_cast<std::uint16_t>(members++);
            member.future = !holder->QueueFiling().queueTransition.Valid();
            if (holder->QueueFiling().queueTransition.Valid()) {
                member.kind = ImmediateLaneMemberKind::CurrentEventSpan;
                if (program->payloadCount == 0 || program->payloadCount > 2) return false;
                member.eventSpanCount = static_cast<std::uint16_t>(program->payloadCount);
            }
            member.relativeFrame = event.relativeFrame;
            member.programGeneration = event.armProgramGeneration;
            member.target = program->payloads[event.event.payload].target;
            member.ownerInstance = event.event.ownerInstanceHandle;
            member.ownerEpoch = event.event.ownerInstanceScheduleEpoch;
            if (!immediateActionLane.DeclareMember(attempt.lane, member)) return false;
        }
        if (members != holder->QueueFiling().queueTransitionGroupArmCount) return false;
    }
    return true;
}

bool Engine::PrepareRegisteredPendingVariableCohortLane(EngineImmediateEntryAttempt& attempt,
    PrivateImmediateLanePlacementProof* placement) noexcept {
    auto* head = FindFrontierAttempt(*this, attempt.privateVcProducerHead);
    if (head == nullptr || !MatchesRegisteredPendingVariableCohortReprepare(*head, attempt) ||
        pendingVariableGroupReplacementActive || attempt.producerAbortPending || attempt.lane.Valid() ||
        placement == nullptr || placement->Valid()) return false;
    auto& root = acceptedPendingVariableGroups[head->row->identity.slot].reprepare_;
    if ((root.replacementCommandCount == 0
            ? root.replacementCommandsReserved || preparedVoiceCommandBatchProof.Valid()
            : !root.replacementCommandsReserved) ||
        root.replacementLane.Valid() || root.replacementDemand.events != 0)
        return false;
    const auto refuse = [&]() noexcept {
        placement->Release();
        (void)CancelRegisteredPendingVariableCohortLane(attempt);
        return false;
    };
    ImmediateLaneDemand total{};
    std::uint64_t anchor = 0;
    auto token = attempt.privateVcProducerHead;
    for (std::uint32_t index = 0; index < attempt.privateVcProducerCount; ++index) {
        auto* producer = FindFrontierAttempt(*this, token);
        if (producer == nullptr || !MatchesRegisteredPendingVariableCohortReprepare(*producer, attempt)) return refuse();
        const auto& group = acceptedPendingVariableGroups[producer->row->identity.slot];
        auto* child = FindFrontierAttempt(*this, group.reprepare_.replacementChildren);
        if (child != nullptr) {
            if (OriginalStagedPendingVariableCohortChildren(*producer, attempt) != child ||
                !MatchesPendingVariableReplacementBatch(*child, *producer, attempt) ||
                !PreparePendingVariableGroupLaneEvents(*producer, attempt, total.events)) return refuse();
            const auto& demand = child->pendingVariableReplacementDemand;
            const auto childAnchor = child->frontierDescriptor.order.executeFrame;
            if ((total.events != 0 && childAnchor != anchor) || demand.events > UINT32_MAX - total.events ||
                demand.groups > UINT32_MAX - total.groups || demand.members > UINT32_MAX - total.members ||
                demand.buckets > UINT32_MAX - total.buckets) return refuse();
            anchor = childAnchor;
            total.events += demand.events;
            total.groups += demand.groups;
            total.members += demand.members;
            total.buckets += demand.buckets;
        } else if (group.reprepare_.replacementChildren.Valid() || producer->row->pendingCancellationIntent == 0)
            return refuse();
        token = group.reprepare_.cohortNext;
    }
    if (token.Valid() || total.events == 0 || total.events > pendingImmediateLaneEventsScratch.size() ||
        !ReserveOriginalImmediateEntryLane(attempt, total, true)) return refuse();
    root.replacementLane = attempt.lane;
    root.replacementDemand = total;
    token = attempt.privateVcProducerHead;
    for (std::uint32_t index = 0; index < attempt.privateVcProducerCount; ++index) {
        auto& producer = *FindFrontierAttempt(*this, token);
        const auto& group = acceptedPendingVariableGroups[producer.row->identity.slot];
        auto* child = FindFrontierAttempt(*this, group.reprepare_.replacementChildren);
        if (child != nullptr && !DeclarePendingVariableGroupLane(*child, attempt, total.events)) return refuse();
        token = group.reprepare_.cohortNext;
    }
    if (!immediateActionLane.Prepare(attempt.lane, pendingImmediateLaneEventsScratch.data(), total.events) ||
        !immediateActionLane.TryPlaceExactPrivate(attempt.lane, anchor, placement) ||
        !timelinePool.RebaseImmediateLaneGroups(attempt.root, anchor)) return refuse();
    return true;
}

bool Engine::CancelRegisteredPendingVariableCohortLane(EngineImmediateEntryAttempt& attempt) noexcept {
    auto* head = FindFrontierAttempt(*this, attempt.privateVcProducerHead);
    if (head == nullptr || !MatchesRegisteredPendingVariableCohortReprepare(*head, attempt)) return false;
    auto& root = acceptedPendingVariableGroups[head->row->identity.slot].reprepare_;
    auto& census = initialQueueLaneGroupsScratch;
    std::size_t expectedGroups = 0;
    auto token = attempt.privateVcProducerHead;
    for (std::uint32_t index = 0; index < attempt.privateVcProducerCount; ++index) {
        auto* producer = FindFrontierAttempt(*this, token);
        if (producer == nullptr || !MatchesRegisteredPendingVariableCohortReprepare(*producer, attempt)) return false;
        auto& group = acceptedPendingVariableGroups[producer->row->identity.slot];
        auto* child = FindFrontierAttempt(*this, group.reprepare_.replacementChildren);
        if (child != nullptr) {
            if (!MatchesPendingVariableReplacementProducer(*child, *producer, attempt)) return false;
            for (const auto& native : child->pendingVariableReplacementGroups) {
                if (!native.Valid()) continue;
                if (native.committedRow >= originalQueueGroupHolders.size() ||
                    !timelinePool.IsOriginalQueueFutureGroupRegistrationFor(
                        originalQueueGroupHolders[native.committedRow], native, attempt.root)) return false;
                ++expectedGroups;
            }
        } else if (group.reprepare_.replacementChildren.Valid()) return false;
        token = group.reprepare_.cohortNext;
    }
    if (token.Valid()) return false;
    if (expectedGroups == 0 && !root.replacementLane.Valid()) {
        token = attempt.privateVcProducerHead;
        for (std::uint32_t index = 0; index < attempt.privateVcProducerCount; ++index) {
            auto& producer = *FindFrontierAttempt(*this, token);
            auto& group = acceptedPendingVariableGroups[producer.row->identity.slot];
            auto* child = FindFrontierAttempt(*this, group.reprepare_.replacementChildren);
            if (child != nullptr) {
                if (!CancelPendingVariableReplacementQueueLaneRecords(*child, attempt)) return false;
                std::fill(child->pendingVariableReplacementGroups.begin(), child->pendingVariableReplacementGroups.end(),
                    ScheduleGroupSliceIdentity{});
                child->pendingVariableReplacementLane = {};
                child->pendingVariableReplacementPlacedEventCount = 0;
            }
            token = group.reprepare_.cohortNext;
        }
        root.replacementDemand = {};
        return CancelRegisteredPendingVariableCohortCommandBatch(attempt);
    }
    const auto count = timelinePool.CaptureLiveImmediateLaneCohortGroups(attempt.root, census.data(), census.size());
    if (count != expectedGroups || count > census.size()) return false;
    for (std::size_t native = 0; native < count; ++native) {
        std::uint32_t matches = 0;
        token = attempt.privateVcProducerHead;
        for (std::uint32_t index = 0; index < attempt.privateVcProducerCount; ++index) {
            auto& producer = *FindFrontierAttempt(*this, token);
            const auto& group = acceptedPendingVariableGroups[producer.row->identity.slot];
            const auto* child = FindFrontierAttempt(*this, group.reprepare_.replacementChildren);
            if (child != nullptr)
                matches += static_cast<std::uint32_t>(std::count(child->pendingVariableReplacementGroups.begin(),
                    child->pendingVariableReplacementGroups.end(), census[native].identity));
            token = group.reprepare_.cohortNext;
        }
        if (matches != 1) return false;
    }
    if (root.replacementLane.Valid()) {
        if (attempt.lane.slot != root.replacementLane.slot || attempt.lane.generation != root.replacementLane.generation)
            return false;
        // Retry a partial PinGroups rollback; Retire proves all remaining lane pins returned.
        if (immediateActionLane.PrivatePinGroupCount(attempt.lane) != 0)
            (void)immediateActionLane.ReleasePrivatePinGroupOwnership(attempt.lane, timelinePool);
        if (!immediateActionLane.Cancel(attempt.lane) ||
            !RetireOriginalImmediateEntryLane(attempt, mixer.BlocksRendered())) return false;
        attempt.lane = {};
        root.replacementLane = {};
    }
    // Lane publication readers return before unbinding the PendingApply admission.
    token = attempt.privateVcProducerHead;
    for (std::uint32_t index = 0; index < attempt.privateVcProducerCount; ++index) {
        auto& producer = *FindFrontierAttempt(*this, token);
        auto& group = acceptedPendingVariableGroups[producer.row->identity.slot];
        auto* child = FindFrontierAttempt(*this, group.reprepare_.replacementChildren);
        if (child != nullptr && (!CancelPrivatePendingVariableGroupEntry(group, *child) ||
                !ReturnPendingVariableReplacementQueueLaneReaders(*child, attempt))) return false;
        token = group.reprepare_.cohortNext;
    }
    const bool groupsReturned = expectedGroups == 0 || CancelOriginalQueueLaneGroups(attempt.root, mixer.BlocksRendered());
    const auto remaining = timelinePool.CaptureLiveImmediateLaneCohortGroups(attempt.root, census.data(), census.size());
    if (remaining > expectedGroups || remaining > census.size()) return false;
    std::size_t kept = 0;
    token = attempt.privateVcProducerHead;
    for (std::uint32_t index = 0; index < attempt.privateVcProducerCount; ++index) {
        auto& producer = *FindFrontierAttempt(*this, token);
        const auto& group = acceptedPendingVariableGroups[producer.row->identity.slot];
        auto* child = FindFrontierAttempt(*this, group.reprepare_.replacementChildren);
        if (child != nullptr) {
            for (auto& identity : child->pendingVariableReplacementGroups) {
                if (!identity.Valid()) continue;
                std::size_t matches = 0;
                for (std::size_t native = 0; native < remaining; ++native)
                    matches += census[native].identity == identity;
                if (matches == 1) { ++kept; continue; }
                SchedulePageGroupView returned{};
                if (matches != 0 || timelinePool.ResolveScheduleGroupSliceProducer(identity, &returned) ||
                    originalQueueGroupHolders[identity.committedRow].Valid()) return false;
                // The exact native cancellation above returned this original registration.
                identity = {};
            }
        }
        token = group.reprepare_.cohortNext;
    }
    if (kept != remaining || !groupsReturned || remaining != 0) return false;
    token = attempt.privateVcProducerHead;
    for (std::uint32_t index = 0; index < attempt.privateVcProducerCount; ++index) {
        auto& producer = *FindFrontierAttempt(*this, token);
        const auto& group = acceptedPendingVariableGroups[producer.row->identity.slot];
        auto* child = FindFrontierAttempt(*this, group.reprepare_.replacementChildren);
        if (child != nullptr) {
            if (!CancelPendingVariableReplacementQueueLaneRecords(*child, attempt)) return false;
            std::fill(child->pendingVariableReplacementGroups.begin(), child->pendingVariableReplacementGroups.end(),
                ScheduleGroupSliceIdentity{});
            child->pendingVariableReplacementLane = {};
            child->pendingVariableReplacementPlacedEventCount = 0;
        }
        token = group.reprepare_.cohortNext;
    }
    root.replacementDemand = {};
    return CancelRegisteredPendingVariableCohortCommandBatch(attempt);
}

bool Engine::PreparePendingVariableGroupLane(EngineActionPlayScratch& producer,
    EngineImmediateEntryAttempt& attempt, PrivateImmediateLanePlacementProof* placement) noexcept {
    auto* group = OriginalPendingVariableGroupForReprepare(producer, attempt);
    if (group == nullptr || attempt.privateVcProducerCount != 0 || placement == nullptr || placement->Valid()) return false;
    const auto refuse = [&]() noexcept {
        placement->Release();
        (void)CancelPendingVariableGroupChildren(*group);
        return false;
    };
    if (!PreparePendingVariableGroupLaneEvents(producer, attempt, 0)) return refuse();
    auto& child = *FindFrontierAttempt(*this, group->reprepare_.replacementChildren);
    const auto written = child.pendingVariableReplacementDemand.events;
    const auto anchor = child.frontierDescriptor.order.executeFrame;
    if (!ReserveOriginalImmediateEntryLane(attempt, child.pendingVariableReplacementDemand, true)) return refuse();
    if (!DeclarePendingVariableGroupLane(child, attempt, written)) return refuse();
    if (!immediateActionLane.Prepare(attempt.lane, pendingImmediateLaneEventsScratch.data(), written)) return refuse();
    if (!immediateActionLane.TryPlaceExactPrivate(attempt.lane, anchor, placement)) return refuse();
    if (!timelinePool.RebaseImmediateLaneGroups(attempt.root, anchor)) return refuse();
    return true;
}

const EngineActionPlayScratch* Engine::OriginalPreparedPendingVariableGroupChildren(
    EngineActionPlayScratch& producer, const EngineImmediateEntryAttempt& attempt,
    const PrivateImmediateLanePlacementProof& placement) noexcept {
    const auto* scope = activePendingVariableGroupReplacement_;
    auto* group = OriginalPendingVariableGroupForReprepare(producer, attempt);
    const auto* child = group == nullptr ? nullptr : FindFrontierAttempt(*this, group->reprepare_.replacementChildren);
    const bool registered = attempt.privateVcProducerCount != 0;
    if (group == nullptr || child == nullptr || !group->ReprepareReady() ||
        (registered ? !MatchesFinishedPendingVariableCohortSides(*child, producer, attempt) :
        (!pendingVariableGroupReplacementActive || scope == nullptr ||
        scope->group_ != group || scope->producer_ != &producer || scope->attempt_ != &attempt ||
        scope->producerGeneration_ != producer.storage.generation || scope->attemptGeneration_ != attempt.generation ||
        scope->cut_ != group->cut)) ||
        !immediateActionLane.IsPrivatePlacementProofFor(placement, attempt.lane, attempt.root)) return nullptr;
    std::uint64_t anchor = 0;
    if (child == nullptr || child->storage.phase != EngineFrontierAttemptPhase::PendingVariableChildren ||
        !child->prepared || child->row != producer.row || child->pendingVariableReplacementCut != group->cut ||
        child->pendingVariableReplacementService.token != group->reference.token ||
        !MatchesPendingVariableReplacementProducer(*child, producer, attempt) ||
        child->pendingVariableReplacementLane.slot != attempt.lane.slot ||
        child->pendingVariableReplacementLane.generation != attempt.lane.generation ||
        child->voiceStartCount > child->voiceStarts.size() ||
        child->voiceStartCount != child->pendingVariableReplacementLeafCount ||
        !MatchesPendingVariableReplacementTopology(*child, false) ||
        !MatchesPendingVariableReplacementBatch(*child, producer, attempt) ||
        !MatchesPendingVariableReplacementLane(*child, producer, attempt) ||
        !placement.CaptureAnchorFrame(&anchor)) return nullptr;
    const std::array<DecisionToken, 2> sides = registered
        ? std::array<DecisionToken, 2>{producer.row->variableControlDiscreteDecision, producer.row->variableControlContinuousDecision}
        : scope->next_;
    const auto* links = child->playableTreeExecutor.OriginalPreparedParentLinks(playableInstances);
    if (child->variableControlChildCount == 0 ? !PendingVariableReplacementEmptyCensus(*child) : links == nullptr)
        return nullptr;
    std::array<std::uint16_t, 2> members{};
    for (std::uint32_t index = 0; index < child->voiceStartCount; ++index) {
        const auto& leaf = child->pendingVariableReplacementLeaves[index];
        const auto& start = child->voiceStarts[index];
        const auto& owner = child->voiceStarts.Owners()[index];
        if (leaf.side != VariableControlSide::Discrete && leaf.side != VariableControlSide::Continuous) return nullptr;
        const auto side = leaf.side == VariableControlSide::Discrete ? 0u : 1u;
        if ((!registered && (!scope->sides_[side] || !(*scope->held_)[side].Valid() ||
            !(*scope->proofs_)[side].Valid() || !SameCanonicalDecision((*scope->proofs_)[side].Token(), sides[side]) ||
            (*scope->proofs_)[side].Sequence() != producer.row->ticket)) || !start.prepared ||
            !start.initialVariableReadUse.Valid() || start.arm.slot >= pendingVariableLeafSources.size() ||
            leaf.memberOrdinal != members[side]++ || leaf.authoredOffset > UINT64_MAX - anchor ||
            child->pendingVariableReplacementAnchorFrame != anchor || !MatchesPendingVariableReplacementMemberStorage(*child, index) ||
            leaf.program.programGeneration != start.armPreparation.programGeneration ||
            !MatchesPendingVariableReplacementControl(*child, *group, leaf.controlIndex) ||
            !SameCanonicalDecision(start.armPreparation.parentGroup.decision,
                child->pendingVariableReplacementControls[leaf.controlIndex].decision) ||
            start.armPreparation.memberIndex != leaf.nativeMemberOrdinal) return nullptr;
        const auto& source = pendingVariableLeafSources[start.arm.slot];
        if (source.group != nullptr || source.cut.Valid() || source.parent != producer.row->ownerInstance ||
            start.ledgerPreparation.parent.internalToken != source.parent ||
            source.programGeneration != child->variableControlLeafHandles[index] ||
            source.preparedStartFrame != anchor + leaf.authoredOffset ||
            !OriginalSourceSubmissionRegistry::SameToken(source.arm, start.arm) ||
            !playableInstances.MatchesPreparedOriginalAncestry(*links, source.programGeneration, source.parent) ||
            !originalSourceSubmissions.MatchesPreparedInitialGroupSourcePair(source.source, source.body,
                owner.armCommitProof, owner.voiceCommitProof, start.voicePreparation,
                preparedVoiceCommandBatchProof, start.arm, source.sourceIdentity)) return nullptr;
        const auto nativeUse = voices.TimelineVariableSourceRead(start.arm.renderSlot, start.arm.renderGeneration);
        if (nativeUse.slot != start.initialVariableReadUse.slot ||
            nativeUse.generation != start.initialVariableReadUse.generation) return nullptr;
        for (std::uint32_t previous = 0; previous < index; ++previous)
            if (child->voiceStarts[previous].arm.slot == start.arm.slot ||
                child->voiceStarts[previous].renderHandle == start.renderHandle ||
                (child->voiceStarts[previous].initialVariableReadUse.slot == start.initialVariableReadUse.slot &&
                 child->voiceStarts[previous].initialVariableReadUse.generation == start.initialVariableReadUse.generation))
                return nullptr;
    }
    return child;
}

bool Engine::CommitPrivatePendingVariableGroupSources(EngineActionPlayScratch& producer,
    const EngineImmediateEntryAttempt& attempt, const PrivateImmediateLanePlacementProof& placement) noexcept {
    VariableReadCutReader reader;
    if (!variables.BeginPreparedPendingVariableGroupPlacement(*this, producer, attempt, placement, &reader)) return false;
    const auto* prepared = OriginalPreparedPendingVariableGroupChildren(producer, attempt, placement);
    auto* group = OriginalPendingVariableGroupForReprepare(producer, attempt);
    if (prepared == nullptr || group == nullptr) return false;
    for (std::uint32_t index = 0; index < prepared->voiceStartCount; ++index)
        if (!variables.PendingTimelineReadUseFrozen(prepared->voiceStarts[index].initialVariableReadUse)) return false;
    auto* child = FindFrontierAttempt(*this, group->reprepare_.replacementChildren);
    if (child != prepared) return false;
    child->storage.phase = EngineFrontierAttemptPhase::PendingVariableChildrenSourcesCommitting;
    if (child->voiceStartCount == 0 &&
        (!MatchesPendingVariableReplacementTopology(*child, false) ||
         !child->storage.ownerLedger.Validate(child->storage.generation))) {
        (void)CancelPendingVariableGroupChildren(*group);
        return false;
    }
    if (!child->playableTreeExecutor.Commit(playableInstances, producer.row->ticket) ||
        !PublishCommittedQueueFutureRootLinks(*this, *child)) {
        (void)CancelPendingVariableGroupChildren(*group);
        return false;
    }
    if (child->voiceStartCount == 0 && !child->frontierOwnerBatchRegistered &&
        !child->storage.ownerLedger.Commit(child->storage.generation, producer.row->ticket)) {
        (void)CancelPendingVariableGroupChildren(*group);
        return false;
    }
    for (std::uint32_t index = 0; index < child->variableControlContainerRowCount; ++index) {
        const auto container = child->variableControlContainerRows[index].Instance();
        ContainerPlaybackRow controller{};
        if (!containerPlayback.Capture(container, &controller)) {
            (void)CancelPendingVariableGroupChildren(*group);
            return false;
        }
        if (controller.mode == static_cast<std::uint8_t>(ContainerModeV1::VariableControl)) continue;
        PlayableInstanceHandle active = 0;
        for (std::uint32_t policy = 0; policy < child->frontierPolicyCount; ++policy) {
            const auto& node = child->storage.frontierPolicies[policy];
            if (node.parent == container) {
                if (active != 0) { (void)CancelPendingVariableGroupChildren(*group); return false; }
                active = node.instance;
            }
        }
        if (active == 0 || !containerPlayback.SetActiveChild(container, active, playableInstances.Classify(active).scheduleEpoch)) {
            (void)CancelPendingVariableGroupChildren(*group);
            return false;
        }
    }
    child->storage.phase = EngineFrontierAttemptPhase::PendingVariableChildrenSourcesPrivateCommitted;
    if (OriginalPrivateCommittedPendingVariableGroupChildren(producer, attempt, placement) == child) return true;
    (void)CancelPendingVariableGroupChildren(*group);
    return false;
}

const EngineActionPlayScratch* Engine::OriginalPrivateCommittedPendingVariableGroupChildren(
    EngineActionPlayScratch& producer, const EngineImmediateEntryAttempt& attempt,
    const PrivateImmediateLanePlacementProof& placement) noexcept {
    auto* group = OriginalPendingVariableGroupForReprepare(producer, attempt);
    if (group == nullptr || !group->ReprepareReady() ||
        !immediateActionLane.IsPrivatePlacementProofFor(placement, attempt.lane, attempt.root)) return nullptr;
    const auto* child = FindFrontierAttempt(*this, group->reprepare_.replacementChildren);
    std::uint64_t anchor = 0;
    if (child == nullptr || child->storage.phase != EngineFrontierAttemptPhase::PendingVariableChildrenSourcesPrivateCommitted ||
        !child->prepared || child->row != producer.row || child->pendingVariableReplacementCut != group->cut ||
        child->pendingVariableReplacementService.token != group->reference.token ||
        child->pendingVariableReplacementService.owner != group->reference.owner ||
        child->pendingVariableReplacementService.epoch != group->reference.epoch ||
        child->pendingVariableReplacementService.invocationGeneration != group->reference.invocationGeneration ||
        !MatchesPendingVariableReplacementProducer(*child, producer, attempt) ||
        child->pendingVariableReplacementLane.slot != attempt.lane.slot ||
        child->pendingVariableReplacementLane.generation != attempt.lane.generation ||
        child->voiceStartCount > child->voiceStarts.size() ||
        child->voiceStartCount != child->pendingVariableReplacementLeafCount ||
        !MatchesPendingVariableReplacementTopology(*child, true) || !child->playableTreeExecutor.Committed() ||
        !MatchesPendingVariableReplacementBatch(*child, producer, attempt) ||
        !MatchesPendingVariableReplacementLane(*child, producer, attempt) ||
        !placement.CaptureAnchorFrame(&anchor)) return nullptr;
    if (!variables.MatchesPublishedPendingVariableGroupReadCut(*this, producer, attempt, *child, placement, false))
        return nullptr;
    if (child->voiceStartCount == 0 && !child->storage.ownerLedger.CanTransfer(child->storage.generation)) return nullptr;
    std::array<std::uint16_t, 2> members{};
    for (std::uint32_t index = 0; index < child->voiceStartCount; ++index) {
        const auto& leaf = child->pendingVariableReplacementLeaves[index];
        const auto& start = child->voiceStarts[index];
        const auto& owner = child->voiceStarts.Owners()[index];
        if (leaf.side != VariableControlSide::Discrete && leaf.side != VariableControlSide::Continuous) return nullptr;
        const auto side = leaf.side == VariableControlSide::Discrete ? 0u : 1u;
        if (owner.engine != this || owner.token != &start || !owner.committed || start.prepared ||
            owner.armCommitProof.Valid() || owner.ledgerCommitProof.Valid() || owner.voiceCommitProof.Valid() ||
            !start.initialVariableReadUse.Valid() || start.arm.slot >= pendingVariableLeafSources.size() ||
            leaf.memberOrdinal != members[side]++ || leaf.authoredOffset > UINT64_MAX - anchor ||
            child->pendingVariableReplacementAnchorFrame != anchor ||
            !MatchesPendingVariableReplacementMemberStorage(*child, index)) return nullptr;
        const auto& source = pendingVariableLeafSources[start.arm.slot];
        const auto instance = playableInstances.Classify(source.programGeneration);
        const auto ledgerOwner = ledger.OwnerForRender(start.renderHandle);
        const auto* native = timelineArms.Resolve(start.arm);
        if (source.group != nullptr || source.cut.Valid() || source.parent != producer.row->ownerInstance ||
            source.programGeneration != child->variableControlLeafHandles[index] ||
            source.preparedStartFrame != anchor + leaf.authoredOffset || !instance.live ||
            !MatchesPendingVariableReplacementLeafOrigin(*child, index) ||
            !ledgerOwner.live || ledgerOwner.ledgerSlot != start.ledgerSlot ||
            ledgerOwner.visibility != VoiceLedger::PublicVisibility::PlayableOwnedInternal ||
            ledgerOwner.parent.internalToken != source.parent || ledgerOwner.parent.previewHandle != 0 ||
            !MatchesPendingVariableReplacementControl(*child, *group, leaf.controlIndex) ||
            native == nullptr || native->programGeneration != source.programGeneration ||
            native->memberIndex != leaf.nativeMemberOrdinal ||
            !SameCanonicalDecision(native->parentGroup.decision,
                child->pendingVariableReplacementControls[leaf.controlIndex].decision) ||
            !originalSourceSubmissions.MatchesPrivateCommittedInitialGroupSourcePair(source.source, source.body,
                preparedVoiceCommandBatchProof, start.arm, source.sourceIdentity) ||
            !variables.MatchesPrivateCommittedTimelineReadUse(start.initialVariableReadUse, group->cut, start.renderHandle,
                timelineArms, start.arm, originalSourceSubmissions, anchor, leaf.authoredOffset)) return nullptr;
        const auto nativeUse = voices.TimelineVariableSourceRead(start.arm.renderSlot, start.arm.renderGeneration);
        if (nativeUse.slot != start.initialVariableReadUse.slot || nativeUse.generation != start.initialVariableReadUse.generation)
            return nullptr;
    }
    return child;
}

const EngineActionPlayScratch* Engine::OriginalEntryBoundPendingVariableGroupChildren(
    EngineActionPlayScratch& producer, const EngineImmediateEntryAttempt& attempt,
    const PrivateImmediateLanePlacementProof& placement) noexcept {
    auto* group = OriginalPendingVariableGroupForReprepare(producer, attempt);
    if (group == nullptr || !group->ReprepareReady() || pendingVariableGroupReplacementActive ||
        !immediateActionLane.IsPrivatePlacementProofFor(placement, attempt.lane, attempt.root)) return nullptr;
    const auto* child = FindFrontierAttempt(*this, group->reprepare_.replacementChildren);
    std::uint64_t anchor = 0;
    if (child == nullptr || child->storage.phase != EngineFrontierAttemptPhase::PendingVariableChildrenSourcesPrivateCommitted ||
        !child->prepared || child->row != producer.row || child->pendingVariableReplacementCut != group->cut ||
        child->pendingVariableReplacementService.token != group->reference.token ||
        child->pendingVariableReplacementService.owner != group->reference.owner ||
        child->pendingVariableReplacementService.epoch != group->reference.epoch ||
        child->pendingVariableReplacementService.invocationGeneration != group->reference.invocationGeneration ||
        !MatchesPendingVariableReplacementProducer(*child, producer, attempt) ||
        child->pendingVariableReplacementLane.slot != attempt.lane.slot ||
        child->pendingVariableReplacementLane.generation != attempt.lane.generation ||
        child->voiceStartCount > child->voiceStarts.size() ||
        child->voiceStartCount != child->pendingVariableReplacementLeafCount ||
        !MatchesPendingVariableReplacementTopology(*child, true) || !child->playableTreeExecutor.Committed() ||
        !MatchesPendingVariableReplacementBatch(*child, producer, attempt) ||
        !MatchesPendingVariableReplacementLane(*child, producer, attempt) ||
        !placement.CaptureAnchorFrame(&anchor)) return nullptr;
    const auto& row = *producer.row;
    const auto& entry = child->pendingVariableReplacementEntry;
    const auto& descriptor = child->frontierDescriptor;
    const auto* activation = decisions.ResolveFrontierActivation(entry.coordinator);
    if (!entry.ticketIssued || !entry.activationPrepared || !entry.coordinatorCommitted ||
        !entry.entryReadUsePrepared || !entry.primaryBound || child->pendingVariableReplacementCoordinator.Valid() ||
        entry.coordinatorBaseline == nullptr || entry.ticket != row.ticket || !descriptor.Valid() ||
        descriptor.initialVariables != group->cut || descriptor.order.executeFrame != anchor ||
        descriptor.order.logicCommitSequence != row.ticket ||
        descriptor.order.executionOrdinal != row.Invocation().actionExecutionOrdinal ||
        descriptor.worldGeneration != row.Invocation().worldGeneration ||
        descriptor.worldSemanticFingerprint != row.root.expectedProgramSemanticFingerprint ||
        descriptor.entry.owner.child != row.ownerInstance || descriptor.entry.owner.childEpoch != row.ownerEpoch ||
        descriptor.entry.owner.serviceSlot != row.identity.slot ||
        descriptor.entry.owner.serviceGeneration != row.identity.generation ||
        !SameCanonicalDecision(descriptor.entry.coordinator, entry.coordinator) ||
        descriptor.entry.attempt != producer.storage.generation ||
        descriptor.primary != child->pendingVariableReplacementGroups[0] ||
        activation == nullptr || activation->State() != FrontierReceiptState::Prepared ||
        activation->Descriptor() != descriptor || !decisions.MatchesPreparedFrontierActivationPool(descriptor.entry, timelinePool))
        return nullptr;
    if (!variables.MatchesPublishedPendingVariableGroupReadCut(*this, producer, attempt, *child, placement, true))
        return nullptr;
    if (child->voiceStartCount == 0 && !child->storage.ownerLedger.CanTransfer(child->storage.generation)) return nullptr;
    const auto root = playableInstances.Classify(row.rootInstance);
    const auto ownerInstance = playableInstances.Classify(row.ownerInstance);
    const auto parent = playableInstances.Classify(ownerInstance.parent);
    const FrontierOwnerIdentity expectedOwner{row.ownerInstance, row.ownerEpoch,
        ownerInstance.parent, ownerInstance.parent == 0 ? 0 : parent.scheduleEpoch,
        row.rootInstance, root.scheduleEpoch, row.identity.slot, row.identity.generation};
    if (!root.live || !ownerInstance.live || (ownerInstance.parent != 0 && !parent.live) ||
        descriptor.entry.owner != expectedOwner) return nullptr;
    std::array<SchedulePageGroupView, EngineActionPlayScratch::kPendingVariableReplacementControlCapacity + 1u> natives{};
    std::array<std::uint16_t, EngineActionPlayScratch::kPendingVariableReplacementControlCapacity> counts{};
    std::array<std::uint16_t, 2> logicalCounts{};
    std::uint32_t controlCount = 0;
    for (std::uint32_t slot = 0; slot <= child->pendingVariableReplacementControlCount; ++slot) {
        const auto& identity = child->pendingVariableReplacementGroups[slot];
        if (!identity.Valid()) {
            if (slot == 0 || entry.sideGroups[slot - 1u].Valid() || entry.sideCommitted[slot - 1u] ||
                entry.groupBound[slot - 1u] || entry.sideBound[slot - 1u] || entry.decisionBound[slot - 1u]) return nullptr;
            continue;
        }
        auto& native = natives[slot];
        const auto decision = slot == 0 ? entry.coordinator : child->pendingVariableReplacementControls[slot - 1u].decision;
        const auto armGroup = slot == 0 ? entry.coordinatorGroup : entry.sideGroups[slot - 1u];
        const auto& input = slot == 0 ? entry.coordinatorInput : child->pendingVariableReplacementControls[slot - 1u].input;
        FrontierOwnerIdentity operationOwner = descriptor.entry.owner;
        if (slot != 0 && !CapturePendingVariableReplacementControlOwner(*child, slot - 1u, &operationOwner)) return nullptr;
        DecisionCommittedSnapshot committed{};
        ArmGroupSnapshot arms{};
        TimelineTransactionProgramRef control{};
        ImmediateLaneEvent placed{};
        std::uint32_t placedOrdinal = UINT32_MAX;
        for (std::uint32_t ordinal = 0; ordinal < child->pendingVariableReplacementPlacedEventCount; ++ordinal) {
            ImmediateLaneEvent candidate{};
            if (!immediateActionLane.CapturePrivatePlacedEvent(placement, ordinal, &candidate)) return nullptr;
            if (candidate.event.frontier.entry != descriptor.entry || candidate.event.frontier.group != identity ||
                candidate.event.armToken.Valid()) continue;
            if (placedOrdinal != UINT32_MAX) return nullptr;
            placedOrdinal = ordinal;
            placed = candidate;
        }
        if (!SameCanonicalDecision(identity.decision, decision) ||
            !timelinePool.MatchesPrivateImmediateLaneGroupPlacement(identity, immediateActionLane, placement) ||
            !timelinePool.PrivateImmediateLaneFrontierRollbackReady(identity) ||
            !timelinePool.ResolveScheduleGroupSliceProducer(identity, &native) || native.frontier == nullptr || native.lease == nullptr ||
            native.lease->Capture().state != AudioSliceState::Ready || native.sourceControlCount != 0 ||
            !decisions.CaptureCommitted(decision, &committed) || committed.commit != DecisionCommitState::Committed ||
            committed.ticket.sequence != row.ticket ||
            committed.world != descriptor.worldGeneration || committed.transport != timelinePool.Epoch() ||
            committed.continuationGeneration != input.expectedContinuationGeneration || committed.sliceCount != input.sliceCount ||
            committed.audioState != AudioGroupState::Pending || committed.consumedSlices != 0 || committed.lastAudioSequence != 0 ||
            committed.pages.slot != identity.committedRow || committed.pages.generation != identity.rowClaimGeneration ||
            committed.armGroup.slot != armGroup.slot || committed.armGroup.generation != armGroup.generation ||
            !armGroups.Capture(armGroup, &arms) || !SameCanonicalDecision(arms.parent, decision) ||
            arms.memberCount != native.memberCount || arms.ackedCount != 0 || arms.tombstonedCount != 0 ||
            arms.maxTombstoneSequence != 0 || arms.state != (native.memberCount == 0 ? ArmGroupState::Ready : ArmGroupState::AwaitingAcks) ||
            !decisions.CaptureFrontierControlProgram(decision, &control) || control.programGeneration != producer.storage.generation ||
            placedOrdinal == UINT32_MAX) return nullptr;
        const auto& event = placed.event;
        const TimelineExecutionOrder order{anchor, event.logicCommitSequence, event.executionOrdinal, event.eventIndex,
            event.transactionOrdinal, event.subeventPhase, event.rowSequence};
        const auto& binding = *native.frontier;
        if (!binding.Valid() || binding.entry != descriptor.entry || binding.primary != descriptor.primary ||
            binding.operation.owner != operationOwner || binding.operation.group != identity ||
            binding.operation.world != descriptor.worldGeneration || binding.operation.transport != timelinePool.Epoch() ||
            binding.operation.kind != FrontierOperationKind::Entry || binding.operation.order != order ||
            binding.role != (slot == 0 ? FrontierGroupRole::Coordinator : FrontierGroupRole::EntryMember) ||
            placed.relativeFrame != 0 || placed.futureGroupedStart || event.armToken.Valid() || !event.frozenTxnValid ||
            event.program.program != control.program || event.program.programGeneration != control.programGeneration ||
            event.executeFrame != anchor || event.logicCommitSequence != row.ticket ||
            event.executionOrdinal != row.Invocation().actionExecutionOrdinal || event.subeventPhase != 10 ||
            event.ownerInstanceHandle != operationOwner.child || event.ownerInstanceScheduleEpoch != operationOwner.childEpoch ||
            event.frontier.entry != descriptor.entry || event.frontier.owner != operationOwner || event.frontier.group != identity ||
            event.frontier.kind != FrontierOperationKind::Entry || event.frontier.entryEventOrdinal != controlCount ||
            event.frontier.world != descriptor.worldGeneration || event.frontier.transport != timelinePool.Epoch()) return nullptr;
        if (slot == 0) {
            if (native.memberCount != 0 || committed.participantCount != descriptor.expectedMemberCount ||
                binding.initialVariables != group->cut || order != descriptor.order ||
                descriptor.programGeneration != control.programGeneration) return nullptr;
        } else {
            const auto side = slot - 1u;
            DecisionParticipantRef participant{};
            if (!entry.sideCommitted[side] || !entry.groupBound[side] || !entry.sideBound[side] || !entry.decisionBound[side] ||
                !MatchesPendingVariableReplacementBoundSide(*child, *group, side, binding) ||
                !decisions.IsFrontierDecisionBindingFor(decision, binding, timelinePool) ||
                !decisions.CanRollbackPreparedFrontierDecision(decision, entry.coordinator, &binding) ||
                binding.operation.program != control.program || binding.operation.programGeneration != control.programGeneration ||
                committed.participantCount != 1 || !decisions.CaptureCommittedParticipant(decision, 0, &participant) ||
                participant.kind != DecisionParticipantKind::Variable || participant.slot != binding.variableSide.slot ||
                participant.generation != binding.variableSide.generation ||
                !decisions.CaptureCommittedParticipant(entry.coordinator, controlCount - 1u, &participant) ||
                participant.kind != DecisionParticipantKind::Subdecision || participant.slot != decision.slot ||
                participant.generation != decision.generation) return nullptr;
        }
        ++controlCount;
    }
    std::uint32_t queueEvents = 0, queueMembers = 0;
    std::uint32_t currentQueues = 0, queueGroups = 0;
    for (std::uint32_t index = 0; index < child->pendingVariableReplacementQueueLaneCount; ++index) {
        const auto& owned = child->pendingVariableReplacementQueueLanes[index];
        currentQueues += owned.continuation;
        queueGroups += owned.groupCount;
    }
    if (!MatchesPrivatePendingVariableQueueEntries(*child, attempt, placement, &queueEvents, &queueMembers) ||
        controlCount + currentQueues != descriptor.expectedMemberCount + 1u ||
        child->pendingVariableReplacementDemand.events != controlCount + child->voiceStartCount + queueEvents ||
        child->pendingVariableReplacementDemand.groups != controlCount + queueGroups ||
        child->pendingVariableReplacementDemand.members != child->voiceStartCount + queueMembers) return nullptr;
    std::array<bool, kMaxKnownScheduleLeaves + EngineActionPlayScratch::kPendingVariableReplacementControlCapacity +
        EngineActionPlayScratch::kPendingVariableReplacementQueueCapacity + 1u>
        entryOrdinals{};
    if (descriptor.expectedEntryEventCount > entryOrdinals.size()) return nullptr;
    for (std::uint32_t ordinal = 0; ordinal < controlCount + currentQueues; ++ordinal)
        entryOrdinals[ordinal] = true;
    std::uint32_t entryEvents = controlCount + currentQueues;
    std::uint32_t commandCount = 0;
    for (std::uint32_t index = 0; index < child->voiceStartCount; ++index) {
        const auto& leaf = child->pendingVariableReplacementLeaves[index];
        const auto& start = child->voiceStarts[index];
        const auto& owner = child->voiceStarts.Owners()[index];
        if (leaf.side != VariableControlSide::Discrete && leaf.side != VariableControlSide::Continuous) return nullptr;
        const auto side = leaf.side == VariableControlSide::Discrete ? 0u : 1u;
        if (!MatchesPendingVariableReplacementControl(*child, *group, leaf.controlIndex)) return nullptr;
        const auto& native = natives[leaf.controlIndex + 1u];
        if (!entry.armPinned[index] || !entry.admissionBound[index] || native.frontier == nullptr ||
            owner.engine != this || owner.token != &start || !owner.committed || start.prepared ||
            owner.armCommitProof.Valid() || owner.ledgerCommitProof.Valid() || owner.voiceCommitProof.Valid() ||
            start.arm.slot >= pendingVariableLeafSources.size() || start.arm.slot >= initialFrontierArmPins.size() ||
            leaf.memberOrdinal != logicalCounts[side]++ ||
            leaf.nativeMemberOrdinal != counts[leaf.controlIndex]++ || leaf.authoredOffset > UINT64_MAX - anchor ||
            child->pendingVariableReplacementAnchorFrame != anchor || !MatchesPendingVariableReplacementMemberStorage(*child, index) ||
            start.commandCount > UINT32_MAX - commandCount) return nullptr;
        commandCount += start.commandCount;
        const auto& pin = initialFrontierArmPins[start.arm.slot];
        const auto& source = pendingVariableLeafSources[start.arm.slot];
        const auto instance = playableInstances.Classify(source.programGeneration);
        const auto ledgerOwner = ledger.OwnerForRender(start.renderHandle);
        ArmGroupMemberSnapshot member{};
        ImmediateLaneEvent placed{};
        std::uint32_t selectedOrdinal = UINT32_MAX;
        for (std::uint32_t ordinal = 0; ordinal < child->pendingVariableReplacementPlacedEventCount; ++ordinal) {
            ImmediateLaneEvent candidate{};
            if (!immediateActionLane.CapturePrivatePlacedEvent(placement, ordinal, &candidate)) return nullptr;
            if (!SameOriginalSingleArm(candidate.event.armToken, start.arm)) continue;
            if (selectedOrdinal != UINT32_MAX) return nullptr;
            selectedOrdinal = ordinal;
            placed = candidate;
        }
        if (selectedOrdinal == UINT32_MAX) return nullptr;
        if (!SameOriginalSingleArm(pin.arm, start.arm) || pin.entry != descriptor.entry ||
            !timelineArms.PrivatePendingFrontierStartReady(pin.pin, *native.frontier, *native.lease, timelinePool, decisions,
                immediateActionLane, placement, selectedOrdinal) ||
            !armGroups.CaptureMember(entry.sideGroups[leaf.controlIndex], leaf.nativeMemberOrdinal, &member) ||
            member.acked || member.tombstoned ||
            !SameOriginalSingleArm(member.token, start.arm) ||
            placed.event.program.program != leaf.program.program ||
            placed.event.ownerInstanceHandle != leaf.storageReference.leaf ||
            placed.event.ownerInstanceScheduleEpoch != leaf.storageReference.leafEpoch ||
            placed.relativeFrame != leaf.authoredOffset || placed.event.frontier.operationEventCount != 1 ||
            source.group != nullptr || source.cut.Valid() || source.parent != row.ownerInstance ||
            source.programGeneration != child->variableControlLeafHandles[index] ||
            source.programGeneration != leaf.program.programGeneration || source.preparedStartFrame != anchor + leaf.authoredOffset ||
            source.physicalRelease.slot != start.releaseObserver.slot ||
            source.physicalRelease.targetSequence != start.releaseObserver.targetSequence ||
            !instance.live || !MatchesPendingVariableReplacementLeafOrigin(*child, index) ||
            instance.scheduleEpoch != leaf.storageReference.leafEpoch ||
            !ledgerOwner.live || ledgerOwner.ledgerSlot != start.ledgerSlot ||
            ledgerOwner.visibility != VoiceLedger::PublicVisibility::PlayableOwnedInternal ||
            ledgerOwner.parent.internalToken != source.parent || ledgerOwner.parent.previewHandle != 0 ||
            !originalSourceSubmissions.MatchesEntryBoundInitialGroupSourcePair(source.source, source.body,
                preparedVoiceCommandBatchProof, start.arm, source.sourceIdentity, anchor + leaf.authoredOffset,
                *native.frontier, *native.lease) ||
            !variables.MatchesEntryBoundTimelineReadUse(start.initialVariableReadUse, group->cut, start.renderHandle,
                timelineArms, start.arm, originalSourceSubmissions, decisions, timelinePool, descriptor,
                child->voiceStartCount, leaf.authoredOffset)) return nullptr;
        const auto nativeUse = voices.TimelineVariableSourceRead(start.arm.renderSlot, start.arm.renderGeneration);
        if (nativeUse.slot != start.initialVariableReadUse.slot || nativeUse.generation != start.initialVariableReadUse.generation)
            return nullptr;
        for (std::uint32_t previous = 0; previous < index; ++previous)
            if (child->voiceStarts[previous].arm.slot == start.arm.slot || child->voiceStarts[previous].renderHandle == start.renderHandle ||
                (child->voiceStarts[previous].initialVariableReadUse.slot == start.initialVariableReadUse.slot &&
                 child->voiceStarts[previous].initialVariableReadUse.generation == start.initialVariableReadUse.generation)) return nullptr;
        if (leaf.authoredOffset == 0) {
            const auto ordinal = placed.event.frontier.entryEventOrdinal;
            if (ordinal >= descriptor.expectedEntryEventCount || entryOrdinals[ordinal]) return nullptr;
            entryOrdinals[ordinal] = true;
            ++entryEvents;
        }
    }
    for (std::uint32_t index = 0; index < child->pendingVariableReplacementControlCount; ++index)
        if (counts[index] != natives[index + 1u].memberCount) return nullptr;
    const auto addQueueCommands = [&](const EngineActionPlayScratch& future) noexcept {
        if (future.queueSuccessorVoiceStartCount > future.queueSuccessorVoiceStarts.size()) return false;
        for (std::uint32_t index = 0; index < future.queueSuccessorVoiceStartCount; ++index) {
            const auto count = future.queueSuccessorVoiceStarts[index].commandCount;
            if (count > actionPlayCommandScratch.size() - commandCount) return false;
            commandCount += count;
        }
        if (future.queueSourceCommandCount > actionPlayCommandScratch.size() - commandCount) return false;
        commandCount += future.queueSourceCommandCount;
        return true;
    };
    if (!addQueueCommands(*child)) return nullptr;
    for (std::uint32_t index = 0; index < child->queueFutureAttemptCount; ++index) {
        const auto* future = FindFrontierAttempt(*this, child->storage.queueFutureAttempts[index]);
        if (future == nullptr || !addQueueCommands(*future)) return nullptr;
    }
    if (entryEvents != descriptor.expectedEntryEventCount || commandCount != child->pendingVariableReplacementCommandCount)
        return nullptr;
    for (std::uint32_t ordinal = 0; ordinal < descriptor.expectedEntryEventCount; ++ordinal)
        if (!entryOrdinals[ordinal]) return nullptr;
    return child;
}

bool Engine::PreparePendingVariableGroupInstallationPublication(EngineActionPlayScratch& producer,
    const EngineImmediateEntryAttempt& attempt, const PrivateImmediateLanePlacementProof& placement) noexcept {
    const auto* child = OriginalEntryBoundPendingVariableGroupChildren(producer, attempt, placement);
    if (child == nullptr || config.blockFrames == 0 ||
        !child->playableTreeExecutor.CanReleasePublishedOwnership() ||
        !child->storage.ownerLedger.CanTransfer(child->storage.generation) ||
        !decisions.CanPublishFrontierActivation(child->frontierDescriptor.entry.coordinator)) return false;
    NativeBackingReturnPlan backingTransfer;
    if (!PrepareNativeBackingReturn(*child, &backingTransfer)) return false;
    auto& row = *producer.row;
    const auto bases = StorageBasesForRow(*this, row);
    const auto anchor = child->frontierDescriptor.order.executeFrame;
    auto* holder = OriginalPendingVariableGroupForReprepare(producer, attempt);
    if (holder == nullptr || (!holder->initialSelectionBatch.Empty() &&
        !holder->initialSelectionBatch.CertifyMaterialized(anchor,
            child->storage.initialSelection.materializedOrdinals.data(), child->selectionPlayCount))) return false;
    const bool moveForward = anchor >= row.startFrame;
    const auto shift = moveForward ? anchor - row.startFrame : row.startFrame - anchor;
    const auto canShift = [&](std::uint64_t frame) noexcept {
        return frame == 0 || (moveForward ? frame <= UINT64_MAX - shift : frame >= shift);
    };
    std::array<std::uint32_t, 2> counts{};
    if (row.frontierLifetimePin.Valid()) return false;
    if (row.privateImmediateEntry.Valid()) return false;
    if (child->voiceStartCount > row.variableControlChildInstances.size() ||
        child->variableControlNestedVariableControlCount > row.variableControlControllers.size() ||
        child->variableControlNestedFrontierCount > row.variableControlContainers.size() ||
        !canShift(row.variableControlDiscreteNextEvaluationFrame) ||
        !canShift(row.VariablePayload().variableControlNextEvaluationFrame)) return false;
    for (std::uint32_t index = 0; index < child->voiceStartCount; ++index) {
        const auto& leaf = child->pendingVariableReplacementLeaves[index];
        const auto side = leaf.side == VariableControlSide::Discrete ? 0u : 1u;
        const auto logicalOffset = side == 0 ? leaf.memberOrdinal
            : row.variableControlContinuousMemberOffset + leaf.memberOrdinal;
        if (leaf.leaf.kind != PlayableKindV1::Sound ||
            logicalOffset >= playableStorage.memberStride ||
            leaf.memberOrdinal != counts[side]++ ||
            ReadPlayableMemberReference(bases.member + logicalOffset).service.Valid()) return false;
    }
    if (counts[1] > playableStorage.continuousStride ||
        child->pendingVariableReplacementTopCount > child->pendingVariableReplacementTops.size()) return false;
    std::uint32_t continuousChildren = 0;
    for (std::uint32_t index = 0; index < child->pendingVariableReplacementTopCount; ++index)
        if (child->pendingVariableReplacementTops[index].side == VariableControlSide::Continuous) ++continuousChildren;
    if (!PrepareVariableControlMemberWeights(row, counts[1]) ||
        !PrepareVariableControlChildWeights(row, continuousChildren)) return false;
    const auto initialCount = child->pendingVariableReplacementControls[0].nativeMemberCount +
        child->pendingVariableReplacementControls[1].nativeMemberCount;
    if (!PrepareVariableControlInitialArms(row, initialCount)) return false;
    for (std::uint32_t index = 0; index < child->voiceStartCount; ++index) {
        const auto& leaf = child->pendingVariableReplacementLeaves[index];
        const auto& start = child->voiceStarts[index];
        const auto side = leaf.controlIndex;
        SchedulePageGroupView native{};
        if (!timelinePool.ResolveScheduleGroupSliceProducer(child->pendingVariableReplacementGroups[side + 1u], &native) ||
            native.frontier == nullptr || native.lease == nullptr) return false;
        auto& source = pendingVariableLeafSources[start.arm.slot];
        if (!originalSourceSubmissions.PrepareEntryBoundGroupPublication(source.source, source.body,
                preparedVoiceCommandBatchProof, armGroups, child->pendingVariableReplacementEntry.sideGroups[side],
                source.preparedStartFrame, *native.frontier, *native.lease)) return false;
    }
    for (std::uint32_t index = 0; index < child->pendingVariableReplacementQueueLaneCount; ++index) {
        const auto& owned = child->pendingVariableReplacementQueueLanes[index];
        auto borrowed = BorrowQueueLaneRecord(*this, owned.continuation, owned.recordIndex);
        if (!borrowed) return false;
        const auto& record = *borrowed;
        auto* service = ResolvePlayableService(record.service, record.ownerInstance, record.ownerEpoch);
        SchedulePageGroupView native{}, counterpart{};
        const auto* original = ResolveOriginalQueueConditionalBaseline(this, queueInstances, record.queue);
        PrivatePendingQueueFrontierBinding queueBinding;
        if (service == nullptr || original == nullptr ||
            !timelinePool.ResolveScheduleGroupSliceProducer(owned.natural ? record.targetMember : record.conditionalMember, &native) || native.frontier == nullptr ||
            (owned.natural && (!timelinePool.ResolveScheduleGroupSliceProducer(record.conditionalMember, &counterpart) ||
                counterpart.frontier == nullptr)) ||
            native.lease == nullptr || !queueInstances.CapturePrivatePendingFrontierBinding(*original,
                originalQueueLifetimeHolders[record.queue.slot], *native.frontier, timelinePool, transitionInstances, &queueBinding,
                owned.natural ? counterpart.frontier : nullptr, &compositeCompletionOwners)) return false;
        for (std::uint32_t ordinal = 0; ordinal < child->pendingVariableReplacementPlacedEventCount; ++ordinal) {
            ImmediateLaneEvent event{};
            if (!immediateActionLane.CapturePrivatePlacedEvent(placement, ordinal, &event)) return false;
            const auto arm = event.event.armToken;
            if (!arm.Valid() || event.event.frontier.entry != record.descriptor.entry) continue;
            const auto* program = event.event.program.program;
            if (program == nullptr || program->payloads == nullptr || event.event.payload >= program->payloadCount) return false;
            if (program->payloads[event.event.payload].kind != TimelineEventKind::Start) continue;
            if (arm.slot >= pendingVariableLeafSources.size() || arm.slot >= initialFrontierArmPins.size()) return false;
            auto& source = pendingVariableLeafSources[arm.slot];
            if (!originalSourceSubmissions.PrepareQueueBoundGroupPublication(source.source, source.body,
                    preparedVoiceCommandBatchProof, armGroups, service->QueueFiling().queueArmGroup, event.event.executeFrame,
                    *native.frontier, *native.lease, timelinePool, decisions, queueBinding, initialFrontierArmPins[arm.slot].pin,
                    originalQueueGroupHolders[native.identity.committedRow],
                    originalQueueGroupHolders[child->frontierDescriptor.primary.committedRow],
                    immediateActionLane, placement, ordinal)) return false;
        }
        if (service->frontierLifetimePin.Valid()) {
            if (service->frontierLifetimeEntry != child->frontierDescriptor.entry || service->frontierLifetimePin.Owner() != &decisions ||
                !SameCanonicalDecision(service->frontierLifetimePin.Token(), child->frontierDescriptor.entry.coordinator)) return false;
        } else {
            if (!decisions.AcquireFuturePin(child->frontierDescriptor.entry.coordinator, &service->frontierLifetimePin)) return false;
            service->frontierLifetimeEntry = child->frontierDescriptor.entry;
        }
    }
    std::array<std::uint32_t, EngineActionPlayScratch::kPendingVariableReplacementControlCapacity> completionCounts{};
    std::array<std::uint32_t, kMaxActionVariableControlOwnerTokens> leafCounts{};
    for (std::uint32_t index = 0; index < child->voiceStartCount; ++index) {
        const auto& leaf = child->pendingVariableReplacementLeaves[index];
        PreparedVariableControlLeafBinding binding{};
        if (!ResolveVariableControlLeafBinding(*this, child->storage.frontierPolicies,
                child->frontierPolicyCount, leaf.frontierPolicyIndex, anchor, &binding)) return false;
        for (std::uint32_t member = 0; member < binding.memberCount; ++member) {
            const auto& mapping = binding.members[member];
            auto controlIndex = UINT32_MAX;
            for (std::uint32_t control = 2; control < child->pendingVariableReplacementControlCount; ++control) {
                const auto& candidate = child->pendingVariableReplacementControls[control];
                if (ResolvePlayableService(candidate.service) != mapping.owner ||
                    (candidate.side == VariableControlSide::Discrete) != mapping.discrete) continue;
                if (controlIndex != UINT32_MAX) return false;
                controlIndex = control;
            }
            if (controlIndex == UINT32_MAX ||
                !MatchesPendingVariableReplacementControl(*child, *holder, controlIndex)) return false;
            const auto& control = child->pendingVariableReplacementControls[controlIndex];
            const auto nested = control.preparationIndex;
            const auto offset = mapping.discrete ? completionCounts[controlIndex]++
                : mapping.owner->variableControlContinuousMemberOffset + completionCounts[controlIndex]++;
            const auto serviceBases = StorageBasesForRow(*this, *mapping.owner);
            if (nested >= leafCounts.size() || offset >= playableStorage.memberStride ||
                ++leafCounts[nested] > mapping.owner->variableControlLeafInstances.size() ||
                mapping.owner->scheduleLeafCount != 0 ||
                ReadPlayableMemberReference(serviceBases.member + offset).service.Valid()) return false;
        }
    }
    for (std::uint32_t index = 2; index < child->pendingVariableReplacementControlCount; ++index) {
        const auto& control = child->pendingVariableReplacementControls[index];
        auto* service = ResolvePlayableService(control.service);
        if (service == nullptr) return false;
        if (control.side == VariableControlSide::Continuous &&
            !PrepareVariableControlMemberWeights(*service, completionCounts[index])) return false;
        std::uint32_t initialCount = 0;
        for (std::uint32_t other = 2; other < child->pendingVariableReplacementControlCount; ++other) {
            const auto& side = child->pendingVariableReplacementControls[other];
            if (side.service.token == control.service.token) initialCount += side.nativeMemberCount;
        }
        if (!PrepareVariableControlInitialArms(*service, initialCount)) return false;
    }
    auto& pin = const_cast<EngineActionPlayScratch*>(child)->pendingVariableReplacementPublicationPin;
    const auto entry = child->pendingVariableReplacementEntry.coordinator;
    if (pin.Valid() ? pin.Owner() != &decisions || !SameCanonicalDecision(pin.Token(), entry)
        : !decisions.AcquireFuturePin(entry, &pin)) return false;
    for (std::uint32_t index = 0; index < child->variableControlNestedVariableControlCount; ++index) {
        auto* service = ResolvePlayableService(child->variableControlNestedServices[index]);
        if (service == nullptr) return false;
        if (service->frontierLifetimePin.Valid()) {
            if (service->frontierLifetimeEntry != child->frontierDescriptor.entry ||
                service->frontierLifetimePin.Owner() != &decisions ||
                !SameCanonicalDecision(service->frontierLifetimePin.Token(), entry)) return false;
        } else {
            if (!decisions.AcquireFuturePin(entry, &service->frontierLifetimePin)) return false;
            service->frontierLifetimeEntry = child->frontierDescriptor.entry;
        }
    }
    if (!CanTransferFrontierQueueResponsibilities(*this, *child) ||
        !child->playableTreeExecutor.CanReleasePublishedOwnership() ||
        !child->storage.ownerLedger.CanTransfer(child->storage.generation)) return false;
    for (std::uint32_t index = 0; index < child->frontierQueueCount; ++index) {
        const auto& queue = child->storage.frontierQueues[index];
        if (!MatchesPendingVariableReplacementQueueIssuer(*const_cast<EngineActionPlayScratch*>(child),
                queue, attempt.root, attempt.generation)) return false;
        const auto& context = queue.entryDecision;
        if (!context.registered) {
            if (context.owner.root != 0 || context.owner.reservation.Valid() || context.owner.committed.Valid() ||
                context.owner.borrowedCurrent != nullptr || context.owner.transferred) return false;
            continue;
        }
        const auto* service = ResolvePlayableService(queue.service);
        const auto& owner = context.owner;
        if (context.engine != this || context.queueIndex != index ||
            FindFrontierAttempt(*this, context.parent) != child || context.root != attempt.root ||
            context.attemptGeneration != attempt.generation || service == nullptr) return false;
        if (owner.root == 0) {
            if (owner.reservation.Valid() || owner.committed.Valid() || owner.borrowedCurrent != nullptr || owner.transferred)
                return false;
        } else if (owner.root != attempt.root || owner.service != service->identity ||
            owner.owner != service->ownerInstance || owner.ownerEpoch != service->ownerEpoch ||
            owner.invocationGeneration != service->invocationGeneration || owner.reservation.Valid() ||
            !owner.transferred || !SameCanonicalDecision(owner.committed, service->initialQueueEntryDecision) ||
            (owner.borrowedCurrent != nullptr && owner.borrowedCurrent != &queue.current)) return false;
    }
    return true;
}

bool Engine::TransferPendingVariableGroupReplacementPublication(EngineActionPlayScratch& producer,
    EngineActionPlayScratch& child, OriginalPendingVariableGroupHolder& group,
    const EngineImmediateEntryAttempt& attempt,
    const DecisionTable::FrontierPublicationProof& activation,
    const PrivateImmediateLaneGroupsPublicationProof& groups) noexcept {
    auto& row = *producer.row;
    const auto bases = StorageBasesForRow(*this, row);
    const auto anchor = child.frontierDescriptor.order.executeFrame;
    const auto descriptor = child.frontierDescriptor;
    const bool moveForward = anchor >= row.startFrame;
    const auto shift = moveForward ? anchor - row.startFrame : row.startFrame - anchor;
    const auto shifted = [&](std::uint64_t frame) noexcept {
        return frame == 0 ? 0 : moveForward ? frame + shift : frame - shift;
    };
    std::array<std::uint32_t, 2> counts{};
    for (std::uint32_t index = 0; index < child.voiceStartCount; ++index)
        ++counts[child.pendingVariableReplacementLeaves[index].side == VariableControlSide::Discrete ? 0u : 1u];

    NativeBackingReturnPlan nativeTransfer;
    if (!PrepareNativeBackingReturn(child, &nativeTransfer)) return false;
    // All async-visible owners and service mirrors precede the command Head.
    const bool futuresTransferred = TransferFrontierQueueFutureResponsibilities(*this, child);
    const bool treeTransferred = futuresTransferred && child.playableTreeExecutor.ReleasePublishedOwnership();
    const bool ledgerTransferred = treeTransferred && child.storage.ownerLedger.Transfer(child.storage.generation);
    assert(treeTransferred && ledgerTransferred);
    if (!ledgerTransferred) { RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE); return false; }
    CommitNativeBackingTransferEnd(child, nativeTransfer);
    TransferFrontierQueueCurrentResponsibilities(*this, child);
    for (std::uint32_t index = 0; index < child.pendingVariableReplacementQueueLaneCount; ++index) {
        const auto& owned = child.pendingVariableReplacementQueueLanes[index];
        auto borrowed = BorrowQueueLaneRecord(*this, owned.continuation, owned.recordIndex);
        if (!borrowed) { RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE); return false; }
        const auto& record = *borrowed;
        auto* service = ResolvePlayableService(record.service, record.ownerInstance, record.ownerEpoch);
        if (service == nullptr) { RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE); return false; }
        service->pendingImmediateEntry = false;
        service->queueTimingPending = false;
        service->queueTimingFinalized = true;
        service->queueInitialCohortEntryFrame = anchor;
        service->startFrame = anchor;
        service->schedule.entryAnchorFrame = anchor;
        service->phase = EnginePlayableStartPhase::Filed;
        service->controlLifecycle = PlayableControlLifecycle::Preparing;
        if (service->QueueFiling().queueSuccessorProgramBank != nullptr) service->QueueFiling().queueSuccessorProgramBank->published = true;
    }
    row.variableControlChildInstances.Clear();
    row.variableControlChildKinds.Clear();
    row.variableControlChildEpochs.Clear();
    row.variableControlLeafInstances.Clear();
    row.variableControlLeafEpochs.Clear();
    std::ranges::fill(row.variableControlInitialArms.ValuesView(), TimelineArmToken{});
    std::ranges::fill(row.VariablePayload().variableControlMemberWeights.Children(), EngineVariableMemberWeights::ChildWeight{});
    row.variableControlDiscreteHasZeroWorkCompletion = false;
    row.variableControlDiscreteZeroWorkCompletionFrame = 0;
    row.variableControlContinuousLogicalOrdinals.Clear();
    row.variableControlContinuousLogicalCompletionFrames.Clear();
    row.variableControlContinuousLogicalCompleted.Clear();
    row.variableControlContinuousLogicalCount = 0;
    row.variableControlDiscreteMemberCount = counts[0];
    row.variableControlInitialDiscreteMemberCount = child.pendingVariableReplacementControls[0].nativeMemberCount;
    row.variableControlContinuousMemberCount = counts[1];
    row.variableControlInitialContinuousMemberCount = child.pendingVariableReplacementControls[1].nativeMemberCount;
    row.variableControlInitialArms.continuousOffset = row.variableControlInitialDiscreteMemberCount;
    row.variableControlChildWeightCount = 0;
    row.variableControlChildCount = child.pendingVariableReplacementTopCount;
    row.variableControlNestedChildCount = child.variableControlChildCount;
    std::ranges::fill(row.variableControlContainers, EngineVariableTreeStorage::Instance{});
    row.variableControlNestedContainerCount = child.variableControlNestedFrontierCount;
    row.variableControlNestedVariableControlCount = child.variableControlNestedVariableControlCount;
    for (std::uint32_t index = 0; index < child.variableControlNestedVariableControlCount; ++index) {
        auto* service = ResolvePlayableService(child.variableControlNestedServices[index]);
        if (service == nullptr) { RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE); return false; }
        row.variableControlControllers[index].service = child.variableControlNestedServices[index];
        row.variableControlControllers[index].instance = service->variableControlInstance;
        row.variableControlControllers[index].decision = child.variableControlNestedDecisionContinuous[index]
            ? service->variableControlContinuousDecision : service->variableControlDiscreteDecision;
        row.variableControlControllers[index].continuous = child.variableControlNestedDecisionContinuous[index];
        row.variableControlControllers[index].selectedOrdinal = child.variableControlNestedSelectedChildOrdinals[index];
        row.variableControlControllers[index].continuationOrdinal = child.variableControlNestedContinuationOrdinals[index];
        service->immediateLane = attempt.lane;
        service->schedule.entryAnchorFrame = anchor;
    }
    for (std::uint32_t index = 2; index < child.pendingVariableReplacementControlCount; ++index) {
        const auto& control = child.pendingVariableReplacementControls[index];
        auto* service = ResolvePlayableService(control.service);
        if (service == nullptr) { RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE); return false; }
        const auto& native = child.pendingVariableReplacementGroups[index + 1u];
        const PreparedGroupToken pages{static_cast<std::uint32_t>(native.committedRow), native.rowClaimGeneration};
        if (control.side == VariableControlSide::Discrete) {
            service->variableControlDiscreteArmGroup = control.armGroup;
            service->variableControlDiscretePages = pages;
            service->variableControlDiscreteDecisionCommitted = child.pendingVariableReplacementEntry.sideCommitted[index];
            service->InitialLaneDiscreteGroup() = native;
            service->variableControlInitialDiscreteMemberCount = control.nativeMemberCount;
            service->variableControlInitialArms.continuousOffset = control.nativeMemberCount;
        } else {
            service->variableControlContinuousArmGroup = control.armGroup;
            service->variableControlContinuousPages = pages;
            service->variableControlContinuousDecisionCommitted = child.pendingVariableReplacementEntry.sideCommitted[index];
            service->InitialLaneContinuousGroup() = native;
            service->variableControlInitialContinuousMemberCount = control.nativeMemberCount;
        }
    }
    for (std::uint32_t index = 0; index < child.variableControlChildCount; ++index) {
        const auto& instance = child.variableControlChildren[index];
        row.variableControlChildInstances[index] = instance.Handle();
        row.variableControlChildKinds[index] = child.variableControlChildKinds[index];
        row.variableControlChildEpochs[index] = instance.ScheduleEpoch();
    }
    for (std::uint32_t index = 0; index < child.variableControlNestedFrontierCount; ++index) {
        const auto& instance = child.variableControlChildren[child.variableControlNestedParentIndices[index]];
        row.variableControlContainers[index].handle = instance.Handle();
        row.variableControlContainers[index].epoch = instance.ScheduleEpoch();
    }
    row.scheduleLeafCount = child.voiceStartCount;
    row.pendingFutureCount = child.voiceStartCount;
    row.variableControlDiscreteSilent = row.variableControlDiscreteBank.Valid();
    row.variableControlDiscreteCurrentChildOrdinal = 0;
    row.capturedVoice = {};
    row.usesCapturedVoice = false;
    row.leaf = {};
    row.arm = {};
    row.renderHandle = 0;
    row.releaseObserver = {};
    row.activeLeafInstance = 0;
    row.variableControlDiscreteArmGroup = child.pendingVariableReplacementEntry.sideGroups[0];
    row.variableControlContinuousArmGroup = child.pendingVariableReplacementEntry.sideGroups[1];
    row.variableControlDiscreteDecisionCommitted = child.pendingVariableReplacementEntry.sideCommitted[0];
    row.variableControlContinuousDecisionCommitted = child.pendingVariableReplacementEntry.sideCommitted[1];
    row.InitialLaneDiscreteGroup() = child.pendingVariableReplacementGroups[1];
    row.InitialLaneContinuousGroup() = child.pendingVariableReplacementGroups[2];
    row.variableControlDiscretePages = {static_cast<std::uint32_t>(row.InitialLaneDiscreteGroup().committedRow),
        row.InitialLaneDiscreteGroup().rowClaimGeneration};
    row.variableControlContinuousPages = {static_cast<std::uint32_t>(row.InitialLaneContinuousGroup().committedRow),
        row.InitialLaneContinuousGroup().rowClaimGeneration};
    row.frontierEntry = descriptor.entry;
    row.frontierCoordinatorGroup = child.pendingVariableReplacementEntry.coordinatorGroup;
    row.frontierLifetimeEntry = descriptor.entry;
    row.frontierLifetimePin = std::move(child.pendingVariableReplacementPublicationPin);
    row.immediateLane = attempt.lane;
    row.pendingImmediateEntry = false;
    row.phase = EnginePlayableStartPhase::Filed;
    row.variableControlDiscreteNextEvaluationFrame = shifted(row.variableControlDiscreteNextEvaluationFrame);
    row.VariablePayload().variableControlNextEvaluationFrame = shifted(row.VariablePayload().variableControlNextEvaluationFrame);
    row.startFrame = anchor;
    row.schedule.entryAnchorFrame = anchor;
    row.schedule.eventCount = 0;
    row.schedule.events = nullptr;
    row.runtimeProgram = {};
    row.schedule.runtimeProgram = {};
    for (std::uint32_t index = 0; index < child.pendingVariableReplacementTopCount; ++index) {
        const auto& top = child.pendingVariableReplacementTops[index];
        const auto& instance = child.variableControlChildren[index];
        row.variableControlChildInstances[index] = instance.Handle();
        row.variableControlChildKinds[index] = child.variableControlChildKinds[index];
        row.variableControlChildEpochs[index] = instance.ScheduleEpoch();
        if (top.side == VariableControlSide::Discrete) {
            row.variableControlDiscreteSilent = false;
            row.variableControlDiscreteCurrentChildOrdinal = top.authoredChildOrdinal;
            row.variableControlDiscreteHasZeroWorkCompletion = top.hasLogicalCompletion;
            row.variableControlDiscreteZeroWorkCompletionFrame = top.hasLogicalCompletion
                ? anchor + top.logicalCompletionOffset : 0;
        } else {
            row.VariablePayload().variableControlMemberWeights.Children()[row.variableControlChildWeightCount++] =
                {top.authoredChildOrdinal, top.weight, {}};
            if (top.hasLogicalCompletion) {
                const auto marker = row.variableControlContinuousLogicalCount++;
                row.variableControlContinuousLogicalOrdinals[marker] = top.authoredChildOrdinal;
                row.variableControlContinuousLogicalCompletionFrames[marker] = anchor + top.logicalCompletionOffset;
            }
        }
    }
    RefreshVariableControlZeroWorkCompletion(row);
    for (std::uint32_t index = 0; index < child.voiceStartCount; ++index) {
        const auto& leaf = child.pendingVariableReplacementLeaves[index];
        const auto& start = child.voiceStarts[index];
        const auto side = leaf.side == VariableControlSide::Discrete ? 0u : 1u;
        const auto logicalOffset = side == 0 ? leaf.memberOrdinal
            : row.variableControlContinuousMemberOffset + leaf.memberOrdinal;
        auto reference = leaf.storageReference;
        reference.authoredChildOrdinal = leaf.authoredChildOrdinal;
        if (!SetPlayableMemberReference(bases.member + logicalOffset, reference)) {
            RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
            return false;
        }
        EnginePlayableServiceRow* resource = nullptr;
        std::size_t physicalSlot = 0;
        if (!ResolvePlayableMember(reference, &resource, &physicalSlot)) {
            RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
            return false;
        }
        MutablePlayableMember(physicalSlot).leaf = leaf.leaf;
        if (side != 0) row.VariablePayload().variableControlMemberWeights[leaf.memberOrdinal] = leaf.weight;
        row.variableControlLeafInstances[index] = reference.leaf;
        row.variableControlLeafEpochs[index] = reference.leafEpoch;
        if (leaf.controlIndex == 0u) row.variableControlInitialArms.Discrete()[leaf.nativeMemberOrdinal] = start.arm;
        else if (leaf.controlIndex == 1u)
            row.variableControlInitialArms.Continuous()[leaf.nativeMemberOrdinal] = start.arm;
        else {
            const auto& control = child.pendingVariableReplacementControls[leaf.controlIndex];
            auto* service = ResolvePlayableService(control.service);
            if (service == nullptr) { RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE); return false; }
            if (control.side == VariableControlSide::Discrete)
                service->variableControlInitialArms.Discrete()[leaf.nativeMemberOrdinal] = start.arm;
            else service->variableControlInitialArms.Continuous()[leaf.nativeMemberOrdinal] = start.arm;
        }
        PreparedVariableControlLeafBinding binding{};
        if (!ResolveVariableControlLeafBinding(*this, child.storage.frontierPolicies,
                child.frontierPolicyCount, leaf.frontierPolicyIndex, anchor, &binding)) {
            RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
            return false;
        }
        for (std::uint32_t member = 0; member < binding.memberCount; ++member) {
            const auto& mapping = binding.members[member];
            auto& service = *mapping.owner;
            const auto serviceBases = StorageBasesForRow(*this, service);
            const auto offset = mapping.discrete ? service.variableControlDiscreteMemberCount++
                : service.variableControlContinuousMemberOffset + service.variableControlContinuousMemberCount++;
            auto memberReference = leaf.storageReference;
            memberReference.authoredChildOrdinal = mapping.ordinal;
            if (!SetPlayableMemberReference(serviceBases.member + offset, memberReference)) {
                RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
                return false;
            }
            if (mapping.discrete) {
                service.variableControlDiscreteCurrentChildOrdinal = mapping.ordinal;
                service.variableControlDiscreteSilent = false;
            } else {
                for (std::uint32_t weight = 0; weight < binding.weightCount; ++weight)
                    if (binding.weights[weight].owner.instance == service.ownerInstance)
                        service.VariablePayload().variableControlMemberWeights[service.variableControlContinuousMemberCount - 1u] =
                            binding.weights[weight].segment;
            }
            const auto serviceLeaf = service.scheduleLeafCount++;
            service.variableControlLeafInstances[serviceLeaf] = leaf.storageReference.leaf;
            service.variableControlLeafEpochs[serviceLeaf] = leaf.storageReference.leafEpoch;
            ++service.pendingFutureCount;
            if (serviceLeaf == 0) {
                service.leaf = leaf.leaf;
                service.arm = start.arm;
                service.renderHandle = start.renderHandle;
                service.releaseObserver = start.releaseObserver;
                service.activeLeafInstance = leaf.storageReference.leaf;
            }
        }
        if (index == 0) {
            row.leaf = leaf.leaf;
            row.arm = start.arm;
            row.renderHandle = start.renderHandle;
            row.releaseObserver = start.releaseObserver;
            row.activeLeafInstance = reference.leaf;
        }
    }
    for (std::uint32_t index = 0; index < child.frontierServiceCount; ++index) {
        auto* service = ResolvePlayableService(child.storage.frontierServices[index].service);
        if (service == nullptr || !playablePartitions.Publish(service->partition, service->identity)) {
            RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
            return false;
        }
        service->actionPrepared = false;
        service->pendingImmediateEntry = false;
        service->phase = service->zeroWorkMarker ? EnginePlayableStartPhase::Started
            : service->frontierChildService.Valid() ? EnginePlayableStartPhase::Filed
                : EnginePlayableStartPhase::AwaitingArmAck;
        service->controlLifecycle = PlayableControlLifecycle::Preparing;
    }
    for (std::uint32_t index = 0; index < child.variableControlNestedVariableControlCount; ++index) {
        auto* service = ResolvePlayableService(child.variableControlNestedServices[index]);
        if (service == nullptr || !playablePartitions.Publish(service->partition, service->identity)) {
            RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
            return false;
        }
        service->actionPrepared = false;
        service->pendingImmediateEntry = false;
        // PrepareEntryBoundGroupPublication assigned ACK and Arm publication to
        // the exact Source installation; this service only observes its outcome.
        service->phase = EnginePlayableStartPhase::Filed;
        service->controlLifecycle = PlayableControlLifecycle::Preparing;
    }
    child.storage.phase = EngineFrontierAttemptPhase::Published;
    const bool entryReadCommitted = variables.CommitFrontierEntryReadUse(group.cut, activation, groups);
    assert(entryReadCommitted);
    if (!entryReadCommitted) { RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE); return false; }
    for (std::uint32_t index = 0; index < child.voiceStartCount; ++index) {
        auto& use = child.voiceStarts[index].initialVariableReadUse;
        const bool committed = variables.CommitTimelineReadUse(use);
        assert(committed);
        if (!committed) { RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE); return false; }
        use = {};
    }
    for (std::uint32_t index = 0; index < child.pendingVariableReplacementTopology.nodeCount; ++index)
        child.pendingVariableReplacementTopology.nodes[index].original.Release();
    return true;
}

bool Engine::PublishPendingVariableGroupReplacement(EngineActionPlayScratch& producer,
    EngineImmediateEntryAttempt& attempt, PrivateImmediateLanePlacementProof& placement) noexcept {
    if (attempt.privateVcProducerCount != 0 ||
        !PreparePendingVariableGroupInstallationPublication(producer, attempt, placement)) return false;
    auto& group = *OriginalPendingVariableGroupForReprepare(producer, attempt);
    auto& child = *FindFrontierAttempt(*this, group.reprepare_.replacementChildren);
    const auto descriptor = child.frontierDescriptor;
    const auto anchor = descriptor.order.executeFrame;
    auto& row = *producer.row;
    if (!immediateActionLane.PinGroups(attempt.lane, timelinePool, decisions, config.maxScheduleGroupHeadersPerPage) ||
        !immediateActionLane.PinArms(attempt.lane, timelineArms)) return false;
    if (privateInitialVcLaneTransferHookForTest != nullptr)
        privateInitialVcLaneTransferHookForTest(*this, child, 6, privateInitialVcLaneTransferContextForTest);
    placement.Release();
    PendingPrivateVcRootPublicationProof publication(*this);
    auto* preparedChild = &child;
    PendingSelectionCensusPublication selection(*this, attempt);
    if (!ProvePendingVariableReplacementPublication(*this, attempt, &preparedChild, 1, publication) ||
        !selection.Prepare() ||
        !TransferPendingVariableGroupReplacementPublication(producer, child, group, attempt,
            initialRootActivationPublicationProofs[0], publication.groups)) return false;
    // Installation can consume the Head immediately; its grouped lease must already be Ready.
    ApplyPendingPrivateVcRootGroupPublication(publication);
    attempt.producerSlot = UINT32_MAX;
    attempt.producerGeneration = 0;
    ClearPrivateImmediateVcProducerChain(attempt);
    if (child.pendingVariableReplacementCommandCount != 0)
        PublishVoiceCommandBatch(*this, &child.directCommandReservation,
            {actionPlayCommandScratch.data(), child.pendingVariableReplacementCommandCount});
    child.directCommandsReserved = false;
    group.reprepare_.replacementChildren = {};
    if (privateInitialVcLaneTransferHookForTest != nullptr)
        privateInitialVcLaneTransferHookForTest(*this, child, 7, privateInitialVcLaneTransferContextForTest);
    ApplyPendingPrivateVcRootLanePublication(publication);
    attempt.producerAbortFullyPrivate = false;
    attempt.producerAbortPartialArmPublished = false;
    if (!selection.Apply()) { RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE); return false; }
    PublishMonitorPendingCensusSelections(*this, attempt);
    PublishMonitorPendingInitialSelections(*this, producer);
    // Original group registrations remain in the engine until ordinary retirement.
    std::fill(child.pendingVariableReplacementGroups.begin(), child.pendingVariableReplacementGroups.end(),
        ScheduleGroupSliceIdentity{});
    for (auto& side : child.pendingVariableReplacementSideLifetimes) side.Release();
    child.storage.phase = EngineFrontierAttemptPhase::Free;
    attempt.entryQuantum = anchor / config.blockFrames;
    attempt.entryEventCount = descriptor.expectedEntryEventCount;
    attempt.producerSlot = UINT32_MAX;
    attempt.producerGeneration = 0;
    ClearPrivateImmediateVcProducerChain(attempt);
    producer.storage.phase = ClosePendingVariableGroupsForAttempt(producer.storage)
        ? EngineFrontierAttemptPhase::Free : EngineFrontierAttemptPhase::PublishedGroupReclaim;
    RebasePendingImmediateStopIntents(*this, row);
    return true;
}

bool Engine::PublishRegisteredPendingVariableCohortReplacement(EngineImmediateEntryAttempt& attempt,
    PrivateImmediateLanePlacementProof& placement) noexcept {
    using Initial = OriginalPendingVariableGroupHolder::InitialReprepare;
    auto* head = FindFrontierAttempt(*this, attempt.privateVcProducerHead);
    if (head == nullptr ||
        !MatchesRegisteredPendingVariableCohortReprepare(*head, attempt)) return false;
    auto& owner = acceptedPendingVariableGroups[head->row->identity.slot];
    if (!owner.nativeRuntimeBacking) return false;
    auto& root = owner.reprepare_;
    if (root.replacementCommandCount == 0 ? root.replacementCommandsReserved || preparedVoiceCommandBatchProof.Valid()
        : !root.replacementCommandsReserved || !commands.PreparedBatchMatches(preparedVoiceCommandBatchProof,
            &root.replacementCommandReservation, root.replacementCommandCount)) return false;
    const auto count = attempt.privateVcProducerCount;
    const auto eventCount = root.replacementDemand.events;
    auto& producers = owner.nativeRuntimeBacking->publicationProducers;
    auto& children = owner.nativeRuntimeBacking->publicationChildren;
    auto& groups = owner.nativeRuntimeBacking->publicationOwners;
    if (count > producers.size() || count > children.size() || count > groups.size()) return false;
    std::fill_n(children.begin(), count, nullptr);
    auto token = attempt.privateVcProducerHead;
    std::uint64_t anchor = 0;
    std::uint32_t active = 0;
    for (std::uint32_t index = 0; index < count; ++index) {
        auto* producer = FindFrontierAttempt(*this, token);
        if (producer == nullptr || !MatchesRegisteredPendingVariableCohortReprepare(*producer, attempt)) return false;
        auto& group = acceptedPendingVariableGroups[producer->row->identity.slot];
        producers[index] = producer;
        groups[index] = &group;
        if (producer->row->pendingCancellationIntent != 0) {
            if (group.reprepare_.replacementChildren.Valid()) return false;
        } else {
            if (!PreparePendingVariableGroupInstallationPublication(*producer, attempt, placement)) return false;
            auto* child = FindFrontierAttempt(*this, group.reprepare_.replacementChildren);
            if (child == nullptr || !MatchesPendingVariableReplacementLane(*child, *producer, attempt)) return false;
            const auto childAnchor = child->frontierDescriptor.order.executeFrame;
            if (active++ != 0 && anchor != childAnchor) return false;
            anchor = childAnchor;
            children[index] = child;
        }
        token = group.reprepare_.cohortNext;
    }
    if (token.Valid() || active == 0 || eventCount == 0) return false;
    // Every placed event and native registration belongs to exactly one prepared child.
    for (std::uint32_t ordinal = 0; ordinal < eventCount; ++ordinal) {
        ImmediateLaneEvent event{};
        if (!immediateActionLane.CapturePrivatePlacedEvent(placement, ordinal, &event)) return false;
        std::uint32_t matches = 0;
        for (std::uint32_t index = 0; index < count; ++index)
            if (children[index] != nullptr) {
                matches += event.event.frontier.entry == children[index]->frontierDescriptor.entry;
                for (std::uint32_t queue = 0; queue < children[index]->pendingVariableReplacementQueueLaneCount; ++queue) {
                    const auto& owned = children[index]->pendingVariableReplacementQueueLanes[queue];
                    auto borrowed = BorrowQueueLaneRecord(*this, owned.continuation, owned.recordIndex);
                    if (!borrowed) return false;
                    matches += event.event.frontier.entry == borrowed->descriptor.entry;
                }
            }
        if (matches != 1) return false;
    }
    auto& census = initialQueueLaneGroupsScratch;
    const auto nativeCount = timelinePool.CaptureLiveImmediateLaneCohortGroups(attempt.root, census.data(), census.size());
    if (nativeCount > census.size() || nativeCount != root.replacementDemand.groups) return false;
    for (std::size_t native = 0; native < nativeCount; ++native) {
        const auto& identity = census[native].identity;
        std::uint32_t matches = 0;
        for (std::uint32_t index = 0; index < count; ++index)
            if (children[index] != nullptr)
                matches += static_cast<std::uint32_t>(std::count(children[index]->pendingVariableReplacementGroups.begin(),
                    children[index]->pendingVariableReplacementGroups.end(), identity));
        if (matches != 1 || identity.committedRow >= originalQueueGroupHolders.size() ||
            !timelinePool.IsOriginalQueueFutureGroupRegistrationFor(
                originalQueueGroupHolders[identity.committedRow], identity, attempt.root)) return false;
    }
    if (!immediateActionLane.PinGroups(attempt.lane, timelinePool, decisions, config.maxScheduleGroupHeadersPerPage) ||
        !immediateActionLane.PinArms(attempt.lane, timelineArms)) return false;

    auto* firstChild = *std::find_if(children.begin(), children.begin() + count,
        [](const auto* child) { return child != nullptr; });
    if (privateInitialVcLaneTransferHookForTest != nullptr)
        privateInitialVcLaneTransferHookForTest(*this, *firstChild, 6, privateInitialVcLaneTransferContextForTest);
    placement.Release();
    PendingPrivateVcRootPublicationProof publication(*this);
    if (!ProvePendingVariableReplacementPublication(*this, attempt, children.data(), count, publication)) return false;
    PendingSelectionCensusPublication selection(*this, attempt);
    if (!selection.Prepare()) return false;
    // Preflight has proved every transfer. This uninterrupted section cannot use private rollback.
    std::uint32_t activationIndex = 0;
    for (std::uint32_t index = 0; index < count; ++index) {
        if (children[index] != nullptr) {
            if (!TransferPendingVariableGroupReplacementPublication(*producers[index], *children[index], *groups[index], attempt,
                    initialRootActivationPublicationProofs[activationIndex++], publication.groups)) {
                RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
                return false;
            }
            activationIndex += children[index]->pendingVariableReplacementQueueLaneCount;
        }
    }
    ApplyPendingPrivateVcRootGroupPublication(publication);
    if (root.replacementCommandCount != 0)
        PublishVoiceCommandBatch(*this, &root.replacementCommandReservation,
            {actionPlayCommandScratch.data(), root.replacementCommandCount});
    root.replacementCommandsReserved = false;
    root.replacementCommandCount = 0;
    root.replacementLane = {};
    root.replacementDemand = {};
    if (privateInitialVcLaneTransferHookForTest != nullptr)
        privateInitialVcLaneTransferHookForTest(*this, *firstChild, 7, privateInitialVcLaneTransferContextForTest);
    ApplyPendingPrivateVcRootLanePublication(publication);
    attempt.producerAbortFullyPrivate = false;
    attempt.producerAbortPartialArmPublished = false;
    if (!selection.Apply()) { RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE); return false; }
    PublishMonitorPendingCensusSelections(*this, attempt);
    for (std::uint32_t index = 0; index < count; ++index)
        PublishMonitorPendingInitialSelections(*this, *producers[index]);
    // Head publication transfers all children. Original holders close through ordinary reclaim, head last.
    for (std::uint32_t index = 0; index < count; ++index) {
        auto& issued = groups[index]->reprepare_;
        issued.replacementChildren = {};
        issued.cohortPhase = Initial::CohortPhase::Closing;
        if (auto* child = children[index]) {
            std::fill(child->pendingVariableReplacementGroups.begin(), child->pendingVariableReplacementGroups.end(),
                ScheduleGroupSliceIdentity{});
            for (auto& side : child->pendingVariableReplacementSideLifetimes) side.Release();
            child->storage.phase = EngineFrontierAttemptPhase::Free;
            RebasePendingImmediateStopIntents(*this, *producers[index]->row);
        }
    }
    attempt.entryQuantum = anchor / config.blockFrames;
    attempt.entryEventCount = eventCount;
    attempt.producerSlot = UINT32_MAX;
    attempt.producerGeneration = 0;
    ClearPrivateImmediateVcProducerChain(attempt);
    for (std::uint32_t index = 0; index < count; ++index)
        producers[index]->storage.phase = ClosePendingVariableGroupsForAttempt(producers[index]->storage)
            ? EngineFrontierAttemptPhase::Free : EngineFrontierAttemptPhase::PublishedGroupReclaim;
    return true;
}

bool Engine::OwnsPrivatePendingVariableReplacementSourceTerminal(
    SourceTerminalToken token, const SourceTerminalRecord& source) noexcept {
    if (sourceTerminals.Resolve(token) != &source) return false;
    auto* resource = ResolveSourceResourceOwner(source.resourceOwner);
    if (resource == nullptr || source.controller != resource->rootInstance) return false;
    OriginalPendingVariableGroupHolder* owned = nullptr;
    auto* controller = resource;
    for (std::size_t depth = 0; controller != nullptr && depth < playableServices.size(); ++depth) {
        if ((controller->identity.slot < acceptedPendingVariableGroups.size())) {
            auto& candidate = acceptedPendingVariableGroups[controller->identity.slot];
            if (candidate.engine == this && candidate.reference.token == controller->identity &&
                candidate.reprepare_.engine == this && candidate.reprepare_.replacementChildren.Valid()) {
                owned = &candidate;
                break;
            }
        }
        if (!controller->parentService.Valid()) break;
        auto* parent = ResolvePlayableService(controller->parentService);
        if (parent == nullptr || !IsPlayableServiceDescendant(*this, *resource, *parent)) return false;
        controller = parent;
    }
    if (owned == nullptr) return false;
    auto& group = *owned;
    const auto* attempt = group.reprepare_.attempt;
    if (attempt == nullptr || !OwnsImmediateEntryAttemptStorage(*attempt) || !attempt->active ||
        group.reprepare_.engine != this) return false;
    const auto* child = FindFrontierAttempt(*this, group.reprepare_.replacementChildren);
    if (child == nullptr || !actionPlayScratch.IsConstructed(child->pendingVariableReplacementProducer.slot)) return false;
    auto& producer = actionPlayScratch[child->pendingVariableReplacementProducer.slot];
    const auto& original = producer.storage.originalPendingVariableProducer;
    // Ownership survives Stop; admission to a new replacement does not.
    if (producer.row == nullptr || !MatchesPendingVariableReplacementProducer(*child, producer, *attempt) ||
        group.engine != this || !group.accepted || !group.cut.Valid() || !group.producer.Valid() ||
        group.producer.original_ != &original || group.producer.marker_ != original.marker_ ||
        original.engine_ != this || original.storage_ != &producer.storage ||
        original.storageGeneration_ != producer.storage.generation || original.service_ != producer.row ||
        original.invocation_ != producer.row->invocation ||
        group.reprepare_.engine != this || group.reprepare_.storage != &producer.storage ||
        group.reprepare_.storageGeneration != producer.storage.generation ||
        group.reprepare_.attemptGeneration != attempt->generation ||
        group.reprepare_.producerMarker != original.marker_ || group.reprepare_.cut != group.cut ||
        !group.ReprepareReady() || !MatchesOriginalPlayableServiceLifetime(group.service) ||
        group.reference.token != producer.row->identity || group.reference.owner != producer.row->ownerInstance ||
        group.reference.epoch != producer.row->ownerEpoch ||
        group.reference.invocationGeneration != producer.row->invocationGeneration ||
        &resource->Invocation() != &producer.row->Invocation() ||
        !IsPlayableServiceDescendant(*this, *resource, *producer.row)) return false;
    if (child->pendingVariableReplacementService.token != group.reference.token ||
        child->pendingVariableReplacementService.owner != group.reference.owner ||
        child->pendingVariableReplacementService.epoch != group.reference.epoch ||
        child->pendingVariableReplacementService.invocationGeneration != group.reference.invocationGeneration ||
        child->pendingVariableReplacementCut != group.cut ||
        !MatchesPendingVariableReplacementProducer(*child, producer, *attempt) ||
        child->voiceStartCount > child->voiceStarts.size() ||
        child->voiceStartCount != child->pendingVariableReplacementLeafCount ||
        !child->pendingVariableReplacementTopology.sealed ||
        (child->storage.phase != EngineFrontierAttemptPhase::PendingVariableChildren &&
         child->storage.phase != EngineFrontierAttemptPhase::PendingVariableChildrenSourcesCommitting &&
         child->storage.phase != EngineFrontierAttemptPhase::PendingVariableChildrenSourcesPrivateCommitted &&
         child->storage.phase != EngineFrontierAttemptPhase::PendingVariableChildrenCancelPending)) return false;
    for (std::uint32_t index = 0; index < child->voiceStartCount; ++index) {
        const auto& start = child->voiceStarts[index];
        const auto& leaf = child->pendingVariableReplacementLeaves[index];
        const auto& owner = child->voiceStarts.Owners()[index];
        if (start.sourceTerminal.slot == token.slot && start.sourceTerminal.generation == token.generation &&
            owner.engine == this && owner.token == &start && source.render == start.renderHandle &&
            source.release.slot == start.releaseObserver.slot &&
            source.release.targetSequence == start.releaseObserver.targetSequence &&
            source.leaf == child->variableControlLeafHandles[index] &&
            MatchesPendingVariableReplacementLeafOrigin(*child, index) &&
            source.leaf == leaf.storageReference.leaf &&
            source.acceptedEpoch == leaf.storageReference.leafEpoch &&
            MatchesPendingVariableReplacementMemberStorage(*child, index)) return true;
    }
    return false;
}

bool Engine::CanCancelPendingVariableReplacementVoiceOwner(
    const EngineActionPlayScratch::PreparedTimelineVoiceOwnerContext& owner) noexcept {
    for (std::size_t slot = 0; slot < actionPlayScratch.size(); ++slot) {
        if (!actionPlayScratch.IsConstructed(static_cast<std::uint32_t>(slot))) continue;
        const auto& child = actionPlayScratch[slot];
        if (!child.pendingVariableReplacementCut.Valid() || !child.pendingVariableReplacementService.token.Valid()) continue;
        for (std::uint32_t index = 0; index < child.voiceStartCount; ++index) {
            if (&child.voiceStarts.Owners()[index] != &owner) continue;
            const auto service = child.pendingVariableReplacementService.token;
            if ((service.slot >= acceptedPendingVariableGroups.size())) return false;
            const auto& group = acceptedPendingVariableGroups[service.slot];
            const auto* attempt = group.reprepare_.attempt;
            return owner.engine == this && owner.token == &child.voiceStarts[index] &&
                group.engine == this && group.accepted && group.reference.token == service &&
                group.reference.owner == child.pendingVariableReplacementService.owner &&
                group.reference.epoch == child.pendingVariableReplacementService.epoch &&
                group.reference.invocationGeneration == child.pendingVariableReplacementService.invocationGeneration &&
                group.reprepare_.replacementChildren.slot == slot &&
                group.reprepare_.replacementChildren.generation == child.storage.generation &&
                actionPlayScratch.IsConstructed(child.pendingVariableReplacementProducer.slot) &&
                group.reprepare_.storage == &actionPlayScratch[child.pendingVariableReplacementProducer.slot].storage &&
                group.reprepare_.storageGeneration == child.pendingVariableReplacementProducer.generation &&
                group.reprepare_.cut == child.pendingVariableReplacementCut && attempt != nullptr &&
                OwnsImmediateEntryAttemptStorage(*attempt) &&
                attempt->generation == child.pendingVariableReplacementEntryGeneration &&
                child.storage.phase == EngineFrontierAttemptPhase::PendingVariableChildrenCancelPending &&
                !child.pendingVariableReplacementLane.Valid() && !child.pendingVariableReplacementCoordinator.Valid() &&
                !child.directCommandsReserved && !preparedVoiceCommandBatchProof.Valid() &&
                std::none_of(child.pendingVariableReplacementGroups.begin(), child.pendingVariableReplacementGroups.end(),
                    [](const auto& native) { return native.Valid(); });
        }
    }
    return true;
}

const EngineActionPlayScratch* Engine::OriginalCancelledPendingVariableGroupChildren(
    EngineActionPlayScratch& producer, const EngineImmediateEntryAttempt& attempt) noexcept {
    if (!OwnsImmediateEntryAttemptStorage(attempt) || !attempt.active ||
        (attempt.privateVcProducerCount != 0 ? !MatchesRegisteredPendingVariableCohortReprepare(producer, attempt) :
            !actionPlayScratch.IsConstructed(attempt.producerSlot) || &actionPlayScratch[attempt.producerSlot] != &producer ||
            producer.storage.generation != attempt.producerGeneration) || producer.row == nullptr ||
        (producer.row->identity.slot >= acceptedPendingVariableGroups.size())) return nullptr;
    const auto* group = &acceptedPendingVariableGroups[producer.row->identity.slot];
    const auto& issued = group->reprepare_;
    if (group->engine != this || !group->accepted || !group->producer.Valid() || !group->ReprepareReady() ||
        issued.engine != this || issued.storage != &producer.storage || issued.attempt != &attempt ||
        issued.storageGeneration != producer.storage.generation || issued.attemptGeneration != attempt.generation ||
        issued.producerMarker != producer.storage.originalPendingVariableProducer.marker_ || issued.cut != group->cut ||
        group->reference.token != producer.row->identity ||
        !MatchesOriginalPlayableServiceLifetime(group->service)) return nullptr;
    const auto* child = FindFrontierAttempt(*this, group->reprepare_.replacementChildren);
    if (child == nullptr || child->storage.phase != EngineFrontierAttemptPhase::PendingVariableChildrenCancelPending ||
        child->row != nullptr || child->pendingVariableReplacementCut != group->cut ||
        !MatchesPendingVariableReplacementProducer(*child, producer, attempt) ||
        child->pendingVariableReplacementLane.Valid() || child->pendingVariableReplacementCoordinator.Valid() ||
        child->directCommandsReserved || preparedVoiceCommandBatchProof.Valid() ||
        std::any_of(child->pendingVariableReplacementGroups.begin(), child->pendingVariableReplacementGroups.end(),
            [](const auto& nativeGroup) { return nativeGroup.Valid(); }) ||
        std::any_of(child->pendingVariableReplacementSideLifetimes.begin(), child->pendingVariableReplacementSideLifetimes.end(),
            [](const auto& lifetime) { return lifetime.Valid(); })) return nullptr;
    for (std::uint32_t index = 0; index < child->voiceStartCount; ++index)
        if (child->voiceStarts[index].prepared || child->voiceStarts[index].initialVariableReadUse.Valid()) return nullptr;
    for (std::uint32_t index = 0; index < child->variableControlChildCount; ++index)
        if (child->variableControlChildren[index].Valid()) return nullptr;
    for (std::uint32_t index = 0; index < child->variableControlLeafChildCount; ++index)
        if (child->variableControlLeafChildren[index].Valid()) return nullptr;
    for (std::uint32_t index = 0; index < child->pendingVariableReplacementTopology.nodeCount; ++index)
        if (child->pendingVariableReplacementTopology.nodes[index].original.Valid()) return nullptr;
    return child;
}

} // namespace harken
