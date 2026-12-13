#pragma once

#include "../Engine.h"
#include "../HarkenApiInternal.h"
#include "../PlayableRuntime.h"
#include "../playback/ChildHandoff.h"

namespace harken_api {

bool VolumeStagesConvertible(double voiceDb, double outputDb) noexcept;

double WireRatioFromCents(double cents);

bool ReserveVoiceCommandTransport(harken::Engine& engine, std::uint32_t count,
    harken::CommandQueue::BatchReservation* reservation,
    const harken::EnginePreparedTimelineVoiceStart* single = nullptr) noexcept;

void PublishMonitorSelection(harken::Engine& engine,
    harken::EngineMonitorSelection& selection, harken::TimelineArmToken arm,
    VnVoiceHandle render, const harken::MonitorControlCause& cause) noexcept;

void PublishMonitorMemberSelection(harken::Engine& engine, std::size_t physicalSlot,
    const harken::MonitorControlCause& cause) noexcept;

harken::MonitorControlCause MonitorInitialSelectionCause(
    const harken::EnginePlayableServiceRow& row, bool initial) noexcept;

void PublishMonitorInitialSelections(harken::Engine& engine,
    harken::EngineActionPlayScratch& scratch, bool initial = true) noexcept;

bool AppendTimelineBindingCommands(
    harken::Engine& engine, VnVoiceHandle render, std::uint32_t* commandIndex,
    const harken::VariableReadCutReader* reader = nullptr,
    std::uint32_t initialTargetMask = 0);

std::uint64_t HandoffPreparationLimit(const harken::Engine& engine, std::uint64_t start) noexcept;

bool ScheduleSourcePreparationHorizon(harken::Engine& engine, std::uint64_t* horizon) noexcept;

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

harken::VariableCallObservation ObserveVariableCall(
    const harken::Engine& engine);

bool AppendTimelineBindingCommands(
    harken::Engine& engine, VnVoiceHandle render, std::uint32_t* commandIndex,
    const harken::VariableReadCutReader* reader, std::uint32_t initialTargetMask);

bool StageRegisteredPendingVariableGroupInitializers(harken::Engine& engine,
    harken::EngineActionPlayScratch& producer, harken::EngineImmediateEntryAttempt& attempt,
    const harken::PrivateImmediateLanePlacementProof& placement,
    const harken::VariableReadCutReader& reader) noexcept;

bool FinalizePendingTimelineVariableInitializer(harken::Engine& engine, VnVoiceHandle render,
    const harken::PrivateReservedPlainLayoutCommitProof& placement) noexcept;

bool FinalizePendingTimelineVariableInitializer(harken::Engine& engine, VnVoiceHandle render,
    const harken::PrivateImmediateLanePlacementProof& placement) noexcept;

bool CompletionMutationBindingBlocks(
    const harken::Engine& engine,
    const harken::CompletionMutationBinding& binding);

void ResetFreeVoiceSendMirror(harken::Engine& engine, std::uint32_t slot);

std::uint64_t NextVoiceSendIncarnation(harken::Engine& engine);

VnResult PrepareInitialVoiceSends(harken::Engine& engine, VnVoiceHandle render,
    const harken::VoiceSendConfigs& sends);

} // namespace harken_api
