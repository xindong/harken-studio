#pragma once
#include "harken/media/VorbisMedia.h"
#include <cstdint>
#include <vector>
#include <string>

namespace harken::test {
struct VorbisFixture {
    std::vector<std::uint8_t> media;
    // Interleaved samples in Vorbis order, decoded independently by vorbisfile.
    std::vector<float> reference;
};
VorbisFixture MakeIndexedStereoFixture(unsigned rate, unsigned frames,
                                       unsigned loopStart = 0, unsigned loopEnd = 0);
VorbisFixture MakeVorbisFixture(unsigned channels, bool streaming = false,
    std::uint64_t loopStart = 0, std::uint64_t loopEnd = 0,
    std::uint32_t granularity = 4096, bool packFormat = false, std::uint32_t leadingTrim = 0);
VorbisFixture MakeVorbisRateQualityFixture(unsigned sampleRate, unsigned quality, bool streaming = false,
    std::uint64_t loopStart = 0, std::uint64_t loopEnd = 0,
    std::uint32_t granularity = 4096, bool packFormat = false, std::uint32_t leadingTrim = 0);
VorbisFixture EncodeStereoLoopFixture(int rate, float quality, unsigned loopStart, unsigned loopEnd);
void ValidateVorbisFixtureSetup(const std::uint8_t* ident, std::size_t identBytes,
                               const std::uint8_t* setup, std::size_t setupBytes);
// Reference packet decoding tests the converter's seek metadata before it is
// consumed by the private decoder. Returned samples remain in Vorbis order.
std::vector<float> DecodeReferencePackets(const VorbisMedia& media,
    std::uint64_t frame, std::uint64_t count);
}
