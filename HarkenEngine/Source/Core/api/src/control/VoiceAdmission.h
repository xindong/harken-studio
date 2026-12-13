#pragma once

#include "../Engine.h"
#include "../HarkenApiInternal.h"
#include "../PlayableRuntime.h"
#include "../playback/ChildHandoff.h"
#include "../playback/PlaybackTypes.h"

namespace harken_api {

VnResult PlayImpl(const VnPlayDesc* desc, VnVoiceHandle* outHandle,
                  const harken::MonitorRequestContext& request, bool actionEmitterPlay,
                  bool* outDemotedToTwoD = nullptr,
                  harken::monitor::RequestObservation* observation = nullptr);

void CancelPendingStart(harken::Engine& engine, std::uint32_t ledgerSlot,
                        std::uint32_t fadeMs, const harken::MonitorControlCause& cause = {});

bool IsParkedRenderHandle(const harken::Engine& engine,
                          VnVoiceHandle renderHandle);

void CancelPreparedParkReturn(harken::Engine& engine,
                              harken::ParkRecord& rec);

void EndParkedVoice(harken::Engine& engine, std::uint32_t ledgerSlot,
                    VnVoiceHandle publicHandle, std::uint32_t fadeMs,
                    const harken::MonitorControlCause& cause = {});

void DrainStreamParkMailboxes(harken::Engine& engine);

void RecordPlayFacts(harken::Engine& engine, VnVoiceHandle renderHandle,
                     VnSoundId originPlayable, VnSoundId leaf, bool isStream,
                     const harken::PCMView& view,
                     const harken::StreamManager::StreamFacts& streamFacts,
                     std::uint32_t busIndex, std::uint64_t loopStart,
                     std::uint64_t loopEnd, std::uint32_t loopCount,
                     float baseVolumeDb, double basePitchRatio,
                     harken::ResampleProfile resampleProfile,
                     std::uint32_t priority,
                      const std::shared_ptr<const std::vector<VnBindingId>>& recipeBindingStorage,
                      std::uint32_t recipeBindingCount,
                      const harken::VoiceTonePreset* tonePreset,
                      float outputBusVolumeDb = 0.0f);

DirectParkPendingResult CommitDirectParkPending(
    harken::Engine& engine, std::uint32_t ledgerSlot,
    const harken::VariableReadCutReader* reader = nullptr);

std::uint32_t PendingStartCommandDemand(harken::Engine& engine,
                                        const harken::PendingStartRecord& rec);

bool TryPendingStartVoiceDb(harken::Engine& engine,
                          const harken::PendingStartRecord& rec,
                          float* result,
                          const harken::VariableReadCutReader* reader = nullptr,
                          const float* directOverride = nullptr);

PendingStartOutcome StartDeferredVoice(
    harken::Engine& engine, std::uint32_t ledgerSlot,
    const harken::VoiceManager::FreeRender& target,
    std::uint32_t admittedCommandCount,
    NativeReadCutPreparation& variableCut);

void RefreshServiceFrameClock(harken::Engine& engine);

void ObservePinnedGenerationHighWater(harken::Engine& engine) noexcept;

void SweepRetiredGenerations(harken::Engine& engine);

VnResult StopAllCore(harken::Engine& engine, std::uint32_t fadeMs,
                     const harken::MonitorControlCause& cause);

void SampleParkedSource(harken::Engine& engine, harken::ParkRecord& rec);

float ParkedMetricDb(harken::Engine& engine, harken::ParkRecord& rec);

VnResult PlayImpl(const VnPlayDesc* desc, VnVoiceHandle* outHandle,
                  const harken::MonitorRequestContext& request, bool actionEmitterPlay,
                  bool* outDemotedToTwoD, harken::monitor::RequestObservation* observation);

} // namespace harken_api
