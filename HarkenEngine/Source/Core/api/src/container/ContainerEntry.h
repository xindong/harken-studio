#pragma once

#include "../Engine.h"
#include "../HarkenApiInternal.h"
#include "../PlayableRuntime.h"
#include "../action/ActionSelection.h"
#include "../action/ImmediatePlan.h"
#include "../playback/ChildHandoff.h"
#include "../playback/InitialFrontier.h"
#include "../playback/PreparationContracts.h"
#include "PreparationContext.h"
#include "TraversalPlan.h"

namespace harken_api {

bool ResolveContainerInitialAdmission(ContainerPreparationContext& context,
    harken::EngineActionPlayScratch& scratch, harken::EnginePlayableServiceRow& resource,
    harken::ParentAudioGroupRef nativeGroup, std::uint16_t nativeMember,
    harken::ParentAudioGroupRef* outGroup, std::uint16_t* outMember, bool* queueRouted) noexcept;

bool BorrowInitialForestReadCut(ContainerPreparationContext& context,
    ScopedActionVariableReadCut& borrowed) noexcept;

ContainerPreparationContext MakeActionContainerPreparationContext(
    ImmediateActionPlan& plan, std::uint32_t stepIndex) noexcept;

ContainerMixedTerminalResult PrepareContainerMixedScheduleTerminal(ContainerPreparationContext& context,
    harken::EngineActionPlayScratch& scratch, const ContainerMixedTerminalRequest& selected) noexcept;

bool UsesInitialScheduleTerminal(const harken::EngineActionPlayScratch& scratch,
    const SharedInitialFrontier& frontier) noexcept;

bool DelegatesInitialQueueChild(const ContainerPreparationContext& context,
    const harken::EngineActionPlayScratch& scratch, const SharedInitialFrontier& frontier,
    const harken::ContainerProgramViewV3* program, bool directStaticSound = false) noexcept;

ContainerMixedTerminalResult TryPrepareContainerMixedTerminal(ContainerPreparationContext& context,
    harken::EngineActionPlayScratch& scratch, const harken::PlayableRefV1& root,
    const SharedInitialFrontier& frontier, const harken::SelectionPathNodeV1* path,
    std::uint32_t pathCount, const harken::ContainerProgramViewV3* parentProgram,
    const harken::ContainerChildProgramViewV2* authoredChild, bool delegateContainer = false) noexcept;

bool ResolveScheduleVariableAncestor(harken::Engine& engine,
    const harken::EnginePlayableServiceRow& service, bool* found) noexcept;

bool PrepareScheduleContainerQueueResources(ContainerPreparationContext& context,
    harken::EngineActionPlayScratch& scratch) noexcept;

bool NeedsRelativeScheduleAck(const ImmediateActionPlan& plan,
    const harken::EngineActionStepPlanRow& planned) noexcept;

bool ActionNeedsMusicSelection(const ImmediateActionPlan& plan) noexcept;

bool CollectInitialScheduleTransport(harken::Engine& engine,
    harken::EngineActionPlayScratch& root, std::uint32_t& commandCount,
    std::uint32_t& frameCount, bool& hasPagePlay) noexcept;

bool PrepareInitialScheduleOwners(harken::Engine& engine,
    harken::EngineActionPlayScratch& root, harken::LogicCommitSequence sequence) noexcept;

bool PrepareMixedScheduleExecution(ContainerPreparationContext& context,
    harken::EngineActionPlayScratch& scratch) noexcept;

harken::PlayableStartResult PrepareDirectPlayableStart(
    harken::Engine& engine, const harken::PlayableWorldViewV1& world,
    const harken::PlayableStartRequest& request, std::uint64_t admittedFrame) noexcept;

bool PrepareImmediateActionPlay(
    ImmediateActionPlan& plan, std::uint32_t plannedStepIndex,
    harken::EngineActionPlayScratch* scratch) noexcept;

bool ReleaseImmediateActionStops(ImmediateActionPlan& plan) noexcept;

} // namespace harken_api
