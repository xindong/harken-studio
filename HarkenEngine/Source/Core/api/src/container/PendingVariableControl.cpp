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
#include "../action/ActionPublication.h"
#include "../action/EntryOwnership.h"
#include "ContainerSelection.h"
#include "PendingVariableControl.h"
#include "QueueContinuation.h"
#include "QueueResources.h"
#include "VariableControlInitial.h"
#include "../playback/PlaybackCancellation.h"
#include "../playback/PlaybackOperations.h"
#include "../playback/PlaybackPreparation.h"
#include "../playback/PlaybackTemplates.h"
#include "../playback/PlaybackTypes.h"
#include "../playback/StartPublication.h"
#include "../playback/VoicePublication.h"

namespace harken_api {

bool DeclarePendingPrivateVcLaneMember(harken::Engine& engine,
    harken::EngineActionPlayScratch& scratch,
    harken::EngineImmediateEntryAttempt& attempt,
    harken::ImmediateLaneMemberManifest member) noexcept {
    if (member.group.committedRow >= engine.originalQueueGroupHolders.size()) return false;
    const auto& original = engine.originalQueueGroupHolders[member.group.committedRow];
    harken::OriginalQueueFutureGroupScope scope{};
    if (original.Identity() != member.group ||
        !original.CaptureOriginalScope(engine.timelinePool, engine.timelineArms, &scope) ||
        scope.cohortRoot != attempt.root || scope.provisionalAnchorFrame != attempt.initialEntryFrame ||
        scope.input.members == nullptr) return false;
    std::uint16_t position = UINT16_MAX;
    for (std::uint16_t index = 0; index < scope.input.memberCount; ++index) {
        if (!harken::Engine::SameOriginalSingleArm(scope.input.members[index], member.arm)) continue;
        if (position != UINT16_MAX) return false;
        position = index;
    }
    if (position == UINT16_MAX || (member.memberIndex != UINT16_MAX && member.memberIndex != position)) return false;
    member.memberIndex = position;
    auto& held = scratch.privateInitialVcPageCohort;
    if (!held.laneAcceptedOriginals) return engine.immediateActionLane.DeclareMember(attempt.lane, member);
    if (held.laneMembersDeclared || held.laneMemberCount >= held.laneMemberManifests.size()) return false;
    std::uint32_t ordinal = UINT32_MAX;
    if (!engine.immediateActionLane.DeclareMember(attempt.lane, member, &ordinal)) return false;
    if (held.laneMemberCount == 0) held.laneFirstMemberOrdinal = ordinal;
    held.laneMemberManifests[held.laneMemberCount++] = member;
    return static_cast<std::uint64_t>(ordinal) + 1u ==
        static_cast<std::uint64_t>(held.laneFirstMemberOrdinal) + held.laneMemberCount;
}

bool DeclarePendingPrivateVcLaneGroup(harken::Engine& engine,
    harken::EngineActionPlayScratch& scratch,
    harken::EngineImmediateEntryAttempt& attempt,
    harken::ScheduleGroupSliceIdentity identity, std::uint64_t relative) noexcept {
    const harken::ImmediateLaneDeclaredGroup schedule{identity, relative};
    auto& held = scratch.privateInitialVcPageCohort;
    auto& groups = scratch.storage.privateInitialVcLaneGroups;
    harken::ImmediateLaneAcceptedPrivateGroup captured{};
    if (held.laneAcceptedOriginals) {
        if (held.laneOwnedGroupCount >= groups.size() || identity.committedRow >= engine.originalQueueGroupHolders.size())
            return false;
        captured.original = &engine.originalQueueGroupHolders[identity.committedRow];
        captured.schedule = schedule;
        if (captured.original->Identity() != identity ||
            !captured.original->CaptureOriginalScope(engine.timelinePool, engine.timelineArms, &captured.scope) ||
            captured.scope.cohortRoot != attempt.root ||
            captured.scope.provisionalAnchorFrame != attempt.initialEntryFrame ||
            relative > UINT64_MAX - attempt.initialEntryFrame ||
            captured.scope.input.executeFrame != attempt.initialEntryFrame + relative) return false;
        for (std::uint32_t index = 0; index < held.laneOwnedGroupCount; ++index)
            if (groups[index].schedule.identity == identity) return false;
    }
    if (!engine.timelinePool.BindImmediateLaneGroupOwner(identity, engine.immediateActionLane,
            attempt.root, attempt.lane.slot, attempt.lane.generation) ||
        !engine.immediateActionLane.DeclareGroup(attempt.lane, schedule)) return false;
    if (held.laneAcceptedOriginals) groups[held.laneOwnedGroupCount++] = captured;
    return true;
}

bool CaptureOriginalQueueTimingOrdinal(const harken::Engine& engine,
    harken::EnginePlayableServiceToken holder, std::uint64_t due,
    std::size_t programCount, std::uint32_t* ordinal) noexcept {
    if (ordinal == nullptr || programCount > engine.initialQueueTimingProgramsScratch.size()) return false;
    bool found = false;
    for (std::size_t programIndex = 0; programIndex < programCount; ++programIndex) {
        const auto& program = engine.initialQueueTimingProgramsScratch[programIndex];
        if (program.frozen == nullptr || program.frozen->events == nullptr ||
            program.frozen->runtimeProgram.program == nullptr ||
            program.frozen->runtimeProgram.program->payloads == nullptr ||
            program.eventCount != program.frozen->eventCount ||
            program.firstEvent > engine.initialQueueTimingEventsScratch.size() ||
            program.eventCount > engine.initialQueueTimingEventsScratch.size() - program.firstEvent)
            return false;
        for (std::uint32_t eventIndex = 0; eventIndex < program.eventCount; ++eventIndex) {
            const auto& event = engine.initialQueueTimingEventsScratch[program.firstEvent + eventIndex];
            if (event.holder != holder || event.newExecuteFrame != due) continue;
            if (event.programIndex != programIndex ||
                event.frozen != &program.frozen->events[eventIndex] ||
                !harken::OriginalSourceSubmissionRegistry::SameToken(event.frozen->armToken, program.arm) ||
                event.frozen->payload >= program.frozen->runtimeProgram.program->payloadCount ||
                event.payload != &program.frozen->runtimeProgram.program->payloads[event.frozen->payload] ||
                event.frozen->executionOrdinal == UINT32_MAX ||
                (found && *ordinal != event.frozen->executionOrdinal)) return false;
            *ordinal = event.frozen->executionOrdinal;
            found = true;
        }
    }
    return found;
}

bool CapturePendingVariableQueueTimingOrdinal(const harken::EnginePlayableServiceRow& holder,
    std::uint64_t due, std::uint32_t* ordinal) noexcept {
    const auto* bank = holder.QueueFiling().queueSuccessorProgramBank;
    if (ordinal == nullptr || bank == nullptr || !bank->occupied || bank->published ||
        bank->programCount > bank->schedules.size() || bank->eventCount > bank->events.size()) return false;
    std::uint32_t eventBase = 0;
    bool found = false;
    for (std::uint32_t index = 0; index < bank->programCount; ++index) {
        const auto& schedule = bank->schedules[index];
        const auto& runtime = bank->runtimes[index];
        if (eventBase > bank->eventCount || schedule.eventCount == 0 ||
            schedule.eventCount > bank->eventCount - eventBase ||
            schedule.events != &bank->events[eventBase] || schedule.runtimeProgram.program != &runtime ||
            schedule.runtimeProgram.programGeneration != runtime.generation ||
            runtime.payloads != &bank->payloads[eventBase] || runtime.payloadCount != schedule.eventCount)
            return false;
        for (std::uint32_t eventIndex = 0; eventIndex < schedule.eventCount; ++eventIndex) {
            const auto& event = schedule.events[eventIndex];
            if (event.frameOffsetFromEntry < 0 ||
                static_cast<std::uint64_t>(event.frameOffsetFromEntry) > UINT64_MAX - schedule.entryAnchorFrame ||
                event.payload >= runtime.payloadCount ||
                !harken::OriginalSourceSubmissionRegistry::SameToken(event.armToken, schedule.armToken)) return false;
            if (schedule.entryAnchorFrame + static_cast<std::uint64_t>(event.frameOffsetFromEntry) != due) continue;
            if (event.executionOrdinal == UINT32_MAX || (found && *ordinal != event.executionOrdinal)) return false;
            *ordinal = event.executionOrdinal;
            found = true;
        }
        eventBase += schedule.eventCount;
    }
    return found && eventBase == bank->eventCount;
}

bool AppendPendingVariableControlLaneEvents(harken::Engine& engine,
    harken::EnginePlayableServiceRow& row,
    harken::EngineActionPlayScratch& scratch,
    harken::EngineImmediateEntryAttempt& attempt,
    std::uint64_t earliestFrame,
    std::size_t queueMemberCount,
    std::size_t queueProgramCount,
    std::size_t queueEventCount,
    std::size_t queueGroupCount,
    std::uint32_t& eventCount) noexcept {
    if (!attempt.lane.Valid() ||
        scratch.row != &row || !scratch.frontierDescriptor.primary.Exact() ||
        !row.variableControlIndependentFrontier) return false;
    if (queueMemberCount > engine.initialQueueTimingMembersScratch.size() ||
        queueEventCount > engine.initialQueueTimingEventsScratch.size()) return false;
    std::size_t futureMemberCount = 0, continuationCount = 0;
    std::size_t producerQueueEventCount = 0, producerQueueGroupCount = 0;
    const auto timingHolder = [&](harken::EnginePlayableServiceToken token) {
        if (token.slot >= engine.playableServices.size()) return static_cast<harken::EnginePlayableServiceRow*>(nullptr);
        const auto& service = engine.playableServices[token.slot];
        return engine.ResolvePlayableService(token, service.ownerInstance, service.ownerEpoch);
    };
    for (std::size_t index = 0; index < queueMemberCount; ++index) {
        const auto& timing = engine.initialQueueTimingMembersScratch[index];
        const auto* holder = timingHolder(timing.service);
        if (holder == nullptr) return false;
        if (!MatchesPrivateVcProducerService(engine, *holder, row)) continue;
        futureMemberCount += timing.groupCount != 0;
        if (holder->queueFirstContinuationLane) {
            continuationCount += timing.groupCount != 0;
            producerQueueGroupCount += timing.groupCount;
        }
    }
    for (std::size_t index = 0; index < queueEventCount; ++index) {
        const auto* holder = timingHolder(engine.initialQueueTimingEventsScratch[index].holder);
        if (holder == nullptr) return false;
        if (holder->queueFirstContinuationLane && MatchesPrivateVcProducerService(engine, *holder, row))
            ++producerQueueEventCount;
    }
    (void)queueGroupCount;
    auto& storage = scratch.storage;
    auto& descriptor = scratch.frontierDescriptor;
    const auto ownerIdentity = [&](const harken::EnginePlayableServiceRow& service) {
        const auto view = engine.playableInstances.Classify(service.ownerInstance);
        const auto parent = engine.playableInstances.Classify(view.parent);
        harken::PlayableInstanceHandle invocation = 0;
        std::uint64_t invocationEpoch = 0;
        if (!ResolveNativeEntryPublicIdentity(engine, service, &invocation, &invocationEpoch))
            return harken::FrontierOwnerIdentity{};
        return harken::FrontierOwnerIdentity{service.ownerInstance, service.ownerEpoch,
            view.parent, view.parent == 0 ? 0 : parent.scheduleEpoch,
            invocation, invocationEpoch, service.identity.slot, service.identity.generation};
    };
    scratch.initialFrontierSideCount = 0;
    const auto addSide = [&](harken::EnginePlayableServiceRow& service,
                             harken::DecisionToken decision,
                             harken::ArmGroupToken armGroup,
                             harken::ScheduleGroupSliceIdentity group) {
        if (!decision.Valid()) return true;
        if (!MatchesPrivateVcProducerService(engine, service, row) || !group.Exact() || scratch.initialFrontierSideCount >=
                storage.initialFrontierSides.size()) return false;
        const auto index = scratch.initialFrontierSideCount++;
        storage.initialFrontierSides[index] = {
            PlayableServiceReference(service), decision, armGroup, group};
        storage.initialFrontierParticipants[index] = {
            harken::DecisionParticipantKind::Subdecision,
            decision.slot, decision.generation};
        return true;
    };
    const auto addControl = [&](harken::EnginePlayableServiceRow& service) {
        return addSide(service, service.variableControlDiscreteDecision,
                   service.variableControlDiscreteArmGroup,
                   service.InitialLaneDiscreteGroup()) &&
            addSide(service, service.variableControlContinuousDecision,
                   service.variableControlContinuousArmGroup,
                   service.InitialLaneContinuousGroup());
    };
    if (!addControl(row)) return false;
    for (std::uint32_t index = 0;
         index < scratch.variableControlNestedVariableControlCount; ++index) {
        auto* service = engine.ResolvePlayableService(
            scratch.variableControlNestedServices[index]);
        if (service == nullptr || !addControl(*service)) return false;
    }
    auto& events = engine.pendingImmediateLaneEventsScratch;
    const auto firstEntryEvent = eventCount;
    const auto addEvent = [&](const harken::EnginePlayableServiceRow& service,
                              harken::TimelineTransactionProgramRef program,
                              harken::TimelineArmToken arm,
                              harken::ScheduleGroupSliceIdentity group,
                              const harken::EventTemplate* original,
                              std::uint64_t relativeFrame,
                              harken::PlayableInstanceHandle owner,
                              std::uint64_t ownerEpoch) {
        if (eventCount >= events.size() || program.program == nullptr ||
            relativeFrame == UINT64_MAX) return false;
        const auto index = eventCount++;
        auto& lane = events[index];
        lane = {};
        lane.relativeFrame = relativeFrame;
        lane.futureGroupedStart = original != nullptr && relativeFrame != 0;
        auto& event = lane.event;
        event.logicCommitSequence = row.ticket;
        event.executionOrdinal = row.Invocation().actionExecutionOrdinal;
        event.eventIndex = index;
        event.transactionOrdinal = index;
        event.subeventPhase = original == nullptr ? 10u : original->subeventPhase;
        event.rowSequence = index + 1u;
        event.payload = original == nullptr ? 0u : original->payload;
        event.armToken = arm;
        event.frontier.kind = lane.futureGroupedStart
            ? harken::FrontierOperationKind::Dependent
            : harken::FrontierOperationKind::Entry;
        event.frontier.entry = descriptor.entry;
        event.frontier.owner = ownerIdentity(service);
        event.frontier.group = group;
        event.frontier.transport = scratch.continuationTransportEpoch;
        event.frontier.world = descriptor.worldGeneration;
        event.frontier.operationEventCount = 1;
        event.frontier.entryEventOrdinal = index - firstEntryEvent;
        event.transactionId = row.ticket;
        event.program = program;
        event.ownerInstanceHandle = owner;
        event.ownerInstanceScheduleEpoch = ownerEpoch;
        event.frozenTxnValid = true;
        return true;
    };
    const auto* coordinator = engine.decisions.PrepareFrontierControlProgram(
        scratch.frontierCoordinator, storage.generation);
    if (coordinator == nullptr || !addEvent(row,
            {coordinator->generation, coordinator}, {}, descriptor.primary,
            nullptr, 0, row.ownerInstance, row.ownerEpoch)) return false;
    for (std::uint32_t index = 0; index < scratch.initialFrontierSideCount; ++index) {
        const auto& side = storage.initialFrontierSides[index];
        const auto* service = engine.ResolvePlayableService(side.service);
        const auto* program = engine.decisions.PrepareFrontierControlProgram(
            side.decision, storage.generation);
        if (service == nullptr || program == nullptr || !addEvent(*service,
                {program->generation, program}, {}, side.group, nullptr, 0,
                service->ownerInstance, service->ownerEpoch)) return false;
    }
    const auto declareGroup = [&](const harken::ScheduleGroupSliceIdentity& group,
                                  std::uint64_t relative) {
        return DeclarePendingPrivateVcLaneGroup(engine, scratch, attempt, group, relative);
    };
    if (!declareGroup(descriptor.primary, 0)) return false;
    for (std::uint32_t index = 0;
         index < scratch.initialFrontierSideCount; ++index) {
        if (!declareGroup(storage.initialFrontierSides[index].group, 0))
            return false;
    }
    for (std::uint32_t leaf = 0; leaf < row.scheduleLeafCount; ++leaf) {
        std::size_t logicalSlot = 0;
        std::size_t physicalSlot = 0;
        if (!ResolveImmediateInitialMemberSlots(
                engine, row, leaf, &logicalSlot, &physicalSlot)) return false;
        const auto* program = ResolveInitialMemberProgram(engine, logicalSlot);
        if (program == nullptr || program->events == nullptr ||
            program->eventCount != 1 ||
            program->events[0].frameOffsetFromEntry < 0) return false;
        harken::TimelineArmObservation arm{};
        if (!engine.timelineArms.Observe(program->armToken, &arm)) return false;
        const harken::EnginePlayableServiceRow* control = nullptr;
        harken::ScheduleGroupSliceIdentity group{};
        for (std::uint32_t sideIndex = 0;
             sideIndex < scratch.initialFrontierSideCount; ++sideIndex) {
            const auto& side = storage.initialFrontierSides[sideIndex];
            if (side.decision.slot == arm.parentGroup.decision.slot &&
                side.decision.generation == arm.parentGroup.decision.generation) {
                control = engine.ResolvePlayableService(side.service);
                group = side.group;
                break;
            }
        }
        if (control == nullptr) return false;
        if (scratch.privateInitialVcPageCohort.laneAcceptedOriginals) {
            harken::ImmediateLaneMemberManifest member{};
            if (!BuildInitialVcLaneMemberManifest(engine, row, group, program->armToken, &member) ||
                !DeclarePendingPrivateVcLaneMember(engine, scratch, attempt, member)) return false;
        }
        if (!addEvent(*control, program->runtimeProgram,
                program->armToken, group, &program->events[0],
                static_cast<std::uint64_t>(program->events[0].frameOffsetFromEntry),
                program->ownerInstance,
                program->ownerInstanceScheduleEpoch)) return false;
    }
    if (attempt.privateVcProducerCount != 0 || scratch.privateInitialVcPageCohort.laneAcceptedOriginals) {
        if (eventCount - firstEntryEvent != row.scheduleLeafCount + 1u + scratch.initialFrontierSideCount) return false;
        // The current Entry is a dense prefix; delayed Starts keep distinct suffix ordinals.
        std::uint32_t ordinal = 0;
        for (std::uint32_t index = firstEntryEvent; index < eventCount; ++index)
            if (!events[index].futureGroupedStart) events[index].event.frontier.entryEventOrdinal = ordinal++;
        for (std::uint32_t index = firstEntryEvent; index < eventCount; ++index)
            if (events[index].futureGroupedStart) events[index].event.frontier.entryEventOrdinal = ordinal++;
    }
    if (continuationCount != 0) {
        std::size_t accountedEvents = 0, accountedGroups = 0;
        auto recordIndex = attempt.queueContinuationHead;
        for (std::uint32_t count = 0;
             count < attempt.queueContinuationCount; ++count) {
            if (recordIndex >= engine.queueContinuationRecords.size())
                return false;
            auto& record = engine.queueContinuationRecords[recordIndex];
            const auto* holder = engine.ResolvePlayableService(
                record.service, record.ownerInstance, record.ownerEpoch);
            if (!record.occupied || record.root != attempt.root ||
                record.attemptGeneration != attempt.generation || holder == nullptr) return false;
            if (!MatchesPrivateVcProducerService(engine, *holder, row)) {
                recordIndex = record.next;
                continue;
            }
            const auto timing = std::find_if(
                engine.initialQueueTimingMembersScratch.begin(),
                engine.initialQueueTimingMembersScratch.begin() +
                    queueMemberCount, [&](const auto& candidate) {
                    return candidate.service == record.service;
                });
            if (!record.occupied || record.root != attempt.root ||
                record.attemptGeneration != attempt.generation ||
                holder == nullptr || !holder->queueFirstContinuationLane ||
                timing == engine.initialQueueTimingMembersScratch.begin() +
                    queueMemberCount || (timing->groupCount != 2u && timing->groupCount != 3u) ||
                timing->transactionCount == 0 ||
                timing->newCompletionFrame <= earliestFrame ||
                !record.primaryGroup.Exact() ||
                !record.prerequisiteMember.Exact() ||
                !record.conditionalMember.Exact() ||
                !record.prerequisiteMemberPin.Valid()) return false;
            const bool natural = timing->groupCount == 3u;
            const bool transition = holder->QueueFiling().queueTransition.Valid();
            if (record.targetMember.Exact() != natural ||
                (natural && (!transition || holder->QueueFiling().queueSourceControlArmCount != 1u ||
                    holder->QueueFiling().queueTransitionGroupArmCount != 2u ||
                    timing->newGroupFrames[2] <= timing->newGroupFrames[1])) ||
                (!natural && holder->QueueFiling().queueSourceControlArmCount != 0u)) return false;
            accountedGroups += timing->groupCount;
            const auto* control =
                engine.decisions.PrepareFrontierControlProgram(
                    record.coordinator, attempt.generation);
            if (control == nullptr) return false;
            auto& childDescriptor = record.descriptor;
            childDescriptor = {};
            childDescriptor.entry = {record.coordinator,
                attempt.generation, ownerIdentity(*holder)};
            childDescriptor.primary = record.primaryGroup;
            childDescriptor.worldGeneration =
                holder->Invocation().worldGeneration;
            childDescriptor.worldSemanticFingerprint =
                holder->root.expectedProgramSemanticFingerprint;
            childDescriptor.programGeneration = control->generation;
            childDescriptor.expectedMemberCount = 1;
            childDescriptor.expectedEntryEventCount = 1;
            childDescriptor.order = {timing->newGroupFrames[1],
                row.ticket, row.Invocation().actionExecutionOrdinal,
                0, 0, 10, eventCount + 1u};
            if (!CaptureOriginalQueueTimingOrdinal(engine, record.service,
                    childDescriptor.order.executeFrame, queueProgramCount,
                    &childDescriptor.order.executionOrdinal)) return false;
            if (!childDescriptor.Valid()) return false;
            const auto controllerIndex = eventCount;
            if (!addEvent(*holder,
                    {control->generation, control}, {},
                    record.primaryGroup, nullptr,
                    timing->newGroupFrames[1] - earliestFrame,
                    holder->ownerInstance, holder->ownerEpoch)) return false;
            auto& controller = events[controllerIndex].event;
            controller.executionOrdinal = childDescriptor.order.executionOrdinal;
            controller.eventIndex = 0;
            controller.transactionOrdinal = 0;
            controller.frontier.entry = childDescriptor.entry;
            controller.frontier.owner = childDescriptor.entry.owner;
            controller.frontier.entryEventOrdinal = 0;
            if (transition) {
                const harken::EngineInitialQueueTimingEvent* source = nullptr;
                const harken::EngineInitialQueueTimingEvent* target = nullptr;
                const harken::EngineInitialQueueTimingEvent* fade = nullptr;
                std::uint32_t capturedEvents = 0;
                for (std::size_t candidate = 0; candidate < queueEventCount; ++candidate) {
                    const auto& staged = engine.initialQueueTimingEventsScratch[candidate];
                    if (staged.holder != record.service) continue;
                    if (staged.frozen == nullptr || staged.payload == nullptr ||
                        staged.programIndex >= queueProgramCount) return false;
                    ++capturedEvents;
                    const auto targetFrame = timing->newGroupFrames[natural ? 2u : 1u];
                    const auto targetArm = holder->QueueFiling().queueTransitionGroupArms[natural ? 1u : 0u];
                    if (natural && harken::Engine::SameOriginalSingleArm(staged.frozen->armToken,
                            holder->QueueFiling().queueTransitionGroupArms[0]) &&
                        staged.payload->kind == harken::TimelineEventKind::Envelope &&
                        staged.payload->envelopeDirection == harken::TimelineEnvelopeDirection::FadeOut &&
                        staged.payload->reserved == harken::kTimelineEventTransientControlArm &&
                        staged.newExecuteFrame == timing->newGroupFrames[1] && source == nullptr) source = &staged;
                    else if (harken::Engine::SameOriginalSingleArm(staged.frozen->armToken, targetArm) &&
                        staged.newExecuteFrame == targetFrame && staged.payload->kind == harken::TimelineEventKind::Start &&
                        staged.payload->reserved == 0u && target == nullptr) target = &staged;
                    else if (harken::Engine::SameOriginalSingleArm(staged.frozen->armToken, targetArm) &&
                        staged.newExecuteFrame == targetFrame && staged.payload->kind == harken::TimelineEventKind::Envelope &&
                        staged.payload->envelopeDirection == harken::TimelineEnvelopeDirection::FadeIn &&
                        staged.payload->reserved == 0u && fade == nullptr) fade = &staged;
                    else return false;
                }
                const std::uint16_t targetSpanCount = fade == nullptr ? 1u : 2u;
                if ((source != nullptr) != natural || target == nullptr ||
                    (!natural && fade == nullptr) || capturedEvents != targetSpanCount + (natural ? 1u : 0u) ||
                    (fade != nullptr && target->frozen->subeventPhase >= fade->frozen->subeventPhase)) return false;
                accountedEvents += capturedEvents;
                childDescriptor.expectedEntryEventCount = natural ? 2u : 1u + targetSpanCount;
                controller.frontier.operationEventCount = childDescriptor.expectedEntryEventCount;
                const auto append = [&](const harken::EngineInitialQueueTimingEvent& staged,
                    harken::ScheduleGroupSliceIdentity identity, std::uint32_t count, std::uint32_t ordinal) {
                    const auto& program = engine.initialQueueTimingProgramsScratch[staged.programIndex];
                    if (program.frozen == nullptr || program.frozen->runtimeProgram.program == nullptr) return false;
                    const auto laneIndex = eventCount;
                    if (!addEvent(*holder, program.frozen->runtimeProgram, staged.frozen->armToken, identity,
                            staged.frozen, staged.relativeFrame, program.frozen->ownerInstance,
                            program.frozen->ownerInstanceScheduleEpoch)) return false;
                    auto& lane = events[laneIndex];
                    lane.futureGroupedStart = staged.payload->kind == harken::TimelineEventKind::Start;
                    auto& event = lane.event;
                    event.frontier.kind = harken::FrontierOperationKind::Dependent;
                    event.frontier.entry = childDescriptor.entry;
                    event.frontier.owner = childDescriptor.entry.owner;
                    event.frontier.operationEventCount = count;
                    event.frontier.entryEventOrdinal = ordinal;
                    event.executionOrdinal = staged.frozen->executionOrdinal;
                    event.eventIndex = staged.frozen->eventIndex;
                    event.transactionOrdinal = staged.frozen->transactionOrdinal;
                    event.subeventPhase = staged.frozen->subeventPhase;
                    event.authoredFadeOutCandidate = staged.frozen->authoredFadeOutCandidate;
                    event.transactionId = program.frozen->transactionId;
                    return true;
                };
                const auto targetGroup = natural ? record.targetMember : record.conditionalMember;
                if ((natural && !append(*source, record.conditionalMember, 2u, 1u)) ||
                    !append(*target, targetGroup, natural ? targetSpanCount : 1u + targetSpanCount, natural ? 0u : 1u) ||
                    (fade != nullptr && !append(*fade, targetGroup, natural ? targetSpanCount : 1u + targetSpanCount,
                        natural ? 1u : 2u))) return false;
                const auto declare = [&](harken::ImmediateLaneMemberKind kind,
                    harken::ScheduleGroupSliceIdentity identity, harken::ScheduleGroupSliceIdentity related,
                    const harken::EngineInitialQueueTimingEvent& staged, std::uint16_t memberIndex,
                    std::uint16_t spanCount) {
                    const auto& program = engine.initialQueueTimingProgramsScratch[staged.programIndex];
                    harken::ImmediateLaneMemberManifest member{};
                    member.kind = kind;
                    member.group = identity;
                    member.relatedGroup = related;
                    member.arm = staged.frozen->armToken;
                    member.memberIndex = memberIndex;
                    member.eventSpanCount = spanCount;
                    member.relativeFrame = staged.relativeFrame;
                    member.programGeneration = program.frozen->runtimeProgram.programGeneration;
                    member.target = staged.payload->target;
                    member.ownerInstance = program.frozen->ownerInstance;
                    member.ownerEpoch = program.frozen->ownerInstanceScheduleEpoch;
                    return DeclarePendingPrivateVcLaneMember(engine, scratch, attempt, member);
                };
                if (natural && (!declare(harken::ImmediateLaneMemberKind::CurrentEventSpan,
                        record.conditionalMember, {}, *source, 0u, 1u) ||
                    !declare(harken::ImmediateLaneMemberKind::FrozenFutureTarget,
                        record.conditionalMember, record.targetMember, *target, 1u, targetSpanCount) ||
                    !declare(harken::ImmediateLaneMemberKind::HistoricalSourceCompletion,
                        record.targetMember, record.conditionalMember, *source, 0u, 1u))) return false;
                if (!declare(harken::ImmediateLaneMemberKind::CurrentEventSpan,
                        targetGroup, {}, *target, natural ? 1u : 0u, targetSpanCount)) return false;
                recordIndex = record.next;
                continue;
            }
            const harken::EngineInitialQueueTimingEvent* successor = nullptr;
            for (std::size_t index = 0; index < queueEventCount; ++index) {
                const auto& candidate =
                    engine.initialQueueTimingEventsScratch[index];
                if (candidate.holder != record.service) continue;
                if (successor != nullptr) return false;
                successor = &candidate;
            }
            if (successor == nullptr || successor->frozen == nullptr ||
                successor->payload == nullptr ||
                successor->payload->kind !=
                    harken::TimelineEventKind::Start ||
                successor->programIndex >=
                    engine.initialQueueTimingProgramsScratch.size() ||
                successor->newExecuteFrame <
                    timing->newCompletionFrame) return false;
            const auto& program = engine.initialQueueTimingProgramsScratch[
                successor->programIndex];
            if (program.frozen == nullptr ||
                program.frozen->runtimeProgram.program == nullptr)
                return false;
            auto* bank = holder->QueueFiling().queueSuccessorProgramBank;
            harken::TimelineEventPayload* ownedPayload = nullptr;
            if (bank != nullptr && bank->occupied && !bank->published) {
                for (std::uint32_t payload = 0;
                     payload < bank->eventCount; ++payload)
                    if (&bank->payloads[payload] == successor->payload)
                        ownedPayload = &bank->payloads[payload];
            }
            if (ownedPayload == nullptr ||
                (ownedPayload->reserved != 0 &&
                 ownedPayload->reserved !=
                     harken::kTimelineEventTransientStartArm))
                return false;
            ownedPayload->reserved = harken::kTimelineEventTransientStartArm;
            const auto successorIndex = eventCount;
            if (!addEvent(*holder, program.frozen->runtimeProgram,
                    successor->frozen->armToken,
                    record.conditionalMember, successor->frozen,
                    successor->relativeFrame,
                    program.frozen->ownerInstance,
                    program.frozen->ownerInstanceScheduleEpoch))
                return false;
            auto& start = events[successorIndex].event;
            start.frontier.entry = childDescriptor.entry;
            start.frontier.owner = ownerIdentity(*holder);
            start.frontier.kind =
                harken::FrontierOperationKind::Dependent;
            start.frontier.entryEventOrdinal = 0;
            start.transactionId = program.frozen->transactionId;
            start.executionOrdinal = successor->frozen->executionOrdinal;
            start.eventIndex = successor->frozen->eventIndex;
            start.transactionOrdinal =
                successor->frozen->transactionOrdinal;
            start.authoredFadeOutCandidate =
                successor->frozen->authoredFadeOutCandidate;
            harken::ImmediateLaneMemberManifest member{};
            member.group = record.conditionalMember;
            member.arm = start.armToken;
            member.future = true;
            member.relativeFrame = successor->relativeFrame;
            member.programGeneration =
                start.program.programGeneration;
            member.target = successor->payload->target;
            member.ownerInstance = start.ownerInstanceHandle;
            member.ownerEpoch = start.ownerInstanceScheduleEpoch;
            if (!DeclarePendingPrivateVcLaneMember(engine, scratch, attempt, member)) return false;
            ++accountedEvents;
            recordIndex = record.next;
        }
        if (recordIndex != UINT32_MAX || accountedEvents != producerQueueEventCount ||
            accountedGroups != producerQueueGroupCount) return false;
        recordIndex = attempt.queueContinuationHead;
        for (std::uint32_t count = 0;
             count < attempt.queueContinuationCount; ++count) {
            const auto& record = engine.queueContinuationRecords[
                recordIndex];
            const auto* holder = engine.ResolvePlayableService(record.service, record.ownerInstance, record.ownerEpoch);
            if (holder == nullptr) return false;
            if (!MatchesPrivateVcProducerService(engine, *holder, row)) { recordIndex = record.next; continue; }
            if (!declareGroup(record.prerequisiteMember, 0)) return false;
            recordIndex = record.next;
        }
        recordIndex = attempt.queueContinuationHead;
        for (std::uint32_t count = 0;
             count < attempt.queueContinuationCount; ++count) {
            const auto& record = engine.queueContinuationRecords[
                recordIndex];
            const auto* holder = engine.ResolvePlayableService(record.service, record.ownerInstance, record.ownerEpoch);
            if (holder == nullptr) return false;
            if (!MatchesPrivateVcProducerService(engine, *holder, row)) { recordIndex = record.next; continue; }
            const auto relative =
                record.descriptor.order.executeFrame - earliestFrame;
            if (!declareGroup(record.primaryGroup, relative) ||
                !declareGroup(record.conditionalMember, relative)) return false;
            if (record.targetMember.Exact()) {
                const auto timing = std::find_if(engine.initialQueueTimingMembersScratch.begin(),
                    engine.initialQueueTimingMembersScratch.begin() + queueMemberCount,
                    [&](const auto& candidate) { return candidate.service == record.service; });
                if (timing == engine.initialQueueTimingMembersScratch.begin() + queueMemberCount ||
                    timing->groupCount != 3u || timing->newGroupFrames[2] < earliestFrame ||
                    !declareGroup(record.targetMember, timing->newGroupFrames[2] - earliestFrame)) return false;
            }
            recordIndex = record.next;
        }
    }
    if (futureMemberCount != continuationCount) {
        auto& captured = engine.initialQueueLaneGroupsScratch;
        const auto liveCount = engine.timelinePool.CaptureImmediateLaneCohortGroups(
            attempt.root, captured.data(), captured.size());
        if (liveCount > captured.size()) return false;
        for (std::size_t index = 0; index < queueMemberCount; ++index) {
            const auto& timing = engine.initialQueueTimingMembersScratch[index];
            const auto found = std::find_if(
                engine.playableServices.begin(),
                engine.playableServices.end(),
                [&](const auto& candidate) {
                    return candidate.identity == timing.service &&
                        candidate.queueTimingPending &&
                        candidate.PendingImmediateCohortRoot() == attempt.root;
                });
            const auto* holder = found == engine.playableServices.end() ?
                nullptr : &*found;
            if (holder == nullptr || !MatchesPrivateVcProducerService(engine, *holder, row) ||
                holder->queueFirstContinuationLane)
                continue;
            if (timing.groupCount == 0 &&
                IsInitialQueueTimingOnlyCurrent(*holder)) continue;
            if (timing.groupCount != 2u ||
                holder->QueueFiling().queueTransitionGroupArmCount != 2u ||
                holder->QueueFiling().queueSourceControlArmCount != 1u ||
                timing.newGroupFrames[0] < earliestFrame ||
                timing.newGroupFrames[1] <= timing.newGroupFrames[0])
                return false;
            harken::ScheduleGroupSliceIdentity identities[2]{};
            for (std::uint32_t slice = 0; slice < 2u; ++slice) {
                std::uint32_t matches = 0;
                for (std::size_t candidate = 0; candidate < liveCount;
                     ++candidate) {
                    const auto& identity = captured[candidate].identity;
                    if (identity.decision.slot !=
                            holder->initialQueueEntryDecision.slot ||
                        identity.decision.generation !=
                            holder->initialQueueEntryDecision.generation ||
                        identity.sliceIndex != slice) continue;
                    identities[slice] = identity;
                    ++matches;
                }
                if (matches != 1u ||
                    !declareGroup(identities[slice],
                        timing.newGroupFrames[slice] - earliestFrame))
                    return false;
            }
            harken::EngineQueueFutureRecord* future = nullptr;
            auto recordIndex = attempt.queueFutureHead;
            for (std::uint32_t candidate = 0;
                 candidate < attempt.queueFutureCount; ++candidate) {
                if (recordIndex >= engine.queueFutureRecords.size())
                    return false;
                auto& record = engine.queueFutureRecords[recordIndex];
                if (record.occupied && record.root == attempt.root &&
                    record.attemptGeneration == attempt.generation &&
                    record.service == holder->identity) {
                    if (future != nullptr) return false;
                    future = &record;
                }
                recordIndex = record.next;
            }
            if (future == nullptr || recordIndex != UINT32_MAX ||
                future->sourceMember != identities[0] ||
                future->targetMember != identities[1] ||
                !future->primaryGroup.Exact() ||
                !future->coordinator.Valid()) return false;
            const auto* control = engine.decisions.PrepareFrontierControlProgram(
                future->coordinator, attempt.generation);
            if (control == nullptr) return false;
            auto& child = future->descriptor;
            child = {};
            child.entry = {future->coordinator, attempt.generation,
                ownerIdentity(*holder)};
            child.primary = future->primaryGroup;
            child.worldGeneration = holder->Invocation().worldGeneration;
            child.worldSemanticFingerprint =
                holder->root.expectedProgramSemanticFingerprint;
            child.programGeneration = control->generation;
            child.expectedMemberCount = 1;
            child.expectedEntryEventCount = 2;
            child.order = {timing.newGroupFrames[0], row.ticket,
                row.Invocation().actionExecutionOrdinal, 0u, 0u, 10u,
                eventCount + 1u};
            if (!CaptureOriginalQueueTimingOrdinal(engine, holder->identity,
                    child.order.executeFrame, queueProgramCount,
                    &child.order.executionOrdinal)) return false;
            if (!child.Valid() ||
                !declareGroup(child.primary,
                    timing.newGroupFrames[0] - earliestFrame)) return false;
            const auto controllerIndex = eventCount;
            if (!addEvent(*holder, {control->generation, control}, {},
                    child.primary, nullptr,
                    timing.newGroupFrames[0] - earliestFrame,
                    holder->ownerInstance, holder->ownerEpoch)) return false;
            auto& controller = events[controllerIndex].event;
            controller.executionOrdinal = child.order.executionOrdinal;
            controller.eventIndex = 0;
            controller.transactionOrdinal = 0;
            controller.frontier.entry = child.entry;
            controller.frontier.owner = child.entry.owner;
            controller.frontier.entryEventOrdinal = 0;
            const harken::EngineInitialQueueTimingEvent* source = nullptr;
            const harken::EngineInitialQueueTimingEvent* targetStart = nullptr;
            const harken::EngineInitialQueueTimingEvent* targetEnvelope = nullptr;
            for (std::size_t candidate = 0; candidate < queueEventCount;
                 ++candidate) {
                const auto& staged =
                    engine.initialQueueTimingEventsScratch[candidate];
                if (staged.holder != timing.service) continue;
                if (staged.payload == nullptr || staged.frozen == nullptr ||
                    staged.programIndex >= queueProgramCount)
                    return false;
                const auto kind = staged.payload->kind;
                if (staged.frozen->armToken.slot ==
                        holder->QueueFiling().queueTransitionGroupArms[0].slot &&
                    staged.frozen->armToken.generation ==
                        holder->QueueFiling().queueTransitionGroupArms[0].generation &&
                    kind == harken::TimelineEventKind::Envelope &&
                    staged.newExecuteFrame == timing.newGroupFrames[0] &&
                    source == nullptr) source = &staged;
                else if (staged.frozen->armToken.slot ==
                        holder->QueueFiling().queueTransitionGroupArms[1].slot &&
                    staged.frozen->armToken.generation ==
                        holder->QueueFiling().queueTransitionGroupArms[1].generation &&
                    staged.newExecuteFrame == timing.newGroupFrames[1] &&
                    kind == harken::TimelineEventKind::Start &&
                    targetStart == nullptr) targetStart = &staged;
                else if (staged.frozen->armToken.slot ==
                        holder->QueueFiling().queueTransitionGroupArms[1].slot &&
                    staged.frozen->armToken.generation ==
                        holder->QueueFiling().queueTransitionGroupArms[1].generation &&
                    staged.newExecuteFrame == timing.newGroupFrames[1] &&
                    kind == harken::TimelineEventKind::Envelope &&
                    targetEnvelope == nullptr) targetEnvelope = &staged;
                else return false;
            }
            if (source == nullptr || targetStart == nullptr ||
                (targetEnvelope != nullptr &&
                 targetStart->frozen->subeventPhase >=
                    targetEnvelope->frozen->subeventPhase))
                return false;
            const auto targetSpan = targetEnvelope == nullptr ? 1u : 2u;
            const auto addFrozen = [&](const harken::EngineInitialQueueTimingEvent& staged,
                                       harken::ScheduleGroupSliceIdentity group,
                                       std::uint32_t operationCount,
                                       std::uint32_t operationOrdinal) {
                const auto& program =
                    engine.initialQueueTimingProgramsScratch[
                        staged.programIndex];
                if (program.frozen == nullptr ||
                    program.frozen->runtimeProgram.program == nullptr ||
                    staged.relativeFrame == UINT64_MAX)
                    return false;
                if (staged.payload->kind == harken::TimelineEventKind::Start) {
                    auto* bank = holder->QueueFiling().queueSuccessorProgramBank;
                    harken::TimelineEventPayload* ownedPayload = nullptr;
                    if (bank != nullptr && bank->occupied && !bank->published)
                        for (std::uint32_t payload = 0; payload < bank->eventCount; ++payload)
                            if (&bank->payloads[payload] == staged.payload)
                                ownedPayload = &bank->payloads[payload];
                    if (ownedPayload == nullptr ||
                        (ownedPayload->reserved != 0 &&
                         ownedPayload->reserved != harken::kTimelineEventTransientStartArm)) return false;
                    ownedPayload->reserved = harken::kTimelineEventTransientStartArm;
                }
                const auto laneIndex = eventCount;
                if (!addEvent(*holder, program.frozen->runtimeProgram,
                        staged.frozen->armToken, group, staged.frozen,
                        staged.relativeFrame,
                        program.frozen->ownerInstance,
                        program.frozen->ownerInstanceScheduleEpoch))
                    return false;
                auto& lane = events[laneIndex];
                lane.futureGroupedStart = staged.payload->kind ==
                    harken::TimelineEventKind::Start;
                auto& event = lane.event;
                event.frontier.kind =
                    harken::FrontierOperationKind::Dependent;
                event.frontier.entry = child.entry;
                event.frontier.owner = child.entry.owner;
                event.frontier.operationEventCount = operationCount;
                event.frontier.entryEventOrdinal = operationOrdinal;
                event.executionOrdinal = staged.frozen->executionOrdinal;
                event.eventIndex = staged.frozen->eventIndex;
                event.transactionOrdinal =
                    staged.frozen->transactionOrdinal;
                event.subeventPhase = staged.frozen->subeventPhase;
                event.authoredFadeOutCandidate =
                    staged.frozen->authoredFadeOutCandidate;
                event.transactionId = program.frozen->transactionId;
                return true;
            };
            if (!addFrozen(*source, identities[0], 2u, 1u) ||
                !addFrozen(*targetStart, identities[1], targetSpan, 0u) ||
                (targetEnvelope != nullptr &&
                 !addFrozen(*targetEnvelope, identities[1], targetSpan, 1u)))
                return false;
            const auto declare = [&](harken::ImmediateLaneMemberKind kind,
                                     harken::ScheduleGroupSliceIdentity group,
                                     harken::ScheduleGroupSliceIdentity related,
                                     const harken::EngineInitialQueueTimingEvent& staged,
                                     std::uint16_t spanCount) {
                const auto& program =
                    engine.initialQueueTimingProgramsScratch[
                        staged.programIndex];
                harken::ImmediateLaneMemberManifest member{};
                member.kind = kind;
                member.group = group;
                member.relatedGroup = related;
                member.arm = staged.frozen->armToken;
                member.eventSpanCount = spanCount;
                member.relativeFrame = staged.relativeFrame;
                member.programGeneration =
                    program.frozen->runtimeProgram.programGeneration;
                member.target = staged.payload->target;
                member.ownerInstance = program.frozen->ownerInstance;
                member.ownerEpoch =
                    program.frozen->ownerInstanceScheduleEpoch;
                return DeclarePendingPrivateVcLaneMember(engine, scratch, attempt, member);
            };
            if (!declare(harken::ImmediateLaneMemberKind::CurrentEventSpan,
                    identities[0], {}, *source, 1u) ||
                !declare(harken::ImmediateLaneMemberKind::FrozenFutureTarget,
                    identities[0], identities[1], *targetStart, targetSpan) ||
                !declare(harken::ImmediateLaneMemberKind::HistoricalSourceCompletion,
                    identities[1], identities[0], *source, 1u) ||
                !declare(harken::ImmediateLaneMemberKind::CurrentEventSpan,
                    identities[1], {}, *targetStart, targetSpan))
                return false;
        }
    }
    return true;
}

bool PlacePendingVariableControlLane(harken::Engine& engine,
    harken::EngineImmediateEntryAttempt& attempt, std::uint32_t& eventCount,
    std::uint64_t earliestFrame, std::uint64_t* outAnchor,
    harken::PrivateImmediateLanePlacementProof* placement = nullptr) noexcept {
    auto& events = engine.pendingImmediateLaneEventsScratch;
    if (outAnchor == nullptr || !attempt.lane.Valid() || eventCount > events.size()) return false;
    const auto futureEventFault =
        engine.forceImmediateLaneFutureEventFaultForTest;
    if (futureEventFault != 0) {
        engine.forceImmediateLaneFutureEventFaultForTest = 0;
        std::uint32_t futureIndex = eventCount;
        for (std::uint32_t index = 0; index < eventCount; ++index)
            if (events[index].futureGroupedStart) {
                futureIndex = index;
                break;
            }
        if (futureIndex == eventCount) return false;
        if (futureEventFault == 1u) {
            for (std::uint32_t index = futureIndex; index + 1u < eventCount;
                 ++index)
                events[index] = events[index + 1u];
            --eventCount;
        } else if (futureEventFault == 2u) {
            if (eventCount == events.size()) return false;
            events[eventCount++] = events[futureIndex];
        } else if (futureEventFault == 3u) {
            auto& generation =
                events[futureIndex].event.program.programGeneration;
            generation = generation == UINT64_MAX ? generation - 1u
                                                   : generation + 1u;
        } else return false;
    }
    if (!engine.immediateActionLane.Prepare(attempt.lane, events.data(), eventCount) ||
        !engine.immediateActionLane.TryPlace(attempt.lane, earliestFrame,
            std::max(1u, engine.config.publishLeadQuanta), outAnchor, placement) ||
        !engine.timelinePool.RebaseImmediateLaneGroups(attempt.root, *outAnchor))
        return false;
    return true;
}

harken::EngineActionPlayScratch* ResolveRegisteredPrivateVcQueueProducer(
    harken::Engine& engine, const harken::EngineImmediateEntryAttempt& attempt,
    const harken::EnginePlayableServiceRow& holder) noexcept {
    if (!MatchesPrivateImmediateVcProducerChain(engine, attempt, true)) return nullptr;
    harken::EngineActionPlayScratch* result = nullptr;
    auto token = attempt.privateVcProducerHead;
    for (std::uint32_t index = 0; index < attempt.privateVcProducerCount; ++index) {
        auto* producer = FindFrontierAttempt(engine, token);
        if (producer == nullptr || producer->row == nullptr ||
            producer->storage.phase != harken::EngineFrontierAttemptPhase::PrivateCommitted ||
            producer->frontierQueueCount > producer->storage.frontierQueues.size()) return nullptr;
        if (MatchesPrivateVcProducerService(engine, holder, *producer->row)) {
            std::uint32_t matches = 0;
            for (std::uint32_t queue = 0; queue < producer->frontierQueueCount; ++queue) {
                const auto& context = producer->storage.frontierQueues[queue];
                matches += context.committed && engine.ResolvePlayableService(context.service) == &holder;
            }
            if (matches != 1 || result != nullptr) return nullptr;
            result = producer;
        }
        token = producer->privateInitialVcPageCohort.rootProducerNext;
    }
    return token.Valid() ? nullptr : result;
}

bool CountPendingVariableOwnedContinuations(harken::Engine& engine,
    const harken::EngineImmediateEntryAttempt& attempt,
    const harken::EnginePlayableServiceRow& row, std::uint32_t* count) noexcept {
    if (count == nullptr || !engine.MatchesPendingVariableQueueRecordChains(attempt)) return false;
    *count = 0;
    auto slot = attempt.queueContinuationHead;
    for (std::uint32_t index = 0; index < attempt.queueContinuationCount; ++index) {
        const auto& record = engine.queueContinuationRecords[slot];
        const auto* holder = engine.ResolvePlayableService(record.service, record.ownerInstance, record.ownerEpoch);
        if (holder == nullptr) return false;
        const auto* producer = attempt.privateVcProducerCount == 0 ? nullptr
            : ResolveRegisteredPrivateVcQueueProducer(engine, attempt, *holder);
        if (attempt.privateVcProducerCount != 0 && producer == nullptr) return false;
        *count += producer == nullptr ? MatchesPrivateVcProducerService(engine, *holder, row) : producer->row == &row;
        slot = record.next;
    }
    return slot == UINT32_MAX;
}

bool SetPendingVariableControlLaneOrder(harken::Engine& engine,
    harken::EnginePlayableServiceRow& row, harken::EngineActionPlayScratch& scratch,
    const harken::EngineImmediateEntryAttempt& attempt, std::uint32_t eventCount,
    std::uint64_t anchor) noexcept {
    auto& descriptor = scratch.frontierDescriptor;
    const auto& events = engine.pendingImmediateLaneEventsScratch;
    if (eventCount > events.size()) return false;
    std::uint32_t ownedContinuationCount = 0;
    if (!CountPendingVariableOwnedContinuations(engine, attempt, row, &ownedContinuationCount)) return false;
    descriptor.expectedMemberCount = scratch.initialFrontierSideCount + ownedContinuationCount;
    descriptor.expectedEntryEventCount = 0;
    const harken::ImmediateLaneEvent* primary = nullptr;
    for (std::uint32_t index = 0; index < eventCount; ++index) {
        const auto& lane = events[index];
        if (!(lane.event.frontier.entry == descriptor.entry)) continue;
        if (!lane.futureGroupedStart) ++descriptor.expectedEntryEventCount;
        if (!(lane.event.frontier.group == descriptor.primary)) continue;
        if (primary != nullptr || lane.relativeFrame != 0 || lane.futureGroupedStart ||
            lane.event.logicCommitSequence != row.ticket ||
            lane.event.executionOrdinal != row.Invocation().actionExecutionOrdinal) return false;
        primary = &lane;
    }
    if (primary == nullptr || descriptor.expectedEntryEventCount == 0) return false;
    const auto& event = primary->event;
    descriptor.order = {anchor, event.logicCommitSequence, event.executionOrdinal,
        event.eventIndex, event.transactionOrdinal, event.subeventPhase, event.rowSequence};
    return true;
}

bool PendingVariableGroupHasDeterministicTreeDomain(harken::Engine& engine,
    const harken::EngineActionPlayScratch& producer,
    const harken::EngineImmediateEntryAttempt& attempt,
    const harken::Engine::OriginalPendingVariableGroupHolder& group) noexcept {
    const auto& row = *producer.row;
    if (group.queueNativeOriginCount != 0)
        return engine.CanBeginPendingVariableQueueReprepare(
            const_cast<harken::EngineActionPlayScratch&>(producer), attempt, group, false);
    if (attempt.queueContinuationCount != 0 || attempt.queueFutureCount != 0 ||
        attempt.QueueCoordinators().initialQueueCoordinator.Valid() || row.Invocation().variableControlOuterRootInstance != 0 ||
        producer.frontierQueueCount != 0 ||
        producer.queueFutureAttemptCount != 0 ||
        !engine.MatchesPendingVariableGroupTopology(group, row) ||
        group.leafCount != row.scheduleLeafCount || group.leafCount != producer.voiceStartCount)
        return false;
    for (const auto& member : engine.playableServices) {
        if (&member != &row && member.PendingImmediateCohortRoot() == attempt.root &&
            member.phase != harken::EnginePlayableStartPhase::Free) {
            bool registered = false;
            auto token = attempt.privateVcProducerHead;
            for (std::uint32_t index = 0; index < attempt.privateVcProducerCount; ++index) {
                const auto* participant = FindFrontierAttempt(engine, token);
                if (participant == nullptr || !engine.IsRegisteredPrivateVcProducerFor(*participant, attempt)) return false;
                registered |= participant->row == &member;
                token = participant->privateInitialVcPageCohort.rootProducerNext;
            }
            const bool descendant = std::any_of(producer.variableControlNestedServices.begin(),
                producer.variableControlNestedServices.begin() + producer.variableControlNestedVariableControlCount,
                [&](const auto& reference) { return engine.ResolvePlayableService(reference) == &member; }) ||
                std::any_of(producer.storage.frontierServices.begin(),
                    producer.storage.frontierServices.begin() + producer.frontierServiceCount,
                    [&](const auto& owner) { return engine.ResolvePlayableService(owner.service) == &member; });
            if ((!registered && !descendant) || token.Valid()) return false;
        }
    }
    return true;
}

bool EvaluatePendingVariableGroupSelection(harken::Engine& engine,
    harken::EnginePlayableServiceRow& row, const harken::ContainerProgramViewV3& program,
    const harken::VariableReadCutReader& reader, SharedVariableControlDecisionPlan& decision) noexcept {
    if (CollectSharedVariableControlInputs(program, &decision) != harken::GridEvaluationStatus::Ok)
        return false;
    std::array<float, 64> values{};
    for (std::uint32_t index = 0; index < decision.variableCount; ++index)
        if (reader.Read(decision.variableIds[index], &values[index]) != harken::VariableReadCutValueStatus::Value)
            return false;
    const auto status = !row.variableControlWorldUsesCurrentAuthority && row.Invocation().packLease.leaseToken != 0
        ? PrepareSharedVariableControlDecision(engine, row.Invocation().packPlaybackView, program,
            values.data(), decision.variableCount, &decision)
        : PrepareSharedVariableControlDecision(engine, row.variableControlWorldUsesCurrentAuthority
                ? engine.variables.CurrentPlayableWorld() : row.VariableControlWorld(),
            program, values.data(), decision.variableCount, &decision);
    return status == harken::GridEvaluationStatus::Ok;
}

bool PreparePendingVariableGroupSelection(harken::Engine& engine,
    harken::EnginePlayableServiceRow& row, const harken::ContainerProgramViewV3& program,
    const harken::VariableReadCutReader& reader, std::uint64_t anchor,
    SharedVariableControlDecisionPlan& decision,
    std::span<harken::Engine::PendingVariableGroupChild> leaves,
    std::uint32_t& leafCount,
    std::array<harken::Engine::PendingVariableGroupTop, harken::kMaxKnownScheduleLeaves>* tops = nullptr,
    std::uint32_t* topCount = nullptr,
    harken::EngineActionPlayScratch* producer = nullptr,
    const harken::EngineImmediateEntryAttempt* attempt = nullptr) noexcept {
    leafCount = 0;
    std::uint32_t selectedCount = 0;
    if (topCount != nullptr) *topCount = 0;
    if (!EvaluatePendingVariableGroupSelection(engine, row, program, reader, decision)) return false;
    auto* factory = producer == nullptr ? nullptr : attempt == nullptr ? nullptr :
        engine.PreparePendingVariableGroupFactory(*producer, *attempt, anchor, true);
    if (producer != nullptr && factory == nullptr) return false;
    // A present side may have no matching member at the final placement.
    const auto append = [&](std::uint32_t ordinal, float weight, harken::VariableControlSide side) noexcept {
        const auto* selected = FindQueueChild(program, ordinal);
        if (selected == nullptr || selectedCount == leaves.size() ||
            (selected->playable.kind != harken::PlayableKindV1::Sound &&
             selected->playable.kind != harken::PlayableKindV1::Track &&
             selected->playable.kind != harken::PlayableKindV1::Segment &&
             selected->playable.kind != harken::PlayableKindV1::Container)) return false;
        MaterializedScheduleSet materialized{};
        const auto capacity = std::min<std::uint32_t>(leaves.size() - leafCount, harken::kMaxKnownScheduleLeaves);
        const auto policyBase = factory == nullptr ? UINT32_MAX : factory->frontierPolicyCount;
        bool ready = false;
        if (selected->playable.kind == harken::PlayableKindV1::Container) {
            if (factory == nullptr) return false;
            harken::PlayableStartRequest request{};
            request.playbackRequest = row.Invocation().playbackRequest;
            request.emitterOrigin = row.Invocation().emitterOrigin;
            request.root = row.root;
            request.emitter = row.variableControlEmitter;
            request.callerSeed = factory->storage.initialSelection.identity.callerSeed;
            const auto expand = [&](const auto& world) noexcept {
                if (!PrepareVariableControlFrontierSelection(engine, world, request, program, ordinal,
                        row.ticket, *factory, factory->storage.initialSelection.identity.eventBegin,
                        materialized, &reader) || materialized.leafCount > capacity) return false;
                return true;
            };
            ready = !row.variableControlWorldUsesCurrentAuthority && row.Invocation().packLease.leaseToken != 0
                ? expand(row.Invocation().packPlaybackView)
                : expand(row.variableControlWorldUsesCurrentAuthority
                    ? engine.variables.CurrentPlayableWorld() : row.VariableControlWorld());
        } else ready = MaterializeVariableControlDiscreteLeafSchedule(engine, row, program, ordinal,
            &materialized, capacity);
        if (!ready || anchor == UINT64_MAX ||
            (materialized.hasZeroWorkCompletion && materialized.zeroWorkCompletionOffsetFrames > UINT64_MAX - anchor))
            return false;
        const auto duration = side == harken::VariableControlSide::Continuous
            ? std::max(2u, program.envelopeFrames) : 2u;
        if (duration > UINT64_MAX - anchor) return false;
        harken::WeightSegmentV1 segment{};
        segment.startFrame = anchor;
        segment.endFrame = anchor + duration;
        segment.startWeight = side == harken::VariableControlSide::Continuous &&
            program.envelopeFrames != 0 ? 0.0f : weight;
        segment.endWeight = weight;
        segment.segmentGeneration = 1;
        segment.bank = side == harken::VariableControlSide::Discrete
            ? row.variableControlDiscreteBank : row.variableControlContinuousBank;
        const auto topIndex = selectedCount++;
        if (tops != nullptr) {
            auto& top = (*tops)[topIndex];
            top = {};
            top.root = selected->playable;
            top.frontierPolicyIndex = selected->playable.kind == harken::PlayableKindV1::Container ? policyBase : UINT32_MAX;
            top.authoredChildOrdinal = ordinal;
            top.side = side;
            top.weight = segment;
            top.hasLogicalCompletion = materialized.hasZeroWorkCompletion;
            top.logicalCompletionOffset = materialized.zeroWorkCompletionOffsetFrames;
        }
        for (std::uint32_t index = 0; index < materialized.leafCount; ++index) {
            PreparedScheduleLeafStart prepared{};
            const auto status = !row.variableControlWorldUsesCurrentAuthority && row.Invocation().packLease.leaseToken != 0
                ? BuildVariableControlScheduleLeafStart(engine, row.Invocation().packPlaybackView,
                    row, materialized.leaves[index], &prepared, &leaves[leafCount].capture)
                : BuildVariableControlScheduleLeafStart(engine, row.variableControlWorldUsesCurrentAuthority
                    ? engine.variables.CurrentPlayableWorld() : row.VariableControlWorld(),
                    row, materialized.leaves[index], &prepared, &leaves[leafCount].capture);
            if (status != harken::PlayableStartStatus::Accepted) return false;
            if (prepared.startOffsetFrames > UINT64_MAX - anchor ||
                (prepared.endOffsetFrames != UINT64_MAX && prepared.endOffsetFrames > UINT64_MAX - anchor)) return false;
            auto& leaf = leaves[leafCount++];
            leaf.voice = prepared.voice;
            leaf.voice.target.programSemanticFingerprint = program.programSemanticFingerprint;
            leaf.voice.target.subjectId = prepared.leaf.stableId;
            leaf.voice.target.occurrenceOrdinal = prepared.occurrenceOrdinal;
            leaf.leaf = prepared.leaf;
            leaf.frontierPolicyIndex = materialized.leaves[index].frontierPolicyIndex;
            leaf.authoredChildOrdinal = ordinal;
            leaf.authoredOffset = prepared.startOffsetFrames;
            leaf.side = side;
            leaf.topIndex = topIndex;
            leaf.weight = segment;
        }
        return true;
    };
    if (decision.discreteMatched && !append(decision.discrete.childStableOrdinal, 1.0f,
            harken::VariableControlSide::Discrete)) return false;
    for (std::uint32_t index = 0; index < decision.weightCount; ++index)
        if (!append(decision.weights[index].childStableOrdinal, decision.weights[index].weight,
                harken::VariableControlSide::Continuous)) return false;
    if (topCount != nullptr) *topCount = selectedCount;
    return leafCount <= engine.config.maxKnownScheduleLeaves;
}

bool PendingVariableGroupSelectionChanged(const harken::EnginePlayableServiceRow& row,
    const harken::ContainerProgramViewV3& program, const SharedVariableControlDecisionPlan& decision) noexcept {
    if ((program.discreteRowCount != 0 && decision.discreteMatched != !row.variableControlDiscreteSilent) ||
        (decision.discreteMatched && decision.discrete.childStableOrdinal != row.variableControlDiscreteCurrentChildOrdinal) ||
        decision.weightCount != row.variableControlChildWeightCount) return true;
    for (std::uint32_t index = 0; index < decision.weightCount; ++index) {
        const auto& old = row.VariablePayload().variableControlMemberWeights.Children()[index];
        if (old.ordinal != decision.weights[index].childStableOrdinal ||
            old.current.endWeight != decision.weights[index].weight) return true;
    }
    return false;
}

template <typename Selection>
bool PendingVariableGroupSelectionsMatch(const Selection& left,
    const SharedVariableControlDecisionPlan& right) noexcept {
    if (left.discreteMatched != right.discreteMatched || left.weightCount != right.weightCount ||
        (left.discreteMatched && left.discrete.childStableOrdinal != right.discrete.childStableOrdinal)) return false;
    for (std::uint32_t index = 0; index < left.weightCount; ++index)
        if (left.weights[index].childStableOrdinal != right.weights[index].childStableOrdinal ||
            left.weights[index].weight != right.weights[index].weight) return false;
    return true;
}

PendingVariableGroupSelectionResult ServicePendingVariableGroupSelectionReplacement(harken::Engine& engine,
    harken::EngineActionPlayScratch& producer, harken::EngineImmediateEntryAttempt& attempt) noexcept {
    using Result = PendingVariableGroupSelectionResult;
    auto* group = engine.OriginalPendingVariableGroupForReprepare(producer, attempt);
    if (group == nullptr || !group->reselectionRequested || !group->ReprepareReady()) return Result::Refused;
    std::uint32_t backingOrdinal = UINT32_MAX;
    auto* backingOwner = engine.NativeBackingOwnerFor(*group, &backingOrdinal);
    if (backingOwner == nullptr || !backingOwner->nativeRuntimeBacking) return Result::Refused;
    harken::Engine::NativeRuntimeBackingUse preparedBacking(engine, backingOwner->nativeRuntimeBacking.get());
    auto controlRows = group->replacementControls.Use();
    // Fully cancel the previous private attempt before rebuilding its captured inputs.
    if (!engine.CancelPendingVariableGroupChildren(*group)) return Result::Waiting;
    auto& reservations = group->selectionReservations;
    for (auto& reservation : reservations)
        if (reservation.Valid() && !engine.decisions.CancelPreparedReservation(&reservation)) return Result::Waiting;
    auto& row = *producer.row;
    const auto* program = ResolveVariableControlProgram(engine, row);
    const auto anchor = std::max(ActionImmediateStartFrame(engine), group->nextSelectionFrame);
    harken::VariableReadCutReader reader;
    SharedVariableControlDecisionPlan decision;
    auto& leaves = backingOwner->nativeRuntimeBacking->reprepareLeaves;
    std::array<harken::Engine::PendingVariableGroupTop, harken::kMaxKnownScheduleLeaves> tops{};
    std::uint32_t leafCount = 0;
    std::uint32_t topCount = 0;
    if (program == nullptr || !engine.variables.BeginPendingVariableGroupReprepare(engine, producer, attempt, anchor, &reader) ||
        !PreparePendingVariableGroupSelection(engine, row, *program, reader, anchor, decision, leaves, leafCount,
            &tops, &topCount, &producer, &attempt)) {
        (void)engine.CancelPendingVariableGroupChildren(*group);
        return Result::Refused;
    }
    const std::array<bool, 2> sides{program->discreteRowCount != 0, program->continuousRowCount != 0};
    std::array<harken::PreparedDecisionReservation*, 2> replacements{};
    for (std::uint32_t side = 0; side < sides.size(); ++side) {
        if (!sides[side]) continue;
        if (!engine.PrepareOriginalDecisionReservation(group->initialDecisionInputs[side], &reservations[side])) {
            (void)engine.CancelPendingVariableGroupChildren(*group);
            return Result::Waiting;
        }
        replacements[side] = &reservations[side];
    }
    harken::PrivateImmediateLanePlacementProof empty, placement;
    bool retry = false;
    const bool prepared = engine.WithPendingVariableGroupInitialSidesReplacement(producer, attempt, empty,
        sides, replacements, [&](const auto& next) noexcept {
            for (std::uint32_t index = 0; index < leafCount; ++index)
                leaves[index].weight.decision = next[leaves[index].side == harken::VariableControlSide::Discrete ? 0u : 1u];
            if (!engine.PreparePendingVariableGroupChildren(producer, attempt, anchor,
                    {leaves.data(), leafCount}, {tops.data(), topCount})) {
                retry = true;
                return false;
            }
            if (!engine.PreparePendingVariableGroupLane(producer, attempt, &placement)) {
                if (anchor <= UINT64_MAX - engine.config.blockFrames) {
                    group->nextSelectionFrame = anchor + engine.config.blockFrames;
                    retry = true;
                }
                return false;
            }
            // PrepareChildren rebuilds the image before installing its read uses.
            // Restore and verify selection provenance on that final image before Freeze.
            harken::VariableReadCutReader finalReader;
            SharedVariableControlDecisionPlan verified;
            if (!engine.variables.BeginPreparedPendingVariableGroupPlacement(engine, producer, attempt, placement, &finalReader))
                return false;
            if (!EvaluatePendingVariableGroupSelection(engine, row, *program, finalReader, verified) ||
                !PendingVariableGroupSelectionsMatch(decision, verified)) return false;
            if (!engine.FreezePreparedPendingVariableGroupChildren(producer, attempt, placement, &retry))
                return false;
            if (!engine.CommitPrivatePendingVariableGroupSources(producer, attempt, placement)) return false;
            return true;
        });
    if (!prepared) {
        placement.Release();
        (void)engine.CancelPendingVariableGroupChildren(*group);
        return retry ? Result::Waiting : Result::Refused;
    }
    const bool bound = engine.BindPrivatePendingVariableGroupEntry(producer, attempt, placement);
    const bool published = bound && engine.PublishPendingVariableGroupReplacement(producer, attempt, placement);
    if (!published) {
        placement.Release();
        if (!engine.runtimeRecreateRequired) (void)engine.CancelPendingVariableGroupChildren(*group);
        return Result::Refused;
    }
    return Result::Published;
}

// Keep the full reselection workspace off ordinary entry-service stack frames.
#if defined(_MSC_VER)
__declspec(noinline)
#elif defined(__GNUC__) || defined(__clang__)
__attribute__((noinline))
#endif
PendingVariableGroupSelectionResult ServiceRegisteredPendingVariableGroupSelectionReplacement(
    harken::Engine& engine, harken::EngineImmediateEntryAttempt& attempt) noexcept {
    using Result = PendingVariableGroupSelectionResult;
    auto* head = FindFrontierAttempt(engine, attempt.privateVcProducerHead);
    if (head == nullptr ||
        !engine.MatchesRegisteredPendingVariableCohortReprepare(*head, attempt)) return Result::Refused;
    auto& backingOwner = engine.acceptedPendingVariableGroups[head->row->identity.slot];
    if (!backingOwner.nativeRuntimeBacking) return Result::Refused;
    harken::Engine::NativeRuntimeBackingUse preparedBacking(engine, backingOwner.nativeRuntimeBacking.get());
    auto& producers = backingOwner.nativeRuntimeBacking->reprepareProducers;
    auto& selections = backingOwner.nativeRuntimeBacking->selections;
    const auto count = attempt.privateVcProducerCount;
    if (count > producers.size() || count > selections.size()) return Result::Refused;
    auto token = attempt.privateVcProducerHead;
    auto anchor = ActionImmediateStartFrame(engine);
    for (std::uint32_t index = 0; index < count; ++index) {
        auto* producer = FindFrontierAttempt(engine, token);
        if (producer == nullptr || !engine.MatchesRegisteredPendingVariableCohortReprepare(*producer, attempt))
            return Result::Refused;
        auto& group = engine.acceptedPendingVariableGroups[producer->row->identity.slot];
        if (!group.ReprepareReady()) return Result::Waiting;
        // Ordinary service returns the retired entry association later in this Update.
        if (producer->row->privateImmediateEntry.Valid()) return Result::Waiting;
        anchor = std::max(anchor, group.nextSelectionFrame);
        producers[index] = producer;
        token = producer->privateInitialVcPageCohort.rootProducerNext;
    }
    if (token.Valid() || !engine.CancelRegisteredPendingVariableCohortLane(attempt)) return Result::Waiting;
    for (std::uint32_t index = 0; index < count; ++index) {
        auto& group = engine.acceptedPendingVariableGroups[producers[index]->row->identity.slot];
        if (!engine.CancelPendingVariableGroupChildren(group)) return Result::Waiting;
        for (auto& reservation : group.selectionReservations)
            if (reservation.Valid() && !engine.decisions.CancelPreparedReservation(&reservation)) return Result::Waiting;
    }
    harken::PrivateImmediateLanePlacementProof placement;
    const auto withdraw = [&](Result result) noexcept {
        placement.Release();
        if (engine.runtimeRecreateRequired) return Result::Refused;
        if (!engine.CancelRegisteredPendingVariableCohortLane(attempt)) return Result::Waiting;
        for (std::uint32_t index = 0; index < count; ++index) {
            auto& group = engine.acceptedPendingVariableGroups[producers[index]->row->identity.slot];
            if (!engine.CancelPendingVariableGroupChildren(group)) return Result::Waiting;
            for (auto& reservation : group.selectionReservations)
                if (reservation.Valid() && !engine.decisions.CancelPreparedReservation(&reservation)) return Result::Waiting;
            if (!engine.ReclaimPendingVariableGroupDecisions(group)) return Result::Waiting;
        }
        return result;
    };
    for (std::uint32_t index = 0; index < count; ++index) {
        auto& producer = *producers[index];
        auto& row = *producer.row;
        if (row.pendingCancellationIntent != 0) continue;
        auto& group = engine.acceptedPendingVariableGroups[row.identity.slot];
        auto controlRows = group.replacementControls.Use();
        const auto* program = ResolveVariableControlProgram(engine, row);
        harken::VariableReadCutReader reader;
        SharedVariableControlDecisionPlan selected;
        auto& leaves = backingOwner.nativeRuntimeBacking->reprepareLeaves;
        std::array<harken::Engine::PendingVariableGroupTop, harken::kMaxKnownScheduleLeaves> tops{};
        std::uint32_t leafCount = 0;
        std::uint32_t topCount = 0;
        if (program == nullptr || !engine.variables.BeginPendingVariableGroupReprepare(engine, producer, attempt, anchor, &reader) ||
            !PreparePendingVariableGroupSelection(engine, row, *program, reader, anchor, selected, leaves, leafCount,
                &tops, &topCount, &producer, &attempt))
            return withdraw(Result::Refused);
        selections[index] = {selected.weights, selected.discrete, selected.weightCount, selected.discreteMatched};
        const std::array<bool, 2> sides{program->discreteRowCount != 0, program->continuousRowCount != 0};
        std::array<harken::PreparedDecisionReservation*, 2> replacements{};
        for (std::uint32_t side = 0; side < sides.size(); ++side) {
            if (!sides[side]) continue;
            if (!engine.PrepareOriginalDecisionReservation(group.initialDecisionInputs[side], &group.selectionReservations[side]))
                return withdraw(Result::Waiting);
            replacements[side] = &group.selectionReservations[side];
        }
        harken::PrivateImmediateLanePlacementProof empty;
        if (!engine.WithPendingVariableGroupInitialSidesReplacement(producer, attempt, empty, sides, replacements,
                [&](const auto& next) noexcept {
                    for (std::uint32_t leaf = 0; leaf < leafCount; ++leaf)
                        leaves[leaf].weight.decision = next[leaves[leaf].side == harken::VariableControlSide::Discrete ? 0u : 1u];
                    return engine.PreparePendingVariableGroupChildren(producer, attempt, anchor,
                        {leaves.data(), leafCount}, {tops.data(), topCount});
                })) return withdraw(Result::Waiting);
    }
    const bool batchPrepared = engine.PrepareRegisteredPendingVariableCohortCommandBatch(attempt);
    const bool lanePrepared = batchPrepared && engine.PrepareRegisteredPendingVariableCohortLane(attempt, &placement);
    if (!lanePrepared) {
        if (anchor <= UINT64_MAX - engine.config.blockFrames)
            for (std::uint32_t index = 0; index < count; ++index)
                engine.acceptedPendingVariableGroups[producers[index]->row->identity.slot].nextSelectionFrame = anchor + engine.config.blockFrames;
        return withdraw(Result::Waiting);
    }
    // Revalidate every selection on the placed image, then stage all initializers before any Freeze.
    for (std::uint32_t index = 0; index < count; ++index) {
        auto& producer = *producers[index];
        if (producer.row->pendingCancellationIntent != 0) continue;
        const auto* program = ResolveVariableControlProgram(engine, *producer.row);
        harken::VariableReadCutReader reader;
        SharedVariableControlDecisionPlan verified;
        if (program == nullptr || !engine.variables.BeginPreparedPendingVariableGroupPlacement(engine, producer, attempt, placement, &reader) ||
            !EvaluatePendingVariableGroupSelection(engine, *producer.row, *program, reader, verified) ||
            !PendingVariableGroupSelectionsMatch(selections[index], verified) ||
            !engine.StagePreparedPendingVariableGroupChildren(producer, attempt, placement) ||
            !engine.variables.PrepareReadCutSources(engine, engine.acceptedPendingVariableGroups[producer.row->identity.slot].cut)) return withdraw(Result::Waiting);
    }
    for (auto* producer : std::span{producers.data(), count}) {
        if (producer->row->pendingCancellationIntent != 0) continue;
        bool waiting = false;
        if (!engine.variables.PreparedPendingVariableGroupReadyToFreeze(engine, *producer, attempt, placement, &waiting))
            return withdraw(waiting ? Result::Waiting : Result::Refused);
    }
    for (auto* producer : std::span{producers.data(), count})
        if (producer->row->pendingCancellationIntent == 0 &&
            !engine.variables.FreezePreparedPendingVariableGroup(engine, *producer, attempt, placement)) return withdraw(Result::Refused);
    for (auto* producer : std::span{producers.data(), count})
        if (producer->row->pendingCancellationIntent == 0 &&
            !engine.CommitPrivatePendingVariableGroupSources(*producer, attempt, placement)) return withdraw(Result::Refused);
    for (auto* producer : std::span{producers.data(), count})
        if (producer->row->pendingCancellationIntent == 0 &&
            !engine.BindPrivatePendingVariableGroupEntry(*producer, attempt, placement)) return withdraw(Result::Refused);
    if (engine.PublishRegisteredPendingVariableCohortReplacement(attempt, placement)) {
        return Result::Published;
    }
    // A Head-visible failure already belongs to ordinary cancellation.
    return attempt.privateVcProducerCount == 0 ? Result::Refused : withdraw(Result::Refused);
}

bool PendingVariableSourceInstallationInFlight(harken::Engine& engine,
    const harken::EngineActionPlayScratch& producer) noexcept {
    if (producer.row == nullptr ||
        (producer.row->identity.slot >= engine.acceptedPendingVariableGroups.size())) return false;
    const auto& group = engine.acceptedPendingVariableGroups[producer.row->identity.slot];
    const auto completed = engine.mixer.BlocksRendered();
    for (std::uint32_t index = 0; index < group.leafCount && index < group.leafArms.size(); ++index) {
        harken::TimelineArmObservation arm{};
        if (group.leafRetained[index] && engine.timelineArms.Observe(group.leafArms[index], &arm) &&
            (arm.state == harken::ArmState::PendingApply || arm.armedCompletionSequence > completed))
            return true;
    }
    return false;
}

bool FilePendingVariableControlLane(harken::Engine& engine,
    harken::EnginePlayableServiceRow& row,
    harken::EngineActionPlayScratch& scratch,
    harken::EngineImmediateEntryAttempt& attempt,
    std::uint64_t earliestFrame,
    std::uint64_t* outAnchor,
    std::size_t queueMemberCount,
    std::size_t queueProgramCount,
    std::size_t queueEventCount,
    std::size_t queueGroupCount,
    bool* outWaiting) noexcept {
    if (outWaiting != nullptr) *outWaiting = false;
    // The source ACK precedes installation completion within the audio callback.
    // Defer both initial placement and reselection until that callback has returned.
    if (PendingVariableSourceInstallationInFlight(engine, scratch)) {
        if (outWaiting != nullptr) *outWaiting = true;
        return false;
    }
    std::uint32_t eventCount = 0;
    harken::PrivateImmediateLanePlacementProof placement;
    auto* group = (row.identity.slot < engine.acceptedPendingVariableGroups.size())
        ? &engine.acceptedPendingVariableGroups[row.identity.slot] : nullptr;
    const bool retiring = group != nullptr && !group->Empty() &&
        group->leafRetirement != harken::Engine::OriginalPendingVariableGroupHolder::LeafRetirement::None;
    if (retiring) {
        // Preserve the unpublished producer while the actual callback returns old leaves.
        if (!engine.immediateActionLane.TryPlace(attempt.lane, earliestFrame,
                std::max(1u, engine.config.publishLeadQuanta), outAnchor, &placement)) return false;
        const auto retired = engine.RequestPendingVariableGroupLeafRetirement(scratch, attempt, placement);
        if (retired == harken::Engine::PendingVariableGroupLeafRetirementResult::Refused) return false;
        if (retired == harken::Engine::PendingVariableGroupLeafRetirementResult::Waiting) {
            if (outWaiting != nullptr) *outWaiting = true;
            return false;
        }
        eventCount = attempt.entryEventCount;
    } else if (!AppendPendingVariableControlLaneEvents(engine, row, scratch, attempt,
            earliestFrame, queueMemberCount, queueProgramCount, queueEventCount,
            queueGroupCount, eventCount) ||
        !PlacePendingVariableControlLane(engine, attempt, eventCount, earliestFrame, outAnchor, &placement)) return false;
    attempt.entryEventCount = eventCount;
    if (!retiring && !SetPendingVariableControlLaneOrder(engine, row, scratch, attempt, eventCount, *outAnchor)) return false;
    if ((row.identity.slot < engine.acceptedPendingVariableGroups.size()) &&
        !engine.acceptedPendingVariableGroups[row.identity.slot].Empty()) {
        harken::VariableReadCutReader reader{};
        if (!engine.variables.BeginPendingVariableGroupPlacement(engine, scratch, attempt, placement, &reader))
            return false;
        if (engine.pendingVariableGroupPlacementHookForTest != nullptr)
            engine.pendingVariableGroupPlacementHookForTest(engine, scratch, attempt, placement, reader,
                engine.pendingVariableGroupPlacementContextForTest);
        const bool sharedInitializers =
            engine.variables.OriginalPendingVariableGroupUsesMatch(engine, scratch, attempt, placement);
        const bool deterministicTree = PendingVariableGroupHasDeterministicTreeDomain(engine, scratch, attempt, *group);
        if (group->reselectionRequested) {
            if (group->leafRetirement == harken::Engine::OriginalPendingVariableGroupHolder::LeafRetirement::Settled &&
                !group->RepreparePending() && !engine.BeginPendingVariableGroupReprepare(scratch, attempt, placement))
                return false;
        } else if (group->leafRetirement == harken::Engine::OriginalPendingVariableGroupHolder::LeafRetirement::None &&
            (deterministicTree || sharedInitializers)) {
            const auto* program = ResolveVariableControlProgram(engine, row);
            SharedVariableControlDecisionPlan decision;
            if (program == nullptr || !EvaluatePendingVariableGroupSelection(engine, row, *program, reader, decision))
                return false;
            bool selectionChanged = PendingVariableGroupSelectionChanged(row, *program, decision);
            for (std::uint32_t index = 0; index < scratch.variableControlNestedVariableControlCount; ++index) {
                auto* nested = engine.ResolvePlayableService(scratch.variableControlNestedServices[index]);
                const auto* nestedProgram = nested == nullptr ? nullptr : ResolveVariableControlProgram(engine, *nested);
                SharedVariableControlDecisionPlan nestedDecision;
                if (nestedProgram == nullptr ||
                    !EvaluatePendingVariableGroupSelection(engine, *nested, *nestedProgram, reader, nestedDecision)) return false;
                selectionChanged |= PendingVariableGroupSelectionChanged(*nested, *nestedProgram, nestedDecision);
            }
            if (selectionChanged && !deterministicTree) return false;
            if (selectionChanged ||
                    (scratch.storage.initialSelection.preparation.mode == harken::EngineSelectionPreparationMode::PendingInitial &&
                     (group->initialSelectionBatch.MaterializedFrame() != *outAnchor ||
                      !group->initialSelectionBatch.MatchesMaterialized())) ||
                    (!sharedInitializers && std::any_of(scratch.voiceStarts.begin(), scratch.voiceStarts.begin() + scratch.voiceStartCount,
                        [&](const auto& start) { return engine.params.VoiceBindingCount(start.renderHandle) != 0; }))) {
                const auto result = engine.RequestPendingVariableGroupLeafRetirement(scratch, attempt, placement);
                if (result == harken::Engine::PendingVariableGroupLeafRetirementResult::Refused) return false;
                if (result == harken::Engine::PendingVariableGroupLeafRetirementResult::Waiting &&
                    group->leafRetirement == harken::Engine::OriginalPendingVariableGroupHolder::LeafRetirement::None) {
                    if (outWaiting != nullptr) *outWaiting = true;
                    return false;
                }
                group->reselectionRequested = true;
                group->nextSelectionFrame = *outAnchor;
                if (result == harken::Engine::PendingVariableGroupLeafRetirementResult::Settled &&
                    !engine.BeginPendingVariableGroupReprepare(scratch, attempt, placement)) return false;
            }
        }
        if (sharedInitializers && !group->reselectionRequested) {
            for (std::uint32_t index = 0; index < scratch.variableControlNestedVariableControlCount; ++index) {
                auto* nested = engine.ResolvePlayableService(scratch.variableControlNestedServices[index]);
                const auto* program = nested == nullptr ? nullptr : ResolveVariableControlProgram(engine, *nested);
                SharedVariableControlDecisionPlan decision;
                if (program == nullptr || !EvaluatePendingVariableGroupSelection(engine, *nested, *program, reader, decision) ||
                    PendingVariableGroupSelectionChanged(*nested, *program, decision)) return false;
            }
            if (!StageRegisteredPendingVariableGroupInitializers(engine, scratch, attempt, placement, reader)) return false;
            if (!engine.variables.PrepareReadCutSources(engine, group->cut)) return false;
            if (!engine.variables.OriginalPendingVariableGroupReadyToFreeze(engine, scratch, attempt, placement, outWaiting)) return false;
            if (!engine.variables.FreezeOriginalPendingVariableGroup(engine, scratch, attempt, placement)) return false;
        }
    }
    return true;
}

bool FileRegisteredPrivateVcRoot(harken::Engine& engine,
    harken::EngineImmediateEntryAttempt& attempt, std::uint64_t earliestFrame,
    std::uint64_t* outAnchor, bool* outWaiting, bool captureForStop) noexcept {
    if (outWaiting != nullptr) *outWaiting = false;
    if (attempt.privateVcProducerCount == 0 || attempt.QueueCoordinators().initialQueueCoordinator.Valid() ||
        !MatchesPrivateImmediateVcProducerChain(engine, attempt, true)) return false;
    auto pendingToken = attempt.privateVcProducerHead;
    for (std::uint32_t index = 0; index < attempt.privateVcProducerCount; ++index) {
        const auto* producer = FindFrontierAttempt(engine, pendingToken);
        if (producer == nullptr) return false;
        if (PendingVariableSourceInstallationInFlight(engine, *producer)) {
            if (outWaiting != nullptr) *outWaiting = true;
            return false;
        }
        pendingToken = producer->privateInitialVcPageCohort.rootProducerNext;
    }
    std::uint32_t eventCount = 0;
    auto token = attempt.privateVcProducerHead;
    harken::PrivateImmediateLanePlacementProof placement;
    if (attempt.entryEventCount == 0) {
        for (std::uint32_t index = 0; index < attempt.privateVcProducerCount; ++index) {
            auto* producer = FindFrontierAttempt(engine, token);
            if (producer == nullptr || producer->row == nullptr ||
                producer->storage.phase != harken::EngineFrontierAttemptPhase::PrivateCommitted ||
                producer->privateInitialVcPageCohort.laneAcceptedOriginals ||
                !AppendPendingVariableControlLaneEvents(engine, *producer->row, *producer,
                    attempt, earliestFrame, 0, 0, 0, 0, eventCount)) return false;
            token = producer->privateInitialVcPageCohort.rootProducerNext;
        }
        if (token.Valid() || eventCount != attempt.originalLaneDemand.events ||
            !PlacePendingVariableControlLane(engine, attempt, eventCount, earliestFrame, outAnchor, &placement)) return false;
        attempt.entryEventCount = eventCount;
    } else {
        eventCount = attempt.entryEventCount;
        if (eventCount != attempt.originalLaneDemand.events ||
            eventCount > engine.pendingImmediateLaneEventsScratch.size() ||
            !engine.immediateActionLane.TryPlace(attempt.lane, earliestFrame,
                std::max(1u, engine.config.publishLeadQuanta), outAnchor, &placement) ||
            !engine.timelinePool.RebaseImmediateLaneGroups(attempt.root, *outAnchor)) return false;
        for (std::uint32_t index = 0; index < eventCount; ++index)
            if (!engine.immediateActionLane.CapturePrivatePlacedEvent(placement, index,
                    &engine.pendingImmediateLaneEventsScratch[index])) return false;
    }
    if (captureForStop) {
        bool hasSurvivor = false;
        token = attempt.privateVcProducerHead;
        for (std::uint32_t index = 0; index < attempt.privateVcProducerCount; ++index) {
            const auto* producer = FindFrontierAttempt(engine, token);
            if (producer == nullptr || producer->row == nullptr) return false;
            hasSurvivor |= producer->row->pendingCancellationIntent == 0 &&
                !producer->row->pendingRegisteredStopCapture;
            token = producer->privateInitialVcPageCohort.rootProducerNext;
        }
        if (token.Valid() || !engine.BeginRegisteredPendingVariableCohortReprepare(
                attempt, placement, hasSurvivor)) return false;
        if (!hasSurvivor) {
            attempt.producerAbortPendingVariableStop = true;
            attempt.producerAbortPending = true;
        }
        if (outWaiting != nullptr) *outWaiting = true;
        return false;
    }
    token = attempt.privateVcProducerHead;
    for (std::uint32_t index = 0; index < attempt.privateVcProducerCount; ++index) {
        auto* producer = FindFrontierAttempt(engine, token);
        if (producer == nullptr || !SetPendingVariableControlLaneOrder(engine, *producer->row,
                *producer, attempt, eventCount, *outAnchor)) return false;
        harken::VariableReadCutReader reader;
        SharedVariableControlDecisionPlan decision;
        const auto* program = ResolveVariableControlProgram(engine, *producer->row);
        if (program == nullptr || !engine.variables.BeginPendingVariableGroupPlacement(
                engine, *producer, attempt, placement, &reader)) return false;
        if (engine.pendingVariableGroupPlacementHookForTest != nullptr) {
            engine.pendingVariableGroupPlacementHookForTest(engine, *producer, attempt, placement, reader,
                engine.pendingVariableGroupPlacementContextForTest);
            if (engine.RegisteredPendingVariableCohortRepreparePending(attempt)) {
                if (outWaiting != nullptr) *outWaiting = true;
                return false;
            }
        }
        if (!EvaluatePendingVariableGroupSelection(engine, *producer->row, *program, reader, decision)) return false;
        const auto& group = engine.acceptedPendingVariableGroups[producer->row->identity.slot];
        const auto& batch = group.initialSelectionBatch;
        if (PendingVariableGroupSelectionChanged(*producer->row, *program, decision) ||
            (producer->storage.initialSelection.preparation.mode == harken::EngineSelectionPreparationMode::PendingInitial &&
             (batch.MaterializedFrame() != *outAnchor || !batch.MatchesMaterialized()))) {
            if (!engine.BeginRegisteredPendingVariableCohortReprepare(attempt, placement, true, outWaiting)) return false;
            if (outWaiting != nullptr) *outWaiting = true;
            return false;
        }
        if (!StageRegisteredPendingVariableGroupInitializers(engine, *producer, attempt, placement, reader)) return false;
        if (!engine.variables.PrepareReadCutSources(engine, group.cut)) return false;
        token = producer->privateInitialVcPageCohort.rootProducerNext;
    }
    if (token.Valid()) return false;
    // Check every group's sources before publishing the first cut in the shared lane.
    token = attempt.privateVcProducerHead;
    for (std::uint32_t index = 0; index < attempt.privateVcProducerCount; ++index) {
        auto& producer = *FindFrontierAttempt(engine, token);
        if (!engine.variables.OriginalPendingVariableGroupReadyToFreeze(
                engine, producer, attempt, placement, outWaiting)) return false;
        token = producer.privateInitialVcPageCohort.rootProducerNext;
    }
    token = attempt.privateVcProducerHead;
    for (std::uint32_t index = 0; index < attempt.privateVcProducerCount; ++index) {
        auto& producer = *FindFrontierAttempt(engine, token);
        if (!engine.variables.FreezeOriginalPendingVariableGroup(engine, producer, attempt, placement)) return false;
        token = producer.privateInitialVcPageCohort.rootProducerNext;
    }
    return !token.Valid();
}

void ApplyInitialQueueSuccessorStartMirrors(harken::Engine& engine,
    const harken::EngineImmediateEntryAttempt& attempt,
    std::size_t queueProgramCount, bool restore) noexcept {
    const auto findTimingHolder = [&](harken::EnginePlayableServiceToken token)
        -> harken::EnginePlayableServiceRow* {
        auto holder = std::find_if(engine.playableServices.begin(),
            engine.playableServices.end(), [&](auto& candidate) {
                return candidate.identity == token &&
                    candidate.queueTimingPending &&
                    candidate.PendingImmediateCohortRoot() == attempt.root;
            });
        return holder == engine.playableServices.end() ? nullptr : &*holder;
    };
    for (std::size_t mirrorProgramIndex = 0; mirrorProgramIndex < queueProgramCount;
         ++mirrorProgramIndex) {
        const auto& staged = engine.initialQueueTimingProgramsScratch[mirrorProgramIndex];
        const auto& mirror = staged.startMirror;
        if (mirror.successorProgramIndex == UINT32_MAX) continue;
        assert(mirror.startEventOffset < staged.eventCount);
        const auto& timing = engine.initialQueueTimingEventsScratch[
            staged.firstEvent + mirror.startEventOffset];
        auto* holder = findTimingHolder(timing.holder);
        auto& future = engine.InitialQueueFilingFuture(*holder);
        const auto startFrame = restore ? mirror.oldPhysicalStartFrame : timing.newExecuteFrame;
        const auto copiedAnchor = restore ? mirror.oldCopiedAnchorFrame : mirror.newCopiedAnchorFrame;
        const auto aggregateAnchor = restore ? mirror.oldAggregateAnchorFrame : mirror.newAggregateAnchorFrame;
        const auto bankAnchor = restore ? mirror.oldBankAggregateAnchorFrame : mirror.newBankAggregateAnchorFrame;
        const auto& completion = restore ? mirror.oldPhysicalCompletion : mirror.newPhysicalCompletion;
        if (mirror.retainedOriginalSuccessor) {
            assert(engine.OriginalQueueInitialFilingFor(*holder) != nullptr &&
                !engine.IsOriginalQueueFilingSelected(*holder) && future.queueSuccessorProgramBank != nullptr);
            auto& bank = *future.queueSuccessorProgramBank;
            auto& frozen = *const_cast<harken::ProgramView*>(staged.frozen);
            frozen.entryAnchorFrame = copiedAnchor;
            bank.aggregateSchedules[mirror.successorBankAggregate].entryAnchorFrame = bankAnchor;
            future.queueSuccessorSchedule.entryAnchorFrame = aggregateAnchor;
            engine.timelineVoiceInstallIdentities[staged.arm.renderSlot].onsetFrame = startFrame;
            if (mirror.physicalCompletionBound) future.queueSuccessorCompletion = completion;
            if (auto* member = engine.FindQueueProgramMember(&bank, future.queueSuccessorPrograms.first)) {
                member->startFrame = startFrame;
                if (mirror.physicalCompletionBound) member->nativeCompletion = future.queueSuccessorCompletion;
            }
            continue;
        }
        const auto programIndex = mirror.successorProgramIndex;
        auto* copied = ResolveQueueSuccessorProgram(future, programIndex - future.queueSuccessorPrograms.first);
        assert(copied != nullptr);
        auto& aggregate = mirror.successorMirrorPlane == 0 ? holder->schedule : future.queueSuccessorSchedule;
        engine.timelineVoiceInstallIdentities[staged.arm.renderSlot].onsetFrame = startFrame;
        copied->entryAnchorFrame = copiedAnchor;
        aggregate.entryAnchorFrame = aggregateAnchor;
        future.queueSuccessorProgramBank->aggregateSchedules[mirror.successorBankAggregate].entryAnchorFrame = bankAnchor;
        if (auto* member = engine.FindQueueProgramMember(future.queueSuccessorProgramBank, programIndex)) {
            member->startFrame = startFrame;
            if (mirror.physicalCompletionBound) member->nativeCompletion = completion;
        }
        engine.ReflectOriginalQueueFiling(*holder);
    }
}

bool PreparePendingVariableQueueRootTiming(harken::Engine& engine,
    harken::EnginePlayableServiceRow& row,
    harken::EngineActionPlayScratch& scratch,
    harken::EngineImmediateEntryAttempt& attempt,
    std::uint64_t anchor,
    std::size_t queueMemberCount,
    std::size_t queueProgramCount) noexcept {
    const auto sameArm = [](const harken::TimelineArmToken& a,
                            const harken::TimelineArmToken& b) noexcept {
        return a.slot == b.slot && a.generation == b.generation &&
            a.renderSlot == b.renderSlot &&
            a.renderGeneration == b.renderGeneration;
    };
    if (queueMemberCount > engine.initialQueueTransitionTimingProofsScratch.size())
        return false;
    for (std::size_t index = 0; index < queueMemberCount; ++index)
        if (engine.initialQueueTransitionTimingProofsScratch[index].Valid()) return false;
    struct TransitionTimingRelease {
        harken::Engine& engine;
        std::size_t count;
        ~TransitionTimingRelease() {
            for (std::size_t index = 0; index < count; ++index)
                engine.initialQueueTransitionTimingProofsScratch[index].Release();
        }
    } transitionTimingRelease{engine, queueMemberCount};
    attempt.producerAbortMirrorPreActivation = queueProgramCount != 0;
    if (!StageInitialQueueSuccessorStartMirrors(engine, row, attempt,
            queueProgramCount, true)) return false;
    attempt.producerAbortMirrorPreActivation = false;
    for (std::size_t index = 0; index < queueMemberCount; ++index) {
        const auto& timing = engine.initialQueueTimingMembersScratch[index];
        auto holder = std::find_if(engine.playableServices.begin(),
            engine.playableServices.end(), [&](const auto& candidate) {
                return candidate.identity == timing.service &&
                    candidate.queueTimingPending &&
                    candidate.PendingImmediateCohortRoot() == attempt.root;
            });
        if (holder == engine.playableServices.end()) return false;
        const auto* producer = attempt.privateVcProducerCount == 0 ? nullptr
            : ResolveRegisteredPrivateVcQueueProducer(engine, attempt, *holder);
        if (attempt.privateVcProducerCount != 0 && producer == nullptr) return false;
        const auto& owner = producer == nullptr ? row : *producer->row;
        auto& conditional = engine.initialQueueConditionalTimingProofsScratch[index];
        auto& current = engine.initialQueueCurrentCompositeProofsScratch[index];
        auto& successor = engine.initialQueueSuccessorCompositeProofsScratch[index];
        auto& transition = engine.initialQueueTransitionTimingProofsScratch[index];
        if (timing.privateTimingTransition.Valid()) {
            const bool first = holder->queueFirstContinuationLane;
            const auto sliceCount = first ? timing.groupCount - 1u : timing.groupCount;
            const auto memberDecision = first ? holder->QueueFiling().queueDecision : holder->initialQueueEntryDecision;
            const auto phaseOffset = first ? 1u : 0u;
            const auto controlCount = holder->QueueFiling().queueSourceControlArmCount;
            const auto memberCount = holder->QueueFiling().queueTransitionGroupArmCount;
            harken::DecisionReserveRequest expected{};
            expected.ticket.sequence = first ? holder->QueuePayload().queueTicket : holder->ticket;
            expected.world = holder->Invocation().worldGeneration;
            expected.transport = producer == nullptr ? scratch.continuationTransportEpoch
                : producer->continuationTransportEpoch;
            expected.expectedContinuationGeneration = first ? holder->ownerEpoch : holder->invocationGeneration;
            expected.sliceCount = static_cast<std::uint16_t>(sliceCount);
            expected.transitionGate = timing.privateTimingTransition;
            if (!holder->InvocationValid() ||
                holder->Invocation().actionFiring != attempt.root ||
                holder->invocationGeneration != owner.invocationGeneration ||
                (first ? (timing.groupCount != 2u && timing.groupCount != 3u) : timing.groupCount != 2u) ||
                holder->QueuePayload().queueUnplacedGroupCount != timing.groupCount ||
                controlCount != (sliceCount == 2u ? 1u : 0u) || memberCount != controlCount + 1u ||
                timing.oldTransitionAudibleFrame != holder->QueuePayload().queueUnplacedGroupFrames[phaseOffset] ||
                timing.newTransitionAudibleFrame != timing.newGroupFrames[phaseOffset] ||
                !engine.decisions.MatchesOpenReservation(memberDecision, expected))
                return false;
            auto& captured = engine.initialQueueLaneGroupsScratch;
            const auto count = engine.timelinePool.CaptureImmediateLaneCohortGroups(
                attempt.root, captured.data(), captured.size());
            if (count > captured.size()) return false;
            std::array<std::uint32_t, 2> sliceCounts{};
            for (std::size_t group = 0; group < count; ++group) {
                const auto& candidate = captured[group];
                if (candidate.identity.decision.slot != memberDecision.slot ||
                    candidate.identity.decision.generation != memberDecision.generation)
                    continue;
                const auto slice = candidate.identity.sliceIndex;
                harken::SchedulePageGroupView actual{};
                if (slice >= sliceCount ||
                    candidate.identity.transportEpoch != expected.transport ||
                    candidate.laneSlot != attempt.lane.slot ||
                    candidate.laneGeneration != attempt.lane.generation ||
                    candidate.dueQuantum != timing.newGroupFrames[slice + phaseOffset] / engine.config.blockFrames ||
                    !engine.timelinePool.PrivateScheduleGroupBindable(candidate.identity) ||
                    !engine.timelinePool.ResolveScheduleGroupSliceProducer(candidate.identity, &actual) ||
                    actual.memberCount != memberCount || actual.sourceControlCount != controlCount ||
                    actual.members == nullptr) return false;
                for (std::uint16_t member = 0; member < actual.memberCount; ++member)
                    if (!sameArm(actual.members[member], holder->QueueFiling().queueTransitionGroupArms[member]))
                        return false;
                ++sliceCounts[slice];
            }
            if (sliceCounts[0] != 1u || sliceCounts[1] != (sliceCount == 2u ? 1u : 0u)) return false;
        }
        if (timing.privateTimingTransition.Valid() &&
            (holder->QueueFiling().queueTransition.slot != timing.privateTimingTransition.slot ||
             holder->QueueFiling().queueTransition.generation != timing.privateTimingTransition.generation ||
             holder->QueuePayload().initialQueueEntryAttemptGeneration != attempt.generation ||
             !engine.transitionInstances.ProvePrivateTimingBeforePublication(
                 timing.privateTimingTransition, engine.immediateActionLane,
                 attempt.lane, attempt.root, timing.oldTransitionAudibleFrame,
                 timing.oldTransitionLockBlock, timing.newTransitionAudibleFrame,
                 timing.newTransitionLockBlock, &transition)))
            return false;
        conditional = {};
        current = {};
        successor = {};
        if (timing.conditional.Valid() &&
            !engine.queueInstances.ProvePrivateConditionalTimingBeforePublication(
                timing.queue, timing.conditional, timing.decision,
                timing.currentOccurrence, timing.conditionalLogicalStartFrame,
                timing.conditionalLogicalCompletionFrame, &conditional))
            return false;
        if (timing.currentLeafCount != 0 &&
            !engine.compositeCompletionOwners.ProvePrivateUniformReanchorBeforePublication(
                holder->QueuePayload().queueCurrentCompositeOwner,
                timing.oldEntryFrame, timing.newEntryFrame,
                engine.timelineOccurrences, &current))
            return false;
        if (timing.successorLeafCount != 0 &&
            !engine.compositeCompletionOwners.ProvePrivateUniformReanchorBeforePublication(
                holder->QueueFiling().queueSuccessorCompositeOwner,
                timing.oldEntryFrame, timing.newEntryFrame,
                engine.timelineOccurrences, &successor))
            return false;
    }
    for (std::size_t index = 0; index < queueMemberCount; ++index) {
        const auto& conditional = engine.initialQueueConditionalTimingProofsScratch[index];
        const auto& current = engine.initialQueueCurrentCompositeProofsScratch[index];
        const auto& successor = engine.initialQueueSuccessorCompositeProofsScratch[index];
        auto& transition = engine.initialQueueTransitionTimingProofsScratch[index];
        if (transition.Valid())
            engine.transitionInstances.ApplyPrivateTimingBeforePublication(transition);
        if (conditional.Valid())
            engine.queueInstances.ApplyPrivateConditionalTimingBeforePublication(conditional);
        if (current.Valid())
            engine.compositeCompletionOwners.ApplyPrivateReanchorBeforePublication(current);
        if (successor.Valid())
            engine.compositeCompletionOwners.ApplyPrivateReanchorBeforePublication(successor);
    }
    for (std::size_t index = 0; index < queueMemberCount; ++index)
        engine.initialQueueTransitionTimingProofsScratch[index].Release();
    for (std::size_t index = 0; index < queueProgramCount; ++index) {
        const auto& staged = engine.initialQueueTimingProgramsScratch[index];
        if (staged.frozen == nullptr || !staged.arm.Valid()) return false;
        auto* program = const_cast<harken::ProgramView*>(staged.frozen);
        program->entryAnchorFrame = staged.newEntryFrame;
        for (std::uint32_t event = 0; event < staged.eventCount; ++event) {
            const auto& timing = engine.initialQueueTimingEventsScratch[
                staged.firstEvent + event];
            if (timing.frozen == nullptr || timing.payload == nullptr ||
                timing.newExecuteFrame < staged.newEntryFrame ||
                timing.newExecuteFrame - staged.newEntryFrame >
                    static_cast<std::uint64_t>(INT64_MAX)) return false;
            auto* frozen = const_cast<harken::EventTemplate*>(timing.frozen);
            frozen->frameOffsetFromEntry = static_cast<std::int64_t>(
                timing.newExecuteFrame - staged.newEntryFrame);
            auto* payload = const_cast<harken::TimelineEventPayload*>(
                timing.payload);
            if (payload->kind == harken::TimelineEventKind::Envelope) {
                payload->envelopeStartFrame = timing.newEnvelopeStartFrame;
                payload->envelopeEndFrame = timing.newEnvelopeEndFrame;
            } else if (payload->kind == harken::TimelineEventKind::Stop) {
                payload->envelopeEndFrame = timing.newEnvelopeEndFrame;
            }
        }
    }
    return true;
}

bool ShiftVariableControlDerivedTiming(harken::EnginePlayableServiceRow& service,
    std::uint64_t shift, bool moveForward, bool apply) noexcept {
    const auto canShiftRaw = [&](std::uint64_t value) {
        return moveForward ? value <= UINT64_MAX - shift : value >= shift;
    };
    const auto canShift = [&](std::uint64_t value) { return value == 0 || canShiftRaw(value); };
    const auto shiftRaw = [&](std::uint64_t& value) {
        value = moveForward ? value + shift : value - shift;
    };
    const auto shiftFrame = [&](std::uint64_t& value) { if (value != 0) shiftRaw(value); };
    if ((service.HasFeatureArrays() && !canShift(service.VariablePayload().variableControlNextEvaluationFrame)) ||
        !canShift(service.variableControlDiscreteNextEvaluationFrame) ||
        !canShift(service.variableControlDiscreteZeroWorkCompletionFrame) ||
        service.variableControlContinuousLogicalCount > service.variableControlContinuousLogicalCompletionFrames.size()) return false;
    for (std::uint32_t index = 0; index < service.variableControlContinuousLogicalCount; ++index)
        if (!canShift(service.variableControlContinuousLogicalCompletionFrames[index])) return false;
    if (service.variableControlContinuousMemberCount > (service.HasFeatureArrays()
            ? service.VariablePayload().variableControlMemberWeights.size() : 0u) ||
        service.variableControlChildWeightCount > (service.HasFeatureArrays()
            ? service.VariablePayload().variableControlMemberWeights.Children().size() : 0u)) return false;
    const auto shiftSegment = [&](harken::WeightSegmentV1& segment) {
        if (segment.endFrame <= segment.startFrame) return true;
        if (!canShiftRaw(segment.startFrame) || !canShiftRaw(segment.endFrame)) return false;
        if (apply) { shiftRaw(segment.startFrame); shiftRaw(segment.endFrame); }
        return true;
    };
    for (std::uint32_t index = 0; index < service.variableControlContinuousMemberCount; ++index)
        if (!shiftSegment(service.VariablePayload().variableControlMemberWeights[index])) return false;
    for (std::uint32_t index = 0; index < service.variableControlChildWeightCount; ++index) {
        auto& weight = service.VariablePayload().variableControlMemberWeights.Children()[index];
        if (!shiftSegment(weight.current) || !shiftSegment(weight.pending)) return false;
    }
    if (apply) {
        if (service.HasFeatureArrays()) shiftFrame(service.VariablePayload().variableControlNextEvaluationFrame);
        shiftFrame(service.variableControlDiscreteNextEvaluationFrame);
        shiftFrame(service.variableControlDiscreteZeroWorkCompletionFrame);
        for (std::uint32_t index = 0; index < service.variableControlContinuousLogicalCount; ++index)
            shiftFrame(service.variableControlContinuousLogicalCompletionFrames[index]);
    }
    return true;
}

bool PreparePendingVariableControlLaneEntry(harken::Engine& engine,
    harken::EnginePlayableServiceRow& row,
    harken::EngineActionPlayScratch& scratch,
    harken::EngineImmediateEntryAttempt& attempt,
    std::uint64_t anchor,
    std::size_t queueMemberCount,
    std::size_t queueProgramCount,
    std::size_t queueGroupCount) noexcept {
    const auto sameArm = [](const harken::TimelineArmToken& a,
                            const harken::TimelineArmToken& b) noexcept {
        return harken::OriginalSourceSubmissionRegistry::SameToken(a, b);
    };
    auto& descriptor = scratch.frontierDescriptor;
    auto& storage = scratch.storage;
    auto& events = engine.pendingImmediateLaneEventsScratch;
    std::uint32_t ownedContinuationCount = 0;
    if (!CountPendingVariableOwnedContinuations(engine, attempt, row, &ownedContinuationCount)) return false;
    const auto findTimingHolder = [&](harken::EnginePlayableServiceToken token)
        -> harken::EnginePlayableServiceRow* {
        auto holder = std::find_if(engine.playableServices.begin(),
            engine.playableServices.end(), [&](auto& candidate) {
                return candidate.identity == token && candidate.queueTimingPending &&
                    candidate.PendingImmediateCohortRoot() == attempt.root;
            });
        return holder == engine.playableServices.end() ? nullptr : &*holder;
    };
    const auto ownedQueue = [&](const harken::EnginePlayableServiceRow& holder, bool* owned) {
        const auto* producer = attempt.privateVcProducerCount == 0 ? nullptr
            : ResolveRegisteredPrivateVcQueueProducer(engine, attempt, holder);
        if (attempt.privateVcProducerCount != 0 && producer == nullptr) return false;
        *owned = producer == nullptr ? MatchesPrivateVcProducerService(engine, holder, row) : producer == &scratch;
        return true;
    };
    const auto ownerIdentity = [&](const harken::EnginePlayableServiceRow& service) {
        const auto view = engine.playableInstances.Classify(service.ownerInstance);
        const auto parent = engine.playableInstances.Classify(view.parent);
        harken::PlayableInstanceHandle invocation = 0;
        std::uint64_t invocationEpoch = 0;
        if (!ResolveNativeEntryPublicIdentity(engine, service, &invocation, &invocationEpoch))
            return harken::FrontierOwnerIdentity{};
        return harken::FrontierOwnerIdentity{service.ownerInstance, service.ownerEpoch,
            view.parent, view.parent == 0 ? 0 : parent.scheduleEpoch,
            invocation, invocationEpoch, service.identity.slot, service.identity.generation};
    };
    if (attempt.queueContinuationCount != 0) {
        if (engine.config.blockFrames == 0 || engine.initialQueueLaneGroupsScratch.Capacity() == 0 ||
            scratch.initialFrontierSideCount >
                engine.initialQueueLaneGroupsScratch.Capacity() - 1u ||
            queueGroupCount + attempt.queueContinuationCount >
                engine.initialQueueLaneGroupsScratch.Capacity() - 1u -
                    scratch.initialFrontierSideCount)
            return false;
        const auto expectedCount = 1u +
            scratch.initialFrontierSideCount + queueGroupCount +
            attempt.queueContinuationCount;
        auto& captured = engine.initialQueueLaneGroupsScratch;
        const auto capturedCount =
            engine.timelinePool.CaptureImmediateLaneCohortGroups(
                attempt.root, captured.data(), captured.size());
        if (capturedCount > captured.size() ||
            capturedCount != (attempt.privateVcProducerCount == 0 ? expectedCount : attempt.originalLaneDemand.groups))
            return false;
        if (scratch.privateInitialVcPageCohort.laneAcceptedOriginals) {
            const auto& held = scratch.privateInitialVcPageCohort;
            if (held.laneOwnedGroupCount > storage.privateInitialVcLaneGroups.size()) return false;
            for (std::uint32_t group = 0; group < held.laneOwnedGroupCount; ++group) {
                std::uint32_t matches = 0;
                for (std::size_t index = 0; index < capturedCount; ++index)
                    matches += captured[index].identity == storage.privateInitialVcLaneGroups[group].schedule.identity;
                if (matches != 1) return false;
            }
        }
        const auto exactGroup = [&](
            const harken::ScheduleGroupSliceIdentity& identity,
            std::uint64_t frame) {
            std::size_t matches = 0;
            for (std::size_t index = 0; index < capturedCount; ++index)
                matches += captured[index].identity == identity &&
                    captured[index].dueQuantum ==
                        frame / engine.config.blockFrames;
            return identity.Exact() && matches == 1;
        };
        if (!exactGroup(descriptor.primary, anchor)) return false;
        for (std::uint32_t index = 0;
             index < scratch.initialFrontierSideCount; ++index)
            if (!exactGroup(storage.initialFrontierSides[index].group,
                    anchor)) return false;
        auto recordIndex = attempt.queueContinuationHead;
        for (std::uint32_t index = 0;
             index < attempt.queueContinuationCount; ++index) {
            if (recordIndex >= engine.queueContinuationRecords.size())
                return false;
            const auto& record = engine.queueContinuationRecords[recordIndex];
            const auto timing = std::find_if(
                engine.initialQueueTimingMembersScratch.begin(),
                engine.initialQueueTimingMembersScratch.begin() +
                    queueMemberCount, [&](const auto& candidate) {
                    return candidate.service == record.service;
                });
            const auto* holder = engine.ResolvePlayableService(record.service, record.ownerInstance, record.ownerEpoch);
            bool owned = false;
            if (holder == nullptr || !ownedQueue(*holder, &owned) ||
                !record.occupied || record.root != attempt.root ||
                record.attemptGeneration != attempt.generation ||
                timing == engine.initialQueueTimingMembersScratch.begin() +
                    queueMemberCount || (timing->groupCount != 2u && timing->groupCount != 3u) ||
                record.targetMember.Exact() != (timing->groupCount == 3u)) return false;
            if (!owned) { recordIndex = record.next; continue; }
            if (!exactGroup(record.prerequisiteMember, anchor) ||
                !exactGroup(record.primaryGroup,
                    timing->newGroupFrames[1]) ||
                !exactGroup(record.conditionalMember,
                    timing->newGroupFrames[1]) ||
                (timing->groupCount == 3u && !exactGroup(record.targetMember, timing->newGroupFrames[2]))) return false;
            recordIndex = record.next;
        }
        if (recordIndex != UINT32_MAX) return false;
    }
    const bool moveForward = anchor >= row.startFrame;
    const std::uint64_t shift = moveForward
        ? anchor - row.startFrame : row.startFrame - anchor;
    const auto canShiftRaw = [&](std::uint64_t value) {
        return moveForward ? value <= UINT64_MAX - shift : value >= shift;
    };
    const auto canShift = [&](std::uint64_t value) {
        return value == 0 || canShiftRaw(value);
    };
    const auto shiftFrame = [&](std::uint64_t& value) {
        if (value != 0) value = moveForward ? value + shift : value - shift;
    };
    const auto shiftTiming = [&](harken::EnginePlayableServiceRow& service,
                                 bool apply) {
        if (!canShift(service.startFrame) || !canShift(service.zeroWorkCompletionFrame) ||
            !ShiftVariableControlDerivedTiming(service, shift, moveForward, apply))
            return false;
        if (apply) {
            shiftFrame(service.startFrame);
            shiftFrame(service.zeroWorkCompletionFrame);
            service.schedule.entryAnchorFrame = anchor;
        }
        return true;
    };
    if (!shiftTiming(row, false)) return false;
    for (std::uint32_t index = 0;
         index < scratch.variableControlNestedVariableControlCount; ++index) {
        auto* service = engine.ResolvePlayableService(
            scratch.variableControlNestedServices[index]);
        if (service == nullptr || !shiftTiming(*service, false)) return false;
    }
    if (!shiftTiming(row, true)) return false;
    for (std::uint32_t index = 0;
         index < scratch.variableControlNestedVariableControlCount; ++index) {
        auto* service = engine.ResolvePlayableService(
            scratch.variableControlNestedServices[index]);
        if (service == nullptr || !shiftTiming(*service, true)) return false;
    }
    for (std::uint32_t leaf = 0; leaf < row.scheduleLeafCount; ++leaf) {
        std::size_t logicalSlot = 0;
        std::size_t physicalSlot = 0;
        if (!ResolveImmediateInitialMemberSlots(
                engine, row, leaf, &logicalSlot, &physicalSlot)) return false;
        auto* program = ResolveInitialMemberProgram(engine, logicalSlot);
        if (program == nullptr || program->events == nullptr ||
            program->events[0].frameOffsetFromEntry < 0 ||
            static_cast<std::uint64_t>(program->events[0].frameOffsetFromEntry) >
                UINT64_MAX - anchor) return false;
        const auto actual = anchor + static_cast<std::uint64_t>(
            program->events[0].frameOffsetFromEntry);
        if (program->armToken.renderSlot >=
            engine.timelineVoiceInstallIdentities.size()) return false;
        auto& installation = engine.timelineVoiceInstallIdentities[
            program->armToken.renderSlot];
        const auto render = (static_cast<std::uint64_t>(
            program->armToken.renderGeneration) << 32) |
            program->armToken.renderSlot;
        if (installation.renderHandle != render ||
            installation.startArm.slot != program->armToken.slot ||
            installation.startArm.generation != program->armToken.generation ||
            installation.onsetFrame !=
                engine.ReadPlayableMember(physicalSlot).startFrame) return false;
        const auto entryOrdinal = scratch.privateInitialVcPageCohort.laneEntryOrdinal;
        const auto failureOrdinal = entryOrdinal == UINT32_MAX ? leaf : entryOrdinal * 2u + leaf;
        if (engine.forceImmediateLaneBindLeafFailureForTest == failureOrdinal) {
            engine.forceImmediateLaneBindLeafFailureForTest = UINT32_MAX;
            return false;
        }
        if (!engine.timelineArms.BindPendingImmediateStart(
                program->armToken, actual, actual)) return false;
        program->entryAnchorFrame = anchor;
        engine.MutablePlayableMember(physicalSlot).startFrame = actual;
        installation.onsetFrame = actual;
    }
    if (!engine.decisions.PrepareFrontierActivation(
            scratch.frontierCoordinator, descriptor, engine.timelinePool)) return false;
    harken::FrontierGroupBinding coordinator{};
    coordinator.role = harken::FrontierGroupRole::Coordinator;
    coordinator.entry = descriptor.entry;
    coordinator.primary = descriptor.primary;
    coordinator.operation.kind = harken::FrontierOperationKind::Entry;
    coordinator.operation.owner = descriptor.entry.owner;
    coordinator.operation.order = descriptor.order;
    coordinator.operation.group = descriptor.primary;
    coordinator.operation.transport = scratch.continuationTransportEpoch;
    coordinator.operation.world = descriptor.worldGeneration;
    if (!engine.timelinePool.BindScheduleGroupFrontier(
            descriptor.primary, coordinator)) return false;
    for (std::uint32_t index = 0; index < scratch.initialFrontierSideCount; ++index) {
        const auto& side = storage.initialFrontierSides[index];
        auto* service = engine.ResolvePlayableService(side.service);
        harken::VariableControlActivationProof proof{};
        harken::SchedulePageGroupView group{};
        const bool activation = service != nullptr &&
            engine.variableControlInstances.ProveActivation(
                service->variableControlInstance, side.decision, &proof);
        if (!activation) return false;
        harken::FrontierGroupBinding binding{};
        binding.role = harken::FrontierGroupRole::EntryMember;
        binding.entry = descriptor.entry;
        binding.primary = descriptor.primary;
        binding.operation.kind = harken::FrontierOperationKind::Entry;
        binding.operation.owner = ownerIdentity(*service);
        const harken::ImmediateLaneEvent* sideEvent = nullptr;
        const auto* control = engine.decisions.PrepareFrontierControlProgram(side.decision, storage.generation);
        if (control == nullptr || attempt.entryEventCount > events.size()) return false;
        for (std::uint32_t eventIndex = 0; eventIndex < attempt.entryEventCount; ++eventIndex) {
            const auto& candidate = events[eventIndex];
            if (!(candidate.event.frontier.entry == descriptor.entry) ||
                !(candidate.event.frontier.group == side.group) ||
                candidate.event.frontier.entryEventOrdinal != index + 1u) continue;
            if (sideEvent != nullptr || candidate.futureGroupedStart || candidate.relativeFrame != 0 ||
                candidate.event.program.program != control ||
                candidate.event.program.programGeneration != control->generation ||
                candidate.event.frontier.owner != ownerIdentity(*service) ||
                candidate.event.logicCommitSequence != row.ticket ||
                candidate.event.executionOrdinal != row.Invocation().actionExecutionOrdinal ||
                candidate.event.ownerInstanceHandle != service->ownerInstance ||
                candidate.event.ownerInstanceScheduleEpoch != service->ownerEpoch) return false;
            sideEvent = &candidate;
        }
        if (sideEvent == nullptr) return false;
        const auto& sideKey = sideEvent->event;
        binding.operation.order = {anchor, sideKey.logicCommitSequence, sideKey.executionOrdinal,
            sideKey.eventIndex, sideKey.transactionOrdinal, sideKey.subeventPhase, sideKey.rowSequence};
        binding.operation.group = side.group;
        binding.operation.transport = scratch.continuationTransportEpoch;
        binding.operation.world = descriptor.worldGeneration;
        binding.operation.program = sideEvent->event.program.program;
        binding.operation.programGeneration = storage.generation;
        binding.variableSide = {proof.instance.slot, proof.instance.generation,
            static_cast<std::uint8_t>(proof.side), proof.sideGeneration,
            proof.bank.slot, proof.bank.generation};
        if (!engine.timelinePool.BindScheduleGroupFrontier(side.group, binding) ||
            !engine.timelinePool.ResolveScheduleGroupSliceProducer(side.group, &group) ||
            group.frontier == nullptr || group.lease == nullptr ||
            !engine.variableControlInstances.BindFrontierSide(
                proof.instance, *group.frontier, engine.timelinePool) ||
            !engine.decisions.BindFrontierDecision(
                side.decision, *group.frontier, engine.timelinePool)) return false;
        if (!service->frontierLifetimePin.Valid()) {
            if (!engine.decisions.AcquireFuturePin(
                    descriptor.entry.coordinator,
                    &service->frontierLifetimePin)) return false;
            service->frontierLifetimeEntry = descriptor.entry;
        } else if (!(service->frontierLifetimeEntry == descriptor.entry)) return false;
        for (std::uint32_t member = 0; member < group.memberCount; ++member) {
            const auto arm = group.members[member];
            if (arm.slot >= engine.initialFrontierArmPins.size()) return false;
            auto& owned = engine.initialFrontierArmPins[arm.slot];
            harken::TimelineArmObservation observation{};
            if (owned.pin.Valid() ||
                !engine.timelineArms.Observe(arm, &observation) ||
                observation.state != harken::ArmState::Armed ||
                observation.armedCompletionSequence == 0 ||
                !engine.armGroups.Acknowledge(side.armGroup, arm,
                    observation.armedCompletionSequence) ||
                !engine.timelineArms.PinFrontierReader(arm, &owned.pin)) return false;
            owned.arm = arm;
            owned.entry = descriptor.entry;
            if (!engine.timelineArms.BindFrontierAdmission(
                    arm, *group.frontier, *group.lease)) return false;
        }
        harken::ArmGroupSnapshot snapshot{};
        if (!engine.armGroups.Capture(side.armGroup, &snapshot) ||
            snapshot.state != harken::ArmGroupState::Ready) return false;
        harken::DecisionParticipantRef participant{};
        participant.kind = harken::DecisionParticipantKind::Variable;
        participant.slot = proof.instance.slot;
        participant.generation = proof.instance.generation;
        harken::DecisionCommitPayload commit{};
        commit.participants = &participant;
        commit.participantCount = 1;
        commit.pages = proof.side == harken::VariableControlSide::Discrete
            ? service->variableControlDiscretePages
            : service->variableControlContinuousPages;
        commit.armGroup = side.armGroup;
        if (!engine.decisions.Commit(side.decision, commit)) return false;
        (proof.side == harken::VariableControlSide::Discrete
            ? service->variableControlDiscreteDecisionCommitted
            : service->variableControlContinuousDecisionCommitted) = true;
    }
    const auto proveQueueDescendant = [&](
        const harken::EngineQueueContinuationRecord& record,
        const harken::EnginePlayableServiceRow& holder,
        const harken::QueueInstanceSnapshot& queue,
        harken::FrontierQueueDescendantIdentity* out) {
        if (out == nullptr || record.root != attempt.root ||
            record.attemptGeneration != attempt.generation ||
            record.ownerInstance != holder.ownerInstance ||
            record.ownerEpoch != holder.ownerEpoch ||
            queue.rootInstance != holder.ownerInstance ||
            !record.prerequisiteMember.Exact() ||
            &holder.Invocation() != &row.Invocation()) return false;
        if (holder.QueuePayload().queueCurrentScheduleLeafCount != 1 ||
            holder.QueuePayload().queueCurrentScheduleBase >=
                engine.PlayableMemberCount() ||
            holder.QueuePayload().queueCurrentScheduleBase >=
                engine.PlayableMemberCount()) return false;
        const std::size_t currentSlot =
            holder.QueuePayload().queueCurrentScheduleBase;
        const auto& currentMember =
            engine.ReadPlayableMemberReference(currentSlot);
        harken::EnginePlayableServiceRow* memberOwner = nullptr;
        std::size_t resolvedSlot = 0;
        if (!engine.ResolvePlayableMember(currentMember,
                &memberOwner, &resolvedSlot) ||
            memberOwner != &holder || resolvedSlot != currentSlot)
            return false;
        const auto currentLeaf = engine.playableInstances.Classify(
            currentMember.leaf);
        if (!currentLeaf.live ||
            currentLeaf.scheduleEpoch != currentMember.leafEpoch ||
            currentLeaf.parent != holder.ownerInstance) return false;
        const auto currentArm = engine.ReadPlayableMember(currentSlot).arm;
        harken::TimelineArmObservation arm{};
        if (!currentArm.Valid() ||
            !engine.timelineArms.Observe(currentArm, &arm) ||
            !arm.parentGroup.decision.Valid()) return false;
        const harken::EngineInitialFrontierSide* selectedSide = nullptr;
        for (std::uint32_t index = 0;
             index < scratch.initialFrontierSideCount; ++index) {
            const auto& side = storage.initialFrontierSides[index];
            if (side.decision.slot != arm.parentGroup.decision.slot ||
                side.decision.generation !=
                    arm.parentGroup.decision.generation) continue;
            if (selectedSide != nullptr) return false;
            selectedSide = &side;
        }
        if (selectedSide == nullptr) return false;
        const auto* selectedController =
            engine.ResolvePlayableService(selectedSide->service);
        if (selectedController == nullptr ||
            !selectedController->variableControlInstance.Valid() ||
            !selectedController->InvocationValid() ||
            &selectedController->Invocation() != &row.Invocation())
            return false;
        const harken::EnginePlayableServiceRow* service = &holder;
        std::uint32_t serviceDepth = 0;
        while (service != selectedController &&
               serviceDepth++ < engine.playableServices.size()) {
            const auto view = engine.playableInstances.Classify(
                service->ownerInstance);
            const auto* parent = engine.ResolvePlayableService(
                service->parentService);
            if (!view.live || view.scheduleEpoch != service->ownerEpoch ||
                parent == nullptr || !parent->InvocationValid() ||
                &parent->Invocation() != &row.Invocation() ||
                view.parent != parent->ownerInstance ||
                service->parentService.token != parent->identity ||
                service->parentService.owner != parent->ownerInstance ||
                service->parentService.epoch != parent->ownerEpoch)
                return false;
            service = parent;
        }
        if (service != selectedController) return false;
        std::uint32_t queueNode = UINT32_MAX;
        for (std::uint32_t index = 0;
             index < scratch.frontierPolicyCount; ++index) {
            const auto& node = storage.frontierPolicies[index];
            if (node.instance != record.ownerInstance ||
                node.instanceEpoch != record.ownerEpoch) continue;
            if (queueNode != UINT32_MAX) return false;
            queueNode = index;
        }
        if (queueNode == UINT32_MAX) return false;
        const harken::EnginePlayableServiceRow* controller = nullptr;
        const harken::EngineFrontierWorkItem* selectedBranch = nullptr;
        std::uint32_t cursor = queueNode;
        for (std::uint32_t depth = 0;
             depth < scratch.frontierPolicyCount; ++depth) {
            const auto& node = storage.frontierPolicies[cursor];
            const auto view = engine.playableInstances.Classify(node.instance);
            if (!view.live || view.scheduleEpoch != node.instanceEpoch)
                return false;
            if (node.parentIndex == UINT32_MAX) {
                const auto rootView = engine.playableInstances.Classify(
                    row.rootInstance);
                if (!rootView.live ||
                    rootView.scheduleEpoch != row.ownerEpoch ||
                    view.parent != row.rootInstance) return false;
                if (selectedController != &row) return false;
                controller = selectedController;
                selectedBranch = &node;
                break;
            }
            if (node.parentIndex >= cursor) return false;
            const auto& parent = storage.frontierPolicies[node.parentIndex];
            const auto parentView = engine.playableInstances.Classify(
                parent.instance);
            if (!parentView.live ||
                parentView.scheduleEpoch != parent.instanceEpoch ||
                view.parent != parent.instance) return false;
            if (parent.controlBank.Valid() &&
                parent.instance == selectedController->ownerInstance &&
                parent.instanceEpoch == selectedController->ownerEpoch) {
                controller = selectedController;
                selectedBranch = &node;
                break;
            }
            cursor = node.parentIndex;
        }
        if (controller == nullptr || selectedBranch == nullptr ||
            !controller->variableControlInstance.Valid() ||
            !controller->InvocationValid() ||
            &controller->Invocation() != &row.Invocation()) return false;
        std::uint32_t selectedCount = 0;
        for (std::uint32_t index = 0;
             index < controller->variableControlChildCount; ++index)
            selectedCount +=
                controller->variableControlChildInstances[index] ==
                    selectedBranch->instance &&
                controller->variableControlChildEpochs[index] ==
                    selectedBranch->instanceEpoch;
        if (selectedCount != 1) return false;
        const bool discrete =
            arm.parentGroup.decision.slot ==
                controller->variableControlDiscreteDecision.slot &&
            arm.parentGroup.decision.generation ==
                controller->variableControlDiscreteDecision.generation;
        const bool continuous =
            arm.parentGroup.decision.slot ==
                controller->variableControlContinuousDecision.slot &&
            arm.parentGroup.decision.generation ==
                controller->variableControlContinuousDecision.generation;
        if (discrete == continuous ||
            (selectedBranch->parentIndex != UINT32_MAX &&
             selectedBranch->continuousMember != continuous)) return false;
        const auto decision = arm.parentGroup.decision;
        const auto group = continuous
            ? controller->InitialLaneContinuousGroup()
            : controller->InitialLaneDiscreteGroup();
        const auto bank = continuous
            ? controller->variableControlContinuousBank
            : controller->variableControlDiscreteBank;
        harken::VariableControlActivationProof activation{};
        if (!decision.Valid() || !group.Exact() || !bank.Valid() ||
            !engine.variableControlInstances.ProveActivation(
                controller->variableControlInstance, decision,
                &activation) ||
            activation.side != (continuous
                ? harken::VariableControlSide::Continuous
                : harken::VariableControlSide::Discrete) ||
            activation.bank.slot != bank.slot ||
            activation.bank.generation != bank.generation)
            return false;
        std::uint32_t matchingSides = 0;
        harken::FrontierQueueDescendantIdentity proven{};
        for (std::uint32_t index = 0;
             index < scratch.initialFrontierSideCount; ++index) {
            const auto& side = storage.initialFrontierSides[index];
            if (&side != selectedSide ||
                side.service.token != controller->identity ||
                side.service.owner != controller->ownerInstance ||
                side.service.epoch != controller->ownerEpoch ||
                side.decision.slot != decision.slot ||
                side.decision.generation != decision.generation ||
                !(side.group == group)) continue;
            harken::SchedulePageGroupView sideView{};
            if (!engine.timelinePool.ResolveScheduleGroupSliceProducer(
                    side.group, &sideView) ||
                sideView.frontier == nullptr ||
                sideView.frontier->role !=
                    harken::FrontierGroupRole::EntryMember ||
                !(sideView.frontier->entry == descriptor.entry) ||
                !(sideView.frontier->primary == descriptor.primary) ||
                !(sideView.frontier->operation.group == side.group) ||
                !(sideView.frontier->operation.owner ==
                    ownerIdentity(*controller)) ||
                !sideView.frontier->variableSide.Valid() ||
                sideView.frontier->variableSide.side !=
                    static_cast<std::uint8_t>(continuous
                        ? harken::VariableControlSide::Continuous
                        : harken::VariableControlSide::Discrete) ||
                sideView.frontier->variableSide.bankSlot != bank.slot ||
                sideView.frontier->variableSide.bankGeneration !=
                    bank.generation ||
                sideView.frontier->variableSide.slot !=
                    activation.instance.slot ||
                sideView.frontier->variableSide.generation !=
                    activation.instance.generation ||
                sideView.frontier->variableSide.sideGeneration !=
                    activation.sideGeneration) return false;
            ++matchingSides;
            if (!proven.Freeze(side.group,
                    sideView.frontier->variableSide)) return false;
        }
        if (matchingSides != 1 || !proven.Valid()) return false;
        *out = proven;
        return true;
    };
    if (attempt.queueContinuationCount != 0) {
        if (ownedContinuationCount >
            storage.initialFrontierParticipants.size() -
                scratch.initialFrontierSideCount)
            return false;
        auto recordIndex = attempt.queueContinuationHead;
        std::uint32_t ownedIndex = 0;
        for (std::uint32_t index = 0;
             index < attempt.queueContinuationCount; ++index) {
            if (recordIndex >= engine.queueContinuationRecords.size())
                return false;
            auto& record = engine.queueContinuationRecords[recordIndex];
            auto* holder = engine.ResolvePlayableService(
                record.service, record.ownerInstance, record.ownerEpoch);
            const auto timing = std::find_if(
                engine.initialQueueTimingMembersScratch.begin(),
                engine.initialQueueTimingMembersScratch.begin() +
                    queueMemberCount, [&](const auto& candidate) {
                    return candidate.service == record.service;
                });
            harken::QueueInstanceSnapshot queue{};
            bool owned = false;
            if (holder == nullptr || !ownedQueue(*holder, &owned) || !holder->InvocationValid() ||
                timing == engine.initialQueueTimingMembersScratch.begin() +
                    queueMemberCount || !holder->queueFirstContinuationLane ||
                holder->initialQueueEntryDecision.slot !=
                    record.initialDecision.slot ||
                holder->initialQueueEntryDecision.generation !=
                    record.initialDecision.generation ||
                holder->QueueFiling().queueDecision.slot != record.memberDecision.slot ||
                holder->QueueFiling().queueDecision.generation !=
                    record.memberDecision.generation ||
                holder->queueInstance.slot != record.queue.slot ||
                holder->queueInstance.generation !=
                    record.queue.generation ||
                !engine.queueInstances.Capture(record.queue, &queue) ||
                queue.pendingVersion == 0) return false;
            if (!owned) { recordIndex = record.next; continue; }
            harken::FrontierGroupBinding initial{};
            initial.role = harken::FrontierGroupRole::EntryMember;
            initial.entry = descriptor.entry;
            initial.primary = descriptor.primary;
            initial.operation.kind =
                harken::FrontierOperationKind::Entry;
            initial.operation.owner = ownerIdentity(*holder);
            const auto initialOffset = static_cast<std::uint64_t>(
                scratch.initialFrontierSideCount) + ownedIndex + 1u;
            if (initialOffset > UINT32_MAX - descriptor.order.eventIndex ||
                initialOffset > UINT32_MAX - descriptor.order.transactionOrdinal ||
                initialOffset > UINT64_MAX - descriptor.order.rowSequence) return false;
            initial.operation.order = descriptor.order;
            initial.operation.order.eventIndex += static_cast<std::uint32_t>(initialOffset);
            initial.operation.order.transactionOrdinal += static_cast<std::uint32_t>(initialOffset);
            initial.operation.order.rowSequence += initialOffset;
            initial.operation.order.subeventPhase = 10u;
            initial.operation.group = record.prerequisiteMember;
            initial.operation.transport =
                scratch.continuationTransportEpoch;
            initial.operation.world = descriptor.worldGeneration;
            initial.queueInitial = {record.queue.slot,
                record.queue.generation, queue.logicMirror.version,
                queue.programSemanticFingerprint};
            const auto& queueOwner = initial.operation.owner;
            const auto& rootOwner = descriptor.entry.owner;
            const bool directQueueOwner = queueOwner == rootOwner ||
                (queueOwner.parent == rootOwner.child &&
                 queueOwner.parentEpoch == rootOwner.childEpoch &&
                 queueOwner.invocation == rootOwner.invocation &&
                 queueOwner.invocationEpoch == rootOwner.invocationEpoch);
            harken::FrontierQueueDescendantIdentity queueDescendant{};
            if (!directQueueOwner &&
                !proveQueueDescendant(record, *holder, queue,
                                      &queueDescendant)) return false;
            initial.queueDescendant = queueDescendant;
            harken::SchedulePageGroupView initialGroup{};
            if (!engine.timelinePool.BindScheduleGroupFrontier(
                    record.prerequisiteMember, initial) ||
                !engine.timelinePool.ResolveScheduleGroupSliceProducer(
                    record.prerequisiteMember, &initialGroup) ||
                initialGroup.frontier == nullptr ||
                initialGroup.lease == nullptr ||
                !engine.queueInstances.BindFrontierInitial(record.queue,
                    *initialGroup.frontier, engine.timelinePool) ||
                !engine.decisions.BindFrontierDecision(
                    record.initialDecision, *initialGroup.frontier,
                    engine.timelinePool)) return false;
            harken::ArmGroupSnapshot initialArms{};
            if (!engine.armGroups.Capture(
                    holder->QueuePayload().queueInitialLaneArmGroup, &initialArms) ||
                initialArms.state != harken::ArmGroupState::Ready)
                return false;
            harken::DecisionParticipantRef queueParticipant{};
            queueParticipant.kind =
                harken::DecisionParticipantKind::QueueInstance;
            queueParticipant.slot = record.queue.slot;
            queueParticipant.generation = record.queue.generation;
            harken::DecisionCommitPayload initialCommit{};
            initialCommit.participants = &queueParticipant;
            initialCommit.participantCount = 1;
            initialCommit.pages = {
                static_cast<std::uint32_t>(
                    record.prerequisiteMember.committedRow),
                record.prerequisiteMember.rowClaimGeneration};
            initialCommit.armGroup = holder->QueuePayload().queueInitialLaneArmGroup;
            if (!engine.decisions.Commit(
                    record.initialDecision, initialCommit)) return false;
            if (!holder->frontierLifetimePin.Valid()) {
                if (!engine.decisions.AcquireFuturePin(
                        descriptor.entry.coordinator,
                        &holder->frontierLifetimePin)) return false;
                holder->frontierLifetimeEntry = descriptor.entry;
            } else if (!(holder->frontierLifetimeEntry ==
                         descriptor.entry)) return false;
            storage.initialFrontierParticipants[
                scratch.initialFrontierSideCount + ownedIndex] = {
                harken::DecisionParticipantKind::Subdecision,
                record.initialDecision.slot,
                record.initialDecision.generation};
            auto& next = record.descriptor;
            next.order.executeFrame = timing->newGroupFrames[1];
            if (!next.Valid() ||
                !engine.decisions.PrepareFrontierActivation(
                    record.coordinator, next,
                    engine.timelinePool)) return false;
            harken::FrontierGroupBinding nextCoordinator{};
            nextCoordinator.role =
                harken::FrontierGroupRole::Coordinator;
            nextCoordinator.entry = next.entry;
            nextCoordinator.prerequisite = descriptor.entry;
            nextCoordinator.prerequisiteMember =
                record.prerequisiteMember;
            nextCoordinator.primary = next.primary;
            nextCoordinator.operation.kind =
                harken::FrontierOperationKind::Entry;
            nextCoordinator.operation.owner = next.entry.owner;
            nextCoordinator.operation.order = next.order;
            nextCoordinator.operation.group = next.primary;
            nextCoordinator.operation.transport =
                scratch.continuationTransportEpoch;
            nextCoordinator.operation.world = next.worldGeneration;
            if (!engine.timelinePool.BindScheduleGroupFrontier(
                    next.primary, nextCoordinator)) return false;
            harken::FrontierGroupBinding conditional{};
            conditional.role =
                harken::FrontierGroupRole::EntryMember;
            conditional.entry = next.entry;
            conditional.primary = next.primary;
            conditional.operation.kind =
                harken::FrontierOperationKind::Dependent;
            conditional.operation.owner = ownerIdentity(*holder);
            conditional.operation.order = {
                timing->newGroupFrames[1], row.ticket,
                row.Invocation().actionExecutionOrdinal,
                ownedIndex + 1u, ownedIndex + 1u, 11u, ownedIndex + 2u};
            conditional.operation.group = record.conditionalMember;
            conditional.operation.transport =
                scratch.continuationTransportEpoch;
            conditional.operation.world = next.worldGeneration;
            conditional.queueConditional = {record.queue.slot,
                record.queue.generation, queue.logicMirror.version,
                queue.pendingVersion, holder->QueuePayload().queueCurrentOccurrence,
                holder->QueueFiling().queueSuccessorOccurrence};
            const bool natural = timing->groupCount == 3u;
            if (record.targetMember.Exact() != natural) return false;
            if (holder->QueueFiling().queueTransition.Valid()) {
                harken::TransitionInstanceSnapshot gate{};
                if (!engine.transitionInstances.Capture(holder->QueueFiling().queueTransition, &gate) ||
                    gate.state != harken::TransitionAudibleGateState::Replaceable ||
                    gate.audibleFrame != next.order.executeFrame || gate.retiredAtAudioSequence != 0u) return false;
                conditional.transition = {holder->QueueFiling().queueTransition.slot, holder->QueueFiling().queueTransition.generation, gate.audibleFrame};
            } else if (natural) return false;
            record.version = {queue.pendingVersion};
            for (std::uint32_t slice = 0; slice < (natural ? 2u : 1u); ++slice) {
                auto binding = conditional;
                const auto identity = slice == 0u ? record.conditionalMember : record.targetMember;
                binding.role = slice == 0u ? harken::FrontierGroupRole::EntryMember : harken::FrontierGroupRole::Future;
                binding.operation.group = identity;
                binding.operation.order.executeFrame = timing->newGroupFrames[slice + 1u];
                if (!CaptureOriginalQueueTimingOrdinal(engine, record.service,
                        binding.operation.order.executeFrame, queueProgramCount,
                        &binding.operation.order.executionOrdinal)) return false;
                if (slice != 0u) ++binding.operation.order.rowSequence;
                harken::SchedulePageGroupView native{};
                if (!engine.timelinePool.BindScheduleGroupFrontier(identity, binding) ||
                    !engine.timelinePool.ResolveScheduleGroupSliceProducer(identity, &native) ||
                    native.frontier == nullptr || native.lease == nullptr ||
                    !engine.queueInstances.BindFrontierConditional(record.queue, *native.frontier, engine.timelinePool) ||
                    !engine.decisions.BindFrontierDecision(record.memberDecision, *native.frontier, engine.timelinePool)) return false;
                if (holder->QueueFiling().queueTransition.Valid()) {
                    if (!engine.transitionInstances.BindFrontier(holder->QueueFiling().queueTransition, *native.frontier, engine.timelinePool)) return false;
                    record.sourceTransitionBinding = holder->QueueFiling().queueTransition;
                }
                for (std::uint16_t member = 0; member < native.memberCount; ++member) {
                    if (natural && (slice == 0u ? member >= native.sourceControlCount : member < native.sourceControlCount)) continue;
                    if (native.members == nullptr) return false;
                    const auto arm = native.members[member];
                    const auto program = std::find_if(engine.initialQueueTimingProgramsScratch.begin(),
                        engine.initialQueueTimingProgramsScratch.begin() + queueProgramCount, [&](const auto& candidate) {
                        return candidate.arm.slot == arm.slot && candidate.arm.generation == arm.generation;
                    });
                    harken::TimelineArmObservation observation{};
                    if (program == engine.initialQueueTimingProgramsScratch.begin() + queueProgramCount ||
                        arm.slot >= engine.initialFrontierArmPins.size() ||
                        !engine.timelineArms.BindPendingImmediateStart(arm, program->newArmStartFrame, program->newArmDeadline) ||
                        !engine.timelineArms.Observe(arm, &observation) || observation.state != harken::ArmState::Armed ||
                        observation.armedCompletionSequence == 0 ||
                        !engine.armGroups.Acknowledge(holder->QueueFiling().queueArmGroup, arm, observation.armedCompletionSequence)) return false;
                    auto& owned = engine.initialFrontierArmPins[arm.slot];
                    if (owned.pin.Valid() || !engine.timelineArms.PinFrontierReader(arm, &owned.pin)) return false;
                    owned.arm = arm;
                    owned.entry = next.entry;
                    if (!engine.timelineArms.BindFrontierAdmission(arm, *native.frontier, *native.lease)) return false;
                }
            }
            harken::ArmGroupSnapshot conditionalArms{};
            if (!engine.armGroups.Capture(
                    holder->QueueFiling().queueArmGroup, &conditionalArms) ||
                conditionalArms.state != harken::ArmGroupState::Ready)
                return false;
            harken::DecisionCommitPayload conditionalCommit{};
            conditionalCommit.participants = &queueParticipant;
            conditionalCommit.participantCount = 1;
            conditionalCommit.pages = {
                static_cast<std::uint32_t>(
                    record.conditionalMember.committedRow),
                record.conditionalMember.rowClaimGeneration};
            conditionalCommit.armGroup = holder->QueueFiling().queueArmGroup;
            if (!engine.decisions.Commit(record.memberDecision,
                    conditionalCommit)) return false;
            holder->QueueFiling().queueDecisionCommitted = true;
            ++ownedIndex;
            recordIndex = record.next;
        }
        if (recordIndex != UINT32_MAX || ownedIndex != ownedContinuationCount) return false;
    }
    for (std::size_t index = 0; index < queueMemberCount; ++index) {
        const auto& timing = engine.initialQueueTimingMembersScratch[index];
        auto holder = std::find_if(engine.playableServices.begin(),
            engine.playableServices.end(), [&](const auto& candidate) {
                return candidate.identity == timing.service &&
                    candidate.queueTimingPending &&
                    candidate.PendingImmediateCohortRoot() == attempt.root;
            });
        if (holder == engine.playableServices.end()) return false;
        bool owned = false;
        if (!ownedQueue(*holder, &owned)) return false;
        if (!owned) continue;
        if (holder->queueFirstContinuationLane) continue;
        if (timing.groupCount == 0 &&
            IsInitialQueueTimingOnlyCurrent(*holder)) continue;
        if (timing.groupCount != 2u ||
            holder->QueueFiling().queueTransitionGroupArmCount != 2u ||
            holder->QueueFiling().queueSourceControlArmCount != 1u) return false;
        harken::EngineQueueFutureRecord* future = nullptr;
        auto futureIndex = attempt.queueFutureHead;
        for (std::uint32_t candidate = 0;
             candidate < attempt.queueFutureCount; ++candidate) {
            if (futureIndex >= engine.queueFutureRecords.size()) return false;
            auto& record = engine.queueFutureRecords[futureIndex];
            if (record.occupied && record.root == attempt.root &&
                record.attemptGeneration == attempt.generation &&
                record.service == holder->identity) {
                if (future != nullptr) return false;
                future = &record;
            }
            futureIndex = record.next;
        }
        if (future == nullptr || futureIndex != UINT32_MAX ||
            !future->coordinator.Valid() || !future->descriptor.Valid())
            return false;
        auto& captured = engine.initialQueueLaneGroupsScratch;
        const auto capturedCount =
            engine.timelinePool.CaptureImmediateLaneCohortGroups(
                attempt.root, captured.data(), captured.size());
        if (capturedCount > captured.size()) return false;
        harken::ScheduleGroupSliceIdentity identities[2]{};
        future->bindingArmPinEntry = descriptor.entry;
        for (std::uint32_t slice = 0; slice < 2u; ++slice) {
            std::uint32_t matches = 0;
            for (std::size_t candidate = 0; candidate < capturedCount;
                 ++candidate) {
                const auto& identity = captured[candidate].identity;
                if (identity.decision.slot !=
                        holder->initialQueueEntryDecision.slot ||
                    identity.decision.generation !=
                        holder->initialQueueEntryDecision.generation ||
                    identity.sliceIndex != slice ||
                    captured[candidate].dueQuantum !=
                        timing.newGroupFrames[slice] /
                            engine.config.blockFrames) continue;
                identities[slice] = identity;
                ++matches;
            }
            if (matches != 1u) return false;
        }
        harken::QueueInstanceSnapshot queue{};
        harken::TransitionInstanceSnapshot gate{};
        if (!engine.queueInstances.Capture(holder->queueInstance, &queue) ||
            !engine.transitionInstances.Capture(holder->QueueFiling().queueTransition,
                &gate)) return false;
        std::uint32_t prerequisiteCount = 0;
        for (std::uint32_t sideIndex = 0;
             sideIndex < scratch.initialFrontierSideCount; ++sideIndex) {
            const auto& side = storage.initialFrontierSides[sideIndex];
            const auto* service = engine.ResolvePlayableService(side.service);
            if (service == nullptr ||
                service->ownerInstance != ownerIdentity(*holder).parent)
                continue;
            future->prerequisiteMember = side.group;
            ++prerequisiteCount;
        }
        if (prerequisiteCount != 1u || future->parentPin.Valid() ||
            future->prerequisiteMemberPin.Valid() ||
            !engine.decisions.AcquireFuturePin(
                descriptor.entry.coordinator, &future->parentPin) ||
            !engine.timelinePool.AcquireScheduleGroupReader(
                future->prerequisiteMember,
                &future->prerequisiteMemberPin)) return false;
        future->parentEntry = descriptor.entry;
        future->descriptor.order.executeFrame = timing.newGroupFrames[0];
        if (!engine.decisions.PrepareFrontierActivation(
                future->coordinator, future->descriptor,
                engine.timelinePool)) return false;
        harken::FrontierGroupBinding childCoordinator{};
        childCoordinator.role = harken::FrontierGroupRole::Coordinator;
        childCoordinator.entry = future->descriptor.entry;
        childCoordinator.prerequisite = descriptor.entry;
        childCoordinator.prerequisiteMember = future->prerequisiteMember;
        childCoordinator.primary = future->descriptor.primary;
        childCoordinator.operation.kind =
            harken::FrontierOperationKind::Entry;
        childCoordinator.operation.owner = future->descriptor.entry.owner;
        childCoordinator.operation.order = future->descriptor.order;
        childCoordinator.operation.group = future->descriptor.primary;
        childCoordinator.operation.transport =
            scratch.continuationTransportEpoch;
        childCoordinator.operation.world = descriptor.worldGeneration;
        if (!engine.timelinePool.BindScheduleGroupFrontier(
                future->primaryGroup, childCoordinator)) return false;
        for (std::uint32_t slice = 0; slice < 2u; ++slice) {
            harken::FrontierGroupBinding binding{};
            binding.role = slice == 0u ?
                harken::FrontierGroupRole::EntryMember :
                harken::FrontierGroupRole::Future;
            binding.entry = future->descriptor.entry;
            binding.primary = future->descriptor.primary;
            binding.operation.kind =
                harken::FrontierOperationKind::Dependent;
            binding.operation.owner = ownerIdentity(*holder);
            binding.operation.order = {timing.newGroupFrames[slice],
                row.ticket, row.Invocation().actionExecutionOrdinal,
                static_cast<std::uint32_t>(index + 1u),
                static_cast<std::uint32_t>(index + 1u),
                static_cast<std::uint32_t>(slice == 0u ? 30u : 40u),
                static_cast<std::uint32_t>(index + slice + 2u)};
            if (!CaptureOriginalQueueTimingOrdinal(engine, timing.service,
                    binding.operation.order.executeFrame, queueProgramCount,
                    &binding.operation.order.executionOrdinal)) return false;
            binding.operation.group = identities[slice];
            binding.operation.transport =
                scratch.continuationTransportEpoch;
            binding.operation.world = descriptor.worldGeneration;
            binding.queueInitial = {holder->queueInstance.slot,
                holder->queueInstance.generation,
                queue.logicMirror.version,
                queue.programSemanticFingerprint};
            if (slice == 1u && holder->QueuePayload().canonicalInitialQueueDecision.Valid()) {
                if (!SameCanonicalDecision(holder->QueuePayload().canonicalInitialQueueDecision, identities[slice].decision) ||
                    !SameCanonicalDecision(holder->QueueFiling().queueDecision, identities[slice].decision) ||
                    !SameCanonicalDecision(holder->initialQueueEntryDecision, identities[slice].decision)) return false;
                binding.canonicalInitialCompletion = true;
                binding.queueInitialCompletion = {holder->queueInstance.slot,
                    holder->queueInstance.generation, queue.logicMirror.version, queue.pendingVersion,
                    holder->QueuePayload().queueCurrentOccurrence, holder->QueueFiling().queueSuccessorOccurrence};
                if (!binding.queueInitialCompletion.Valid()) return false;
            }
            binding.transition = {holder->QueueFiling().queueTransition.slot,
                holder->QueueFiling().queueTransition.generation, gate.audibleFrame};
            harken::SchedulePageGroupView group{};
            if (!engine.timelinePool.BindScheduleGroupFrontier(
                    identities[slice], binding) ||
                !engine.timelinePool.ResolveScheduleGroupSliceProducer(
                    identities[slice], &group) ||
                group.frontier == nullptr || group.lease == nullptr ||
                (slice == 0u && !engine.queueInstances.BindFrontierInitial(
                    holder->queueInstance, *group.frontier,
                    engine.timelinePool)) ||
                !engine.decisions.BindFrontierDecision(
                    holder->initialQueueEntryDecision,
                    *group.frontier, engine.timelinePool) ||
                (slice == 0u &&
                 !engine.transitionInstances.BindFrontier(holder->QueueFiling().queueTransition,
                     *group.frontier, engine.timelinePool)))
                return false;
            if (slice == 0u) future->sourceTransitionBinding = holder->QueueFiling().queueTransition;
            const auto arm = holder->QueueFiling().queueTransitionGroupArms[slice];
            const auto program = std::find_if(
                engine.initialQueueTimingProgramsScratch.begin(),
                engine.initialQueueTimingProgramsScratch.begin() +
                    queueProgramCount, [&](const auto& candidate) {
                    return candidate.arm.slot == arm.slot &&
                        candidate.arm.generation == arm.generation &&
                        candidate.arm.renderSlot == arm.renderSlot &&
                        candidate.arm.renderGeneration ==
                            arm.renderGeneration;
                });
            harken::TimelineArmObservation observation{};
            if (program ==
                    engine.initialQueueTimingProgramsScratch.begin() +
                        queueProgramCount ||
                arm.slot >= engine.initialFrontierArmPins.size())
                return false;
            const bool rebound = engine.timelineArms.BindPendingImmediateStart(
                arm, program->newArmStartFrame,
                program->newArmDeadline);
            const bool observed = rebound &&
                engine.timelineArms.Observe(arm, &observation);
            const bool acknowledged = observed &&
                observation.state == harken::ArmState::Armed &&
                observation.armedCompletionSequence != 0 &&
                engine.armGroups.Acknowledge(holder->QueueFiling().queueArmGroup,
                    arm, observation.armedCompletionSequence);
            if (!acknowledged) return false;
            auto& owned = engine.initialFrontierArmPins[arm.slot];
            if (owned.pin.Valid() ||
                !engine.timelineArms.PinFrontierReader(arm, &owned.pin))
                return false;
            owned.arm = arm;
            owned.entry = descriptor.entry;
            if (!engine.timelineArms.BindFrontierAdmission(
                    arm, *group.frontier, *group.lease))
                return false;
        }
        harken::ArmGroupSnapshot armGroup{};
        if (!engine.armGroups.Capture(holder->QueueFiling().queueArmGroup,
                &armGroup) ||
            armGroup.state != harken::ArmGroupState::Ready)
            return false;
        harken::DecisionParticipantRef participant{};
        participant.kind = harken::DecisionParticipantKind::QueueInstance;
        participant.slot = holder->queueInstance.slot;
        participant.generation = holder->queueInstance.generation;
        harken::DecisionCommitPayload commit{};
        commit.participants = &participant;
        commit.participantCount = 1;
        commit.pages = {
            static_cast<std::uint32_t>(identities[0].committedRow),
            identities[0].rowClaimGeneration};
        commit.armGroup = holder->QueueFiling().queueArmGroup;
        const bool canonical = SameCanonicalDecision(holder->QueuePayload().canonicalInitialQueueDecision,
            holder->initialQueueEntryDecision);
        const auto& canonicalRequest = holder->CanonicalInitialQueueRequest();
        harken::TransitionInstanceSnapshot canonicalGate{};
        if (canonical && (!SameCanonicalDecision(holder->QueueFiling().queueDecision, holder->initialQueueEntryDecision) ||
                !SameCanonicalDecision(identities[0].decision, holder->initialQueueEntryDecision) ||
                !SameCanonicalDecision(identities[1].decision, holder->initialQueueEntryDecision) ||
                !holder->InvocationValid() || canonicalRequest.sliceCount != 2 ||
                canonicalRequest.world != holder->Invocation().worldGeneration ||
                canonicalRequest.transport != engine.timelinePool.Epoch() ||
                canonicalRequest.expectedContinuationGeneration != holder->invocationGeneration ||
                canonicalRequest.ticket.sequence != holder->ticket ||
                canonicalRequest.transitionGate.slot != holder->QueueFiling().queueTransition.slot ||
                canonicalRequest.transitionGate.generation != holder->QueueFiling().queueTransition.generation ||
                !engine.transitionInstances.Capture(holder->QueueFiling().queueTransition, &canonicalGate) ||
                !engine.decisions.IsOpen(holder->initialQueueEntryDecision))) return false;
        if (!engine.decisions.Commit(
                holder->initialQueueEntryDecision, commit))
            return false;
        if (canonical) holder->QueueFiling().queueDecisionCommitted = true;
    }
    harken::DecisionCommitPayload commit{};
    commit.participants = storage.initialFrontierParticipants.data();
    commit.participantCount = scratch.initialFrontierSideCount +
        ownedContinuationCount;
    commit.pages = {static_cast<std::uint32_t>(descriptor.primary.committedRow),
        descriptor.primary.rowClaimGeneration};
    commit.armGroup = scratch.frontierCoordinatorGroup;
    if (!engine.decisions.Commit(scratch.frontierCoordinator, commit))
        return false;
    return true;
}

bool PublishPendingVariableControlLane(harken::Engine& engine,
    harken::EnginePlayableServiceRow& row,
    harken::EngineActionPlayScratch& scratch,
    harken::EngineImmediateEntryAttempt& attempt,
    std::uint64_t anchor,
    std::size_t queueMemberCount,
    std::size_t queueProgramCount,
    std::size_t queueGroupCount) noexcept {
    auto& storage = scratch.storage;
    auto& descriptor = scratch.frontierDescriptor;
    auto* nativeOwner = engine.OriginalPendingVariableGroupForPublication(scratch, attempt);
    if (nativeOwner == nullptr) return false;
    const auto findTimingHolder = [&](harken::EnginePlayableServiceToken token)
        -> harken::EnginePlayableServiceRow* {
        auto holder = std::find_if(engine.playableServices.begin(),
            engine.playableServices.end(), [&](auto& candidate) {
                return candidate.identity == token &&
                    candidate.queueTimingPending &&
                    candidate.PendingImmediateCohortRoot() == attempt.root;
            });
        return holder == engine.playableServices.end() ? nullptr : &*holder;
    };
    for (std::uint32_t index = 0; index < scratch.initialFrontierSideCount; ++index) {
        const auto& side = storage.initialFrontierSides[index];
        const auto* service = engine.ResolvePlayableService(side.service);
        if (service == nullptr || !service->InvocationValid() ||
            &service->Invocation() != &row.Invocation() ||
            service->Invocation().actionFiring != attempt.root ||
            !(service->frontierLifetimeEntry == descriptor.entry)) return false;
        if (service != &row &&
            (service->phase != harken::EnginePlayableStartPhase::AwaitingArmAck ||
             service->controlLifecycle != harken::PlayableControlLifecycle::Preparing ||
             !IsPlayableServiceDescendant(engine, *service, row))) return false;
    }
    if (!engine.immediateActionLane.PinGroups(attempt.lane,
            engine.timelinePool, engine.decisions,
            engine.config.maxScheduleGroupHeadersPerPage)) return false;
    if (!engine.immediateActionLane.PinArms(attempt.lane,
            engine.timelineArms)) return false;
    if (!CapturePendingPrivateVcLaneEntryMapping(engine, row, scratch, attempt)) return false;
    for (std::size_t index = 0; index < queueMemberCount; ++index) {
        const auto& timing = engine.initialQueueTimingMembersScratch[index];
        const auto* holder = findTimingHolder(timing.service);
        if (holder == nullptr ||
            holder->QueueFiling().queueSuccessorProgramBank != timing.successorBank ||
            holder->QueueFiling().queueSuccessorHasZeroWorkCompletion !=
                timing.successorHasZeroWorkCompletion ||
            holder->QueueFiling().queueSuccessorZeroWorkCompletionFrame !=
                timing.oldSuccessorZeroWorkCompletionFrame) return false;
    }
    if (!engine.CanTransferPendingVariableQueueNativeOrigins(scratch, attempt)) return false;
    PendingSelectionCensusPublication selection(engine, attempt);
    if (!selection.Prepare()) return false;
    for (std::size_t index = 0; index < queueMemberCount; ++index) {
        const auto& timing = engine.initialQueueTimingMembersScratch[index];
        if (timing.successorHasZeroWorkCompletion)
            findTimingHolder(timing.service)->QueueFiling().queueSuccessorZeroWorkCompletionFrame =
                timing.newSuccessorZeroWorkCompletionFrame;
    }
    ApplyInitialQueueSuccessorStartMirrors(engine, attempt, queueProgramCount, false);
    bool successorMirrorExposed = false;
    std::uint32_t publishIndex = 0;
    const auto failAfterSuccessorMirror = [&]() {
        attempt.producerAbortFullyPrivate = !successorMirrorExposed;
        attempt.producerAbortPartialArmPublished =
            successorMirrorExposed && publishIndex == 2;
        if (!successorMirrorExposed) {
            for (std::size_t index = 0; index < queueMemberCount; ++index) {
                const auto& timing =
                    engine.initialQueueTimingMembersScratch[index];
                if (timing.successorHasZeroWorkCompletion)
                    findTimingHolder(timing.service)->QueueFiling().
                        queueSuccessorZeroWorkCompletionFrame =
                            timing.oldSuccessorZeroWorkCompletionFrame;
            }
            ApplyInitialQueueSuccessorStartMirrors(engine, attempt, queueProgramCount, true);
        }
        return false;
    };
    const auto publishArm = [&](harken::TimelineArmToken token) {
        if (engine.forceImmediateQueueArmPublishFailureAtForTest ==
                publishIndex++) {
            engine.forceImmediateQueueArmPublishFailureAtForTest = UINT32_MAX;
            return false;
        }
        return engine.timelineArms.Publish(token);
    };
    if (!PublishPendingVariableControlInitialArms(engine, row, publishIndex,
            successorMirrorExposed)) return failAfterSuccessorMirror();
    for (std::size_t index = 0; index < queueProgramCount; ++index)
        if (!publishArm(
                engine.initialQueueTimingProgramsScratch[index].arm))
            return failAfterSuccessorMirror();
        else successorMirrorExposed = true;
    if (!PublishPendingVariableControlRoot(engine, scratch, attempt)) return false;
    attempt.producerAbortFullyPrivate = false;
    attempt.producerAbortPartialArmPublished = false;
    if (!selection.Apply()) { engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE); return false; }
    PublishMonitorPendingCensusSelections(engine, attempt);
    PublishMonitorPendingInitialSelections(engine, scratch);
    row.frontierEntry = descriptor.entry;
    row.frontierCoordinatorGroup = scratch.frontierCoordinatorGroup;
    row.immediateLane = attempt.lane;
    row.pendingImmediateEntry = false;
    row.phase = harken::EnginePlayableStartPhase::Filed;
    row.startFrame = anchor;
    row.schedule.entryAnchorFrame = anchor;
    // Every selected side is already bound and published by this cohort.
    // Transfer nested services before their ordinary acknowledgement path runs.
    for (std::uint32_t index = 0; index < scratch.initialFrontierSideCount; ++index) {
        auto& service = *engine.ResolvePlayableService(storage.initialFrontierSides[index].service);
        if (&service == &row) continue;
        service.immediateLane = attempt.lane;
        service.pendingImmediateEntry = false;
        service.phase = harken::EnginePlayableStartPhase::Filed;
        RebasePendingImmediateStopIntents(engine, service);
    }
    bool queueRowsTransferred = true;
    for (std::size_t index = 0; index < queueMemberCount; ++index) {
        const auto& timing = engine.initialQueueTimingMembersScratch[index];
        auto holder = std::find_if(engine.playableServices.begin(),
            engine.playableServices.end(), [&](const auto& candidate) {
                return candidate.identity == timing.service &&
                    candidate.queueTimingPending &&
                    candidate.PendingImmediateCohortRoot() == attempt.root;
            });
        if (holder == engine.playableServices.end() ||
            holder->QueueFiling().queueSuccessorProgramBank != timing.successorBank) {
            engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
            queueRowsTransferred = false;
            continue;
        }
        holder->startFrame = timing.newEntryFrame;
        holder->queueInitialCohortEntryFrame = anchor;
        holder->QueuePayload().queueCompletionFrame = timing.newCompletionFrame;
        if (holder->hasZeroWorkCompletion)
            holder->zeroWorkCompletionFrame = timing.newZeroWorkCompletionFrame;
        if (holder->QueueFiling().queueTransitionEndFrame != 0)
            holder->QueueFiling().queueTransitionEndFrame = timing.newTransitionEndFrame;
        for (std::uint32_t group = 0; group < timing.groupCount; ++group)
            holder->QueuePayload().queueUnplacedGroupFrames[group] = timing.newGroupFrames[group];
        if (timing.currentCompletionBound)
            holder->QueuePayload().queueCurrentCompletion = timing.currentCompletion;
        if (timing.successorCompletionBound)
            holder->QueueFiling().queueSuccessorCompletion = timing.successorCompletion;
        if (holder->QueuePayload().queueUnplacedCredit.Valid() &&
            engine.timelinePool.CancelUnplacedBatchCredit(
                &holder->QueuePayload().queueUnplacedCredit)) {
            holder->QueuePayload().queueUnplacedDemandCredit = {};
            holder->QueuePayload().queueUnplacedDemand = {};
            holder->QueuePayload().queueUnplacedGroupCount = 0;
            holder->QueuePayload().queueUnplacedTransactionCount = 0;
        } else if (holder->QueuePayload().queueUnplacedCredit.Valid()) {
            engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
            queueRowsTransferred = false;
        }
        holder->immediateLane = attempt.lane;
        holder->pendingImmediateEntry = false;
        holder->phase = harken::EnginePlayableStartPhase::Filed;
        RebasePendingImmediateStopIntents(engine, *holder);
    }
    if (!queueRowsTransferred) return false;
    engine.TransferPendingVariableQueueNativeOrigins(*nativeOwner);
    attempt.entryQuantum = anchor / engine.config.blockFrames;
    attempt.entryEventCount = descriptor.expectedEntryEventCount;
    attempt.producerSlot = UINT32_MAX;
    attempt.producerGeneration = 0;
    ClearPrivateImmediateVcProducerChain(attempt);
    // Publication is complete; outstanding original loans only delay recycling.
    storage.phase = engine.ClosePendingVariableGroupsForAttempt(storage)
        ? harken::EngineFrontierAttemptPhase::Free
        : harken::EngineFrontierAttemptPhase::PublishedGroupReclaim;
    RebasePendingImmediateStopIntents(engine, row);
    return true;
}

