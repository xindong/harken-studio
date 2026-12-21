#pragma once

#include <harken/Harken.h>

namespace harken_api::BusEffects {
VnResult SetBusEffect(VnBusId busId, uint32_t slot, VnEffectType type,
                         const VnEffectDesc* desc);
VnResult ClearBusEffect(VnBusId busId, uint32_t slot);
VnResult SetBusEffectParam(VnBusId busId, uint32_t slot, uint32_t paramIndex,
                              float value);
VnResult SetBusEffectBypass(VnBusId busId, uint32_t slot,
                               uint32_t bypass01);
VnResult ResetBusEffect(VnBusId busId, uint32_t effectSlot,
                           VnEffectType expectedEffectType);
VnResult SetBusEffectDynamicRoute(
    VnBusId targetBusId, uint32_t effectSlot, uint32_t routeSlot,
    const VnEffectDynamicRouteDesc* desc);
VnResult ClearBusEffectDynamicRoute(
    VnBusId targetBusId, uint32_t effectSlot, uint32_t routeSlot,
    VnEffectType expectedEffectType);
} // namespace harken_api::BusEffects
