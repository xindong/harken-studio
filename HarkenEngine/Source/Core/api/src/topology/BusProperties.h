#pragma once

#include <harken/Harken.h>

namespace harken_api::BusProperties {
VnResult SetBusFaderPoint(VnBusId busId, uint32_t faderAfterSlot);
VnResult SetBusOutputVolume(VnBusId busId, float volumeDb, uint32_t rampMs);
VnResult SetBusVolume(VnBusId busId, float volumeDb, uint32_t rampMs);
VnResult SetBusFilter(VnBusId busId, uint32_t filterKind, float cutoffHz,
                         float q, uint32_t enable01, uint32_t rampMs);
VnResult SetBusOutputFilter(VnBusId busId, uint32_t filterKind,
                               float cutoffHz, float q, uint32_t enable01,
                               uint32_t rampMs);
VnResult SetBusMute(VnBusId busId, uint32_t mute01, uint32_t fadeMs);
VnResult SetBusSolo(VnBusId busId, uint32_t solo01, uint32_t fadeMs);
} // namespace harken_api::BusProperties
