#pragma once

#include "Utils/ObjectId.h"

// RuntimeLink -- bridge-private connection to the new harken_core C API.
//
// This file is intentionally not part of the public bridge surface. It keeps
// all in-process harken_core C API calls behind the bridge-private boundary.

#include "DiagnosticsBridge.h"
#include "PlaybackBridge.h"

#include <harken/Harken.h>
#include <harken/HarkenDevelopment.h>

#include <QString>
#include <cstdint>
#include <functional>
#include <utility>
#include <vector>

namespace harken::studio {
namespace bridge {
struct PreviewVoiceEffectEntry;
namespace Detail {

bool runtimeInit(const EngineSessionConfig& config);
void runtimeTerm();
bool runtimeIsActive();
bool runtimeCaptureSnapshot(VnSnapshot& outSnapshot);
VnResult runtimeCaptureBusStates(std::vector<VnBusState>& outStates);
bool runtimeSetListenerTransform(VnVec3 position, VnVec3 forward, VnVec3 up);
bool runtimeListenerTransform(VnVec3& position, VnVec3& forward);
uint64_t runtimeCreatePreviewEmitter(EngineResult* outResult);

void runtimeSetLogHandler(std::function<void(int level, const QString& msg)> handler);

EngineResult runtimeStartOutput();
void runtimeStopOutput();

void runtimeUpdate();
void runtimePublishMeterPeaks();
int runtimeActiveVoiceCount();
void runtimeDrainEndedPlaybacks(std::vector<uint64_t>& out);
void runtimeDrainStudioNotifications(std::vector<EngineNotification>& out);
uint64_t runtimeDrainVoiceLimitEvents(std::vector<VoiceLimitEvent>& out);
void runtimeMasterMeterPeak(float& l, float& r);
bool runtimeBusMeterPeak(harken::studio::types::ObjectId busId, float& l, float& r);
float runtimeAudioCpuPercent();
double runtimeOutputLatency();
int runtimeActualSampleRate();
int32_t runtimeBufferSize();
EngineResult runtimeReconfigureBufferSize(int32_t newBlockSize);

bool runtimeSetMasterFade(float volume, int fadeMs);

void runtimeRegisterSoundName(const QString& name, harken::studio::types::ObjectId objectId,
                              harken::studio::types::ObjectId soundId, uint32_t sourceId,
                              uint32_t loopCount, bool spatialized3D,
                              harken::studio::types::ObjectId attenuationId);
bool runtimePrepareMedia(uint32_t sourceId);
uint64_t runtimeRegisteredSoundRevision(harken::studio::types::ObjectId soundId);
std::optional<PreparedPreviewMedia> runtimePreparePreviewMedia(
    const harken::studio::SoundSourceDerivative::MaterializedArtifact& artifact, QString* error);
VnResult runtimeRegisterPreviewMedia(harken::studio::types::ObjectId soundId, const PreparedPreviewMedia& media);
VnResult runtimeRegisterSoundPcm(harken::studio::types::ObjectId soundId, const std::vector<float>& samples,
                                  uint32_t channels, uint32_t sampleRate,
                                  uint64_t loopStartFrame, uint64_t loopEndFrame);
void runtimeUnregisterSoundObject(harken::studio::types::ObjectId objectId);
void runtimeSetObjectOutputBus(harken::studio::types::ObjectId objectId, harken::studio::types::ObjectId busId);
void runtimeClearSoundNames();
void runtimeRegisterActionName(const QString& name, harken::studio::types::ObjectId actionId);
void runtimeUnregisterActionName(harken::studio::types::ObjectId actionId);
void runtimeClearActionNames();

bool runtimeLoadCanonicalPack(const QString& path, const QByteArray& bytes,
                              uint64_t packStableId, uint32_t packKind,
                              EngineResult* outResult = nullptr);
bool runtimeUnloadPack(const QString& path, EngineResult* outResult = nullptr);
uint32_t runtimeLoadedPackCount();
QStringList runtimeLoadedPackPaths();

harken::studio::types::ObjectId runtimeMintRawPcmSoundId();
EngineResult runtimeRegisterRawPcmSlice(harken::studio::types::ObjectId soundId,
                                        const QString& absolutePath,
                                        uint64_t startFrame,
                                        uint64_t frameCount,
                                        bool loops = false,
                                        uint32_t* outChannels = nullptr,
                                        uint32_t* outSampleRate = nullptr,
                                        uint64_t* outWindowStartFrame = nullptr,
                                        uint64_t* outWindowFrameCount = nullptr);
EngineResult runtimeRegisterRawPcmSlice(harken::studio::types::ObjectId soundId,
                                        std::vector<float> interleaved,
                                        int channels, int sampleRate,
                                        uint64_t startFrame, uint64_t frameCount,
                                        bool loops);
EngineResult runtimeRelocateRawPcmSlice(harken::studio::types::ObjectId soundId,
                                        uint64_t startFrame,
                                        uint64_t* outStartFrame = nullptr,
                                        uint64_t* outFrameCount = nullptr,
                                        uint32_t* outChannels = nullptr,
                                        uint32_t* outSampleRate = nullptr,
                                        uint64_t* outWindowStartFrame = nullptr,
                                        uint64_t* outWindowFrameCount = nullptr,
                                        bool* outLoops = nullptr);
EngineResult runtimeUnregisterRawPcm(harken::studio::types::ObjectId soundId);
uint64_t runtimePlayRawPcm(harken::studio::types::ObjectId soundId, bool loops,
                           EngineResult* outResult = nullptr);
bool runtimeStopRawPcm(uint64_t playbackHandle, uint32_t fadeMs = 0);

bool runtimeHasActionProgram(harken::studio::types::ObjectId actionId);
uint64_t runtimePlayByName(const QString& name, bool spatialized,
                           float x, float y, float z,
                           EngineResult* outResult = nullptr,
                           uint64_t borrowedActionEmitter = 0);
ActionSeekStartResult runtimeSeekAction(uint64_t playbackHandle,
                                        const QString& expectedActionName,
                                        double positionMs, bool relative);
ActionSeekStartResult runtimeSeekPreview(uint64_t previewHandle, double positionMs);
std::optional<int64_t> runtimePreviewPosition(uint64_t previewHandle);
EngineResult runtimeQueryActionSeek(uint64_t operationId,
                                    ActionSeekInfo& outInfo);
EngineResult runtimeReleaseActionSeek(uint64_t operationId);
EngineResult runtimeStopPlayback(uint64_t handle, uint32_t fadeMs);
bool runtimeStopAll(uint32_t fadeMs);
bool runtimeHasCurrentWorldPlayableConsumers();
bool runtimeHasEffectChainConsumers();
uint64_t runtimePreviewVoiceWorldGeneration(uint64_t voiceInstance);
bool runtimeHasPreviewWorldGeneration(uint64_t generation);
EngineResult runtimeSetPreviewVoiceEffectChain(uint64_t voiceInstance,
    const std::vector<PreviewVoiceEffectEntry>& chain);
EngineResult runtimeRefreshPreviewVoiceBindings(uint64_t voiceInstance);
EngineResult runtimeSetPreviewVoiceProperty(uint64_t voiceInstance, uint8_t property,
    float value, harken::studio::types::ObjectId sendBusId = {});
EngineResult runtimeSetPreviewVoiceEffect(uint64_t voiceInstance, harken::studio::types::ObjectId effectId,
    uint32_t effectType, const std::vector<float>& parameters, bool bypass);
EngineResult runtimeSetPreviewBusEffect(uint64_t ownerId, harken::studio::types::ObjectId busId,
    harken::studio::types::ObjectId effectId, uint32_t effectType,
    const std::vector<float>& parameters, bool bypass);
void runtimePumpNullMixer(std::uint32_t blockCount);
void runtimeSetVoicePitchByName(const QString& name, float cents);
void runtimeSetVoiceVolumeByName(const QString& name, float volumeDb);
void runtimeSetVoiceOutputVolumeByName(const QString& name, float volumeDb);
void runtimeSetVoiceSpatMixByName(const QString& name, float mix);
void runtimeSetVoiceDistanceScaleByName(const QString& name, float scale);
void runtimeSetVoiceSendsByName(const QString& name,
                                const std::vector<std::pair<harken::studio::types::ObjectId, float>>& sends);
bool runtimeSetPlaybackPosition(uint64_t handle, float x, float y, float z);
bool runtimeOwnsPlayback(uint64_t handle);

bool runtimeCurrentWorldBusAdmissionIsOpen(uint64_t worldGeneration);
EngineResult runtimeSetBusMute(harken::studio::types::ObjectId busId, bool mute, uint32_t fadeMs);
EngineResult runtimeSetBusSolo(harken::studio::types::ObjectId busId, bool solo, uint32_t fadeMs);
EngineResult runtimeSetBusOutputVolume(harken::studio::types::ObjectId busId, float db, uint32_t fadeMs);

} // namespace Detail
} // namespace bridge
} // namespace harken::studio
