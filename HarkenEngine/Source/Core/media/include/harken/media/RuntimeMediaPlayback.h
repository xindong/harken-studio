#pragma once

#include "harken/media/PcmRegistry.h"
#include "harken/media/RuntimeMedia.h"

namespace harken {
VnResult PrepareRuntimeMediaRange(VorbisCodec* codec, const RuntimeMedia& media, std::size_t budget,
    std::shared_ptr<const PackMediaRange>& out, bool metadataOnly = false);
VnResult PrepareRuntimeMediaResident(PCMRegistry& registry, VnSoundId soundId, const RuntimeMedia& media,
    PCMRegistry::PreparedPackSamples& out, detail::PackDecodeCharge& staging);
}
