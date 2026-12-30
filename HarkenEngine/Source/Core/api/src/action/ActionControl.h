#pragma once

#include <harken/Harken.h>

namespace harken_api::ActionControl {
VnResult DrainVoiceLimitEvents(VnVoiceLimitEventV1* events, uint32_t capacity,
                              uint32_t* outCount, uint64_t* outDropped);
VnResult QueryActionFiring(VnActionFiringHandle firing,
                              VnActionFiringInfo* outInfo);
VnResult SeekActionFiring(const VnActionSeekDescV1* desc,
                             VnActionSeekTicket* outTicket);
VnResult QueryActionSeek(VnActionSeekTicket ticket,
                            VnActionSeekInfoV1* outInfo);
VnResult ReleaseActionSeek(VnActionSeekTicket ticket);
VnResult QueryActionStep(VnActionFiringHandle firing,
                            uint32_t authoredEventIndex,
                            VnActionStepResult* outResult);
VnResult ReleaseActionFiring(VnActionFiringHandle firing);
VnResult StopActionFiring(VnActionFiringHandle firing, uint32_t fadeMs);
VnResult StopAll(uint32_t fadeMs);
VnResult PostAction(const VnPostActionDesc* desc, VnActionFiringHandle* outFiring,
                    const int64_t* position = nullptr);
VnResult PostNamedResidentActionV1(const VnNamedResidentPostV1* desc, uint64_t* outFiring);
} // namespace harken_api::ActionControl