const harken::TimelineArmTable::PreparedCommitInput* FindCommittedPrivateVcArmPreparation(
    harken::Engine& engine, harken::EngineActionPlayScratch& producer,
    const harken::EngineImmediateEntryAttempt& attempt, harken::TimelineArmToken arm,
    harken::EnginePlayableServiceRow** queueHolder) noexcept {
    if (queueHolder == nullptr || producer.row == nullptr ||
        producer.voiceStartCount > producer.voiceStarts.size() ||
        producer.voiceStartCount > producer.voiceStarts.Owners().size() ||
        producer.queueFutureAttemptCount > producer.storage.queueFutureAttempts.size() ||
        producer.queueFutureAttemptCount > producer.storage.queueFutureOwners.size()) return nullptr;
    *queueHolder = nullptr;
    const harken::TimelineArmTable::PreparedCommitInput* result = nullptr;
    const auto takeVoice = [&](harken::EnginePreparedTimelineVoiceStart& voice,
                              const harken::EngineActionPlayScratch::PreparedTimelineVoiceOwnerContext& commit) {
        if (!harken::OriginalSourceSubmissionRegistry::SameToken(voice.arm, arm)) return true;
        if (result != nullptr || commit.engine != &engine || commit.token != &voice || !commit.committed ||
            !harken::OriginalSourceSubmissionRegistry::SameToken(voice.armPreparation.arm, arm)) return false;
        result = &voice.armPreparation;
        return true;
    };
    for (std::uint32_t voice = 0; voice < producer.voiceStartCount; ++voice)
        if (!takeVoice(producer.voiceStarts[voice], producer.voiceStarts.Owners()[voice])) return nullptr;
    for (std::uint32_t queue = 0; queue < producer.queueFutureAttemptCount; ++queue) {
        const auto token = producer.storage.queueFutureAttempts[queue];
        const auto& owner = producer.storage.queueFutureOwners[queue];
        auto* future = FindFrontierAttempt(engine, token);
        if (future == nullptr || future->row == nullptr || !future->queueFutureExecution ||
            future->storage.phase != harken::EngineFrontierAttemptPhase::PrivateCommitted ||
            owner.engine != &engine || !owner.committed || FindFrontierAttempt(engine, owner.parent) != &producer ||
            owner.child.slot != token.slot || owner.child.generation != token.generation ||
            future->queueFutureParent.slot != owner.parent.slot ||
            future->queueFutureParent.generation != owner.parent.generation ||
            engine.ResolvePlayableService(future->continuationService) != future->row ||
            future->continuationPartition.slot != future->row->partition.slot ||
            future->continuationPartition.generation != future->row->partition.generation ||
            !MatchesPrivateVcProducerService(engine, *future->row, *producer.row) ||
            future->queueSuccessorVoiceStartCount > future->queueSuccessorVoiceStarts.size() ||
            future->queueSuccessorVoiceStartCount > future->queueSuccessorVoiceStarts.Owners().size() ||
            future->queueSourceControlArmCount > future->queueSourceArmPreparations.size()) return nullptr;
        std::uint32_t queueMatches = 0;
        for (std::uint32_t context = 0; context < producer.frontierQueueCount; ++context) {
            const auto& queueOwner = producer.storage.frontierQueues[context];
            queueMatches += queueOwner.committed && engine.ResolvePlayableService(queueOwner.service) == future->row;
        }
        if (queueMatches != 1 || future->row->PendingImmediateCohortRoot() != attempt.root) return nullptr;
        const auto* before = result;
        for (std::uint32_t voice = 0; voice < future->queueSuccessorVoiceStartCount; ++voice)
            if (!takeVoice(future->queueSuccessorVoiceStarts[voice],
                    future->queueSuccessorVoiceStarts.Owners()[voice])) return nullptr;
        for (std::uint32_t source = 0; source < future->queueSourceControlArmCount; ++source) {
            const auto& input = future->queueSourceArmPreparations[source];
            if (!harken::OriginalSourceSubmissionRegistry::SameToken(input.arm, arm)) continue;
            if (result != nullptr) return nullptr;
            result = &input;
        }
        if (result != before) *queueHolder = future->row;
    }
    return result;
}

