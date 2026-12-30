#pragma once

#include "../Engine.h"
#include "../HarkenApiInternal.h"
#include "../PlayableRuntime.h"
#include "../playback/ChildHandoff.h"
#include "../playback/ServicePreparation.h"
#include "../schedule/MaterializedSchedule.h"
#include "FrontierPath.h"

namespace harken_api {

void BeginQueueSuccessorAbort(
    harken::Engine& engine,
    harken::EnginePlayableServiceRow& row,
    const harken::MonitorControlCause* cause = nullptr,
    const harken::EngineQueueProgramBank* privateBank = nullptr) noexcept;

const harken::TransitionRuleViewV1* ResolveBasicTransitionRule(
    const harken::TransitionProgramViewV1* transition,
    const harken::ContainerProgramViewV3& program,
    const harken::PlayableRefV1& source,
    const harken::PlayableRefV1& target) noexcept;

const harken::TransitionRuleViewV1* ResolveBasicTransitionRule(
    const harken::PlayableWorldViewV1& world,
    const harken::ContainerProgramViewV3& program,
    const harken::PlayableRefV1& source,
    const harken::PlayableRefV1& target) noexcept;

const harken::TransitionRuleViewV1* ResolveBasicTransitionRule(
    const harken::PackPlaybackView& world,
    const harken::ContainerProgramViewV3& program,
    const harken::PlayableRefV1& source,
    const harken::PlayableRefV1& target) noexcept;

const harken::CurveV1* FindContainerCurve(
    const harken::ContainerProgramViewV3& program,
    std::uint32_t curveLocalId) noexcept;

bool SameCurveDefinitionBits(const harken::Curve& a, const harken::Curve& b) noexcept;

bool BakeTransitionFadeCurve(
    const harken::ContainerProgramViewV3& program,
    const harken::TransitionFadeV1& fade,
    harken::CurveLUT* outCurve) noexcept;

QueueProgramResolveStatus ResolveQueueProgram(
    harken::Engine& engine, const harken::EnginePlayableServiceRow& row,
    harken::PlayableWorldViewV1* outWorld,
    const harken::ContainerProgramViewV3** outProgram) noexcept;

bool SamePlayableRef(const harken::PlayableRefV1& a,
                     const harken::PlayableRefV1& b) noexcept;

bool MaterializeScheduleCoordinate(
    harken::ScheduleTimeKindV1 timeKind, std::int64_t authoredPosition,
    std::int64_t microsPerQuarter, std::uint64_t sampleRate,
    std::int64_t* outFrame) noexcept;

bool MaterializeSchedulePosition(
    harken::ScheduleTimeKindV1 timeKind, std::int64_t authoredPosition,
    std::int64_t microsPerQuarter, std::uint64_t sampleRate,
    std::uint64_t* outFrame) noexcept;

QueueContinuationPrepareStatus StartSignalOnlyNoOverlapSuccessor(
    harken::Engine& engine, const harken::PlayableWorldViewV1& world,
    const harken::ContainerProgramViewV3& program,
    harken::EnginePlayableServiceRow& row,
    OrdinaryRetirementReservation* retiring = nullptr, std::uint64_t boundary = 0, std::uint32_t expectedOrdinal = 0) noexcept;

bool CanShareQueueSound(const harken::ContainerProgramViewV3& program,
    const harken::EffectiveQueueState& current, const harken::EffectiveQueueState& next) noexcept;

void AttachQueueProjection(const harken::Engine& engine,
                           harken::ConditionalQueuePrepareRequest& request) noexcept;

bool QueueCurrentCompletionIsLogical(
    const harken::EnginePlayableServiceRow& row) noexcept;

void AttachQueueCurrentCompletion(
    const harken::EnginePlayableServiceRow& row,
    const harken::KnownCompletionPredicateV1& completion,
    const harken::CompletionOwnerRef& owner,
    harken::ConditionalQueuePrepareRequest& request) noexcept;

bool ResolveQueueTransitionSources(
    const harken::Engine& engine,
    const harken::EnginePlayableServiceRow& row, bool naturalEnd,
    bool sourceFadeRequired, std::uint64_t sourcePhaseFrame,
    QueueTransitionSourceSet* out) noexcept;

harken::EnginePlayableServiceRow& ScheduledQueueResource(harken::Engine& engine,
    const harken::EngineActionPlayScratch& scratch, harken::EnginePlayableServiceRow& row) noexcept;

bool BindScheduledQueueChildPrograms(harken::Engine& engine, harken::EngineActionPlayScratch& scratch,
    harken::EngineQueueProgramBank& bank, std::uint32_t first, std::uint32_t count,
    std::uint64_t startFrame, bool zeroWork, std::uint64_t zeroFrame) noexcept;

std::uint64_t QueueEarliestContinuationFrame(
    const harken::Engine& engine) noexcept;
std::uint64_t QueueEarliestContinuationFrame(
    const harken::Engine& engine, std::uint64_t sequence) noexcept;

std::uint64_t NativeQueueMusicPreparationFloor(const harken::Engine& engine) noexcept;

bool ResolveVariableControlNestedQueueOwner(
    harken::Engine& engine, harken::EnginePlayableServiceRow& row,
    harken::PlayableInstanceHandle* outOwner,
    std::uint64_t* outOwnerEpoch) noexcept;

void RestoreQueueChainFuture(harken::Engine& engine, harken::EnginePlayableServiceRow& row,
    harken::EngineQueueProgramBank& bank) noexcept;

bool HasAuthoredQueueRoot(const harken::EnginePlayableServiceRow& row,
    const harken::ContainerProgramViewV3& program) noexcept;

bool IsStandaloneDirectQueue(const harken::EnginePlayableServiceRow& row,
    const harken::ContainerProgramViewV3& program) noexcept;

bool NeedsDirectQueueSignal(harken::Engine& engine, const harken::EnginePlayableServiceRow& row,
    const harken::PlayableWorldViewV1& world, const harken::ContainerProgramViewV3& program,
    const harken::EffectiveQueueState& current, const harken::EffectiveQueueState& next,
    std::uint64_t earliest) noexcept;

bool IsCurrentQueueSound(const harken::EnginePlayableServiceRow& row,
    const harken::PlayableWorldViewV1& world, const harken::ContainerProgramViewV3& program,
    const harken::ContainerChildProgramViewV2* child) noexcept;

void PrepareQueueLookahead(harken::Engine& engine, harken::EnginePlayableServiceRow& row,
    const harken::PlayableWorldViewV1& world, const harken::ContainerProgramViewV3& program) noexcept;

bool CommitQueueMixedCurrentRetirement(harken::Engine& engine,
    harken::EnginePlayableServiceRow& row, OrdinaryRetirementReservation& retiring) noexcept;

QueueContinuationPrepareStatus StartSignalOnlyNoOverlapSuccessor(
    harken::Engine& engine, const harken::PlayableWorldViewV1& world,
    const harken::ContainerProgramViewV3& program,
    harken::EnginePlayableServiceRow& row,
    OrdinaryRetirementReservation* retiring, std::uint64_t boundary, std::uint32_t expectedOrdinal) noexcept;

QueueContinuationPrepareStatus PromoteNestedQueueParent(
    harken::Engine& engine, harken::EnginePlayableServiceRow& row) noexcept;

bool CompleteScheduledQueueChild(harken::Engine& engine,
    harken::PlayableInstanceHandle instance, std::uint64_t outcomeOrdinal) noexcept;

bool FailQueueForInvalidation(
    harken::Engine& engine, harken::EnginePlayableServiceRow& row,
    std::uint64_t failureFrame, harken::QueueFailureReason failureReason,
    harken::ConditionalQueueActivation activation,
    harken::PlayableControlReason controlReason) noexcept;

bool FailQueueForWorldReplacement(
    harken::Engine& engine, harken::EnginePlayableServiceRow& row,
    std::uint64_t failureFrame) noexcept;

bool FailQueueForTransportReset(
    harken::Engine& engine, harken::EnginePlayableServiceRow& row,
    std::uint64_t failureFrame) noexcept;

const harken::ContainerProgramViewV3* ResolveVariableControlProgram(
    harken::Engine& engine,
    const harken::EnginePlayableServiceRow& row) noexcept;

harken::EnginePlayableServiceRow* ResolveTransparentMusicSource(harken::Engine& engine,
    harken::EnginePlayableServiceRow& root, bool requireFinal, bool* stale = nullptr) noexcept;

bool MusicBoundaryFitsWrappers(harken::Engine& engine, harken::EnginePlayableServiceRow& root,
    harken::EnginePlayableServiceRow& music, std::uint64_t frame, bool requireFinal) noexcept;

void ServiceNativeQueueFollowing(harken::Engine& engine, harken::EnginePlayableServiceRow& row,
    std::uint64_t observed, std::uint64_t* blocking, std::uint64_t* publication) noexcept;

bool RetireNativeQueueFollowing(harken::Engine& engine, harken::EnginePlayableServiceRow& row,
    std::uint64_t observed, bool all) noexcept;

bool PromoteNativeQueueFollowing(harken::Engine& engine, harken::EnginePlayableServiceRow& row) noexcept;

} // namespace harken_api
