#pragma once

#include "../Engine.h"
#include "../HarkenApiInternal.h"
#include "../PlayableRuntime.h"
#include "../playback/ChildHandoff.h"
#include "../schedule/LeafPreparation.h"
#include "../schedule/MaterializedSchedule.h"
#include "VoiceInstallPlan.h"

namespace harken_api {

void SetQueueProgramMemberFacts(harken::EnginePlayableMemberRecord& member,
    const harken::PlayableRefV1& leaf,
    const TimelineVoiceInstallResult& installed, std::uint64_t startFrame,
    harken::OccurrenceToken occurrence) noexcept;

void CaptureQueueProgramMember(harken::Engine& engine, harken::EnginePlayableMemberRecord& member,
    harken::CapturedTimelineVoiceInstall voice, const harken::PlayableRefV1& leaf,
    const TimelineVoiceInstallResult& installed, std::uint64_t startFrame,
    harken::OccurrenceToken occurrence) noexcept;

harken::EnginePlayableMemberRecord* RetainQueueProgramMemberAt(
    harken::Engine& engine, harken::EngineQueueProgramBank& bank,
    std::uint32_t index, harken::EnginePlayableServiceRow& row,
    std::size_t physicalSlot) noexcept;

harken::TimelineVoiceInstallDesc ProjectLegacyTimelineVoiceInstall(
    const harken::CapturedTimelineVoiceInstall& captured);

std::uint32_t SpatialStartCommandDemand(bool spatialized, bool hasProfile) noexcept;

bool ResolveLeafCompletionFacts(const harken::Engine& engine,
    const harken::CapturedTimelineVoiceInstall& voice, VnObjectId leaf,
    const harken::PackPartitionLease* lease,
    harken::KnownCompletionFactsV1& facts) noexcept;

bool ResolveQueueCompletionFacts(const harken::Engine& engine,
    const harken::EnginePlayableMemberRecord& member, const harken::PackPartitionLease* lease,
    harken::KnownCompletionFactsV1& facts) noexcept;

void ReleaseTimelineVoiceBindings(harken::Engine& engine, VnVoiceHandle render,
                                  bool snapshotOnly = false);

std::uint32_t CountVariableControlContinuousChildren(const harken::ContainerProgramViewV3& program) noexcept;

bool CaptureVariableControlChildWeight(
    const harken::EnginePlayableServiceRow& row, std::uint32_t ordinal,
    harken::WeightSegmentV1* weight) noexcept;

const harken::EngineScheduleAggregateChild* FindVariableScheduleBranch(
    const harken::EnginePlayableServiceRow& parent, const harken::EnginePlayableServiceRow& branch,
    const harken::EngineActionPlayScratch* privateOwner = nullptr) noexcept;

bool PrepareVariableAncestorWeights(harken::Engine& engine,
    const harken::EnginePlayableServiceRow& service, VnVoiceHandle render,
    const harken::EngineActionPlayScratch* privateOwner = nullptr) noexcept;

harken::PlayableStartStatus BuildTimelineVoiceInstallFromCut(
    harken::Engine& engine, const harken::ResolvedPlayablePropertyCutViewV1& cut,
    harken::TimelineVoiceInstallDesc* out,
    const harken::PackPartitionLease* leaseOrNull = nullptr,
    bool allowDirectActionStream = false,
    harken::CapturedTimelineVoiceInstall* preparedCapture = nullptr) noexcept;

harken::PlayableStartStatus CaptureTimelineVoiceInstallFromCut(
    harken::Engine& engine, const harken::ResolvedPlayablePropertyCutViewV1& cut,
    const harken::PackPartitionLease* leaseOrNull, bool allowDirectActionStream,
    harken::TimelineSemanticTarget finalTarget,
    harken::CapturedTimelineVoiceInstall* out,
    std::uint64_t authoredDurationFrames = UINT64_MAX,
    std::uint64_t sourceOutputOffsetFrames = 0, bool timelineClip = false,
    const harken::ResolvedPlayablePropertyCutStorageV1* musicPath = nullptr,
    const harken::KnownCompletionFactsV1* musicSource = nullptr) noexcept;

bool MaterializeVariableControlDiscreteLeafSchedule(
    harken::Engine& engine,
    harken::EnginePlayableServiceRow& row,
    const harken::ContainerProgramViewV3& program,
    std::uint32_t childStableOrdinal,
    MaterializedScheduleSet* targetSchedule,
    std::uint32_t targetCapacity) noexcept;

harken::PlayableStartStatus PreflightScheduleLeafStarts(
    harken::Engine& engine, const PreparedScheduleLeafStart* leaves,
    std::uint32_t leafCount, std::uint64_t baseStartFrame,
    std::uint32_t leafCapacity = 0, bool useImmediateLane = false) noexcept;

harken::PlayableStartStatus PreflightCapturedScheduleLeafStarts(
    harken::Engine& engine, const MaterializedScheduleSet& materialized,
    std::span<const harken::CapturedTimelineVoiceInstall> captures,
    std::uint64_t baseStartFrame, bool useImmediateLane) noexcept;

bool CanResetImmediateActionPlayScratchResourcesExceptParentLinks(
    const harken::EngineActionPlayScratch* scratch) noexcept;

} // namespace harken_api