bool CapturePendingPrivateVcArmPreparations(harken::Engine& engine,
    harken::EngineActionPlayScratch& producer, const harken::EngineImmediateEntryAttempt& attempt) noexcept {
    auto& held = producer.privateInitialVcPageCohort;
    auto& saved = producer.storage.privateInitialVcArmPreparations;
    if (!held.laneAcceptedOriginals || held.laneArmPreparationCount != 0 ||
        held.rootProducerGeneration != attempt.generation || held.laneMemberCount > saved.size() ||
        producer.frontierQueueCount > producer.storage.frontierQueues.size()) return false;
    for (std::uint32_t member = 0; member < held.laneMemberCount; ++member) {
        harken::EnginePlayableServiceRow* queue = nullptr;
        const auto* input = FindCommittedPrivateVcArmPreparation(engine, producer, attempt,
            held.laneMemberManifests[member].arm, &queue);
        if (input == nullptr) return false;
        auto& captured = saved[member];
        captured = {};
        captured.input = *input;
        captured.rootGeneration = attempt.generation;
        captured.logicalOrdinal = held.laneFirstMemberOrdinal + member;
        if (queue != nullptr) {
            captured.queue = PlayableServiceReference(*queue);
            captured.partition = queue->partition;
        }
    }
    held.laneArmPreparationCount = held.laneMemberCount;
    return true;
}

