#pragma once

#include "../Engine.h"
#include "../HarkenApiInternal.h"
#include "../PlayableRuntime.h"
#include "../action/ActionAdmissionPlan.h"
#include "../action/ActionSelection.h"
#include "../action/ImmediatePlan.h"
#include "../control/VoiceControl.h"
#include "../playback/ChildHandoff.h"
#include "../playback/FrontierOwnership.h"
#include "../playback/InitialFrontier.h"
#include "../playback/PlaybackPreparation.h"
#include "../playback/PreparationContracts.h"
#include "../playback/StopCommands.h"
#include "../schedule/LeafPreparation.h"
#include "../schedule/MaterializedSchedule.h"
#include "CompositeQueueChild.h"
#include "CompositeSelection.h"
#include "ContainerEntry.h"
#include "ContainerSelection.h"
#include "ContainerTraversal.h"
#include "FrontierPath.h"
#include "MusicPlayback.h"
#include "NestedVariablePreparation.h"
#include "OrdinarySuccessor.h"
#include "PreparationContext.h"
#include "QueueContinuation.h"
#include "SingleLeafPreparation.h"
#include "TrackPlayback.h"
#include "TraversalPlan.h"
#include "VariableControlPlayback.h"
#include "VariableFrontier.h"
#include "VariableSelection.h"

