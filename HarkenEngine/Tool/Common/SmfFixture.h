#pragma once

#include "harken/media/SmfPlayback.h"

namespace harkenhost {

inline VnResult InstallSmfRange(harken::PCMRegistry& registry, VnSoundId sound,
    const std::shared_ptr<const harken::StreamByteSource>& source, std::size_t budget) {
    if (!source) return VN_CONTENT_NOT_LOADED;
    if (registry.CookieOf(sound)) return VN_IN_USE;
    harken::SmfMedia media;
    auto result = harken::OpenSmfMedia(source, 0, source->ByteCount(), budget, media);
    if (result != VN_OK) return result;
    std::shared_ptr<const harken::PackMediaRange> range;
    result = harken::PrepareSmfRange(registry.SmfCodec(), media, budget, range, true);
    if (result != VN_OK) return result;
    harken::PCMRegistry::PreparedPackSamples samples;
    result = registry.PreparePackRangeSamples(sound, std::move(range), &samples);
    if (result != VN_OK) return result;
    harken::PCMRegistry::PackReferenceRegistration row{};
    row.soundId = sound;
    row.samples = &samples;
    harken::PCMRegistry::PreparedPackMutation mutation;
    result = registry.PreparePackMutation(&row, 1, 0, &mutation);
    if (result == VN_OK) registry.CommitPreparedPackMutation(&mutation);
    return result;
}

}