bool ProvePendingPrivateVcRootPublication(harken::Engine& engine,
    harken::EngineImmediateEntryAttempt& attempt, std::uint64_t anchor, std::size_t queueProgramCount,
    PendingPrivateVcRootPublicationProof& proof) noexcept {
    if (&proof.engine != &engine || proof.lane.Valid() || proof.arms.Valid() ||
        proof.gate.Valid() || proof.groups.Valid() || proof.activationCount != 0 ||
        attempt.privateVcProducerCount == 0 || attempt.QueueCoordinators().initialQueueCoordinator.Valid() ||
        static_cast<std::size_t>(attempt.privateVcProducerCount) + attempt.queueFutureCount +
            attempt.queueContinuationCount > engine.initialRootActivationPublicationProofs.size() ||
        queueProgramCount > engine.initialQueueTimingProgramsScratch.size() ||
        !engine.MatchesPendingVariableQueueRecordChains(attempt) ||
        !MatchesPrivateImmediateVcProducerChain(engine, attempt, true)) return false;
    std::size_t armCount = 0;
    std::size_t logicalMemberCount = 0;
    auto token = attempt.privateVcProducerHead;
    for (std::uint32_t index = 0; index < attempt.privateVcProducerCount; ++index) {
        auto* producer = FindFrontierAttempt(engine, token);
        if (producer == nullptr || producer->row == nullptr ||
            producer->storage.phase != harken::EngineFrontierAttemptPhase::PrivateCommitted) return false;
        const auto& held = producer->privateInitialVcPageCohort;
        if ((!held.laneAcceptedOriginals && (held.laneMemberCount != producer->row->scheduleLeafCount ||
             held.laneMemberCount != producer->voiceStartCount)) ||
            held.laneMemberCount > held.laneMemberManifests.size() ||
            producer->voiceStartCount > producer->voiceStarts.size()) return false;
        for (std::uint32_t member = 0; member < held.laneMemberCount; ++member) {
            const auto& manifest = held.laneMemberManifests[member];
            if (manifest.arm.slot >= engine.initialFrontierArmPins.size() ||
                manifest.timeDomain != harken::ImmediateLaneTimeDomain::RelativeToAnchor ||
                manifest.relativeFrame > UINT64_MAX - anchor) return false;
            harken::EnginePlayableServiceRow* queueHolder = nullptr;
            const harken::TimelineArmTable::PreparedCommitInput* preparation = nullptr;
            if (held.laneAcceptedOriginals) {
                if (held.laneArmPreparationCount != held.laneMemberCount ||
                    member >= producer->storage.privateInitialVcArmPreparations.size()) return false;
                const auto& captured = producer->storage.privateInitialVcArmPreparations[member];
                if (captured.rootGeneration != attempt.generation ||
                    captured.logicalOrdinal != held.laneFirstMemberOrdinal + member ||
                    !harken::OriginalSourceSubmissionRegistry::SameToken(captured.input.arm, manifest.arm)) return false;
                preparation = &captured.input;
                if (captured.queue.Valid()) {
                    queueHolder = engine.ResolvePlayableService(captured.queue);
                    if (queueHolder == nullptr || queueHolder->partition.slot != captured.partition.slot ||
                        queueHolder->partition.generation != captured.partition.generation ||
                        ResolveRegisteredPrivateVcQueueProducer(engine, attempt, *queueHolder) != producer) return false;
                } else if (captured.partition.Valid()) return false;
            } else {
                preparation = FindCommittedPrivateVcArmPreparation(engine, *producer, attempt, manifest.arm, &queueHolder);
            }
            if (preparation == nullptr || preparation->programGeneration != manifest.programGeneration ||
                !(preparation->target == manifest.target) ||
                !SameCanonicalDecision(preparation->parentGroup.decision, manifest.group.decision) ||
                !preparation->pendingImmediateStart) return false;
            harken::SchedulePageGroupView group{};
            harken::SchedulePageGroupView logical{};
            const bool alias = manifest.kind == harken::ImmediateLaneMemberKind::FrozenFutureTarget ||
                manifest.kind == harken::ImmediateLaneMemberKind::HistoricalSourceCompletion;
            const auto admissionGroup = alias ? manifest.relatedGroup : manifest.group;
            const auto& reader = engine.initialFrontierArmPins[manifest.arm.slot];
            if (!harken::OriginalSourceSubmissionRegistry::SameToken(reader.arm, manifest.arm) ||
                !reader.pin.Valid() ||
                !engine.timelinePool.ResolveScheduleGroupSliceProducer(manifest.group, &logical) ||
                logical.members == nullptr || preparation->memberIndex >= logical.memberCount ||
                !harken::OriginalSourceSubmissionRegistry::SameToken(logical.members[preparation->memberIndex], manifest.arm) ||
                !engine.timelinePool.ResolveScheduleGroupSliceProducer(admissionGroup, &group) ||
                group.frontier == nullptr || group.lease == nullptr ||
                !(group.frontier->operation.group == admissionGroup) ||
                preparation->memberIndex >= group.memberCount || group.members == nullptr ||
                !harken::OriginalSourceSubmissionRegistry::SameToken(
                    group.members[preparation->memberIndex], manifest.arm))
                return false;
            auto entry = producer->frontierDescriptor.entry;
            auto pinEntry = entry;
            if (queueHolder != nullptr) {
                std::uint32_t matches = 0;
                for (const auto& record : engine.queueContinuationRecords) {
                    if (!record.occupied || record.root != attempt.root || record.attemptGeneration != attempt.generation ||
                        record.service != queueHolder->identity) continue;
                    if (!(admissionGroup == record.conditionalMember || admissionGroup == record.targetMember)) return false;
                    entry = record.descriptor.entry;
                    pinEntry = entry;
                    ++matches;
                }
                for (const auto& record : engine.queueFutureRecords) {
                    if (!record.occupied || record.root != attempt.root || record.attemptGeneration != attempt.generation ||
                        record.service != queueHolder->identity) continue;
                    if (!(admissionGroup == record.sourceMember || admissionGroup == record.targetMember) ||
                        !(record.parentEntry == producer->frontierDescriptor.entry) || !record.parentPin.Valid() ||
                        !record.prerequisiteMemberPin.Valid()) return false;
                    entry = record.descriptor.entry;
                    pinEntry = record.bindingArmPinEntry;
                    ++matches;
                }
                if (matches != 1) return false;
            }
            if (!(group.frontier->entry == entry) || !(reader.entry == pinEntry)) return false;
            harken::TimelineArmTable::BoundArmPublicationInput input{};
            input.expected = *preparation;
            input.expected.startFrame = anchor + manifest.relativeFrame;
            input.expected.armDeadline = input.expected.startFrame;
            if (queueHolder != nullptr) {
                const auto begin = engine.initialQueueTimingProgramsScratch.begin();
                const auto end = begin + queueProgramCount;
                const auto program = std::find_if(begin, end, [&](const auto& candidate) {
                    return harken::OriginalSourceSubmissionRegistry::SameToken(candidate.arm, manifest.arm);
                });
                if (program == end) return false;
                input.expected.startFrame = program->newArmStartFrame;
                input.expected.armDeadline = program->newArmDeadline;
            }
            input.reader = &reader.pin;
            input.admission = group.frontier;
            input.lease = group.lease;
            ++logicalMemberCount;
            bool duplicate = false;
            for (std::size_t prior = 0; prior < armCount; ++prior) {
                const auto& previous = engine.initialRootArmPublicationInputs[prior];
                if (!harken::OriginalSourceSubmissionRegistry::SameToken(previous.expected.arm, input.expected.arm)) continue;
                if (previous.expected.startFrame != input.expected.startFrame ||
                    previous.expected.armDeadline != input.expected.armDeadline ||
                    previous.expected.programGeneration != input.expected.programGeneration ||
                    !(previous.expected.target == input.expected.target) ||
                    !SameCanonicalDecision(previous.expected.parentGroup.decision, input.expected.parentGroup.decision) ||
                    previous.expected.memberIndex != input.expected.memberIndex ||
                    previous.reader != input.reader || previous.admission != input.admission || previous.lease != input.lease)
                    return false;
                duplicate = true;
            }
            if (!duplicate) {
                if (armCount == engine.initialRootArmPublicationInputs.size()) return false;
                engine.initialRootArmPublicationInputs[armCount++] = input;
            }
        }
        token = held.rootProducerNext;
    }
    if (token.Valid() || logicalMemberCount != attempt.originalLaneDemand.members ||
        armCount > engine.initialRootArmPublicationRows.size() ||
        !engine.immediateActionLane.ProvePrivatePublication(attempt.lane, attempt.root, &proof.lane)) return false;
    // Lane mapping needs unlocked Arms; Arm and activation proofs need Ready leases.
    if (armCount != 0 && !engine.timelineArms.ProveBoundArmPublicationBatch(
            engine.initialRootArmPublicationInputs.data(), armCount,
            engine.initialRootArmPublicationRows.data(), engine.initialRootArmPublicationRows.size(), &proof.arms))
        return false;
    token = attempt.privateVcProducerHead;
    for (std::uint32_t index = 0; index < attempt.privateVcProducerCount; ++index) {
        auto* producer = FindFrontierAttempt(engine, token);
        if (producer == nullptr) return false;
        if (!engine.decisions.ProveFrontierActivationPublication(
                producer->frontierCoordinator, producer->frontierDescriptor.entry, engine.timelinePool,
                &engine.initialRootActivationPublicationProofs[proof.activationCount])) {
            if (engine.privateInitialVcLaneTransferHookForTest != nullptr)
                engine.privateInitialVcLaneTransferHookForTest(engine, *producer, 5,
                    engine.privateInitialVcLaneTransferContextForTest);
            return false;
        }
        ++proof.activationCount;
        token = producer->privateInitialVcPageCohort.rootProducerNext;
    }
    if (token.Valid()) return false;
    const auto proveChildren = [&](const auto& records, std::uint32_t head, std::uint32_t count) {
        auto slot = head;
        for (std::uint32_t index = 0; index < count; ++index) {
            const auto& record = records[slot];
            if (!engine.decisions.ProveFrontierActivationPublication(record.coordinator,
                    record.descriptor.entry, engine.timelinePool,
                    &engine.initialRootActivationPublicationProofs[proof.activationCount])) return false;
            ++proof.activationCount;
            slot = record.next;
        }
        return slot == UINT32_MAX;
    };
    if (!proveChildren(engine.queueContinuationRecords, attempt.queueContinuationHead, attempt.queueContinuationCount) ||
        !proveChildren(engine.queueFutureRecords, attempt.queueFutureHead, attempt.queueFutureCount) ||
        !attempt.gate.ProvePublication(attempt.generation, &proof.gate)) return false;
    if (!engine.timelinePool.ProvePrivateImmediateLaneGroupsPublication(proof.lane, &proof.groups)) return false;
    return true;
}

