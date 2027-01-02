#pragma once

#include "../Engine.h"
#include "../HarkenApiInternal.h"
#include "../action/ImmediatePlan.h"
#include "../playback/ChildHandoff.h"
#include "../playback/InitialFrontier.h"
#include "../playback/PreparationContracts.h"
#include "TraversalPlan.h"

namespace harken_api {

bool ReleaseUnpublishedSourceTerminal(
    harken::Engine& engine, harken::SourceTerminalToken& token) noexcept;

bool ValidatePreparedOccurrenceOwner(void* opaque) noexcept;

bool CommitPreparedOccurrenceOwner(void* opaque,
                                   std::uint64_t) noexcept;

harken::MonitorContentIdentity MonitorVariableControlContentFor(
    const harken::Engine& engine, const harken::EnginePlayableServiceRow& row,
    const harken::PlayableRefV1& content) noexcept;

QueueRootPlanStatus ResolveQueueEmitterIdentity(
    harken::ContainerModeV1 mode, harken::MemoryScopeV1 memoryScope,
    bool resumePosition, std::uint64_t emitter,
    QueueEmitterIdentity* out) noexcept;

bool PrepareSharedQueueFrontierPlan(
    harken::Engine& engine, const harken::ContainerProgramViewV3& program,
    const harken::RandomQueueSeedContext& seed, bool randomQueue,
    const harken::EffectiveQueueState& initial,
    QueueFrontierPlan* out, bool initializeSequenceChild = false) noexcept;

QueueRootPlanStatus ApplyQueueInitializationReset(const QueueRootPlanRequest& request,
    QueueRootPlan* out) noexcept;

bool CancelPreparedOccurrenceOwner(void* opaque) noexcept;

bool ValidatePreparedServiceOwner(harken::Engine* engine,
                                  const harken::EnginePlayableServiceRow* row) noexcept;

bool ValidatePreparedServiceCommitRouting(harken::Engine* engine,
                                harken::EnginePlayableServiceRow* row) noexcept;

extern SharedInitialFrontier g_directMaterialization;

extern SharedInitialFrontier g_actionQueueFrontier;

extern SharedInitialFrontier g_actionNestedQueueFrontier;

extern SharedInitialFrontier g_actionTerminalFrontier;

bool PrepareFrontierCoordinator(harken::Engine& engine,
    harken::EngineActionPlayScratch& scratch,
    const harken::FrontierOwnerIdentity& owner, std::uint64_t world,
    std::uint64_t fingerprint, std::uint64_t frame, harken::LogicCommitSequence ticket,
    bool immediateLane = false, VnRuntimeFaultCategory* failure = nullptr) noexcept;

bool ResolveNativeEntryPublicIdentity(harken::Engine& engine,
    const harken::EnginePlayableServiceRow& row,
    harken::PlayableInstanceHandle* instance, std::uint64_t* epoch) noexcept;

harken::FrontierOwnerIdentity NativeEntryOwnerIdentity(harken::Engine& engine,
    const harken::EnginePlayableServiceRow& service) noexcept;

bool OwnsScheduledSelectionReadCut(const harken::EngineActionPlayScratch& scratch) noexcept;

bool PrepareQueueSignalEntryDependencies(harken::Engine& engine,
    harken::EngineActionPlayScratch& root) noexcept;

bool MatchesNativeEntryCoordinatorReservation(harken::Engine& engine,
    harken::EngineActionPlayScratch& root,
    const harken::DecisionReserveRequest& request) noexcept;

bool PrepareNativeEntrySeedDependencies(harken::Engine& engine,
    harken::EngineActionPlayScratch& root, harken::EnginePlayableServiceRow& seed) noexcept;

bool ValidateNativeEntryPrerequisite(harken::Engine& engine,
    const harken::EngineActionPlayScratch& scratch) noexcept;

bool BindPreparedFrontierCoordinator(harken::Engine& engine,
    harken::EngineActionPlayScratch& scratch, std::uint32_t entryEventCount) noexcept;

bool PrepareImmediateActionSoundPlay(
    ImmediateActionPlan& plan, std::uint32_t plannedStepIndex,
    harken::EngineActionPlayScratch* scratch) noexcept;

} // namespace harken_api
