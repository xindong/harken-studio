#pragma once

#include "../Engine.h"
#include "../HarkenApiInternal.h"
#include "../PlayableRuntime.h"
#include "../action/ImmediatePlan.h"
#include "../playback/ChildHandoff.h"
#include "../playback/PreparationContracts.h"
#include "NestedVariableFrontier.h"
#include "TraversalPlan.h"

namespace harken_api {

bool RollbackCommittedVariableControlInitial(
    harken::Engine& engine,
    harken::EngineActionPlayScratch* scratch,
    const ImmediateActionPlan* plan = nullptr,
    ImmediateActionReleaseWait* wait = nullptr) noexcept;

InitialFrontierPrepareStatus FrontierFailure(VnRuntimeFaultCategory category) noexcept;

bool RegisterNestedVariableControlInitialOwners(harken::Engine& engine,
    harken::EngineActionPlayScratch& scratch,
    harken::EnginePlayableServiceRow* mappingOwner) noexcept;

bool CancelUncommittedNestedVariableControlInitialResources(harken::Engine& engine,
    harken::EngineActionPlayScratch& scratch) noexcept;

bool PrepareInitialVariableControlOwners(harken::Engine& engine,
    harken::EngineActionPlayScratch* scratch) noexcept;

bool BuildInitialVcLaneMemberManifest(harken::Engine& engine,
    const harken::EnginePlayableServiceRow& row,
    harken::ScheduleGroupSliceIdentity identity, harken::TimelineArmToken arm,
    harken::ImmediateLaneMemberManifest* out) noexcept;

bool ProveInitialVariableControlDecisionCommits(harken::Engine& engine,
    harken::EngineActionPlayScratch& scratch, harken::LogicCommitSequence sequence) noexcept;

bool ProveInitialVariableControlInstanceCommit(harken::Engine& engine,
    harken::EngineActionPlayScratch& scratch) noexcept;

bool ProveInitialVariableControlContainerCommits(harken::Engine& engine,
    harken::EngineActionPlayScratch& scratch) noexcept;

bool ProveInitialVariableControlPlayableInstanceCommits(harken::Engine& engine,
    harken::EngineActionPlayScratch& scratch) noexcept;

bool ProveInitialVariableControlServicePartitionCommit(harken::Engine& engine,
    harken::EngineActionPlayScratch& scratch) noexcept;

bool ProvePreparedFrontierVoiceCommits(harken::Engine& engine,
    harken::EngineActionPlayScratch& scratch) noexcept;

bool ProveInitialVariableControlVoiceCommits(harken::Engine& engine,
    harken::EngineActionPlayScratch& scratch) noexcept;

bool PrepareQueueFutureFactoryOutputs(harken::Engine& engine,
    harken::EngineActionPlayScratch& parent,
    const harken::PlayableInstanceTable::PreparedParentLinksProof& links) noexcept;

bool PreparePendingReplacementQueueCurrentFactoryOutputs(harken::Engine& engine,
    harken::EngineActionPlayScratch& child, harken::EngineActionPlayScratch& producer,
    const harken::EngineImmediateEntryAttempt& attempt) noexcept;

bool CompleteVariableControlInitialPlacement(
    harken::Engine& engine, harken::EngineActionPlayScratch* scratch,
    harken::LogicCommitSequence sequence, bool* transientAdmission) noexcept;

bool CommitPreparedVariableControlInitial(
    harken::Engine& engine,
    harken::EngineActionPlayScratch* scratch,
    harken::LogicCommitSequence sequence,
    bool* transientAdmission = nullptr, bool publishLinks = true) noexcept;

bool AppendPreparedQueueFutureCommands(harken::Engine& engine,
    const harken::EngineActionPlayScratch& parent, std::uint32_t& commandCount) noexcept;

harken::PlayableStartResult CommitVariableControlInitialStart(
    harken::Engine& engine, harken::EngineActionPlayScratch* scratch,
    harken::LogicCommitSequence provisionalTicket, bool ticketAlreadyIssued) noexcept;

harken::QueueSequenceStepStatus ResolveQueueStep(
    harken::Engine& engine, const harken::ContainerProgramViewV3& program,
    const harken::RandomQueueSeedContext& randomSeed,
    const harken::EffectiveQueueState& current,
    harken::EffectiveQueueState* outNext) noexcept;

} // namespace harken_api