bool ProvePendingVariableReplacementPublication(harken::Engine& engine,
    harken::EngineImmediateEntryAttempt& attempt,
    harken::EngineActionPlayScratch* const* children, std::uint32_t count,
    PendingPrivateVcRootPublicationProof& proof) noexcept {
    if (&proof.engine != &engine || children == nullptr || count == 0 ||
        count > engine.initialRootActivationPublicationProofs.size() || proof.lane.Valid() ||
        proof.arms.Valid() || proof.gate.Valid() || proof.groups.Valid() || proof.activationCount != 0 ||
        !engine.immediateActionLane.ProvePrivatePublication(attempt.lane, attempt.root, &proof.lane)) return false;
    for (std::uint32_t index = 0; index < count; ++index) {
        const auto* child = children[index];
        if (child == nullptr) continue;
        const auto& descriptor = child->frontierDescriptor;
        if (!engine.decisions.ProveFrontierActivationPublication(descriptor.entry.coordinator,
                descriptor.entry, engine.timelinePool,
                &engine.initialRootActivationPublicationProofs[proof.activationCount])) return false;
        ++proof.activationCount;
        for (std::uint32_t queue = 0; queue < child->pendingVariableReplacementQueueLaneCount; ++queue) {
            const auto& owned = child->pendingVariableReplacementQueueLanes[queue];
            auto borrowed = BorrowQueueLaneRecord(engine, owned.continuation, owned.recordIndex);
            if (!borrowed || proof.activationCount >= engine.initialRootActivationPublicationProofs.size()) return false;
            const auto& next = *borrowed;
            if (!engine.decisions.ProveFrontierActivationPublication(next.coordinator, next.descriptor.entry, engine.timelinePool,
                    &engine.initialRootActivationPublicationProofs[proof.activationCount])) return false;
            ++proof.activationCount;
        }
    }
    if (proof.activationCount == 0 || !attempt.gate.ProvePublication(attempt.generation, &proof.gate) ||
        !engine.timelinePool.ProvePrivateImmediateLaneGroupsPublication(proof.lane, &proof.groups)) return false;
    std::uint32_t activationIndex = 0;
    for (std::uint32_t index = 0; index < count; ++index) {
        const auto* child = children[index];
        if (child != nullptr && !engine.variables.CanCommitFrontierEntryReadUse(
                child->frontierDescriptor.initialVariables,
                engine.initialRootActivationPublicationProofs[activationIndex++], proof.groups)) return false;
        if (child != nullptr) activationIndex += child->pendingVariableReplacementQueueLaneCount;
    }
    return activationIndex == proof.activationCount;
}

