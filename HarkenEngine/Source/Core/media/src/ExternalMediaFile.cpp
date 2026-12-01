#include "harken/media/ExternalMediaFile.h"
#include "harken/media/PackFormatV2.h"

namespace harken {

bool IsExternalMediaFile(const std::uint8_t* bytes, std::size_t size) noexcept {
    constexpr auto length = sizeof(kExternalMediaMagic) - 1;
    return size >= length && std::memcmp(bytes, kExternalMediaMagic, length) == 0;
}

VnResult ReadExternalMediaHeader(const StreamByteSource& source, VnSoundId expectedId,
        PackTocEntry& out, StreamReadCancellation cancellation) {
    std::array<std::uint8_t, kExternalMediaHeaderBytes> header{};
    const auto length = source.ByteCount();
    if (length < header.size() ||
        ReadStreamBytes(source, 0, header.data(), header.size(), cancellation) != StreamReadStatus::Ok ||
        !IsExternalMediaFile(header.data(), header.size()) || LoadLE32(header.data() + 84) != 0 ||
        Fnv1a64(header.data(), 88) != LoadLE64(header.data() + 88))
        return VN_BAD_STREAM_FILE;
    static_assert(sizeof(HkPackMedia) == 76);
    const auto media = ReadPackMedia(header.data() + 8);
    if (IsNull(expectedId) || media.soundId != expectedId ||
        media.sampleRate == 0 || media.sampleRate > 1'000'000 ||
        media.channelCount == 0 || media.channelCount > 8 || media.frameCount == 0 ||
        media.blobOffset != header.size() || media.blobBytes != length - header.size() ||
        (media.flags & ~HK_PACK_MEDIA_KNOWN_FLAGS) != 0)
        return VN_BAD_STREAM_FILE;
    if (media.flags & HK_PACK_MEDIA_FLAG_LOOPABLE) {
        if (media.loopStartFrame >= media.loopEndFrame || media.loopEndFrame > media.frameCount)
            return VN_BAD_STREAM_FILE;
    } else if (media.loopStartFrame != 0 || media.loopEndFrame != 0) {
        return VN_BAD_STREAM_FILE;
    }
    if (media.sampleFormat == HK_PACK_SAMPLE_FORMAT_F32_PLANAR) {
        const auto frameBytes = media.channelCount * sizeof(float);
        if (media.blobBytes % frameBytes || media.blobBytes / frameBytes != media.frameCount)
            return VN_BAD_STREAM_FILE;
    } else if (media.sampleFormat != HK_PACK_SAMPLE_FORMAT_VORBIS_RESIDENT ||
               media.blobBytes < sizeof(HkPackVorbisHeader)) {
        return VN_BAD_STREAM_FILE;
    }
    out = media;
    return VN_OK;
}

} // namespace harken
