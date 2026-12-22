#pragma once

#include "../Engine.h"
#include "../HarkenApiInternal.h"
#include "../PlayableRuntime.h"
#include "../action/ActionAdmissionPlan.h"
#include "../action/ActionSelection.h"
#include "../action/ImmediatePlan.h"
#include "../playback/FrontierOwnership.h"
#include "../playback/PreparationContracts.h"
#include "../playback/ServicePreparation.h"
#include "../playback/StartPublication.h"
#include "../playback/VoiceInstallPlan.h"
#include "../playback/VoicePublication.h"
#include "../schedule/LeafCapture.h"
#include "../schedule/LeafPreparation.h"
#include "../schedule/MaterializedSchedule.h"
#include "CompositeSelection.h"
#include "ContainerEntry.h"
#include "FrontierPath.h"
#include "PreparationContext.h"
#include "QueuePreparation.h"
#include "QueueResources.h"
#include "QueueSuccessorPlan.h"
#include "SingleLeafPreparation.h"
#include "VariableControlPlayback.h"

namespace harken_api {

template <typename Operations>
bool PrepareContainerCompositeQueueChild(
    ContainerPreparationContext& context, Operations& operations,
    harken::EngineActionPlayScratch* scratch,
    const harken::PlayableRefV1& root,
    const harken::ContainerProgramViewV3& program,
    const harken::ContainerChildProgramViewV2& selected,
    const MaterializedScheduleSet& authored,
    const harken::EffectiveQueueState& initial,
    const harken::EffectiveQueueState& resetInitial,
    const harken::EffectiveQueueState& next,
    const harken::RandomQueueSeedContext& randomSeed,
    bool randomQueue, bool hasContinuation,
    bool reusePreparedTree = false,
    harken::PlayableInstanceHandle queueOwner = 0,
    std::uint64_t queueOwnerEpoch = 0,
    bool ownQueueLifecycle = true) noexcept {
    std::unique_ptr<MaterializedScheduleSet> cropped;
    if (context.musicQueueExhausted || context.sourceOffsetFrames != 0 || context.endFrame != UINT64_MAX) {
        if (context.engine == nullptr || scratch == nullptr) return false;
        auto& engine = *context.engine;
        const bool pack = scratch->packLeaseOwned || scratch->packLeaseBorrowed;
        try { cropped = std::make_unique<MaterializedScheduleSet>(authored); }
        catch (const std::bad_alloc&) { harken::detail::RecordCurrentLogicAllocFailure(harken::detail::LogicAllocSite::EngineStorage); context.result = VN_BACKPRESSURE; return false; }
        const auto skip = context.sourceOffsetFrames;
        const auto available = context.musicQueueExhausted ? 0 : context.endFrame == UINT64_MAX ? UINT64_MAX :
            context.endFrame > context.startFrame ? context.endFrame - context.startFrame : 0;
        cropped->leafCount = 0;
        for (std::uint32_t index = 0; available != 0 && index < authored.leafCount; ++index) {
            auto leaf = authored.leaves[index];
            const auto originalStart = leaf.startOffsetFrames;
            if (leaf.endOffsetFrames <= skip ||
                (originalStart >= skip && originalStart - skip >= available)) continue;
            leaf.startOffsetFrames = originalStart > skip ? originalStart - skip : 0;
            leaf.endOffsetFrames = leaf.endOffsetFrames == UINT64_MAX ? available :
                std::min(leaf.endOffsetFrames - skip, available);
            leaf.sourceOutputOffsetFrames = skip > originalStart ? skip - originalStart : 0;
            if (leaf.sourceOutputOffsetFrames != 0) {
                auto propertyLeaf = leaf;
                const auto prefix = context.prefixOrdinals.size();
                if (prefix != context.prefixTrackIds.size() ||
                    prefix > propertyLeaf.selectedOrdinals.size() - propertyLeaf.selectionCount) return false;
                std::move_backward(propertyLeaf.selectedOrdinals.begin(),
                    propertyLeaf.selectedOrdinals.begin() + propertyLeaf.selectionCount,
                    propertyLeaf.selectedOrdinals.begin() + propertyLeaf.selectionCount + prefix);
                std::move_backward(propertyLeaf.pathTrackIds.begin(),
                    propertyLeaf.pathTrackIds.begin() + propertyLeaf.selectionCount,
                    propertyLeaf.pathTrackIds.begin() + propertyLeaf.selectionCount + prefix);
                std::copy(context.prefixOrdinals.begin(), context.prefixOrdinals.end(), propertyLeaf.selectedOrdinals.begin());
                std::copy(context.prefixTrackIds.begin(), context.prefixTrackIds.end(), propertyLeaf.pathTrackIds.begin());
                propertyLeaf.selectionCount += static_cast<std::uint32_t>(prefix);
                propertyLeaf.sourceOutputOffsetFrames = 0;
                propertyLeaf.startOffsetFrames = 0;
                propertyLeaf.endOffsetFrames = UINT64_MAX;
                const auto propertyRoot = context.propertyRoot.stableId == VnObjectId{} ? root : context.propertyRoot;
                harken::CapturedTimelineVoiceInstall captured;
                const auto status = pack ? CaptureScheduleLeafStart(engine, scratch->packPlaybackView,
                    propertyRoot, propertyLeaf, &scratch->packLease, &captured) :
                    CaptureScheduleLeafStart(engine, context.world, propertyRoot, propertyLeaf, nullptr, &captured);
                if (status != harken::PlayableStartStatus::Accepted) return false;
                const auto facts = CompletionFactsForVoice(engine, captured.Input(),
                    pack ? harken::PCMView{} : engine.registry.Lookup(captured.Facts().soundId));
                std::uint64_t duration = UINT64_MAX;
                if (facts.loopCount != 0 && harken::ResolveFixedSourceDuration(facts, &duration) !=
                        harken::CompletionPredictability::KnownFinite) {
                    context.result = VN_CAPABILITY_UNAVAILABLE;
                    return false;
                }
                if (leaf.sourceOutputOffsetFrames >= duration) continue;
            }
            cropped->leaves[cropped->leafCount++] = leaf;
        }
        if (cropped->hasZeroWorkCompletion)
            cropped->zeroWorkCompletionOffsetFrames = std::min(available,
                cropped->zeroWorkCompletionOffsetFrames > skip ? cropped->zeroWorkCompletionOffsetFrames - skip : 0);
        if (cropped->leafCount == 0) cropped->hasZeroWorkCompletion = true;
    }
    const auto& materialized = cropped != nullptr ? *cropped : authored;
    const bool markerOnly = materialized.leafCount == 0 &&
        materialized.hasZeroWorkCompletion;
    if (scratch == nullptr || context.engine == nullptr ||

        (materialized.leafCount == 0 && !markerOnly) ||
        materialized.leafCount > harken::kMaxKnownScheduleLeaves) {
        context.result = VN_CAPABILITY_UNAVAILABLE;
        return false;
    }
    harken::Engine& engine = *context.engine;
    const auto& planned = context.entry;
    const bool packQueue = (scratch->packLeaseOwned || scratch->packLeaseBorrowed);
    const harken::PlayableWorldViewV1 world =
        packQueue ? harken::PlayableWorldViewV1{}
                  : context.world;
    if (context.directRoot && !context.directQueueSignalOnlyNoOverlap && hasContinuation && materialized.leafCount > 1u &&
        !engine.compositeCompletionOwners.PrepareAvailable(1u)) {
        context.result = VN_NO_VOICE;
        return false;
    }
    if (context.directRoot && materialized.leafCount == 1u) {
        const auto& leaf = materialized.leaves[0];
        const auto baseFrame = context.startFrame;
        if (leaf.startOffsetFrames > UINT64_MAX - baseFrame ||
            (leaf.endOffsetFrames != UINT64_MAX && leaf.endOffsetFrames > UINT64_MAX - baseFrame) ||
            (materialized.hasZeroWorkCompletion && materialized.zeroWorkCompletionOffsetFrames > UINT64_MAX - baseFrame)) {
            context.result = VN_CAPABILITY_UNAVAILABLE;
            return false;
        }
        if (!reusePreparedTree && !operations.CallPrepareImmediateActionNestedQueueCompositeTree(
                scratch, root, &selected.stableChildOrdinal, 1u, materialized)) return false;
        context.startFrame = baseFrame + leaf.startOffsetFrames;
        if (context.startFrame >= engine.timelinePool.WindowEndFrame() &&
            !engine.timelineDeferred.PrepareAvailable(1)) {
            context.result = VN_OUT_OF_MEMORY;
            return false;
        }
        context.endFrame = leaf.endOffsetFrames == UINT64_MAX ? UINT64_MAX : baseFrame + leaf.endOffsetFrames;
        const auto prefixOrdinals = context.prefixOrdinals;
        const auto prefixTrackIds = context.prefixTrackIds;
        context.prefixOrdinals = {leaf.selectedOrdinals.data(), leaf.selectionCount};
        context.prefixTrackIds = {leaf.pathTrackIds.data(), leaf.selectionCount};
        const bool prepared = PrepareContainerSingleLeaf(context, operations, scratch, root,
            nullptr, 0, harken::PlayableKind::Container, false, ownQueueLifecycle, SingleLeafTree::Reuse);
        context.prefixOrdinals = prefixOrdinals;
        context.prefixTrackIds = prefixTrackIds;
        if (!prepared) return false;
        auto& row = *scratch->row;
        row.selectionCount = 1;
        row.selectedChildOrdinals[0] = selected.stableChildOrdinal;
        row.hasZeroWorkCompletion = materialized.hasZeroWorkCompletion;
        row.zeroWorkCompletionFrame = materialized.hasZeroWorkCompletion
            ? baseFrame + materialized.zeroWorkCompletionOffsetFrames : 0;
        if (ownQueueLifecycle && !operations.CallPrepareImmediateActionQueueRoot(scratch, program,
                initial, resetInitial, hasContinuation, selected.stableChildOrdinal, leaf.leaf,
                queueOwner, queueOwnerEpoch)) return false;
        row.QueueRandomSeed() = randomSeed;
        row.queueRandomSeedValid = randomQueue;
        return true;
    }
    auto leavesStorage = AllocatePreparedScheduleLeaves(engine);
    if (!leavesStorage) {
        if (packQueue) {
            (void)operations.ReleaseLease(scratch);
        }
        context.result = VN_BACKPRESSURE;
        return false;
    }
    auto& leaves = *leavesStorage;
    for (std::uint32_t index = 0; index < materialized.leafCount;
         ++index) {
        const harken::PlayableStartStatus status =
            packQueue
                ? operations.BuildScheduleLeaf(
                      engine, scratch->packPlaybackView, root,
                      materialized.leaves[index], scratch->packLease,
                      &leaves[index], context.initialMediaWaitAllowed)
                : operations.BuildScheduleLeaf(
                      engine, world, root, materialized.leaves[index],
                      &leaves[index], context.initialMediaWaitAllowed);
        if (status != harken::PlayableStartStatus::Accepted) {
            if (packQueue) {
                (void)operations.ReleaseLease(scratch);
            }
            if (context.directFailure != nullptr) *context.directFailure = status;
            context.result = MapImmediateActionPlayStatus(status);
            return false;
        }
    }

    const bool containsStream = std::any_of(leaves.begin(), leaves.begin() + materialized.leafCount,
        [](const auto& leaf) noexcept { return leaf.voice.streamed; });
    if (context.directRoot && containsStream && !scratch->initialForestPublication &&
        (program.mode == harken::ContainerModeV1::SequenceQueue ||
         program.mode == harken::ContainerModeV1::RandomQueue)) {
        scratch->initialForestPublication = true;
        scratch->initialNativeForestOwner = {engine.actionPlayStorage.IndexOf(scratch->storage),
            scratch->storage.generation};
        scratch->initialReadCutOwner = scratch->initialNativeForestOwner;
        context.initialNativeForestOwner = scratch->initialNativeForestOwner;
        context.initialForestReadCutOwner = &scratch->storage;
    }
    const std::uint64_t baseStartFrame =
        context.startFrame;
    std::uint64_t zeroWorkCompletionFrame = 0;
    if (!ResolveZeroWorkCompletionFrame(
            materialized, baseStartFrame, &zeroWorkCompletionFrame)) {
        if (packQueue) {
            (void)operations.ReleaseLease(scratch);
        }
        context.result = VN_CAPABILITY_UNAVAILABLE;
        return false;
    }
    const bool initialQueue =
        program.mode == harken::ContainerModeV1::RandomQueue ||
        program.mode == harken::ContainerModeV1::SequenceQueue;
    const bool pendingImmediateEntry = operations.AllowsSingleImmediateEntry() && !markerOnly &&
        (!hasContinuation || initialQueue) &&
        (program.mode == harken::ContainerModeV1::Random ||
         program.mode == harken::ContainerModeV1::Sequence || initialQueue) &&
        PendingImmediateOffsetsFit(engine, materialized);
    const harken::PlayableStartStatus preflight = markerOnly
        ? harken::PlayableStartStatus::Accepted
        : PreflightScheduleLeafStarts(
              engine, leaves.data(), materialized.leafCount,
              baseStartFrame, 0, pendingImmediateEntry);
    if (preflight != harken::PlayableStartStatus::Accepted) {
        if (context.directFailure != nullptr) *context.directFailure = preflight;
        context.result = MapImmediateActionPlayStatus(preflight);
        return false;
    }

    auto* row = engine.PrepareFreePlayableService();
    if (row == nullptr ||
        (!reusePreparedTree &&
         !operations.PrepareRoot(harken::PlayableKind::Container, context.playbackRequest, context.emitterOrigin, *scratch)) ||
        (reusePreparedTree && !scratch->instance.Valid())) {
        context.result = VN_NO_VOICE;
        return false;
    }
    harken::PlayableRootMetadata rootMetadata{};
    rootMetadata.projectId = packQueue
        ? scratch->packPlaybackView.ProjectId() : world.identity.projectId;
    rootMetadata.definitionKind = harken::PlayableKind::Container;
    rootMetadata.definitionStableId = root.stableId;
    rootMetadata.programSemanticFingerprint =
        root.expectedProgramSemanticFingerprint;
    rootMetadata.worldGeneration = packQueue
        ? scratch->packLease.compositeGeneration : world.generation;
    rootMetadata.invocationEmitter = context.emitter;
    rootMetadata.actionFiring =
        context.actionFiring;
    rootMetadata.actionExecutionOrdinal = planned.executionOrdinal;
    if (!reusePreparedTree &&
        !scratch->playableTreeExecutor.SetPreparedRootMetadata(
            engine.playableInstances, PreparedServiceMetadata(rootMetadata,
                engine.ResolvePlayableService(context.parentService)))) {
        scratch->playableTreeExecutor.Cancel(engine.playableInstances);
        context.result = VN_DEVICE_ERROR;
        return false;
    }
    if (!reusePreparedTree) {
        ObservePreparedContent(engine, scratch->playableTreeExecutor, scratch->instance.Handle(),
            packQueue ? MonitorContentFor(scratch->packPlaybackView, root) : MonitorContentFor(world, root));
    }
    if (!reusePreparedTree) {
        const auto loopLimit = packQueue
            ? ReadPlayableLoopCount(scratch->packPlaybackView, root.stableId)
            : ReadPlayableLoopCount(world, root.stableId);
        if (!scratch->playableTreeExecutor.PrepareContainer(
                engine.playableInstances, engine.containerPlayback,
                scratch->instance.Handle(), scratch->instance.ScheduleEpoch(),
                program.containerStableId, program.programSemanticFingerprint,
                static_cast<std::uint8_t>(program.mode), loopLimit)) {
            scratch->playableTreeExecutor.Cancel(engine.playableInstances);
            context.result = VN_NO_VOICE;
            return false;
        }
        const harken::PlayableKind childKind =
            selected.playable.kind == harken::PlayableKindV1::Track
                ? harken::PlayableKind::Track
                : harken::PlayableKind::Segment;
        if (!scratch->playableTreeExecutor.PrepareInstance(
                engine.playableInstances, childKind,
                scratch->instance.Handle())) {
            scratch->playableTreeExecutor.Cancel(engine.playableInstances);
            context.result = VN_NO_VOICE;
            return false;
        }
        const std::uint32_t childIndex =
            scratch->playableTreeExecutor.InstanceReservationCount() - 1u;
        const harken::PlayableInstanceHandle child =
            scratch->playableTreeExecutor.PreparedInstanceHandle(childIndex);
        ObservePreparedContent(engine, scratch->playableTreeExecutor, child, packQueue
            ? MonitorContentFor(scratch->packPlaybackView, selected.playable)
            : MonitorContentFor(world, selected.playable));
        for (std::uint32_t index = 0; index < materialized.leafCount;
             ++index) {
            if (!scratch->playableTreeExecutor.PrepareInstance(
                    engine.playableInstances, harken::PlayableKind::Sound,
                    child)) {
                scratch->playableTreeExecutor.Cancel(
                    engine.playableInstances);
                context.result = VN_NO_VOICE;
                return false;
            }
            const auto instance = scratch->playableTreeExecutor.PreparedInstanceHandle(
                scratch->playableTreeExecutor.InstanceReservationCount() - 1u);
            ObservePreparedContent(engine, scratch->playableTreeExecutor, instance, packQueue
                ? MonitorContentFor(scratch->packPlaybackView, leaves[index].leaf)
                : MonitorContentFor(world, leaves[index].leaf));
        }
    }

    if (!operations.PrepareService(engine, *row, scratch->instance.Handle(),
                                  scratch->instance.ScheduleEpoch(), nullptr, nullptr, &scratch->storage)) {
        (void)scratch->playableTreeExecutor.Cancel(engine.playableInstances);
        context.result = VN_NO_VOICE;
        return false;
    }
    scratch->authorityOwnerContext.service = row;
    const PlayableStorageBases bases =
        StorageBasesForRow(engine, *row);
    const std::size_t memberBase = bases.member;
    const std::size_t endpointBase = bases.endpoint;
    const std::size_t pairedBase = bases.paired;
    if (memberBase > UINT32_MAX ||
        memberBase + materialized.leafCount >
            engine.PlayableMemberCount() ||
        pairedBase + materialized.leafCount >
            engine.PlayablePairedCount()) {
        scratch->playableTreeExecutor.Cancel(engine.playableInstances);
        const auto reset = ResetPlayableStartRow(engine, *row);
        if (reset != PlayableStartResetResult::Released)
            engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
        context.result = reset == PlayableStartResetResult::Released
            ? VN_DEVICE_ERROR : VN_RUNTIME_RECREATE_REQUIRED;
        return false;
    }
    const harken::LogicCommitSequence currentSequence =
        engine.logicCommits.Current();
    if (currentSequence == UINT64_MAX) {
        scratch->playableTreeExecutor.Cancel(engine.playableInstances);
        if (ResetPlayableStartRow(engine, *row) !=
            PlayableStartResetResult::Released)
            engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
        context.result = VN_RUNTIME_RECREATE_REQUIRED;
        return false;
    }
    const harken::LogicCommitSequence provisionalSequence =
        operations.CommitSequence(currentSequence);
    row->actionPrepared = true;
    row->rootInstance = scratch->instance.Handle();
    row->Invocation().scheduleCallerSeed = context.callerSeed;
    row->Invocation().playbackRequest = context.playbackRequest;
    row->Invocation().emitterOrigin = context.emitterOrigin;
    row->Invocation().invocationEmitter = context.emitter;
    row->Invocation().actionFiring =
        context.actionFiring;
    if (!row->parentService.Valid())
        row->Invocation().actionExecutionOrdinal = planned.executionOrdinal;
    row->ticket = provisionalSequence;
    row->Invocation().projectId = rootMetadata.projectId;
    row->Invocation().worldGeneration = packQueue
        ? scratch->packLease.compositeGeneration
        : world.generation;
    row->root = root;
    row->containerLoopAuthorityKind = packQueue ? harken::PlayableExecutionAuthorityKind::Pack : context.worldAuthority;
    row->ContainerLoopWorld() = world;
    row->selectionCount = 1;
    row->selectedChildOrdinals[0] = selected.stableChildOrdinal;
    row->scheduleStorageBase = static_cast<std::uint32_t>(memberBase);
    row->scheduleLeafCount = materialized.leafCount;
    if (context.directRoot && markerOnly && scratch->playableTreeExecutor.InstanceReservationCount() != 0)
        row->activeLeafInstance = scratch->playableTreeExecutor.PreparedInstanceHandle(
            scratch->playableTreeExecutor.InstanceReservationCount() - 1u);
    row->QueuePayload().queueCurrentScheduleBase =
        static_cast<std::uint32_t>(memberBase);
    row->QueuePayload().queueCurrentScheduleLeafCount = materialized.leafCount;
    row->pendingImmediateEntry = pendingImmediateEntry;
    SetPendingImmediateEntryWork(engine, *row, pendingImmediateEntry || row->queueTimingPending);
    engine.SetPlayableServiceCohortRoot(*row, pendingImmediateEntry
        ? context.rootHandle : 0);
    SetQueueTimingPending(engine, *row, pendingImmediateEntry && initialQueue);
    if (row->queueTimingPending)
        row->queueInitialCohortEntryFrame = context.admittedImmediateFrame;
    row->pendingFutureCount = markerOnly ? 1u : materialized.leafCount;
    row->startFrame = markerOnly
        ? zeroWorkCompletionFrame
        : baseStartFrame + leaves[0].startOffsetFrames;
    row->hasZeroWorkCompletion = materialized.hasZeroWorkCompletion;
    row->zeroWorkCompletionFrame = zeroWorkCompletionFrame;
    row->runtimeProgram.generation = row->rootInstance;
    row->runtimeProgram.payloadCount = materialized.leafCount;
    row->schedule.ownerInstance = row->rootInstance;
    row->schedule.ownerInstanceScheduleEpoch =
        scratch->instance.ScheduleEpoch();
    row->schedule.transactionId = provisionalSequence;
    row->schedule.entryAnchorFrame = row->startFrame;
    row->schedule.eventCount = materialized.leafCount;
    row->schedule.runtimeProgram = {row->rootInstance,
                                    &row->runtimeProgram};
    scratch->row = row;
    operations.BindAttemptOrigin(*scratch);
    scratch->prepared = true;

    if (ownQueueLifecycle && !operations.CallPrepareImmediateActionQueueRoot(scratch, program, initial,
            resetInitial, hasContinuation, selected.stableChildOrdinal,
            selected.playable, queueOwner, queueOwnerEpoch)) {
        if (scratch->prepared) {
            (void)operations.Release(scratch);
        }
        return false;
    }
    row->QueueRandomSeed() = randomSeed;
    row->queueRandomSeedValid = randomQueue;
    if (scratch->initialForestPublication && initialQueue &&
        !ReserveInitialSourceAdmission(engine, *scratch, *row, baseStartFrame)) {
        context.result = VN_BACKPRESSURE;
        (void)operations.Release(scratch);
        return false;
    }
    hasContinuation = hasContinuation && !row->queueSignalOnlyNoOverlap;

    std::uint32_t currentEventCount = materialized.leafCount;
    if (context.scheduleTargetFade != nullptr) {
        for (std::uint32_t index = 0; index < materialized.leafCount; ++index) {
            if (baseStartFrame + leaves[index].startOffsetFrames < context.scheduleTargetFade->envelopeEndFrame)
                ++currentEventCount;
        }
    }
    row->runtimeProgram.payloadCount = currentEventCount;
    row->schedule.eventCount = currentEventCount;
    row->QueuePayload().queueCurrentProgramBank = ReserveQueueProgramBank(engine,
        {materialized.leafCount, currentEventCount});
    if (row->QueuePayload().queueCurrentProgramBank == nullptr) {
        context.queueProgramCapacityRefused = true;
        context.result = VN_BACKPRESSURE;
        (void)operations.Release(scratch);
        return false;
    }
    row->QueuePayload().queueCurrentPrograms = {0, materialized.leafCount};
    auto* const currentBank = row->QueuePayload().queueCurrentProgramBank;
    row->runtimeProgram.payloads = currentBank->payloads.data();
    row->schedule.events = currentBank->events.data();

    std::optional<PreparedImmediateQueueSuccessorSelection> retainedSuccessor;
    std::uint64_t preSourceComplete = 0;
    bool directCurrentCandidate = false;
    const bool observeOriginalDirect = ownQueueLifecycle && !reusePreparedTree &&
        !scratch->queueFutureExecution && hasContinuation && initialQueue &&
        row->pendingImmediateEntry && row->queueTimingPending &&
        scratch->instance.Valid() && scratch->instance.Handle() == row->ownerInstance &&
        scratch->instance.ScheduleEpoch() == row->ownerEpoch &&
        scratch->queueInstance.Valid() &&
        scratch->queueInstance.Token().slot == row->queueInstance.slot &&
        scratch->queueInstance.Token().generation == row->queueInstance.generation &&
        program.transitionProgramIndex == UINT32_MAX &&
        ObserveDirectDelayedCurrentBeforeSource(engine, leaves.data(),
            materialized.leafCount, baseStartFrame, materialized.hasZeroWorkCompletion,
            zeroWorkCompletionFrame, &preSourceComplete);
    if (observeOriginalDirect) {
        retainedSuccessor.emplace(engine);
        if (!retainedSuccessor->Resolve(engine, scratch, *row, program,
                initial, next, false, context.result, context.privateScheduleOwner)) {
            if (context.result == VN_OK) context.result = VN_BACKPRESSURE;
            (void)operations.Release(scratch);
            return false;
        }
        directCurrentCandidate = retainedSuccessor->leafCount == 1u &&
            retainedSuccessor->materialized.leaves[0].startOffsetFrames == 0u;
    }
    row->QueuePayload().queueInitialCurrentMemberIndices.fill(UINT16_MAX);
    row->QueuePayload().queueInitialCurrentDelayedArms.fill(harken::TimelineArmToken{});
    row->QueuePayload().queueInitialCurrentMemberLeafCount = 0u;
    row->QueuePayload().queueInitialCurrentDelayedCount = 0u;
    if (directCurrentCandidate) {
        if (!operations.CallPrepareInitialQueueEntryDecision(*scratch, *row, 1u)) {
            context.result = VN_BACKPRESSURE;
            (void)operations.Release(scratch);
            return false;
        }
        row->QueuePayload().queueInitialCurrentMemberLeafCount = materialized.leafCount;
        for (std::uint32_t leaf = 0; leaf < materialized.leafCount; ++leaf) {
            if (leaves[leaf].startOffsetFrames == 0u) continue;
            row->QueuePayload().queueInitialCurrentMemberIndices[leaf] =
                row->QueuePayload().queueInitialCurrentDelayedCount++;
        }
    }

    std::array<harken::KnownScheduleLeafV1,
               harken::kMaxKnownScheduleLeaves> knownLeaves{};
    std::uint64_t completionFrame = 0;
    bool variableAncestor = false;
    if (context.parentService.Valid() &&
        !ResolveScheduleVariableAncestor(engine, *row, &variableAncestor)) {
        context.result = VN_BACKPRESSURE;
        (void)operations.Release(scratch);
        return false;
    }
    // Native composite leaves keep their original Source resource owner
    // when observed by a VC or carrying the schedule target envelope.
    auto* const resourceService = (ownQueueLifecycle && initialQueue) || variableAncestor ||
        context.scheduleTargetFade != nullptr ? row : nullptr;
    if (!engine.PrepareNativeVoiceSide(*scratch, false, materialized.leafCount)) {
        context.result = VN_BACKPRESSURE;
        (void)operations.Release(scratch);
        return false;
    }
    harken::StableStoragePreparation relationBacking;
    if (!engine.PrepareMemberRelationWrite(materialized.leafCount, &relationBacking)) {
        context.result = VN_BACKPRESSURE;
        (void)operations.Release(scratch);
        return false;
    }
    const auto relationUse = relationBacking.Use();
    for (std::uint32_t index = 0; index < materialized.leafCount;
         ++index) {
        const std::size_t memberSlot = memberBase + index;
        const auto leafIndex = scratch->playableTreeExecutor.InstanceReservationCount() -
            materialized.leafCount + index;
        const auto leafInstance = scratch->playableTreeExecutor.PreparedInstanceHandle(leafIndex);
        const auto leafEpoch = scratch->playableTreeExecutor.PreparedInstanceEpoch(leafIndex);
        std::size_t physicalSlot = 0;
        if (!PreparePlayableMemberStorage(engine, *row, memberSlot,
                leafInstance, leafEpoch, &physicalSlot) || physicalSlot != memberSlot) {
            context.result = VN_NO_VOICE;
            (void)operations.Release(scratch);
            return false;
        }
        const std::size_t endpointSlot = endpointBase + index;
        const std::size_t pairedSlot = pairedBase + index;
        PreparedScheduleLeafStart& source = leaves[index];
        source.voice.target.programSemanticFingerprint =
            program.programSemanticFingerprint;
        source.voice.target.subjectId = source.leaf.stableId;
        source.voice.target.occurrenceOrdinal = source.occurrenceOrdinal;
        const std::uint64_t startFrame =
            baseStartFrame + source.startOffsetFrames;
        harken::OccurrenceToken* progressOccurrence = nullptr;
        harken::PlayableProgramKey completionProgram{};
        if (hasContinuation) {
            harken::OccurrenceKey occurrence{};
            occurrence.arrangingInstance = row->rootInstance;
            occurrence.clipId = source.leaf.stableId;
            occurrence.occurrenceOrdinal = source.occurrenceOrdinal;
            if (!engine.PrepareOriginalOccurrence(
                    occurrence,
                    &scratch->queueCurrentLeafOccurrences[index])) {
                context.result = VN_NO_VOICE;
                (void)operations.Release(scratch);
                return false;
            }
            scratch->queueCurrentLeafOccurrenceCount = index + 1u;
            scratch->queueCurrentLeafOccurrencesPrepared[index] = true;
            engine.MutablePlayableMember(memberSlot).occurrence =
                scratch->queueCurrentLeafOccurrences[index];
            progressOccurrence =
                &scratch->queueCurrentLeafOccurrences[index];
            completionProgram.kind = harken::PlayableKindV1::Sound;
            completionProgram.stableId = source.leaf.stableId;
            completionProgram.world =
                packQueue ? scratch->packLease.compositeGeneration
                          : world.generation;
            completionProgram.runtimeSemanticFingerprint =
                source.leaf.expectedProgramSemanticFingerprint;
        }
        const std::uint16_t initialMember = directCurrentCandidate
            ? row->QueuePayload().queueInitialCurrentMemberIndices[index]
            : static_cast<std::uint16_t>(UINT16_MAX);
        const auto initialParent = initialMember == UINT16_MAX
            ? harken::ParentAudioGroupRef{}
            : harken::ParentAudioGroupRef{row->initialQueueEntryDecision};
        ScopedActionVariableReadCut initialVariables{engine.variables};
        const bool captureVariables = !context.directRoot &&
            (row->pendingImmediateEntry || context.originalReadFrame.has_value()) &&
            !scratch->queueFutureExecution && (!reusePreparedTree || context.originalReadFrame.has_value()) &&
            source.voice.bindingCount != 0 &&
            (context.originalSingleIssue.Valid() || context.deferredChildIdentity.HasPreparation() || context.claimedResetOrder.Valid());
        if (captureVariables) {
            const bool captured = context.initialForestReadCutOwner != nullptr
                ? BorrowInitialForestReadCut(context, initialVariables)
                : context.claimedResetOrder.Valid()
                ? engine.variables.CaptureReadCut(context.emitter, context.ReadFrame(baseStartFrame),
                    context.claimedResetOrder.Sequence(), planned.executionOrdinal, &initialVariables.ref)
                : context.deferredParentFiring != 0
                ? engine.variables.CaptureActionReadCut(engine, context.emitter, context.ReadFrame(baseStartFrame),
                    context.deferredChildIdentity, planned.executionOrdinal, &initialVariables.ref,
                    row->pendingImmediateEntry)
                : engine.variables.CaptureActionReadCut(context.emitter, context.ReadFrame(baseStartFrame),
                    context.originalSingleIssue, planned.executionOrdinal, &initialVariables.ref,
                    row->pendingImmediateEntry);
            if (captured && context.initialForestReadCutOwner != nullptr)
                scratch->initialReadCutOwner = {engine.actionPlayStorage.IndexOf(*context.initialForestReadCutOwner),
                    context.initialForestReadCutOwner->generation};
            bool inputsReady = captured;
            const auto reader = engine.variables.ReadCutReader(initialVariables.ref);
            for (std::uint32_t binding = 0; inputsReady && binding < source.voice.bindingCount; ++binding) {
                float value = 0.0f;
                inputsReady = reader.Read(source.voice.bindings[binding].variableId, &value) !=
                    harken::VariableReadCutValueStatus::Failed;
            }
            const bool sourcesReady = inputsReady && (context.initialForestReadCutOwner != nullptr ||
                (context.claimedResetOrder.Valid()
                    ? engine.variables.PrepareReadCutSources(engine, initialVariables.ref)
                    : context.deferredParentFiring != 0
                    ? engine.variables.PrepareActionReadCutSources(engine, initialVariables.ref,
                        context.deferredChildIdentity)
                    : engine.variables.PrepareActionReadCutSources(engine, initialVariables.ref,
                        context.originalSingleIssue)));
            if (!sourcesReady || (context.initialForestReadCutOwner == nullptr && !row->pendingImmediateEntry &&
                    engine.variables.PublishReadCut(initialVariables.ref, context.ReadFrame(baseStartFrame)) ==
                        harken::VariableReadCutStatus::Failed)) {
                context.result = VN_BACKPRESSURE;
                (void)operations.Release(scratch);
                return false;
            }
        }
        harken::EngineActionPlayScratch::NativeVoiceSide::CapturedInput* captured = nullptr;
        const auto captureStatus = PrepareNativeVoiceCapture(engine, *scratch, false,
            index, source.voice, &captured);
        if (captureStatus != harken::PlayableStartStatus::Accepted) {
            if (context.directFailure != nullptr) *context.directFailure = captureStatus;
            context.result = MapImmediateActionPlayStatus(captureStatus);
            (void)operations.Release(scratch);
            return false;
        }
        harken::ParentAudioGroupRef admissionGroup{};
        std::uint16_t admissionMember = UINT16_MAX;
        bool queueAdmission = false;
        if (!ResolveContainerInitialAdmission(context, *scratch,
                resourceService != nullptr ? *resourceService : *row, initialParent, initialMember,
                &admissionGroup, &admissionMember, &queueAdmission)) {
            context.result = VN_INVALID_ARG;
            (void)operations.Release(scratch);
            return false;
        }
        const TimelineVoiceInstallResult installed =
            InstallTimelineVoiceStart(
                engine, captured->voice.Input(), leafInstance, startFrame,
                row->rootInstance, row->rootInstance, progressOccurrence,
                hasContinuation ? &completionProgram : nullptr, admissionGroup,
                admissionMember, nullptr, &scratch->voiceStarts[index], nullptr,
                resourceService,
                context.parentService.Valid() ? row : nullptr, row->pendingImmediateEntry,
                 ownQueueLifecycle && initialQueue && !reusePreparedTree &&
                     !scratch->queueFutureExecution && materialized.leafCount == 1 &&
                      row->pendingImmediateEntry,
                  context.allowImmediateLane && ownQueueLifecycle && initialQueue && !reusePreparedTree &&
                      !scratch->queueFutureExecution, false,
                captureVariables ? &initialVariables.ref : nullptr,
                {context.ReadFrame(baseStartFrame), provisionalSequence, planned.executionOrdinal}, true,
                row->pendingImmediateEntry
                    ? context.AuthoredOffset(startFrame, source.startOffsetFrames) : 0u,
                nullptr, TimelineVoiceInstallPublication::Default, nullptr, context.privateScheduleOwner);
        // Count retained native ownership before either post-Install failure.
        if (scratch->voiceStarts[index].prepared) scratch->voiceStartCount = index + 1u;
        if (installed.status != VN_OK ||
            (hasContinuation &&
             installed.completionPredictability !=
                 harken::CompletionPredictability::KnownFinite)) {
            context.result = installed.status != VN_OK
                ? installed.status
                : VN_CAPABILITY_UNAVAILABLE;
            (void)operations.Release(scratch);
            return false;
        }
        if (captureVariables && context.initialForestReadCutOwner == nullptr) {
            const bool transferred = engine.variables.TransferReadCutToTimelineUses(initialVariables.ref);
            assert(transferred);
            if (!transferred) {
                context.result = VN_BACKPRESSURE;
                (void)operations.Release(scratch);
                return false;
            }
            initialVariables.ref = {};
        }
        if (initialMember != UINT16_MAX)
            row->QueuePayload().queueInitialCurrentDelayedArms[initialMember] = installed.armToken;
        scratch->voiceStartCount = index + 1u;
        captured->Stage(engine.MutablePlayableMember(memberSlot).voice);
        engine.MutablePlayableMember(memberSlot).leaf = source.leaf;
        engine.MutablePlayableMember(memberSlot).arm = installed.armToken;
        engine.MutablePlayableMember(memberSlot).render =
            installed.renderHandle;
        engine.MutablePlayableMember(memberSlot).startFrame = startFrame;
        engine.MutablePlayableMember(memberSlot).release = installed.releaseObserver;
        engine.SetPlayableMemberSource(engine.MutablePlayableMember(memberSlot), installed.sourceTerminal);
        engine.MutablePlayableMember(memberSlot).monitorSelection = installed.monitorSelection;
        engine.RefreshPlayableMemberOnset(memberSlot);
        engine.MutablePlayableMember(memberSlot).postSourceTailFrames =
            installed.postSourceTailFrames;
        engine.MutablePlayableMember(memberSlot).nativeCompletion =
            installed.completionPredicate;
        harken::TimelineEventPayload payload{};
        payload.kind = harken::TimelineEventKind::Start;
        payload.target = source.voice.target;
        if (initialMember != UINT16_MAX || queueAdmission)
            payload.reserved |= harken::kTimelineEventTransientStartArm;
        harken::EventTemplate event{};
        event.frameOffsetFromEntry = static_cast<std::int64_t>(
            startFrame - row->startFrame);
        event.logicCommitSequence = provisionalSequence;
        event.executionOrdinal = planned.executionOrdinal;
        event.eventIndex = index;
        event.transactionOrdinal = planned.executionOrdinal;
        event.subeventPhase = 20;
        event.armToken = installed.armToken;
        harken::TimelineProgramView runtime{};
        runtime.generation = leafInstance;
        runtime.payloads = &payload;
        runtime.payloadCount = 1;
        harken::ProgramView schedule{};
        schedule.ownerInstance = row->rootInstance;
        schedule.ownerInstanceScheduleEpoch =
            scratch->instance.ScheduleEpoch();
        schedule.transactionId = provisionalSequence;
        schedule.entryAnchorFrame = row->startFrame;
        schedule.events = &event;
        schedule.eventCount = 1;
        schedule.runtimeProgram = {runtime.generation, &runtime};
        schedule.armToken = installed.armToken;
        if (currentBank != nullptr &&
            (RetainQueueProgramMemberAt(engine, *currentBank,
                currentBank->programCount, *row, memberSlot) == nullptr ||
             FreezeQueueProgramWithTargetFade(engine, *currentBank, schedule, context.scheduleTargetFade) == nullptr)) {
            context.queueProgramCapacityRefused = true;
            context.result = VN_BACKPRESSURE;
            (void)operations.Release(scratch);
            return false;
        }
        if (hasContinuation) {
            auto& known = knownLeaves[index];
            known.stableLeafOrdinal =
                materialized.leaves[index].stableLeafOrdinal;
            known.authoredOffset.domain =
                harken::AuthoredTimeDomainV1::SourceFrames;
            known.authoredOffset.numerator =
                static_cast<std::int64_t>(source.startOffsetFrames);
            known.authoredOffset.denominator = 1;
            known.occurrence =
                scratch->queueCurrentLeafOccurrences[index];
            known.renderGeneration = static_cast<std::uint32_t>(
                installed.renderHandle >> 32);
            known.absoluteLeafStartFrame = startFrame;
            known.predicate = installed.completionPredicate;
            completionFrame = std::max(
                completionFrame,
                installed.completionPredicate.
                    absoluteLogicalCompleteFrame);
        }
    }
    if (!markerOnly) {
        row->leaf = engine.ReadPlayableMember(memberBase).leaf;
        row->arm = engine.ReadPlayableMember(memberBase).arm;
        row->renderHandle =
            engine.ReadPlayableMember(memberBase).render;
        row->QueuePayload().queueCurrentTailFrames =
            scratch->voiceStarts[0].postSourceTailFrames;
        row->releaseObserver =
            engine.ReadPlayableMember(memberBase).release;
        row->monitorSelection = engine.ReadPlayableMember(memberBase).monitorSelection;
    } else {
        row->leaf = selected.playable;
        row->QueuePayload().queueCompletionFrame = zeroWorkCompletionFrame;
    }
    if (currentBank != nullptr && materialized.leafCount != 0 &&
        !FreezeQueueAggregate(*currentBank, row->schedule, 0, materialized.leafCount)) {
        context.queueProgramCapacityRefused = true;
        context.result = VN_BACKPRESSURE;
        (void)operations.Release(scratch);
        return false;
    }

    if (hasContinuation && !markerOnly) {
        if (engine.PrepareOriginalCompositeCompletion(
                scratch->queueCurrentOccurrence, 1,
                knownLeaves.data(), materialized.leafCount,
                engine.timelineOccurrences,
                &scratch->queueCurrentCompositeOwner, &scratch->queueCurrentOriginalComposite) !=
            harken::CompositeCompletionAcquireStatus::Ok) {
            context.result = VN_NO_VOICE;
            (void)operations.Release(scratch);
            return false;
        }
        scratch->queueCurrentCompositeOwnerPrepared = true;
        row->QueuePayload().queueCurrentCompositeOwner =
            scratch->queueCurrentCompositeOwner;
        row->QueuePayload().queueCompletionFrame = row->hasZeroWorkCompletion
            ? std::max(completionFrame, row->zeroWorkCompletionFrame)
            : completionFrame;
        for (std::uint32_t index = 0;
             index < materialized.leafCount; ++index) {
            harken::KnownScheduleLeafV1 bound{};
            if (!engine.compositeCompletionOwners.CapturePreparedLeaf(
                    scratch->queueCurrentCompositeOwner, index, &bound) ||
                !engine.BindOriginalCompositeLedgerPreparation(scratch->voiceStarts[index],
                    scratch->queueCurrentOriginalComposite, index)) {
                context.result = VN_NO_VOICE;
                (void)operations.Release(scratch);
                return false;
            }
            scratch->queueCompletionMutationCount = index + 1u;
            engine.MutablePlayableMember(memberBase + index).nativeCompletion =
                bound.predicate;
        }
        if (!engine.PrepareOriginalCompositeLeafCompletionCommits(scratch->queueCurrentOriginalComposite)) {
            context.result = VN_NO_VOICE;
            (void)operations.Release(scratch);
            return false;
        }
    }
    if (directCurrentCandidate && row->QueuePayload().queueCompletionFrame != preSourceComplete) {
        context.result = VN_CAPABILITY_UNAVAILABLE;
        (void)operations.Release(scratch);
        return false;
    }
    if (hasContinuation) {
        if (!operations.CallPrepareImmediateActionQueueContinuation(scratch, program, initial, next, nullptr,
                retainedSuccessor ? &*retainedSuccessor : nullptr)) {
            context.result = VN_BACKPRESSURE;
            (void)operations.Release(scratch);
            return false;
        }
    }

    if (!operations.RecordStep(*row)) {
            (void)operations.Release(scratch);
            context.result = VN_DEVICE_ERROR;
            return false;
        }
    return true;
}

} // namespace harken_api