void ApplyPendingPrivateVcRootGroupPublication(PendingPrivateVcRootPublicationProof& proof) noexcept {
    if (proof.arms.Valid()) harken::TimelineArmTable::ApplyBoundArmPublicationBatch(proof.arms);
    harken::ImmediateEntryAttemptGate::ApplyPublication(std::move(proof.gate));
    harken::ScheduledTransactionPool::ApplyPrivateImmediateLaneGroupsPublication(std::move(proof.groups));
}

void ApplyPendingPrivateVcRootLanePublication(PendingPrivateVcRootPublicationProof& proof) noexcept {
    for (std::uint32_t index = 0; index < proof.activationCount; ++index)
        harken::DecisionTable::ApplyFrontierActivationPublication(
            std::move(proof.engine.initialRootActivationPublicationProofs[index]));
    proof.activationCount = 0;
    harken::ImmediateActionLane::ApplyPrivatePublication(std::move(proof.lane));
}

void ApplyPendingPrivateVcRootPublication(harken::EngineImmediateEntryAttempt& attempt,
    PendingPrivateVcRootPublicationProof& proof) noexcept {
    ApplyPendingPrivateVcRootGroupPublication(proof);
    attempt.privateVcPoolPublished = true;
    ApplyPendingPrivateVcRootLanePublication(proof);
}