namespace harken_api {

template <typename Operations>
bool PrepareContainerExecution(
    ContainerPreparationContext& context, Operations& operations,
    harken::EngineActionPlayScratch* scratch) noexcept {
    if (scratch == nullptr || context.engine == nullptr) {
        return false;
    }
    harken::Engine& engine = *context.engine;
    scratch->initialMediaWaitAllowed = context.initialMediaWaitAllowed;
    const auto& planned = context.entry;
    const auto containerLoopAuthorityKind = (scratch->packLeaseOwned || scratch->packLeaseBorrowed)
        ? harken::PlayableExecutionAuthorityKind::Pack
        : context.worldAuthority;
    harken::PlayableWorldViewV1 world{};
    if (!(scratch->packLeaseOwned || scratch->packLeaseBorrowed)) {
        world = context.world;
    }
    const auto resolveSharedChild =
        [&](const harken::PlayableRefV1& parent, std::uint32_t ordinal,
            const harken::ContainerProgramViewV3** program,
            const harken::ContainerChildProgramViewV2** child,
            harken::PlayableRefV1* canonicalParent = nullptr,
            harken::PlayableRefV1* canonicalChild = nullptr) noexcept {
        if ((scratch->packLeaseOwned || scratch->packLeaseBorrowed)) {
            return ResolveSharedContainerStep(
                harken::PlayableExecutionAuthority::Pack(
                    scratch->packPlaybackView),
                scratch->packPlaybackView, parent, ordinal, program, child,
                canonicalParent, canonicalChild);
        }
        return ResolveSharedContainerStep(
            context.WorldAuthority(), world, parent,
            ordinal, program, child, canonicalParent, canonicalChild);
    };
    const auto resolveSharedProgramChild =
        [&](const harken::ContainerProgramViewV3& program,
            std::uint32_t ordinal,
            const harken::ContainerChildProgramViewV2** child,
            harken::PlayableRefV1* canonicalChild = nullptr) noexcept {
        const auto authority = (scratch->packLeaseOwned || scratch->packLeaseBorrowed)
            ? harken::PlayableExecutionAuthority::Pack(
                  scratch->packPlaybackView)
            : context.WorldAuthority();
        return ResolveSharedContainerChild(
            authority, program, ordinal, child, canonicalChild);
    };
    const auto authority = (scratch->packLeaseOwned || scratch->packLeaseBorrowed)
        ? harken::PlayableExecutionAuthority::Pack(scratch->packPlaybackView)
        : context.WorldAuthority();
    harken::PlayableRefV1 root = context.root;
    const harken::ContainerProgramViewV3* rootProgram = nullptr;
    const bool rootProgramResolved = (scratch->packLeaseOwned || scratch->packLeaseBorrowed)
        ? ResolveSharedContainerProgram(
              authority, scratch->packPlaybackView, root, &rootProgram)
        : ResolveSharedContainerProgram(authority, world, root, &rootProgram);
    if (!rootProgramResolved || rootProgram == nullptr ||
        rootProgram->programSemanticFingerprint !=
            root.expectedProgramSemanticFingerprint) {
        if ((scratch->packLeaseOwned || scratch->packLeaseBorrowed)) {
            (void)operations.ReleaseLease(scratch);
            context.result = VN_BAD_PACK;
            return false;
        }
        context.result = VN_UNKNOWN_ID;
        return false;
    }
    if (!operations.BindSelection(*scratch, root,
            (scratch->packLeaseOwned || scratch->packLeaseBorrowed) ? scratch->packPlaybackView.CompositeGeneration() : world.generation,
            (scratch->packLeaseOwned || scratch->packLeaseBorrowed) ? scratch->packPlaybackView.WorldSemanticFingerprint() :
                world.identity.runtimeSemanticFingerprint)) {
        (void)operations.ReleaseLease(scratch);
        context.result = VN_REVISION_CONFLICT;
        return false;
    }
    const bool singleImmediate = operations.AllowsSingleImmediateEntry();
    const bool immediateBatch = !singleImmediate && context.allowImmediateLane && !context.materializingDeferred &&
        context.playCount > 1 && !context.stopCount && !context.variableWriteCount &&
        !context.selectionResetCount && !context.queueResetCount && !context.queueReplacementCount &&
        !context.entry.deferredFrame && harken::detail::HasTimelineWorker(engine);
    if ((singleImmediate || immediateBatch) && !context.nativeFixedSelection &&
        (rootProgram->mode == harken::ContainerModeV1::Random ||
         rootProgram->mode == harken::ContainerModeV1::Sequence)) {
        harken::SelectionMemoryKeyV1 key{};
        key.world = scratch->storage.initialSelection.identity.world;
        key.containerStableId = rootProgram->containerStableId;
        key.programSemanticFingerprint = rootProgram->programSemanticFingerprint;
        key.memoryScope = rootProgram->memoryScope;
        if (key.memoryScope == harken::MemoryScopeV1::Emitter) {
            key.emitterSlot = static_cast<std::uint32_t>(context.emitter);
            key.emitterGeneration = static_cast<std::uint32_t>(context.emitter >> 32);
        }
        // Multi-Play actions reserve all roots in one pass. Resolve conflicts
        // with later speculative choices before reserving the first root.
        if (immediateBatch) {
            auto pending = engine.selectionMemory.Snapshot(key).pendingCount;
            while (pending && YieldFutureSelection(engine, key, context.admittedImmediateFrame)) {
                const auto remaining = engine.selectionMemory.Snapshot(key).pendingCount;
                if (remaining >= pending) break;
                pending = remaining;
            }
        } else {
            std::array<const harken::ContainerProgramViewV3*, harken::kSelectionPathNodeCapacity> programs{};
            programs[0] = rootProgram;
            std::uint32_t programCount = 1;
            bool staticSoundTree = true;
            for (std::uint32_t index = 0; staticSoundTree && index < programCount; ++index) {
                const auto& program = *programs[index];
                if (program.children == nullptr && program.childCount != 0) { staticSoundTree = false; break; }
                for (std::uint32_t member = 0; staticSoundTree && member < program.childCount; ++member) {
                    const auto& playable = program.children[member].playable;
                    if (playable.kind == harken::PlayableKindV1::Sound) continue;
                    const harken::ContainerProgramViewV3* nested = nullptr;
                    const bool resolved = playable.kind == harken::PlayableKindV1::Container &&
                        ((scratch->packLeaseOwned || scratch->packLeaseBorrowed)
                            ? ResolveSharedContainerProgram(authority, scratch->packPlaybackView, playable, &nested)
                            : ResolveSharedContainerProgram(authority, world, playable, &nested));
                    if (!resolved || nested == nullptr ||
                        (nested->mode != harken::ContainerModeV1::Random &&
                         nested->mode != harken::ContainerModeV1::Sequence)) { staticSoundTree = false; break; }
                    if (std::find(programs.begin(), programs.begin() + programCount, nested) !=
                        programs.begin() + programCount) continue;
                    if (programCount == programs.size()) { staticSoundTree = false; break; }
                    programs[programCount++] = nested;
                }
            }
            // A shared pending predecessor changes when this real factory may commit.
            if (staticSoundTree && engine.selectionMemory.Snapshot(key).pendingCount != 0)
                scratch->storage.initialSelection.preparation.mode = harken::EngineSelectionPreparationMode::PendingInitial;
        }
    }
    if (!operations.AllowMode(rootProgram->mode)) return false;
    if (rootProgram->mode == harken::ContainerModeV1::VariableControl) {
        const bool packVariableControl = (scratch->packLeaseOwned || scratch->packLeaseBorrowed);
        bool pendingInitialSelectionCandidate = context.multiVariableControlPendingSelection;
        if (!context.materializingDeferred && planned.deferredFrame == 0 && context.playCount == 1 &&
            context.selectionResetCount == 0 && context.queueResetCount == 0) {
            std::array<const harken::ContainerProgramViewV3*, harken::kSelectionPathNodeCapacity> programs{};
            programs[0] = rootProgram;
            std::uint32_t count = 1;
            bool staticTree = true, hasSelection = false;
            for (std::uint32_t index = 0; staticTree && index < count; ++index) {
                const auto& program = *programs[index];
                if (program.children == nullptr && program.childCount != 0) { staticTree = false; break; }
                for (std::uint32_t member = 0; staticTree && member < program.childCount; ++member) {
                    const auto& playable = program.children[member].playable;
                    if (playable.kind != harken::PlayableKindV1::Container) continue;
                    const harken::ContainerProgramViewV3* nested = nullptr;
                    const bool resolved = (scratch->packLeaseOwned || scratch->packLeaseBorrowed)
                        ? ResolveSharedContainerProgram(authority, scratch->packPlaybackView, playable, &nested)
                        : ResolveSharedContainerProgram(authority, world, playable, &nested);
                    if (!resolved || nested == nullptr ||
                        (nested->mode != harken::ContainerModeV1::Random &&
                         nested->mode != harken::ContainerModeV1::Sequence)) { staticTree = false; break; }
                    hasSelection = true;
                    if (std::find(programs.begin(), programs.begin() + count, nested) != programs.begin() + count) continue;
                    if (count == programs.size()) { staticTree = false; break; }
                    programs[count++] = nested;
                }
            }
            pendingInitialSelectionCandidate = staticTree && hasSelection;
        }
        const auto failVariableControl = [&](VnResult result) noexcept {
            if ((scratch->packLeaseOwned || scratch->packLeaseBorrowed)) {
                (void)operations.ReleaseLease(scratch);
            }
            context.result = result;
            return false;
        };
        if (!operations.SealPrefix(*scratch, nullptr, 0))
            return failVariableControl(VN_REVISION_CONFLICT);
        SharedVariableControlDecisionPlan decision{};
        if (CollectSharedVariableControlInputs(*rootProgram, &decision) !=
            harken::GridEvaluationStatus::Ok) {
            return failVariableControl(VN_CAPABILITY_UNAVAILABLE);
        }
        if (!CheckDirectVariableControlInputs(context, decision)) return failVariableControl(context.result);
        if (!operations.PrepareVariables()) {
            if ((scratch->packLeaseOwned || scratch->packLeaseBorrowed)) {
                (void)operations.ReleaseLease(scratch);
            }
            return false;
        }
        std::array<float, 64> values{};
        const harken::LogicCommitSequence overlaySequence =
            operations.CommitSequence(engine.logicCommits.Current());
        std::uint64_t overlayFrame =
            planned.deferredFrame != 0
                ? planned.deferredFrame
                : ObserveVariableCall(engine).requestedEffectiveFrame;
        ScopedActionVariableReadCut initialVariables{engine.variables};
        const bool nativeScheduleBranches = (scratch->packLeaseOwned || scratch->packLeaseBorrowed)
            ? VariableControlHasDynamicScheduleChildren(engine, scratch->packPlaybackView, *rootProgram)
            : VariableControlHasDynamicScheduleChildren(engine, world, *rootProgram);
        const bool directInitialVariables = context.directRoot && !nativeScheduleBranches;
        const bool registeredLaneVariables = !nativeScheduleBranches && planned.deferredFrame == 0 &&
            (context.multiVariableControlImmediateLane ||
             context.initialVcUsesImmediateLane);
        bool pendingRegisteredVariables = registeredLaneVariables;
        const bool materializedVariables = context.materializingDeferred &&
            context.materializationSequence != 0 && planned.deferredFrame != 0 &&
            !context.deferredChildIdentity.HasPreparation();
        bool captureInitialVariables = !directInitialVariables && (planned.deferredFrame != 0 || registeredLaneVariables) &&
            (context.originalSingleIssue.Valid() || context.deferredChildIdentity.HasPreparation() || materializedVariables);
        if (captureInitialVariables) {
            const bool captured = materializedVariables
                ? engine.variables.CaptureReadCut(context.emitter, context.ReadFrame(overlayFrame), context.materializationSequence,
                    planned.executionOrdinal, &initialVariables.ref)
                : context.deferredParentFiring != 0
                ? engine.variables.CaptureActionReadCut(engine, context.emitter, context.ReadFrame(overlayFrame),
                    context.deferredChildIdentity, planned.executionOrdinal, &initialVariables.ref)
                : engine.variables.CaptureActionReadCut(context.emitter, context.ReadFrame(overlayFrame),
                    context.originalSingleIssue, planned.executionOrdinal, &initialVariables.ref,
                    pendingRegisteredVariables);
            if (!captured) return failVariableControl(VN_BACKPRESSURE);
        }
        harken::BankVersionToken bank{};
        if (directInitialVariables) {
            if (!engine.variables.CaptureCurrentBank(context.emitter, decision.variableIds.data(),
                    decision.variableCount, values.data(), &bank)) return failVariableControl(VN_BACKPRESSURE);
        } else if (captureInitialVariables) {
            if (!engine.variables.CaptureCurrentBank(context.emitter, nullptr, 0, nullptr, &bank))
                return failVariableControl(VN_BACKPRESSURE);
            const auto reader = engine.variables.ReadCutReader(initialVariables.ref);
            for (std::uint32_t input = 0; input < decision.variableCount; ++input)
                if (reader.Read(decision.variableIds[input], &values[input]) !=
                    harken::VariableReadCutValueStatus::Value) return failVariableControl(VN_BACKPRESSURE);
        } else if (planned.initialVcSelectionCached) {
            const auto generation = (scratch->packLeaseOwned || scratch->packLeaseBorrowed)
                ? scratch->packLease.compositeGeneration : world.generation;
            if (planned.initialVcSelectionPackAuthority != (scratch->packLeaseOwned || scratch->packLeaseBorrowed) ||
                planned.initialVcSelectionWorldGeneration != generation ||
                planned.initialVcSelectionFingerprint != rootProgram->programSemanticFingerprint ||
                planned.initialVcSelectionSequence != overlaySequence ||
                planned.initialVcSelectionExecutionOrdinal != planned.executionOrdinal ||
                planned.initialVcSelectionValueCount != decision.variableCount ||
                !planned.initialVcSelectionBank.Valid())
                return failVariableControl(VN_REVISION_CONFLICT);
            values = planned.initialVcSelectionValues;
            bank = planned.initialVcSelectionBank;
        } else if (!engine.variables.CaptureCurrentBankWithPreparedOverlay(
                context.emitter, decision.variableIds.data(),
                decision.variableCount, context.ReadFrame(overlayFrame),
                overlaySequence, planned.executionOrdinal, values.data(),
                &bank)) {
            return failVariableControl(VN_BACKPRESSURE);
        }
        const auto evaluateSelection = [&]() noexcept {
            context.ApplyDeferredVariables(decision.variableIds.data(), decision.variableCount, values.data());
            return (scratch->packLeaseOwned || scratch->packLeaseBorrowed)
                ? PrepareSharedVariableControlDecision(
                      engine, scratch->packPlaybackView, *rootProgram,
                      values.data(), decision.variableCount, &decision)
                : PrepareSharedVariableControlDecision(
                      engine, world, *rootProgram, values.data(),
                      decision.variableCount, &decision);
        };
        auto evaluation = evaluateSelection();
        if (evaluation != harken::GridEvaluationStatus::Ok) {
            return failVariableControl(
                evaluation == harken::GridEvaluationStatus::Capacity
                    ? VN_NO_VOICE
                    : VN_CAPABILITY_UNAVAILABLE);
        }
        const bool immediateLane = !scratch->storage.selectionProducer.Valid() &&
            !scratch->storage.musicSelection.enabled && !nativeScheduleBranches &&
            (context.multiVariableControlImmediateLane || context.initialVcUsesImmediateLane ||
             operations.EarlierWrites(*rootProgram, decision));
        if (pendingInitialSelectionCandidate && immediateLane)
            scratch->storage.initialSelection.preparation.mode =
                harken::EngineSelectionPreparationMode::PendingInitial;
        if (!pendingRegisteredVariables && planned.deferredFrame == 0 && immediateLane &&
            decision.discreteMatched && decision.weightCount != 0) {
            const auto* discrete = FindQueueChild(*rootProgram, decision.discrete.childStableOrdinal);
            const auto deterministic = [&context](const auto* child) noexcept {
                return child != nullptr && (child->playable.kind == harken::PlayableKindV1::Sound ||
                    child->playable.kind == harken::PlayableKindV1::Track ||
                    child->playable.kind == harken::PlayableKindV1::Segment ||
                    (context.multiVariableControlImmediateLane &&
                     child->playable.kind == harken::PlayableKindV1::Container));
            };
            if (scratch->storage.initialSelection.preparation.mode ==
                harken::EngineSelectionPreparationMode::PendingInitial) {
                pendingRegisteredVariables = true;
            } else {
                pendingRegisteredVariables = deterministic(discrete);
                for (std::uint32_t weight = 0; weight < decision.weightCount && pendingRegisteredVariables; ++weight)
                    pendingRegisteredVariables = deterministic(
                        FindQueueChild(*rootProgram, decision.weights[weight].childStableOrdinal));
            }
        }
        if (!directInitialVariables && !immediateLane && !captureInitialVariables &&
            (context.originalSingleIssue.Valid() || context.deferredChildIdentity.HasPreparation() || context.claimedResetOrder.Valid())) {
            // Fixed starts share the actual admitted read cut with their leaf bindings.
            overlayFrame = context.startFrame;
            const bool captured = context.claimedResetOrder.Valid()
                ? engine.variables.CaptureReadCut(context.emitter, context.ReadFrame(overlayFrame),
                    context.claimedResetOrder.Sequence(), planned.executionOrdinal, &initialVariables.ref)
                : context.deferredParentFiring != 0
                ? engine.variables.CaptureActionReadCut(engine, context.emitter, context.ReadFrame(overlayFrame),
                    context.deferredChildIdentity, planned.executionOrdinal, &initialVariables.ref)
                : engine.variables.CaptureActionReadCut(context.emitter, context.ReadFrame(overlayFrame),
                    context.originalSingleIssue, planned.executionOrdinal, &initialVariables.ref);
            if (!captured) return failVariableControl(VN_BACKPRESSURE);
            captureInitialVariables = true;
            const auto reader = engine.variables.ReadCutReader(initialVariables.ref);
            for (std::uint32_t input = 0; input < decision.variableCount; ++input)
                if (reader.Read(decision.variableIds[input], &values[input]) !=
                    harken::VariableReadCutValueStatus::Value) return failVariableControl(VN_BACKPRESSURE);
            evaluation = evaluateSelection();
            if (evaluation != harken::GridEvaluationStatus::Ok)
                return failVariableControl(evaluation == harken::GridEvaluationStatus::Capacity
                    ? VN_NO_VOICE : VN_CAPABILITY_UNAVAILABLE);
        }
        if (pendingRegisteredVariables) {
            if (!captureInitialVariables && !engine.variables.CaptureActionReadCut(context.emitter, context.ReadFrame(overlayFrame),
                    context.originalSingleIssue, planned.executionOrdinal, &initialVariables.ref, true))
                return failVariableControl(VN_BACKPRESSURE);
            captureInitialVariables = true;
            const auto reader = engine.variables.ReadCutReader(initialVariables.ref);
            for (std::uint32_t input = 0; input < decision.variableCount; ++input)
                if (reader.Read(decision.variableIds[input], &values[input]) !=
                    harken::VariableReadCutValueStatus::Value) return failVariableControl(VN_BACKPRESSURE);
            evaluation = evaluateSelection();
            if (evaluation != harken::GridEvaluationStatus::Ok)
                return failVariableControl(evaluation == harken::GridEvaluationStatus::Capacity
                    ? VN_NO_VOICE : VN_CAPABILITY_UNAVAILABLE);
        }
        const harken::DiscreteGridSelection* selectedPtr =
            decision.discreteMatched ? &decision.discrete : nullptr;
        harken::PlayableStartRequest request{};
        request.playbackRequest = context.playbackRequest;
        request.emitterOrigin = context.emitterOrigin;
        request.root = root;
        request.emitter = context.emitter;
        request.callerSeed = context.callerSeed;
        harken::PlayableRootMetadata metadata{};
        metadata.projectId = (scratch->packLeaseOwned || scratch->packLeaseBorrowed)
            ? scratch->packPlaybackView.ProjectId() : world.identity.projectId;
        metadata.definitionKind = harken::PlayableKind::Container;
        metadata.definitionStableId = root.stableId;
        metadata.programSemanticFingerprint =
            root.expectedProgramSemanticFingerprint;
        metadata.worldGeneration = (scratch->packLeaseOwned || scratch->packLeaseBorrowed)
            ? scratch->packLease.compositeGeneration : world.generation;
        metadata.invocationEmitter = context.emitter;
        metadata.actionFiring =
            context.actionFiring;
        metadata.actionExecutionOrdinal = planned.executionOrdinal;
        const harken::LogicCommitSequence currentSequence =
            engine.logicCommits.Current();
        if (currentSequence == UINT64_MAX) {
            return failVariableControl(VN_RUNTIME_RECREATE_REQUIRED);
        }
        auto* row = engine.PrepareFreePlayableService();
        if (row == nullptr) {
            return failVariableControl(VN_NO_VOICE);
        }
        if (captureInitialVariables) {
            if (scratch->storage.initialVariableCut.Valid() ||
                scratch->storage.initialVariableService != nullptr) return failVariableControl(VN_DEVICE_ERROR);
            scratch->storage.initialVariableService = &engine.variables;
            scratch->storage.initialVariableCut = std::exchange(initialVariables.ref, {});
            if (scratch->initialNativeForestOwner.Valid())
                scratch->initialReadCutOwner = {engine.actionPlayStorage.IndexOf(scratch->storage), scratch->storage.generation};
        }
        const harken::PlayableStartResult prepared = packVariableControl
            ? operations.PrepareVariableInitial(
                  engine, scratch->packPlaybackView, scratch->packLease,
                  request, *rootProgram, selectedPtr,
                  decision.weights.data(), decision.weightCount, bank, *row,
                  operations.CommitSequence(currentSequence), metadata,
                  scratch, context.startFrame,
                  immediateLane,
                  captureInitialVariables ? &scratch->storage.initialVariableCut : nullptr,
                  harken::VariablePlaybackOrder{context.ReadFrame(overlayFrame), overlaySequence, planned.executionOrdinal})
            : operations.PrepareVariableInitial(
                  engine, world, request, *rootProgram, selectedPtr,
                  decision.weights.data(), decision.weightCount, bank, *row,
                  operations.CommitSequence(currentSequence), metadata,
                  scratch, context.startFrame,
                  immediateLane,
                  captureInitialVariables ? &scratch->storage.initialVariableCut : nullptr,
                  harken::VariablePlaybackOrder{context.ReadFrame(overlayFrame), overlaySequence, planned.executionOrdinal});
        if (prepared.status != harken::PlayableStartStatus::Accepted) {
            if ((scratch->packLeaseOwned || scratch->packLeaseBorrowed)) {
                (void)operations.ReleaseLease(scratch);
            }
            if (context.directFailure != nullptr) *context.directFailure = prepared.status;
            context.result = MapImmediateActionPlayStatus(prepared.status);
            return false;
        }
        operations.BindAttemptOrigin(*scratch);
        scratch->row->Invocation().actionFiring = metadata.actionFiring;
        if (!scratch->row->parentService.Valid())
            scratch->row->Invocation().actionExecutionOrdinal = planned.executionOrdinal;
        if (captureInitialVariables && !pendingRegisteredVariables) {
            auto& initialCut = scratch->storage.initialVariableCut;
            const bool sourcesReady = materializedVariables || context.claimedResetOrder.Valid()
                ? engine.variables.PrepareReadCutSources(engine, initialCut)
                : context.deferredParentFiring != 0
                ? engine.variables.PrepareActionReadCutSources(engine, initialCut, context.deferredChildIdentity)
                : engine.variables.PrepareActionReadCutSources(engine, initialCut, context.originalSingleIssue);
            const bool published = sourcesReady && engine.variables.PublishReadCut(initialCut, context.ReadFrame(overlayFrame)) !=
                harken::VariableReadCutStatus::Failed;
            if (!published) {
                (void)operations.Release(scratch);
                context.result = VN_BACKPRESSURE;
                return false;
            }
        }
        if (!operations.CallPromoteInitialVariableControlQueuesToLane(*scratch, metadata.actionFiring)) {
            (void)operations.Release(scratch);
            context.result = VN_DEVICE_ERROR;
            return false;
        }
        if (!operations.RecordStep(*scratch->row)) {
                (void)operations.Release(scratch);
                context.result = VN_DEVICE_ERROR;
                return false;
            }
        return true;
    }
    if (rootProgram->mode == harken::ContainerModeV1::SequenceQueue ||
        rootProgram->mode == harken::ContainerModeV1::RandomQueue) {
        const harken::LogicCommitSequence currentSequence =
            engine.logicCommits.Current();
        if (currentSequence == UINT64_MAX) {
            context.result = VN_RUNTIME_RECREATE_REQUIRED;
engine.RequireRecreation(VN_RUNTIME_FAULT_GENERATION_EXHAUSTED);
            return false;
        }
        SharedInitialFrontier& queueFrontier = g_actionQueueFrontier;
        std::memset(&queueFrontier, 0, sizeof(queueFrontier));
        queueFrontier.status = SharedInitialFrontierStatus::CapabilityUnavailable;
        const SharedInitialFrontierRequest frontierRequest{
            {(scratch->packLeaseOwned || scratch->packLeaseBorrowed)
                 ? scratch->packLease.compositeGeneration
                 : world.generation,
             (scratch->packLeaseOwned || scratch->packLeaseBorrowed)
                 ? scratch->packPlaybackView.WorldSemanticFingerprint()
                 : world.identity.runtimeSemanticFingerprint,
             root.stableId, context.emitter,
             context.callerSeed,
             operations.CommitSequence(currentSequence)},
            nullptr, 0, engine.config.mixRate.SampleRate(),
            engine.config.maxKnownScheduleLeaves,
            harken::WorldCapacitySummaryV1{}.maxTrackSegmentScheduleDepth,
            context.sourceOffsetFrames != 0 || context.endFrame == UINT64_MAX ? UINT64_MAX :
                context.endFrame > context.startFrame ? context.endFrame - context.startFrame : 0, &context, scratch};
        const SharedInitialFrontierStatus frontierStatus =
            (scratch->packLeaseOwned || scratch->packLeaseBorrowed)
                ? PrepareSharedInitialFrontier(
                      engine, scratch->packPlaybackView, root, rootProgram,
                      nullptr, frontierRequest, &queueFrontier)
                : PrepareSharedInitialFrontier(
                      engine, world, root, rootProgram, nullptr,
                      frontierRequest, &queueFrontier);
        const auto* positionOwner = MusicQueuePositionOwner(engine, *scratch);
        if (frontierStatus == SharedInitialFrontierStatus::Ok && (context.sourceOffsetFrames != 0 || context.musicQueueExhausted) &&
            positionOwner != nullptr && !positionOwner->storage.musicQueuePositions.empty() && queueFrontier.current.kind == harken::PlayableKindV1::Sound &&
            queueFrontier.queue.frontier.status != harken::QueueSequenceStepStatus::Successor) {
            ContainerMixedTerminalRequest request{};
            request.outerRoot = root;
            request.terminal = queueFrontier.current;
            request.count = 1;
            request.ordinals[0] = queueFrontier.queue.frontier.initial.currentChildOrdinal;
            request.path[0] = MakeContainerSelectionPathNode(rootProgram->containerStableId, request.ordinals[0]);
            request.parentProgram = rootProgram;
            request.authoredChild = queueFrontier.authoredChild;
            if (PrepareContainerMixedScheduleTerminal(context, *scratch, request) != ContainerMixedTerminalResult::Prepared)
                return false;
            operations.BindAttemptOrigin(*scratch);
            return scratch->row != nullptr && operations.RecordStep(*scratch->row);
        }
        const bool delegateContainer = DelegatesInitialQueueChild(context, *scratch, queueFrontier, rootProgram);
        if (UsesInitialScheduleTerminal(*scratch, queueFrontier) || delegateContainer) {
            const auto mixed = TryPrepareContainerMixedTerminal(context, *scratch, root,
                queueFrontier, nullptr, 0, rootProgram, queueFrontier.authoredChild, delegateContainer);
            if (mixed == ContainerMixedTerminalResult::Prepared) {
                operations.BindAttemptOrigin(*scratch);
                if (scratch->row != nullptr && operations.RecordStep(*scratch->row)) return true;
                (void)operations.Release(scratch);
                return false;
            }
            if (mixed == ContainerMixedTerminalResult::Failed) {
                (void)operations.Release(scratch);
                return false;
            }
        }
        const bool markerOnlyFrontier =
            frontierStatus == SharedInitialFrontierStatus::ZeroWork &&
            queueFrontier.schedule.leafCount == 0 &&
            queueFrontier.schedule.hasZeroWorkCompletion;
        if ((frontierStatus != SharedInitialFrontierStatus::Ok &&
             !markerOnlyFrontier) ||
            queueFrontier.authoredChild == nullptr) {
            if (frontierStatus ==
                SharedInitialFrontierStatus::RuntimeRecreateRequired) {
                context.result = VN_RUNTIME_RECREATE_REQUIRED;
engine.RequireRecreation(queueFrontier.queue.failureCategory);
            } else if (frontierStatus ==
                       SharedInitialFrontierStatus::Capacity) {
                context.result = VN_NO_VOICE;
            } else {
                context.result = VN_CAPABILITY_UNAVAILABLE;
            }
            return false;
        }
        harken::PlayableRefV1 staticTerminal{};
        // The wrapper itself has no timing hint. For a fixed one-shot path,
        // let the real Sound supply its completion and keep every parent link.
        const bool staticQueueSound = !context.parentService.Valid() &&
            queueFrontier.queue.frontier.status == harken::QueueSequenceStepStatus::Successor &&
            rootProgram->transitionProgramIndex == UINT32_MAX &&
            queueFrontier.authoredChild != nullptr &&
            queueFrontier.authoredChild->playable.kind == harken::PlayableKindV1::Container &&
            ((scratch->packLeaseOwned || scratch->packLeaseBorrowed)
                ? ResolveStaticQueueChildTerminal(scratch->packPlaybackView, queueFrontier.authoredChild->playable, &staticTerminal)
                : ResolveStaticQueueChildTerminal(world, queueFrontier.authoredChild->playable, &staticTerminal)) &&
            staticTerminal.kind == harken::PlayableKindV1::Sound;
        if (staticQueueSound) queueFrontier.signalOnlyNoOverlap = false;
        if (!AdmitDirectQueueFrontier(context, *scratch, queueFrontier)) return false;
        const bool randomQueue = queueFrontier.queue.randomQueue;
        const auto& randomSeed = queueFrontier.queue.randomSeed;
        const auto& initial = queueFrontier.queue.frontier.initial;
        const auto& resetInitial =
            queueFrontier.queue.frontier.resetInitial;
        const auto& next = queueFrontier.queue.frontier.next;
        const auto* selected = queueFrontier.authoredChild;
        const auto step = queueFrontier.queue.frontier.status;
        if (selected != nullptr &&
            selected->playable.kind == harken::PlayableKindV1::Container) {
            // Queue ownership stays on the root queue instance while the
            // selected Container is materialized as a normal child subtree.
            // Nested Random/Sequence decisions are prepared into the same
            // action transaction; the queue row is installed below against
            // the resolved leaf so its continuation remains authoritative.
            std::array<std::uint32_t, harken::kSelectionPathNodeCapacity>
                nestedOrdinals{};
        std::array<harken::SelectionPathNodeV1,
                       harken::kSelectionPathNodeCapacity>
                nestedPath{};
            std::uint32_t nestedCount = 1;
            const harken::ContainerProgramViewV3* nestedQueueProgram = nullptr;
            harken::EffectiveQueueState nestedQueueInitial{};
            harken::EffectiveQueueState nestedQueueResetInitial{};
            harken::EffectiveQueueState nestedQueueNext{};
            harken::RandomQueueSeedContext nestedQueueSeed{};
            bool nestedQueueRandom = false;
            bool nestedQueueHasContinuation = false;
            std::uint32_t nestedQueueCurrentOrdinal = 0;
            std::unique_ptr<SharedInitialFrontier> nestedQueueFrontierStorage(
                new (std::nothrow) SharedInitialFrontier{});
            if (!nestedQueueFrontierStorage) {
                harken::detail::RecordLogicAllocFailure(harken::detail::LogicAllocSite::FrontierOwnerLedgerStorage);
                context.result = VN_BACKPRESSURE;
                (void)operations.Release(scratch);
                return false;
            }
            auto& nestedQueueFrontier = *nestedQueueFrontierStorage;
            const harken::ContainerChildProgramViewV2*
                nestedTerminalAuthoredChild = selected;
            nestedOrdinals[0] = selected->stableChildOrdinal;
            nestedPath[0] = MakeContainerSelectionPathNode(
                rootProgram->containerStableId,
                selected->stableChildOrdinal);
            harken::PlayableRefV1 nestedCurrent = selected->playable;
            std::uint32_t nestedOccurrenceOrdinal =
                selected->stableChildOrdinal;
            const auto failNestedTraversal = [&](VnResult failure) noexcept {
                context.result = failure;
                (void)operations.Release(scratch);
            };
            const auto makeNestedTraversalRequest =
                [&](ContainerTraversalRequest* requestOut) noexcept {
                if (requestOut == nullptr ||
                    nestedCount >= nestedOrdinals.size() ||
                    operations.SelectionCount(*scratch) >=
                        scratch->selectionPlays.size()) {
                    context.result = VN_BACKPRESSURE;
                    (void)operations.Release(scratch);
                    return false;
                }
                *requestOut = {
                    scratch->storage.initialSelection.identity.world,
                    scratch->storage.initialSelection.identity.worldSemanticFingerprint,
                    scratch->storage.initialSelection.identity.rootStableId, context.emitter,
                    scratch->storage.initialSelection.identity.callerSeed,
                    scratch->storage.initialSelection.identity.acceptedPostOrdinal,
                    nestedCount, nestedPath.data(),
                    nestedOccurrenceOrdinal,
                    scratch->storage.initialSelection.identity.ticket,
                    scratch->storage.initialSelection.identity.eventBegin + operations.SelectionCount(*scratch),
                    scratch->storage.initialSelection.executeFrame, 0,
                    ContainerTraversalOwnership::PreparedToken, nullptr,
                    &scratch->selectionPlays[operations.SelectionCount(*scratch)], scratch->storage.initialSelection.preparation,
                    &scratch->storage.initialSelection.materializedOrdinals[operations.SelectionCount(*scratch)]};
                return operations.DecorateTraversal(*requestOut) &&
                    DecorateSelectionProducerRequest(engine, *scratch, *requestOut);
            };
            const auto handleNestedTraversalFailure =
                [&](const ContainerTraversalStep& traversal) noexcept {
                RecordDirectTraversalFailure(context, traversal);
                failNestedTraversal(
                    traversal.status ==
                            ContainerTraversalStatus::SelectionFailed
                        ? VN_BACKPRESSURE
                        : traversal.status ==
                                  ContainerTraversalStatus::ChildResolutionFailed
                            ? VN_BAD_CURRENT_WORLD
                            : VN_CAPABILITY_UNAVAILABLE);
            };
            const auto handleNestedSelection =
                [&](const ContainerTraversalStep& traversal) noexcept {
                if (scratch->storage.selectionProducer.Valid() || scratch->storage.musicSelection.enabled) {
                    auto* producer = ResolveSelectionProducer(engine, *scratch);
                    if (producer == nullptr) return ContainerTraversalDirective::Fail;
                    ++producer->storage.musicSelection.count;
                } else if (!operations.AcceptSelection(*scratch)) {
                    failNestedTraversal(VN_BACKPRESSURE);
                    return ContainerTraversalDirective::Fail;
                }
                nestedOrdinals[nestedCount] =
                    traversal.selectedChildOrdinal;
                nestedPath[nestedCount] = traversal.pathNode;
                ++nestedCount;
                nestedCurrent = traversal.canonicalChild;
                nestedTerminalAuthoredChild = traversal.child;
                nestedOccurrenceOrdinal =
                    traversal.selectedChildOrdinal;
                return ContainerTraversalDirective::Advance;
            };
            bool nestedMixedPrepared = false;
            const auto handleNestedQueue =
                [&](const ContainerTraversalStep& traversal) noexcept {
                if (traversal.program == nullptr || !operations.AllowMode(traversal.program->mode))
                    return ContainerTraversalDirective::Fail;
                if (traversal.program == nullptr) {
                    failNestedTraversal(VN_CAPABILITY_UNAVAILABLE);
                    return ContainerTraversalDirective::Fail;
                }
                const std::uint32_t prefixCount = nestedCount;
                const SharedInitialFrontierRequest nestedFrontierRequest{
                    {(scratch->packLeaseOwned || scratch->packLeaseBorrowed)
                         ? scratch->packLease.compositeGeneration
                         : world.generation,
                     (scratch->packLeaseOwned || scratch->packLeaseBorrowed)
                         ? scratch->packPlaybackView.WorldSemanticFingerprint()
                         : world.identity.runtimeSemanticFingerprint,
                     root.stableId, context.emitter,
                     context.callerSeed,
                     operations.CommitSequence(currentSequence)},
                    nestedOrdinals.data(), prefixCount,
                    engine.config.mixRate.SampleRate(),
                    engine.config.maxKnownScheduleLeaves,
                    harken::WorldCapacitySummaryV1{}
                        .maxTrackSegmentScheduleDepth,
            context.sourceOffsetFrames != 0 || context.endFrame == UINT64_MAX ? UINT64_MAX :
                context.endFrame > context.startFrame ? context.endFrame - context.startFrame : 0, &context, scratch};
                const SharedInitialFrontierStatus nestedStatus =
                    (scratch->packLeaseOwned || scratch->packLeaseBorrowed)
                        ? PrepareSharedInitialFrontier(
                              engine, scratch->packPlaybackView,
                              traversal.canonicalParent, traversal.program,
                              nullptr, nestedFrontierRequest,
                              &nestedQueueFrontier)
                        : PrepareSharedInitialFrontier(
                              engine, world, traversal.canonicalParent,
                              traversal.program, nullptr,
                              nestedFrontierRequest, &nestedQueueFrontier);
                const bool delegateContainer = DelegatesInitialQueueChild(context, *scratch, nestedQueueFrontier, traversal.program);
                if (UsesInitialScheduleTerminal(*scratch, nestedQueueFrontier) || delegateContainer) {
                    const auto mixed = TryPrepareContainerMixedTerminal(context, *scratch, root,
                        nestedQueueFrontier, nestedPath.data(), nestedCount, traversal.program,
                        nestedQueueFrontier.authoredChild, delegateContainer);
                    if (mixed == ContainerMixedTerminalResult::Prepared) {
                        operations.BindAttemptOrigin(*scratch);
                        if (scratch->row == nullptr || !operations.RecordStep(*scratch->row)) {
                            failNestedTraversal(VN_DEVICE_ERROR);
                            return ContainerTraversalDirective::Fail;
                        }
                        nestedMixedPrepared = true;
                        return ContainerTraversalDirective::Stop;
                    }
                    if (mixed == ContainerMixedTerminalResult::Failed) {
                        (void)operations.Release(scratch);
                        return ContainerTraversalDirective::Fail;
                    }
                }
                const bool nestedMarker = nestedStatus == SharedInitialFrontierStatus::ZeroWork &&
                    nestedQueueFrontier.schedule.hasZeroWorkCompletion;
                if ((nestedStatus != SharedInitialFrontierStatus::Ok && !nestedMarker) ||
                    nestedQueueFrontier.authoredChild == nullptr) {
                    if (nestedStatus == SharedInitialFrontierStatus::
                                            RuntimeRecreateRequired) {
engine.RequireRecreation(nestedQueueFrontier.queue.failureCategory);
                        failNestedTraversal(VN_RUNTIME_RECREATE_REQUIRED);
                    } else if (nestedStatus ==
                               SharedInitialFrontierStatus::Capacity) {
                        failNestedTraversal(VN_NO_VOICE);
                    } else {
                        failNestedTraversal(VN_CAPABILITY_UNAVAILABLE);
                    }
                    return ContainerTraversalDirective::Fail;
                }
                if (!AdmitDirectQueueFrontier(context, *scratch, nestedQueueFrontier)) {
                    (void)operations.Release(scratch);
                    return ContainerTraversalDirective::Fail;
                }
                nestedQueueProgram = traversal.program;
                nestedQueueInitial =
                    nestedQueueFrontier.queue.frontier.initial;
                nestedQueueResetInitial =
                    nestedQueueFrontier.queue.frontier.resetInitial;
                nestedQueueNext = nestedQueueFrontier.queue.frontier.next;
                nestedQueueSeed = nestedQueueFrontier.queue.randomSeed;
                nestedQueueRandom = nestedQueueFrontier.queue.randomQueue;
                nestedQueueHasContinuation =
                    nestedQueueFrontier.queue.frontier.status ==
                    harken::QueueSequenceStepStatus::Successor;
                nestedQueueCurrentOrdinal =
                    nestedQueueFrontier.queue.frontier.initial
                        .currentChildOrdinal;
                nestedPath[prefixCount] = MakeContainerSelectionPathNode(
                    traversal.program->containerStableId,
                    nestedQueueCurrentOrdinal);
                std::copy_n(nestedQueueFrontier.selectedOrdinals.begin(),
                            nestedQueueFrontier.selectionCount,
                            nestedOrdinals.begin());
                nestedCount = nestedQueueFrontier.selectionCount;
                nestedTerminalAuthoredChild =
                    nestedQueueFrontier.authoredChild;
                nestedCurrent = nestedQueueFrontier.current;
                nestedOccurrenceOrdinal = nestedQueueCurrentOrdinal;
                return ContainerTraversalDirective::Advance;
            };
            const auto handleNestedVariableControl =
                [&](const ContainerTraversalStep&) noexcept {
                return ContainerTraversalDirective::Stop;
            };
            const auto driveNestedTraversal = [&](const auto& view) noexcept {
                return DriveSharedContainerTraversal(
                    engine, authority, view, &nestedCurrent,
                    makeNestedTraversalRequest, handleNestedTraversalFailure,
                    handleNestedSelection, handleNestedQueue,
                    handleNestedVariableControl);
            };
            if (!((scratch->packLeaseOwned || scratch->packLeaseBorrowed)
                      ? driveNestedTraversal(scratch->packPlaybackView)
                      : driveNestedTraversal(world))) {
                return false;
            }
            if (nestedMixedPrepared) return true;
            if (nestedCurrent.kind == harken::PlayableKindV1::Container) {
                const harken::ContainerProgramViewV3* nestedControl = nullptr;
                const bool resolved = (scratch->packLeaseOwned || scratch->packLeaseBorrowed)
                    ? ResolveSharedContainerProgram(authority, scratch->packPlaybackView, nestedCurrent, &nestedControl)
                    : ResolveSharedContainerProgram(authority, world, nestedCurrent, &nestedControl);
                if (!resolved || nestedControl == nullptr || nestedControl->mode != harken::ContainerModeV1::VariableControl)
                    return false;
                return (scratch->packLeaseOwned || scratch->packLeaseBorrowed)
                    ? PrepareContainerNestedVariableControl(context, operations, scratch,
                        root, nestedCurrent, *nestedControl, scratch->packPlaybackView, nestedPath.data(), nestedCount)
                    : PrepareContainerNestedVariableControl(context, operations, scratch,
                        root, nestedCurrent, *nestedControl, world, nestedPath.data(), nestedCount);
            }
            if (nestedCurrent.kind == harken::PlayableKindV1::Track ||
                nestedCurrent.kind == harken::PlayableKindV1::Segment) {
                if (nestedQueueProgram == nullptr) {
                    std::unique_ptr<SharedInitialFrontier> directFrontierStorage(
                        new (std::nothrow) SharedInitialFrontier{});
                    if (!directFrontierStorage) {
                        harken::detail::RecordLogicAllocFailure(harken::detail::LogicAllocSite::FrontierOwnerLedgerStorage);
                        context.result = VN_BACKPRESSURE;
                        (void)operations.Release(scratch);
                        return false;
                    }
                    auto& directFrontier = *directFrontierStorage;
                    const SharedInitialFrontierRequest
                        directFrontierRequest{
                            {}, nestedOrdinals.data(), nestedCount,
                            engine.config.mixRate.SampleRate(),
                            engine.config.maxKnownScheduleLeaves,
                            harken::WorldCapacitySummaryV1{}
                                .maxTrackSegmentScheduleDepth,
            context.sourceOffsetFrames != 0 || context.endFrame == UINT64_MAX ? UINT64_MAX :
                context.endFrame > context.startFrame ? context.endFrame - context.startFrame : 0, &context, scratch};
                    const SharedInitialFrontierStatus directStatus =
                        (scratch->packLeaseOwned || scratch->packLeaseBorrowed)
                            ? PrepareSharedInitialFrontier(
                                  engine, scratch->packPlaybackView,
                                  nestedCurrent, nullptr,
                                  nestedTerminalAuthoredChild,
                                  directFrontierRequest, &directFrontier)
                            : PrepareSharedInitialFrontier(
                                  engine, world, nestedCurrent, nullptr,
                                  nestedTerminalAuthoredChild,
                                  directFrontierRequest, &directFrontier);
                    if (UsesInitialScheduleTerminal(*scratch, directFrontier)) {
                        const auto mixed = TryPrepareContainerMixedTerminal(context, *scratch, root,
                            directFrontier, nestedPath.data(), nestedCount, nullptr, nestedTerminalAuthoredChild);
                        if (mixed == ContainerMixedTerminalResult::Prepared) {
                            operations.BindAttemptOrigin(*scratch);
                            if (scratch->row != nullptr && operations.RecordStep(*scratch->row)) return true;
                            (void)operations.Release(scratch);
                            return false;
                        }
                        if (mixed == ContainerMixedTerminalResult::Failed) {
                            (void)operations.Release(scratch);
                            return false;
                        }
                    }
                    const MaterializedScheduleSet& directMaterialized =
                        directFrontier.schedule;
                    const bool directMarker = directStatus == SharedInitialFrontierStatus::ZeroWork &&
                        directMaterialized.hasZeroWorkCompletion;
                    if ((directStatus != SharedInitialFrontierStatus::Ok && !directMarker) ||
                        (directMaterialized.leafCount == 0 && !directMarker) ||
                        directMaterialized.leafCount >
                            harken::kMaxKnownScheduleLeaves) {
                        context.result = directStatus ==
                                      SharedInitialFrontierStatus::Capacity
                            ? VN_NO_VOICE
                            : VN_CAPABILITY_UNAVAILABLE;
                        (void)operations.Release(scratch);
                        return false;
                    }
                    std::array<std::uint32_t,
                               harken::kSelectionPathNodeCapacity> treePath{};
                    std::copy_n(nestedOrdinals.data(), nestedCount,
                                treePath.data());
                    if (!operations.CallPrepareImmediateActionNestedQueueCompositeTree(scratch, root,
                            treePath.data(), nestedCount,
                            directMaterialized)) {
                        (void)operations.Release(scratch);
                        return false;
                    }
                    const harken::EffectiveQueueState emptyQueue{};
                    if (!PrepareContainerCompositeQueueChild(context, operations, scratch, root, *rootProgram,
                            *selected, directMaterialized, emptyQueue,
                            emptyQueue, emptyQueue, randomSeed, randomQueue,
                            step == harken::QueueSequenceStepStatus::Successor,
                            true, 0, 0, true)) {
                        return false;
                    }
                    scratch->row->selectionCount = nestedCount;
                    for (std::uint32_t pathIndex = 0;
                         pathIndex < nestedCount; ++pathIndex) {
                        scratch->row->selectionPath[pathIndex] =
                            nestedPath[pathIndex];
                        scratch->row->selectedChildOrdinals[pathIndex] =
                            nestedOrdinals[pathIndex];
                    }
                    return true;
                }
                const MaterializedScheduleSet& materialized =
                    nestedQueueFrontier.schedule;
                const harken::ContainerChildProgramViewV2* queueChild =
                    nestedQueueFrontier.authoredChild;
                if (queueChild == nullptr ||
                    !nestedQueueFrontier.hasSchedule ||
                    (materialized.leafCount == 0 && !materialized.hasZeroWorkCompletion) ||
                    materialized.leafCount > harken::kMaxKnownScheduleLeaves) {
                    context.result = VN_CAPABILITY_UNAVAILABLE;
                    (void)operations.Release(scratch);
                    return false;
                }
                std::array<std::uint32_t,
                           harken::kSelectionPathNodeCapacity> treePath{};
                std::copy_n(nestedOrdinals.data(), nestedCount,
                            treePath.data());
                if (!operations.CallPrepareImmediateActionNestedQueueCompositeTree(scratch, root,
                        treePath.data(), nestedCount, materialized)) {
                    (void)operations.Release(scratch);
                    return false;
                }
                harken::PlayableInstanceHandle queueOwner = 0;
                std::uint64_t queueOwnerEpoch = 0;
                harken::PlayableRefV1 cursor = root;
                std::uint32_t instanceIndex = 0;
                for (std::uint32_t pathIndex = 0;
                     pathIndex < nestedCount; ++pathIndex) {
                    if (cursor.stableId == nestedQueueProgram->containerStableId &&
                        cursor.expectedProgramSemanticFingerprint ==
                            nestedQueueProgram->programSemanticFingerprint) {
                        if (instanceIndex == 0) {
                            queueOwner = scratch->instance.Handle();
                            queueOwnerEpoch = scratch->instance.ScheduleEpoch();
                        } else {
                            const auto preparedIndex = instanceIndex;
                            queueOwner = scratch->playableTreeExecutor
                                .PreparedInstanceHandle(preparedIndex);
                            queueOwnerEpoch = scratch->playableTreeExecutor
                                .PreparedInstanceEpoch(preparedIndex);
                        }
                        break;
                    }
                    const harken::ContainerProgramViewV3* cursorProgram =
                        nullptr;
                    const harken::ContainerChildProgramViewV2* cursorChild =
                        nullptr;
                    if (!resolveSharedChild(
                            cursor, nestedOrdinals[pathIndex], &cursorProgram,
                            &cursorChild)) break;
                    ++instanceIndex;
                    cursor = cursorChild->playable;
                }
                if (queueOwner == 0 || queueOwnerEpoch == 0) {
                    context.result = VN_CAPABILITY_UNAVAILABLE;
                    (void)operations.Release(scratch);
                    return false;
                }
                if (!PrepareContainerCompositeQueueChild(context, operations, scratch, root,
                        *nestedQueueProgram, *queueChild, materialized,
                        nestedQueueInitial, nestedQueueResetInitial,
                        nestedQueueNext, nestedQueueSeed, nestedQueueRandom,
                        nestedQueueHasContinuation, true,
                        queueOwner, queueOwnerEpoch)) {
                    return false;
                }
                scratch->row->selectionCount = nestedCount;
                for (std::uint32_t pathIndex = 0; pathIndex < nestedCount;
                     ++pathIndex) {
                    scratch->row->selectionPath[pathIndex] = nestedPath[pathIndex];
                    scratch->row->selectedChildOrdinals[pathIndex] =
                        nestedOrdinals[pathIndex];
                }
                return true;
            }
            if (nestedCurrent.kind != harken::PlayableKindV1::Sound) {
                context.result = VN_CAPABILITY_UNAVAILABLE;
                (void)operations.Release(scratch);
                return false;
            }
            if (!PrepareContainerSingleLeaf(context, operations, scratch, root,
                    nestedOrdinals.data(), nestedCount,
                    harken::PlayableKind::Container, true,
                    nestedQueueProgram != nullptr || staticQueueSound,
                    staticQueueSound ? SingleLeafTree::StaticQueuePath : SingleLeafTree::Prepare)) {
                return false;
            }
            scratch->row->selectionCount = nestedCount;
            for (std::uint32_t pathIndex = 0; pathIndex < nestedCount;
                 ++pathIndex) {
                scratch->row->selectionPath[pathIndex] = nestedPath[pathIndex];
                scratch->row->selectedChildOrdinals[pathIndex] =
                    nestedOrdinals[pathIndex];
            }
            scratch->row->QueueRandomSeed() = randomSeed;
            scratch->row->queueRandomSeedValid = randomQueue;
            if (scratch->frontierInitialChild.Valid() && scratch->row->queueInstance.Valid()) return true;
            if (nestedQueueProgram != nullptr) {
                harken::PlayableInstanceHandle queueOwner = 0;
                std::uint64_t queueOwnerEpoch = 0;
                harken::PlayableRefV1 cursor = root;
                std::uint32_t instanceIndex = 0;
                for (std::uint32_t pathIndex = 0;
                     pathIndex < nestedCount; ++pathIndex) {
                    if (cursor.stableId == nestedQueueProgram->containerStableId &&
                        cursor.expectedProgramSemanticFingerprint ==
                            nestedQueueProgram->programSemanticFingerprint) {
                        if (instanceIndex == 0) {
                            queueOwner = scratch->instance.Handle();
                            queueOwnerEpoch = scratch->instance.ScheduleEpoch();
                        } else {
                            const auto preparedIndex = instanceIndex;
                            queueOwner = scratch->playableTreeExecutor
                                .PreparedInstanceHandle(preparedIndex);
                            queueOwnerEpoch = scratch->playableTreeExecutor
                                .PreparedInstanceEpoch(preparedIndex);
                        }
                        break;
            }
            const harken::ContainerProgramViewV3* cursorProgram = nullptr;
            const harken::ContainerChildProgramViewV2* cursorChild = nullptr;
            if (!resolveSharedChild(
                    cursor, nestedOrdinals[pathIndex], &cursorProgram,
                    &cursorChild)) break;
                    ++instanceIndex;
                    cursor = cursorChild->playable;
                }
                if (queueOwner == 0 || queueOwnerEpoch == 0) {
                    context.result = VN_CAPABILITY_UNAVAILABLE;
                    (void)operations.Release(scratch);
                    return false;
                }
                harken::QueueInstanceCreateRequest parentCreate{};
                parentCreate.projectId = (scratch->packLeaseOwned || scratch->packLeaseBorrowed)
                    ? scratch->packPlaybackView.ProjectId() : world.identity.projectId;
                parentCreate.world = (scratch->packLeaseOwned || scratch->packLeaseBorrowed)
                    ? scratch->packLease.compositeGeneration : world.generation;
                parentCreate.rootInstance = scratch->instance.Handle();
                parentCreate.containerStableId = rootProgram->containerStableId;
                parentCreate.programSemanticFingerprint =
                    rootProgram->programSemanticFingerprint;
                parentCreate.childCount = rootProgram->childCount;
                parentCreate.cycle = rootProgram->queueCycle;
                parentCreate.resumePosition = rootProgram->resumePosition != 0;
                parentCreate.resetEpoch = engine.transportEpochOwner.Current();
                parentCreate.emitterSlot = static_cast<std::uint32_t>(context.emitter);
                parentCreate.emitterGeneration = static_cast<std::uint32_t>(context.emitter >> 32);
                parentCreate.initial = initial;
                parentCreate.resetInitial = resetInitial;
                if (!engine.PrepareOriginalQueueAcquire(
                        parentCreate, &scratch->queueParentInstance,
                        &engine.originalPlayableServiceLifetimeHolders[scratch->row->identity.slot]) ||
                    !PrepareQueueInitializationReset(context.actionQueueInitialization, parentCreate, scratch->queueParentInstance)) {
                    context.result = VN_NO_VOICE;
                    (void)operations.Release(scratch);
                    return false;
                }
                scratch->row->QueuePayload().queueParentContainerStableId = rootProgram->containerStableId;
                scratch->row->QueuePayload().queueParentProgramSemanticFingerprint =
                    rootProgram->programSemanticFingerprint;
                scratch->row->QueueParentInitialState() = initial;
                scratch->row->QueueParentResetInitialState() = resetInitial;
                scratch->row->QueueParentRandomSeed() = randomSeed;
                scratch->row->queueParentRandomSeedValid = randomQueue;
                scratch->row->queueParentResumePosition = rootProgram->resumePosition != 0;
                if (!operations.CallPrepareImmediateActionQueueRoot(scratch, *nestedQueueProgram,
                        nestedQueueInitial, nestedQueueResetInitial,
                        nestedQueueHasContinuation, nestedQueueCurrentOrdinal,
                        nestedCurrent, queueOwner, queueOwnerEpoch)) {
                    if (scratch->prepared) {
                        (void)operations.Release(scratch);
                    }
                    return false;
                }
                scratch->row->queueNestedParentPending =
                    scratch->queueParentInstance.Valid() &&
                    scratch->row->queueNaturalEnd;
                scratch->row->QueueRandomSeed() = nestedQueueSeed;
                scratch->row->queueRandomSeedValid = nestedQueueRandom;
                return true;
            }
            if (!operations.CallPrepareImmediateActionQueueRoot(scratch, *rootProgram,
                    initial, resetInitial,
                    !scratch->frontierInitialChild.Valid() && step == harken::QueueSequenceStepStatus::Successor,
                    selected->stableChildOrdinal, nestedCurrent)) {
                if (scratch->prepared) {
                    (void)operations.Release(scratch);
                }
                return false;
            }
            if (scratch->frontierInitialChild.Valid()) {
                scratch->row->queueNaturalEnd = step == harken::QueueSequenceStepStatus::NaturalEnd;
                scratch->row->queueSignalOnlyNoOverlap = !scratch->row->queueNaturalEnd;
                return true;
            }
            if (step == harken::QueueSequenceStepStatus::Successor &&
                !operations.CallPrepareImmediateActionQueueContinuation(scratch, *rootProgram, initial, next)) {
                context.result = VN_BACKPRESSURE;
                (void)operations.Release(scratch);
                return false;
            }
            return true;
        }
        const bool soundChild =
            selected != nullptr &&
            selected->playable.kind == harken::PlayableKindV1::Sound &&
            !queueFrontier.hasSchedule;
        const bool compositeChild =
            selected != nullptr &&
            (selected->playable.kind == harken::PlayableKindV1::Track ||
             selected->playable.kind == harken::PlayableKindV1::Segment) &&
            (queueFrontier.hasSchedule || markerOnlyFrontier);
        if (!soundChild && !compositeChild) {
            context.result = VN_CAPABILITY_UNAVAILABLE;
            return false;
        }
        const MaterializedScheduleSet& materialized = queueFrontier.schedule;
        if (compositeChild) {
            if (!PrepareContainerCompositeQueueChild(context, operations, scratch, root, *rootProgram,
                    *selected, materialized, initial, resetInitial,
                    next, randomSeed, randomQueue,
                    step == harken::QueueSequenceStepStatus::Successor,
                    false, 0, 0, true)) {
                return false;
            }
            return true;
        }
        const std::array<std::uint32_t, 1> selectedOrdinals{
            selected->stableChildOrdinal};
        context.directQueueFixedStart = context.directRoot && scratch->directExecution &&
            !context.parentService.Valid() && step == harken::QueueSequenceStepStatus::Successor &&
            rootProgram->transitionProgramIndex == UINT32_MAX && !context.directQueueSignalOnlyNoOverlap &&
            selected->timingHint.kind == harken::ChildTimingHintKindV2::InlineSound;
        if (!PrepareContainerSingleLeaf(context, operations, scratch, root,
                selectedOrdinals.data(),
                static_cast<std::uint32_t>(selectedOrdinals.size()),
                harken::PlayableKind::Container, true, true)) {
            return false;
        }
        scratch->row->selectionCount = 1;
        scratch->row->selectedChildOrdinals[0] =
            selected->stableChildOrdinal;
        scratch->row->QueueRandomSeed() = randomSeed;
        scratch->row->queueRandomSeedValid = randomQueue;
        if (!operations.CallPrepareImmediateActionQueueRoot(scratch, *rootProgram,
                initial, resetInitial,
                step == harken::QueueSequenceStepStatus::Successor,
                selected->stableChildOrdinal, selected->playable)) {
            if (scratch->prepared) {
                (void)operations.Release(scratch);
            }
            return false;
        }
        if (step == harken::QueueSequenceStepStatus::Successor &&
            !operations.CallPrepareImmediateActionQueueContinuation(scratch, *rootProgram, initial, next)) {
            context.result = VN_BACKPRESSURE;
            if (scratch->prepared) {
                (void)operations.Release(scratch);
            }
            return false;
        }
        return true;
    }
    harken::PlayableRefV1 current = root;
    std::array<std::uint32_t, harken::kSelectionPathNodeCapacity>
        selectedOrdinals{};
    std::array<harken::SelectionPathNodeV1,
               harken::kSelectionPathNodeCapacity>
        path{};
    std::uint32_t selectionCount = 0;
    std::uint32_t incomingOccurrenceOrdinal = 0;
    const auto& selectionIdentity = scratch->storage.initialSelection.identity;
    const harken::LogicCommitSequence provisionalSequence = selectionIdentity.ticket;
    const std::uint64_t callerSeed = selectionIdentity.callerSeed;
    const harken::ContainerProgramViewV3* nestedQueueProgram = nullptr;
    const harken::ContainerChildProgramViewV2* nestedQueueSelected = nullptr;
    harken::EffectiveQueueState nestedQueueInitial{};
    harken::EffectiveQueueState nestedQueueResetInitial{};
    harken::EffectiveQueueState nestedQueueNext{};
    harken::RandomQueueSeedContext nestedQueueSeed{};
    bool nestedQueueRandom = false;
    bool nestedQueueHasContinuation = false;
    std::uint32_t nestedQueueCurrentOrdinal = 0;
    SharedInitialFrontier& nestedQueueFrontier = g_actionNestedQueueFrontier;
    std::memset(&nestedQueueFrontier, 0, sizeof(nestedQueueFrontier));
    nestedQueueFrontier.status =
        SharedInitialFrontierStatus::CapabilityUnavailable;
    const harken::ContainerProgramViewV3* terminalParentProgram = nullptr;
    const harken::ContainerChildProgramViewV2* terminalAuthoredChild = nullptr;
    const auto rollbackPrepared = [&]() noexcept {
        if (operations.SelectionCount(*scratch) != 0 || (scratch->packLeaseOwned || scratch->packLeaseBorrowed) ||
            scratch->prepared) {
            (void)operations.Release(scratch);
        }
    };

    const auto makeTraversalRequest =
        [&](ContainerTraversalRequest* requestOut) noexcept {
        if (requestOut == nullptr ||
            selectionCount >= harken::kSelectionPathNodeCapacity ||
            operations.SelectionCount(*scratch) >= scratch->selectionPlays.size()) {
            context.result = VN_BACKPRESSURE;
            rollbackPrepared();
            return false;
        }
        *requestOut = {
            selectionIdentity.world, selectionIdentity.worldSemanticFingerprint,
            selectionIdentity.rootStableId, context.emitter, callerSeed, selectionIdentity.acceptedPostOrdinal,
            selectionCount,
            selectionCount == 0 ? nullptr : path.data(),
            incomingOccurrenceOrdinal, provisionalSequence,
            scratch->storage.initialSelection.identity.eventBegin + operations.SelectionCount(*scratch),
            scratch->storage.initialSelection.executeFrame, 0,
            ContainerTraversalOwnership::PreparedToken, nullptr,
            &scratch->selectionPlays[operations.SelectionCount(*scratch)], scratch->storage.initialSelection.preparation,
            &scratch->storage.initialSelection.materializedOrdinals[operations.SelectionCount(*scratch)]};
        return operations.DecorateTraversal(*requestOut) &&
            DecorateSelectionProducerRequest(engine, *scratch, *requestOut);
    };
    const auto handleTraversalFailure =
        [&](const ContainerTraversalStep& traversal) noexcept {
        context.result =
            traversal.status == ContainerTraversalStatus::UnknownProgram
                ? ((scratch->packLeaseOwned || scratch->packLeaseBorrowed) ? VN_BAD_PACK : VN_UNKNOWN_ID)
                : traversal.status ==
                          ContainerTraversalStatus::SelectionFailed &&
                      traversal.selectionStatus ==
                          harken::SelectionMemoryStatusV1::Capacity
                    ? VN_BACKPRESSURE
                    : traversal.status ==
                              ContainerTraversalStatus::SelectionFailed &&
                          traversal.selectionStatus ==
                              harken::SelectionMemoryStatusV1::
                                  RuntimeRecreateRequired
                        ? VN_RUNTIME_RECREATE_REQUIRED
                        : traversal.status ==
                                  ContainerTraversalStatus::SelectionFailed &&
                              traversal.selectionStatus ==
                                  harken::SelectionMemoryStatusV1::
                                      SequenceComplete
                            ? VN_CAPABILITY_UNAVAILABLE
                            : traversal.status ==
                                      ContainerTraversalStatus::EmitterRequired
                                ? VN_INVALID_ARG
                                : traversal.status ==
                                          ContainerTraversalStatus::
                                              UnsupportedMode
                                    ? VN_CAPABILITY_UNAVAILABLE
                                    : VN_BAD_CURRENT_WORLD;
        RecordDirectTraversalFailure(context, traversal);
        rollbackPrepared();
    };
    const auto handleSelection =
        [&](const ContainerTraversalStep& traversal) noexcept {
        if (selectionCount == 0 && scratch->row != nullptr &&
            scratch->selectionPlayCount < scratch->selectionPlays.size() &&
            scratch->selectionPlays[scratch->selectionPlayCount].Valid()) {
            scratch->row->selectionSeedProbe =
                engine.selectionMemory.PreparedPlaySeedProbe(
                    scratch->selectionPlays[scratch->selectionPlayCount]);
        }
        if (scratch->storage.selectionProducer.Valid() || scratch->storage.musicSelection.enabled) {
            auto* producer = ResolveSelectionProducer(engine, *scratch);
            if (producer == nullptr) return ContainerTraversalDirective::Fail;
            auto& choices = producer->storage.musicSelection;
            if (selectionCount == 0 && scratch->row != nullptr)
                scratch->row->selectionSeedProbe = engine.selectionMemory.PreparedPlaySeedProbe(choices.prepared[choices.count]);
            ++choices.count;
        } else if (!operations.AcceptSelection(*scratch)) {
            context.result = VN_BACKPRESSURE;
            rollbackPrepared();
            return ContainerTraversalDirective::Fail;
        }
        selectedOrdinals[selectionCount] = traversal.selectedChildOrdinal;
        path[selectionCount] = traversal.pathNode;
        ++selectionCount;
        terminalParentProgram = traversal.program;
        terminalAuthoredChild = traversal.child;
        current = traversal.canonicalChild;
        incomingOccurrenceOrdinal = traversal.selectedChildOrdinal;
        return ContainerTraversalDirective::Advance;
    };
    bool mixedTerminalPrepared = false;
    const auto preparePendingNativeTerminal = [&](const ContainerTraversalStep& traversal) noexcept {
        if (selectionCount == 0 || !scratch->initialForestPublication ||
            (!context.initialNativeForestOwner.Valid() && !context.queueSignalEntryOwner.Valid()) ||
            (context.queueSignalEntryOwner.Valid() && FindFrontierAttempt(engine, context.queueSignalEntryOwner) == scratch))
            return ContainerMixedTerminalResult::NotHandled;
        if (auto* owner = FindFrontierAttempt(engine, context.initialNativeForestOwner);
            owner && owner->row && owner->row->InvocationValid() &&
            owner->row->Invocation().actionFiring != 0 && owner->row->startFrame == context.startFrame)
            return ContainerMixedTerminalResult::NotHandled;
        const auto earliest = QueueEarliestContinuationFrame(engine);
        const auto block = static_cast<std::uint64_t>(engine.config.blockFrames);
        if (block == 0 || earliest > UINT64_MAX - block || context.startFrame < earliest + block)
            return ContainerMixedTerminalResult::NotHandled;
        if (traversal.program == nullptr || context.prepareMixedTerminal == nullptr ||
            (traversal.program->mode != harken::ContainerModeV1::VariableControl &&
             traversal.program->mode != harken::ContainerModeV1::RandomQueue &&
             traversal.program->mode != harken::ContainerModeV1::SequenceQueue))
            return ContainerMixedTerminalResult::Failed;
        ContainerMixedTerminalRequest request{};
        request.outerRoot = root;
        request.terminal = traversal.canonicalParent;
        request.count = selectionCount;
        request.pendingNativeEntry = true;
        std::copy_n(selectedOrdinals.begin(), selectionCount, request.ordinals.begin());
        std::copy_n(path.begin(), selectionCount, request.path.begin());
        const auto result = context.prepareMixedTerminal(context, *scratch, request);
        if (result != ContainerMixedTerminalResult::Prepared) return result;
        operations.BindAttemptOrigin(*scratch);
        if (scratch->row == nullptr || !operations.RecordStep(*scratch->row))
            return ContainerMixedTerminalResult::Failed;
        mixedTerminalPrepared = true;
        return result;
    };
    const auto handleQueue =
        [&](const ContainerTraversalStep& traversal) noexcept {
        const auto pending = preparePendingNativeTerminal(traversal);
        if (pending == ContainerMixedTerminalResult::Prepared) return ContainerTraversalDirective::Stop;
        if (pending == ContainerMixedTerminalResult::Failed) {
            rollbackPrepared();
            return ContainerTraversalDirective::Fail;
        }
        if (traversal.program == nullptr || !operations.AllowMode(traversal.program->mode))
            return ContainerTraversalDirective::Fail;
        if (traversal.program == nullptr) {
            context.result = VN_CAPABILITY_UNAVAILABLE;
            rollbackPrepared();
            return ContainerTraversalDirective::Fail;
        }
        const SharedInitialFrontierRequest frontierRequest{
            {(scratch->packLeaseOwned || scratch->packLeaseBorrowed)
                 ? scratch->packLease.compositeGeneration
                 : world.generation,
             (scratch->packLeaseOwned || scratch->packLeaseBorrowed)
                 ? scratch->packPlaybackView.WorldSemanticFingerprint()
                 : world.identity.runtimeSemanticFingerprint,
             root.stableId, context.emitter, callerSeed, provisionalSequence},
            selectionCount == 0 ? nullptr : selectedOrdinals.data(),
             selectionCount, engine.config.mixRate.SampleRate(),
             engine.config.maxKnownScheduleLeaves,
             harken::WorldCapacitySummaryV1{}.maxTrackSegmentScheduleDepth,
            context.sourceOffsetFrames != 0 || context.endFrame == UINT64_MAX ? UINT64_MAX :
                context.endFrame > context.startFrame ? context.endFrame - context.startFrame : 0, &context, scratch};
        const SharedInitialFrontierStatus frontierStatus =
            (scratch->packLeaseOwned || scratch->packLeaseBorrowed)
                ? PrepareSharedInitialFrontier(
                      engine, scratch->packPlaybackView,
                      traversal.canonicalParent, traversal.program, nullptr,
                      frontierRequest, &nestedQueueFrontier)
                : PrepareSharedInitialFrontier(
                      engine, world, traversal.canonicalParent,
                      traversal.program, nullptr, frontierRequest,
                      &nestedQueueFrontier);
        // Preserve a real Queue child edge before selecting inside an ordinary
        // wrapper. Music SourceExit retires that same selected subtree.
        const bool delegateContainer = DelegatesInitialQueueChild(context, *scratch, nestedQueueFrontier, traversal.program);
        if (UsesInitialScheduleTerminal(*scratch, nestedQueueFrontier) || delegateContainer) {
            const auto mixed = TryPrepareContainerMixedTerminal(context, *scratch, root,
                nestedQueueFrontier, path.data(), selectionCount, traversal.program,
                nestedQueueFrontier.authoredChild, delegateContainer);
            if (mixed == ContainerMixedTerminalResult::Prepared) {
                operations.BindAttemptOrigin(*scratch);
                if (scratch->row == nullptr || !operations.RecordStep(*scratch->row)) {
                    rollbackPrepared();
                    return ContainerTraversalDirective::Fail;
                }
                mixedTerminalPrepared = true;
                return ContainerTraversalDirective::Stop;
            }
            if (mixed == ContainerMixedTerminalResult::Failed) {
                rollbackPrepared();
                return ContainerTraversalDirective::Fail;
            }
        }
        const bool nestedMarker = frontierStatus == SharedInitialFrontierStatus::ZeroWork &&
            nestedQueueFrontier.schedule.hasZeroWorkCompletion;
        if ((frontierStatus != SharedInitialFrontierStatus::Ok && !nestedMarker) ||
            nestedQueueFrontier.authoredChild == nullptr) {
            context.result = frontierStatus ==
                                  SharedInitialFrontierStatus::
                                      RuntimeRecreateRequired
                              ? VN_RUNTIME_RECREATE_REQUIRED
                              : frontierStatus ==
                                        SharedInitialFrontierStatus::Capacity
                                    ? VN_NO_VOICE
                                    : VN_CAPABILITY_UNAVAILABLE;
            if (frontierStatus == SharedInitialFrontierStatus::
                                      RuntimeRecreateRequired) {
engine.RequireRecreation(nestedQueueFrontier.queue.failureCategory);
            }
            rollbackPrepared();
            return ContainerTraversalDirective::Fail;
        }
        if (!AdmitDirectQueueFrontier(context, *scratch, nestedQueueFrontier)) {
            rollbackPrepared();
            return ContainerTraversalDirective::Fail;
        }
        nestedQueueProgram = traversal.program;
        nestedQueueSelected = nestedQueueFrontier.authoredChild;
        nestedQueueInitial = nestedQueueFrontier.queue.frontier.initial;
        nestedQueueResetInitial =
            nestedQueueFrontier.queue.frontier.resetInitial;
        nestedQueueNext = nestedQueueFrontier.queue.frontier.next;
        nestedQueueSeed = nestedQueueFrontier.queue.randomSeed;
        nestedQueueRandom = nestedQueueFrontier.queue.randomQueue;
        nestedQueueCurrentOrdinal =
            nestedQueueFrontier.queue.frontier.initial.currentChildOrdinal;
        nestedQueueHasContinuation =
            nestedQueueFrontier.queue.frontier.status ==
            harken::QueueSequenceStepStatus::Successor;
        std::copy_n(nestedQueueFrontier.selectedOrdinals.begin(),
                    nestedQueueFrontier.selectionCount,
                    selectedOrdinals.begin());
        path[selectionCount] = MakeContainerSelectionPathNode(
            traversal.program->containerStableId,
            nestedQueueCurrentOrdinal);
        selectionCount = nestedQueueFrontier.selectionCount;
        terminalParentProgram = traversal.program;
        terminalAuthoredChild = nestedQueueSelected;
        current = nestedQueueFrontier.current;
        incomingOccurrenceOrdinal = nestedQueueCurrentOrdinal;
        return ContainerTraversalDirective::Advance;
    };
    const auto handleVariableControl =
        [&](const ContainerTraversalStep& traversal) noexcept {
        const auto pending = preparePendingNativeTerminal(traversal);
        if (pending == ContainerMixedTerminalResult::Failed) {
            rollbackPrepared();
            return ContainerTraversalDirective::Fail;
        }
        current = traversal.canonicalParent;
        return ContainerTraversalDirective::Stop;
    };
    const auto driveTraversal = [&](const auto& view) noexcept {
        return DriveSharedContainerTraversal(
            engine, authority, view, &current, makeTraversalRequest,
            handleTraversalFailure, handleSelection, handleQueue,
            handleVariableControl);
    };
    if (!((scratch->packLeaseOwned || scratch->packLeaseBorrowed)
              ? driveTraversal(scratch->packPlaybackView)
              : driveTraversal(world))) {
        return false;
    }
    if (mixedTerminalPrepared) return true;
    const bool sharedSelectedTerminal = context.scheduleSourceCohort != nullptr &&
        context.scheduleChild != nullptr && context.scheduleChild->sourceCohort == context.scheduleSourceCohort;
    const bool queueSignalControl = current.kind == harken::PlayableKindV1::Container &&
        context.queueSignalEntryOwner.Valid();
    if ((context.sourceOffsetFrames != 0 || context.preparedScheduleRoot != nullptr || sharedSelectedTerminal || queueSignalControl) &&
        selectionCount != 0 && nestedQueueProgram == nullptr) {
        ContainerMixedTerminalRequest request{};
        request.outerRoot = root;
        request.terminal = current;
        request.count = selectionCount;
        request.sharedSelectedTerminal = sharedSelectedTerminal;
        std::copy_n(selectedOrdinals.begin(), selectionCount, request.ordinals.begin());
        std::copy_n(path.begin(), selectionCount, request.path.begin());
        request.parentProgram = terminalParentProgram;
        request.authoredChild = terminalAuthoredChild;
        if (context.prepareMixedTerminal == nullptr ||
            context.prepareMixedTerminal(context, *scratch, request) != ContainerMixedTerminalResult::Prepared) {
            rollbackPrepared();
            return false;
        }
        operations.BindAttemptOrigin(*scratch);
        if (scratch->row != nullptr && operations.RecordStep(*scratch->row)) return true;
        rollbackPrepared();
        return false;
    }
    const auto configureContainerLoopState =
        [&](std::uint32_t activeLeafReservationIndex) noexcept {
        if (scratch->row == nullptr || selectionCount == 0 ||
            selectionCount > scratch->row->selectionPath.size() ||
            activeLeafReservationIndex >=
                scratch->playableTreeExecutor.InstanceReservationCount()) {
            return false;
        }
        auto& row = *scratch->row;
        row.selectionCount = selectionCount;
        std::copy_n(path.begin(), selectionCount, row.selectionPath.begin());
        std::copy_n(selectedOrdinals.begin(), selectionCount,
                    row.selectedChildOrdinals.begin());
        if (scratch->selectionPlayCount != 0 &&
            scratch->selectionPlays[0].Valid()) {
            row.selectionSeedProbe =
                engine.selectionMemory.PreparedPlaySeedProbe(
                    scratch->selectionPlays[0]);
        }
        row.containerLoopAuthorityKind = containerLoopAuthorityKind;
        row.ContainerLoopWorld() = (scratch->packLeaseOwned || scratch->packLeaseBorrowed)
            ? harken::PlayableWorldViewV1{}
            : world;
        row.ordinaryLifecycleOwned = false;
        row.containerInstanceCount = 1;
        row.containerInstances[0] = row.ownerInstance;
        harken::PlayableRefV1 cursor = root;
        for (std::uint32_t index = 0; index < selectionCount; ++index) {
            const harken::ContainerProgramViewV3* program = nullptr;
            const harken::ContainerChildProgramViewV2* child = nullptr;
            if (!resolveSharedChild(
                    cursor, selectedOrdinals[index], &program, &child) ||
                program == nullptr || child == nullptr) {
                return false;
            }
            if (program->mode == harken::ContainerModeV1::Random ||
                program->mode == harken::ContainerModeV1::Sequence) {
                row.ordinaryLifecycleOwned = true;
            }
            if (child->playable.kind ==
                harken::PlayableKindV1::Container) {
                if (index >= scratch->playableTreeExecutor.
                                 InstanceReservationCount() ||
                    row.containerInstanceCount >=
                        row.containerInstances.size()) {
                    return false;
                }
                row.containerInstances[row.containerInstanceCount++] =
                    scratch->playableTreeExecutor.PreparedInstanceHandle(
                        index);
            }
            cursor = child->playable;
        }
        row.activeLeafInstance =
            scratch->playableTreeExecutor.PreparedInstanceHandle(
                activeLeafReservationIndex);
        return row.activeLeafInstance != 0;
    };

    if (current.kind == harken::PlayableKindV1::Container) {
        const harken::ContainerProgramViewV3* nestedProgram = nullptr;
        harken::PlayableRefV1 canonicalCurrent{};
        const bool nestedProgramResolved = (scratch->packLeaseOwned || scratch->packLeaseBorrowed)
            ? ResolveSharedContainerProgram(
                  authority, scratch->packPlaybackView, current,
                  &nestedProgram, &canonicalCurrent)
            : ResolveSharedContainerProgram(
                  authority, world, current, &nestedProgram,
                  &canonicalCurrent);
        if (nestedProgramResolved && nestedProgram != nullptr &&
            nestedProgram->mode == harken::ContainerModeV1::VariableControl) {
            const bool prepared = (scratch->packLeaseOwned || scratch->packLeaseBorrowed)
                ? PrepareContainerNestedVariableControl(context, operations, scratch, root, current,
                      *nestedProgram, scratch->packPlaybackView,
                      path.data(), selectionCount)
                : PrepareContainerNestedVariableControl(context, operations, scratch, root, current,
                      *nestedProgram, world, path.data(), selectionCount);
            return prepared;
        }
    }
    if (nestedQueueProgram != nullptr &&
        (current.kind == harken::PlayableKindV1::Track ||
         current.kind == harken::PlayableKindV1::Segment)) {
        const MaterializedScheduleSet& materialized =
            nestedQueueFrontier.schedule;
        if (!operations.CallPrepareImmediateActionNestedQueueCompositeTree(scratch, root,
                selectedOrdinals.data(), selectionCount,
                materialized)) {
            rollbackPrepared();
            return false;
        }
        harken::PlayableInstanceHandle queueOwner = 0;
        std::uint64_t queueOwnerEpoch = 0;
        harken::PlayableRefV1 cursor = root;
        std::uint32_t instanceIndex = 0;
        for (std::uint32_t pathIndex = 0; pathIndex < selectionCount;
             ++pathIndex) {
            if (cursor.stableId == nestedQueueProgram->containerStableId &&
                cursor.expectedProgramSemanticFingerprint ==
                    nestedQueueProgram->programSemanticFingerprint) {
                if (instanceIndex == 0) {
                    queueOwner = scratch->instance.Handle();
                    queueOwnerEpoch = scratch->instance.ScheduleEpoch();
                } else {
                    const auto preparedIndex = (scratch->packLeaseOwned || scratch->packLeaseBorrowed)
                        ? instanceIndex - 1u : instanceIndex;
                    queueOwner = scratch->playableTreeExecutor
                        .PreparedInstanceHandle(preparedIndex);
                    queueOwnerEpoch = scratch->playableTreeExecutor
                        .PreparedInstanceEpoch(preparedIndex);
                }
                break;
            }
            const harken::ContainerProgramViewV3* cursorProgram = nullptr;
            const harken::ContainerChildProgramViewV2* cursorChild = nullptr;
            if (!resolveSharedChild(
                    cursor, selectedOrdinals[pathIndex], &cursorProgram,
                    &cursorChild)) break;
            ++instanceIndex;
            cursor = cursorChild->playable;
        }
        if (queueOwner == 0 || queueOwnerEpoch == 0 ||
            !PrepareContainerCompositeQueueChild(context, operations, scratch, root, *nestedQueueProgram,
                *nestedQueueSelected, materialized, nestedQueueInitial,
                nestedQueueResetInitial, nestedQueueNext, nestedQueueSeed,
                nestedQueueRandom, nestedQueueHasContinuation, true,
                queueOwner, queueOwnerEpoch)) {
            rollbackPrepared();
            return false;
        }
        return true;
    }
    if (nestedQueueProgram == nullptr &&
        (current.kind == harken::PlayableKindV1::Track ||
         current.kind == harken::PlayableKindV1::Segment) &&
        selectionCount != 0) {
        SharedInitialFrontier& terminalFrontier = g_actionTerminalFrontier;
        std::memset(&terminalFrontier, 0, sizeof(terminalFrontier));
        terminalFrontier.status =
            SharedInitialFrontierStatus::CapabilityUnavailable;
        const SharedInitialFrontierRequest frontierRequest{
            {}, selectedOrdinals.data(), selectionCount,
            engine.config.mixRate.SampleRate(),
            engine.config.maxKnownScheduleLeaves,
            harken::WorldCapacitySummaryV1{}.maxTrackSegmentScheduleDepth,
            context.sourceOffsetFrames != 0 || context.endFrame == UINT64_MAX ? UINT64_MAX :
                context.endFrame > context.startFrame ? context.endFrame - context.startFrame : 0, &context, scratch};
        const SharedInitialFrontierStatus frontierStatus =
            (scratch->packLeaseOwned || scratch->packLeaseBorrowed)
                ? PrepareSharedInitialFrontier(
                      engine, scratch->packPlaybackView, current, nullptr,
                      terminalAuthoredChild, frontierRequest,
                      &terminalFrontier)
                : PrepareSharedInitialFrontier(
                      engine, world, current, nullptr,
                      terminalAuthoredChild, frontierRequest,
                      &terminalFrontier);
        if (terminalFrontier.dynamicSchedule || ((scratch->initialExternalAdmission.Valid() ||
            scratch->queueSignalEntryOwner.Valid() || context.initialNativeForestOwner.Valid()) && UsesInitialScheduleTerminal(*scratch, terminalFrontier))) {
            const auto mixed = TryPrepareContainerMixedTerminal(context, *scratch, root,
                terminalFrontier, path.data(), selectionCount, terminalParentProgram, terminalAuthoredChild);
            if (mixed == ContainerMixedTerminalResult::Prepared) {
                operations.BindAttemptOrigin(*scratch);
                if (scratch->row != nullptr && operations.RecordStep(*scratch->row)) return true;
                (void)operations.Release(scratch);
                return false;
            }
            if (mixed == ContainerMixedTerminalResult::Failed) {
                rollbackPrepared();
                return false;
            }
        }
        const bool clippedTerminalMarker = frontierStatus == SharedInitialFrontierStatus::ZeroWork &&
            terminalFrontier.schedule.leafCount == 0 && terminalFrontier.schedule.hasZeroWorkCompletion;
        if ((frontierStatus != SharedInitialFrontierStatus::Ok || !terminalFrontier.hasSchedule) &&
            !clippedTerminalMarker) {
            context.result = frontierStatus == SharedInitialFrontierStatus::Capacity
                ? VN_NO_VOICE : VN_CAPABILITY_UNAVAILABLE;
            rollbackPrepared();
            return false;
        }
        const MaterializedScheduleSet& materialized = terminalFrontier.schedule;
        const harken::ContainerProgramViewV3* compositeProgram =
            terminalParentProgram;
        const harken::ContainerChildProgramViewV2* compositeChild =
            terminalAuthoredChild;
        std::uint32_t incomingOrdinal = 0;
        if (compositeProgram == nullptr || compositeChild == nullptr ||
            (compositeChild->playable.kind != harken::PlayableKindV1::Track &&
             compositeChild->playable.kind != harken::PlayableKindV1::Segment)) {
            context.result = VN_CAPABILITY_UNAVAILABLE;
            rollbackPrepared();
            return false;
        }
        if (!operations.CallPrepareImmediateActionNestedQueueCompositeTree(scratch, root,
                selectedOrdinals.data(), selectionCount,
                materialized)) {
            rollbackPrepared();
            return false;
        }
        const harken::EffectiveQueueState emptyQueue{};
        if (!PrepareContainerCompositeQueueChild(context, operations, scratch, root, *compositeProgram,
                *compositeChild, materialized, emptyQueue, emptyQueue,
                emptyQueue, {}, false, false, true, 0, 0, false)) {
            rollbackPrepared();
            return false;
        }
        if (!configureContainerLoopState(materialized.leafCount == 0 ? selectionCount - 1u : selectionCount)) {
            rollbackPrepared();
            return false;
        }
        return true;
    }
    if (current.kind != harken::PlayableKindV1::Sound) {
        context.result = VN_CAPABILITY_UNAVAILABLE;
        (void)operations.Release(scratch);
        return false;
    }
    if (nestedQueueProgram != nullptr && scratch->initialForestPublication && context.parentService.Valid()) {
        const auto* parent = engine.ResolvePlayableService(context.parentService);
        if (parent != nullptr && HasMusicScheduleAncestor(engine, *parent)) {
            ContainerMixedTerminalRequest request{};
            request.outerRoot = root;
            request.terminal = current;
            request.count = selectionCount;
            std::copy_n(selectedOrdinals.begin(), selectionCount, request.ordinals.begin());
            std::copy_n(path.begin(), selectionCount, request.path.begin());
            request.parentProgram = terminalParentProgram;
            request.authoredChild = terminalAuthoredChild;
            if (PrepareContainerMixedScheduleTerminal(context, *scratch, request) != ContainerMixedTerminalResult::Prepared) {
                rollbackPrepared();
                return false;
            }
            operations.BindAttemptOrigin(*scratch);
            return scratch->row != nullptr && operations.RecordStep(*scratch->row);
        }
    }
    if (!PrepareContainerSingleLeaf(context, operations, scratch, root,
            selectedOrdinals.data(), selectionCount,
            harken::PlayableKind::Container,
            (selectionCount == 1u || context.relativeSoundTreeBatch || scratch->storage.initialSelection.preparation.mode ==
                harken::EngineSelectionPreparationMode::PendingInitial) && nestedQueueProgram == nullptr &&
                !scratch->frontierInitialChild.Valid() &&
                (rootProgram->mode == harken::ContainerModeV1::Random ||
                 rootProgram->mode == harken::ContainerModeV1::Sequence))) {
        rollbackPrepared();
        return false;
    }
    if (!configureContainerLoopState(selectionCount - 1u)) {
        rollbackPrepared();
        return false;
    }
    if (scratch->frontierInitialChild.Valid()) return true;
    if (nestedQueueProgram != nullptr) {
        harken::PlayableInstanceHandle queueOwner = 0;
        std::uint64_t queueOwnerEpoch = 0;
        harken::PlayableRefV1 cursor = root;
        std::uint32_t instanceIndex = 0;
        for (std::uint32_t pathIndex = 0; pathIndex < selectionCount;
             ++pathIndex) {
            if (cursor.stableId == nestedQueueProgram->containerStableId &&
                cursor.expectedProgramSemanticFingerprint ==
                    nestedQueueProgram->programSemanticFingerprint) {
                if (instanceIndex == 0) {
                    queueOwner = scratch->instance.Handle();
                    queueOwnerEpoch = scratch->instance.ScheduleEpoch();
                } else {
                    const auto preparedIndex = (scratch->packLeaseOwned || scratch->packLeaseBorrowed)
                        ? instanceIndex - 1u : instanceIndex;
                    queueOwner = scratch->playableTreeExecutor
                        .PreparedInstanceHandle(preparedIndex);
                    queueOwnerEpoch = scratch->playableTreeExecutor
                        .PreparedInstanceEpoch(preparedIndex);
                }
                break;
            }
            const harken::ContainerProgramViewV3* cursorProgram = nullptr;
            const harken::ContainerChildProgramViewV2* cursorChild = nullptr;
            if (!resolveSharedChild(
                    cursor, selectedOrdinals[pathIndex], &cursorProgram,
                    &cursorChild)) break;
            ++instanceIndex;
            cursor = cursorChild->playable;
        }
        scratch->row->selectionCount = 1;
        scratch->row->selectedChildOrdinals[0] = nestedQueueCurrentOrdinal;
        if (queueOwner == 0 || queueOwnerEpoch == 0 ||
            !operations.CallPrepareImmediateActionQueueRoot(scratch, *nestedQueueProgram,
                nestedQueueInitial, nestedQueueResetInitial,
                nestedQueueHasContinuation, nestedQueueCurrentOrdinal,
                current, queueOwner, queueOwnerEpoch)) {
            rollbackPrepared();
            return false;
        }
        scratch->row->QueueRandomSeed() = nestedQueueSeed;
        scratch->row->queueRandomSeedValid = nestedQueueRandom;
    }
    return true;
}

} // namespace harken_api
