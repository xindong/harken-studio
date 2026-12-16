#pragma once

#include <harken/Harken.h>

namespace harken_api::VoiceEffects {
VnResult SetVoiceEffectBypass(VnVoiceHandle handle, uint32_t slot,
                                 uint32_t bypass01);
VnResult ResetVoiceEffect(VnVoiceHandle handle, uint32_t effectSlot,
                             VnEffectType expectedEffectType);
VnResult SetVoiceEffect(VnVoiceHandle handle, uint32_t slot,
                           VnEffectType type, const VnEffectDesc* desc);
VnResult ClearVoiceEffect(VnVoiceHandle handle, uint32_t slot);
VnResult SetVoiceEffectParam(VnVoiceHandle handle, uint32_t slot,
                                uint32_t paramIndex, float value);
} // namespace harken_api::VoiceEffects