bool BindPendingPrivateVcRoot(harken::Engine& engine,
    harken::EnginePlayableServiceRow& row, harken::EngineActionPlayScratch& scratch,
    harken::EngineImmediateEntryAttempt& attempt, std::uint64_t anchor,
    std::size_t queueMemberCount, std::size_t queueProgramCount, std::size_t queueGroupCount) noexcept {
    const auto count = attempt.privateVcProducerCount;
    auto& nativeOwners = engine.initialPendingVariableOwnerScratch;
    if (count == 0 ||
        count > nativeOwners.size() ||
        attempt.QueueCoordinators().initialQueueCoordinator.Valid() || engine.config.blockFrames == 0 ||
        !MatchesPrivateImmediateVcProducerChain(engine, attempt, true) ||
        !engine.actionPlayScratch.IsConstructed(attempt.privateVcProducerHead.slot) ||
        &engine.actionPlayScratch[attempt.privateVcProducerHead.slot] != &scratch || scratch.row != &row) return false;
    auto token = attempt.privateVcProducerHead;
    // Authenticate original ownership before rebasing; binding establishes Future readers.
    for (std::uint32_t index = 0; index < count; ++index) {
        auto* producer = FindFrontierAttempt(engine, token);
        if (producer == nullptr) return false;
        nativeOwners[index] = engine.OriginalPendingVariableGroupForPublication(*producer, attempt);
        if (nativeOwners[index] == nullptr || !engine.MatchesPendingVariableQueueNativeOrigins(*nativeOwners[index])) return false;
        token = producer->privateInitialVcPageCohort.rootProducerNext;
    }
    if (token.Valid() || !engine.MatchesPendingVariableQueueRecordChains(attempt) ||
        !PreparePendingVariableQueueRootTiming(engine, row, scratch, attempt, anchor,
            queueMemberCount, queueProgramCount)) return false;
    token = attempt.privateVcProducerHead;
    for (std::uint32_t index = 0; index < count; ++index) {
        auto* producer = FindFrontierAttempt(engine, token);
        if (producer == nullptr || producer->row == nullptr ||
            !PreparePendingVariableControlLaneEntry(engine, *producer->row, *producer,
                attempt, anchor, queueMemberCount, queueProgramCount, queueGroupCount) ||
            !engine.CanTransferPendingVariableQueueNativeOrigins(*producer, attempt)) return false;
        token = producer->privateInitialVcPageCohort.rootProducerNext;
    }
    if (token.Valid() || !engine.immediateActionLane.PinGroups(attempt.lane, engine.timelinePool,
            engine.decisions, engine.config.maxScheduleGroupHeadersPerPage) ||
        !engine.immediateActionLane.PinArms(attempt.lane, engine.timelineArms)) return false;
    std::uint32_t entryEventCount = 0;
    token = attempt.privateVcProducerHead;
    for (std::uint32_t index = 0; index < count; ++index) {
        auto* producer = FindFrontierAttempt(engine, token);
        if (producer == nullptr || !CapturePendingPrivateVcLaneEntryMapping(engine, *producer->row,
                *producer, attempt) ||
            producer->frontierDescriptor.expectedEntryEventCount > UINT32_MAX - entryEventCount) return false;
        entryEventCount += producer->frontierDescriptor.expectedEntryEventCount;
        token = producer->privateInitialVcPageCohort.rootProducerNext;
    }
    if (token.Valid() || entryEventCount == 0 || entryEventCount > attempt.entryEventCount) return false;
    attempt.producerAbortFullyPrivate = true;
    attempt.producerAbortPartialArmPublished = false;
    PendingPrivateVcRootPublicationProof publication(engine);
    if (!ProvePendingPrivateVcRootPublication(engine, attempt, anchor, queueProgramCount, publication)) return false;
#if defined(HARKEN_TEST_TIMELINE_CAPACITY_OVERRIDE)
    if (engine.forceImmediateQueueArmPublishFailureAtForTest < attempt.originalLaneDemand.members) {
        engine.forceImmediateQueueArmPublishFailureAtForTest = UINT32_MAX;
        return false;
    }
    if (engine.forcePrivateVcRootPublicationFailureAtForTest <= 2) {
        engine.forcePrivateVcRootPublicationFailureAtForTest = UINT32_MAX;
        return false;
    }
#endif
    PendingSelectionCensusPublication selection(engine, attempt);
    if (!selection.Prepare()) return false;
    for (std::size_t index = 0; index < queueMemberCount; ++index) {
        const auto& timing = engine.initialQueueTimingMembersScratch[index];
        if (timing.service.slot >= engine.playableServices.size()) return false;
        auto& holder = engine.playableServices[timing.service.slot];
        if (holder.identity != timing.service || !holder.queueTimingPending ||
            holder.PendingImmediateCohortRoot() != attempt.root ||
            holder.QueueFiling().queueSuccessorProgramBank != timing.successorBank ||
            holder.QueueFiling().queueSuccessorHasZeroWorkCompletion != timing.successorHasZeroWorkCompletion ||
            holder.QueueFiling().queueSuccessorZeroWorkCompletionFrame != timing.oldSuccessorZeroWorkCompletionFrame) return false;
    }
    for (std::size_t index = 0; index < queueMemberCount; ++index) {
        const auto& timing = engine.initialQueueTimingMembersScratch[index];
        if (timing.successorHasZeroWorkCompletion)
            engine.playableServices[timing.service.slot].QueueFiling().queueSuccessorZeroWorkCompletionFrame = timing.newSuccessorZeroWorkCompletionFrame;
    }
    ApplyInitialQueueSuccessorStartMirrors(engine, attempt, queueProgramCount, false);
    ApplyPendingPrivateVcRootPublication(attempt, publication);
    attempt.producerAbortFullyPrivate = false;
    if (!selection.Apply()) { engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE); return false; }
    PublishMonitorPendingCensusSelections(engine, attempt);
    // Transfer every row before releasing any original producer node.
    token = attempt.privateVcProducerHead;
    for (std::uint32_t index = 0; index < count; ++index) {
        auto& producer = *FindFrontierAttempt(engine, token);
        PublishMonitorPendingInitialSelections(engine, producer);
        auto& transferred = *producer.row;
        transferred.frontierEntry = producer.frontierDescriptor.entry;
        transferred.frontierCoordinatorGroup = producer.frontierCoordinatorGroup;
        transferred.immediateLane = attempt.lane;
        transferred.pendingImmediateEntry = false;
        transferred.phase = harken::EnginePlayableStartPhase::Filed;
        transferred.startFrame = anchor;
        transferred.schedule.entryAnchorFrame = anchor;
        RebasePendingImmediateStopIntents(engine, transferred);
        for (std::uint32_t side = 0; side < producer.initialFrontierSideCount; ++side) {
            auto* nested = engine.ResolvePlayableService(producer.storage.initialFrontierSides[side].service);
            if (nested == nullptr) { engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE); return false; }
            if (nested == &transferred) continue;
            nested->immediateLane = attempt.lane;
            nested->pendingImmediateEntry = false;
            nested->phase = harken::EnginePlayableStartPhase::Filed;
            RebasePendingImmediateStopIntents(engine, *nested);
        }
        token = producer.privateInitialVcPageCohort.rootProducerNext;
    }
    if (!TransferPendingVariableQueueRows(engine, attempt, anchor, queueMemberCount)) {
        engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
        return false;
    }
    for (std::uint32_t index = 0; index < count; ++index)
        engine.TransferPendingVariableQueueNativeOrigins(*nativeOwners[index]);
    attempt.entryQuantum = anchor / engine.config.blockFrames;
    attempt.entryEventCount = entryEventCount;
    token = attempt.privateVcProducerHead;
    for (std::uint32_t index = 0; index < count; ++index) {
        auto& producer = *FindFrontierAttempt(engine, token);
        auto& held = producer.privateInitialVcPageCohort;
        const auto next = held.rootProducerNext;
        held.rootProducerNext = {};
        held.rootProducerGeneration = 0;
        held.rootProducerPartition = {};
        held.rootProducerInvocationGeneration = 0;
        producer.storage.phase = engine.ClosePendingVariableGroupsForAttempt(producer.storage)
            ? harken::EngineFrontierAttemptPhase::Free
            : harken::EngineFrontierAttemptPhase::PublishedGroupReclaim;
        token = next;
    }
    attempt.producerSlot = UINT32_MAX;
    attempt.producerGeneration = 0;
    ClearPrivateImmediateVcProducerChain(attempt);
    attempt.producerAbortPartialArmPublished = false;
    return true;
}

