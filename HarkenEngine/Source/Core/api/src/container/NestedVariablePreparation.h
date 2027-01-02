#pragma once

#include "../Engine.h"
#include "../HarkenApiInternal.h"
#include "../PlayableRuntime.h"
#include "../action/ActionAdmissionPlan.h"
#include "../action/ActionSelection.h"
#include "../action/ImmediatePlan.h"
#include "../control/VoiceControl.h"
#include "../playback/InitialFrontier.h"
#include "../playback/ServicePreparation.h"
#include "MusicPlayback.h"
#include "PreparationContext.h"
#include "VariableFrontier.h"
#include "VariableSelection.h"

namespace harken_api {

template <typename Operations, typename WorldView>
bool PrepareContainerNestedVariableControl(
    ContainerPreparationContext& context, Operations& operations,
    harken::EngineActionPlayScratch* scratch,
    const harken::PlayableRefV1& outerRoot,
    const harken::PlayableRefV1& nestedRoot,
    const harken::ContainerProgramViewV3& program,
    const WorldView& world,
    const harken::SelectionPathNodeV1* path,
    std::uint32_t pathCount) noexcept {
    if (scratch == nullptr || context.engine == nullptr || path == nullptr ||
        pathCount == 0 ||
        nestedRoot.kind != harken::PlayableKindV1::Container ||
        program.mode != harken::ContainerModeV1::VariableControl) {
        context.result = VN_CAPABILITY_UNAVAILABLE;
        return false;
    }
    // A natural queue transition can schedule ordinary branches immediately.
    // Only the selected control branch needs a fresh read at the entry boundary.
    if (context.deferSelectedControl != nullptr) {
        *context.deferSelectedControl = true;
        return false;
    }
    harken::Engine& engine = *context.engine;
    const auto& planned = context.entry;
    const bool packVariableControl =
        std::is_same_v<WorldView, harken::PackPlaybackView>;
    scratch->BeginVariableControlOwnership();
    const auto fail = [&](VnResult result) noexcept {
        context.result = result;
        (void)operations.Release(scratch);
        return false;
    };

    harken::PlayableStartRequest outerRequest{};
    outerRequest.playbackRequest = context.playbackRequest;
    outerRequest.emitterOrigin = context.emitterOrigin;
    if (!operations.SealPrefix(*scratch, path, pathCount))
        return fail(VN_REVISION_CONFLICT);
    outerRequest.root = outerRoot;
    outerRequest.emitter = context.emitter;
    outerRequest.callerSeed = context.callerSeed;
    if (!operations.PrepareNestedOuterTree(
            engine, world, outerRequest, path, pathCount, scratch,
            context.actionFiring,
            planned.executionOrdinal)) {
        return fail(VN_CAPABILITY_UNAVAILABLE);
    }

    harken::PlayableRootMetadata metadata{};
    metadata.projectId = PlayableWorldProjectId(world);
    metadata.definitionKind = harken::PlayableKind::Container;
    metadata.definitionStableId = outerRoot.stableId;
    metadata.programSemanticFingerprint =
        outerRoot.expectedProgramSemanticFingerprint;
    metadata.worldGeneration = VariableControlWorldGeneration(world, nullptr);
    metadata.invocationEmitter = context.emitter;
    metadata.actionFiring =
        context.actionFiring;
    metadata.actionExecutionOrdinal = planned.executionOrdinal;
    if (!scratch->variableControlOuterRoot.Valid() ||
        !engine.playableInstances.SetPreparedRootMetadata(
            scratch->variableControlOuterRoot, PreparedServiceMetadata(metadata,
                engine.ResolvePlayableService(context.parentService)))) {
        return fail(VN_DEVICE_ERROR);
    }

    SharedVariableControlDecisionPlan decision{};
    if (CollectSharedVariableControlInputs(program, &decision) !=
        harken::GridEvaluationStatus::Ok) {
        return fail(VN_CAPABILITY_UNAVAILABLE);
    }
    if (!CheckDirectVariableControlInputs(context, decision)) return fail(context.result);
    if (!operations.PrepareVariables()) {
        return fail(context.result);
    }

    std::array<float, 64> values{};
    const harken::LogicCommitSequence overlaySequence =
        operations.CommitSequence(engine.logicCommits.Current());
    const bool immediateLane = context.initialVcUsesImmediateLane &&
        !VariableControlHasDynamicScheduleChildren(engine, world, program);
    const std::uint64_t overlayFrame =
        planned.deferredFrame != 0
            ? planned.deferredFrame
            : immediateLane ? ObserveVariableCall(engine).requestedEffectiveFrame
                            : context.admittedImmediateFrame;
    const bool materializedVariables = context.materializingDeferred &&
        context.materializationSequence != 0 && planned.deferredFrame != 0 &&
            !context.deferredChildIdentity.HasPreparation();
    const bool directInitialVariables = context.directRoot &&
        !VariableControlHasDynamicScheduleChildren(engine, world, program);
    const bool captureInitialVariables = !directInitialVariables && (context.originalSingleIssue.Valid() ||
        context.deferredChildIdentity.HasPreparation() || materializedVariables);
    ScopedActionVariableReadCut initialVariables{engine.variables};
    if (captureInitialVariables) {
        const bool captured = materializedVariables
            ? engine.variables.CaptureReadCut(context.emitter, context.ReadFrame(overlayFrame), context.materializationSequence,
                planned.executionOrdinal, &initialVariables.ref)
            : context.deferredParentFiring != 0
            ? engine.variables.CaptureActionReadCut(engine, context.emitter, context.ReadFrame(overlayFrame),
                context.deferredChildIdentity, planned.executionOrdinal, &initialVariables.ref)
            : engine.variables.CaptureActionReadCut(context.emitter, context.ReadFrame(overlayFrame),
                context.originalSingleIssue, planned.executionOrdinal, &initialVariables.ref, immediateLane);
        if (!captured) return fail(VN_BACKPRESSURE);
    }
    harken::BankVersionToken bank{};
    if (directInitialVariables) {
        if (!engine.variables.CaptureCurrentBank(context.emitter, decision.variableIds.data(),
                decision.variableCount, values.data(), &bank)) return fail(VN_BACKPRESSURE);
    } else if (captureInitialVariables) {
        if (!engine.variables.CaptureCurrentBank(context.emitter, nullptr, 0, nullptr, &bank))
            return fail(VN_BACKPRESSURE);
        const auto reader = engine.variables.ReadCutReader(initialVariables.ref);
        for (std::uint32_t input = 0; input < decision.variableCount; ++input)
            if (reader.Read(decision.variableIds[input], &values[input]) !=
                harken::VariableReadCutValueStatus::Value) return fail(VN_BACKPRESSURE);
    } else if (!engine.variables.CaptureCurrentBankWithPreparedOverlay(
            context.emitter, decision.variableIds.data(), decision.variableCount,
            context.ReadFrame(overlayFrame),
            overlaySequence, planned.executionOrdinal, values.data(),
            &bank)) {
        return fail(VN_BACKPRESSURE);
    }

    context.ApplyDeferredVariables(decision.variableIds.data(), decision.variableCount, values.data());
    const harken::GridEvaluationStatus evaluation =
        PrepareSharedVariableControlDecision(
            engine, world, program, values.data(), decision.variableCount,
            &decision);
    if (evaluation != harken::GridEvaluationStatus::Ok) {
        return fail(evaluation == harken::GridEvaluationStatus::Capacity
                        ? VN_NO_VOICE
                        : VN_CAPABILITY_UNAVAILABLE);
    }
    const harken::DiscreteGridSelection* selectedPtr =
        decision.discreteMatched ? &decision.discrete : nullptr;

    auto* row = engine.PrepareFreePlayableService();
    if (row == nullptr) {
        return fail(VN_NO_VOICE);
    }
    harken::PlayableStartRequest nestedRequest = outerRequest;
    nestedRequest.root = nestedRoot;
    const harken::LogicCommitSequence currentSequence =
        engine.logicCommits.Current();
    if (currentSequence == UINT64_MAX) {
        return fail(VN_RUNTIME_RECREATE_REQUIRED);
    }
    if (captureInitialVariables) {
        if (scratch->storage.initialVariableCut.Valid() ||
            scratch->storage.initialVariableService != nullptr) return fail(VN_DEVICE_ERROR);
        scratch->storage.initialVariableService = &engine.variables;
        scratch->storage.initialVariableCut = std::exchange(initialVariables.ref, {});
        if (scratch->initialNativeForestOwner.Valid())
            scratch->initialReadCutOwner = {engine.actionPlayStorage.IndexOf(scratch->storage), scratch->storage.generation};
    }
    harken::PlayableStartResult prepared{};
    if constexpr (std::is_same_v<WorldView, harken::PackPlaybackView>) {
        prepared = operations.PrepareVariableInitial(
            engine, world, scratch->packLease, nestedRequest, program,
            selectedPtr, decision.weights.data(), decision.weightCount, bank,
            *row,
            operations.CommitSequence(currentSequence), metadata,
            scratch, context.startFrame,
            immediateLane,
            captureInitialVariables ? &scratch->storage.initialVariableCut : nullptr,
            harken::VariablePlaybackOrder{context.ReadFrame(overlayFrame), overlaySequence, planned.executionOrdinal});
    } else {
        prepared = operations.PrepareVariableInitial(
            engine, world, nestedRequest, program, selectedPtr,
            decision.weights.data(), decision.weightCount, bank, *row,
            operations.CommitSequence(currentSequence), metadata,
            scratch, context.startFrame,
            immediateLane,
            captureInitialVariables ? &scratch->storage.initialVariableCut : nullptr,
            harken::VariablePlaybackOrder{context.ReadFrame(overlayFrame), overlaySequence, planned.executionOrdinal});
    }
    if (prepared.status != harken::PlayableStartStatus::Accepted) {
        if (context.directFailure != nullptr) *context.directFailure = prepared.status;
        return fail(MapImmediateActionPlayStatus(prepared.status));
    }

    operations.BindAttemptOrigin(*scratch);
    scratch->row->Invocation().actionFiring = metadata.actionFiring;
    if (!scratch->row->parentService.Valid())
        scratch->row->Invocation().actionExecutionOrdinal = planned.executionOrdinal;
    if (captureInitialVariables && !immediateLane) {
        auto& initialCut = scratch->storage.initialVariableCut;
        const bool sourcesReady = materializedVariables || context.claimedResetOrder.Valid()
            ? engine.variables.PrepareReadCutSources(engine, initialCut)
            : context.deferredParentFiring != 0
            ? engine.variables.PrepareActionReadCutSources(engine, initialCut, context.deferredChildIdentity)
            : engine.variables.PrepareActionReadCutSources(engine, initialCut, context.originalSingleIssue);
        if (!sourcesReady || engine.variables.PublishReadCut(initialCut, context.ReadFrame(overlayFrame)) ==
                harken::VariableReadCutStatus::Failed) return fail(VN_BACKPRESSURE);
    }
    if (!operations.CallPromoteInitialVariableControlQueuesToLane(*scratch, metadata.actionFiring))
        return fail(VN_DEVICE_ERROR);
    if (!operations.RecordStep(*scratch->row)) {
            return fail(VN_DEVICE_ERROR);
        }
    return true;
}

} // namespace harken_api
