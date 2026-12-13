#pragma once

#include "../Engine.h"
#include "../HarkenApiInternal.h"
#include "../action/ImmediatePlan.h"
#include "../playback/ChildHandoff.h"
#include "../playback/InitialFrontier.h"
#include "../playback/PreparationContracts.h"
#include "PreparationContext.h"
#include "TraversalPlan.h"
#include "VariableSelection.h"

namespace harken_api {

bool ConsumeNaturalScheduleAggregateChild(
    harken::Engine& engine, harken::EnginePlayableServiceRow& parent,
    harken::PlayableInstanceHandle child) noexcept;

bool ServiceScheduleChildRecord(
    harken::Engine& engine, harken::EnginePlayableServiceRow& row,
    harken::EngineScheduleAggregateChild& child) noexcept;

bool IsNativeScheduleContainerWrapper(harken::Engine& engine,
    const harken::EnginePlayableServiceRow& row) noexcept;

bool ServiceScheduleTerminalChild(
    harken::Engine& engine, harken::EnginePlayableServiceRow& row,
    std::uint64_t observedAudioSequence, std::uint64_t* blockingFrame,
    std::uint64_t* requiredPublicationFrame) noexcept;

bool ServiceNativeQueueMusicTransition(harken::Engine& engine, harken::EnginePlayableServiceRow& row,
    std::uint64_t observed, std::uint64_t* blocking, std::uint64_t* publication) noexcept;

bool ReconcileRetiringQueueArrival(harken::Engine& engine,
    harken::EnginePlayableServiceRow& row, std::uint64_t observedAudioSequence) noexcept;

bool IsStartedSingleSound(const harken::EnginePlayableServiceRow& row) noexcept;

bool IsStartedRootSound(const harken::EnginePlayableServiceRow& row) noexcept;

bool WaitingForQueueChildPromotion(harken::Engine& engine,
    const harken::EnginePlayableServiceRow& row) noexcept;

bool ServiceStartedSingleSound(harken::Engine& engine,
    harken::EnginePlayableServiceRow& row,
    const harken::EnginePlayableMemberRecord* resolvedMember = nullptr) noexcept;

bool ServiceStartedRootSound(harken::Engine& engine,
    harken::EnginePlayableServiceRow& row) noexcept;

bool HasNoPendingStartedSoundWork(const harken::EnginePlayableServiceRow& row) noexcept;

bool ServiceStartedRootSoundWithoutPendingWork(harken::Engine& engine,
    harken::EnginePlayableServiceRow& row) noexcept;

bool PrepareImmediateActionSingleLeafPlay(
    ImmediateActionPlan& plan, std::uint32_t plannedStepIndex,
    harken::EngineActionPlayScratch* scratch,
    const harken::PlayableRefV1& root,
    const std::uint32_t* selectedOrdinals,
    std::uint32_t selectionCount,
    harken::PlayableKind instanceKind,
    bool enablePendingImmediate = false,
    bool retainOriginalQueueCurrentSource = false) noexcept;

harken::EngineActionPlayScratch* MusicQueuePositionOwner(harken::Engine& engine,
    harken::EngineActionPlayScratch& scratch) noexcept;

bool BuildMusicQueuePositionKey(harken::Engine& engine,
    const harken::ContainerProgramViewV3& program, const ContainerPreparationContext& context,
    std::span<const std::uint32_t> localPrefix, const harken::EngineScheduleAggregateChild* plannedChild,
    harken::EngineMusicQueuePosition& key);

bool SameMusicQueuePosition(const harken::EngineMusicQueuePosition& candidate,
    const harken::EngineMusicQueuePosition& key) noexcept;

void RecordDirectTraversalFailure(ContainerPreparationContext& context,
    const ContainerTraversalStep& traversal) noexcept;

bool AdmitDirectQueueFrontier(ContainerPreparationContext& context,
    harken::EngineActionPlayScratch& scratch, const SharedInitialFrontier& frontier) noexcept;

bool CheckDirectVariableControlInputs(ContainerPreparationContext& context,
    const SharedVariableControlDecisionPlan& decision) noexcept;

bool PrepareScheduleContainerExecution(ContainerPreparationContext& context,
    harken::EngineActionPlayScratch& scratch) noexcept;

bool PrepareImmediateActionSingleLeafPlay(
    ImmediateActionPlan& plan, std::uint32_t plannedStepIndex,
    harken::EngineActionPlayScratch* scratch,
    const harken::PlayableRefV1& root,
    const std::uint32_t* selectedOrdinals,
    std::uint32_t selectionCount,
    harken::PlayableKind instanceKind,
    bool enablePendingImmediate,
    bool retainOriginalQueueCurrentSource) noexcept;

bool FillMusicOrdinaryFrontiers(harken::Engine& engine, harken::EnginePlayableServiceRow& row,
    std::uint64_t prepareThrough, std::uint64_t* blockingFrame, std::size_t depth = 0) noexcept;

} // namespace harken_api