bool BindPendingVariableControlLane(harken::Engine& engine,
    harken::EnginePlayableServiceRow& row,
    harken::EngineActionPlayScratch& scratch,
    harken::EngineImmediateEntryAttempt& attempt,
    std::uint64_t anchor,
    std::size_t queueMemberCount,
    std::size_t queueProgramCount,
    std::size_t queueGroupCount) noexcept {
    if (attempt.privateVcProducerCount != 0) {
        return BindPendingPrivateVcRoot(engine, row, scratch, attempt, anchor,
            queueMemberCount, queueProgramCount, queueGroupCount);
    }
    if (queueMemberCount > engine.initialQueueTransitionTimingProofsScratch.size())
        return false;
    for (std::size_t index = 0; index < queueMemberCount; ++index)
        if (engine.initialQueueTransitionTimingProofsScratch[index].Valid()) return false;
    struct TransitionTimingRelease {
        harken::Engine& engine;
        std::size_t count;
        ~TransitionTimingRelease() {
            for (std::size_t index = 0; index < count; ++index)
                engine.initialQueueTransitionTimingProofsScratch[index].Release();
        }
    } transitionTimingRelease{engine, queueMemberCount};
    if (!PreparePendingVariableQueueRootTiming(engine, row, scratch, attempt,
            anchor, queueMemberCount, queueProgramCount) ||
        !PreparePendingVariableControlLaneEntry(engine, row, scratch, attempt,
            anchor, queueMemberCount, queueProgramCount, queueGroupCount)) return false;
    if (!PublishPendingVariableControlLane(engine, row, scratch, attempt, anchor,
            queueMemberCount, queueProgramCount, queueGroupCount)) { return false; }
    return true;
}

bool ReanchorInitialQueueFrame(std::uint64_t oldFrame,
                               std::uint64_t oldEntryFrame,
                               std::uint64_t newEntryFrame,
                               std::uint64_t* outFrame) noexcept {
    if (outFrame == nullptr) return false;
    if (newEntryFrame >= oldEntryFrame) {
        const auto shift = newEntryFrame - oldEntryFrame;
        if (oldFrame > UINT64_MAX - shift) return false;
        *outFrame = oldFrame + shift;
    } else {
        const auto shift = oldEntryFrame - newEntryFrame;
        if (oldFrame < shift) return false;
        *outFrame = oldFrame - shift;
    }
    return true;
}

harken::EnginePlayableServiceRow* ResolveInitialQueueTimingEntry(
    harken::Engine& engine, harken::EnginePlayableServiceRow& member,
    const harken::EngineImmediateEntryAttempt* attempt) noexcept {
    const auto firing = member.PendingImmediateCohortRoot();
    if (firing == 0 || !member.InvocationValid() ||
        member.Invocation().actionFiring != firing) return nullptr;
    auto* current = &member;
    harken::EnginePlayableServiceRow* entry = nullptr;
    for (std::size_t depth = 0; depth < engine.playableServices.size(); ++depth) {
        if (!current->InvocationValid() || current->invocation != member.invocation ||
            current->invocationGeneration != member.invocationGeneration) return nullptr;
        if (attempt != nullptr && current->PendingImmediateCohortRoot() == firing &&
            ((current->identity == attempt->initialService &&
              current->invocationGeneration == attempt->initialInvocationGeneration) ||
             engine.MatchesInitialSoundQueueParticipant(*attempt, *current, true) ||
             std::any_of(engine.actionPlayScratch.begin(), engine.actionPlayScratch.end(), [&](const auto& producer) {
                 const auto& held = producer.privateInitialVcPageCohort;
                 return producer.row == current && held.laneAcceptedOriginals &&
                     held.attemptGeneration == producer.storage.generation && held.cohortRoot == attempt->root &&
                     held.originalLane.slot == attempt->lane.slot && held.originalLane.generation == attempt->lane.generation &&
                     MatchesPrivateVcProducerService(engine, member, *current);
             }))) {
            if (entry != nullptr && entry != current) return nullptr;
            entry = current;
        }
        if (!current->parentService.Valid()) {
            // The lane owner can be inside a forwarding Container. Still prove
            // every parent edge through the actual outer invocation root.
            if (attempt == nullptr) entry = current;
            return entry != nullptr && entry->PendingImmediateCohortRoot() == firing
                ? entry : nullptr;
        }
        current = engine.ResolvePlayableService(current->parentService);
        if (current == nullptr) return nullptr;
    }
    return nullptr;
}

bool MatchesPrivateCommittedInitialQueueTimingMember(harken::Engine& engine,
    const harken::EnginePlayableServiceRow& member,
    const harken::EngineImmediateEntryAttempt& attempt) noexcept {
    if (!member.actionPrepared || !member.queueMode ||
        !engine.playablePartitions.PrivateCommitted(member.partition, member.identity)) return false;
    std::uint32_t matches = 0;
    for (const auto& producer : engine.actionPlayScratch) {
        const auto& held = producer.privateInitialVcPageCohort;
        if (producer.row == nullptr || !held.laneAcceptedOriginals ||
            producer.storage.phase != harken::EngineFrontierAttemptPhase::PrivateCommitted ||
            !producer.variableControlCommitted || held.cohortRoot != attempt.root ||
            held.attemptGeneration != producer.storage.generation ||
            held.originalLane.slot != attempt.lane.slot || held.originalLane.generation != attempt.lane.generation ||
            !MatchesPrivateVcProducerService(engine, member, *producer.row)) continue;
        if (producer.frontierQueueCount > producer.storage.frontierQueues.size()) return false;
        for (std::uint32_t index = 0; index < producer.frontierQueueCount; ++index) {
            const auto& queue = producer.storage.frontierQueues[index];
            matches += queue.engine == &engine && queue.committed &&
                engine.ResolvePlayableService(queue.service) == &member;
        }
    }
    return matches == 1;
}

} // namespace harken_api
