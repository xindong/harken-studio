#pragma once

#include "../ActionAdmission.h"
#include "../Engine.h"
#include "../HarkenApiInternal.h"
#include "../PlayableRuntime.h"
#include "../container/TraversalPlan.h"
#include "../playback/ChildHandoff.h"
#include "../playback/PreparationContracts.h"
#include "../schedule/MaterializedSchedule.h"
#include "ImmediatePlan.h"

#include "harken/core/ResamplerAdvance.h"

namespace harken_api {

harken::EngineActionStepPlanRow* FindQueueInitializationReset(
    const QueueActionInitialization& view, const harken::QueueCheckpointKey& key, bool before) noexcept;

bool PrepareQueueInitializationReset(const QueueActionInitialization& view,
    const harken::QueueInstanceCreateRequest& create, harken::PreparedQueueInstanceV1& prepared) noexcept;

harken::EngineActionPlayScratch* FindImmediateActionPlay(
    const ImmediateActionPlan& plan, std::uint32_t index) noexcept;

bool WithdrawUnpublishedImmediateActionSources(ImmediateActionPlan& plan) noexcept;

void ResetActionFiringInfo(VnActionFiringInfo* outInfo) noexcept;

void ResetActionStepResult(VnActionStepResult* outResult) noexcept;

harken::ActionProgramHandleV1 FindCanonicalActionProgram(
    const harken::Engine& engine, VnActionId actionId) noexcept;

harken::ActionProgramHandleV1 FindCanonicalActionProgram(
    const harken::Engine& engine, VnActionId actionId,
    const harken::PackComposition::PublishedView* pinned) noexcept;

const harken::ContainerProgramViewV3* FindCanonicalContainerProgram(
    const harken::Engine& engine, VnObjectId containerStableId) noexcept;

const harken::ContainerProgramViewV3* FindCanonicalContainerProgram(
    const harken::Engine& engine, VnObjectId containerStableId,
    const harken::PackPartitionLease* leaseOrNull) noexcept;

bool ResolveImmediateActionPlayableKind(
    harken::ActionTargetKindV1 targetKind,
    harken::PlayableKindV1* outDefinitionKind,
    harken::PlayableKind* outInstanceKind) noexcept;

bool ResolveImmediateActionStopFadeFrames(
    const harken::AuthoredTimeRationalV1& fade,
    std::uint32_t sampleRate, std::uint32_t* outFrames) noexcept;

bool NeedsAsyncSoundOpen(const ImmediateActionPlan& plan,
    const harken::ActionFiringOwnerStamp& owner, const harken::EngineActionStepPlanRow& step,
    std::shared_ptr<const harken::PackMediaRange>& hotLease) noexcept;

bool ActionDelayedFrameIsFar(const harken::Engine& engine,
                             std::uint64_t delayedFrame) noexcept;

std::uint64_t ActionImmediateStartFrame(const harken::Engine& engine) noexcept;

bool ActionStopWaits(const harken::Engine& engine, const harken::EngineActionStepPlanRow& stop,
                     std::uint64_t silence) noexcept;

bool EnsurePlayableTimelineWindowAtFrame(harken::Engine& engine,
    std::uint64_t needFrame, std::uint64_t* admittedFrame,
    bool actionRecheck, bool allowIdleReclaim = false) noexcept;

bool EnsureImmediatePlayableTimelineWindow(harken::Engine& engine,
    std::uint64_t* admittedFrame, bool actionRecheck) noexcept;

bool ComputeStopFadeWindows(
    std::uint64_t silenceFrame, std::uint32_t fadeFrames,
    std::uint64_t delayedFrame, std::uint64_t frontier,
    std::uint64_t* fadeStart, std::uint32_t* effectiveFade) noexcept;

void FillStopLeafExitMarker(const harken::Engine& engine,
                         const harken::EnginePlayableServiceRow& row,
                         harken::ResamplerAdvanceState* advance) noexcept;

VnResult ResolveStopLeafSilence(
    harken::Engine& engine, const harken::EnginePlayableServiceRow& row,
    const harken::EngineActionStepPlanRow& planned,
    std::uint64_t delayedFrame, std::uint32_t fadeFrames,
    std::uint64_t* outSilence, bool* outMissing) noexcept;

std::uint64_t ActionQuantizeBaseFrame(const harken::Engine& engine,
                                      std::uint64_t delayedFrame) noexcept;

bool ActionStopTimingIsLocal(
    const harken::ActionStepProgramViewV1& step) noexcept;

void ServicePendingImmediateStopIntents(
    harken::Engine& engine) noexcept;

void RebasePendingImmediateStopIntents(
    harken::Engine& engine,
    const harken::EnginePlayableServiceRow& row) noexcept;

bool ActionQuantizeClockFromSegment(
    const harken::SegmentScheduleProgramViewV1& segment, std::int64_t sampleRate,
    harken::TempoSegment* outTempo, harken::ClockKernel* outClock,
    harken::MarkerIndex* outIndex) noexcept;

bool AbandonPreparedActionCooldowns(ImmediateActionPlan& plan) noexcept;

bool SkipActionPlay(const ImmediateActionPlan& plan, std::uint32_t executionOrdinal,
                    std::uint32_t skipBasisPoints) noexcept;

std::uint64_t DeriveImmediateActionPlayCallerSeed(
    const ImmediateActionPlan& plan,
    std::uint32_t executionOrdinal) noexcept;

harken::LogicCommitSequence ResolveInitialActionPreparationSequence(ImmediateActionPlan& plan,
    const harken::EngineActionStepPlanRow& planned, VnObjectId targetStableId) noexcept;

bool ExpandImmediateAction(ImmediateActionPlan* plan,
                           const harken::ActionProgramHandleV1& action,
                           const harken::ActionFiringOwnerStamp& owner,
                           bool ownerLeaseHeld,
                           std::uint32_t parentIndex,
                           std::uint32_t depth,
                           std::uint32_t* outFiringIndex,
                           harken::EngineOriginalPackIdentityLease* original = nullptr,
                           std::uint64_t baseFrame = 0,
                           std::uint32_t firstOrdinal = 0) noexcept;

bool ReserveImmediateActionCooldown(void* opaque,
                                    std::uint32_t count) noexcept;

void ReleaseImmediateActionCooldown(void* opaque,
                                    std::uint32_t count) noexcept;

void CommitImmediateActionCooldown(
    void* opaque, std::uint32_t count,
    harken::LogicCommitSequence) noexcept;

VnResult ReleaseImmediateActionPlanOwnerLeases(
    ImmediateActionPlan& plan) noexcept;

void TransferImmediateActionPlanOwnerLeases(
    ImmediateActionPlan& plan) noexcept;

bool ImmediateActionHasOnlyIndependentSounds(const ImmediateActionPlan& plan) noexcept;

bool ReserveImmediateActionFirings(void* opaque,
                                   std::uint32_t count) noexcept;

bool ReserveImmediateActionDeferred(void* opaque,
                                    std::uint32_t count) noexcept;

void ReleaseImmediateActionDeferred(void* opaque,
                                    std::uint32_t count) noexcept;

void CommitImmediateActionDeferred(void* opaque, std::uint32_t count,
                                   harken::LogicCommitSequence sequence) noexcept;

void ReleaseImmediateActionFirings(void* opaque,
                                   std::uint32_t count) noexcept;

void CommitImmediateActionFirings(
    void* opaque, std::uint32_t count,
    harken::LogicCommitSequence sequence) noexcept;

VnResult MapImmediateActionPlayStatus(
    harken::PlayableStartStatus status) noexcept;

harken::PlayableWorldViewV1 ImmediateActionPlayableWorld(
    const ImmediateActionPlan& plan) noexcept;

harken::playableproperties::ContentPropertyKindV1
ImmediateActionTargetPropertyKind(
    harken::ActionTargetKindV1 kind) noexcept;

bool PendingImmediateOffsetsFit(
    const harken::Engine& engine,
    const MaterializedScheduleSet& materialized) noexcept;

bool InitialVariableControlUsesImmediateLane(
    const ImmediateActionPlan& plan, std::uint64_t deferredFrame,
    bool deferred) noexcept;

bool HasOnlySoundChildren(const harken::ContainerProgramViewV3& program) noexcept;

bool PrepareImmediateActionMultiVcSelection(ImmediateActionPlan& plan) noexcept;

VnResult SubmitImmediateAction(harken::Engine* engine, const VnPostActionDesc* desc,
                               VnActionFiringHandle* outFiring, harken::detail::ActionAdmissionValidator validator,
                               const void* context, const harken::MonitorRequestContext& request,
                               std::uint64_t ownerPackStableId, harken::TraceCallScribe& trace, const std::int64_t* position,
                               harken::monitor::RequestObservation* observation);

} // namespace harken_api
