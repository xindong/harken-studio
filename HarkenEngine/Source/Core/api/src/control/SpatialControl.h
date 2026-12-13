#pragma once

#include <harken/Harken.h>

namespace harken_api::SpatialControl {
VnResult SetVoicePosition(VnVoiceHandle handle, VnVec3 position);
VnResult SetVoiceDistanceScale(VnVoiceHandle handle, float scale);
VnResult SetVoiceSpatializationMix(VnVoiceHandle handle, float mix);
VnResult SetVoicePan(VnVoiceHandle handle, float pan);
VnResult SetVoiceWidth(VnVoiceHandle handle, float width);
VnResult SetListener(VnVec3 pos, VnVec3 forward, VnVec3 up);
VnResult SetListenerDistanceReference(VnEmitterHandle handle);
VnResult RegisterAttenuation(VnAttenuationId id,
                                const VnAttenuationDesc* desc);
VnResult BindVoiceAttenuation(VnVoiceHandle handle,
                                 VnAttenuationId attenuationId);
VnResult SetVoiceOrientation(VnVoiceHandle handle, VnVec3 forward);
VnResult CreateEmitter(VnEmitterHandle* outHandle);
VnResult CreateEmitterEx(const VnEmitterCreateDescV1* desc,
                          VnEmitterHandle* outHandle);
VnResult DestroyEmitter(VnEmitterHandle handle);
VnResult SetEmitterPosition(VnEmitterHandle handle, VnVec3 position);
VnResult SetEmitterDistanceScale(VnEmitterHandle handle, float scale);
VnResult SetEmitterOrientation(VnEmitterHandle handle, VnVec3 forward);
VnResult ReplaceAttenuation(VnAttenuationId id,
                               const VnAttenuationDesc* desc);
VnResult StopEmitter(VnEmitterHandle handle, uint32_t fadeMs);
} // namespace harken_api::SpatialControl
