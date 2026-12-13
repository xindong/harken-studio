#pragma once

#include "../Engine.h"
#include "../HarkenApiInternal.h"
#include "../action/ActionSelection.h"
#include "../action/DeferredAction.h"
#include "../playback/ChildHandoff.h"
#include "../playback/PreparationContracts.h"
#include "TrackPlayback.h"
#include "TraversalPlan.h"

namespace harken_api {

template <typename AuthorityView>
ContainerTraversalStep ClassifySharedContainerTraversalStep(
    harken::Engine& engine,
    const harken::PlayableExecutionAuthority& authority,
    const AuthorityView& view,
    const harken::PlayableRefV1& current) noexcept {
    ContainerTraversalStep out{};
    if (!ResolveSharedContainerProgram(
            authority, view, current, &out.program,
            &out.canonicalParent) || out.program == nullptr) {
        out.status = ContainerTraversalStatus::UnknownProgram;
        return out;
    }
    if (out.program->mode == harken::ContainerModeV1::VariableControl) {
        out.mode = ContainerTraversalMode::VariableControl;
        out.status = ContainerTraversalStatus::Ok;
        return out;
    }
    if (out.program->mode == harken::ContainerModeV1::SequenceQueue ||
        out.program->mode == harken::ContainerModeV1::RandomQueue) {
        out.mode = ContainerTraversalMode::Queue;
        out.status = ContainerTraversalStatus::Ok;
        return out;
    }
    if (out.program->mode != harken::ContainerModeV1::Random &&
        out.program->mode != harken::ContainerModeV1::Sequence) {
        out.status = ContainerTraversalStatus::UnsupportedMode;
        return out;
    }
    out.mode = ContainerTraversalMode::Selection;
    out.status = ContainerTraversalStatus::Ok;
    return out;
}

template <typename AuthorityView>
ContainerTraversalStep PrepareSharedContainerSelectionStep(
    harken::Engine& engine,
    const harken::PlayableExecutionAuthority& authority,
    const AuthorityView& view, ContainerTraversalStep out,
    const ContainerTraversalRequest& request) noexcept {
    if (out.status != ContainerTraversalStatus::Ok ||
        out.mode != ContainerTraversalMode::Selection ||
        out.program == nullptr ||
        request.pathCount > harken::kSelectionPathNodeCapacity ||
        (request.pathCount != 0 && request.path == nullptr)) {
        out.status = ContainerTraversalStatus::SelectionFailed;
        return out;
    }

    harken::SelectionMemoryKeyV1 key{};
    key.world = request.worldGeneration;
    key.containerStableId = out.program->containerStableId;
    key.programSemanticFingerprint =
        out.program->programSemanticFingerprint;
    key.memoryScope = out.program->memoryScope;
    if (out.program->memoryScope == harken::MemoryScopeV1::Emitter) {
        if (request.emitter == 0) {
            out.status = ContainerTraversalStatus::EmitterRequired;
            return out;
        }
        key.emitterSlot = static_cast<std::uint32_t>(request.emitter);
        key.emitterGeneration =
            static_cast<std::uint32_t>(request.emitter >> 32);
    } else if (out.program->memoryScope == harken::MemoryScopeV1::Global) {
        key.emitterSlot = UINT32_MAX;
    } else {
        out.status = ContainerTraversalStatus::InvalidMemoryScope;
        return out;
    }

    if (request.ownership == ContainerTraversalOwnership::DirectDelta) {
        if (request.delta == nullptr) {
            out.status = ContainerTraversalStatus::SelectionFailed;
            return out;
        }
        const harken::SelectionAppendResultV1 appended =
            AppendSharedSelectionPlay(
                engine, key, out.program,
                request.worldSemanticFingerprint, request.rootStableId,
                request.callerSeed, request.acceptedPostOrdinal,
                request.pathCount, request.path,
                request.occurrenceOrdinal, request.ticket,
                request.eventIndex, request.executeFrame);
        out.selectionStatus = appended.status;
        if (appended.status != harken::SelectionMemoryStatusV1::Ok ||
            !appended.delta) {
            out.status = ContainerTraversalStatus::SelectionFailed;
            return out;
        }
        *request.delta = appended.delta;
        const harken::SelectionDeltaViewV1 selected =
            engine.selectionMemory.Delta(appended.delta);
        if (!selected.live ||
            selected.status != harken::SelectionMemoryStatusV1::Ok) {
            (void)engine.selectionMemory.CancelDelta(appended.delta);
            *request.delta = {};
            out.status = ContainerTraversalStatus::SelectionFailed;
            return out;
        }
        out.selectedChildOrdinal = selected.selectedChildOrdinal;
    } else {
        if (request.prepared == nullptr && request.preparation.mode !=
                harken::EngineSelectionPreparationMode::PendingReplacement) {
            out.status = ContainerTraversalStatus::SelectionFailed;
            return out;
        }
        out.selectionStatus = PrepareSharedSelectionPlay(
            engine, key, out.program,
            request.worldSemanticFingerprint, request.rootStableId,
            request.callerSeed, request.acceptedPostOrdinal,
            request.pathCount, request.path,
            request.occurrenceOrdinal, request.ticket,
            request.eventIndex, request.executeFrame, request.prepared,
            &out.selectedChildOrdinal, request.loopIteration, request.preparation, request.operationIndex);
        if (out.selectionStatus != harken::SelectionMemoryStatusV1::Ok) {
            out.status = ContainerTraversalStatus::SelectionFailed;
            return out;
        }
    }

    const harken::ContainerProgramViewV3* resolvedProgram = nullptr;
    if (!ResolveSharedContainerChild(
            authority, view, out.canonicalParent,
            out.selectedChildOrdinal, &resolvedProgram, &out.child,
            &out.canonicalParent, &out.canonicalChild) ||
        resolvedProgram != out.program || out.child == nullptr) {
        if (request.ownership == ContainerTraversalOwnership::DirectDelta) {
            (void)engine.selectionMemory.CancelDelta(*request.delta);
            *request.delta = {};
        } else {
            if (!request.preparation.Cancel(engine.selectionMemory, request.prepared))
                out.selectionStatus = harken::SelectionMemoryStatusV1::RuntimeRecreateRequired;
        }
        out.status = ContainerTraversalStatus::ChildResolutionFailed;
        return out;
    }
    if (request.materializedOrdinal != nullptr)
        *request.materializedOrdinal = out.selectedChildOrdinal;
    out.pathNode = MakeContainerSelectionPathNode(
        out.canonicalParent.stableId, out.selectedChildOrdinal);
    out.status = ContainerTraversalStatus::Ok;
    return out;
}

template <typename AuthorityView, typename RequestFactory,
          typename FailureHandler, typename SelectionHandler,
          typename QueueHandler, typename VariableControlHandler>
bool DriveSharedContainerTraversal(
    harken::Engine& engine,
    const harken::PlayableExecutionAuthority& authority,
    const AuthorityView& view, harken::PlayableRefV1* current,
    RequestFactory&& makeRequest, FailureHandler&& onFailure,
    SelectionHandler&& onSelection, QueueHandler&& onQueue,
    VariableControlHandler&& onVariableControl) noexcept {
    if (current == nullptr) return false;
    while (current->kind == harken::PlayableKindV1::Container) {
        ContainerTraversalStep step = ClassifySharedContainerTraversalStep(
            engine, authority, view, *current);
        if (step.status != ContainerTraversalStatus::Ok) {
            onFailure(step);
            return false;
        }
        if (step.mode == ContainerTraversalMode::Selection) {
            ContainerTraversalRequest request{};
            if (!makeRequest(&request)) return false;
            step = PrepareSharedContainerSelectionStep(
                engine, authority, view, step, request);
            if (step.status != ContainerTraversalStatus::Ok) {
                onFailure(step);
                return false;
            }
        }

        ContainerTraversalDirective directive =
            ContainerTraversalDirective::Fail;
        switch (step.mode) {
        case ContainerTraversalMode::Selection:
            directive = onSelection(step);
            break;
        case ContainerTraversalMode::Queue:
            directive = onQueue(step);
            break;
        case ContainerTraversalMode::VariableControl:
            directive = onVariableControl(step);
            break;
        }
        if (directive == ContainerTraversalDirective::Fail) return false;
        if (directive == ContainerTraversalDirective::Stop) return true;
    }
    return true;
}

} // namespace harken_api
