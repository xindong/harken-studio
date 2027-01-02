#pragma once

#include "../Engine.h"
#include "../HarkenApiInternal.h"
#include "../playback/ChildHandoff.h"
#include "../playback/ServicePreparation.h"
#include "../playback/VoiceInstallPlan.h"
#include "../schedule/MaterializedSchedule.h"
#include "../schedule/NativeTransition.h"

namespace harken_api {

bool PrepareNativeScheduleTransition(harken::Engine& engine,
    harken::EnginePlayableServiceRow& parent, const harken::ContainerProgramViewV3& program,
    const harken::ContainerChildProgramViewV2& desired, std::uint32_t ordinal,
    std::uint32_t firstMember, std::uint64_t startFrame, harken::DecisionToken decision, bool fromEntry,
    const harken::TimelineEventPayload* targetFade,
    MaterializedScheduleSet* schedule, NativeScheduleTransitionPreparation& native,
    bool* deferSelectedControl = nullptr) noexcept;

bool CommitNativeScheduleTransition(NativeScheduleTransitionPreparation& native,
    harken::LogicCommitSequence sequence) noexcept;

harken::EngineScheduleAggregateChild* FindNativeQueueMusicChild(harken::EnginePlayableServiceRow& row,
    const harken::EnginePlayableServiceReference& service) noexcept;

bool PrepareNativeQueueMusicCandidate(harken::Engine& engine,
    harken::EnginePlayableServiceRow& row, const harken::ContainerProgramViewV3& program,
    const harken::PlayableWorldViewV1& world, harken::EnginePlayableServiceRow& source,
    harken::EngineNativeQueueMusicCandidate& candidate, bool replacement) noexcept;

bool PrepareNativeQueueMusicPublication(harken::EngineNativeQueueMusicCandidate& candidate,
    harken::ConditionalQueueVersionToken conditional) noexcept;

bool PublishNativeQueueMusicCandidate(harken::EngineNativeQueueMusicCandidate& candidate,
    harken::ConditionalQueueVersionToken conditional) noexcept;

bool PrepareNativeQueueMusicTransition(harken::Engine& engine,
    harken::EnginePlayableServiceRow& row, const harken::ContainerProgramViewV3& program,
    const harken::PlayableWorldViewV1& world, harken::EnginePlayableServiceRow& source,
    std::uint64_t& boundary, std::uint32_t& ordinal) noexcept;

bool PrepareFollowingNativeQueueMusicTransition(harken::Engine& engine,
    harken::EnginePlayableServiceRow& row, harken::EngineSourceExit& predecessor,
    const harken::ContainerProgramViewV3& program, const harken::PlayableWorldViewV1& world,
    harken::EnginePlayableServiceRow& source) noexcept;

QueueContinuationPrepareStatus PrepareQueueScheduleSuccessor(
    harken::Engine& engine, const harken::PlayableWorldViewV1& world,
    const harken::ContainerProgramViewV3& program,
    harken::EnginePlayableServiceRow& parent, harken::EngineActionPlayScratch& scratch,
    harken::LogicCommitCoordinator::PreparedIssue& issue,
    const harken::ContainerChildProgramViewV2& child,
    const harken::EffectiveQueueState& current, const harken::EffectiveQueueState& next,
    harken::QueueSequenceStepStatus afterNextStatus, const harken::QueueExecutionOrderV1& order,
    std::uint64_t resetIntent, std::span<const std::uint32_t> selectedOrdinals,
    std::span<const harken::SelectionPathNodeV1> selectedPath,
    const harken::TimelineEventPayload* targetFade, bool fromEntry,
    OrdinaryRetirementReservation* retiring, bool staged) noexcept;

} // namespace harken_api
