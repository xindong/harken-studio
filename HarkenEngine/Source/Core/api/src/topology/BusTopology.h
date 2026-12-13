#pragma once

#include <harken/Harken.h>

namespace harken_api::BusTopology {
VnResult ApplyBusTopology(const VnBusTopologyDesc* topology);
VnResult CreateBus(VnBusId busId, VnBusId parentId);
VnResult ReparentBus(VnBusId busId, VnBusId newParentId);
VnResult DestroyBus(VnBusId busId);
VnResult ConnectBusSend(VnBusId fromBus, VnBusId toBus, float levelDb);
VnResult DisconnectBusSend(VnBusId fromBus, VnBusId toBus);
VnResult SetBusSendLevel(VnBusId fromBus, VnBusId toBus, float levelDb,
                            uint32_t rampMs);
VnResult SetVoiceSend(VnVoiceHandle handle, uint32_t sendSlot, VnBusId toBus,
                         float levelDb);
VnResult ClearVoiceSend(VnVoiceHandle handle, uint32_t sendSlot);
VnResult SetVoiceSendLevel(VnVoiceHandle handle, uint32_t sendSlot,
                              float levelDb, uint32_t rampMs);
VnResult SetBusOutputLayout(VnBusId busId, uint32_t layout);
VnResult SetBusDownmixMatrix(VnBusId busId, const VnDownmixMatrixDesc* desc);
VnResult ResetBusDownmixMatrix(VnBusId busId);
} // namespace harken_api::BusTopology
