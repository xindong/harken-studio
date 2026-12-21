#pragma once

#include "../Engine.h"
#include "../HarkenApiInternal.h"
#include "../PlayableRuntime.h"
#include "../playback/ChildHandoff.h"
#include "../playback/VoiceInstallPlan.h"

namespace harken_api {

std::uint64_t HandoffPreparationLimit(const harken::Engine& engine, std::uint64_t start) noexcept;

bool ScheduleSourcePreparationHorizon(harken::Engine& engine, std::uint64_t* horizon) noexcept;

void ServiceStreamResyncs(harken::Engine& engine) noexcept;

bool ServicePendingScheduleChild(harken::Engine& engine,
    harken::EnginePlayableServiceRow& parent, harken::EngineScheduleAggregateChild& child,
    std::uint64_t* blockingFrame) noexcept;

void YieldSpeculativeLoopSelections(harken::Engine& engine,
                                     const harken::PendingSelectionBatchCommitV1* inputs,
                                     std::uint32_t count, std::uint64_t anchor) noexcept;

bool IsCurrentVariableScheduleChild(harken::Engine& engine,
    harken::EnginePlayableServiceRow& parent,
    const harken::EnginePlayableServiceRow& pathChild) noexcept;

void ServicePlayableStarts(harken::Engine& engine,
                           std::uint64_t observedAudioSequence,
                           std::uint64_t* blockingFrame,
                           std::uint64_t* requiredPublicationFrame) noexcept;

harken::PlayableStartStatus BuildTimelineVoiceInstallFromCutForExport(
    harken::Engine& engine,
    const harken::ResolvedPlayablePropertyCutViewV1& cut,
    harken::TimelineVoiceInstallDesc* out,
    const harken::PackPartitionLease* leaseOrNull) noexcept;

harken::PlayableStartStatus CaptureTimelineVoiceInstallFromCutForExport(
    harken::Engine& engine, const harken::ResolvedPlayablePropertyCutViewV1& cut,
    harken::TimelineSemanticTarget finalTarget, harken::CapturedTimelineVoiceInstall* out,
    const harken::PackPartitionLease* leaseOrNull) noexcept;

VnResult PreflightTimelineVoiceStartForExport(
    const harken::Engine& engine,
    const harken::TimelineVoiceInstallDesc& install) noexcept;

VnResult PreflightTimelineVoiceStartForExport(
    const harken::Engine& engine,
    const harken::TimelineVoiceInstallInput& input) noexcept;

TimelineVoiceInstallResult InstallTimelineVoiceStartForExport(
    harken::Engine& engine, const harken::TimelineVoiceInstallDesc& install,
    harken::ProgramGeneration programGeneration, harken::PlayableInstanceHandle parentInstance,
    harken::PlayableInstanceHandle playableRoot);

TimelineVoiceInstallResult InstallTimelineVoiceStartForExport(
    harken::Engine& engine, const harken::TimelineVoiceInstallInput& input,
    harken::ProgramGeneration programGeneration, harken::PlayableInstanceHandle parentInstance,
    harken::PlayableInstanceHandle playableRoot, bool publishOnInstallation, std::uint64_t startFrame);

} // namespace harken_api
