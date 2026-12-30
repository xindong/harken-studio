#pragma once

#include "../Engine.h"
#include "harken/core/MusicProgram.h"
#include "../HarkenApiInternal.h"
#include "../container/TraversalPlan.h"
#include "../playback/PreparationContracts.h"
#include "ImmediatePlan.h"

namespace harken_api {

// VN_UNKNOWN_ID defers to the original reader. A broken current identity
// must never fall through to an older program with the same stable ID.
VnResult ResolveActionMusicTarget(const harken::PackPlaybackView& view,
    const harken::ActionObjectRefV1& target, harken::music::ResolvedNode& out) noexcept;

bool AcquireImmediateActionPlayableAnchor(
    ImmediateActionPlan& plan,
    harken::EngineActionPlayScratch* scratch,
    const harken::ActionObjectRefV1& target, std::uint32_t plannedStepIndex) noexcept;

const harken::PlayablePropertyProgramViewV1*
FindImmediateActionPlayableProperty(
    const harken::PlayableWorldViewV1& world,
    const harken::ActionObjectRefV1& target) noexcept;

harken::PlayableRefV1 MakeImmediateActionPlayableRef(
    const harken::PlayablePropertyProgramViewV1& property,
    harken::PlayableKindV1 kind) noexcept;

VnResult CountDeferredInstanceRows(const ImmediateActionPlan& plan,
    const harken::ActionStepProgramViewV1& step, const harken::PackPartitionLease& lease,
    std::uint32_t depth, std::uint32_t& rows,
    std::unique_ptr<harken::Engine::DeferredTreeBacking>& trees, bool capturedStop) noexcept;

bool ResolveImmediateActionPlayableRef(
    const ImmediateActionPlan& plan,
    const harken::EngineActionPlayScratch& scratch,
    const harken::PlayableRefV1& requested,
    harken::PlayableRefV1* canonical,
    VnResult* failure) noexcept;

bool ResolveImmediateActionCompositeRef(
    const ImmediateActionPlan& plan,
    const harken::EngineActionPlayScratch& scratch,
    const harken::ActionObjectRefV1& target,
    harken::PlayableKindV1 kind,
    harken::PlayableRefV1* canonical,
    VnResult* failure) noexcept;

bool PrepareImmediateActionVariableWrite(
    ImmediateActionPlan& plan, std::uint32_t stepIndex) noexcept;

void CancelImmediateActionPreparedVariables(
    ImmediateActionPlan& plan) noexcept;

bool SealImmediateActionVariableSources(ImmediateActionPlan& plan) noexcept;

bool ReleaseQueueEntryDecisionOwner(harken::Engine& engine,
    harken::EngineInitialQueueEntryDecisionOwner& owner) noexcept;

bool ValidateQueueEntryDecisionOwner(harken::Engine& engine,
    const harken::EngineInitialQueueEntryDecisionOwner& owner,
    harken::ActionFiringHandle root) noexcept;

bool CommitQueueEntryDecisionOwner(harken::Engine& engine,
    harken::EngineInitialQueueEntryDecisionOwner& owner,
    harken::LogicCommitSequence sequence, std::uint64_t attemptGeneration) noexcept;

bool ReleaseInitialQueueEntryDecisionOwners(
    harken::Engine& engine, harken::ActionFiringHandle root) noexcept;

// Withdrawn entries can leave gaps, so the first slot does not identify the root.
bool HasInitialQueueEntryDecisionOwners(
    const harken::Engine& engine, harken::ActionFiringHandle root) noexcept;

bool ReleaseInitialQueueEntryDecisionOwners(
    ImmediateActionPlan& plan) noexcept;

bool ReserveImmediateActionPlays(void* opaque,
                                 std::uint32_t count) noexcept;

bool OriginalUnpublishedImmediateEntryStorageRetained(
    const harken::Engine& engine,
    const harken::EngineImmediateEntryAttempt& attempt,
    std::uint64_t completedAudioSequence) noexcept;

void ReleaseImmediateActionPlays(void* opaque,
                                 std::uint32_t count) noexcept;

bool FailCommittedImmediateActionPlaySteps(
    ImmediateActionPlan& plan) noexcept;

bool DeclarePrivateInitialVcLaneMembers(harken::Engine& engine,
    harken::EngineActionPlayScratch& scratch) noexcept;

bool ProvePrivateInitialVcLaneTransfer(harken::Engine& engine,
    harken::EngineActionPlayScratch& scratch) noexcept;

bool ProvePrivateInitialVcPageTransfer(harken::Engine& engine,
    harken::EngineActionPlayScratch& scratch) noexcept;

bool CapturePrivateInitialVcPreparedOwner(harken::Engine& engine,
    const harken::EngineActionPlayScratch& scratch, harken::FrontierOwnerIdentity* out) noexcept;

bool ProvePrivateInitialVcPageBatchTransfer(harken::Engine& engine,
    harken::EngineActionPlayScratch& scratch) noexcept;

} // namespace harken_api
