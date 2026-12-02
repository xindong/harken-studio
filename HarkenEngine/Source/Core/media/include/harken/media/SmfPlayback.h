#pragma once

#include "harken/media/PcmRegistry.h"
#include "harken/media/SmfMedia.h"

namespace harken {
VnResult PrepareSmfRange(VorbisCodec* codec, const SmfMedia& media, std::size_t budget,
    std::shared_ptr<const PackMediaRange>& out, bool metadataOnly = false);
VnResult PrepareSmfResident(PCMRegistry& registry, VnSoundId soundId, const SmfMedia& media,
    PCMRegistry::PreparedPackSamples& out, detail::PackDecodeCharge& staging);
}
