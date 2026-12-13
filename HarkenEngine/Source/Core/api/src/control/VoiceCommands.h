#pragma once

#include <harken/Harken.h>

namespace harken_api::VoiceCommands {
VnResult CommitVoiceStart(VnVoiceHandle handle);
VnResult Stop(VnVoiceHandle handle, uint32_t fadeMs);
} // namespace harken_api::VoiceCommands
