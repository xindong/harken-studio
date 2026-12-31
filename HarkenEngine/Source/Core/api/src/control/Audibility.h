#pragma once

#include "../Engine.h"
#include "../HarkenApiInternal.h"
#include "CommandBatch.h"
#include "VoiceStopPlan.h"

namespace harken_api {

StreamVictimCompletionGuard PreflightStreamVictimCompletion(
    harken::Engine& engine, VnVoiceHandle victim);

StreamVictimWaitResult TryWaitStreamVictim(
    harken::Engine& engine, VnVoiceHandle victim,
    VnVoiceHandle claimant);

std::uint32_t AvailableUnclaimedRenders(const harken::Engine& engine) noexcept;
bool HasUnclaimedRender(const harken::Engine& engine) noexcept;
bool FindUnclaimedSource(harken::Engine& engine, harken::VoiceManager::FreeRender* out);

bool ReserveTimelineRender(harken::Engine& engine, VnVoiceHandle source,
                           std::uint32_t ledgerSlot, float volumeDb, bool streamed,
                           bool canVirtualize, bool canWaitForFade, bool scheduledQueueItem);

bool DecideRenderAdmission(
    harken::Engine& engine,
    const harken::VoiceManager::RenderRequest& request,
    bool virtualCapacityAvailable,
    harken::VoiceManager::Decision* outDecision);

void SetParkedApiDirect(harken::ParkRecord& rec, std::uint32_t targetId,
                        float value);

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

VnResult GuardCompletionMutation(harken::Engine& engine,
                                 VnVoiceHandle publicHandle);

std::size_t FindParkedEffectIndex(const harken::ParkRecord& rec,
                                  std::uint32_t slot);

PendingStartOutcome ServicePendingRenderRequest(harken::Engine& engine,
                                               std::uint32_t ledgerSlot);

void CollectInitialDynamicVoice(harken::Engine& engine, VnVoiceHandle source);
void ScheduleDynamicVoices(harken::Engine& engine);

void RunAudibilityPass(harken::Engine& engine);

} // namespace harken_api
