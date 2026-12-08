#ifndef HARKEN_PACK_RUNTIME_MEDIA_IMAGE_H
#define HARKEN_PACK_RUNTIME_MEDIA_IMAGE_H

#include <harken_pack/PackChecksum.h>
#include <harken_pack/PackMedia.h>
#include <algorithm>
#include <bit>
#include <cstdint>
#include <cstring>
#include <span>

namespace harken::runtime_media {

static_assert(std::endian::native == std::endian::little);

struct Info {
    std::uint32_t sampleRate = 0, channelCount = 0, sampleFormat = 0;
    std::uint64_t frameCount = 0, loopStartFrame = 0, loopEndFrame = 0;
};

inline Info Describe(const HkRuntimeMediaHeader& header) {
    return {header.sampleRate, header.channelCount, header.sampleFormat, header.frameCount,
            header.loopStartFrame, header.loopEndFrame};
}

inline bool ValidShape(const Info& info) {
    return info.sampleRate && info.sampleRate <= 1000000 && info.channelCount && info.channelCount <= 8 &&
        info.frameCount && ((!info.loopStartFrame && !info.loopEndFrame) ||
        (info.loopStartFrame < info.loopEndFrame && info.loopEndFrame <= info.frameCount)) &&
        (info.sampleFormat == HK_PACK_SAMPLE_FORMAT_F32_PLANAR ||
         info.sampleFormat == HK_PACK_SAMPLE_FORMAT_VORBIS_RESIDENT);
}

inline bool MakeHeader(const Info& info, std::uint64_t vorbisBytes, HkRuntimeMediaHeader& header) {
    if (!ValidShape(info)) return false;
    const bool pcm = info.sampleFormat == HK_PACK_SAMPLE_FORMAT_F32_PLANAR;
    const auto count = [](std::uint64_t size, std::uint32_t block) {
        return size / block + (size % block != 0);
    };
    std::uint64_t bytes = vorbisBytes;
    if (pcm) {
        const auto chunks = count(info.frameCount, HK_RUNTIME_MEDIA_PCM_CHUNK_FRAMES);
        if (chunks > UINT32_MAX) return false;
        bytes = chunks * HK_RUNTIME_MEDIA_PCM_CHUNK_FRAMES * info.channelCount * sizeof(float);
    } else if (bytes < sizeof(HkPackVorbisHeader)) return false;
    const auto blocks = count(bytes, HK_RUNTIME_MEDIA_CHECK_BLOCK_BYTES);
    if (blocks > UINT32_MAX) return false;
    header = {};
    std::memcpy(header.magic, HK_RUNTIME_MEDIA_MAGIC, sizeof(header.magic));
    header.version = HK_RUNTIME_MEDIA_VERSION;
    header.headerBytes = sizeof(header);
    header.sampleFormat = info.sampleFormat;
    header.sampleRate = info.sampleRate;
    header.channelCount = info.channelCount;
    header.frameCount = info.frameCount;
    header.loopStartFrame = info.loopStartFrame;
    header.loopEndFrame = info.loopEndFrame;
    header.pcmChunkFrames = pcm ? HK_RUNTIME_MEDIA_PCM_CHUNK_FRAMES : 0;
    header.checkBlockBytes = HK_RUNTIME_MEDIA_CHECK_BLOCK_BYTES;
    header.checkBlockCount = static_cast<std::uint32_t>(blocks);
    header.directoryOffset = sizeof(header);
    header.payloadOffset = sizeof(header) + blocks * sizeof(std::uint64_t);
    header.payloadBytes = bytes;
    return true;
}

inline bool ValidHeader(const HkRuntimeMediaHeader& header, std::uint64_t mediaBytes) {
    HkRuntimeMediaHeader expected;
    return MakeHeader(Describe(header), header.payloadBytes, expected) &&
        std::memcmp(&expected, &header, offsetof(HkRuntimeMediaHeader, payloadChecksum)) == 0 &&
        mediaBytes == expected.payloadOffset + expected.payloadBytes;
}

inline std::uint64_t MetadataHash(const HkRuntimeMediaHeader& header, const void* directory) {
    return hkPackFnv1a64(directory, static_cast<std::size_t>(header.checkBlockCount) * sizeof(std::uint64_t),
        hkPackFnv1a64(&header, offsetof(HkRuntimeMediaHeader, metadataHash), HK_PACK_FNV1A64_OFFSET_BASIS));
}

enum class PcmOrder { Planar, Interleaved };

inline bool ReadMetadata(std::span<const std::uint8_t> image, Info& info, std::uint64_t& hash) {
    if (image.size() < sizeof(HkRuntimeMediaHeader)) return false;
    HkRuntimeMediaHeader header;
    std::memcpy(&header, image.data(), sizeof(header));
    if (!ValidHeader(header, image.size()) ||
        header.metadataHash != MetadataHash(header, image.data() + header.directoryOffset)) return false;
    info = Describe(header);
    hash = header.metadataHash;
    return true;
}

inline bool WriteImage(HkRuntimeMediaHeader header, std::span<const std::uint8_t> input, PcmOrder order,
                       std::span<std::uint8_t> image) {
    if (!ValidHeader(header, image.size())) return false;
    auto* payload = image.data() + header.payloadOffset;
    if (header.sampleFormat == HK_PACK_SAMPLE_FORMAT_F32_PLANAR) {
        if (input.size() != header.frameCount * header.channelCount * sizeof(float)) return false;
        for (std::size_t offset = 0; offset < input.size(); offset += sizeof(float)) {
            std::uint32_t bits;
            std::memcpy(&bits, input.data() + offset, sizeof(bits));
            if ((bits & 0x7f800000u) == 0x7f800000u) return false;
        }
        auto* dest = payload;
        for (std::uint64_t first = 0; first < header.frameCount; first += HK_RUNTIME_MEDIA_PCM_CHUNK_FRAMES) {
            const auto valid = std::min<std::uint64_t>(HK_RUNTIME_MEDIA_PCM_CHUNK_FRAMES, header.frameCount - first);
            for (std::uint32_t ch = 0; ch < header.channelCount; ++ch) {
                if (order == PcmOrder::Planar) {
                    std::memcpy(dest, input.data() + (ch * header.frameCount + first) * sizeof(float), valid * sizeof(float));
                } else {
                    for (std::uint64_t frame = 0; frame < valid; ++frame)
                        std::memcpy(dest + frame * sizeof(float), input.data() +
                            ((first + frame) * header.channelCount + ch) * sizeof(float), sizeof(float));
                }
                std::memset(dest + valid * sizeof(float), 0, (HK_RUNTIME_MEDIA_PCM_CHUNK_FRAMES - valid) * sizeof(float));
                dest += HK_RUNTIME_MEDIA_PCM_CHUNK_FRAMES * sizeof(float);
            }
        }
    } else {
        if (input.size() != header.payloadBytes) return false;
        std::memcpy(payload, input.data(), input.size());
    }
    header.payloadChecksum = hkPackFnv1a64(payload, header.payloadBytes, HK_PACK_FNV1A64_OFFSET_BASIS);
    auto* directory = image.data() + header.directoryOffset;
    for (std::uint64_t i = 0; i < header.checkBlockCount; ++i) {
        const auto at = i * header.checkBlockBytes;
        const auto size = std::min<std::uint64_t>(header.checkBlockBytes, header.payloadBytes - at);
        const auto checksum = hkPackFnv1a64(payload + at, size, HK_PACK_FNV1A64_OFFSET_BASIS);
        std::memcpy(directory + i * sizeof(checksum), &checksum, sizeof(checksum));
    }
    header.metadataHash = MetadataHash(header, directory);
    std::memcpy(image.data(), &header, sizeof(header));
    return true;
}

}
#endif
