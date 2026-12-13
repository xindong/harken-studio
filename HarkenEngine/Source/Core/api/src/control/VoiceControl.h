#pragma once

#include "../Engine.h"
#include "../HarkenApiInternal.h"
#include "../PlayableRuntime.h"
#include "../playback/ChildHandoff.h"
#include "../playback/PlaybackTypes.h"

namespace harken_api {

bool VolumeStagesConvertible(double voiceDb, double outputDb) noexcept;

bool VoiceOutputTargetConvertible(const harken::Engine& engine,
                                 VnVoiceHandle render, float outputDb) noexcept;

bool TryVoiceVolumeBindingContribution(harken::Engine& engine,
                                     VnEmitterHandle emitter,
                                     VnBindingId bindingId,
                                     float* contribution,
                                     const harken::VariableReadCutReader* reader = nullptr);

double ClampWireRatio(double ratio);

double WireRatioFromCents(double cents);

std::uint32_t ToneSectionOfTarget(std::uint32_t targetId);

bool PrepareFilterSection(float sampleRate, std::uint32_t filterKind,
                          float cutoffHz, float q, bool requestedEnable,
                          PreparedFilterSection& out);

bool MakeParamCommand(const harken::Engine& engine,
                      const harken::ParamCommit& commit,
                      harken::CommandRecord* out);

bool MakeEffectParamCommand(
    const harken::Engine& engine, harken::EffectParamTargetStore::Scope scope,
    std::uint64_t objectId, std::uint32_t slot, std::uint32_t paramIndex,
    float value, std::uint32_t effectType, harken::CommandRecord* out,
    const float* fullParamsOverride = nullptr,
    std::uint32_t fullParamCount = 0);

std::uint32_t CommandQueueFreeSlots(void* ctx);

bool AdmitSingleCommand(harken::Engine& engine);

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

VnResult ResolveMutableBusProperties(const harken::Engine& engine,
                                     VnBusId busId, std::uint32_t& busIndex) noexcept;

bool BusVolumeClaimed(const harken::Engine& engine,
                      std::uint32_t busIndex);

bool AnyBusVolumeClaimed(
    const harken::Engine& engine,
    const std::vector<std::uint32_t>& busIndices);

float WireBusVolumeDb(const harken::Engine& engine, std::uint32_t busIndex,
                      float resolvedDb);

bool PublishPropertyCommits(void* ctx, std::span<const harken::PropertyCommit> commits);

harken::VariableCallObservation ObserveVariableCall(
    const harken::Engine& engine);

void ObserveRejectedVariableWrite(const harken::MonitorRequestContext& request,
    VnVariableId variableId, float value, VnEmitterHandle emitter, VnResult result) noexcept;

VnResult RejectVariableRequest(VnVariableId variableId, float value,
    VnEmitterHandle emitter, VnResult result) noexcept;

void FillVariableTicket(const harken::VariableAcceptResult& accepted,
                        VnVariableTicketV1* outTicket);

bool VariableBatchDescUsable(const VnVariableBatchDescV1* desc);

void ObserveRejectedVariableBatch(const harken::MonitorRequestContext& request,
    const VnVariableBatchDescV1* desc, VnEmitterHandle emitter, VnResult result) noexcept;

void TraceVariableBatch(harken::TraceCallScribe& trace,
                        const VnVariableBatchDescV1* desc);

void TraceVariableAccept(harken::TraceCallScribe& trace,
                         const harken::VariableAcceptResult& accepted);

std::uint32_t MatchVoiceAttachments(
    harken::Engine& engine, VnSoundId playedId, VnSoundId leafId,
    harken::PendingStartRecord::PinnedBinding* out, std::uint32_t capacity,
    std::uint32_t& targetMask, bool& hasVariables);

std::uint32_t UniquePinnedTargetCount(
    harken::Engine& engine,
    const harken::PendingStartRecord::PinnedBinding* pinned,
    std::uint32_t count);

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

void ApplyTonePresetAndPrime(harken::Engine& engine, VnVoiceHandle render,
                             const harken::VoiceTonePreset& preset);

void ApplyTonePresetAndPrime(harken::Engine& engine, VnVoiceHandle render,
                             const harken::VoiceTonePreset& preset,
                             AdmittedCommandWriter& writer);

void NoteOnsetBindFailure(harken::Engine& engine);

bool InstantiatePinnedAndPrime(
    harken::Engine& engine, VnVoiceHandle render,
    const harken::PendingStartRecord::PinnedBinding* pinned,
    std::uint32_t count, std::uint32_t reservedTargets,
    std::span<harken::ParamSystem::PreparedBindingToken> preparations);

bool InstantiatePinnedAndPrime(
    harken::Engine& engine, VnVoiceHandle render,
    const harken::PendingStartRecord::PinnedBinding* pinned,
    std::uint32_t count, std::uint32_t reservedTargets,
    std::span<harken::ParamSystem::PreparedBindingToken> preparations,
    AdmittedCommandWriter& writer,
    const harken::VariableReadCutReader* reader = nullptr,
    std::uint32_t initialTargetMask = 0);

const harken::PackLogicImage::VoiceRecipe* FindPlayVoiceRecipe(
    const harken::Engine& engine, VnSoundId playedId, VnSoundId leafId);

std::uint32_t UniqueRecipeTargetCount(const harken::Engine& engine,
                                      const VnBindingId* ids, std::uint32_t idCount);

std::uint32_t UniqueRecipeTargetCount(const harken::Engine& engine,
    const harken::PackLogicImage::VoiceRecipe* recipe);

void RecycleRecipeEffects(
    harken::Engine& engine,
    std::array<harken::PendingStartRecord::StagedEffect,
               harken::kMaxFxSlotsPerVoice>& effects);

VnResult StageVoiceRecipe(
    harken::Engine& engine, const harken::PackLogicImage::VoiceRecipe* recipe,
    std::array<harken::PendingStartRecord::StagedEffect,
               harken::kMaxFxSlotsPerVoice>* outEffects,
    std::array<bool, harken::kMaxFxSlotsPerVoice>* outBypass,
    bool prepared = false);

void CaptureVoiceRecipeConfig(
    const harken::PackLogicImage::VoiceRecipe* recipe,
    VnObjectId projectId,
    std::array<harken::PendingStartRecord::StagedEffect,
               harken::kMaxFxSlotsPerVoice>* outEffects,
    std::array<bool, harken::kMaxFxSlotsPerVoice>* outBypass);

void CancelPreparedRecipeEffectSeeds(
    harken::Engine& engine,
    std::array<harken::EffectParamTargetStore::PreparedSeedToken,
               harken::kMaxFxSlotsPerVoice>& tokens) noexcept;

bool PrepareRecipeEffectSeeds(
    harken::Engine& engine,
    const std::array<harken::PendingStartRecord::StagedEffect,
                     harken::kMaxFxSlotsPerVoice>& effects,
    VnVoiceHandle renderHandle,
    std::array<harken::EffectParamTargetStore::PreparedSeedToken,
               harken::kMaxFxSlotsPerVoice>* outTokens);

bool RecipeTonePreset(
    const harken::PackLogicImage::VoiceRecipe* recipe,
    harken::VoiceTonePreset* out);

void AdoptVoiceRecipe(
    harken::Engine& engine, harken::PendingStartRecord& rec,
    const harken::PackLogicImage::VoiceRecipe* recipe,
    const std::shared_ptr<const std::vector<VnBindingId>>& bindingStorage,
    const std::array<harken::PendingStartRecord::StagedEffect,
                     harken::kMaxFxSlotsPerVoice>& effects,
    const std::array<bool, harken::kMaxFxSlotsPerVoice>& bypass);

bool PrimeRecipeBindings(
    harken::Engine& engine, VnVoiceHandle publicHandle,
    VnVoiceHandle renderHandle, const VnBindingId* ids,
    std::uint32_t count);

bool PrimeRecipeBindings(
    harken::Engine& engine, VnVoiceHandle publicHandle,
    VnVoiceHandle renderHandle, const VnBindingId* ids,
    std::uint32_t count, AdmittedCommandWriter& writer,
    const harken::VariableReadCutReader* reader = nullptr);

} // namespace harken_api
