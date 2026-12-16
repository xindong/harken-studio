#pragma once

#include <harken/Harken.h>

namespace harken_api::EngineSession {
VnResult BeginOutputPreparation(const VnConfig* config, uint64_t* outTicket);
VnResult CancelOutputPreparation(uint64_t ticket);
VnResult Init(const VnConfig* config);
VnResult InitWithOutputPreparation(const VnConfig* config, uint64_t ticket);
VnResult Suspend(void);
VnResult Resume(void);
VnResult SetHostOutputMute(uint32_t mute01, uint32_t fadeMs);
VnResult QueryHostOutputFormat(VnHostOutputFormatV1* outFormat);
VnResult RenderHostOutput(float* interleavedOut, uint32_t frameCount,
                             uint32_t channelCount);
VnResult Term(void);
VnResult GetRuntimeFaultInfo(VnRuntimeFaultInfoV1* outInfo);
VnResult Update(void);
} // namespace harken_api::EngineSession
