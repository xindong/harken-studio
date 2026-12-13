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

#include "ActionAdmissionPlan.h"
#include "ActionPublication.h"
#include "ActionReservation.h"
#include "ActionStop.h"
#include "EntryOwnership.h"
#include "PendingActions.h"
#include "../container/ContainerEntry.h"
#include "../container/ContainerSelection.h"
#include "../container/MusicPlayback.h"
#include "../container/MusicTransition.h"
#include "../container/PendingVariableControl.h"
#include "../container/QueuePlayback.h"
#include "../container/QueuePreparation.h"
#include "../container/QueueResources.h"
#include "../container/VariableControlInitial.h"
#include "../container/VariableControlPlayback.h"
#include "../playback/PlaybackCancellation.h"
#include "../playback/PlaybackOperations.h"
#include "../playback/PlaybackPreparation.h"
#include "../playback/PlaybackRetirement.h"
#include "../playback/PlaybackTemplates.h"
#include "../playback/PlaybackTypes.h"
#include "../playback/SharedStart.h"
#include "../playback/StartPublication.h"
#include "../playback/VoiceInstall.h"

using namespace harken_api;
#include "../container/MusicCandidate.h"

namespace harken_api {

bool StageInitialQueueSuccessorStartMirrors(harken::Engine& engine,
    const harken::EnginePlayableServiceRow& row,
    const harken::EngineImmediateEntryAttempt& attempt,
    std::size_t queueProgramCount, bool vcOrigin) noexcept {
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
    const auto sameArm = [](const harken::TimelineArmToken& a,
                            const harken::TimelineArmToken& b) {
        return a.slot == b.slot && a.generation == b.generation &&
            a.renderSlot == b.renderSlot &&
            a.renderGeneration == b.renderGeneration;
    };
    const auto shiftedAnchor = [](std::uint64_t original,
                                  std::uint64_t oldStart,
                                  std::uint64_t newStart,
                                  std::uint64_t* result) {
        if (newStart >= oldStart) {
            const auto delta = newStart - oldStart;
            if (original > UINT64_MAX - delta) return false;
            *result = original + delta;
        } else {
            const auto delta = oldStart - newStart;
            if (original < delta) return false;
            *result = original - delta;
        }
        return true;
    };
    // Validate the canonical Start against its independent native installation
    // before modifying any successor identity.
    for (std::size_t programIndex = 0; programIndex < queueProgramCount;
         ++programIndex) {
        auto& staged = engine.initialQueueTimingProgramsScratch[programIndex];
        staged.startMirror = {};
        if (staged.frozen == nullptr || staged.frozen->events == nullptr ||
            staged.frozen->runtimeProgram.program == nullptr) return false;
        for (std::uint32_t offset = 0; offset < staged.eventCount; ++offset) {
            const auto& timing = engine.initialQueueTimingEventsScratch[
                staged.firstEvent + offset];
            if (timing.payload == nullptr ||
                timing.payload->kind != harken::TimelineEventKind::Start) continue;
            if (staged.startMirror.successorProgramIndex != UINT32_MAX) return false;
            harken::EngineInitialQueueStartMirror mirror{};
            mirror.startEventOffset = offset;
            auto* holder = findTimingHolder(timing.holder);
            const auto* producer = holder == nullptr || !vcOrigin || attempt.privateVcProducerCount == 0
                ? nullptr : ResolveRegisteredPrivateVcQueueProducer(engine, attempt, *holder);
            const auto& owner = producer == nullptr ? row : *producer->row;
            if (holder == nullptr || !holder->InvocationValid() ||
                (vcOrigin && attempt.privateVcProducerCount != 0 && producer == nullptr) ||
                holder->PendingImmediateCohortRoot() != attempt.root ||
                ((holder->invocation != owner.invocation ||
                  holder->invocationGeneration != owner.invocationGeneration) &&
                 !(!vcOrigin && engine.HasInitialSoundQueueCohort(attempt) &&
                   row.identity == attempt.initialService &&
                   row.invocationGeneration == attempt.initialInvocationGeneration &&
                   !row.queueMode &&
                   engine.ResolvePlayableService(row.identity,
                       row.ownerInstance, row.ownerEpoch) == &row &&
                   engine.MatchesInitialSoundQueueParticipant(attempt, row) &&
                   engine.MatchesInitialSoundQueueParticipant(attempt, *holder, true))) ||
                engine.InitialQueueFilingFuture(*holder).queueSuccessorProgramBank == nullptr ||
                engine.InitialQueueFilingFuture(*holder).queueSuccessorProgramPlane > 1 ||
                engine.InitialQueueFilingFuture(*holder).queueSuccessorProgramPlane ==
                    holder->QueuePayload().queueCurrentProgramPlane) return false;
            const auto* bank = engine.InitialQueueFilingFuture(*holder).queueSuccessorProgramBank;
            const auto* frozen = staged.frozen;
            std::size_t frozenIndex = bank->programCount;
            for (std::size_t index = 0; index < bank->programCount; ++index)
                if (&bank->schedules[index] == frozen) frozenIndex = index;
            if (frozenIndex == bank->programCount ||
                frozen->eventCount != staged.eventCount ||
                timing.frozen != &frozen->events[offset] ||
                frozen->events[offset].frameOffsetFromEntry < 0 ||
                static_cast<std::uint64_t>(
                    frozen->events[offset].frameOffsetFromEntry) >
                    UINT64_MAX - frozen->entryAnchorFrame ||
                !sameArm(frozen->armToken, staged.arm)) return false;
            const auto oldStart = frozen->entryAnchorFrame +
                static_cast<std::uint64_t>(
                    frozen->events[offset].frameOffsetFromEntry);
            const bool retainedOriginal = !engine.IsOriginalQueueFilingSelected(*holder);
            if (retainedOriginal && (vcOrigin || bank->programCount != 1u || bank->aggregateCount != 1u ||
                    engine.OriginalQueueInitialFilingFor(*holder) == nullptr ||
                    engine.InitialQueueFilingFuture(*holder).queueSourceControlArmCount != 0u ||
                    engine.InitialQueueFilingFuture(*holder).queueTransitionGroupArmCount != 1u ||
                    !sameArm(engine.InitialQueueFilingFuture(*holder).queueSuccessorArm, staged.arm)))
                return false;
            const auto plane = engine.InitialQueueFilingFuture(*holder).queueSuccessorProgramPlane;
            const auto programs = engine.InitialQueueFilingFuture(*holder).queueSuccessorPrograms.Resolve(
                engine.InitialQueueFilingFuture(*holder).queueSuccessorProgramBank);
            const auto& aggregate = retainedOriginal ? bank->aggregateSchedules[0]
                : plane == 0 ? holder->schedule
                             : engine.InitialQueueFilingFuture(*holder).queueSuccessorSchedule;
            const auto leafCount = engine.InitialQueueFilingFuture(*holder).queueSuccessorScheduleLeafCount != 0
                ? engine.InitialQueueFilingFuture(*holder).queueSuccessorScheduleLeafCount
                : (engine.InitialQueueFilingFuture(*holder).queueSuccessorArm.Valid() ? 1u : 0u);
            const auto first = engine.InitialQueueFilingFuture(*holder).queueSuccessorPrograms.first;
            if (leafCount == 0 || programs.size() != leafCount ||
                aggregate.events == nullptr ||
                aggregate.runtimeProgram.program == nullptr) return false;
            std::uint32_t matched = UINT32_MAX;
            for (std::uint32_t leaf = 0; leaf < leafCount; ++leaf) {
                const auto* member = engine.FindQueueProgramMember(bank, first + leaf);
                if (member == nullptr) return false;
                if (!sameArm(member->arm, staged.arm)) continue;
                if (matched != UINT32_MAX) return false;
                matched = first + leaf;
            }
            if (matched == UINT32_MAX ||
                staged.arm.renderSlot >=
                    engine.timelineVoiceInstallIdentities.size()) return false;
            for (std::size_t earlier = 0; earlier < programIndex; ++earlier) {
                const auto& previousProgram = engine.initialQueueTimingProgramsScratch[earlier];
                const auto& previous = previousProgram.startMirror;
                if (previous.successorProgramIndex == matched &&
                    engine.initialQueueTimingEventsScratch[
                        previousProgram.firstEvent + previous.startEventOffset].holder == holder->identity)
                    return false;
            }
            const auto& installation = engine.timelineVoiceInstallIdentities[
                staged.arm.renderSlot];
            const auto render =
                (static_cast<std::uint64_t>(staged.arm.renderGeneration) << 32) |
                staged.arm.renderSlot;
            const auto& release = bank->releaseObservers[frozenIndex];
            const auto& copied = programs[matched - first];
            const auto& member = *engine.FindQueueProgramMember(bank, matched);
            if (&copied != frozen || copied.eventCount <= offset) return false;
            if (member.render != render ||
                installation.renderHandle != render ||
                !sameArm(installation.startArm, staged.arm) ||
                installation.rootInstance != holder->rootInstance ||
                installation.target != timing.payload->target ||
                installation.releaseObserver.slot != release.slot ||
                installation.releaseObserver.targetSequence !=
                    release.targetSequence ||
                member.startFrame != oldStart ||
                installation.onsetFrame != oldStart)
                return false;
            for (std::size_t event = 0; event < frozen->eventCount; ++event) {
                const auto& a = frozen->events[event];
                if (a.payload >= frozen->runtimeProgram.program->payloadCount)
                    return false;
            }
            std::size_t aggregateEvent = aggregate.eventCount;
            bool aggregateSpan = false;
            for (std::size_t event = 0; event < bank->eventCount; ++event)
                if (aggregate.events == &bank->events[event] &&
                    aggregate.eventCount <= bank->eventCount - event)
                    aggregateSpan = true;
            if (!aggregateSpan) return false;
            for (std::size_t event = 0; event < aggregate.eventCount; ++event)
                if (&aggregate.events[event] == &copied.events[offset])
                    aggregateEvent = event;
            if (aggregateEvent == aggregate.eventCount ||
                aggregate.ownerInstance == 0 ||
                aggregate.ownerInstanceScheduleEpoch == 0 ||
                (vcOrigin &&
                 (aggregate.ownerInstance !=
                      holder->variableControlNestedQueueSuccessorInstance ||
                  aggregate.ownerInstanceScheduleEpoch !=
                      holder->variableControlNestedQueueSuccessorEpoch)) ||
                aggregate.transactionId != frozen->transactionId ||
                aggregate.events[aggregateEvent].frameOffsetFromEntry < 0 ||
                static_cast<std::uint64_t>(
                    aggregate.events[aggregateEvent].frameOffsetFromEntry) >
                    UINT64_MAX - aggregate.entryAnchorFrame ||
                aggregate.entryAnchorFrame + static_cast<std::uint64_t>(
                    aggregate.events[aggregateEvent].frameOffsetFromEntry) != oldStart)
                return false;
            std::size_t bankAggregate = bank->aggregateCount;
            std::size_t bankAggregateEvent = 0;
            for (std::size_t index = 0; index < bank->aggregateCount; ++index) {
                const auto& candidate = bank->aggregateSchedules[index];
                bool candidateSpan = false;
                for (std::size_t event = 0; event < bank->eventCount; ++event)
                    if (candidate.events == &bank->events[event] &&
                        candidate.eventCount <= bank->eventCount - event)
                        candidateSpan = true;
                if (!candidateSpan) return false;
                for (std::size_t event = 0;
                     event < candidate.eventCount;
                     ++event)
                    if (&candidate.events[event] == timing.frozen) {
                        if (bankAggregate != bank->aggregateCount) return false;
                        bankAggregate = index;
                        bankAggregateEvent = event;
                    }
            }
            if (bankAggregate == bank->aggregateCount) return false;
            const auto& frozenAggregate = bank->aggregateSchedules[bankAggregate];
            // A retained aggregate is the actual bank aggregate. The public
            // one-leaf mirror instead selects the physical program runtime.
            const auto expectedRuntime = retainedOriginal || leafCount != 1
                ? frozenAggregate.runtimeProgram : frozen->runtimeProgram;
            if (aggregate.runtimeProgram.program != expectedRuntime.program ||
                aggregate.runtimeProgram.programGeneration !=
                    expectedRuntime.programGeneration ||
                frozenAggregate.ownerInstance != aggregate.ownerInstance ||
                frozenAggregate.ownerInstanceScheduleEpoch !=
                    aggregate.ownerInstanceScheduleEpoch ||
                frozenAggregate.transactionId != aggregate.transactionId ||
                frozenAggregate.events[bankAggregateEvent].frameOffsetFromEntry < 0 ||
                static_cast<std::uint64_t>(
                    frozenAggregate.events[bankAggregateEvent].frameOffsetFromEntry) >
                    UINT64_MAX - frozenAggregate.entryAnchorFrame ||
                frozenAggregate.entryAnchorFrame + static_cast<std::uint64_t>(
                    frozenAggregate.events[bankAggregateEvent].frameOffsetFromEntry) != oldStart)
                return false;
            if (!vcOrigin) {
                const auto owner = engine.playableInstances.Classify(
                    aggregate.ownerInstance);
                const auto* voice = engine.voices.Resolve(render);
                const auto* source = voice == nullptr ? nullptr :
                    engine.sourceTerminals.Resolve(voice->sourceTerminalToken);
                const auto* submission = engine.originalSourceSubmissions.Find(staged.arm);
                harken::TimelineArmObservation sourceArm{};
                const auto* core = engine.timelineArms.RowAt(staged.arm.slot);
                harken::QueueInstanceSnapshot queue{};
                const bool needsTerminal = holder->parentService.Valid() ||
                    aggregate.ownerInstance != holder->rootInstance;
                if (!holder->queueInstance.Valid() ||
                    !engine.queueInstances.Capture(holder->queueInstance, &queue) ||
                    !engine.playablePartitions.Owns(holder->partition, holder->identity) ||
                    engine.ResolvePlayableService(holder->identity,
                        holder->ownerInstance, holder->ownerEpoch) != holder ||
                    !owner.live || owner.scheduleEpoch != aggregate.ownerInstanceScheduleEpoch ||
                    (aggregate.ownerInstance == holder->rootInstance
                        ? aggregate.ownerInstanceScheduleEpoch != holder->ownerEpoch
                        : owner.parent != holder->ownerInstance) ||
                    copied.ownerInstance != aggregate.ownerInstance ||
                    copied.ownerInstanceScheduleEpoch != aggregate.ownerInstanceScheduleEpoch ||
                    submission == nullptr || core == nullptr ||
                    !harken::OriginalSourceSubmissionRegistry::SameToken(submission->Token(), staged.arm) ||
                    !engine.timelineArms.Observe(staged.arm, &sourceArm) ||
                    sourceArm.state != harken::ArmState::Armed ||
                    sourceArm.armedCompletionSequence == 0 ||
                    core->originalSourceSubmission != submission ||
                    core->programGeneration != frozen->runtimeProgram.programGeneration ||
                    !IsPlayableDescendant(engine, core->programGeneration, aggregate.ownerInstance) ||
                    !(core->target == timing.payload->target) ||
                    voice == nullptr || !voice->timelineGated ||
                    voice->timelineArmSlot != staged.arm.slot ||
                    voice->timelineArmGeneration != staged.arm.generation ||
                    voice->timelineParentGroup.decision.slot != core->parentGroup.decision.slot ||
                    voice->timelineParentGroup.decision.generation != core->parentGroup.decision.generation ||
                    voice->timelineGroupMemberIndex != core->memberIndex ||
                    core->memberIndex != engine.InitialQueueFilingFuture(*holder).queueSourceControlArmCount + matched - first)
                    return false;
                if (source == nullptr) {
                    if (needsTerminal || voice->sourceTerminalToken.Valid() ||
                        voice->sourceTerminal != nullptr) return false;
                } else if (voice->sourceTerminal != source ||
                    source->leaf != core->programGeneration ||
                    source->acceptedEpoch != engine.playableInstances.Classify(source->leaf).scheduleEpoch ||
                    source->controller != holder->rootInstance || source->render != render ||
                    source->release.slot != release.slot ||
                    source->release.targetSequence != release.targetSequence ||
                    engine.ResolveSourceResourceOwner(source->resourceOwner) != holder) return false;
            }
            mirror.retainedOriginalSuccessor = retainedOriginal;
            mirror.successorProgramIndex = matched;
            mirror.successorMirrorPlane = plane;
            mirror.successorBankAggregate =
                static_cast<std::uint32_t>(bankAggregate);
            mirror.oldPhysicalStartFrame = oldStart;
            mirror.oldCopiedAnchorFrame = copied.entryAnchorFrame;
            mirror.oldAggregateAnchorFrame = aggregate.entryAnchorFrame;
            mirror.oldBankAggregateAnchorFrame =
                bank->aggregateSchedules[bankAggregate].entryAnchorFrame;
            if (!shiftedAnchor(copied.entryAnchorFrame, oldStart,
                    timing.newExecuteFrame,
                    &mirror.newCopiedAnchorFrame) ||
                !shiftedAnchor(aggregate.entryAnchorFrame, oldStart,
                    timing.newExecuteFrame,
                    &mirror.newAggregateAnchorFrame) ||
                !shiftedAnchor(mirror.oldBankAggregateAnchorFrame, oldStart,
                    timing.newExecuteFrame,
                    &mirror.newBankAggregateAnchorFrame)) return false;
            for (std::size_t earlier = 0; earlier < programIndex; ++earlier) {
                const auto& previousProgram = engine.initialQueueTimingProgramsScratch[earlier];
                const auto& previous = previousProgram.startMirror;
                if (previous.successorProgramIndex == UINT32_MAX ||
                    engine.initialQueueTimingEventsScratch[
                        previousProgram.firstEvent + previous.startEventOffset].holder != timing.holder) continue;
                if (previous.successorMirrorPlane != plane ||
                    previous.oldAggregateAnchorFrame !=
                        mirror.oldAggregateAnchorFrame ||
                    previous.newAggregateAnchorFrame !=
                        mirror.newAggregateAnchorFrame ||
                    (previous.successorBankAggregate == bankAggregate &&
                     (previous.oldBankAggregateAnchorFrame !=
                          mirror.oldBankAggregateAnchorFrame ||
                      previous.newBankAggregateAnchorFrame !=
                          mirror.newBankAggregateAnchorFrame))) return false;
            }
            const auto& completion = retainedOriginal
                ? engine.InitialQueueFilingFuture(*holder).queueSuccessorCompletion
                : member.nativeCompletion;
            mirror.physicalCompletionBound =
                harken::IsBoundKnownCompletionPredicate(completion);
            if (mirror.physicalCompletionBound) {
                if (completion.absoluteLogicalStartFrame != oldStart ||
                    completion.renderGeneration !=
                        staged.arm.renderGeneration ||
                    !harken::ReanchorKnownCompletionBeforePublication(
                        completion, timing.newExecuteFrame,
                        &mirror.newPhysicalCompletion)) return false;
                mirror.oldPhysicalCompletion = completion;
            }
            staged.startMirror = mirror;
        }
    }
    return true;
}

bool CapturePendingPrivateVcLaneEntryMapping(harken::Engine& engine,
    harken::EnginePlayableServiceRow& row, harken::EngineActionPlayScratch& scratch,
    harken::EngineImmediateEntryAttempt& attempt) noexcept {
    auto& storage = scratch.storage;
    auto& descriptor = scratch.frontierDescriptor;
    const auto& originalEntry = scratch.privateInitialVcPageCohort;
    if (originalEntry.laneEntryOrdinal != UINT32_MAX) {
        harken::ImmediateLanePrivateVariableControlEntryMapping mapping{};
        if (!engine.immediateActionLane.CapturePrivateVariableControlEntryMapping(
                attempt.lane, attempt.root, originalEntry.laneEntryOrdinal, descriptor.entry,
                engine.timelinePool, engine.timelineArms, engine.decisions, &mapping)) return false;
        auto& receiver = row.privateImmediateEntry;
        if (!MatchesPrivateImmediateEntryReceiver(engine, row) ||
            !(receiver.entry == descriptor.entry) || receiver.projectionReceived ||
            !engine.immediateActionLane.CapturePrivateEntryBucketShape(receiver.lane, receiver.root,
                receiver.ordinal, receiver.entry, &receiver.shape)) return false;
        if (originalEntry.laneAcceptedOriginals) {
            if (mapping.firstMember != originalEntry.laneFirstMemberOrdinal ||
                mapping.memberCount != originalEntry.laneMemberCount ||
                mapping.ownedGroupCount != originalEntry.laneOwnedGroupCount ||
                originalEntry.laneOwnedGroupCount > storage.privateInitialVcLaneGroups.size()) return false;
            const harken::ScheduleGroupSliceIdentity outer[] = {
                row.InitialLaneDiscreteGroup(), row.InitialLaneContinuousGroup(), descriptor.primary};
            for (std::size_t index = 0; index < mapping.groups.size(); ++index) {
                if (mapping.groups[index] == UINT32_MAX && index < 2 &&
                    outer[index] == harken::ScheduleGroupSliceIdentity{}) continue;
                harken::ScheduleGroupSliceIdentity actual{};
                if (!engine.immediateActionLane.CapturePrivatePinGroup(attempt.lane, mapping.groups[index], &actual) ||
                    !(actual == outer[index])) return false;
            }
            if (engine.privateInitialVcLaneTransferHookForTest != nullptr)
                engine.privateInitialVcLaneTransferHookForTest(engine, scratch, 4,
                    engine.privateInitialVcLaneTransferContextForTest);
            return true;
        }
        if (scratch.initialFrontierSideCount != originalEntry.descriptors.size()) return false;
        std::uint32_t memberBase = 0;
        for (std::size_t side = 0; side < originalEntry.descriptors.size(); ++side) {
            harken::ScheduleGroupSliceIdentity actual{};
            const auto& transferred = storage.initialFrontierSides[side];
            const auto* service = engine.ResolvePlayableService(transferred.service);
            if (service == nullptr) return false;
            const auto& serviceGroup = side == 0 ? service->InitialLaneDiscreteGroup() :
                service->InitialLaneContinuousGroup();
            const auto memberCount = originalEntry.descriptors[side].memberCount;
            if (memberCount == 0 || memberBase >= originalEntry.laneMemberCount ||
                memberCount > originalEntry.laneMemberCount - memberBase ||
                !engine.immediateActionLane.CapturePrivatePinGroup(attempt.lane,
                    mapping.groups[side], &actual) ||
                !(actual == originalEntry.laneMemberManifests[memberBase].group) ||
                !(actual == transferred.group) || !(actual == serviceGroup))
                return false;
            memberBase += memberCount;
        }
        if (memberBase != originalEntry.laneMemberCount) return false;
        harken::ScheduleGroupSliceIdentity actualPrimary{};
        if (!engine.immediateActionLane.CapturePrivatePinGroup(attempt.lane,
                mapping.groups[2], &actualPrimary) || !(actualPrimary == descriptor.primary)) return false;
        if (engine.privateInitialVcLaneTransferHookForTest != nullptr)
            engine.privateInitialVcLaneTransferHookForTest(engine, scratch, 4,
                engine.privateInitialVcLaneTransferContextForTest);
    }
    return true;
}

bool PublishPendingVariableControlInitialArms(harken::Engine& engine,
    harken::EnginePlayableServiceRow& row, std::uint32_t& publishIndex,
    bool& successorMirrorExposed) noexcept {
    const auto publishArm = [&](harken::TimelineArmToken token) {
        if (engine.forceImmediateQueueArmPublishFailureAtForTest ==
                publishIndex++) {
            engine.forceImmediateQueueArmPublishFailureAtForTest = UINT32_MAX;
            return false;
        }
        return engine.timelineArms.Publish(token);
    };
    for (std::uint32_t leaf = 0; leaf < row.scheduleLeafCount; ++leaf) {
        std::size_t logicalSlot = 0;
        std::size_t physicalSlot = 0;
        if (!ResolveImmediateInitialMemberSlots(
                engine, row, leaf, &logicalSlot, &physicalSlot))
            return false;
        const auto* program = ResolveInitialMemberProgram(engine, logicalSlot);
        if (program == nullptr || !publishArm(program->armToken))
            return false;
        successorMirrorExposed = true;
    }
    return true;
}

bool PublishPendingVariableControlRoot(harken::Engine& engine,
    harken::EngineActionPlayScratch& scratch,
    harken::EngineImmediateEntryAttempt& attempt) noexcept {
    if (attempt.privateVcProducerCount != 0) {
        if (!MatchesPrivateImmediateVcProducerChain(engine, attempt, true)) return false;
        auto token = attempt.privateVcProducerHead;
        for (std::uint32_t index = 0; index < attempt.privateVcProducerCount; ++index) {
            const auto* producer = FindFrontierAttempt(engine, token);
            if (producer == nullptr || producer->storage.phase !=
                    harken::EngineFrontierAttemptPhase::PrivateCommitted) return false;
            token = producer->privateInitialVcPageCohort.rootProducerNext;
        }
        if (token.Valid()) return false;
    }
    if (!attempt.gate.Finalize(attempt.generation) ||
        !attempt.gate.Commit(attempt.generation) ||
        !engine.timelinePool.PublishImmediateLaneGroups(attempt.root)) return false;
    if (attempt.privateVcProducerCount != 0) {
        attempt.privateVcPoolPublished = true;
#if defined(HARKEN_TEST_TIMELINE_CAPACITY_OVERRIDE)
        if (engine.forcePrivateVcRootPublicationFailureAtForTest == 0) {
            engine.forcePrivateVcRootPublicationFailureAtForTest = UINT32_MAX;
            return false;
        }
#endif
    }
    if (attempt.privateVcProducerCount != 0) {
        auto token = attempt.privateVcProducerHead;
        for (std::uint32_t index = 0; index < attempt.privateVcProducerCount; ++index) {
            auto* producer = FindFrontierAttempt(engine, token);
            if (producer == nullptr || !engine.decisions.PublishFrontierActivation(
                    producer->frontierCoordinator)) return false;
#if defined(HARKEN_TEST_TIMELINE_CAPACITY_OVERRIDE)
            if (index == 0 && attempt.privateVcProducerCount > 1 &&
                engine.forcePrivateVcRootPublicationFailureAtForTest == 2) {
                engine.forcePrivateVcRootPublicationFailureAtForTest = UINT32_MAX;
                return false;
            }
#endif
            token = producer->privateInitialVcPageCohort.rootProducerNext;
        }
        if (token.Valid()) return false;
    } else if (!engine.decisions.PublishFrontierActivation(scratch.frontierCoordinator)) return false;
#if defined(HARKEN_TEST_TIMELINE_CAPACITY_OVERRIDE)
    if (attempt.privateVcProducerCount != 0 && engine.forcePrivateVcRootPublicationFailureAtForTest == 1) {
        engine.forcePrivateVcRootPublicationFailureAtForTest = UINT32_MAX;
        return false;
    }
#endif
    auto futureIndex = attempt.queueFutureHead;
    for (std::uint32_t index = 0; index < attempt.queueFutureCount; ++index) {
        if (futureIndex >= engine.queueFutureRecords.size()) return false;
        const auto& future = engine.queueFutureRecords[futureIndex];
        if (!future.occupied || future.root != attempt.root ||
            future.attemptGeneration != attempt.generation ||
            !engine.decisions.PublishFrontierActivation(
                future.coordinator)) return false;
        futureIndex = future.next;
    }
    if (futureIndex != UINT32_MAX) return false;
    auto recordIndex = attempt.queueContinuationHead;
    for (std::uint32_t index = 0;
         index < attempt.queueContinuationCount; ++index) {
        if (recordIndex >= engine.queueContinuationRecords.size())
            return false;
        const auto& record = engine.queueContinuationRecords[recordIndex];
        if (!engine.decisions.PublishFrontierActivation(
                record.coordinator)) {
            return false;
        }
        recordIndex = record.next;
    }
    if (recordIndex != UINT32_MAX ||
        !engine.immediateActionLane.Publish(attempt.lane)) {
        return false;
    }
    return true;
}

bool TransferPendingVariableQueueRows(harken::Engine& engine,
    const harken::EngineImmediateEntryAttempt& attempt, std::uint64_t anchor,
    std::size_t queueMemberCount) noexcept {
    for (std::size_t index = 0; index < queueMemberCount; ++index) {
        const auto& timing = engine.initialQueueTimingMembersScratch[index];
        auto* holder = engine.ResolvePlayableService(timing.service,
            engine.playableServices[timing.service.slot].ownerInstance,
            engine.playableServices[timing.service.slot].ownerEpoch);
        if (holder == nullptr || holder->PendingImmediateCohortRoot() != attempt.root ||
            !holder->queueTimingPending || holder->QueueFiling().queueSuccessorProgramBank != timing.successorBank) return false;
        holder->startFrame = timing.newEntryFrame;
        holder->queueInitialCohortEntryFrame = anchor;
        holder->QueuePayload().queueCompletionFrame = timing.newCompletionFrame;
        if (holder->hasZeroWorkCompletion) holder->zeroWorkCompletionFrame = timing.newZeroWorkCompletionFrame;
        if (holder->QueueFiling().queueTransitionEndFrame != 0) holder->QueueFiling().queueTransitionEndFrame = timing.newTransitionEndFrame;
        for (std::uint32_t group = 0; group < timing.groupCount; ++group)
            holder->QueuePayload().queueUnplacedGroupFrames[group] = timing.newGroupFrames[group];
        if (timing.currentCompletionBound) holder->QueuePayload().queueCurrentCompletion = timing.currentCompletion;
        if (timing.successorCompletionBound) holder->QueueFiling().queueSuccessorCompletion = timing.successorCompletion;
        if (holder->QueuePayload().queueUnplacedCredit.Valid()) {
            if (!engine.timelinePool.CancelUnplacedBatchCredit(&holder->QueuePayload().queueUnplacedCredit)) return false;
            holder->QueuePayload().queueUnplacedDemandCredit = {};
            holder->QueuePayload().queueUnplacedDemand = {};
            holder->QueuePayload().queueUnplacedGroupCount = 0;
            holder->QueuePayload().queueUnplacedTransactionCount = 0;
        }
        holder->immediateLane = attempt.lane;
        holder->pendingImmediateEntry = false;
        holder->phase = harken::EnginePlayableStartPhase::Filed;
        RebasePendingImmediateStopIntents(engine, *holder);
    }
    return true;
}

[[maybe_unused]] bool CollectInitialQueueTimingMembers(
    harken::Engine& engine,
    const harken::EngineImmediateEntryAttempt& attempt,
    std::uint64_t finalEntryFrame, std::size_t* outCount,
    std::size_t* outProgramCount,
    std::size_t* outEventCount,
    std::size_t* outLeafCount,
    std::size_t* outGroupCount,
    std::size_t* outHolderCount) noexcept {
    if (outCount == nullptr || outProgramCount == nullptr ||
        outEventCount == nullptr || outLeafCount == nullptr ||
        outGroupCount == nullptr || outHolderCount == nullptr ||
        !attempt.active || attempt.root == 0 ||
        !attempt.initialService.Valid() ||
        attempt.initialInvocationGeneration == 0) return false;
    const auto firing = attempt.root;
    const auto oldCohortEntryFrame = attempt.initialEntryFrame;
    *outCount = 0;
    *outProgramCount = 0;
    *outEventCount = 0;
    *outLeafCount = 0;
    *outGroupCount = 0;
    *outHolderCount = 0;
    auto& candidates = engine.initialQueueTimingMembersScratch;
    auto& programs = engine.initialQueueTimingProgramsScratch;
    auto& events = engine.initialQueueTimingEventsScratch;
    auto& groups = engine.initialQueueTimingGroupsScratch;
    for (auto& member : engine.playableServices) {
        if (!member.queueTimingPending ||
            (member.phase == harken::EnginePlayableStartPhase::Free &&
             !MatchesPrivateCommittedInitialQueueTimingMember(engine, member, attempt)) ||
            member.PendingImmediateCohortRoot() != firing ||
            !member.InvocationValid()) continue;
        auto* root = ResolveInitialQueueTimingEntry(engine, member, &attempt);
        if (root == nullptr) continue;
        if (*outCount == candidates.size() || member.queueTimingFinalized ||
            member.queueInitialCohortEntryFrame != oldCohortEntryFrame ||
            member.QueuePayload().queueUnplacedGroupCount >
                member.QueuePayload().queueUnplacedGroupFrames.size() ||
            (member.QueuePayload().queueUnplacedTransactionCount != 0 &&
             (engine.InitialQueueFilingFuture(member).queueSuccessorProgramBank == nullptr ||
              engine.InitialQueueFilingFuture(member).queueSuccessorProgramBank->published ||
              engine.InitialQueueFilingFuture(member).queueSuccessorProgramBank->programCount !=
                  member.QueuePayload().queueUnplacedTransactionCount)) ||
            (member.QueuePayload().queueUnplacedGroupCount != 0 &&
             !member.QueuePayload().queueUnplacedCredit.Valid()) ||
            (member.QueuePayload().queueUnplacedCredit.Valid() &&
             (!member.QueuePayload().queueUnplacedDemandCredit.Valid() ||
              member.QueuePayload().queueUnplacedDemandCredit.slot !=
                  member.QueuePayload().queueUnplacedCredit.slot ||
              member.QueuePayload().queueUnplacedDemandCredit.generation !=
                  member.QueuePayload().queueUnplacedCredit.generation ||
              member.QueuePayload().queueUnplacedDemandCredit.epoch !=
                  member.QueuePayload().queueUnplacedCredit.epoch))) return false;
        auto& candidate = candidates[(*outCount)++];
        candidate = {};
        candidate.service = member.identity;
        candidate.successorBank = engine.InitialQueueFilingFuture(member).queueSuccessorProgramBank;
        candidate.credit = member.QueuePayload().queueUnplacedCredit;
        candidate.oldEntryFrame = member.startFrame;
        if (!ReanchorInitialQueueFrame(member.startFrame,
                oldCohortEntryFrame, finalEntryFrame,
                &candidate.newEntryFrame)) return false;
        candidate.groupCount = member.QueuePayload().queueUnplacedGroupCount;
        const bool conditionalTargetTransition = member.queueFirstContinuationLane &&
            engine.InitialQueueFilingFuture(member).queueTransition.Valid() &&
            ((candidate.groupCount == 2u && engine.InitialQueueFilingFuture(member).queueSourceControlArmCount == 0u) ||
             (candidate.groupCount == 3u && engine.InitialQueueFilingFuture(member).queueSourceSchedule.eventCount == 1u && engine.InitialQueueFilingFuture(member).queueSourceControlArmCount == 1u)) &&
            engine.InitialQueueFilingFuture(member).queueTransitionGroupArmCount != 0u;
        if (conditionalTargetTransition ||
            (!member.queueFirstContinuationLane && candidate.groupCount == 2u &&
             engine.InitialQueueFilingFuture(member).queueTransitionGroupArmCount == 2u &&
             engine.InitialQueueFilingFuture(member).queueSourceControlArmCount == 1u)) {
            harken::TransitionInstanceSnapshot transition{};
            if (!engine.InitialQueueFilingFuture(member).queueTransition.Valid() ||
                !engine.transitionInstances.Capture(engine.InitialQueueFilingFuture(member).queueTransition, &transition) ||
                transition.state != harken::TransitionAudibleGateState::Replaceable ||
                transition.retiredAtAudioSequence != 0 ||
                transition.lockBlock != transition.audibleFrame / engine.config.blockFrames ||
                !ReanchorInitialQueueFrame(transition.audibleFrame,
                    oldCohortEntryFrame, finalEntryFrame,
                    &candidate.newTransitionAudibleFrame)) return false;
            candidate.privateTimingTransition = engine.InitialQueueFilingFuture(member).queueTransition;
            candidate.oldTransitionAudibleFrame = transition.audibleFrame;
            candidate.oldTransitionLockBlock = transition.lockBlock;
            candidate.newTransitionLockBlock =
                candidate.newTransitionAudibleFrame / engine.config.blockFrames;
        }
        candidate.successorHasZeroWorkCompletion =
            engine.InitialQueueFilingFuture(member).queueSuccessorHasZeroWorkCompletion;
        candidate.oldSuccessorZeroWorkCompletionFrame =
            engine.InitialQueueFilingFuture(member).queueSuccessorZeroWorkCompletionFrame;
        if (candidate.successorHasZeroWorkCompletion &&
            !ReanchorInitialQueueFrame(
                candidate.oldSuccessorZeroWorkCompletionFrame,
                oldCohortEntryFrame, finalEntryFrame,
                &candidate.newSuccessorZeroWorkCompletionFrame)) return false;
        candidate.transactionCount = member.QueuePayload().queueUnplacedTransactionCount;
        candidate.firstProgram = *outProgramCount;
        candidate.firstGroup = *outGroupCount;
        const auto firstEvent = *outEventCount;
        if (!ReanchorInitialQueueFrame(member.QueuePayload().queueCompletionFrame,
                oldCohortEntryFrame, finalEntryFrame,
                &candidate.newCompletionFrame) ||
            (member.hasZeroWorkCompletion &&
             !ReanchorInitialQueueFrame(
                 member.zeroWorkCompletionFrame,
                 oldCohortEntryFrame, finalEntryFrame,
                 &candidate.newZeroWorkCompletionFrame)) ||
            (engine.InitialQueueFilingFuture(member).queueTransitionEndFrame != 0 &&
             !ReanchorInitialQueueFrame(engine.InitialQueueFilingFuture(member).queueTransitionEndFrame,
                 oldCohortEntryFrame, finalEntryFrame,
                 &candidate.newTransitionEndFrame))) return false;
        for (std::uint32_t index = 0; index < candidate.groupCount;
             ++index) {
            if (!ReanchorInitialQueueFrame(
                    member.QueuePayload().queueUnplacedGroupFrames[index],
                    oldCohortEntryFrame, finalEntryFrame,
                    &candidate.newGroupFrames[index])) return false;
        }
        if (candidate.groupCount > groups.size() - *outGroupCount ||
            engine.InitialQueueFilingFuture(member).queueTransitionGroupArmCount > UINT16_MAX ||
            engine.InitialQueueFilingFuture(member).queueSourceControlArmCount > UINT16_MAX ||
            (candidate.groupCount != 0 &&
             (!member.initialQueueEntryDecision.Valid() ||
              member.QueuePayload().initialQueueEntryAttemptGeneration !=
                  attempt.generation))) return false;
        for (std::uint32_t index = 0; index < candidate.groupCount;
             ++index) {
            auto& group = groups[(*outGroupCount)++];
            group = {};
            group.executeFrame = candidate.newGroupFrames[index];
            const bool initial = member.queueFirstContinuationLane &&
                index == 0u;
            group.decision = member.queueFirstContinuationLane && !initial
                ? engine.InitialQueueFilingFuture(member).queueDecision : member.initialQueueEntryDecision;
            group.sliceIndex = member.queueFirstContinuationLane
                ? static_cast<std::uint16_t>(initial ? 0u : index - 1u)
                : static_cast<std::uint16_t>(index);
            group.members = initial
                ? (member.QueuePayload().queueInitialCurrentDelayedCount == 0u ? nullptr
                    : member.QueuePayload().queueInitialCurrentDelayedArms.data())
                : (engine.InitialQueueFilingFuture(member).queueTransitionGroupArmCount == 0u ? nullptr
                    : engine.InitialQueueFilingFuture(member).queueTransitionGroupArms.data());
            group.memberCount = initial ? member.QueuePayload().queueInitialCurrentDelayedCount :
                static_cast<std::uint16_t>(engine.InitialQueueFilingFuture(member).queueTransitionGroupArmCount);
            group.sourceControlCount = initial ? 0u :
                static_cast<std::uint16_t>(engine.InitialQueueFilingFuture(member).queueSourceControlArmCount);
        }
        const auto reanchorCompletion = [&](const auto& original,
                                            auto* output,
                                            bool* bound) {
            *bound = harken::IsBoundKnownCompletionPredicate(original);
            if (!*bound) return true;
            std::uint64_t start = 0;
            return ReanchorInitialQueueFrame(
                       original.absoluteLogicalStartFrame,
                       oldCohortEntryFrame, finalEntryFrame,
                       &start) &&
                harken::ReanchorKnownCompletionBeforePublication(
                    original, start, output);
        };
        if (!reanchorCompletion(member.QueuePayload().queueCurrentCompletion,
                &candidate.currentCompletion,
                &candidate.currentCompletionBound) ||
            !reanchorCompletion(engine.InitialQueueFilingFuture(member).queueSuccessorCompletion,
                &candidate.successorCompletion,
                &candidate.successorCompletionBound)) return false;
        const auto captureComposite = [&](
            harken::CompositeCompletionOwnerToken token,
            std::uint32_t* count) {
            if (!token.Valid()) return true;
            harken::CompositeCompletionOwnerInfo info{};
            if (!engine.compositeCompletionOwners.Capture(token, &info) ||
                info.leafCount == 0 ||
                info.leafCount > std::numeric_limits<std::size_t>::max() - *outLeafCount)
                return false;
            *count = info.leafCount;
            for (std::uint32_t index = 0; index < info.leafCount;
                 ++index) {
                harken::KnownScheduleLeafV1 original{};
                if (!engine.compositeCompletionOwners.CaptureLeaf(
                        token, index, &original)) return false;
                auto staged = original;
                if (!ReanchorInitialQueueFrame(
                        original.absoluteLeafStartFrame,
                        oldCohortEntryFrame, finalEntryFrame,
                        &staged.absoluteLeafStartFrame) ||
                    !harken::ReanchorKnownCompletionBeforePublication(
                        original.predicate,
                        staged.absoluteLeafStartFrame,
                        &staged.predicate)) return false;
                ++*outLeafCount;
            }
            return true;
        };
        if (!captureComposite(member.QueuePayload().queueCurrentCompositeOwner,
                &candidate.currentLeafCount) ||
            !captureComposite(engine.InitialQueueFilingFuture(member).queueSuccessorCompositeOwner,
                &candidate.successorLeafCount)) return false;
        if (engine.InitialQueueFilingFuture(member).queueConditional.Valid()) {
            candidate.queue = member.queueInstance;
            candidate.conditional = engine.InitialQueueFilingFuture(member).queueConditional;
            candidate.decision = engine.InitialQueueFilingFuture(member).queueDecision;
            candidate.currentOccurrence = member.QueuePayload().queueCurrentOccurrence;
            if (!candidate.queue.Valid() || !candidate.decision.Valid() ||
                candidate.currentOccurrence.generation == 0) return false;
            candidate.conditionalLogicalStartFrame =
                candidate.currentCompletionBound
                    ? candidate.currentCompletion.absoluteLogicalStartFrame
                    : 0;
            candidate.conditionalLogicalCompletionFrame =
                member.hasZeroWorkCompletion
                    ? candidate.newZeroWorkCompletionFrame
                    : 0;
        }
        const auto* bank = candidate.successorBank;
        const auto appendHolder = [&]() {
            if (!candidate.credit.Valid())
                return candidate.transactionCount == 0 &&
                    candidate.groupCount == 0;
            const auto& demand = member.QueuePayload().queueUnplacedDemand;
            const auto eventCount = *outEventCount - firstEvent;
            std::size_t distinctFrames = 0;
            for (std::size_t index = firstEvent;
                 index < *outEventCount; ++index) {
                bool prior = false;
                for (std::size_t earlier = firstEvent;
                     earlier < index; ++earlier)
                    if (events[earlier].newExecuteFrame ==
                        events[index].newExecuteFrame) {
                        prior = true;
                        break;
                    }
                if (!prior) ++distinctFrames;
            }
            if (demand.transactions != candidate.transactionCount ||
                demand.preparedClaims !=
                    (candidate.transactionCount == 0 ? 0u : 1u) ||
                demand.events != eventCount ||
                demand.frameBatches != distinctFrames ||
                demand.groupHeaders != candidate.groupCount ||
                *outHolderCount == candidates.size()) return false;
            ++*outHolderCount;
            return true;
        };
        if (candidate.transactionCount == 0) {
            if (!appendHolder()) return false;
            continue;
        }
        if (bank->eventCount > events.size() - *outEventCount ||
            candidate.transactionCount > programs.size() -
                *outProgramCount) return false;
        for (std::uint32_t programIndex = 0;
             programIndex < candidate.transactionCount; ++programIndex) {
            const auto& frozen = bank->schedules[programIndex];
            auto& staged = programs[(*outProgramCount)++];
            staged = {};
            staged.frozen = &frozen;
            staged.arm = frozen.armToken;
            staged.firstEvent = *outEventCount;
            staged.eventCount = frozen.eventCount;
            if (!ReanchorInitialQueueFrame(frozen.entryAnchorFrame,
                    oldCohortEntryFrame, finalEntryFrame,
                    &staged.newEntryFrame) ||
                frozen.events == nullptr ||
                frozen.runtimeProgram.program == nullptr ||
                frozen.eventCount > events.size() - *outEventCount) return false;
            const auto* runtime = frozen.runtimeProgram.program;
            std::size_t eventBase = bank->events.size();
            std::size_t payloadBase = bank->payloads.size();
            for (std::size_t index = 0; index < bank->eventCount; ++index)
                if (frozen.events == &bank->events[index]) {
                    eventBase = index;
                    break;
                }
            for (std::size_t index = 0; index < bank->eventCount; ++index)
                if (runtime->payloads == &bank->payloads[index]) {
                    payloadBase = index;
                    break;
                }
            if (eventBase > bank->eventCount ||
                frozen.eventCount > bank->eventCount - eventBase ||
                payloadBase > bank->eventCount ||
                runtime->payloadCount > bank->eventCount -
                    payloadBase) return false;
            for (std::uint32_t eventIndex = 0;
                 eventIndex < frozen.eventCount; ++eventIndex) {
                const auto& source = frozen.events[eventIndex];
                if (source.armToken.slot != staged.arm.slot ||
                    source.armToken.generation !=
                        staged.arm.generation ||
                    source.armToken.renderSlot !=
                        staged.arm.renderSlot ||
                    source.armToken.renderGeneration !=
                        staged.arm.renderGeneration ||
                    source.frameOffsetFromEntry < 0 ||
                    static_cast<std::uint64_t>(
                        source.frameOffsetFromEntry) >
                        UINT64_MAX - frozen.entryAnchorFrame ||
                    source.payload >= runtime->payloadCount) return false;
                const auto& payload = runtime->payloads[source.payload];
                if (payload.kind != harken::TimelineEventKind::Start &&
                    payload.kind != harken::TimelineEventKind::Envelope &&
                    payload.kind != harken::TimelineEventKind::Stop) return false;
                auto& event = events[(*outEventCount)++];
                event = {};
                event.frozen = &source;
                event.payload = &payload;
                event.holder = candidate.service;
                event.programIndex = *outProgramCount - 1u;
                const auto oldExecuteFrame = frozen.entryAnchorFrame +
                    static_cast<std::uint64_t>(
                        source.frameOffsetFromEntry);
                if (!ReanchorInitialQueueFrame(oldExecuteFrame,
                        oldCohortEntryFrame, finalEntryFrame,
                        &event.newExecuteFrame) ||
                    event.newExecuteFrame < finalEntryFrame) return false;
                event.relativeFrame =
                    event.newExecuteFrame - finalEntryFrame;
                if (eventIndex == 0 ||
                    event.newExecuteFrame < staged.newArmStartFrame)
                    staged.newArmStartFrame = event.newExecuteFrame;
                if (payload.kind == harken::TimelineEventKind::Envelope &&
                    (!ReanchorInitialQueueFrame(
                         payload.envelopeStartFrame,
                         oldCohortEntryFrame, finalEntryFrame,
                         &event.newEnvelopeStartFrame) ||
                     !ReanchorInitialQueueFrame(
                         payload.envelopeEndFrame,
                         oldCohortEntryFrame, finalEntryFrame,
                         &event.newEnvelopeEndFrame))) return false;
                if (payload.kind == harken::TimelineEventKind::Stop &&
                    !ReanchorInitialQueueFrame(payload.envelopeEndFrame,
                        oldCohortEntryFrame, finalEntryFrame,
                        &event.newEnvelopeEndFrame)) return false;
            }
            if (!staged.arm.Valid() || frozen.eventCount == 0 ||
                engine.config.blockFrames == 0) return false;
            staged.newArmDeadline =
                (staged.newArmStartFrame / engine.config.blockFrames) *
                engine.config.blockFrames;
        }
        if (!appendHolder()) return false;
    }
    return true;
}

void DischargeInitialQueueTimingGates(harken::Engine& engine) noexcept {
    for (std::uint32_t cursor = 0; auto* row = NextPendingImmediateEntryService(engine, &cursor);) {
        auto& member = *row;
        if (!member.queueTimingPending ||
            member.phase == harken::EnginePlayableStartPhase::Free ||
            member.PendingImmediateCohortRoot() == 0) continue;
        const auto* privateAttempt = FindImmediateEntryAttempt(
            engine, member.PendingImmediateCohortRoot());
        auto* root = ResolveInitialQueueTimingEntry(engine, member, privateAttempt);
        const bool exactPath = root != nullptr;
        if (exactPath) {
            if (privateAttempt != nullptr &&
                ((privateAttempt->initialService == root->identity &&
                  privateAttempt->initialInvocationGeneration == root->invocationGeneration) ||
                 engine.MatchesInitialSoundQueueParticipant(*privateAttempt, *root, true)) &&
                privateAttempt->privateCleanupPhase !=
                    harken::InitialQueuePrivateCleanupPhase::None &&
                privateAttempt->privateCleanupPhase !=
                    harken::InitialQueuePrivateCleanupPhase::Finished)
                continue;
        }
        if (exactPath &&
            (root->queueTimingFinalized ||
             (IsInitialQueueTimingOnlyCurrent(member) &&
              member.queueTimingFinalized))) {
            member.queueTimingPending = false;
            continue;
        }
        if (exactPath && root->phase ==
                harken::EnginePlayableStartPhase::PendingImmediateEntry &&
            root->pendingImmediateEntry) continue;
        if (exactPath &&
            member.phase != harken::EnginePlayableStartPhase::Cancelling &&
            (root->phase == harken::EnginePlayableStartPhase::Filed ||
             root->phase == harken::EnginePlayableStartPhase::Started)) {
            // Initial Queue timing stays private until the whole cohort has
            // completed its Page and lane publication transaction.
            continue;
        }
        if (member.phase != harken::EnginePlayableStartPhase::Cancelling) {
            member.phase = harken::EnginePlayableStartPhase::Cancelling;
            member.controlLifecycle =
                harken::PlayableControlLifecycle::FailingSourceActive;
            if (member.controlReason == harken::PlayableControlReason::None)
                member.controlReason = harken::PlayableControlReason::StartRefused;
        }
        if (exactPath) {
            for (std::uint32_t index = 0;
                 index < engine.sourceTerminals.Capacity(); ++index) {
                auto* source = engine.sourceTerminals.At(index);
                harken::EngineTimelineVoiceInstallIdentity install{};
                if (!engine.CapturePendingQueueSourceIdentity(member, *source, &install)) continue;
                if (engine.timelineArms.RequestCancelNeverPublished(install.startArm))
                    source->retryAfterMissedEntry = true;
            }
        }
        (void)AbortTimelineArm(engine, member.arm);
        member.queueTimingPending = false;
    }
}

harken::EnginePlayableServiceRow* ResolveOriginalPlainSource(harken::Engine& engine,
    const harken::EnginePlainImmediateSource& source) noexcept {
    auto* row = engine.ResolvePlayableService(source.service, source.owner, source.ownerEpoch);
    if (row == nullptr || !row->InvocationValid() ||
        row->invocationGeneration != source.invocationGeneration ||
        row->partition.slot != source.partition.slot || row->partition.generation != source.partition.generation ||
        &row->schedule != source.schedule || !engine.playablePartitions.Owns(source.partition, source.service) ||
        !harken::OriginalSourceSubmissionRegistry::SameToken(row->arm, source.original.event.armToken)) return nullptr;
    return row;
}

harken::EngineAuthoredStopResource* ResolveOriginalPlainStop(harken::Engine& engine,
    const harken::EngineImmediateEntryAttempt& attempt, harken::EnginePlainImmediateStopRef reference) noexcept {
    if (reference.slot >= engine.authoredStopResources.size()) return nullptr;
    auto& resource = engine.authoredStopResources[reference.slot];
    if (resource.generation != reference.generation || !resource.originalPlainSelected ||
        resource.originalPlainAttemptGeneration != attempt.generation ||
        resource.originalPlainCohort != attempt.root ||
        resource.originalPlainAttemptSlot >= engine.immediateEntryAttempts.size() ||
        &engine.immediateEntryAttempts[resource.originalPlainAttemptSlot] != &attempt) return nullptr;
    return &resource;
}

void MarkOriginalPlainLaneRetired(harken::Engine& engine,
    harken::EngineImmediateEntryAttempt& attempt) noexcept {
    if (!attempt.plainSelected) return;
    for (std::uint32_t index = 0; index < attempt.plainSourceCount; ++index) {
        auto& source = attempt.plainSources[index];
        source.referencesReturned = true;
        if (auto* row = ResolveOriginalPlainSource(engine, source)) {
            if (row->immediateLane.slot == attempt.lane.slot &&
                row->immediateLane.generation == attempt.lane.generation) row->immediateLane = {};
        }
    }
    for (std::uint32_t index = 0; index < attempt.plainStopCount; ++index) {
        if (auto* resource = ResolveOriginalPlainStop(engine, attempt, attempt.plainStops[index]))
            resource->originalPlainReferencesReturned = true;
    }
    attempt.plainReferencesReturned = true;
}

bool AbortOriginalPlainEntry(harken::Engine& engine,
    harken::EngineImmediateEntryAttempt& attempt, std::uint64_t completed) noexcept {
    attempt.plainAbortPending = true;
    attempt.plainLayout = {};
    for (std::uint32_t index = 0; index < attempt.plainSourceCount; ++index)
        if (attempt.plainSources[index].bindingReader.Valid() &&
            !attempt.plainSources[index].bindingReader.Release(completed)) return false;
    if (attempt.lane.Valid()) {
        if (!engine.immediateActionLane.Cancel(attempt.lane) ||
            !engine.RetireOriginalImmediateEntryLane(attempt, completed)) return false;
        MarkOriginalPlainLaneRetired(engine, attempt);
        attempt.lane = {};
    } else if (!attempt.plainReferencesReturned) return false;
    (void)attempt.gate.Abort(attempt.generation);
    for (std::uint32_t index = 0; index < attempt.plainSourceCount; ++index) {
        auto& saved = attempt.plainSources[index];
        if (auto* row = ResolveOriginalPlainSource(engine, saved)) {
            (void)AbortTimelineArm(engine, saved.original.event.armToken);
            row->pendingImmediateEntry = false;
            row->pendingImmediateRetry = false;
            row->pendingFutureCount = 0;
            if (attempt.laneFailureReason == harken::ActionTerminalReason::None) {
                if (attempt.plainCancellationIntent != 0) {
                    if (row->pendingCancellationIntent == 0 &&
                        row->phase != harken::EnginePlayableStartPhase::Cancelling &&
                        !row->partitionRetiring) {
                        row->pendingControlCause = attempt.plainCancellationCause;
                        row->pendingCancellationIntent = attempt.plainCancellationIntent;
                        row->pendingCancellationFadeMs = attempt.plainCancellationFadeMs;
                    }
                    harken::MonitorControlCause cause{};
                    if (CaptureServiceControlCause(engine, *row, &cause))
                        RecordServiceControlCause(engine, *row, cause);
                } else {
                    row->phase = harken::EnginePlayableStartPhase::Cancelling;
                    row->controlLifecycle = harken::PlayableControlLifecycle::Cancelling;
                }
                continue;
            }
            row->phase = harken::EnginePlayableStartPhase::Cancelling;
            if (row->controlReason == harken::PlayableControlReason::None) {
                const bool capacity = attempt.laneFailureReason == harken::ActionTerminalReason::Capacity;
                row->controlLifecycle = harken::PlayableControlLifecycle::FailingSourceActive;
                row->controlReason = capacity ? harken::PlayableControlReason::StartRefused :
                    harken::PlayableControlReason::Deadline;
                row->Invocation().actionTerminalResult = VN_BACKPRESSURE;
                row->Invocation().actionTerminalReason = attempt.laneFailureReason;
            }
        }
    }
    for (std::uint32_t index = 0; index < attempt.plainStopCount; ++index) {
        auto* resource = ResolveOriginalPlainStop(engine, attempt, attempt.plainStops[index]);
        if (resource != nullptr && resource->operationSlot < engine.authoredStopRoots.size())
            (void)CancelAuthoredStopOperation(engine, engine.authoredStopRoots[resource->operationSlot]);
    }
    return true;
}

bool ReturnNativeQueueResetStopReference(harken::Engine& engine,
    harken::EngineAuthoredStopResource& resource, std::uint64_t completed) noexcept {
    if (!resource.nativeQueueReplacement.Valid()) return false;
    if (resource.originalPlainReferencesReturned && !resource.nativeStopLaneOwner.Valid()) return true;
    if (resource.nativeStopOwnerSlot == UINT32_MAX) {
        resource.originalPlainReferencesReturned = true;
        return true;
    }
    if (resource.nativeStopOwnerSlot >= engine.authoredStopResources.size()) return false;
    auto& owner = engine.authoredStopResources[resource.nativeStopOwnerSlot];
    if (owner.generation != resource.nativeStopOwnerGeneration ||
        owner.operationSlot != resource.operationSlot) return false;
    const auto lane = owner.originalPlainLane;
    if (!lane.Valid()) return resource.originalPlainReferencesReturned;
    if (!engine.immediateActionLane.IsOriginalAttemptLifetimePinFor(owner.nativeStopLaneOwner,
            lane, owner.originalPlainCohort)) return false;
    if (!owner.nativeStopPublished) {
        if (!engine.immediateActionLane.Cancel(lane) ||
            !engine.immediateActionLane.Retire(lane, completed, &owner.nativeStopLaneOwner)) return false;
        for (auto& linked : engine.authoredStopResources)
            if (linked.nativeStopOwnerSlot == owner.nativeStopOwnerSlot &&
                linked.nativeStopOwnerGeneration == owner.generation) linked.originalPlainReferencesReturned = true;
        owner.originalPlainLane = {};
        return true;
    }
    if (!resource.originalPlainReferencesReturned) {
        const harken::TimelineTransactionProgramRef program{resource.runtime.generation, &resource.runtime};
        if (resource.fence) {
            if (!engine.immediateActionLane.WithdrawPlainNoneFence(lane, owner.originalPlainCohort,
                    program, *resource.fence, completed)) return false;
        } else {
            if (resource.operationSlot >= engine.authoredStopRoots.size()) return false;
            const auto& root = engine.authoredStopRoots[resource.operationSlot];
            if (!root.operation || !engine.immediateActionLane.WithdrawPlainAuthoredControlReferences(
                    lane, owner.originalPlainCohort, program, resource.arm, *root.operation, completed)) return false;
        }
        resource.originalPlainReferencesReturned = true;
    }
    if (&owner != &resource) return true;
    for (const auto& linked : engine.authoredStopResources)
        if (linked.nativeStopOwnerSlot == owner.nativeStopOwnerSlot &&
            linked.nativeStopOwnerGeneration == owner.generation && !linked.originalPlainReferencesReturned) return false;
    if (!engine.immediateActionLane.Cancel(lane) ||
        !engine.immediateActionLane.Retire(lane, completed, &owner.nativeStopLaneOwner)) return false;
    owner.originalPlainLane = {};
    return true;
}

void RetireNativeQueueResetStopLanes(harken::Engine& engine, std::uint64_t completed) noexcept {
    if (engine.authoredStopRootPrefixCount == 0) return;
    for (auto& owner : engine.authoredStopResources) {
            if (!owner.nativeStopLaneOwner.Valid() || !owner.nativeStopPublished) continue;
        harken::ImmediateLaneObservation observation{};
        if (!engine.immediateActionLane.Observe(owner.originalPlainLane, &observation) || !observation.complete ||
            !engine.immediateActionLane.Retire(owner.originalPlainLane, completed, &owner.nativeStopLaneOwner)) continue;
        for (auto& linked : engine.authoredStopResources)
            if (linked.nativeStopOwnerSlot == owner.nativeStopOwnerSlot &&
                linked.nativeStopOwnerGeneration == owner.generation) linked.originalPlainReferencesReturned = true;
        owner.originalPlainLane = {};
    }
}

bool PublishNativeQueueResetStops(harken::Engine& engine,
    harken::Engine::OriginalQueueReplacementHolder& holder,
    const harken::EnginePlayableServiceRow& row, std::uint64_t completed) noexcept {
    for (auto& control : engine.authoredStopResources) {
        if (!control.nativeStopLaneOwner.Valid() ||
            control.nativeQueueReplacement.slot != holder.queue.slot ||
            control.nativeQueueReplacement.generation != holder.queue.generation ||
            control.nativeReplacementDomain != holder.domain.RootObservation()) continue;
        if (control.nativeStopPublished) continue;
        if (!control.committed || control.retiring || control.operationSlot >= engine.authoredStopRoots.size() ||
            control.nativeStopSequence != holder.sequence ||
            !harken::Engine::SameOriginalSingleArm(control.originalPlainSource, row.QueueFiling().queueSuccessorArm)) return false;
        auto& root = engine.authoredStopRoots[control.operationSlot];
        if (!root.operation || !root.operation->Active(root.operation->Identity())) return false;
        const auto identity = root.operation->Identity();
        harken::TimelineArmObservation ack{};
        if (control.originalControlHeader.State() != harken::CommandQueue::OriginalRangeState::Completed ||
            control.originalControlHeader.ControlDisposition() != harken::CommandQueue::OriginalControlDisposition::Settled ||
            !engine.timelineArms.Observe(control.arm, &ack) ||
            (ack.state != harken::ArmState::Armed && !control.originalPlainArmPublished) ||
            ack.armedCompletionSequence == 0 || ack.armedCompletionSequence > completed) return false;
        const auto onset = row.QueueFiling().queueSuccessorCompletion.absoluteLogicalStartFrame;
        if (!control.originalPlainBound) {
            const bool envelope = root.fadeStartFrame < identity.stopFrame && onset < identity.stopFrame;
            const auto count = envelope ? 2u : 1u;
            for (std::uint32_t i = 0; i < count; ++i) {
                const bool fade = envelope && i == 0;
                auto& payload = control.payloads[i];
                payload = {};
                payload.kind = fade ? harken::TimelineEventKind::Envelope : harken::TimelineEventKind::Stop;
                payload.envelopeDirection = harken::TimelineEnvelopeDirection::FadeOut;
                payload.reserved = harken::kTimelineEventTransientControlArm | (fade ? 0u : harken::kTimelineEventAuthoredRootStop);
                payload.target = control.installation.target;
                payload.envelopeIndex = fade ? 1u : 0u;
                payload.envelopeStartFrame = fade ? root.fadeStartFrame : 0;
                payload.envelopeEndFrame = identity.stopFrame;
                payload.authoredFadeOutCandidate = envelope;
                payload.authoredStopOperation = identity;
                payload.controlCause = root.controlCause;
                auto& event = control.events[i];
                event = {};
                event.executeFrame = fade ? std::min(identity.stopFrame, std::max(root.fadeStartFrame, onset)) : identity.stopFrame;
                event.logicCommitSequence = control.nativeStopSequence;
                event.executionOrdinal = identity.executionOrdinal;
                event.eventIndex = event.payload = i;
                event.subeventPhase = fade ? 30 : 50;
                event.authoredFadeOutCandidate = envelope;
                event.armToken = control.arm;
            }
            control.runtime.payloadCount = count;
            control.dispatchFrame = control.events[0].executeFrame;
            const harken::TimelineArmTable::AuthoredControlInput final{&*root.operation,
                {control.runtime.generation, &control.runtime}, control.events.data(), count,
                onset, root.fadeStartFrame, control.originalPlainSource.renderSlot,
                control.originalPlainSource.renderGeneration, control.installation.target,
                control.dispatchFrame / engine.config.blockFrames * engine.config.blockFrames};
            harken::TimelineArmReaderPin source;
            harken::TimelineArmTable::PendingAuthoredControlBindingProof binding;
            if (!engine.timelineArms.PinFrontierReader(control.originalPlainSource, &source) ||
                !engine.originalQueueReplacementSpans->ProveSourceAuthoredControlBinding(
                    holder.selected, engine.timelineArms, control.arm, source, final, &binding)) return false;
            engine.timelineArms.ConsumePendingAuthoredControlBinding(std::move(binding));
            if (!source.Release(completed)) return false;
            control.originalPlainBound = true;
        }
        if (!control.nativeStopLayoutPrepared) {
            std::array<harken::ImmediateLaneEvent, 3> events{};
            std::uint32_t count = 0;
            for (auto& linked : engine.authoredStopResources) {
                if (linked.nativeStopOwnerSlot != control.nativeStopOwnerSlot ||
                    linked.nativeStopOwnerGeneration != control.generation) continue;
                if (!linked.committed || linked.operationSlot != control.operationSlot) return false;
                for (std::uint32_t i = 0; i < linked.runtime.payloadCount; ++i) {
                    if (count == events.size()) return false;
                    auto& event = events[count++];
                    event.timeDomain = harken::ImmediateLaneTimeDomain::FixedAbsoluteFrame;
                    event.fixedFrame = linked.events[i].executeFrame;
                    event.armProgramGeneration = linked.arm.Valid() ? linked.runtime.generation : 0;
                    event.event.executeFrame = event.fixedFrame;
                    event.event.logicCommitSequence = control.nativeStopSequence;
                    event.event.executionOrdinal = identity.executionOrdinal;
                    event.event.eventIndex = linked.events[i].eventIndex;
                    event.event.payload = linked.events[i].payload;
                    event.event.subeventPhase = linked.events[i].subeventPhase;
                    event.event.authoredFadeOutCandidate = linked.events[i].authoredFadeOutCandidate;
                    event.event.program = {linked.runtime.generation, &linked.runtime};
                    event.event.armToken = linked.arm;
                }
            }
            if (!engine.immediateActionLane.Prepare(control.originalPlainLane, events.data(), count)) return false;
            control.nativeStopLayoutPrepared = true;
        }
        if (!control.nativeStopPinsInstalled) {
            if (!engine.immediateActionLane.PinArms(control.originalPlainLane, engine.timelineArms)) return false;
            control.nativeStopPinsInstalled = true;
        }
        if (!control.nativeStopPlaced) {
            harken::QueueInstanceTable::OriginalConditionalInitialClockBinding clock{};
            if (!holder.clock.CaptureInitialBinding(&clock) ||
                !engine.immediateActionLane.TryPlaceExactPrivate(control.originalPlainLane, clock.anchorFrame)) return false;
            control.nativeStopPlaced = true;
        }
        if (!control.originalPlainArmPublished) {
            if (!engine.timelineArms.Publish(control.arm)) return false;
            control.originalPlainArmPublished = true;
        }
        if (!engine.immediateActionLane.Publish(control.originalPlainLane)) return false;
        control.nativeStopPublished = true;
    }
    return true;
}

bool ReturnOriginalPlainStopReference(harken::Engine& engine,
    harken::EngineAuthoredStopResource& resource, std::uint64_t completed) noexcept {
    if (resource.nativeQueueReplacement.Valid()) return ReturnNativeQueueResetStopReference(engine, resource, completed);
    if (!resource.originalPlainSelected || resource.originalPlainReferencesReturned) return true;
    if (resource.originalPlainAttemptGeneration == 0 && !resource.originalPlainLane.Valid()) {
        const auto state = resource.originalControlHeader.State();
        if (state == harken::CommandQueue::OriginalRangeState::Prepared ||
            state == harken::CommandQueue::OriginalRangeState::Published) return false;
        resource.originalPlainReferencesReturned = true;
        return true;
    }
    if (resource.originalPlainAttemptSlot >= engine.immediateEntryAttempts.size()) return false;
    auto& attempt = engine.immediateEntryAttempts[resource.originalPlainAttemptSlot];
    if (!attempt.active || !attempt.plainSelected || attempt.generation != resource.originalPlainAttemptGeneration ||
        attempt.root != resource.originalPlainCohort || attempt.lane.slot != resource.originalPlainLane.slot ||
        attempt.lane.generation != resource.originalPlainLane.generation) return false;
    if (!attempt.plainPublished) return AbortOriginalPlainEntry(engine, attempt, completed);
    bool returned = false;
    const harken::TimelineTransactionProgramRef program{resource.runtime.generation, &resource.runtime};
    if (resource.fence) {
        returned = engine.immediateActionLane.WithdrawPlainNoneFence(attempt.lane, attempt.root,
            program, *resource.fence, completed);
    } else if (resource.operationSlot < engine.authoredStopRoots.size()) {
        const auto& root = engine.authoredStopRoots[resource.operationSlot];
        returned = root.operation && engine.immediateActionLane.WithdrawPlainAuthoredControlReferences(
            attempt.lane, attempt.root, program, resource.arm, *root.operation, completed);
    }
    if (returned) resource.originalPlainReferencesReturned = true;
    return returned;
}

bool ReturnOriginalPlainSourceReferences(harken::Engine& engine,
    harken::EnginePlayableServiceRow& row, std::uint64_t completed,
    std::uint8_t requestIntent, std::uint32_t requestFadeMs,
    const harken::MonitorControlCause& cause) noexcept {
    for (std::uint32_t slot = 0; slot < engine.immediateEntryAttempts.size(); ++slot) {
        auto& attempt = engine.immediateEntryAttempts[slot];
        if (!attempt.active || !attempt.plainSelected) continue;
        for (std::uint32_t index = 0; index < attempt.plainSourceCount; ++index) {
            auto& source = attempt.plainSources[index];
            if (source.service != row.identity || source.invocationGeneration != row.invocationGeneration ||
                source.partition.slot != row.partition.slot || source.partition.generation != row.partition.generation)
                continue;
            if (!attempt.plainPublished && !attempt.plainReferencesReturned) {
                if (attempt.plainCancellationIntent == 0) {
                    attempt.plainCancellationCause = cause;
                    attempt.plainCancellationIntent = requestIntent;
                    attempt.plainCancellationFadeMs = requestFadeMs;
                }
                return AbortOriginalPlainEntry(engine, attempt, completed);
            }
            bool returned = true;
            for (std::uint32_t stop = 0; stop < attempt.plainStopCount; ++stop) {
                auto* resource = ResolveOriginalPlainStop(engine, attempt, attempt.plainStops[stop]);
                if (resource != nullptr && harken::OriginalSourceSubmissionRegistry::SameToken(
                        resource->originalPlainSource, source.original.event.armToken))
                    returned = ReturnOriginalPlainStopReference(engine, *resource, completed) && returned;
            }
            if (!source.referencesReturned) {
                if (engine.immediateActionLane.WithdrawPlainSourceStartReference(attempt.lane, attempt.root,
                        source.original.event.program, source.original.event.armToken, completed))
                    source.referencesReturned = true;
                else returned = false;
            }
            if (!returned) return false;
            if (row.immediateLane.slot == attempt.lane.slot && row.immediateLane.generation == attempt.lane.generation)
                row.immediateLane = {};
            return true;
        }
    }
    return true;
}

bool OriginalPlainSourceBackingHeld(const harken::Engine& engine,
    const harken::EnginePlayableServiceRow& row) noexcept {
    for (std::uint32_t slot = 0; slot < engine.immediateEntryAttempts.size(); ++slot) {
        const auto& attempt = engine.immediateEntryAttempts[slot];
        if (!attempt.active || !attempt.plainSelected) continue;
        for (std::uint32_t index = 0; index < attempt.plainSourceCount; ++index) {
            const auto& source = attempt.plainSources[index];
            if (source.service == row.identity && source.invocationGeneration == row.invocationGeneration &&
                source.partition.slot == row.partition.slot && source.partition.generation == row.partition.generation &&
                (!source.referencesReturned || source.bindingReader.Valid())) return true;
        }
    }
    return false;
}

bool ServiceOriginalPlainReceipt(harken::Engine& engine,
    harken::EngineImmediateEntryAttempt& attempt, std::uint64_t completed) noexcept {
    if (!attempt.plainSelected) return false;
    if (attempt.plainAbortPending) (void)AbortOriginalPlainEntry(engine, attempt, completed);
    if (attempt.lane.Valid() && attempt.plainPublished) {
        harken::ImmediateLaneObservation observation{};
        if (!engine.immediateActionLane.Observe(attempt.lane, &observation) || !observation.complete) return true;
        if (observation.missed || observation.protocolRefused) {
            attempt.laneFailureReason = observation.protocolRefused ? harken::ActionTerminalReason::RuntimeError :
                observation.arenaCapacityMissed ? harken::ActionTerminalReason::Capacity : harken::ActionTerminalReason::Deadline;
            attempt.plainAbortPending = true;
        }
        if (!engine.RetireOriginalImmediateEntryLane(attempt, completed)) return true;
        MarkOriginalPlainLaneRetired(engine, attempt);
        attempt.lane = {};
        if (attempt.plainAbortPending) (void)AbortOriginalPlainEntry(engine, attempt, completed);
    }
    if (!attempt.lane.Valid() && attempt.plainReferencesReturned) {
        bool retained = false;
        for (std::uint32_t index = 0; index < attempt.plainSourceCount; ++index) {
            const auto& source = attempt.plainSources[index];
            retained |= source.bindingReader.Valid() || ResolveOriginalPlainSource(engine, source) != nullptr;
        }
        for (std::uint32_t index = 0; index < attempt.plainStopCount; ++index)
            retained |= ResolveOriginalPlainStop(engine, attempt, attempt.plainStops[index]) != nullptr;
        if (!retained && attempt.gate.Retire(attempt.generation)) {
            engine.SetImmediateEntryAttemptActive(attempt, false);
            attempt.root = 0;
        }
    }
    return true;
}

bool MaterializeOriginalPlainCandidate(harken::Engine& engine,
    harken::EngineImmediateEntryAttempt& attempt, std::uint64_t anchor,
    std::uint32_t* count, std::uint64_t* firstDue,
    harken::ActionTerminalReason* refusal) noexcept {
    *refusal = harken::ActionTerminalReason::RuntimeError;
    auto& bank = engine.pendingImmediateLaneEventsScratch;
    *count = 0;
    *firstDue = UINT64_MAX;
    const auto add = [&](harken::ImmediateLaneEvent event, std::uint64_t due) {
        if (*count >= bank.size() || due == UINT64_MAX) return false;
        event.timeDomain = harken::ImmediateLaneTimeDomain::FixedAbsoluteFrame;
        event.fixedFrame = due;
        event.relativeFrame = 0;
        event.event.executeFrame = due;
        bank[(*count)++] = event;
        *firstDue = std::min(*firstDue, due);
        return true;
    };
    for (std::uint32_t index = 0; index < attempt.plainSourceCount; ++index) {
        auto& source = attempt.plainSources[index];
        auto* row = ResolveOriginalPlainSource(engine, source);
        if (row == nullptr || engine.originalSourceSubmissions.Find(source.original.event.armToken) != source.submission)
            return false;
        const auto& original = source.original;
        if (original.timeDomain == harken::ImmediateLaneTimeDomain::RelativeToAnchor &&
            original.relativeFrame > UINT64_MAX - anchor) {
            *refusal = harken::ActionTerminalReason::Deadline; return false;
        }
        const auto due = original.timeDomain == harken::ImmediateLaneTimeDomain::FixedAbsoluteFrame ?
            original.fixedFrame : anchor + original.relativeFrame;
        const RetainedTimelineVoiceInstallBorrow install{engine, *row};
        if (install.Status() != VN_OK) return false;
        const auto duration = install.Input().facts->authoredDurationFrames;
        if (due == UINT64_MAX || (duration != UINT64_MAX && duration > UINT64_MAX - due)) {
            *refusal = harken::ActionTerminalReason::Deadline; return false;
        }
        source.chosenOnset = due;
        auto event = original;
        event.event.logicCommitSequence = row->ticket;
        event.event.transactionId = row->ticket;
        if (!add(event, due)) return false;
    }
    for (std::uint32_t index = 0; index < attempt.plainStopCount; ++index) {
        auto* resource = ResolveOriginalPlainStop(engine, attempt, attempt.plainStops[index]);
        if (resource == nullptr || resource->operationSlot >= engine.authoredStopRoots.size()) return false;
        auto& root = engine.authoredStopRoots[resource->operationSlot];
        if (!root.operation || !root.operation->Active(root.operation->Identity())) return false;
        const auto& identity = root.operation->Identity();
        const harken::EnginePlainImmediateSource* source = nullptr;
        for (std::uint32_t item = 0; item < attempt.plainSourceCount; ++item)
            if (harken::OriginalSourceSubmissionRegistry::SameToken(
                    attempt.plainSources[item].original.event.armToken, resource->originalPlainSource))
                source = &attempt.plainSources[item];
        if (source == nullptr) return false;
        const auto* row = ResolveOriginalPlainSource(engine, *source);
        if (row == nullptr) return false;
        const bool envelope = !resource->fence && root.fadeStartFrame < identity.stopFrame &&
            source->chosenOnset < identity.stopFrame;
        const auto eventCount = envelope ? 2u : 1u;
        if (!resource->fence) {
            resource->payloads = {};
            resource->events = {};
            for (std::uint32_t item = 0; item < eventCount; ++item) {
                const bool fade = envelope && item == 0;
                auto& payload = resource->payloads[item];
                payload.kind = fade ? harken::TimelineEventKind::Envelope : harken::TimelineEventKind::Stop;
                payload.envelopeDirection = harken::TimelineEnvelopeDirection::FadeOut;
                payload.reserved = harken::kTimelineEventTransientControlArm |
                    (fade ? 0u : harken::kTimelineEventAuthoredRootStop);
                payload.target = resource->installation.target;
                payload.envelopeIndex = fade ? 1u : 0u;
                payload.envelopeStartFrame = fade ? root.fadeStartFrame : 0;
                payload.envelopeEndFrame = identity.stopFrame;
                payload.authoredFadeOutCandidate = envelope;
                payload.authoredStopOperation = identity;
                payload.controlCause = root.controlCause;
                auto& event = resource->events[item];
                event.executeFrame = fade ? std::min(identity.stopFrame, std::max(root.fadeStartFrame, source->chosenOnset)) :
                    identity.stopFrame;
                event.executionOrdinal = identity.executionOrdinal;
                event.eventIndex = item;
                event.subeventPhase = fade ? 30u : 50u;
                event.payload = item;
                event.authoredFadeOutCandidate = envelope;
                event.armToken = resource->arm;
            }
            resource->runtime.payloadCount = eventCount;
            resource->dispatchFrame = resource->events[0].executeFrame;
        }
        for (std::uint32_t item = 0; item < eventCount; ++item) {
            const auto& input = resource->events[item];
            harken::ImmediateLaneEvent original{};
            original.armProgramGeneration = resource->arm.Valid() ? resource->runtime.generation : 0;
            auto& event = original.event;
            event.logicCommitSequence = row->ticket;
            event.executionOrdinal = input.executionOrdinal;
            event.eventIndex = input.eventIndex;
            event.transactionOrdinal = index + 1u;
            event.subeventPhase = input.subeventPhase;
            event.rowSequence = index + 1u;
            event.payload = input.payload;
            event.authoredFadeOutCandidate = input.authoredFadeOutCandidate;
            event.armToken = resource->arm;
            event.transactionId = row->ticket;
            event.program = {resource->runtime.generation, &resource->runtime};
            event.ownerInstanceHandle = identity.root;
            event.ownerInstanceScheduleEpoch = identity.sourceEpoch;
            event.frozenTxnValid = true;
            if (!add(original, input.executeFrame)) return false;
        }
    }
    *refusal = harken::ActionTerminalReason::None;
    return *count != 0;
}

void ServiceOriginalPlainEntry(harken::Engine& engine,
    harken::EngineImmediateEntryAttempt& attempt) noexcept {
    if (!attempt.active || !attempt.plainSelected || attempt.plainPublished || attempt.plainReferencesReturned) return;
    const auto completed = engine.mixer.BlocksRendered();
    if (attempt.plainAbortPending) { (void)AbortOriginalPlainEntry(engine, attempt, completed); return; }
    const auto fail = [&](harken::ActionTerminalReason reason) {
        attempt.laneFailureReason = reason;
        (void)AbortOriginalPlainEntry(engine, attempt, completed);
    };
    const auto block = engine.config.blockFrames;
    const auto admitted = ActionImmediateStartFrame(engine);
    if (admitted > UINT64_MAX - (block - 1u)) { fail(harken::ActionTerminalReason::Deadline); return; }
    const auto safe = (admitted + block - 1u) / block * block;
    bool wait = false;
    for (std::uint32_t index = 0; index < attempt.plainSourceCount; ++index) {
        const auto& saved = attempt.plainSources[index];
        auto* row = ResolveOriginalPlainSource(engine, saved);
        harken::TimelineArmObservation arm{};
        if (row == nullptr || !row->pendingImmediateEntry ||
            row->phase != harken::EnginePlayableStartPhase::PendingImmediateEntry ||
            !engine.timelineArms.Observe(saved.original.event.armToken, &arm)) {
            fail(harken::ActionTerminalReason::RuntimeError); return;
        }
        const auto media = engine.CapturedTimelineStreamStartStatus(saved.installation);
        if (media == harken::VariableReadCutStatus::Failed) {
            fail(harken::ActionTerminalReason::RuntimeError); return;
        }
        if (media == harken::VariableReadCutStatus::Waiting &&
            saved.original.timeDomain == harken::ImmediateLaneTimeDomain::FixedAbsoluteFrame &&
            saved.original.fixedFrame < safe) {
            fail(harken::ActionTerminalReason::Deadline); return;
        }
        wait = wait || media == harken::VariableReadCutStatus::Waiting;
        if (arm.state == harken::ArmState::PendingApply) wait = true;
        else if ((arm.state != harken::ArmState::Armed &&
            !(saved.armPublished && arm.state == harken::ArmState::Published)) || arm.armedCompletionSequence == 0 ||
            arm.armedCompletionSequence > completed) { fail(harken::ActionTerminalReason::RuntimeError); return; }
    }
    for (std::uint32_t index = 0; index < attempt.plainStopCount; ++index) {
        auto* resource = ResolveOriginalPlainStop(engine, attempt, attempt.plainStops[index]);
        if (resource == nullptr || !resource->committed || resource->retiring ||
            resource->operationSlot >= engine.authoredStopRoots.size() ||
            !engine.authoredStopRoots[resource->operationSlot].operation) {
            fail(harken::ActionTerminalReason::RuntimeError); return;
        }
        if (engine.authoredStopRoots[resource->operationSlot].operation->Identity().stopFrame < safe) {
            fail(harken::ActionTerminalReason::Deadline); return;
        }
        if (!resource->arm.Valid()) continue;
        const auto state = resource->originalControlHeader.State();
        if (state == harken::CommandQueue::OriginalRangeState::Published) { wait = true; continue; }
        harken::TimelineArmObservation arm{};
        if (state != harken::CommandQueue::OriginalRangeState::Completed ||
            resource->originalControlHeader.ControlDisposition() != harken::CommandQueue::OriginalControlDisposition::Settled ||
            !engine.timelineArms.Observe(resource->arm, &arm) ||
            (arm.state != harken::ArmState::Armed &&
             !(resource->originalPlainArmPublished && arm.state == harken::ArmState::Published)) ||
            arm.armedCompletionSequence == 0 || arm.armedCompletionSequence > completed) {
            fail(harken::ActionTerminalReason::RuntimeError); return;
        }
    }
    if (wait) return;
    if (attempt.plainGeometryChosen && attempt.plainFirstDue < safe) {
        fail(harken::ActionTerminalReason::Deadline); return;
    }
    if (!attempt.plainGeometryChosen) {
        for (std::uint32_t index = 0; index < attempt.plainSourceCount; ++index) {
            const auto& original = attempt.plainSources[index].original;
            if (original.timeDomain == harken::ImmediateLaneTimeDomain::FixedAbsoluteFrame &&
                original.fixedFrame < safe) { fail(harken::ActionTerminalReason::Deadline); return; }
        }
        harken::PrivateReservedPlainLayoutEdit edit;
        if (!engine.immediateActionLane.AcquirePrivateReservedPlainLayoutEdit(attempt.lane,
                attempt.root, attempt.originalLaneDemand, &edit)) return;
        bool chosen = false;
        bool hadLegalCandidate = false;
        for (std::uint32_t step = 0; step < std::max(1u, engine.config.publishLeadQuanta); ++step) {
            if (step > (UINT64_MAX - safe) / block) break;
            const auto anchor = safe + static_cast<std::uint64_t>(step) * block;
            std::uint32_t count = 0;
            std::uint64_t first = UINT64_MAX;
            harken::ActionTerminalReason refusal = harken::ActionTerminalReason::None;
            if (!MaterializeOriginalPlainCandidate(engine, attempt, anchor, &count, &first, &refusal)) {
                if (hadLegalCandidate && refusal == harken::ActionTerminalReason::Deadline) break;
                edit.Abort(); fail(refusal); return;
            }
            if (first < safe) { edit.Abort(); fail(harken::ActionTerminalReason::Deadline); return; }
            hadLegalCandidate = true;
            if (edit.StageCandidate(engine.pendingImmediateLaneEventsScratch.data(), count, anchor, safe) &&
                edit.SealCandidate(&attempt.plainLayout)) {
                attempt.plainAnchor = anchor;
                attempt.plainFirstDue = first;
                attempt.entryEventCount = count;
                attempt.plainGeometryChosen = true;
                chosen = true;
                break;
            }
        }
        if (!chosen) {
            edit.Abort();
            fail(harken::ActionTerminalReason::Capacity);
            return;
        }
    }
    for (std::uint32_t index = 0; index < attempt.plainSourceCount; ++index) {
        auto& source = attempt.plainSources[index];
        auto* row = ResolveOriginalPlainSource(engine, source);
        harken::EngineTimelineVoiceInstallIdentity installation{};
        if (row == nullptr || engine.originalSourceSubmissions.Find(source.original.event.armToken) != source.submission ||
            !engine.CaptureTimelineVoiceInstallIdentity(source.installation.renderHandle, &installation) ||
            !harken::OriginalSourceSubmissionRegistry::SameToken(installation.startArm, source.installation.startArm) ||
            installation.rootInstance != source.installation.rootInstance || installation.target != source.installation.target ||
            installation.releaseObserver.slot != source.installation.releaseObserver.slot ||
            installation.releaseObserver.targetSequence != source.installation.releaseObserver.targetSequence ||
            installation.busIndex != source.installation.busIndex || installation.busGeneration != source.installation.busGeneration ||
            !(installation.voiceSends == source.installation.voiceSends)) { fail(harken::ActionTerminalReason::RuntimeError); return; }
        if (!source.bound) {
            if (!engine.timelineArms.BindPendingImmediateStart(source.original.event.armToken,
                    source.chosenOnset, source.chosenOnset)) return;
            source.bound = true;
            engine.timelineVoiceInstallIdentities[source.original.event.armToken.renderSlot].onsetFrame = source.chosenOnset;
            row->startFrame = source.original.timeDomain == harken::ImmediateLaneTimeDomain::FixedAbsoluteFrame ?
                source.original.fixedFrame - source.original.relativeFrame : attempt.plainAnchor;
            source.schedule->entryAnchorFrame = row->startFrame;
        }
        if (!attempt.plainLayoutConsumed && !FinalizePendingTimelineVariableInitializer(engine, source.installation.renderHandle,
                attempt.plainLayout)) { fail(harken::ActionTerminalReason::RuntimeError); return; }
        if (!source.bindingReader.Valid() && !attempt.plainLayoutConsumed &&
            !engine.timelineArms.PinFrontierReader(source.original.event.armToken, &source.bindingReader)) return;
    }
    for (std::uint32_t index = 0; index < attempt.plainStopCount; ++index) {
        auto* resource = ResolveOriginalPlainStop(engine, attempt, attempt.plainStops[index]);
        if (resource == nullptr) { fail(harken::ActionTerminalReason::RuntimeError); return; }
        if (!resource->arm.Valid() || resource->originalPlainBound) continue;
        const harken::EnginePlainImmediateSource* source = nullptr;
        for (std::uint32_t item = 0; item < attempt.plainSourceCount; ++item)
            if (harken::OriginalSourceSubmissionRegistry::SameToken(attempt.plainSources[item].original.event.armToken,
                    resource->originalPlainSource)) source = &attempt.plainSources[item];
        if (source == nullptr || !source->bindingReader.Valid()) { fail(harken::ActionTerminalReason::RuntimeError); return; }
        auto& root = engine.authoredStopRoots[resource->operationSlot];
        harken::TimelineArmTable::AuthoredControlInput final{&*root.operation,
            {resource->runtime.generation, &resource->runtime}, resource->events.data(), resource->runtime.payloadCount,
            source->chosenOnset, root.fadeStartFrame, resource->arm.renderSlot, resource->arm.renderGeneration,
            resource->installation.target, resource->dispatchFrame};
        harken::TimelineArmTable::PendingAuthoredControlBindingProof proof;
        if (!engine.timelineArms.ProvePendingAuthoredControlBinding(resource->arm, source->bindingReader, final, &proof)) return;
        engine.timelineArms.ConsumePendingAuthoredControlBinding(std::move(proof));
        resource->originalPlainBound = true;
    }
    if (!attempt.plainLayoutConsumed) {
        attempt.plainLayout.Consume();
        attempt.plainLayoutConsumed = true;
    }
    if (!attempt.plainArmsPinned) {
        if (!engine.immediateActionLane.PinArms(attempt.lane, engine.timelineArms)) return;
        attempt.plainArmsPinned = true;
    }
    for (std::uint32_t index = 0; index < attempt.plainSourceCount; ++index) {
        auto& source = attempt.plainSources[index];
        if (source.bindingReader.Valid() && !source.bindingReader.Release(completed)) return;
        if (!source.armPublished) {
            const auto status = engine.timelineArms.PublishExact(source.original.event.armToken);
            if (status == harken::ArmPublishStatus::DeferredReservation) return;
            if (status != harken::ArmPublishStatus::Published) { fail(harken::ActionTerminalReason::RuntimeError); return; }
            source.armPublished = true;
        }
    }
    for (std::uint32_t index = 0; index < attempt.plainStopCount; ++index) {
        auto* resource = ResolveOriginalPlainStop(engine, attempt, attempt.plainStops[index]);
        if (resource == nullptr) { fail(harken::ActionTerminalReason::RuntimeError); return; }
        if (resource->arm.Valid() && !resource->originalPlainArmPublished) {
            const auto status = engine.timelineArms.PublishExact(resource->arm);
            if (status == harken::ArmPublishStatus::DeferredReservation) return;
            if (status != harken::ArmPublishStatus::Published) { fail(harken::ActionTerminalReason::RuntimeError); return; }
            resource->originalPlainArmPublished = true;
        }
    }
    if (!attempt.gate.Finalize(attempt.generation) || !attempt.gate.Commit(attempt.generation) ||
        !engine.immediateActionLane.Publish(attempt.lane)) { fail(harken::ActionTerminalReason::RuntimeError); return; }
    attempt.plainPublished = true;
    for (std::uint32_t index = 0; index < attempt.plainSourceCount; ++index)
        if (auto* row = ResolveOriginalPlainSource(engine, attempt.plainSources[index])) {
            PublishMonitorSelection(engine, row->monitorSelection, row->arm, row->renderHandle,
                MonitorInitialSelectionCause(*row, true));
            row->pendingImmediateEntry = false;
            row->pendingFutureCount = 0;
            row->queueInitialCohortEntryFrame = attempt.plainAnchor;
            row->phase = harken::EnginePlayableStartPhase::Filed;
        }
}

bool IsIndependentRelativeSound(const harken::EnginePlayableServiceRow& row) noexcept {
    return row.root.kind == harken::PlayableKindV1::Sound &&
        row.pendingImmediateTimeDomain == harken::ImmediateLaneTimeDomain::RelativeToAnchor &&
        row.pendingImmediateFixedEntryFrame == 0 && !row.parentService.Valid() &&
        !row.pendingCancellationIntent;
}

#if defined(_WIN32) && defined(HARKEN_WINDOWS_GAME_LOW_LATENCY)
bool OnlyWaitingRelativeSounds(harken::Engine& engine) noexcept {
    std::uint32_t cursor = 0;
    while (auto* row = engine.NextOccupiedPlayableService(&cursor)) {
        harken::TimelineArmObservation arm{};
        if (!row->pendingImmediateEntry ||
            row->phase != harken::EnginePlayableStartPhase::PendingImmediateEntry ||
            !IsIndependentRelativeSound(*row) || row->scheduleLeafCount > 1 ||
            !engine.timelineArms.Observe(row->arm, &arm) ||
            arm.state != harken::ArmState::PendingApply)
            return false;
    }
    return true;
}
#endif

bool PreparePrivateInitialVcPageBatch(harken::Engine& engine,
    harken::EngineActionPlayScratch& scratch, harken::ReserveRefusal* refusal) noexcept {
    auto& held = scratch.privateInitialVcPageCohort;
    if (held.backing != harken::EngineActionPlayScratch::PrivateInitialVcPageCohort::Backing::Page) return true;
    if (refusal == nullptr || scratch.row == nullptr || scratch.queueTransactions.Valid() ||
        held.pageBatchSelected || held.sequence == 0) return false;
    auto& row = *scratch.row;
    held.pageBatchSelected = true;
    const auto* sourceRoot = ScheduleSourceNativeForestOwner(engine, scratch);
    const auto executionOrdinal = sourceRoot != nullptr ? sourceRoot->continuationOrder.executionOrdinal
        : row.Invocation().actionFiring != 0 ? row.Invocation().actionExecutionOrdinal : 0u;
    if (executionOrdinal == UINT32_MAX) return false;
    held.pageBatchWorld = row.Invocation().worldGeneration;
    held.pageBatchTransport = engine.timelinePool.Epoch();
    std::array<harken::ScheduledEventInput, 5> events{};
    std::array<harken::TransactionRequest, 5> requests{};
    for (std::uint32_t index = 0; index < 3; ++index) {
        const auto decision = index == 0 ? held.coordinator : held.descriptors[index - 1u].decision;
        const auto* program = engine.decisions.PrepareFrontierControlProgram(decision, scratch.storage.generation);
        if (program == nullptr) return false;
        events[index].executeFrame = held.frame;
        events[index].logicCommitSequence = held.sequence;
        events[index].executionOrdinal = executionOrdinal;
        events[index].subeventPhase = 20;
        requests[index].program = {program->generation, program};
        requests[index].ownerInstanceHandle = row.ownerInstance;
        requests[index].ownerInstanceScheduleEpoch = row.ownerEpoch;
    }
    for (std::uint32_t side = 0; side < 2; ++side) {
        const harken::ProgramView* program = nullptr;
        for (std::uint32_t leaf = 0; leaf < row.scheduleLeafCount; ++leaf) {
            std::size_t logical = 0, physical = 0;
            if (!ResolveImmediateInitialMemberSlots(engine, row, leaf, &logical, &physical)) return false;
            const auto* candidate = ResolveInitialMemberProgram(engine, logical);
            if (candidate == nullptr) return false;
            const auto arm = candidate->armToken;
            const auto original = held.members[side];
            if (arm.slot == original.slot && arm.generation == original.generation &&
                arm.renderSlot == original.renderSlot && arm.renderGeneration == original.renderGeneration) {
                if (program != nullptr) return false;
                program = candidate;
            }
        }
        if (program == nullptr || program->eventCount != 1 || program->events == nullptr ||
            program->runtimeProgram.program == nullptr) return false;
        const auto index = side + 3u;
        const auto& original = program->events[0];
        auto& event = events[index];
        event.executeFrame = harken::AnchoredFrame(program->entryAnchorFrame, original.frameOffsetFromEntry);
        event.logicCommitSequence = held.sequence;
        event.executionOrdinal = original.executionOrdinal;
        event.eventIndex = original.eventIndex;
        event.transactionOrdinal = original.transactionOrdinal;
        event.subeventPhase = original.subeventPhase;
        event.payload = original.payload;
        event.authoredFadeOutCandidate = original.authoredFadeOutCandidate;
        event.armToken = program->armToken;
        requests[index].program = program->runtimeProgram;
        requests[index].armToken = program->armToken;
        requests[index].ownerInstanceHandle = program->ownerInstance;
        requests[index].ownerInstanceScheduleEpoch = program->ownerInstanceScheduleEpoch;
    }
    for (std::size_t index = 0; index < requests.size(); ++index) {
        auto& request = requests[index];
        request.transactionId = held.sequence;
        request.transportEpoch = held.pageBatchTransport;
        request.events = &events[index];
        request.eventCount = 1;
    }
    harken::FrontierOwnerIdentity actualOwner{};
    if (!CapturePrivateInitialVcPreparedOwner(engine, scratch, &actualOwner)) return false;
    const std::array<std::size_t, 5> placement{2, 0, 1, 0, 1};
    for (std::size_t index = 0; index < placement.size(); ++index) {
        auto& binding = held.pageBatchPlannedBindings[index];
        binding = {};
        binding.kind = harken::FrontierOperationKind::Entry;
        binding.entry = {held.coordinator, held.attemptGeneration, actualOwner};
        binding.owner = actualOwner;
        binding.group = held.pageProspectiveIdentities[placement[index]];
        binding.transport = held.pageBatchTransport;
        binding.world = held.pageBatchWorld;
        binding.operationEventCount = 1;
        binding.entryEventOrdinal = static_cast<std::uint32_t>(index);
    }
    *refusal = engine.timelinePool.PrepareTransactionBatch(requests.data(), requests.size(),
        engine.timelinePool.PublishCutoffFrame(), &scratch.queueTransactions, &held.pageTransferScope);
    if (*refusal != harken::ReserveRefusal::None ||
        !engine.timelinePool.FreezePreparedTransactionBatch(scratch.queueTransactions, held.sequence)) return false;
    for (std::uint32_t index = 0; index < held.pageBatchOriginalEvents.size(); ++index)
        if (!engine.timelinePool.CapturePreparedTransactionEvent(scratch.queueTransactions, index, 0,
                &held.pageBatchOriginalEvents[index])) return false;
    if (engine.privateInitialVcPageBatchHookForTest != nullptr)
        engine.privateInitialVcPageBatchHookForTest(engine, scratch, 0,
            engine.privateInitialVcPageBatchContextForTest);
    return engine.timelinePool.MatchesFrozenPreparedTransactionEvents(scratch.queueTransactions,
        held.sequence, held.pageBatchTransport, held.pageBatchOriginalEvents.data(),
        held.pageBatchOriginalEvents.size());
}

bool FreezePrivateImmediateVcProducerChain(ImmediateActionPlan& plan) noexcept {
    auto& engine = *plan.engine;
    std::uint32_t registered = 0;
    std::uint32_t first = UINT32_MAX;
    for (std::uint32_t index = 0; index < plan.preparedPlayCount; ++index) {
        const auto* scratch = FindImmediateActionPlay(plan, index);
        if (scratch == nullptr) return false;
        if (scratch->privateInitialVcPageCohort.laneEntryOrdinal != UINT32_MAX) {
            if (registered == 0) first = index;
            ++registered;
        }
    }
    if (registered == 0) return true;
    auto* attempt = plan.reservedCohortAttempt;
    const bool acceptedOriginals = FindImmediateActionPlay(plan, first)->privateInitialVcPageCohort.laneAcceptedOriginals;
    const auto expected = plan.relativeVariableRoots != 0 ? plan.relativeVariableRoots : plan.playCount;
    if (attempt == nullptr || !attempt->active || attempt->root != plan.rootHandle ||
        !attempt->lane.Valid() || registered != expected ||
        plan.playCount != plan.preparedPlayCount || attempt->privateVcProducerCount != 0 ||
        attempt->privateVcProducerHead.slot != UINT32_MAX ||
        attempt->privateVcProducerHead.generation != 0 ||
        (!acceptedOriginals && (static_cast<std::uint64_t>(registered) * 3u != attempt->originalLaneDemand.groups ||
         static_cast<std::uint64_t>(registered) * 3u + attempt->originalLaneDemand.members !=
            attempt->originalLaneDemand.events))) return false;
    std::uint32_t firstMember = 0;
    std::uint64_t ownedGroups = 0;
    std::uint32_t ordinal = 0;
    for (std::uint32_t index = 0; index < plan.preparedPlayCount; ++index) {
        const auto* scratch = FindImmediateActionPlay(plan, index);
        if (scratch->privateInitialVcPageCohort.laneEntryOrdinal == UINT32_MAX) continue;
        const auto token = engine.actionPlayAttemptTokens[index];
        const auto next = index + 1u < plan.preparedPlayCount ? engine.actionPlayAttemptTokens[index + 1u]
            : harken::EngineFrontierAttemptToken{};
        if (scratch != FindFrontierAttempt(engine, token) ||
            (acceptedOriginals ? !scratch->variableControlCommitted : !scratch->prepared) || scratch->row == nullptr ||
            scratch->storage.rollbackSuccessor.slot != next.slot ||
            scratch->storage.rollbackSuccessor.generation != next.generation ||
            !ValidatePrivateInitialVcLaneTransfer(engine, *scratch)) return false;
        const auto& held = scratch->privateInitialVcPageCohort;
        if (held.laneAcceptedOriginals != acceptedOriginals ||
            (acceptedOriginals && (held.laneOwnedGroupCount < 2u ||
             held.laneOwnedGroupCount > scratch->storage.privateInitialVcLaneGroups.size()))) return false;
        ownedGroups += held.laneOwnedGroupCount;
        const auto& row = *scratch->row;
        harken::FrontierOwnerIdentity actual{};
        if (!CapturePrivateInitialVcPreparedOwner(engine, *scratch, &actual) ||
            !(actual == held.laneEntry.owner) || held.laneEntryOrdinal != ordinal ||
            held.laneFirstMemberOrdinal != firstMember || held.cohortRoot != attempt->root ||
            held.laneMemberCount == 0 || held.laneMemberCount > held.laneMemberManifests.size() ||
            held.laneMemberCount > attempt->originalLaneDemand.members - firstMember ||
            held.originalLane.slot != attempt->lane.slot ||
            held.originalLane.generation != attempt->lane.generation ||
            !row.partition.Valid() || !row.InvocationValid() ||
            row.Invocation().actionFiring != attempt->root || row.invocationGeneration == 0 ||
            held.rootProducerGeneration != 0 || held.rootProducerNext.slot != UINT32_MAX ||
            held.rootProducerNext.generation != 0 || held.rootProducerPartition.Valid() ||
            held.rootProducerInvocationGeneration != 0) return false;
        firstMember += held.laneMemberCount;
        ++ordinal;
    }
    if (ordinal != registered || firstMember != attempt->originalLaneDemand.members ||
        (acceptedOriginals && ownedGroups != attempt->originalLaneDemand.groups)) return false;
    // The rollback chain covers every step. The publication chain only
    // visits owners with variable-control groups, in authored order.
    harken::EngineFrontierAttemptToken head{};
    for (std::uint32_t index = plan.preparedPlayCount; index-- > 0;) {
        auto& scratch = *FindImmediateActionPlay(plan, index);
        auto& held = scratch.privateInitialVcPageCohort;
        if (held.laneEntryOrdinal == UINT32_MAX) continue;
        held.rootProducerNext = head;
        held.rootProducerGeneration = attempt->generation;
        held.rootProducerPartition = scratch.row->partition;
        held.rootProducerInvocationGeneration = scratch.row->invocationGeneration;
        head = engine.actionPlayAttemptTokens[index];
    }
    attempt->privateVcProducerHead = head;
    attempt->privateVcProducerCount = registered;
    if (MatchesPrivateImmediateVcProducerChain(engine, *attempt, false)) {
        bool captured = true;
        if (acceptedOriginals) {
            for (std::uint32_t index = 0; index < plan.preparedPlayCount && captured; ++index) {
                auto& scratch = *FindImmediateActionPlay(plan, index);
                if (scratch.privateInitialVcPageCohort.laneEntryOrdinal != UINT32_MAX)
                    captured = CapturePendingPrivateVcArmPreparations(engine, scratch, *attempt);
            }
        }
        if (captured) return true;
    }
    for (std::uint32_t index = 0; index < plan.preparedPlayCount; ++index) {
        auto& held = FindImmediateActionPlay(plan, index)->privateInitialVcPageCohort;
        if (held.laneEntryOrdinal == UINT32_MAX) continue;
        held.rootProducerNext = {};
        held.rootProducerGeneration = 0;
        held.rootProducerPartition = {};
        held.rootProducerInvocationGeneration = 0;
    }
    ClearPrivateImmediateVcProducerChain(*attempt);
    return false;
}

bool PreparePrivateInitialVcPageCohorts(ImmediateActionPlan& plan) noexcept {
    if (plan.engine == nullptr || plan.playCount == 0 || plan.stopCount != 0 ||
        plan.deferredCount != 0 || plan.materializingDeferred ||
        plan.selectionResetCount != 0 || plan.queueResetCount != 0 ||
        plan.queueReplacementCount != 0) return true;
    auto& engine = *plan.engine;
    bool acceptedOriginals = false;
    const auto prepareLaneStorage = [&]() noexcept {
        for (std::uint32_t index = 0; index < plan.playCount; ++index) {
            auto& scratch = *FindImmediateActionPlay(plan, index);
            if (scratch.row->pendingImmediateEntry && !engine.PreparePrivateInitialVcLaneStorage(scratch)) {
                plan.result = VN_BACKPRESSURE;
                return false;
            }
        }
        return true;
    };
    if (plan.multiVariableControlImmediateLane) {
        for (std::uint32_t index = 0; index < plan.playCount; ++index) {
            const auto* scratch = FindImmediateActionPlay(plan, index);
            if (scratch != nullptr && scratch->row != nullptr && plan.relativeVariableRoots != 0 &&
                !scratch->row->pendingImmediateEntry) continue;
            if (scratch == nullptr || !scratch->prepared || !scratch->variableControl ||
                scratch->row == nullptr || !scratch->row->pendingImmediateEntry ||
                !scratch->row->variableControlIndependentFrontier) return false;
            acceptedOriginals |= scratch->row->variableControlInitialDiscreteMemberCount == 0 ||
                scratch->row->variableControlInitialContinuousMemberCount == 0 ||
                scratch->variableControlNestedVariableControlCount != 0 ||
                scratch->frontierQueueCount != 0 || scratch->queueFutureAttemptCount != 0;
        }
    }
    if (acceptedOriginals) {
        const auto* attempt = plan.reservedCohortAttempt;
        if (attempt == nullptr || !attempt->active || !attempt->lane.Valid() ||
            attempt->root != plan.rootHandle || plan.preparedPlayCount != plan.playCount) return false;
        if (!prepareLaneStorage()) return false;
        for (std::uint32_t index = 0; index < plan.playCount; ++index) {
            auto& scratch = *FindImmediateActionPlay(plan, index);
            if (plan.relativeVariableRoots != 0 && !scratch.row->pendingImmediateEntry) continue;
            auto& held = scratch.privateInitialVcPageCohort;
            if (held.sequence != 0 || held.laneMembersDeclared || held.laneTransferRequired ||
                held.laneMemberCount != 0 || held.laneOwnedGroupCount != 0 ||
                held.laneEntryOrdinal != UINT32_MAX || held.laneAcceptedOriginals) return false;
            held.laneAcceptedOriginals = true;
            held.cohortRoot = attempt->root;
            held.attemptGeneration = scratch.storage.generation;
            held.originalLane = attempt->lane;
            held.originalLaneDemand = attempt->originalLaneDemand;
        }
        return true;
    }
    // Lane registration retains every physical member of deterministic sides.
    for (std::uint32_t index = 0; index < plan.playCount; ++index) {
        const auto* scratch = FindImmediateActionPlay(plan, index);
        if (scratch == nullptr || !scratch->prepared || !scratch->variableControl ||
            scratch->row == nullptr ||
            scratch->row->queueMode || !scratch->row->variableControlIndependentFrontier ||
            scratch->variableControlNested || scratch->variableControlNestedVariableControlCount != 0 ||
            (scratch->variableControlContainerRowCount != 0 &&
                (!plan.multiVariableControlPendingSelection ||
                 scratch->storage.initialSelection.preparation.mode != harken::EngineSelectionPreparationMode::PendingInitial ||
                 scratch->variableControlNestedFrontierCount != scratch->variableControlContainerRowCount ||
                 scratch->variableControlNestedFrontierCount > scratch->variableControlNestedModes.size() ||
                 !std::all_of(scratch->variableControlNestedModes.begin(),
                     scratch->variableControlNestedModes.begin() + scratch->variableControlNestedFrontierCount,
                     [](std::uint8_t mode) noexcept {
                         return mode == static_cast<std::uint8_t>(harken::ContainerModeV1::Random) ||
                             mode == static_cast<std::uint8_t>(harken::ContainerModeV1::Sequence);
                     }))) ||
            scratch->row->variableControlInitialDiscreteMemberCount == 0 ||
            scratch->row->variableControlInitialContinuousMemberCount == 0 ||
            scratch->row->scheduleLeafCount > harken::kMaxKnownScheduleLeaves ||
            (!scratch->row->pendingImmediateEntry &&
                (scratch->row->variableControlInitialDiscreteMemberCount != 1 ||
                 scratch->row->variableControlInitialContinuousMemberCount != 1)) ||
            scratch->frontierQueueCount != 0 || scratch->queueFutureAttemptCount != 0)
            return true;
    }
    if (engine.logicCommits.Exhausted() || engine.logicCommits.Current() == UINT64_MAX) {
        plan.result = VN_RUNTIME_RECREATE_REQUIRED;
        return false;
    }
    if (!prepareLaneStorage()) return false;
    const auto sequence = engine.logicCommits.Current() + 1u;
    const auto refuse = [&](harken::ScheduleGroupReserveStatus status) noexcept {
        plan.result = status == harken::ScheduleGroupReserveStatus::PageGroupCapacity
            ? VN_BACKPRESSURE : VN_RUNTIME_RECREATE_REQUIRED;
        if (plan.result == VN_RUNTIME_RECREATE_REQUIRED)
            engine.RequireRecreation(status == harken::ScheduleGroupReserveStatus::MemberCapacity ? VN_RUNTIME_FAULT_CAPACITY : VN_RUNTIME_FAULT_INTERNAL_STATE);
        return false;
    };
    for (std::uint32_t index = 0; index < plan.playCount; ++index) {
        auto& scratch = *FindImmediateActionPlay(plan, index);
        auto& row = *scratch.row;
        auto& held = scratch.privateInitialVcPageCohort;
        if (held.sequence != 0 || scratch.frontierCoordinator.Valid() ||
            scratch.frontierPreparedPrimary.Valid() || scratch.frontierPrimary.Valid()) {
            plan.result = VN_RUNTIME_RECREATE_REQUIRED;
            engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
            return false;
        }
        held.backing = row.pendingImmediateEntry
            ? harken::EngineActionPlayScratch::PrivateInitialVcPageCohort::Backing::ImmediateLane
            : harken::EngineActionPlayScratch::PrivateInitialVcPageCohort::Backing::Page;
        held.cohortRoot = row.Invocation().actionFiring;
        held.sequence = sequence;
        held.frame = row.startFrame;
        held.attemptGeneration = scratch.storage.generation;
        held.pageTransferRequired = held.backing ==
            harken::EngineActionPlayScratch::PrivateInitialVcPageCohort::Backing::Page;
        if (held.pageTransferRequired)
            held.pageTransferScope = {held.cohortRoot, held.sequence,
                row.Invocation().worldGeneration, held.attemptGeneration};
        for (std::size_t side = 0; side < held.sides.size(); ++side) {
            auto& descriptor = held.descriptors[side];
            descriptor = {};
            descriptor.executeFrame = row.startFrame;
            descriptor.decision = side == 0 ? row.variableControlDiscreteDecision
                                             : row.variableControlContinuousDecision;
            descriptor.members = side == 0 ? row.variableControlInitialArms.Discrete().data()
                : row.variableControlInitialArms.Continuous().data();
            descriptor.memberCount = static_cast<std::uint16_t>(side == 0
                ? row.variableControlInitialDiscreteMemberCount
                : row.variableControlInitialContinuousMemberCount);
            if (!descriptor.decision.Valid()) continue;
            held.members[side] = descriptor.members[0];
            if (row.pendingImmediateEntry) {
                if (!engine.ReserveOriginalQueueLaneGroup(held.cohortRoot,
                        held.frame, descriptor, engine.timelineArms, &held.laneSides[side],
                        &held.laneOriginals[side])) {
                    plan.result = VN_BACKPRESSURE;
                    return false;
                }
            } else {
                const auto status = engine.timelinePool.PrepareScheduleGroupSlice(
                    descriptor, engine.timelineArms, &held.sides[side], &held.pageTransferScope);
                if (status != harken::ScheduleGroupReserveStatus::Committed) return refuse(status);
                if (!held.sides[side].CaptureProspectiveIdentity(&held.pageProspectiveIdentities[side]))
                    return refuse(harken::ScheduleGroupReserveStatus::Invalid);
            }
        }
        scratch.continuationTransportEpoch = engine.timelinePool.Epoch();
        auto& request = held.coordinatorRequest;
        request = {};
        request.ticket.sequence = sequence;
        request.world = row.Invocation().worldGeneration;
        request.transport = scratch.continuationTransportEpoch;
        request.expectedContinuationGeneration = scratch.storage.generation;
        request.sliceCount = 1;
        if (!engine.decisions.Reserve(request, &scratch.frontierCoordinator) ||
            !engine.armGroups.Reserve(scratch.frontierCoordinator, nullptr, 0,
                &scratch.frontierCoordinatorGroup)) {
            plan.result = VN_BACKPRESSURE;
            return false;
        }
        held.coordinator = scratch.frontierCoordinator;
        held.coordinatorGroup = scratch.frontierCoordinatorGroup;
        harken::ScheduleGroupSliceInput primary{};
        primary.executeFrame = row.startFrame;
        primary.decision = scratch.frontierCoordinator;
        if (row.pendingImmediateEntry) {
            if (!engine.ReserveOriginalQueueLaneGroup(held.cohortRoot,
                    held.frame, primary, engine.timelineArms, &held.lanePrimary,
                    &held.laneOriginals[2])) {
                plan.result = VN_BACKPRESSURE;
                return false;
            }
        } else {
            const auto status = engine.timelinePool.PrepareScheduleGroupSlice(
                primary, engine.timelineArms, &scratch.frontierPreparedPrimary, &held.pageTransferScope);
            if (status != harken::ScheduleGroupReserveStatus::Committed) return refuse(status);
            if (!scratch.frontierPreparedPrimary.CaptureProspectiveIdentity(&held.pageProspectiveIdentities[2]))
                return refuse(harken::ScheduleGroupReserveStatus::Invalid);
        }
        harken::ReserveRefusal batchRefusal = harken::ReserveRefusal::None;
        if (!PreparePrivateInitialVcPageBatch(engine, scratch, &batchRefusal)) {
            plan.result = harken::IsTransientReserveRefusal(batchRefusal)
                ? VN_BACKPRESSURE : VN_RUNTIME_RECREATE_REQUIRED;
            if (plan.result == VN_RUNTIME_RECREATE_REQUIRED) engine.RequireRecreation(RuntimeFaultForReserveRefusal(batchRefusal));
            return false;
        }
    }
    // Declare the complete original cohort before proving any member span.
    for (std::uint32_t index = 0; index < plan.playCount; ++index) {
        auto* scratch = FindImmediateActionPlay(plan, index);
        if (scratch == nullptr || !DeclarePrivateInitialVcLaneMembers(engine, *scratch)) {
            plan.result = VN_RUNTIME_RECREATE_REQUIRED;
            engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
            return false;
        }
    }
    // Register the real owner contexts while the complete backing is private.
    // This removes issued registration; fallible consume still needs its own Seal.
    for (std::uint32_t index = 0; index < plan.playCount; ++index) {
        auto* scratch = FindImmediateActionPlay(plan, index);
        // Owner registration validates immediately; acquire Page rights first.
        if (scratch == nullptr || scratch->privateInitialVcPageCohort.sequence != sequence ||
            !ProvePrivateInitialVcPageTransfer(engine, *scratch) ||
            !ProvePrivateInitialVcPageBatchTransfer(engine, *scratch) ||
            !PrepareInitialVariableControlOwners(engine, scratch)) {
            plan.result = VN_RUNTIME_RECREATE_REQUIRED;
            engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
            return false;
        }
        if (!ProveInitialVariableControlVoiceCommits(engine, *scratch) ||
            !ProveInitialVariableControlDecisionCommits(engine, *scratch, sequence) ||
            !ProveInitialVariableControlInstanceCommit(engine, *scratch) ||
            !ProveInitialVariableControlContainerCommits(engine, *scratch) ||
            !ProveInitialVariableControlPlayableInstanceCommits(engine, *scratch) ||
            !ProveInitialVariableControlServicePartitionCommit(engine, *scratch) ||
            !ProvePrivateInitialVcLaneTransfer(engine, *scratch) ||
            !scratch->playableTreeExecutor.Validate()) {
            plan.result = VN_RUNTIME_RECREATE_REQUIRED;
            engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
            return false;
        }
    }
    if (!FreezePrivateImmediateVcProducerChain(plan)) {
        plan.result = VN_RUNTIME_RECREATE_REQUIRED;
        engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
        return false;
    }
    return true;
}

bool DeclareAcceptedPrivateInitialVcCohort(ImmediateActionPlan& plan,
    harken::LogicCommitSequence sequence) noexcept {
    auto& engine = *plan.engine;
    const harken::EngineActionPlayScratch* head = nullptr;
    for (std::uint32_t index = 0; index < plan.preparedPlayCount && head == nullptr; ++index) {
        const auto* candidate = FindImmediateActionPlay(plan, index);
        if (candidate != nullptr && candidate->privateInitialVcPageCohort.laneAcceptedOriginals) head = candidate;
    }
    if (head == nullptr) return true;
    const auto observe = [&](const harken::EngineActionPlayScratch& producer, std::uint32_t stage) noexcept {
        if (engine.privateInitialVcLaneTransferHookForTest != nullptr)
            engine.privateInitialVcLaneTransferHookForTest(engine,
                const_cast<harken::EngineActionPlayScratch&>(producer), stage,
                engine.privateInitialVcLaneTransferContextForTest);
    };
    observe(*head, 80);
    auto* attempt = plan.reservedCohortAttempt;
    if (attempt == nullptr || !attempt->active || !attempt->lane.Valid() ||
        attempt->root != plan.rootHandle || attempt->privateVcProducerCount != 0 ||
        attempt->entryEventCount != 0 || plan.preparedPlayCount != plan.playCount) return false;
    std::size_t queueMembers = 0, queuePrograms = 0, queueEvents = 0;
    std::size_t queueLeaves = 0, queueGroups = 0, queueHolders = 0;
    if (!CollectInitialQueueTimingMembers(engine, *attempt, attempt->initialEntryFrame,
            &queueMembers, &queuePrograms, &queueEvents, &queueLeaves, &queueGroups, &queueHolders)) return false;
    observe(*head, 81);
    std::uint32_t eventCount = 0;
    std::uint64_t memberCount = 0, groupCount = 0;
    for (std::uint32_t index = 0; index < plan.preparedPlayCount; ++index) {
        auto* producer = FindImmediateActionPlay(plan, index);
        if (producer != nullptr && producer->row != nullptr && plan.relativeVariableRoots != 0 &&
            !producer->row->pendingImmediateEntry) continue;
        if (producer == nullptr || producer->row == nullptr || !producer->variableControlCommitted ||
            producer->storage.phase != harken::EngineFrontierAttemptPhase::PrivateCommitted) return false;
        auto& held = producer->privateInitialVcPageCohort;
        auto& row = *producer->row;
        harken::FrontierOwnerIdentity owner{};
        if (!held.laneAcceptedOriginals || held.laneMembersDeclared || held.laneMemberCount != 0 ||
            held.laneOwnedGroupCount != 0 || held.laneEntryOrdinal != UINT32_MAX ||
            held.cohortRoot != attempt->root || held.attemptGeneration != producer->storage.generation ||
            held.originalLane.slot != attempt->lane.slot || held.originalLane.generation != attempt->lane.generation ||
            row.ticket != sequence || !row.pendingImmediateEntry || !row.InvocationValid() ||
            row.Invocation().actionFiring != attempt->root ||
            !CapturePrivateInitialVcPreparedOwner(engine, *producer, &owner) ||
            owner != producer->frontierDescriptor.entry.owner) return false;
        observe(*producer, 82);
        held.backing = harken::EngineActionPlayScratch::PrivateInitialVcPageCohort::Backing::ImmediateLane;
        held.frame = attempt->initialEntryFrame;
        held.coordinator = producer->frontierCoordinator;
        held.coordinatorGroup = producer->frontierCoordinatorGroup;
        held.coordinatorRequest = {};
        held.coordinatorRequest.ticket.sequence = sequence;
        held.coordinatorRequest.world = row.Invocation().worldGeneration;
        held.coordinatorRequest.transport = producer->continuationTransportEpoch;
        held.coordinatorRequest.expectedContinuationGeneration = producer->storage.generation;
        held.coordinatorRequest.sliceCount = 1;
        held.laneEntry = producer->frontierDescriptor.entry;
        if (!engine.decisions.MatchesOpenReservation(held.coordinator, held.coordinatorRequest) ||
            !AppendPendingVariableControlLaneEvents(engine, row, *producer, *attempt,
                attempt->initialEntryFrame, queueMembers, queuePrograms, queueEvents, queueGroups, eventCount) ||
            held.laneMemberCount == 0 || held.laneFirstMemberOrdinal != memberCount) return false;
        observe(*producer, 83);
        held.laneMembersDeclared = true;
        memberCount += held.laneMemberCount;
        groupCount += held.laneOwnedGroupCount;
    }
    if (eventCount != attempt->originalLaneDemand.events || memberCount != attempt->originalLaneDemand.members ||
        groupCount != attempt->originalLaneDemand.groups) return false;
    observe(*head, 84);
    // Every producer's original groups and members are present before the first association.
    std::uint32_t entryOrdinal = 0;
    for (std::uint32_t index = 0; index < plan.preparedPlayCount; ++index) {
        auto& producer = *FindImmediateActionPlay(plan, index);
        auto& held = producer.privateInitialVcPageCohort;
        if (!held.laneAcceptedOriginals) continue;
        harken::ImmediateLaneAcceptedPrivateEntryScope scope{};
        scope.entry = held.laneEntry;
        scope.coordinatorRequest = held.coordinatorRequest;
        scope.provisionalFrame = held.frame;
        scope.firstMember = held.laneFirstMemberOrdinal;
        scope.memberCount = held.laneMemberCount;
        scope.members = held.laneMemberManifests.data();
        scope.outerGroups = {producer.row->InitialLaneDiscreteGroup(), producer.row->InitialLaneContinuousGroup(),
            producer.frontierDescriptor.primary};
        if (scope.outerGroups[0].Exact() != producer.row->variableControlDiscreteDecision.Valid() ||
            scope.outerGroups[1].Exact() != producer.row->variableControlContinuousDecision.Valid()) return false;
        scope.groups = producer.storage.privateInitialVcLaneGroups.data();
        scope.groupCount = held.laneOwnedGroupCount;
        if (!engine.immediateActionLane.DeclareAcceptedPrivateVariableControlEntry(attempt->lane,
                attempt->root, attempt->originalLaneDemand, scope, engine.timelinePool,
                engine.timelineArms, engine.decisions, &held.laneEntryOrdinal) || held.laneEntryOrdinal != entryOrdinal) return false;
        ++entryOrdinal;
        observe(producer, 85);
    }
    if (!engine.immediateActionLane.Prepare(attempt->lane,
            engine.pendingImmediateLaneEventsScratch.data(), eventCount)) return false;
    attempt->entryEventCount = eventCount;
    observe(*head, 86);
    return FreezePrivateImmediateVcProducerChain(plan);
}

bool PrepareOriginalSingleNonVariableOwners(harken::Engine& engine,
    harken::EngineActionPlayScratch& scratch, harken::LogicCommitSequence sequence) noexcept {
    if (scratch.variableControl || scratch.row == nullptr) return false;
    if (scratch.frontierOwnerLedgerComplete) return true;
    auto& row = *scratch.row;
    bool ok = true;
    ok = RegisterInitialSelectionOwners(engine, scratch) && ok;
    if (scratch.queueDecision.Valid()) {
        scratch.queueDecisionOwnerContext = {
            &engine.decisions, &scratch.queueDecision,
            &row.QueueFiling().queueDecision, &row.QueuePayload().queueTicket, false};
        ok = RegisterFrontierPreparedOwner(scratch,
                 &scratch.queueDecisionOwnerContext,
                 ValidatePreparedDecisionOwner,
                 CommitPreparedDecisionOwner,
                 CancelPreparedDecisionOwner) &&
             ok;
    }
    if (scratch.queueSuccessorDecision.Valid()) {
        scratch.queueSuccessorDecisionOwnerContext = {
            &engine.decisions, &scratch.queueSuccessorDecision,
            &row.queueSuccessorDecision, &row.QueuePayload().queueSuccessorTicket, false};
        ok = RegisterFrontierPreparedOwner(scratch,
                 &scratch.queueSuccessorDecisionOwnerContext,
                 ValidatePreparedDecisionOwner,
                 CommitPreparedDecisionOwner,
                 CancelPreparedDecisionOwner) &&
             ok;
    }
    if (scratch.queueCurrentOccurrencePrepared) {
        scratch.queueCurrentOccurrenceOwnerContext = {
            &engine.timelineOccurrences, &scratch.queueCurrentOccurrence,
            &scratch.queueCurrentOccurrencePrepared};
        ok = RegisterFrontierPreparedOwner(scratch,
                 &scratch.queueCurrentOccurrenceOwnerContext,
                 ValidatePreparedOccurrenceOwner,
                 CommitPreparedOccurrenceOwner,
                 CancelPreparedOccurrenceOwner) &&
             ok;
    }
    for (std::uint32_t leafIndex = 0;
         leafIndex < scratch.queueCurrentLeafOccurrenceCount;
         ++leafIndex) {
        scratch.queueCurrentLeafOccurrenceOwnerContexts[leafIndex] = {
            &engine.timelineOccurrences,
            &scratch.queueCurrentLeafOccurrences[leafIndex],
            &scratch.queueCurrentLeafOccurrencesPrepared[leafIndex]};
        ok = RegisterFrontierPreparedOwner(scratch,
                 &scratch.queueCurrentLeafOccurrenceOwnerContexts[leafIndex],
                 ValidatePreparedOccurrenceOwner,
                 CommitPreparedOccurrenceOwner,
                 CancelPreparedOccurrenceOwner) &&
             ok;
    }
    if (scratch.queueSuccessorOccurrencePrepared) {
        scratch.queueSuccessorOccurrenceOwnerContext = {
            &engine.timelineOccurrences, &scratch.queueSuccessorOccurrence,
            &scratch.queueSuccessorOccurrencePrepared};
        ok = RegisterFrontierPreparedOwner(scratch,
                 &scratch.queueSuccessorOccurrenceOwnerContext,
                 ValidatePreparedOccurrenceOwner,
                 CommitPreparedOccurrenceOwner,
                 CancelPreparedOccurrenceOwner) &&
             ok;
    }
    for (std::uint32_t leafIndex = 0;
         leafIndex < scratch.queueSuccessorLeafOccurrenceCount;
         ++leafIndex) {
        scratch.queueSuccessorLeafOccurrenceOwnerContexts[leafIndex] = {
            &engine.timelineOccurrences,
            &scratch.queueSuccessorLeafOccurrences[leafIndex],
            &scratch.queueSuccessorLeafOccurrencesPrepared[leafIndex]};
        ok = RegisterFrontierPreparedOwner(scratch,
                 &scratch.queueSuccessorLeafOccurrenceOwnerContexts[leafIndex],
                 ValidatePreparedOccurrenceOwner,
                 CommitPreparedOccurrenceOwner,
                 CancelPreparedOccurrenceOwner) &&
             ok;
    }
    if (scratch.queueCurrentCompositeOwnerPrepared) {
        scratch.queueCurrentCompositeOwnerContext = {
            &engine.compositeCompletionOwners,
            &scratch.queueCurrentCompositeOwner,
            &engine.timelineOccurrences,
            &scratch.queueCurrentCompositeOwnerPrepared,
            false};
        ok = RegisterFrontierPreparedOwner(scratch,
                 &scratch.queueCurrentCompositeOwnerContext,
                 ValidatePreparedCompositeOwner,
                 CommitPreparedCompositeOwner,
                 CancelPreparedCompositeOwner) &&
             ok;
    }
    if (scratch.queueSuccessorCompositeOwnerPrepared) {
        scratch.queueSuccessorCompositeOwnerContext = {
            &engine.compositeCompletionOwners,
            &scratch.queueSuccessorCompositeOwner,
            &engine.timelineOccurrences,
            &scratch.queueSuccessorCompositeOwnerPrepared,
            false};
        ok = RegisterFrontierPreparedOwner(scratch,
                 &scratch.queueSuccessorCompositeOwnerContext,
                 ValidatePreparedCompositeOwner,
                 CommitPreparedCompositeOwner,
                 CancelPreparedCompositeOwner) &&
             ok;
    }
    ok = RegisterCurrentFrontierVoiceOwners(engine, scratch) && ok;
    for (std::uint32_t leafIndex = 0;
         leafIndex < scratch.queueSuccessorVoiceStartCount;
         ++leafIndex) {
        auto& context = scratch.queueSuccessorVoiceStarts.Owners()[leafIndex];
        context.engine = &engine;
        context.token = &scratch.queueSuccessorVoiceStarts[leafIndex];
        ok = RegisterFrontierPreparedOwner(scratch,
                 &context, ValidatePreparedTimelineVoiceOwner,
                 CommitPreparedTimelineVoiceOwner,
                 CancelPreparedTimelineVoiceOwner) &&
             ok;
    }
    if ((row.HasFeatureArrays() && row.QueueFiling().queueConditional.Valid()) ||
        scratch.queueConditional.Valid()) {
        harken::ProgramView& successorSchedule =
            row.QueueFiling().queueSuccessorProgramPlane == 0
                ? row.schedule : row.QueueFiling().queueSuccessorSchedule;
        ok = StampQueueSuccessorPrograms(row.QueueFiling(), scratch.queueSuccessorVoiceStartCount, sequence) && ok;
        successorSchedule.transactionId = sequence;
        row.QueueFiling().queueSourceSchedule.transactionId = sequence;
    }
    // Commit the conditional reservation before publishing its queue root;
    // QueueInstanceTable rejects root commit while the conditional is reserved.
    scratch.actionResourceOwnerContext = {&engine, &scratch, &row};
    ok = RegisterFrontierPreparedOwner(scratch,
             &scratch.actionResourceOwnerContext,
             ValidatePreparedActionResourceOwner,
             CommitPreparedActionResourceOwner,
             CancelPreparedActionResourceOwner) &&
         ok;
    if (scratch.queueInstance.Valid()) {
        scratch.queueInstanceOwnerContext = {
            &engine.queueInstances,
            &scratch.queueInstance,
            &scratch.queueInstanceCommitted,
            &engine.actionQueueInstanceOwnerCancelAttemptsForTest,
            false};
        scratch.queueInstanceOwnerContext.engine = &engine;
        scratch.queueInstanceOwnerContext.service = &row;
        scratch.authorityOwnerContext.service = nullptr;
        ok = RegisterFrontierPreparedOwner(scratch,
                 &scratch.queueInstanceOwnerContext,
                 ValidatePreparedQueueInstanceOwner,
                 CommitPreparedQueueInstanceOwner,
                 CancelPreparedQueueInstanceOwner) &&
             ok;
    }
    if (scratch.queueParentInstance.Valid()) {
        scratch.queueParentInstanceOwnerContext = {
            &engine.queueInstances,
            &scratch.queueParentInstance,
            &scratch.queueParentInstanceCommitted,
            &engine.actionQueueInstanceOwnerCancelAttemptsForTest,
            false};
        scratch.queueParentInstanceOwnerContext.engine = &engine;
        ok = RegisterFrontierPreparedOwner(scratch,
                 &scratch.queueParentInstanceOwnerContext,
                 ValidatePreparedQueueInstanceOwner,
                 CommitPreparedQueueInstanceOwner,
                 CancelPreparedQueueInstanceOwner) &&
             ok;
    }
    ok = scratch.playableTreeExecutor.AdoptPreparedOwnerToken(
             &engine, ValidatePreparedActionFinalOwnerFault,
             CommitPreparedActionFinalOwnerFault,
             CancelPreparedActionFinalOwnerFault) &&
         ok;
    ok = scratch.playableTreeExecutor.OwnerTokenCount() <= 3u && ok;
    scratch.frontierOwnerLedgerComplete = ok;
    return ok;
}

bool HasOriginalSingleCurrentVoiceProofs(harken::Engine& engine,
    const harken::EngineActionPlayScratch& scratch) noexcept {
    if (!scratch.frontierOwnerLedgerComplete || scratch.voiceStartCount == 0 ||
        scratch.frontierCurrentVoiceOwnerCount != scratch.voiceStartCount ||
        scratch.voiceStartCount > scratch.voiceStarts.Owners().size()) return false;
    for (std::uint32_t i = 0; i < scratch.voiceStartCount; ++i) {
        const auto& voice = scratch.voiceStarts[i];
        const auto& owner = scratch.voiceStarts.Owners()[i];
        const bool originalSingle = engine.HasOriginalQueueLedgerCommit(voice);
        if (owner.engine != &engine || owner.token != &voice || owner.committed ||
            !owner.preparedCommitProofsRequired || !voice.prepared ||
            !owner.armCommitProof.Valid() || owner.armCommitProof.Owner() != &engine.timelineArms ||
            !harken::Engine::SameOriginalSingleArm(owner.armCommitProof.OriginalPreparedToken(), voice.arm) ||
            !owner.voiceCommitProof.Valid() || owner.voiceCommitProof.Owner() != &engine.voices ||
            owner.voiceCommitProof.OriginalPreparedHandle() != voice.renderHandle ||
            !owner.EffectsProved() || (originalSingle && owner.ledgerCommitProof.Valid()) ||
            (!originalSingle && (!owner.ledgerCommitProof.Valid() ||
                !harken::IsCanonicalUnboundCompletionMutation(voice.ledgerPreparation.completionMutation)))) return false;
    }
    return true;
}

bool HasOriginalPreparedQueueFactory(const harken::EngineActionPlayScratch& scratch) noexcept {
    if (scratch.queueInstance.Valid()) return true;
    if (scratch.frontierQueueCount > scratch.storage.frontierQueues.size()) return false;
    for (std::uint32_t index = 0; index < scratch.frontierQueueCount; ++index)
        if (scratch.storage.frontierQueues[index].prepared.Valid()) return true;
    return false;
}

bool HasPreparedPendingVariableGroupVoiceProofs(harken::Engine& engine,
    const harken::EngineActionPlayScratch& scratch) noexcept {
    if (!scratch.frontierOwnerLedgerComplete || scratch.voiceStartCount == 0 ||
        scratch.frontierCurrentVoiceOwnerCount != scratch.voiceStartCount ||
        scratch.voiceStartCount > scratch.voiceStarts.Owners().size()) return false;
    for (std::uint32_t index = 0; index < scratch.voiceStartCount; ++index) {
        const auto& voice = scratch.voiceStarts[index];
        const auto& owner = scratch.voiceStarts.Owners()[index];
        const bool originalSingle = engine.HasOriginalQueueLedgerCommit(voice);
        if (owner.engine != &engine || owner.token != &voice || owner.committed ||
            !owner.preparedCommitProofsRequired || !voice.prepared ||
            !owner.armCommitProof.Valid() || owner.armCommitProof.Owner() != &engine.timelineArms ||
            !harken::Engine::SameOriginalSingleArm(owner.armCommitProof.OriginalPreparedToken(), voice.arm) ||
            !owner.voiceCommitProof.Valid() || owner.voiceCommitProof.Owner() != &engine.voices ||
            owner.voiceCommitProof.OriginalPreparedHandle() != voice.renderHandle ||
            !owner.EffectsProved() || (originalSingle && owner.ledgerCommitProof.Valid()) ||
            (!originalSingle && !engine.ledger.MatchesPreparedPlayableCommit(
                owner.ledgerCommitProof, voice.ledgerPreparation))) return false;
    }
    return true;
}

bool PrepareInitialAttemptProducer(harken::Engine& engine,
    harken::EngineActionPlayScratch& attempt, harken::LogicCommitSequence sequence,
    harken::LogicCommitCoordinator::PreparedIssue* actualIssue,
    harken::EngineImmediateEntryAttempt* cohortAttempt) noexcept {
    auto* scratch = &attempt;
    if (scratch->row == nullptr || !scratch->prepared || sequence == 0 ||
        (actualIssue != nullptr && (!engine.logicCommits.IsOriginalPreparedIssueFor(*actualIssue) ||
            actualIssue->Sequence() != sequence))) return false;
    bool hasOriginalLedger = false;
    for (std::uint32_t i = 0; i < scratch->voiceStartCount; ++i)
        hasOriginalLedger = hasOriginalLedger || engine.HasOriginalQueueLedgerCommit(scratch->voiceStarts[i]);
    if (!hasOriginalLedger && !HasOriginalPreparedQueueFactory(*scratch)) return true;
    if (!scratch->frontierOwnerLedgerComplete &&
        !(scratch->variableControl ? PrepareInitialVariableControlOwners(engine, scratch)
            : PrepareOriginalSingleNonVariableOwners(engine, *scratch, sequence))) return false;
    if (!scratch->storage.ownerLedger.Validate(scratch->storage.generation)) return false;
    // A real empty Queue tree issues no Source or installation authority.
    // Nonempty trees retain the complete native voice/effect/ledger gates.
    if (scratch->voiceStartCount == 0) {
        if (scratch->frontierCurrentVoiceOwnerCount != 0) return false;
    } else if (hasOriginalLedger) {
        if (!HasOriginalSingleCurrentVoiceProofs(engine, *scratch) &&
            !ProveInitialVariableControlVoiceCommits(engine, *scratch)) return false;
    } else if (!ProvePreparedFrontierVoiceCommits(engine, *scratch)) return false;
    const auto* existingLinks =
        scratch->playableTreeExecutor.OriginalPreparedParentLinks(engine.playableInstances);
    if (existingLinks == nullptr) {
        // Queue Current issuance uses the complete native tree. The dedicated
        // two-side VC Page producer proves its own service and Decision inputs.
        if (scratch->variableControl && scratch->variableControlTreeTokensAdopted) {
            const auto& container = scratch->variableControlControllerRow;
            const auto& preparedRoot = scratch->storage.schedulePreparedRoot != nullptr
                ? *scratch->storage.schedulePreparedRoot : scratch->instance;
            const auto* externalRoot = (scratch->variableControlParentInstance == 0 || scratch->variableControlExternalRootOwned)
                ? &preparedRoot : nullptr;
            if (!preparedRoot.Valid() || container.InstanceOwner() != &engine.playableInstances ||
                container.Instance() != preparedRoot.Handle() ||
                container.ExpectedScheduleEpoch() != preparedRoot.ScheduleEpoch() ||
                !scratch->playableTreeExecutor.ProveContainerCommits(&engine.containerPlayback, &container) ||
                !scratch->playableTreeExecutor.ProveInstanceCommits(
                    externalRoot == nullptr ? nullptr : &engine.playableInstances, externalRoot) ||
                !scratch->playableTreeExecutor.ProveParentLinks(engine.playableInstances, externalRoot)) return false;
        } else {
            if (scratch->playableTreeExecutor.ContainerReservationCount() != 0) {
                const auto* originalContainer = scratch->playableTreeExecutor.PreparedContainerToken(0);
                if (originalContainer == nullptr || originalContainer->InstanceOwner() != &engine.playableInstances ||
                    !scratch->playableTreeExecutor.ProveContainerCommits(&engine.containerPlayback, originalContainer))
                    return false;
            }
            auto* root = scratch->storage.schedulePreparedRoot != nullptr
                ? scratch->storage.schedulePreparedRoot : &scratch->instance;
            if (!scratch->playableTreeExecutor.ProveInstanceCommits(&engine.playableInstances, root) ||
                !scratch->playableTreeExecutor.ProveParentLinks(engine.playableInstances, root)) return false;
        }
    }
    const auto* links = scratch->playableTreeExecutor.OriginalPreparedParentLinks(engine.playableInstances);
    if (links == nullptr || (scratch->voiceStartCount != 0 && !engine.preparedVoiceCommandBatchProof.Valid()))
        return false;
    if (!PrepareQueueFutureFactoryOutputs(engine, *scratch, *links)) return false;
    if (!engine.IssueOriginalPlayableTreeLifetimes(scratch->playableTreeExecutor,
            scratch->row->HasFeatureArrays())) return false;
    if (scratch->queueInstance.Valid() && !engine.JoinOriginalQueueFactoryLifetime(scratch->queueInstance, *links))
        return false;
    if (scratch->queueParentInstance.Valid() &&
            !engine.JoinOriginalQueueFactoryLifetime(scratch->queueParentInstance, *links)) return false;
    for (std::uint32_t q = 0; q < scratch->frontierQueueCount; ++q) {
        const auto& preparation = scratch->storage.frontierQueues[q].prepared;
        if (preparation.Valid() && !engine.JoinOriginalQueueFactoryLifetime(preparation, *links)) return false;
    }
    if (!hasOriginalLedger) {
        return scratch->playableTreeExecutor.Validate();
    }
    for (std::uint32_t i = 0; i < scratch->voiceStartCount; ++i) {
        auto& voice = scratch->voiceStarts[i];
        if (!engine.HasOriginalSingleLedgerCommit(voice)) continue;
        const auto originalDecision = voice.ledgerPreparation.completionMutation.owner.singleDecision;
        harken::PreparedDecisionReservation* actual = nullptr;
        harken::EnginePlayableServiceRow* actualService = scratch->row;
        harken::DecisionTable::PreparedTicketCommitProof* ticketProof = nullptr;
        if (scratch->queueDecision.Valid() && SameCanonicalDecision(scratch->queueDecision.Token(), originalDecision)) {
            actual = &scratch->queueDecision;
            ticketProof = &scratch->queueDecisionOwnerContext.ticketCommitProof;
            scratch->queueDecisionOwnerContext.ticketCommitProofRequired = true;
        }
        for (std::uint32_t q = 0; q < scratch->frontierQueueCount; ++q) {
            auto& current = scratch->storage.frontierQueues[q].current;
            if (!current.decision.Valid() || !SameCanonicalDecision(current.decision.Token(), originalDecision)) continue;
            if (actual != nullptr || current.leafCount != 1 || current.voices[0] != &voice) return false;
            actual = &current.decision;
            actualService = engine.ResolvePlayableService(current.service);
            ticketProof = &current.originalSingleDecisionCommitProof;
        }
        if (actual == nullptr || ticketProof == nullptr || actualService == nullptr ||
            actualService->identity.slot >= engine.originalPlayableServiceLifetimeHolders.size()) return false;
        if (ticketProof->Valid()) {
            if (!ticketProof->Associated(&engine.decisions, actual) || ticketProof->Sequence() != sequence ||
                !SameCanonicalDecision(ticketProof->Token(), originalDecision)) return false;
        } else if (!engine.decisions.ProvePreparedReservationCommit(
                *actual, actual->OriginalRequest(), sequence, ticketProof)) return false;
        harken::Engine::OriginalSingleCurrentHolder* issuedCurrent = nullptr;
        if (!engine.PrepareOriginalSingleCurrentFromFactoryOutputs(voice,
                engine.originalPlayableServiceLifetimeHolders[actualService->identity.slot], *links, *actual,
                scratch->voiceStarts.Owners()[i].armCommitProof, scratch->voiceStarts.Owners()[i].voiceCommitProof,
                engine.preparedVoiceCommandBatchProof, &issuedCurrent)) return false;
        if (scratch->initialOriginalConditional != nullptr &&
            (issuedCurrent == nullptr || cohortAttempt == nullptr ||
             !engine.AssociateOriginalQueueCurrentFromFactoryOutputs(*scratch, *issuedCurrent,
                 *cohortAttempt)))
            return false;
        auto* originalAttempt = cohortAttempt;
        if (originalAttempt != nullptr && engine.OriginalInitialC0FactoryRequested(*originalAttempt) &&
            scratch->initialOriginalConditional != nullptr) {
            if (i != 0 || scratch->voiceStartCount != 1 || issuedCurrent == nullptr || actualIssue == nullptr ||
                !engine.PrepareOriginalInitialSingleQueueOriginFromFactoryOutputs(*originalAttempt, *scratch,
                    voice, *issuedCurrent, *links, *actual,
                    scratch->voiceStarts.Owners()[i].armCommitProof, scratch->voiceStarts.Owners()[i].voiceCommitProof,
                    engine.preparedVoiceCommandBatchProof, *actualIssue, *ticketProof)) return false;
#if defined(HARKEN_TEST_TIMELINE_CAPACITY_OVERRIDE) && !defined(HARKEN_RT_QUALIFICATION)
            if (engine.originalInitialC0PreparedHookForTest != nullptr)
                engine.originalInitialC0PreparedHookForTest(engine, *originalAttempt,
                    engine.originalInitialC0PreparedContextForTest);
#endif
        }
    }
    if (!scratch->playableTreeExecutor.Validate()) return false;
    return true;
}

bool PrepareOriginalInitialAttemptProducer(harken::Engine& engine,
    harken::EngineActionPlayScratch& attempt,
    harken::LogicCommitCoordinator::PreparedIssue& actualIssue,
    harken::EngineImmediateEntryAttempt* cohortAttempt) noexcept {
    return engine.logicCommits.IsOriginalPreparedIssueFor(actualIssue) &&
        PrepareInitialAttemptProducer(engine, attempt, actualIssue.Sequence(), &actualIssue, cohortAttempt);
}

bool PrepareDeferredInitialScheduleProducers(ImmediateActionPlan& plan) noexcept {
    if (plan.engine == nullptr || !plan.materializingDeferred || plan.materializationSequence == 0) return false;
    auto& engine = *plan.engine;
    for (std::uint32_t play = 0; play < plan.preparedPlayCount; ++play) {
        auto* root = FindImmediateActionPlay(plan, play);
        if (root == nullptr || root->row == nullptr ||
            ((!root->initialNativeForestOwner.Valid() || IsInitialQueueRootForest(engine, *root)) &&
             (!PrepareInitialScheduleReadCuts(engine, *root, plan.deferredChildIdentity) ||
              (!root->initialNativeForestOwner.Valid() && !CanCommitInitialScheduleReadUses(engine, *root)))) ||
            !PrepareInitialSourceGroups(engine, *root)) return false;
        if (root->storage.scheduleChildren == nullptr) continue;
        if (root->plannedStepIndex >= plan.stepCount) return false;
        const auto& planned = engine.actionStepPlanScratch[root->plannedStepIndex];
        const auto sequence = ResolveInitialActionPreparationSequence(plan, planned, root->row->root.stableId);
        if (sequence == 0 || sequence != plan.materializationSequence ||
            !PrepareInitialScheduleOwners(engine, *root, sequence) ||
            !VisitInitialScheduleAttempts(engine, *root, [&](auto& child) noexcept {
                return PrepareInitialAttemptProducer(engine, child, sequence, nullptr, nullptr);
            }) || !PrepareScheduleChildGraphProofs(engine, *root)) return false;
    }
    return true;
}

bool PrepareOriginalSingleCurrentProducers(ImmediateActionPlan& plan,
    harken::LogicCommitCoordinator::PreparedIssue& actualIssue) noexcept {
    if (plan.engine == nullptr || (actualIssue.Valid() &&
        !plan.engine->logicCommits.IsOriginalPreparedIssueFor(actualIssue))) return false;
    auto& engine = *plan.engine;
    bool hasOriginalProducer = false;
    bool hasScheduleChildren = false;
    bool hasSharedCut = false;
    for (std::uint32_t play = 0; play < plan.preparedPlayCount; ++play) {
        auto* root = FindImmediateActionPlay(plan, play);
        if (root == nullptr || !VisitInitialScheduleAttempts(engine, *root, [&](auto& scratch) noexcept {
                if (!scratch.prepared || scratch.row == nullptr) return false;
                hasScheduleChildren |= scratch.storage.scheduleChildren != nullptr;
                hasSharedCut |= OwnsScheduledSelectionReadCut(scratch);
                hasOriginalProducer |= HasOriginalPreparedQueueFactory(scratch) || IsInitialQueueRootForest(engine, scratch);
                for (std::uint32_t index = 0; index < scratch.voiceStartCount; ++index)
                    hasOriginalProducer |= engine.HasOriginalQueueLedgerCommit(scratch.voiceStarts[index]);
                return true;
            })) return false;
    }
    if (!hasOriginalProducer && !hasScheduleChildren && !hasSharedCut) return true;
    if (!actualIssue.Valid() && engine.logicCommits.PrepareIssue(&actualIssue) !=
        harken::LogicCommitCoordinator::IssueStatus::Issued) return false;
    for (std::uint32_t play = 0; play < plan.preparedPlayCount; ++play) {
        auto* root = FindImmediateActionPlay(plan, play);
        if (root == nullptr) return false;
        if ((!root->initialNativeForestOwner.Valid() || IsInitialQueueRootForest(engine, *root)) &&
            (!PrepareInitialScheduleReadCuts(engine, *root, actualIssue) ||
             (!root->initialNativeForestOwner.Valid() && !CanCommitInitialScheduleReadUses(engine, *root)))) return false;
        if (!PrepareInitialSourceGroups(engine, *root)) return false;
        if (root->storage.scheduleChildren != nullptr && !PrepareInitialScheduleOwners(engine, *root, actualIssue.Sequence())) return false;
        if (!VisitInitialScheduleAttempts(engine, *root, [&](auto& scratch) noexcept {
                return PrepareOriginalInitialAttemptProducer(engine, scratch, actualIssue, plan.reservedCohortAttempt);
            }) || !PrepareScheduleChildGraphProofs(engine, *root)) return false;
    }
    return true;
}

bool MatchesPendingInitialVariableLeafMembers(harken::Engine& engine,
    const harken::EngineActionPlayScratch& scratch) noexcept {
    if (scratch.row == nullptr || scratch.voiceStartCount != scratch.row->scheduleLeafCount ||
        scratch.voiceStartCount > scratch.voiceStarts.size()) return false;
    const auto& row = *scratch.row;
    for (std::uint32_t index = 0; index < scratch.voiceStartCount; ++index) {
        const auto& start = scratch.voiceStarts[index];
        std::size_t logical = 0, physical = 0;
        if (!ResolveImmediateInitialMemberSlots(engine, row, index, &logical, &physical) ||
            physical >= engine.PlayableMemberCount() ||
            start.arm.slot >= engine.pendingVariableLeafSources.size()) return false;
        const auto* program = ResolveInitialMemberProgram(engine, logical);
        const auto* arm = engine.timelineArms.Resolve(start.arm);
        const auto& source = engine.pendingVariableLeafSources[start.arm.slot];
        const auto& completion = engine.ReadPlayableMember(physical).completion;
        const auto& release = engine.ReadPlayableMember(physical).release;
        if (program == nullptr || arm == nullptr ||
            !harken::OriginalSourceSubmissionRegistry::SameToken(engine.ReadPlayableMember(physical).arm, start.arm) ||
            engine.ReadPlayableMember(physical).render != start.renderHandle ||
            !harken::OriginalSourceSubmissionRegistry::SameToken(program->armToken, start.arm) ||
            program->runtimeProgram.programGeneration != start.armPreparation.programGeneration ||
            source.preparedStartFrame != engine.ReadPlayableMember(physical).startFrame ||
            release.slot != start.releaseObserver.slot || release.targetSequence != start.releaseObserver.targetSequence ||
            completion.leafInstance != row.variableControlLeafInstances[index] ||
            completion.leafEpoch != row.variableControlLeafEpochs[index] ||
            completion.leafInstance != start.armPreparation.programGeneration ||
            completion.source.slot != start.sourceTerminal.slot || completion.source.generation != start.sourceTerminal.generation ||
            arm->programGeneration != start.armPreparation.programGeneration ||
            arm->parentGroup.decision.slot != start.armPreparation.parentGroup.decision.slot ||
            arm->parentGroup.decision.generation != start.armPreparation.parentGroup.decision.generation ||
            arm->memberIndex != start.armPreparation.memberIndex) return false;
    }
    return true;
}

bool PrepareFixedInitialSelectionInputs(ImmediateActionPlan& plan, bool requireAccepted) noexcept {
    if (plan.engine == nullptr || !(plan.nativeFixedSelection || plan.nativeMusicSelection) || plan.materializingDeferred ||
        plan.preparedPlayCount != plan.playCount || plan.preparedPlayCount == 0 ||
        plan.preparedPlayCount > plan.engine->actionFixedSelectionCommitInputs.size()) return false;
    auto& engine = *plan.engine;
    std::uint32_t previousOrdinal = 0;
    for (std::uint32_t index = 0; index < plan.preparedPlayCount; ++index) {
        const auto* scratch = FindImmediateActionPlay(plan, index);
        if (scratch == nullptr || scratch->row == nullptr || !scratch->row->InvocationValid() ||
            scratch->row->pendingImmediateEntry || scratch->plannedStepIndex >= plan.stepCount ||
            !scratch->storage.initialSelectionCensus.Empty()) return false;
        const auto& step = engine.actionStepPlanScratch[scratch->plannedStepIndex];
        auto& storage = scratch->storage;
        const auto& context = storage.initialSelection;
        auto& batch = storage.initialSelectionBatch;
        std::uint32_t eventBegin = 0;
        if (step.firingIndex >= plan.firingCount ||
            engine.actionFiringPlanScratch[step.firingIndex].handle != scratch->row->Invocation().actionFiring ||
            !context.BoundFor(storage.generation) || context.executeFrame != step.deferredFrame ||
            context.preparation.mode != harken::EngineSelectionPreparationMode::PendingInitial ||
            !harken::EngineActionPlayStorage::InitialSelectionContext::EventBegin(step.executionOrdinal, &eventBegin) ||
            eventBegin != context.identity.eventBegin || (index != 0 && step.executionOrdinal <= previousOrdinal) ||
            !batch.MatchesOwner(&engine.selectionMemory, context.identity) ||
            (requireAccepted && !batch.Accepted()) ||
            !batch.CertifyMaterialized(context.executeFrame,
                plan.nativeMusicSelection ? storage.musicSelection.ordinals.data() : context.materializedOrdinals.data(),
                plan.nativeMusicSelection ? storage.musicSelection.count : scratch->selectionPlayCount,
                plan.nativeMusicSelection ? storage.musicSelection.frames.data() : nullptr)) return false;
        // These ordinals are the actual factory outputs for this unchanged fixed tree.
        engine.actionFixedSelectionCommitInputs[index] = batch.CommitInput();
        if (engine.actionFixedSelectionCommitInputs[index].batch == nullptr) return false;
        previousOrdinal = step.executionOrdinal;
    }
    return true;
}

bool PrepareFixedInitialSelectionBatches(ImmediateActionPlan& plan) noexcept {
    if (plan.engine == nullptr || !(plan.nativeFixedSelection || plan.nativeMusicSelection)) return false;
    auto& engine = *plan.engine;
    for (std::uint32_t index = 0; index < plan.preparedPlayCount; ++index) {
        auto* scratch = FindImmediateActionPlay(plan, index);
        if (scratch == nullptr || !scratch->prepared || scratch->row == nullptr ||
            scratch->row->pendingImmediateEntry || !scratch->storage.initialSelection.BoundFor(scratch->storage.generation) ||
            !(scratch->variableControl ? PrepareInitialVariableControlOwners(engine, scratch) :
                PrepareOriginalSingleNonVariableOwners(engine, *scratch, scratch->storage.initialSelection.identity.ticket)) ||
            !scratch->playableTreeExecutor.Validate()) return false;
    }
#if defined(HARKEN_TEST_TIMELINE_CAPACITY_OVERRIDE)
    harken::detail::ObserveFixedSelectionValidationForTest(engine,
        harken::detail::FixedSelectionValidationStageForTest::OriginalBatchesPrepared);
#endif
    if (!PrepareFixedInitialSelectionInputs(plan, false)) return false;
    std::uint32_t resets = 0;
    for (std::uint32_t index = 0; index < plan.stepCount; ++index) {
        const auto& reset = engine.actionSelectionResetScratch[index];
        if (!reset.Valid()) continue;
        bool noOp = false;
        const auto& step = engine.actionStepPlanScratch[index];
        if (engine.selectionMemory.CanAcceptPreparedPendingReset(reset,
                plan.originalSingleIssue.Sequence(), &noOp) != harken::SelectionMemoryStatusV1::Ok) return false;
        if (noOp && !engine.actionFirings.SetPreparedStep(
                engine.actionFiringPlanScratch[step.firingIndex].prepared, step.step->authoredEventIndex,
                MakeImmediateActionStepResult(plan, step, harken::ActionStepState::NoOp))) return false;
        ++resets;
    }
    return resets == plan.selectionResetCount;
}

bool PreparePendingInitialVariableGroups(ImmediateActionPlan& plan) noexcept {
    if (plan.engine == nullptr) return false;
    if (plan.nativeFixedSelection || plan.nativeMusicSelection) return PrepareFixedInitialSelectionBatches(plan);
    for (std::uint32_t index = 0; index < plan.preparedPlayCount; ++index) {
        const auto* scratch = FindImmediateActionPlay(plan, index);
        if (scratch == nullptr || scratch->row == nullptr) return false;
        const auto& context = scratch->storage.initialSelection;
        if ((context.preparation.mode == harken::EngineSelectionPreparationMode::PendingInitial ||
             !scratch->storage.initialSelectionBatch.Empty()) &&
            (!context.BoundFor(scratch->storage.generation) ||
             plan.materializingDeferred || !scratch->row->pendingImmediateEntry ||
             (!scratch->variableControl && scratch->row->queueMode) ||
             scratch->plannedStepIndex >= plan.stepCount ||
             plan.engine->actionStepPlanScratch[scratch->plannedStepIndex].deferredFrame != 0 ||
             scratch->row->pendingImmediateTimeDomain != harken::ImmediateLaneTimeDomain::RelativeToAnchor)) return false;
    }
    // Fixed-time/deferred starts keep their existing initial-cut preparation.
    if (plan.materializingDeferred) return true;
    auto& engine = *plan.engine;
    for (std::uint32_t index = 0; index < plan.preparedPlayCount; ++index) {
        auto* scratch = FindImmediateActionPlay(plan, index);
        if (scratch == nullptr || !scratch->prepared || scratch->row == nullptr) return false;
        if (!scratch->variableControl &&
            (scratch->storage.initialSelection.preparation.mode == harken::EngineSelectionPreparationMode::PendingInitial ||
             !scratch->storage.initialSelectionBatch.Empty())) {
            if (!scratch->storage.initialSelection.BoundFor(scratch->storage.generation)) return false;
            if (!PrepareOriginalSingleNonVariableOwners(engine, *scratch, 0)) return false;
            auto* links = scratch->playableTreeExecutor.OriginalPreparedParentLinks(engine.playableInstances);
            if (links == nullptr) {
                if (scratch->playableTreeExecutor.ContainerReservationCount() != 0) {
                    const auto* container = scratch->playableTreeExecutor.PreparedContainerToken(0);
                    if (container == nullptr || container->InstanceOwner() != &engine.playableInstances ||
                        !scratch->playableTreeExecutor.ProveContainerCommits(&engine.containerPlayback, container)) return false;
                }
                auto* root = scratch->storage.schedulePreparedRoot != nullptr
                    ? scratch->storage.schedulePreparedRoot : &scratch->instance;
                if (!scratch->playableTreeExecutor.ProveInstanceCommits(&engine.playableInstances, root) ||
                    !scratch->playableTreeExecutor.ProveParentLinks(engine.playableInstances, root)) return false;
                links = scratch->playableTreeExecutor.OriginalPreparedParentLinks(engine.playableInstances);
            }
            if (links == nullptr ||
                (harken::Engine::ResolveOriginalPlayableBaseline(&engine, engine.playableInstances,
                    scratch->row->rootInstance) == nullptr &&
                 !engine.IssueOriginalPlayableTreeLifetimes(scratch->playableTreeExecutor)) ||
                !engine.PreparePendingOrdinarySelection(*scratch, *links)) return false;
            continue;
        }
        if (!scratch->variableControl || !scratch->row->pendingImmediateEntry) continue;
        if (scratch->plannedStepIndex >= plan.stepCount) return false;
        const auto& step = engine.actionStepPlanScratch[scratch->plannedStepIndex];
        if (step.deferredFrame != 0 || scratch->row->pendingImmediateTimeDomain !=
                harken::ImmediateLaneTimeDomain::RelativeToAnchor) continue;
        if (!plan.originalSingleIssue.Valid() ||
            (scratch->storage.initialVariableCut.Valid() !=
             (scratch->storage.initialVariableService == &engine.variables))) return false;
        if (!scratch->frontierOwnerLedgerComplete &&
            !PrepareInitialVariableControlOwners(engine, scratch)) return false;
        if (scratch->voiceStartCount != 0 && !HasPreparedPendingVariableGroupVoiceProofs(engine, *scratch) &&
            !ProvePreparedFrontierVoiceCommits(engine, *scratch)) return false;
        auto* links = scratch->playableTreeExecutor.OriginalPreparedParentLinks(engine.playableInstances);
        if (links == nullptr) {
            if (!ProveInitialVariableControlContainerCommits(engine, *scratch) ||
                !ProveInitialVariableControlPlayableInstanceCommits(engine, *scratch)) return false;
            links = scratch->playableTreeExecutor.OriginalPreparedParentLinks(engine.playableInstances);
        }
        if (links == nullptr) return false;
        const auto root = scratch->row->Invocation().variableControlOuterRootInstance != 0
            ? scratch->row->Invocation().variableControlOuterRootInstance : scratch->row->rootInstance;
        if (harken::Engine::ResolveOriginalPlayableBaseline(&engine, engine.playableInstances, root) == nullptr &&
            !engine.IssueOriginalPlayableTreeLifetimes(scratch->playableTreeExecutor)) return false;
        harken::Engine::OriginalPendingVariableGroupHolder prepared;
        if (!engine.PreparePendingVariableGroupRetentions(*scratch, *links, &prepared)) return false;
        ScopedActionVariableReadCut variables{engine.variables};
        if (scratch->storage.initialVariableCut.Valid()) {
            variables.ref = std::exchange(scratch->storage.initialVariableCut, {});
            scratch->storage.initialVariableService = nullptr;
        } else if (!engine.variables.CaptureActionReadCut(plan.emitter, scratch->row->startFrame,
                plan.originalSingleIssue, step.executionOrdinal, &variables.ref, true)) return false;
        auto* holder = engine.PreparedPendingVariableGroupFor(scratch->storage);
        assert(holder != nullptr && holder->Empty());
        prepared.cut = std::exchange(variables.ref, {});
        *holder = std::move(prepared);
        if (!harken::PreparePendingControllerRows(engine, *scratch, &holder->replacementControls) ||
            !MatchesPendingInitialVariableLeafMembers(engine, *scratch) ||
            !engine.BindPendingVariableGroupInitialLeafSources(*scratch, *links) ||
            !engine.BindPendingVariableGroupQueueFutureSources(*scratch, *links)) return false;
    }
    if (plan.multiVariableControlImmediateLane && plan.preparedPlayCount > 1u) {
        bool hasQueue = false;
        for (std::uint32_t index = 0; index < plan.preparedPlayCount; ++index) {
            const auto* scratch = FindImmediateActionPlay(plan, index);
            if (scratch == nullptr) return false;
            hasQueue |= scratch->frontierQueueCount != 0 || scratch->queueFutureAttemptCount != 0;
        }
        // A partial Stop can rebuild surviving Queue producers after their original sources retire.
        if (hasQueue && (plan.reservedCohortAttempt == nullptr || plan.preparedPlayCount != plan.playCount ||
            !engine.PregrantPendingVariableCohortNativeBacking(*plan.reservedCohortAttempt,
                {engine.actionPlayAttemptTokens.data(), plan.preparedPlayCount}))) return false;
    }
    return true;
}

bool FreezePendingInitialSelectionCensus(ImmediateActionPlan& plan) noexcept {
    if (plan.engine == nullptr) return false;
    // Fixed batches remain in their original storage until this command head consumes them.
    if (plan.nativeFixedSelection || plan.nativeMusicSelection) return PrepareFixedInitialSelectionInputs(plan, false);
    auto& engine = *plan.engine;
    bool native = false;
    for (std::uint32_t index = 0; index < plan.preparedPlayCount; ++index) {
        const auto* scratch = FindImmediateActionPlay(plan, index);
        if (scratch == nullptr) return false;
        if (scratch->storage.initialSelection.preparation.mode == harken::EngineSelectionPreparationMode::PendingInitial &&
            scratch->storage.initialSelectionBatch.Empty()) return false;
        native = native || !scratch->storage.initialSelectionBatch.Empty();
    }
    if (!native) return true;
    auto* attempt = plan.reservedCohortAttempt;
    if (plan.materializingDeferred || attempt == nullptr || !attempt->active || !attempt->lane.Valid() ||
        attempt->root != plan.rootHandle || attempt->selectionProducerCount != 0 ||
        attempt->selectionCensusRoot != 0 || attempt->selectionCensusGeneration != 0 ||
        plan.preparedPlayCount != plan.playCount || plan.preparedPlayCount == 0 ||
        plan.preparedPlayCount > attempt->selectionProducers.size()) return false;
    const auto capture = [&](std::uint32_t index, harken::EngineInitialSelectionProducer* cell) noexcept {
        const auto* scratch = FindImmediateActionPlay(plan, index);
        if (scratch == nullptr || !scratch->prepared || scratch->row == nullptr ||
            scratch->plannedStepIndex >= plan.stepCount || !scratch->row->InvocationValid() ||
            !scratch->row->pendingImmediateEntry || !scratch->storage.initialSelectionCensus.Empty()) return false;
        const auto& step = engine.actionStepPlanScratch[scratch->plannedStepIndex];
        if (step.firingIndex >= plan.firingCount || step.deferredFrame != 0 ||
            engine.actionFiringPlanScratch[step.firingIndex].handle != scratch->row->Invocation().actionFiring)
            return false;
        *cell = {engine.actionPlayAttemptTokens[index],
            {scratch->row->identity, scratch->row->ownerInstance, scratch->row->ownerEpoch,
                scratch->row->invocationGeneration}, scratch->storage.initialSelection.identity,
            scratch->row->Invocation().actionFiring, scratch->storage.initialSelection.executeFrame,
            step.executionOrdinal, scratch->variableControl, false};
        std::uint32_t eventBegin = 0;
        return harken::EngineActionPlayStorage::InitialSelectionContext::EventBegin(step.executionOrdinal, &eventBegin) &&
            cell->identity.eventBegin == eventBegin &&
            engine.ResolvePendingSelectionCensusProducer(*cell) != nullptr;
    };
    // Preflight the full factory list before publishing any census identity.
    harken::EngineInitialSelectionProducer previous{};
    for (std::uint32_t index = 0; index < plan.preparedPlayCount; ++index) {
        harken::EngineInitialSelectionProducer cell{};
        if (!capture(index, &cell) || (index != 0 &&
            (cell.executionOrdinal <= previous.executionOrdinal || cell.identity.ticket != previous.identity.ticket ||
             cell.executeFrame < previous.executeFrame || cell.identity.eventBegin <= previous.identity.eventBegin)))
            return false;
        for (std::uint32_t earlier = 0; earlier < index; ++earlier)
            if (engine.actionPlayAttemptTokens[earlier].slot == cell.token.slot) return false;
        previous = cell;
    }
    for (std::uint32_t index = 0; index < plan.preparedPlayCount; ++index) {
        harken::EngineInitialSelectionProducer cell{};
        const bool captured = capture(index, &cell);
        assert(captured);
        if (!captured) return false;
        attempt->selectionProducers[index] = cell;
    }
    for (std::uint32_t index = 0; index < plan.preparedPlayCount; ++index)
        FindImmediateActionPlay(plan, index)->storage.initialSelectionCensus =
            {attempt, attempt->root, attempt->generation, index};
    attempt->selectionCensusRoot = attempt->root;
    attempt->selectionCensusGeneration = attempt->generation;
    attempt->selectionProducerCount = plan.preparedPlayCount;
    return true;
}

bool ResolveInitialNativeScheduleDelegation(
    harken::Engine& engine, const harken::EngineActionPlayScratch& scratch,
    bool* outDelegates) noexcept {
    if (outDelegates == nullptr || scratch.row == nullptr) return false;
    *outDelegates = false;
    const auto& root = *scratch.row;
    if (!IsNativeScheduleContainerWrapper(engine, root) || root.scheduleLeafCount != 0 || scratch.voiceStartCount != 0)
        return true;
    const auto* current = &root;
    for (std::size_t depth = 0; depth < engine.playableServices.size(); ++depth) {
        if (engine.ResolvePlayableService(PlayableServiceReference(*current)) != current ||
            !IsNativeScheduleContainerWrapper(engine, *current) || current->invocation != root.invocation ||
            current->invocationGeneration != root.invocationGeneration) return false;
        if (current->scheduleTerminalChild != nullptr) {
            const auto& record = *current->scheduleTerminalChild;
            if (record.pendingEntry) {
                const auto owner = engine.playableInstances.Classify(current->ownerInstance);
                harken::ContainerPlaybackRow playback{};
                const bool sharedTerminal = record.sourceCohort != nullptr &&
                    std::count_if(record.sourceCohort->children.begin(), record.sourceCohort->children.end(),
                        [&](const auto& member) { return member.child == &record &&
                            engine.ResolvePlayableService(member.parent) == current; }) == 1;
                if ((!sharedTerminal && (!scratch.initialForestPublication ||
                        record.content.kind != harken::PlayableKindV1::Container)) || !IsOrdinaryContainerStart(*current) ||
                    current->scheduleAggregate != nullptr ||
                    record.service.Valid() || record.lifecycleOwned || record.logicalComplete || record.resourcesReleased ||
                    !record.naturalClipDeadline.Empty() || current->frontierChildService.Valid() ||
                    current->activeLeafInstance != 0 || !owner.live || owner.kind != harken::PlayableKind::Container ||
                    owner.scheduleEpoch != current->ownerEpoch || engine.playableInstances.FirstChild(current->ownerInstance) != 0 ||
                    !engine.containerPlayback.Capture(current->ownerInstance, &playback) ||
                    playback.expectedScheduleEpoch != current->ownerEpoch ||
                    playback.phase != harken::ContainerPlaybackPhase::Active || playback.activeChild != 0 ||
                    playback.activeChildEpoch != 0) return false;
                *outDelegates = true;
                return true;
            }
            const auto* child = engine.ResolvePlayableService(record.service);
            const auto ownerView = engine.playableInstances.Classify(current->ownerInstance);
            const auto childView = engine.playableInstances.Classify(record.service.owner);
            const bool nativeChild = child != nullptr &&
                (((childView.kind == harken::PlayableKind::Track || childView.kind == harken::PlayableKind::Segment) &&
                  child->scheduleAggregate != nullptr) ||
                 (childView.kind == harken::PlayableKind::Sound && child->root.kind == harken::PlayableKindV1::Sound) ||
                 (childView.kind == harken::PlayableKind::Container &&
                  (child->variableControlInstance.Valid() ||
                (child->queueMode || child->ordinaryLifecycleOwned || child->scheduleLeafCount != 0 || child->arm.Valid()))));
            if (current->scheduleAggregate != nullptr || current->zeroWorkMarker ||
                current->hasZeroWorkCompletion || record.logicalComplete || record.resourcesReleased ||
                record.lifecycleOwned || !nativeChild ||
                engine.ResolvePlayableService(child->parentService) != current ||
                child->invocation != root.invocation || child->invocationGeneration != root.invocationGeneration ||
                !ownerView.live || ownerView.kind != harken::PlayableKind::Container ||
                ownerView.scheduleEpoch != current->ownerEpoch || !childView.live ||
                childView.parent != current->ownerInstance || childView.scheduleEpoch != record.service.epoch)
                return false;
            *outDelegates = true;
            return true;
        }
        if (!current->frontierChildService.Valid())
            return harken::Engine::SameSelectionServiceReference(current->frontierChildService, {});
        const auto* next = engine.ResolvePlayableService(current->frontierChildService);
        if (next == nullptr || next == current || !IsPlayableServiceDescendant(engine, *next, *current))
            return false;
        current = next;
    }
    return false;
}

bool CommitInitialPlayableAttempt(
    harken::Engine& engine, harken::EngineActionPlayScratch& scratch,
    harken::LogicCommitSequence sequence,
    harken::PlayableInstanceHandle cohortRoot, bool refuseLate,
    bool* vcPageBatchCommitAttempted, bool publishLinks) noexcept {
    if (!scratch.prepared || scratch.row == nullptr) return false;
    bool ok = true;
    if (scratch.initialForestCancellationSealed) return false;
    scratch.storage.phase = harken::EngineFrontierAttemptPhase::PrivateCommitted;
    harken::EnginePlayableServiceRow& row = *scratch.row;
    if (row.scheduleAggregate != nullptr)
        return CommitPreparedScheduleAggregate(engine, scratch, sequence, publishLinks);
    if (scratch.variableControl) {
        if (vcPageBatchCommitAttempted != nullptr)
            *vcPageBatchCommitAttempted = *vcPageBatchCommitAttempted ||
                scratch.privateInitialVcPageCohort.pageTransferRequired;
        const bool committed = CommitPreparedVariableControlInitial(
            engine, &scratch, sequence, nullptr, publishLinks);
        if (engine.privateInitialVcLaneTransferHookForTest != nullptr &&
            scratch.privateInitialVcPageCohort.laneAcceptedOriginals)
            engine.privateInitialVcLaneTransferHookForTest(engine, scratch, committed ? 78u : 79u,
                engine.privateInitialVcLaneTransferContextForTest);
        if (committed && row.pendingImmediateEntry) {
            engine.SetPlayableServiceCohortRoot(row, cohortRoot);
            row.phase = harken::EnginePlayableStartPhase::PendingImmediateEntry;
        }
        return committed;
    }
    ok = PrepareOriginalSingleNonVariableOwners(engine, scratch, sequence) && ok;
    if (ok) {
        ok = scratch.playableTreeExecutor.Commit(
                 engine.playableInstances, sequence, publishLinks) &&
             (!publishLinks || (PublishCommittedQueueFutureRootLinks(engine, scratch) &&
                 PublishCommittedScheduleChildLinks(engine, scratch))) && ok;
    }
    bool delegatesScheduleChild = false;
    if (ok) ok = ResolveInitialNativeScheduleDelegation(engine, scratch, &delegatesScheduleChild);
    if (ok) {
        scratch.queueSourceControlArmCount = 0;
    }
    if (ok && scratch.playableTreeExecutor.ContainerReservationCount() != 0) {
        // Publish the logical frontier only after the complete instance
        // tree and all dependent resources have committed. Each prepared
        // Container row owns the first child in its authored path, so
        // lifecycle service observes the same parent edge as direct starts.
        auto parent = row.rootInstance;
        for (std::uint32_t depth = 0;
             depth < scratch.playableTreeExecutor.ContainerReservationCount();
             ++depth) {
            const auto parentView = engine.playableInstances.Classify(parent);
            auto child = publishLinks ? engine.playableInstances.FirstChild(parent) : 0;
            if (!publishLinks) {
                const auto& tree = scratch.playableTreeExecutor;
                for (std::size_t index = 0; index < tree.PreparedInstanceCensusCount(); ++index) {
                    const auto* original = tree.PreparedInstanceCensusToken(index);
                    if (original == nullptr || original->Parent() != parent) continue;
                    const auto actual = engine.playableInstances.Classify(original->Handle());
                    if (child != 0 || !actual.live || actual.parent != parent ||
                        actual.scheduleEpoch != original->ScheduleEpoch()) { ok = false; break; }
                    child = original->Handle();
                }
                if (!ok) break;
            }
            const auto childView = engine.playableInstances.Classify(child);
            if (delegatesScheduleChild && child == 0 &&
                depth + 1u == scratch.playableTreeExecutor.ContainerReservationCount()) {
                harken::EnginePlayableServiceRow* terminal = nullptr;
                if (!VisitInitialAttemptServices(engine, scratch, [&](auto& service) noexcept {
                        if (service.ownerInstance != parent) return true;
                        if (terminal != nullptr) return false;
                        terminal = &service;
                        return true;
                    }) || terminal == nullptr || !parentView.live ||
                    parentView.kind != harken::PlayableKind::Container ||
                    parentView.scheduleEpoch != terminal->ownerEpoch ||
                    terminal->scheduleTerminalChild == nullptr || !terminal->scheduleTerminalChild->pendingEntry) {
                    ok = false;
                }
                break;
            }
            if (!parentView.live ||
                parentView.kind != harken::PlayableKind::Container ||
                !childView.live ||
                !harken::PlayableTreeExecutor::ServiceActiveChild(
                    engine.playableInstances, engine.containerPlayback, parent, child)) {
                ok = false;
                break;
            }
            parent = child;
        }
    }
    if (ok) {
      if (row.HasFeatureArrays() && row.QueueFiling().queueConditional.Valid()) {
        row.queueContinuationPrepared = true;
        ++row.pendingFutureCount;
        scratch.queueSuccessorCompletionOwnerPinned = false;
        scratch.queueSuccessorCompletionMutationCount = 0;
      }
      if (scratch.directExecution && engine.forceDirectPlayablePostFailureForTest) {
          engine.forceDirectPlayablePostFailureForTest = false;
          return false;
      }
      row.ticket = sequence;
      if (row.pendingImmediateEntry) {
          engine.SetPlayableServiceCohortRoot(row, cohortRoot);
      }
      row.event.logicCommitSequence = sequence;
      row.schedule.transactionId = sequence;
      if (row.HasFeatureArrays() && row.QueuePayload().queueCurrentProgramBank != nullptr)
          ok = StampQueueProgramBank(*row.QueuePayload().queueCurrentProgramBank, sequence) && ok;
      row.phase = row.zeroWorkMarker
          ? harken::EnginePlayableStartPhase::Filed
          : delegatesScheduleChild
                ? harken::EnginePlayableStartPhase::Started
                : row.scheduleLeafCount == 0 && row.hasZeroWorkCompletion && scratch.voiceStartCount == 0
                ? harken::EnginePlayableStartPhase::Started
                : row.pendingImmediateEntry
                      ? harken::EnginePlayableStartPhase::PendingImmediateEntry
                      : harken::EnginePlayableStartPhase::AwaitingArmAck;
      if (delegatesScheduleChild || (row.scheduleLeafCount == 0 && row.hasZeroWorkCompletion && scratch.voiceStartCount == 0)) {
          row.controlLifecycle =
              harken::PlayableControlLifecycle::Active;
      }
      row.actionPrepared = false;
      if (scratch.queueInstanceCommitted.Valid()) {
          row.queueInstance = scratch.queueInstanceCommitted;
          scratch.queueInstanceOwnerContext.output = &row.queueInstance;
          scratch.queueInstanceCommitted = {};
      }
      if (scratch.queueParentInstanceCommitted.Valid()) {
          row.queueParentInstance = scratch.queueParentInstanceCommitted;
          scratch.queueParentInstanceOwnerContext.output = &row.queueParentInstance;
          scratch.queueParentInstanceCommitted = {};
      }
      if (scratch.packLeaseOwned) {
        row.Invocation().packLease = scratch.packLease;
        row.Invocation().packPlaybackView = scratch.packPlaybackView;
        engine.TransferOriginalPreparingInvocationStorage(scratch.storage, row.Invocation());
        scratch.packLeaseOwned = false;
        scratch.packLease = {};
        scratch.packPlaybackView = {};
        scratch.packLeaseProvenance =
            harken::EngineActionPlayScratch::PackLeaseProvenance::RowOwned;
        if (scratch.storage.ordinaryDeferredRollback.active)
            scratch.storage.ordinaryDeferredRollback.recordOwnsLease = false;
      }
      harken::PostInput post{};
      post.currentFrame =
        engine.mixer.BlocksRendered() >
                UINT64_MAX / engine.config.blockFrames
            ? UINT64_MAX
            : engine.mixer.BlocksRendered() *
                  engine.config.blockFrames;
      post.transportEpoch = engine.timelinePool.Epoch();
      post.logicCommitSequence = sequence;
      if (refuseLate) {
        post.latePolicy = harken::PrePublishLatePolicy::Refuse;
      }
      bool postedAll = true;
      if (scratch.initialForestPublication || delegatesScheduleChild || row.zeroWorkMarker ||
          (row.scheduleLeafCount == 0 && row.hasZeroWorkCompletion && scratch.voiceStartCount == 0)) {
        postedAll = true;
      } else if (row.pendingImmediateEntry || row.pendingDirectStartBinding || row.scheduleSourceCohort != nullptr) {
        postedAll = true;
      } else if (scratch.queueCurrentStartTransactions.Valid() || !scratch.queueCurrentDeferredStarts.empty()) {
        postedAll = !scratch.queueCurrentStartTransactions.Valid() || engine.timelinePool.CommitPreparedTransactionBatch(
            &scratch.queueCurrentStartTransactions, sequence, true);
      } else if (row.scheduleLeafCount > 1) {
        for (std::uint32_t leafIndex = 0;
             leafIndex < row.scheduleLeafCount; ++leafIndex) {
            const auto* program = ResolveQueueCurrentProgram(row, leafIndex);
            if (program == nullptr) {
                postedAll = false;
                break;
            }
            const harken::PostResult posted =
                engine.timelinePlanner.PostPlay(*program, post);
            postedAll =
                (posted.status == harken::PostStatus::Reserved ||
                 posted.status == harken::PostStatus::Rescheduled ||
                 posted.status == harken::PostStatus::Deferred) &&
                postedAll;
        }
      } else {
        const harken::PostResult posted =
            engine.timelinePlanner.PostPlay(FrozenInitialQueueProgram(row, 0, row.schedule), post);
        postedAll =
            posted.status == harken::PostStatus::Reserved ||
            posted.status == harken::PostStatus::Rescheduled ||
            posted.status == harken::PostStatus::Deferred;
        const auto* runtime = row.schedule.runtimeProgram.program;
        if (postedAll && posted.committed.Valid() && !row.queueMode &&
            !row.variableControlInstance.Valid() &&
            row.schedule.eventCount == 1 && runtime != nullptr && runtime->payloadCount == 1 &&
            runtime->payloads != nullptr && runtime->payloads[0].kind == harken::TimelineEventKind::Start)
            row.ordinaryStartTransaction = posted.committed;
      }
      if (engine.forceActionPlayPostTransferCommitFailureForTest) {
        engine.forceActionPlayPostTransferCommitFailureForTest = false;
        postedAll = false;
      }
      ok = postedAll && ok;
      if (!row.pendingDirectStartBinding && !IsInitialRootQueueTimingOnlyCurrent(row)) PublishInitialQueuePrograms(row);
      if (row.HasFeatureArrays() && row.QueueFiling().queueSuccessorProgramBank != nullptr) {
          row.QueueFiling().queueSuccessorProgramBank->groups[0] = row.QueueFiling().queueArmGroup;
          row.QueueFiling().queueSuccessorProgramBank->transition = row.QueueFiling().queueTransition;
          row.QueueFiling().queueSuccessorProgramBank->published = !row.queueTimingPending;
      }
      scratch.prepared = false;
    }
    // Signal roots prepare their frontier after the parent link is published.
    if (ok && !scratch.initialSourceAdmissions.empty() && scratch.initialQueueSignalAdmission == nullptr &&
        InitialNativePlacementOwner(engine, scratch) == nullptr)
        ok = PrepareInitialVariableControlFrontier(engine, scratch, sequence) == InitialFrontierPrepareStatus::Ready;
    return ok;
}

bool PrepareQueueMusicSelectionCohort(ImmediateActionPlan& plan, bool accepted, bool checkHeads) noexcept {
    auto& engine = *plan.engine;
    auto& owners = plan.queueMusicSelectionOwners;
    auto& inputs = plan.queueMusicSelectionInputs;
    owners.clear();
    inputs.clear();
    const auto collect = [&](harken::EngineActionPlayScratch& root) noexcept {
        root.storage.musicPublicationOwners.clear();
        root.storage.musicPublicationCommits.clear();
        return CollectMusicSelectionPublication(engine, root, owners, inputs);
    };
    for (std::uint32_t index = 0; index < plan.queueReplacementCount; ++index) {
        const auto& candidate = engine.actionQueueReplacementScratch[index].musicCandidate;
        if (candidate != nullptr && (candidate->native.scratch == nullptr || !collect(*candidate->native.scratch)))
            return false;
    }
    for (std::uint32_t index = 0; index < plan.preparedPlayCount; ++index) {
        auto* root = FindImmediateActionPlay(plan, index);
        if (root == nullptr || !collect(*root)) return false;
    }
    if (plan.nativeFixedSelection || plan.nativeMusicSelection) {
        if (!PrepareFixedInitialSelectionInputs(plan, accepted)) return false;
        try {
            for (std::uint32_t index = 0; index < plan.preparedPlayCount; ++index) {
                auto* root = FindImmediateActionPlay(plan, index);
                if (root == nullptr) return false;
                owners.push_back(&root->storage.initialSelectionBatch);
                inputs.push_back(engine.actionFixedSelectionCommitInputs[index]);
            }
        } catch (const std::bad_alloc&) { harken::detail::RecordCurrentLogicAllocFailure(harken::detail::LogicAllocSite::EngineStorage); return false; }
    }
    const auto order = [&](const harken::PendingSelectionBatchCommitV1& input) noexcept {
        const auto delta = engine.selectionMemory.ReadPendingBatchMember(*input.batch, 0).delta;
        return std::tuple{delta.ticket,
            harken::MakeSelectionEventOrder(delta.eventIndex, delta.operationIndex)};
    };
    std::sort(inputs.begin(), inputs.end(), [&](const auto& left, const auto& right) noexcept {
        return order(left) < order(right);
    });
    return !checkHeads || inputs.empty() || engine.selectionMemory.CanCommitPendingBatches(inputs.data(),
        static_cast<std::uint32_t>(inputs.size())) == harken::SelectionMemoryStatusV1::Ok;
}

bool CommitQueueMusicSelectionCohort(ImmediateActionPlan& plan) noexcept {
    auto& inputs = plan.queueMusicSelectionInputs;
    if (!inputs.empty() && plan.engine->selectionMemory.CommitPendingBatches(inputs.data(),
            static_cast<std::uint32_t>(inputs.size())) != harken::SelectionMemoryStatusV1::Ok) return false;
    for (auto* owner : plan.queueMusicSelectionOwners)
        if (owner == nullptr || !owner->ReturnAfterCommit()) return false;
    inputs.clear();
    plan.queueMusicSelectionOwners.clear();
    return true;
}

bool PrepareActionMusicSelectionPublication(ImmediateActionPlan& plan) noexcept {
    if (plan.queueMusicSelectionCohort) return PrepareQueueMusicSelectionCohort(plan, true);
    if (plan.preparedPlayCount == 0) return true;
    auto& engine = *plan.engine;
    auto* first = FindImmediateActionPlay(plan, 0);
    if (first == nullptr) return false;
    auto& owners = first->storage.musicPublicationOwners;
    auto& inputs = first->storage.musicPublicationCommits;
    owners.clear();
    inputs.clear();
    for (std::uint32_t index = 0; index < plan.preparedPlayCount; ++index) {
        auto* root = FindImmediateActionPlay(plan, index);
        if (root == nullptr) return false;
        if (root != first) {
            root->storage.musicPublicationOwners.clear();
            root->storage.musicPublicationCommits.clear();
        }
        if (!CollectMusicSelectionPublication(engine, *root, owners, inputs)) return false;
    }
    return inputs.empty() || engine.selectionMemory.CanCommitPendingBatches(inputs.data(),
        static_cast<std::uint32_t>(inputs.size())) == harken::SelectionMemoryStatusV1::Ok;
}

void CommitImmediateActionPlays(
    void* opaque, std::uint32_t count,
    harken::LogicCommitSequence sequence) noexcept {
    auto* plan = static_cast<ImmediateActionPlan*>(opaque);
    if (plan == nullptr || plan->engine == nullptr ||
        count != plan->playCount + plan->stopCount) {
        return;
    }
    harken::Engine& engine = *plan->engine;
    auto preparedEntries = plan->privateLaneEntryBacking.Use();
    plan->playCommitSucceeded = false;
    if (engine.forceActionPlayCommitFailureForTest ||
        ((plan->nativeFixedSelection || plan->nativeMusicSelection) && !plan->fixedSelectionCommitReady)) {
        engine.forceActionPlayCommitFailureForTest = false;
engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
        ReleaseImmediateActionPlays(plan, count);
        if (!FailCommittedImmediateActionPlaySteps(*plan)) {
engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
        }
        return;
    }
    bool ok = true;
    for (std::uint32_t index = 0; ok && index < plan->playCount; ++index) {
        auto* attempt = FindImmediateActionPlay(*plan, index);
        if (attempt == nullptr || !attempt->prepared || attempt->row == nullptr) {
            ok = false;
            continue;
        }
        const bool refuseLate = plan->materializingDeferred &&
            attempt->plannedStepIndex < plan->stepCount &&
            engine.actionStepPlanScratch[attempt->plannedStepIndex].deferredFrame != 0;
        ok = CommitInitialPlayableAttempt(engine, *attempt, sequence, plan->rootHandle,
            refuseLate, &plan->privatePageBatchCommitAttempted);
    }
    if (ok && engine.initialQueueEntryDecisionOwnerCount != 0) {
        const auto& owners = engine.initialQueueEntryDecisionOwnersScratch;
        for (std::uint32_t index = 0;
             index < engine.initialQueueEntryDecisionOwnerCount; ++index) {
            const auto& owner = owners[index];
            if (!ValidateQueueEntryDecisionOwner(engine, owner, plan->rootHandle)) {
                ok = false;
                break;
            }
        }
        for (std::uint32_t index = 0;
             ok && index < engine.initialQueueEntryDecisionOwnerCount;
             ++index) {
            auto& owner = engine.initialQueueEntryDecisionOwnersScratch[index];
            if (!CommitQueueEntryDecisionOwner(engine, owner, sequence,
                    plan->reservedCohortAttempt->generation)) {
                ok = false;
                break;
            }
            if (engine.forceInitialQueueEntryTransferFailureAfterForTest ==
                index + 1u) {
                engine.forceInitialQueueEntryTransferFailureAfterForTest = 0;
                ok = false;
            }
        }
    }
    if (ok && plan->reservedCohortAttempt != nullptr &&
        plan->reservedCohortAttempt->QueueCoordinators().initialQueueCoordinatorReservation.Valid()) {
        auto& attempt = *plan->reservedCohortAttempt;
        const auto* source = plan->playCount == 1 ? FindImmediateActionPlay(*plan, 0) : nullptr;
        const bool rootCurrentOnly = source != nullptr && source->row != nullptr &&
            source->row->identity == attempt.initialService &&
            source->row->invocationGeneration == attempt.initialInvocationGeneration &&
            IsInitialRootQueueTimingOnlyCurrent(*source->row) &&
            ValidateInitialRootQueueCurrent(engine, *source->row);
        if ((engine.initialQueueEntryDecisionOwnerCount == 0 && !rootCurrentOnly) ||
            engine.initialQueueEntryDecisionOwnerCount >
                engine.initialQueueCoordinatorParticipantsScratch.size() ||
            !attempt.QueueCoordinators().initialQueuePrimaryGroup.Exact() ||
            !attempt.QueueCoordinators().initialQueueCoordinatorArmGroupPrepared ||
            !engine.decisions.CommitPreparedReservation(
                &attempt.PreparedQueueCoordinators().initialQueueCoordinatorReservation, sequence,
                &attempt.PreparedQueueCoordinators().initialQueueCoordinator) ||
            !engine.armGroups.CommitPrepared(
                attempt.QueueCoordinators().initialQueueCoordinatorArmGroup)) {
            ok = false;
        } else {
            attempt.PreparedQueueCoordinators().initialQueueCoordinatorArmGroupPrepared = false;
            for (std::uint32_t index = 0;
                 index < engine.initialQueueEntryDecisionOwnerCount;
                 ++index) {
                const auto& owner =
                    engine.initialQueueEntryDecisionOwnersScratch[index];
                if (!owner.transferred || !owner.committed.Valid()) {
                    ok = false;
                    break;
                }
                auto& participant =
                    engine.initialQueueCoordinatorParticipantsScratch[index];
                participant = {};
                participant.kind =
                    harken::DecisionParticipantKind::Subdecision;
                participant.slot = owner.committed.slot;
                participant.generation = owner.committed.generation;
            }
            if (ok) {
                harken::DecisionCommitPayload payload{};
                payload.participants = engine.
                    initialQueueCoordinatorParticipantsScratch.data();
                payload.participantCount =
                    engine.initialQueueEntryDecisionOwnerCount;
                payload.pages = {
                    static_cast<std::uint32_t>(
                        attempt.QueueCoordinators().initialQueuePrimaryGroup.committedRow),
                    attempt.QueueCoordinators().initialQueuePrimaryGroup.rowClaimGeneration};
                payload.armGroup =
                    attempt.QueueCoordinators().initialQueueCoordinatorArmGroup;
                ok = engine.decisions.PrepareFrontierControlProgram(
                         attempt.QueueCoordinators().initialQueueCoordinator,
                         attempt.generation) != nullptr &&
                    engine.decisions.Commit(
                        attempt.QueueCoordinators().initialQueueCoordinator, payload);
            }
        }
    }
    if (ok && plan->reservedCohortAttempt != nullptr &&
        plan->reservedCohortAttempt->QueueCoordinators().queueContinuationCoordinatorReservation.Valid()) {
        auto& attempt = *plan->reservedCohortAttempt;
        const auto holder = std::find_if(engine.playableServices.begin(),
            engine.playableServices.end(), [&](const auto& candidate) {
                return candidate.identity == attempt.queueContinuationService &&
                    candidate.PendingImmediateCohortRoot() == plan->rootHandle;
            });
        if (holder == engine.playableServices.end() ||
            !holder->queueFirstContinuationLane ||
            !holder->QueueFiling().queueDecision.Valid() ||
            !attempt.QueueCoordinators().queueContinuationPrimaryGroup.Exact() ||
            !attempt.QueueCoordinators().queueContinuationCoordinatorArmGroupPrepared ||
            !engine.decisions.CommitPreparedReservation(
                &attempt.PreparedQueueCoordinators().queueContinuationCoordinatorReservation, sequence,
                &attempt.PreparedQueueCoordinators().queueContinuationCoordinator) ||
            !engine.armGroups.CommitPrepared(
                attempt.QueueCoordinators().queueContinuationCoordinatorArmGroup)) {
            ok = false;
        } else {
            attempt.PreparedQueueCoordinators().queueContinuationCoordinatorArmGroupPrepared = false;
            harken::DecisionParticipantRef participant{};
            participant.kind = harken::DecisionParticipantKind::Subdecision;
            participant.slot = holder->QueueFiling().queueDecision.slot;
            participant.generation = holder->QueueFiling().queueDecision.generation;
            harken::DecisionCommitPayload payload{};
            payload.participants = &participant;
            payload.participantCount = 1;
            payload.pages = {
                static_cast<std::uint32_t>(
                    attempt.QueueCoordinators().queueContinuationPrimaryGroup.committedRow),
                attempt.QueueCoordinators().queueContinuationPrimaryGroup.rowClaimGeneration};
            payload.armGroup = attempt.QueueCoordinators().queueContinuationCoordinatorArmGroup;
            ok = engine.decisions.PrepareFrontierControlProgram(
                    attempt.QueueCoordinators().queueContinuationCoordinator,
                    attempt.generation) != nullptr &&
                engine.decisions.Commit(
                    attempt.QueueCoordinators().queueContinuationCoordinator, payload);
        }
    }
    if (ok && plan->reservedCohortAttempt != nullptr) {
        auto& attempt = *plan->reservedCohortAttempt;
        auto recordIndex = attempt.queueContinuationHead;
        for (std::uint32_t index = 0;
             ok && index < attempt.queueContinuationCount; ++index) {
            if (recordIndex >= engine.queueContinuationRecords.size()) {
                ok = false;
                break;
            }
            auto& record = engine.queueContinuationRecords[recordIndex];
            const auto holder = std::find_if(
                engine.playableServices.begin(),
                engine.playableServices.end(), [&](const auto& candidate) {
                    return candidate.identity == record.service &&
                        candidate.ownerInstance == record.ownerInstance &&
                        candidate.ownerEpoch == record.ownerEpoch &&
                        candidate.PendingImmediateCohortRoot() ==
                            plan->rootHandle;
                });
            if (!record.occupied || record.root != plan->rootHandle ||
                record.attemptGeneration != attempt.generation ||
                holder == engine.playableServices.end() ||
                !holder->queueFirstContinuationLane ||
                holder->QueueFiling().queueDecision.slot != record.memberDecision.slot ||
                holder->QueueFiling().queueDecision.generation !=
                    record.memberDecision.generation ||
                !record.primaryGroup.Exact() ||
                !record.prerequisiteMember.Exact() ||
                !record.conditionalMember.Exact() ||
                record.targetMember.Exact() != (holder->QueuePayload().queueUnplacedGroupCount == 3u) ||
                !record.prerequisiteMemberPin.Valid() ||
                !record.coordinatorArmGroupPrepared ||
                !engine.decisions.CommitPreparedReservation(
                    &record.coordinatorReservation, sequence,
                    &record.coordinator) ||
                !engine.armGroups.CommitPrepared(
                    record.coordinatorArmGroup)) {
                ok = false;
                break;
            }
            record.coordinatorArmGroupPrepared = false;
            harken::DecisionParticipantRef participant{};
            participant.kind = harken::DecisionParticipantKind::Subdecision;
            participant.slot = record.memberDecision.slot;
            participant.generation = record.memberDecision.generation;
            harken::DecisionCommitPayload payload{};
            payload.participants = &participant;
            payload.participantCount = 1;
            payload.pages = {
                static_cast<std::uint32_t>(
                    record.primaryGroup.committedRow),
                record.primaryGroup.rowClaimGeneration};
            payload.armGroup = record.coordinatorArmGroup;
            ok = engine.decisions.PrepareFrontierControlProgram(
                     record.coordinator, attempt.generation) != nullptr &&
                engine.decisions.Commit(record.coordinator, payload);
            recordIndex = record.next;
        }
        if (ok && recordIndex != UINT32_MAX) ok = false;
    }
    if (ok && plan->reservedCohortAttempt != nullptr) {
        auto& attempt = *plan->reservedCohortAttempt;
        auto recordIndex = attempt.queueFutureHead;
        for (std::uint32_t index = 0;
             ok && index < attempt.queueFutureCount; ++index) {
            if (recordIndex >= engine.queueFutureRecords.size()) {
                ok = false;
                break;
            }
            auto& record = engine.queueFutureRecords[recordIndex];
            const auto holder = std::find_if(engine.playableServices.begin(),
                engine.playableServices.end(), [&](const auto& candidate) {
                    return candidate.identity == record.service &&
                        candidate.ownerInstance == record.ownerInstance &&
                        candidate.ownerEpoch == record.ownerEpoch &&
                        candidate.PendingImmediateCohortRoot() ==
                            plan->rootHandle;
                });
            if (!record.occupied || record.root != plan->rootHandle ||
                record.attemptGeneration != attempt.generation ||
                holder == engine.playableServices.end() ||
                holder->queueFirstContinuationLane ||
                holder->initialQueueEntryDecision.slot !=
                    record.memberDecision.slot ||
                holder->initialQueueEntryDecision.generation !=
                    record.memberDecision.generation ||
                !record.primaryGroup.Exact() ||
                !record.sourceMember.Exact() ||
                !record.targetMember.Exact() ||
                !record.coordinatorArmGroupPrepared ||
                !engine.decisions.CommitPreparedReservation(
                    &record.coordinatorReservation, sequence,
                    &record.coordinator) ||
                !engine.armGroups.CommitPrepared(
                    record.coordinatorArmGroup)) {
                ok = false;
                break;
            }
            record.coordinatorArmGroupPrepared = false;
            harken::DecisionParticipantRef participant{};
            participant.kind = harken::DecisionParticipantKind::Subdecision;
            participant.slot = record.memberDecision.slot;
            participant.generation = record.memberDecision.generation;
            harken::DecisionCommitPayload payload{};
            payload.participants = &participant;
            payload.participantCount = 1;
            payload.pages = {
                static_cast<std::uint32_t>(
                    record.primaryGroup.committedRow),
                record.primaryGroup.rowClaimGeneration};
            payload.armGroup = record.coordinatorArmGroup;
            ok = engine.decisions.PrepareFrontierControlProgram(
                     record.coordinator, attempt.generation) != nullptr &&
                engine.decisions.Commit(record.coordinator, payload);
            recordIndex = record.next;
        }
        if (ok && recordIndex != UINT32_MAX) ok = false;
    }
    if (plan->reservedCohortAttempt != nullptr &&
        plan->reservedCohortAttempt->active &&
        plan->reservedCohortAttempt->root == plan->rootHandle) {
        for (auto& member : engine.playableServices) {
            if (!member.queueTimingPending ||
                member.PendingImmediateCohortRoot() != plan->rootHandle ||
                !member.InvocationValid() ||
                (member.invocationGeneration !=
                     plan->reservedCohortAttempt->initialInvocationGeneration &&
                 !(plan->multiVariableControlImmediateLane &&
                   std::any_of(engine.actionPlayScratch.begin(), engine.actionPlayScratch.end(), [&](const auto& producer) {
                       return producer.row != nullptr && producer.privateInitialVcPageCohort.laneAcceptedOriginals &&
                           producer.privateInitialVcPageCohort.cohortRoot == plan->rootHandle &&
                           MatchesPrivateVcProducerService(engine, member, *producer.row);
                   })) &&
                 !engine.MatchesInitialSoundQueueParticipant(
                     *plan->reservedCohortAttempt, member, true)))
                continue;
            auto* root = &member;
            auto parent = member.parentService;
            for (std::size_t depth = 0; parent.Valid() &&
                 depth < engine.playableServices.size(); ++depth) {
                auto* resolved = engine.ResolvePlayableService(parent);
                if (resolved == nullptr ||
                    resolved->invocation != member.invocation ||
                    resolved->invocationGeneration !=
                        member.invocationGeneration) break;
                root = resolved;
                parent = resolved->parentService;
            }
            if (!parent.Valid() &&
                (root->identity == plan->reservedCohortAttempt->initialService ||
                 (plan->multiVariableControlImmediateLane &&
                  std::any_of(engine.actionPlayScratch.begin(), engine.actionPlayScratch.end(), [&](const auto& producer) {
                      return producer.row == root && producer.privateInitialVcPageCohort.laneAcceptedOriginals &&
                          producer.privateInitialVcPageCohort.cohortRoot == plan->rootHandle;
                  })) ||
                 engine.MatchesInitialSoundQueueParticipant(
                     *plan->reservedCohortAttempt, *root, true)))
                member.queueInitialCohortEntryFrame =
                    plan->reservedCohortAttempt->initialEntryFrame;
        }
    }
    if (ok && !DeclareAcceptedPrivateInitialVcCohort(*plan, sequence)) ok = false;
    for (std::uint32_t index = 0;
         index < plan->stopCaptureCount; ++index) {
        auto& scratch = engine.actionStopScratch[index];
        if (scratch.prepared && scratch.row != nullptr && scratch.scheduledControl) {
            const bool committed = CommitPreparedAuthoredStop(engine, scratch.authoredStop, sequence);
            ok = committed && ok;
            if (committed) scratch.prepared = false;
            continue;
        }
        if (!scratch.prepared || scratch.row == nullptr ||
            !engine.playableInstances.CommitPreparedCancellation(
                &scratch.cancellation, MonitorCauseForInstance(engine, scratch.row->rootInstance, scratch.controlCause))) {
            ok = false;
            continue;
        }
        harken::EnginePlayableServiceRow& row = *scratch.row;
        WakePlayableServiceTree(engine, row);
        row.pendingControlCause = scratch.controlCause;
        RecordServiceControlCause(engine, row, scratch.controlCause);
        CancelPreparedLoopSubtree(engine, row);
        ok = CancelTransferredQueueArrivals(engine, row, false) && ok;
        row.controlReason = harken::PlayableControlReason::StopRequested;
        row.controlLifecycle = harken::PlayableControlLifecycle::Cancelling;
        row.phase = harken::EnginePlayableStartPhase::Cancelling;
        row.pendingFutureCount = 0;
        if (scratch.commandCount == 0) (void)AbortTimelineArm(engine, row.arm);
        for (std::uint32_t commandIndex = 0;
             commandIndex < scratch.commandCount; ++commandIndex) {
            const harken::CommandRecord& stop =
                engine.actionPlayCommandScratch[
                    scratch.commandBase + commandIndex];
            // The frozen render handle includes its generation; do not enumerate
            // selection slots again after committing the cancellation epoch.
            harken::EngineTimelineVoiceInstallIdentity installation{};
            if (engine.CaptureTimelineVoiceInstallIdentity(stop.payload.stop.handle, &installation))
                (void)AbortTimelineArm(engine, installation.startArm);
            MarkObservedPlayableVoiceTerminating(engine, stop.payload.stop.handle, scratch.controlCause);
        }
        scratch.prepared = false;
    }
    for (std::uint32_t firingIndex = 0;
         firingIndex < plan->firingCount; ++firingIndex) {
        std::uint32_t livePlayableCount = 0;
        for (std::uint32_t stepIndex = 0;
             stepIndex < plan->stepCount; ++stepIndex) {
            const auto& planned =
                engine.actionStepPlanScratch[stepIndex];
            if (planned.firingIndex == firingIndex &&
                planned.step->opcode == harken::ActionOpcodeV1::Play &&
                !planned.cooldownSuppressed &&
                !planned.quantizeSuppressed &&
                (!planned.deferred || plan->materializingDeferred)) {
                ++livePlayableCount;
            }
        }
        if (livePlayableCount != 0 && ok) {
            const auto handle =
                engine.actionFiringPlanScratch[firingIndex].handle;
            const bool liveCountSet =
                plan->materializingDeferred
                    ? engine.actionFirings.AddLivePlayableCount(
                          handle, livePlayableCount)
                    : engine.actionFirings.SetLivePlayableCount(
                          handle, livePlayableCount);
            ok = liveCountSet && ok;
        }
    }
    if (ok) ok = PrepareActionMusicSelectionPublication(*plan);
    if (ok) {
        for (std::uint32_t playIndex = 0; playIndex < plan->playCount; ++playIndex) {
            auto* attempt = FindImmediateActionPlay(*plan, playIndex);
            if (attempt == nullptr || !CanPublishInitialScheduleFrontiers(engine, *attempt, false)) {
                ok = false;
                break;
            }
        }
    }
    if (!ok) {
        if (plan->playCommandsReserved) {
            plan->playCommandsCancelledUnpublished =
                plan->playCommandsDisposition.CancelledUnpublishedFrom(engine.commands) ||
                engine.commands.CancelReservedBatchExact(&plan->playCommands);
            if (plan->playCommandsCancelledUnpublished)
                plan->playCommandsReserved = false;
        }
        if (!WithdrawUnpublishedImmediateActionSources(*plan)) {
            engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
            return;
        }
        // Return each private producer before cohort-wide cancellation spends its groups.
        for (std::uint32_t index = 0; index < plan->preparedPlayCount; ++index) {
            auto* scratch = FindImmediateActionPlay(*plan, index);
            if (scratch != nullptr && !CancelPrivateInitialVcPageCohort(engine, *scratch)) {
                engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
                return;
            }
        }
        bool originalInitialCleanup = false;
        if (!AbortInitialQueueConditionalOriginals(*plan, &originalInitialCleanup)) return;
        if (plan->reservedCohortAttempt != nullptr) {
            auto& attempt = *plan->reservedCohortAttempt;
            const auto completed = engine.mixer.BlocksRendered();
            const bool continuationReadersReleased =
                ReleaseQueueContinuationReaderPins(engine, attempt, completed);
            const bool futureReadersReleased =
                ReleaseQueueFutureReaderPins(engine, attempt, completed);
            if (!continuationReadersReleased || !futureReadersReleased)
                engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
            const bool groupsCancelled =
                engine.CancelOriginalQueueLaneGroups(
                    plan->rootHandle, engine.mixer.BlocksRendered());
            bool groupsDisposed = groupsCancelled;
            if (groupsCancelled) {
                for (std::uint32_t index = 0; index < plan->preparedPlayCount; ++index) {
                    auto* original = FindImmediateActionPlay(*plan, index);
                    if (original != nullptr && original->initialOriginalGroupRoot == plan->rootHandle &&
                        original->initialOriginalGroupAttemptGeneration == attempt.generation) {
                        original->initialOriginalGroupsDisposed = true;
                    }
                }
                attempt.ClearQueuePrimaryGroups();
                groupsDisposed = MarkQueueContinuationGroupsCancelled(engine, attempt);
                groupsDisposed = MarkQueueFutureGroupsCancelled(engine, attempt) && groupsDisposed;
                if (!groupsDisposed) engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
            }
            bool laneRetired = true;
            bool coordinatorReleased = false;
            bool storagePrefixReleased = false;
            if (attempt.lane.Valid()) {
                const bool cancelled = engine.immediateActionLane.Cancel(attempt.lane);
                const bool storageRetained = continuationReadersReleased && futureReadersReleased &&
                    groupsCancelled && groupsDisposed && cancelled &&
                    OriginalUnpublishedImmediateEntryStorageRetained(engine, attempt, completed);
                if (storageRetained) {
                    coordinatorReleased = ReleaseInitialQueueCoordinator(engine, attempt);
                    const bool entryOwnersReleased = ReleaseInitialQueueEntryDecisionOwners(*plan);
                    storagePrefixReleased = coordinatorReleased && entryOwnersReleased;
                    if (!storagePrefixReleased && !InitialQueueOriginalAttemptRetryRetained(*plan, attempt))
                        engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
                }
                laneRetired = engine.RetireOriginalImmediateEntryLane(attempt, completed);
                if (laneRetired) attempt.lane = {};
            }
            if (!coordinatorReleased && groupsCancelled && laneRetired)
                coordinatorReleased = ReleaseInitialQueueCoordinator(engine, attempt);
            if ((!groupsCancelled || !coordinatorReleased ||
                 (!laneRetired && !storagePrefixReleased)) &&
                !InitialQueueOriginalAttemptRetryRetained(*plan, attempt))
                engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
        }
        if (!ReleaseInitialQueueEntryDecisionOwners(*plan))
            engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
        for (std::uint32_t index = plan->playCount; index-- > 0;) {
            auto* attempt = FindImmediateActionPlay(*plan, index);
            if (attempt == nullptr) continue;
            auto& scratch = *attempt;
            const bool rowActive = scratch.row != nullptr &&
                scratch.row->phase != harken::EnginePlayableStartPhase::Free;
            if (!rowActive && !scratch.playableTreeExecutor.Committed() &&
                !scratch.prepared) continue;
            ImmediateActionReleaseWait wait = ImmediateActionReleaseWait::None;
            const bool released = ReleaseImmediateActionPlay(engine, &scratch, plan, &wait);
            if (!released && wait != ImmediateActionReleaseWait::OriginalQueueSuccessor &&
                wait != ImmediateActionReleaseWait::OriginalPackStorage &&
                wait != ImmediateActionReleaseWait::DeferredContainerCleanup &&
                !InitialQueueOriginalScratchRetryRetained(engine, scratch))
                engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
        }
    }
    if (ok) {
        if (engine.initialQueueEntryDecisionOwnerCount != 0) {
            auto& owners = engine.initialQueueEntryDecisionOwnersScratch;
            for (std::uint32_t index = 0;
                 index < engine.initialQueueEntryDecisionOwnerCount;
                 ++index)
                owners[index] = {};
            engine.initialQueueEntryDecisionOwnerCount = 0;
        }
        for (std::uint32_t index = 0; index < plan->preparedPlayCount; ++index) {
            auto* attempt = FindImmediateActionPlay(*plan, index);
            if (attempt != nullptr) {
                if (attempt->row != nullptr && attempt->row->pendingImmediateEntry &&
                    attempt->variableControlCommitted &&
                    plan->reservedCohortAttempt != nullptr) {
                    const auto token = engine.actionPlayAttemptTokens[index];
                    auto& rootAttempt = *plan->reservedCohortAttempt;
                    const auto head = rootAttempt.privateVcProducerCount != 0
                        ? rootAttempt.privateVcProducerHead : token;
                    rootAttempt.producerSlot = head.slot;
                    rootAttempt.producerGeneration = head.generation;
                    const auto& held = attempt->privateInitialVcPageCohort;
                    if (held.laneEntryOrdinal != UINT32_MAX) {
                        auto& row = *attempt->row;
                        auto& receiver = row.privateImmediateEntry;
                        receiver.lane = held.originalLane;
                        receiver.root = held.cohortRoot;
                        receiver.ordinal = held.laneEntryOrdinal;
                        receiver.entry = held.laneEntry;
                        receiver.service = row.identity;
                        receiver.partition = row.partition;
                        receiver.invocationGeneration = row.invocationGeneration;
                        if (!MatchesPrivateImmediateEntryReceiver(engine, row))
                            engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
                    }
                }
                attempt->storage.phase = harken::EngineFrontierAttemptPhase::Published;
            }
        }
    }
    if (!ok && plan->playCommandsReserved) {
        engine.commands.CancelReservedBatch(&plan->playCommands);
        plan->playCommandsReserved = false;
    }
    if (!ok) {
engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
        if (!FailCommittedImmediateActionPlaySteps(*plan)) {
engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
        }
    }
    plan->playCommitSucceeded = ok;
}

// The batch proof owns the frozen bytes and exact producer reservation. Its
// original Source/control children are bound during reservation, before any
// logical participant commits. The command owner remains with the plays or
// replacement participant until this final publication consumer runs.
bool ReserveImmediateActionCommandHead(void* opaque, std::uint32_t count) noexcept {
    auto* plan = static_cast<ImmediateActionPlan*>(opaque);
    if (plan == nullptr || plan->engine == nullptr || count != 0 ||
        (plan->playCommandsReserved && plan->queueReplacementCommandsReserved))
        return false;
    auto& engine = *plan->engine;
    if (plan->nativeMusicResetPlaysFirst && plan->playCommandCount != 0 && !plan->playCommandsReserved) {
        if (!ReserveVoiceCommandTransport(engine, plan->playCommandCount, &plan->playCommands) ||
            !PrepareVoiceCommandBatch(engine, &plan->playCommands,
                {engine.actionPlayCommandScratch.data(), plan->playCommandCount}, &plan->playCommandsDisposition,
                !plan->prepareActivityAfterSources)) {
            engine.commands.CancelReservedBatch(&plan->playCommands);
            plan->result = VN_BACKPRESSURE;
            return false;
        }
        plan->playCommandsReserved = true;
    }
#if defined(HARKEN_TEST_TIMELINE_CAPACITY_OVERRIDE)
    if ((plan->nativeFixedSelection || plan->nativeMusicSelection))
        harken::detail::ObserveFixedSelectionValidationForTest(engine,
            harken::detail::FixedSelectionValidationStageForTest::CommandHeadReservation);
#endif
    const bool matched = plan->playCommandsReserved
        ? engine.commands.PreparedBatchMatches(engine.preparedVoiceCommandBatchProof,
            &plan->playCommands, plan->playCommandCount)
        : !plan->queueReplacementCommandsReserved ||
            engine.commands.PreparedBatchMatches(engine.preparedVoiceCommandBatchProof,
                &plan->queueReplacementCommands, plan->queueReplacementCommandCount);
    if (!matched) plan->result = VN_BACKPRESSURE;
    return matched;
}

void ReleaseImmediateActionCommandHead(void* opaque, std::uint32_t) noexcept {
    // Play/replacement reservations return through their original owner.
    auto* plan = static_cast<ImmediateActionPlan*>(opaque);
    if (plan != nullptr) plan->busWake.reset();
}

void CommitImmediateActionCommandHead(void* opaque, std::uint32_t count,
                                     harken::LogicCommitSequence sequence) noexcept {
    auto* plan = static_cast<ImmediateActionPlan*>(opaque);
    assert(plan != nullptr && plan->engine != nullptr && count == 0 && sequence != 0);
    if (plan == nullptr || plan->engine == nullptr || count != 0 || sequence == 0) return;
    auto& engine = *plan->engine;
    const bool selectionReady = plan->queueMusicSelectionCohort ? PrepareQueueMusicSelectionCohort(*plan, true) :
        !(plan->nativeFixedSelection || plan->nativeMusicSelection) ||
        (plan->fixedSelectionCommitReady && PrepareFixedInitialSelectionInputs(*plan, true) &&
         engine.selectionMemory.CanCommitPendingBatches(engine.actionFixedSelectionCommitInputs.data(),
             plan->preparedPlayCount) == harken::SelectionMemoryStatusV1::Ok);
    if (!selectionReady) engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
    bool scheduleChildrenReady = true;
    for (std::uint32_t index = 0; index < plan->preparedPlayCount; ++index) {
        auto* scratch = FindImmediateActionPlay(*plan, index);
        scheduleChildrenReady = scratch != nullptr &&
            CanTransferScheduleChildResponsibilities(engine, *scratch) && scheduleChildrenReady;
    }
    if (!scheduleChildrenReady) engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
    const bool ownersCommitted = plan->playCommitSucceeded &&
        plan->queueReplacementCommitSucceeded && selectionReady && scheduleChildrenReady;
    if (ownersCommitted) {
        if (plan->queueMusicSelectionCohort && !CommitQueueMusicSelectionCohort(*plan)) {
            engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
            return;
        }
        for (std::uint32_t index = 0; index < plan->queueReplacementCount; ++index) {
            auto& replacement = engine.actionQueueReplacementScratch[index];
            if (replacement.musicCandidate == nullptr) continue;
            auto& candidate = *replacement.musicCandidate;
            if (!PublishNativeQueueMusicCandidate(candidate, {candidate.next.version})) {
                engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
                return;
            }
            replacement.musicCandidate.reset();
            replacement.oldPageReceiver = nullptr;
        }
        for (std::uint32_t index = 0; index < plan->preparedPlayCount; ++index) {
            auto* scratch = FindImmediateActionPlay(*plan, index);
            if (scratch == nullptr || !CommitInitialScheduleReadUses(engine, *scratch)) {
                engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
                return;
            }
        }
        for (std::uint32_t index = 0; index < plan->preparedPlayCount; ++index) {
            auto* scratch = FindImmediateActionPlay(*plan, index);
            if (scratch == nullptr || !PublishInitialScheduleFrontiers(engine, *scratch)) {
                engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
                return;
            }
        }
    }
    if (!engine.deferPendingImmediateEntriesForTest && ownersCommitted && plan->playCommandsReserved &&
        plan->firingCount == 1 && plan->preparedPlayCount != 0 && !plan->materializingDeferred &&
        (plan->stepCount == 1 || (plan->delayOriginFrame != 0 && plan->relativeSoundTreeBatch &&
            plan->preparedPlayCount + plan->deferredCount == plan->stepCount))) {
        // The elastic lane may publish one resident relative Sound before the first
        // update. Fixed Play siblings retain their own deadlines on the same clock.
        harken::EnginePlayableServiceRow* row = nullptr;
        for (std::uint32_t i = 0; i < plan->preparedPlayCount; ++i) {
            auto* play = FindImmediateActionPlay(*plan, i);
            if (!play || !play->row) {
                row = nullptr;
                break;
            }
            if (!play->row->pendingImmediateEntry) continue;
            if (row || play->voiceStartCount != 1) {
                row = nullptr;
                break;
            }
            row = play->row;
        }
        if (row != nullptr && row->phase == harken::EnginePlayableStartPhase::PendingImmediateEntry &&
            row->pendingImmediateEntry && row->root.kind == harken::PlayableKindV1::Sound &&
            row->pendingImmediateTimeDomain == harken::ImmediateLaneTimeDomain::RelativeToAnchor &&
            row->event.frameOffsetFromEntry == 0 && row->pendingImmediateFixedEntryFrame == 0 &&
            !row->parentService.Valid() && !row->pendingCancellationIntent && row->capturedVoice.Valid() &&
            !row->capturedVoice.Facts().streamed && row->capturedVoice.Input().bindings.empty() &&
            row->schedule.eventCount == 1) {
            std::uint64_t publicationFrame = 0;
            ServicePendingImmediateEntries(engine, &publicationFrame, nullptr, row, plan->stepCount != 1);
        }
    }
    if (plan->playCommandsReserved) {
        if (ownersCommitted)
            PublishVoiceCommandBatch(engine, &plan->playCommands,
                {engine.actionPlayCommandScratch.data(), plan->playCommandCount});
        else
            engine.commands.CancelReservedBatch(&plan->playCommands);
        plan->playCommandsReserved = false;
    } else if (plan->queueReplacementCommandsReserved) {
        if (ownersCommitted)
            PublishVoiceCommandBatch(engine, &plan->queueReplacementCommands,
                {engine.playLedBatchScratch.data(), plan->queueReplacementCommandCount});
        else
            engine.commands.CancelReservedBatch(&plan->queueReplacementCommands);
        plan->queueReplacementCommandsReserved = false;
    }
    if (plan->busWake) {
        if (ownersCommitted) plan->busWake->Publish();
        plan->busWake.reset();
    }
    if (ownersCommitted) {
        for (auto& row : engine.playableServices) {
            if (!row.HasFeatureArrays()) continue;
            auto* bank = row.QueueFiling().queueSuccessorProgramBank;
            if (row.QueuePayload().queueTicket != sequence || !row.QueueFiling().queueDecisionCommitted || bank == nullptr ||
                !bank->continuationLane.Active() || bank->continuationLane.Published()) continue;
            if (!bank->continuationLane.Publish()) {
                engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
                return;
            }
        }
    }
    if ((plan->nativeFixedSelection || plan->nativeMusicSelection) && ownersCommitted) {
        const bool published = plan->playCommandCount != 0
            ? plan->playCommandsDisposition.PublishedFrom(engine.commands)
            : std::all_of(engine.actionPlayAttemptTokens.begin(),
                engine.actionPlayAttemptTokens.begin() + plan->preparedPlayCount, [&](const auto& token) noexcept {
                    if (!engine.actionPlayScratch.IsConstructed(token.slot)) return false;
                    const auto& scratch = engine.actionPlayScratch[token.slot];
                    return scratch.voiceStartCount == 0 && scratch.initialCommandCount == 0;
                });
        if (!published || (!plan->queueMusicSelectionCohort &&
            engine.selectionMemory.CommitPendingBatches(engine.actionFixedSelectionCommitInputs.data(),
                plan->preparedPlayCount) != harken::SelectionMemoryStatusV1::Ok)) {
            engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
            return;
        }
        for (std::uint32_t index = 0; index < plan->preparedPlayCount; ++index) {
            auto* scratch = FindImmediateActionPlay(*plan, index);
            if (scratch != nullptr) PublishInitialScheduleMonitorSelections(engine, *scratch);
            if (scratch == nullptr || (!plan->queueMusicSelectionCohort &&
                !scratch->storage.initialSelectionBatch.ReturnAfterCommit())) {
                engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
                return;
            }
            engine.actionFixedSelectionCommitInputs[index] = {};
        }
    }
    if (!(plan->nativeFixedSelection || plan->nativeMusicSelection) && ownersCommitted &&
        (plan->playCommandCount == 0 || plan->playCommandsDisposition.PublishedFrom(engine.commands))) {
        for (std::uint32_t index = 0; index < plan->preparedPlayCount; ++index) {
            auto* scratch = FindImmediateActionPlay(*plan, index);
            if (scratch != nullptr && scratch->row != nullptr && !scratch->row->pendingImmediateEntry)
                PublishMonitorInitialSelections(engine, *scratch);
        }
    }
    plan->queueReplacementCount = 0;
    plan->queueReplacementCommandCount = 0;
    plan->commandHeadCommitSucceeded = ownersCommitted;
}

bool ReserveImmediateActionVariables(void* opaque,
                                     std::uint32_t count) noexcept {
    auto* plan = static_cast<ImmediateActionPlan*>(opaque);
    if (plan == nullptr || plan->engine == nullptr ||
        count != plan->variableWriteCount) {
        return false;
    }
    std::uint32_t preparedCount = 0;
    for (std::uint32_t index = 0; index < plan->stepCount; ++index) {
        const auto& planned = plan->engine->actionStepPlanScratch[index];
        if (planned.step->opcode != harken::ActionOpcodeV1::SetVariable ||
            planned.deferred) {
            continue;
        }
        if (!PrepareImmediateActionVariableWrite(*plan, index)) {
            CancelImmediateActionPreparedVariables(*plan);
            return false;
        }
        ++preparedCount;
    }
    if (preparedCount != count) {
        CancelImmediateActionPreparedVariables(*plan);
        plan->result = VN_DEVICE_ERROR;
        return false;
    }
    plan->result = VN_OK;
    return true;
}

void ReleaseImmediateActionVariables(void* opaque,
                                     std::uint32_t count) noexcept {
    auto* plan = static_cast<ImmediateActionPlan*>(opaque);
    if (plan == nullptr || plan->engine == nullptr ||
        count != plan->variableWriteCount) {
        return;
    }
    CancelImmediateActionPreparedVariables(*plan);
}

void CommitImmediateActionVariables(
    void* opaque, std::uint32_t count,
    harken::LogicCommitSequence sequence) noexcept {
    auto* plan = static_cast<ImmediateActionPlan*>(opaque);
    if (plan == nullptr || plan->engine == nullptr ||
        count != plan->variableWriteCount) {
        return;
    }
    const auto actualSequence = plan->deferredParentFiring != 0
        ? plan->deferredChildActivation.Sequence() : plan->consumedIssue.Sequence();
    if (actualSequence != sequence || !plan->originalActionFiringFactoryCommitted) {
        plan->engine->RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
        return;
    }
    for (std::uint32_t index = 0; index < plan->stepCount; ++index) {
        auto& write = plan->engine->actionVariableWriteScratch[index];
        if (plan->deferredParentFiring != 0)
            plan->engine->variables.CommitPreparedActionWrite(&write, plan->deferredChildActivation);
        else
            plan->engine->variables.CommitPreparedActionWrite(&write, plan->consumedIssue);
        if (write.Valid()) {
            plan->engine->RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
            return;
        }
    }
    if (plan->deferredParentFiring != 0)
        plan->engine->variables.CommitPreparedActionSources(plan->deferredChildActivation);
    else
        plan->engine->variables.CommitPreparedActionSources(plan->consumedIssue);
}

} // namespace harken_api
