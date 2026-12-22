#pragma once

#include <harken/Harken.h>

namespace harken_api::VoiceProperties {
VnResult SetVoiceOutputVolume(VnVoiceHandle handle, float volumeDb,
                                uint32_t rampMs);
VnResult SetVoiceVolume(VnVoiceHandle handle, float volumeDb,
                           uint32_t rampMs);
VnResult SetVoiceFilter(VnVoiceHandle handle, uint32_t filterKind,
                           float cutoffHz, float q, uint32_t enable01,
                           uint32_t rampMs);
VnResult SetVoicePitch(VnVoiceHandle handle, float ratio);
} // namespace harken_api::VoiceProperties
