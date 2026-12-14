#pragma once

#include "../Engine.h"
#include "../HarkenApiInternal.h"
#include "../container/TraversalPlan.h"
#include "../playback/ChildHandoff.h"
#include "../playback/PreparationContracts.h"
#include "../schedule/MaterializedSchedule.h"
#include "ImmediatePlan.h"

namespace harken_api {

harken::LogicCommitSequence ActionPlanCommitSequence(
    const ImmediateActionPlan& plan,
    harken::LogicCommitSequence currentSequence) noexcept;

bool BindInitialActionSelectionContext(ImmediateActionPlan& plan,
    const harken::EngineActionStepPlanRow& planned, harken::EngineActionPlayScratch& scratch,
    const harken::PlayableRefV1& root, harken::WorldGeneration world,
    std::uint64_t fingerprint) noexcept;

harken::ActionFiringStepResult MakeImmediateActionStepResult(
    const ImmediateActionPlan& plan,
    const harken::EngineActionStepPlanRow& planned,
    harken::ActionStepState state) noexcept;

bool ReleaseImmediateActionPlayableLease(
    harken::Engine& engine, harken::EngineActionPlayScratch* scratch,
    bool releasePackLease) noexcept;

bool ReleaseImmediateActionPlayableLease(
    harken::Engine& engine, harken::EngineActionPlayScratch* scratch,
    const ImmediateActionPlan* plan) noexcept;

bool ReleaseImmediateActionPlayableLease(
    harken::Engine& engine,
    harken::EngineActionPlayScratch* scratch) noexcept;

bool PrepareImmediateActionVariablePrefix(
    ImmediateActionPlan& plan,
    std::uint32_t executionOrdinalExclusive) noexcept;

bool ReleaseImmediateActionPlay(
    harken::Engine& engine, harken::EngineActionPlayScratch* scratch,
    const ImmediateActionPlan* plan,
    ImmediateActionReleaseWait* wait) noexcept;

bool ReleaseImmediateActionPlay(
    harken::Engine& engine,
    harken::EngineActionPlayScratch* scratch) noexcept;

bool PreparePlayableExecution(
    harken::Engine& engine, harken::EngineActionPlayScratch* scratch,
    harken::PlayableKind kind, const harken::MonitorRequestContext& playbackRequest,
    const harken::MonitorEmitterOrigin& emitterOrigin) noexcept;

bool PrepareSharedPlayablePath(
    harken::Engine& engine, harken::PlayableTreeExecutor& executor,
    harken::PlayableInstanceHandle rootInstance,
    std::uint64_t rootScheduleEpoch,
    const std::array<harken::PlayableRefV1,
                     harken::kSelectionPathNodeCapacity>& containers,
    const std::array<const harken::ContainerProgramViewV3*,
                     harken::kSelectionPathNodeCapacity>& programs,
    const std::array<harken::PlayableKind,
                     harken::kSelectionPathNodeCapacity>& childKinds,
    const std::array<std::uint32_t,
                     harken::kSelectionPathNodeCapacity>& loopLimits,
    std::uint32_t containerCount,
    const std::array<harken::MonitorContentIdentity,
                     harken::kSelectionPathNodeCapacity>& childIdentities) noexcept;

harken::SelectionMemoryStatusV1 PrepareSharedSelectionPlay(
    harken::Engine& engine, const harken::SelectionMemoryKeyV1& key,
    const harken::ContainerProgramViewV3* program,
    std::uint64_t worldSemanticFingerprint, VnObjectId rootStableId,
    std::uint64_t callerSeed, std::uint64_t acceptedPostOrdinal,
    std::uint32_t pathCount, const harken::SelectionPathNodeV1* path,
    std::uint32_t occurrenceOrdinal, std::uint64_t ticket,
    std::uint32_t eventIndex, std::uint64_t executeFrame,
    harken::PreparedSelectionPlayV1* prepared,
    std::uint32_t* selectedChildOrdinal,
    std::uint32_t loopIteration,
    const harken::EngineSelectionPreparation& preparation,
    std::uint32_t operationIndex) noexcept;

bool ValidatePlayableExecution(
    const harken::EngineActionPlayScratch* scratch) noexcept;

struct ScopedActionVariableReadCut {
    harken::VariableServiceV1& variables;
    harken::VariableReadCutRef ref{};
    bool borrowed = false;
    ~ScopedActionVariableReadCut() {
        if (!ref.Valid() || borrowed) return;
        const bool released = variables.ReleaseReadCut(ref);
        assert(released);
        (void)released;
    }
};

bool PrepareImmediateActionQueueInstance(
    harken::Engine& engine,
    harken::EngineActionPlayScratch* scratch,
    harken::EnginePlayableServiceRow& row,
    const harken::ContainerProgramViewV3& program,
    const harken::EffectiveQueueState& initial,
    const harken::EffectiveQueueState& resetInitial,
    bool hasContinuation,
    std::uint32_t currentChildOrdinal,
    const harken::PlayableRefV1& selectedPlayable,
    harken::PlayableInstanceHandle ownerInstance,
    std::uint64_t ownerScheduleEpoch,
    std::uint64_t worldGeneration,
    std::uint64_t emitter, bool signalOnlyNoOverlap, bool prepareTerminalOccurrence,
    QueueActionInitialization action) noexcept;

} // namespace harken_api
