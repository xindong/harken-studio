#pragma once

#include "../Engine.h"
#include "../HarkenApiInternal.h"
#include "../PlayableRuntime.h"
#include "../playback/ChildHandoff.h"
#include "PlaybackTypes.h"

namespace harken_api {

bool VolumeStagesConvertible(double voiceDb, double outputDb) noexcept;

double WireRatioFromCents(double cents);

bool MakeEffectParamCommand(
    const harken::Engine& engine, harken::EffectParamTargetStore::Scope scope,
    std::uint64_t objectId, std::uint32_t slot, std::uint32_t paramIndex,
    float value, std::uint32_t effectType, harken::CommandRecord* out,
    const float* fullParamsOverride = nullptr,
    std::uint32_t fullParamCount = 0);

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

bool AnyBusVolumeClaimed(
    const harken::Engine& engine,
    const std::vector<std::uint32_t>& busIndices);

float WireBusVolumeDb(const harken::Engine& engine, std::uint32_t busIndex,
                      float resolvedDb);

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

void ObservePinnedGenerationHighWater(harken::Engine& engine) noexcept;

void SweepRetiredGenerations(harken::Engine& engine);

bool CompletionMutationBindingBlocks(
    const harken::Engine& engine,
    const harken::CompletionMutationBinding& binding);

bool BindingReplaceTouchesGuardedVoice(harken::Engine& engine,
                                       harken::BindingId id);

bool BindingDetachTouchesGuardedVoice(harken::Engine& engine,
                                      harken::BindingId id,
                                      VnObjectId objectId);

bool CurrentPcmGenerationTouchesGuardedVoice(
    harken::Engine& engine,
    const std::atomic<std::uint32_t>* generation);

bool PackProviderHasConsumer(harken::Engine& engine, VnPackHandle handle);

bool PackReplacementRemovesMedia(
    const harken::Engine& engine, VnPackHandle handle,
    const std::vector<harken::PackTocEntry>& successor);

bool PackCurrentMediaTouchesGuardedVoice(harken::Engine& engine,
                                         VnPackHandle handle);

bool TopoSortBuses(harken::Engine& engine, std::uint32_t extraFrom,
                   std::uint32_t extraTo, std::uint32_t* order,
                   std::uint32_t treeChild = harken::kInvalidBusIndex,
                   std::uint32_t treeNewParent = harken::kInvalidBusIndex,
                   std::uint32_t* outOrderCount = nullptr,
                   const harken::DynamicRouteDefinition* routeReplacement =
                       nullptr,
                   bool clearRouteReplacement = false,
                   std::uint32_t clearTargetBusIndex =
                       harken::kInvalidBusIndex,
                   std::uint32_t clearTargetEffectSlot =
                       0xFFFFFFFFu,
                   const harken::DynamicRouteDefinition* routeUpserts =
                       nullptr,
                   std::uint32_t routeUpsertCount = 0,
                   const std::uint32_t* routeRemovals = nullptr,
                   std::uint32_t routeRemovalCount = 0,
                   const std::uint8_t* excludedBuses = nullptr,
                   std::uint32_t excludedBusCount = 0,
                   const std::uint8_t* removedSendSlots = nullptr,
                   std::uint32_t removedSendSlotCount = 0,
                   const ProspectiveTopologyView* prospective = nullptr,
                   harken::TopologyBuildScratch* buildScratch = nullptr,
                   const harken::BusSendTable* sendsOverride = nullptr);

void FillPlan(harken::Engine& engine, std::uint32_t planIndex,
              const harken::DynamicRouteDefinition* routeReplacement = nullptr,
              bool clearRouteReplacement = false,
              std::uint32_t clearTargetBusIndex =
                  harken::kInvalidBusIndex,
              std::uint32_t clearTargetEffectSlot = 0xFFFFFFFFu,
              const harken::DynamicRouteDefinition* routeUpserts = nullptr,
              std::uint32_t routeUpsertCount = 0,
              const std::uint32_t* routeRemovals = nullptr,
              std::uint32_t routeRemovalCount = 0,
              const std::vector<harken::PackBusSendEntry>*
                  preparedSendLevelsA = nullptr,
              const std::vector<harken::PackBusSendEntry>*
                  preparedSendLevelsB = nullptr,
              const std::uint8_t* excludedBuses = nullptr,
              std::uint32_t excludedBusCount = 0,
              const std::uint8_t* removedSendSlots = nullptr,
              std::uint32_t removedSendSlotCount = 0,
              const ProspectiveTopologyView* prospective = nullptr,
              harken::TopologyPlanPool* destinationPool = nullptr,
              const harken::BusSendTable* sendsOverride = nullptr);

void ResetFreeVoiceSendMirror(harken::Engine& engine, std::uint32_t slot);

std::uint64_t NextVoiceSendIncarnation(harken::Engine& engine);

VnResult PrepareInitialVoiceSends(harken::Engine& engine, VnVoiceHandle render,
    const harken::VoiceSendConfigs& sends);

harken::TraceCallScribe TraceStateful(harken::Engine* engine,
                                     std::uint16_t callId) noexcept;

const harken::PackComposition::PublishedOwner* FindPublishedOwner(
    const harken::PackComposition::PublishedView& published,
    std::uint64_t packStableId);

bool UnpackBindingDesc(const VnBindingDesc* desc,
                       harken::UnpackedBindingCurve* out);

} // namespace harken_api
