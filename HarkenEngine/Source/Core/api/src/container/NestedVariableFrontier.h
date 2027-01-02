#pragma once

#include "../Engine.h"
#include "../HarkenApiInternal.h"
#include "../PlayableRuntime.h"
#include "../action/ImmediatePlan.h"
#include "../playback/ChildHandoff.h"
#include "../playback/InitialFrontier.h"
#include "../playback/PreparationContracts.h"
#include "../schedule/MaterializedSchedule.h"
#include "TraversalPlan.h"

namespace harken_api {

harken::PlayableStartResult PrepareVariableControlInitial(
    harken::Engine& engine,
    const harken::PlayableWorldViewV1& world,
    const harken::PlayableStartRequest& request,
    const harken::ContainerProgramViewV3& program,
    const harken::DiscreteGridSelection* discrete,
    const harken::ContinuousGridWeight* continuous,
    std::uint32_t continuousCount,
    harken::BankVersionToken bank,
    harken::EnginePlayableServiceRow& row,
    harken::LogicCommitSequence provisionalTicket,
    const harken::PlayableRootMetadata& rootMetadata,
    harken::EngineActionPlayScratch* scratch,
    std::uint64_t admittedStartFrame = 0,
    bool pendingImmediateLane = false,
    harken::VariableReadCutRef* initialVariableCut = nullptr,
    harken::VariablePlaybackOrder initialVariableOrder = {},
    ContainerPreparationContext* schedulePreparation = nullptr) noexcept;

harken::PlayableStartResult PrepareVariableControlInitial(
    harken::Engine& engine,
    const harken::PackPlaybackView& world,
    const harken::PackPartitionLease& packLease,
    const harken::PlayableStartRequest& request,
    const harken::ContainerProgramViewV3& program,
    const harken::DiscreteGridSelection* discrete,
    const harken::ContinuousGridWeight* continuous,
    std::uint32_t continuousCount,
    harken::BankVersionToken bank,
    harken::EnginePlayableServiceRow& row,
    harken::LogicCommitSequence provisionalTicket,
    const harken::PlayableRootMetadata& rootMetadata,
    harken::EngineActionPlayScratch* scratch,
    std::uint64_t admittedStartFrame = 0,
    bool pendingImmediateLane = false,
    harken::VariableReadCutRef* initialVariableCut = nullptr,
    harken::VariablePlaybackOrder initialVariableOrder = {},
    ContainerPreparationContext* schedulePreparation = nullptr) noexcept;

enum class InitialFrontierPrepareStatus : std::uint8_t {
    Ready,
    // Batch precheck refused before any write. No frontier activation exists yet.
    TransientAdmission,
    Failed,
    FailedCapacity,
    FailedGenerationExhausted
};

template <typename WorldView>
bool PrepareNestedVariableControlOuterTree(
    harken::Engine& engine,
    const WorldView& world,
    const harken::PlayableStartRequest& request,
    const harken::SelectionPathNodeV1* path,
    std::uint32_t pathCount,
    harken::EngineActionPlayScratch* scratch,
    harken::ActionFiringHandle actionFiring = 0,
    std::uint32_t actionExecutionOrdinal = UINT32_MAX,
    harken::PlayableInstanceHandle preparedParent = 0) noexcept {
    if (scratch == nullptr || path == nullptr || pathCount == 0 ||
        pathCount > harken::kSelectionPathNodeCapacity ||
        request.root.kind != harken::PlayableKindV1::Container ||
        scratch->variableControlNested ||
        scratch->variableControlOuterRoot.Valid()) {
        return false;
    }
    const auto authority = [&]() noexcept {
        if constexpr (std::is_same_v<WorldView, harken::PackPlaybackView>) {
            return harken::PlayableExecutionAuthority::Pack(world);
        } else {
            return harken::PlayableExecutionAuthority::Current(world);
        }
    }();
    const auto resolve = [&](const harken::PlayableRefV1& ref) noexcept
        -> const harken::ContainerProgramViewV3* {
        const harken::ContainerProgramViewV3* program = nullptr;
        return ResolveSharedContainerProgram(
                   authority, world, ref, &program)
            ? program
            : nullptr;
    };
    const auto loopLimitFor = [&](VnObjectId stableId) noexcept {
        return ReadPlayableLoopCount(world, stableId);
    };
    const auto* rootProgram = resolve(request.root);
    if (rootProgram == nullptr ||
        rootProgram->mode == harken::ContainerModeV1::VariableControl) {
        return false;
    }
    harken::PlayableRootMetadata metadata{};
    metadata.projectId = PlayableWorldProjectId(world);
    metadata.definitionKind = harken::PlayableKind::Container;
    metadata.definitionStableId = request.root.stableId;
    metadata.programSemanticFingerprint =
        request.root.expectedProgramSemanticFingerprint;
    metadata.worldGeneration = VariableControlWorldGeneration(world, nullptr);
    metadata.invocationEmitter = request.emitter;
    metadata.actionFiring = actionFiring;
    metadata.actionExecutionOrdinal = actionExecutionOrdinal;
    if (!engine.playableInstances.PrepareAcquire(
            harken::PlayableKind::Container, preparedParent,
            &scratch->variableControlOuterRoot, request.playbackRequest, request.emitterOrigin) ||
        !engine.playableInstances.SetPreparedRootMetadata(
            scratch->variableControlOuterRoot, metadata) ||
        !engine.containerPlayback.Prepare(
            engine.playableInstances,
            scratch->variableControlOuterRoot.Handle(),
            scratch->variableControlOuterRoot.ScheduleEpoch(),
            rootProgram->containerStableId,
            rootProgram->programSemanticFingerprint,
            static_cast<std::uint8_t>(rootProgram->mode),
            loopLimitFor(rootProgram->containerStableId),
            &scratch->variableControlOuterContainerRow)) {
        if (scratch->variableControlOuterContainerRow.Valid()) {
            (void)engine.containerPlayback.Cancel(
                &scratch->variableControlOuterContainerRow);
        }
        if (scratch->variableControlOuterRoot.Valid()) {
            (void)engine.playableInstances.CancelPrepared(
                &scratch->variableControlOuterRoot);
        }
        return false;
    }
    const auto fail = [&]() noexcept {
        if (scratch->variableControlOuterTreeTokensAdopted) {
            (void)scratch->playableTreeExecutor.Cancel(
                engine.playableInstances);
            scratch->variableControlOuterTreeTokensAdopted = false;
        }
        for (std::uint32_t index =
                 scratch->variableControlOuterPathContainerRowCount;
             index-- > 0;) {
            (void)engine.containerPlayback.Cancel(
                &scratch->variableControlOuterPathContainerRows[index]);
        }
        for (std::uint32_t index = scratch->variableControlOuterPathChildCount;
             index-- > 0;) {
            (void)engine.playableInstances.CancelPrepared(
                &scratch->variableControlOuterPathChildren[index]);
        }
        if (scratch->variableControlOuterContainerRow.Valid()) {
            (void)engine.containerPlayback.Cancel(
                &scratch->variableControlOuterContainerRow);
        }
        if (scratch->variableControlOuterRoot.Valid()) {
            (void)engine.playableInstances.CancelPrepared(
                &scratch->variableControlOuterRoot);
        }
        scratch->variableControlOuterPathContainerRowCount = 0;
        scratch->variableControlOuterPathChildCount = 0;
        return false;
    };

    ObservePreparedContent(engine, scratch->variableControlOuterRoot, MonitorContentFor(world, request.root));
    harken::PlayableInstanceHandle parent =
        scratch->variableControlOuterRoot.Handle();
    const harken::ContainerProgramViewV3* currentProgram = rootProgram;
    for (std::uint32_t index = 0; index + 1u < pathCount; ++index) {
        const harken::ContainerChildProgramViewV2* child = nullptr;
        if (!ResolveSharedContainerChild(
                authority, *currentProgram, path[index].childOrdinal,
                &child) ||
            child == nullptr ||
            child->playable.kind != harken::PlayableKindV1::Container ||
            scratch->variableControlOuterPathChildCount >=
                scratch->variableControlOuterPathChildren.size() ||
            scratch->variableControlOuterPathContainerRowCount >=
                scratch->variableControlOuterPathContainerRows.size() ||
            !engine.playableInstances.PrepareAcquire(
                harken::PlayableKind::Container, parent,
                &scratch->variableControlOuterPathChildren[
                    scratch->variableControlOuterPathChildCount])) {
            return fail();
        }
        auto& childPrepared = scratch->variableControlOuterPathChildren[
            scratch->variableControlOuterPathChildCount++];
        ObservePreparedContent(engine, childPrepared, MonitorContentFor(world, child->playable));
        const auto childHandle = childPrepared.Handle();
        const auto childEpoch = childPrepared.ScheduleEpoch();
        const auto* childProgram = resolve(child->playable);
        if (childProgram == nullptr ||
            childProgram->mode == harken::ContainerModeV1::VariableControl ||
            !engine.containerPlayback.Prepare(engine.playableInstances, childHandle, childEpoch, childProgram->containerStableId,
                childProgram->programSemanticFingerprint,
                static_cast<std::uint8_t>(childProgram->mode),
                loopLimitFor(childProgram->containerStableId),
                &scratch->variableControlOuterPathContainerRows[
                    scratch->variableControlOuterPathContainerRowCount])) {
            return fail();
        }
        ++scratch->variableControlOuterPathContainerRowCount;
        parent = childHandle;
        currentProgram = childProgram;
    }
    const harken::ContainerChildProgramViewV2* finalChild = nullptr;
    if (!ResolveSharedContainerChild(
            authority, *currentProgram, path[pathCount - 1u].childOrdinal,
            &finalChild) ||
        finalChild == nullptr ||
        finalChild->playable.kind != harken::PlayableKindV1::Container) {
        return fail();
    }
    const auto* finalProgram = resolve(finalChild->playable);
    if (finalProgram == nullptr ||
        finalProgram->mode != harken::ContainerModeV1::VariableControl) {
        return fail();
    }

    // Keep the complete outer path in the same executor transaction as the
    // nested VariableControl start.  The adapter-owned tokens remain in the
    // scratch object for identity publication, while the executor becomes
    // their single cancellation/commit owner.
    scratch->variableControlOuterTreeTokensAdopted = true;
    // A scheduled child is anchored to a parent prepared by another executor.
    // Keep its outer reservation as the link anchor for that parent transaction.
    const bool adopted = preparedParent != 0
        ? scratch->playableTreeExecutor.AdoptPreparedInstance(
              engine.playableInstances, &scratch->variableControlOuterRoot)
        : scratch->playableTreeExecutor.AdoptPreparedInstanceReservation(
              &scratch->variableControlOuterRoot);
    if (!adopted) return fail();
    for (std::uint32_t index = 0;
         index < scratch->variableControlOuterPathChildCount; ++index) {
        if (!scratch->playableTreeExecutor.AdoptPreparedInstanceReservation(
                &scratch->variableControlOuterPathChildren[index])) {
            return fail();
        }
    }
    if (!scratch->playableTreeExecutor.AdoptPreparedContainerReservation(
            &scratch->variableControlOuterContainerRow)) {
        return fail();
    }
    for (std::uint32_t index = 0;
         index < scratch->variableControlOuterPathContainerRowCount; ++index) {
        if (!scratch->playableTreeExecutor.AdoptPreparedContainerReservation(
                &scratch->variableControlOuterPathContainerRows[index])) {
            return fail();
        }
    }
    scratch->variableControlParentInstance = parent;
    scratch->variableControlParentEpoch =
        pathCount == 1u ? scratch->variableControlOuterRoot.ScheduleEpoch()
            : scratch->variableControlOuterPathChildren[pathCount - 2u].ScheduleEpoch();
    scratch->variableControlNested = true;
    scratch->variableControlOuterRootMetadata = metadata;
    scratch->variableControlNestedPrefixCount = pathCount;
    for (std::uint32_t index = 0; index < pathCount; ++index) {
        scratch->variableControlNestedPrefixPath[index] = path[index];
        scratch->variableControlNestedPrefixOrdinals[index] =
            path[index].childOrdinal;
    }
    return true;
}

} // namespace harken_api
