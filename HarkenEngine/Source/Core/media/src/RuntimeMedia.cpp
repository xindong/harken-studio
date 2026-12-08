#include "harken/media/RuntimeMedia.h"
#include "ObservedStreamRead.h"
#include "harken/media/PackFormat.h"
#include "harken/media/VorbisMedia.h"
#include <bit>
#include <limits>

namespace harken {
namespace {
static_assert(sizeof(HkRuntimeMediaHeader) == 104);
constexpr auto blockBytes = HK_RUNTIME_MEDIA_CHECK_BLOCK_BYTES;
constexpr auto pcmFrames = HK_RUNTIME_MEDIA_PCM_CHUNK_FRAMES;
constexpr auto headerBytes = sizeof(HkRuntimeMediaHeader);

class VerifiedPayload final : public StreamByteSource {
public:
    std::shared_ptr<const StreamByteSource> file;
    std::uint64_t start = 0, length = 0;
    std::vector<std::uint8_t> directory;
    std::uint64_t ByteCount() const noexcept override { return length; }
    StreamReadResult ReadAt(std::uint64_t offset, void* destination, std::size_t bytes,
                            StreamReadCancellation cancel) const override {
#if HARKEN_ENGINE_DEV
        if (auto* facts = ScopedRuntimeMediaReadObservation::Current()) {
            ObservedStreamRead observed(*file, *facts);
            return ReadVerified(observed, offset, destination, bytes, cancel);
        }
#endif
        return ReadVerified(*file, offset, destination, bytes, cancel);
    }
private:
    StreamReadResult InvalidChecksum() const noexcept {
        file->NoteRuntimeMediaChecksumFailure();
        return {};
    }
    StreamReadResult ReadVerified(const StreamByteSource& source, std::uint64_t offset, void* destination,
                                  std::size_t bytes, StreamReadCancellation cancel) const {
        if (offset > length || bytes > length - offset || (bytes && !destination)) return {};
        auto* out = static_cast<std::uint8_t*>(destination);
        std::array<std::uint8_t, blockBytes> scratch;
        std::size_t done = 0;
        while (done < bytes) {
            if (cancel.IsCancelled()) return {StreamReadStatus::Cancelled, 0};
            const auto at = offset + done;
            const auto first = at / blockBytes;
            const auto inside = std::size_t(at % blockBytes);
            const auto begin = at - inside;
            const auto physical = std::size_t(std::min<std::uint64_t>(blockBytes, length - begin));
            const auto take = std::min(bytes - done, physical - inside);
            const bool aligned = !inside && take == physical;
            std::size_t count = physical;
            if (aligned && bytes - done > physical) {
                count = bytes - done;
                if (at + count != length) count -= count % blockBytes;
            }
            auto* buffer = aligned ? out + done : scratch.data();
            const auto status = ReadStreamBytes(source, start + begin, buffer, count, cancel);
            if (status != StreamReadStatus::Ok) return {status, 0};
            const auto* expected = directory.data() + first * 8;
            std::size_t checked = 0;
            while (count - checked > blockBytes) {
                const auto second = std::min<std::size_t>(blockBytes, count - checked - blockBytes);
                const auto* pair = buffer + checked;
                const auto hashes = Fnv1a64Pair(pair, blockBytes, pair + blockBytes, second);
                if (hashes[0] != LoadLE64(expected) || hashes[1] != LoadLE64(expected + 8)) return InvalidChecksum();
                checked += blockBytes + second;
                expected += 16;
            }
            if (checked < count && Fnv1a64(buffer + checked, count - checked) != LoadLE64(expected)) return InvalidChecksum();
            if (!aligned) std::memcpy(out + done, buffer + inside, take);
            done += aligned ? count : take;
        }
        return cancel.IsCancelled() ? StreamReadResult{StreamReadStatus::Cancelled, 0} :
                                      StreamReadResult{StreamReadStatus::Ok, done};
    }
};
}

VnResult OpenRuntimeMedia(std::shared_ptr<const StreamByteSource> source,
        std::uint64_t mediaOffset, std::uint64_t mediaBytes, std::size_t metadataBudget,
        RuntimeMedia& out, StreamReadCancellation cancel) try {
    if (!source) return VN_INVALID_ARG;
    const auto length = source->ByteCount();
    std::array<std::uint8_t, headerBytes> bytes;
    if (mediaOffset > length || mediaBytes > length - mediaOffset || mediaBytes < bytes.size() ||
        ReadStreamBytes(*source, mediaOffset, bytes.data(), bytes.size(), cancel) != StreamReadStatus::Ok)
        return VN_BAD_STREAM_FILE;
    HkRuntimeMediaHeader header;
    std::memcpy(&header, bytes.data(), sizeof(header));
    if (!runtime_media::ValidHeader(header, mediaBytes)) return VN_BAD_STREAM_FILE;
    RuntimeMedia media;
    media.info = runtime_media::Describe(header);
    media.pcmChunkFrames = header.pcmChunkFrames;
    const auto directoryBytes = std::uint64_t(header.checkBlockCount) * sizeof(std::uint64_t);
    media.metadataBytes = sizeof(VerifiedPayload) + directoryBytes;
    if (media.metadataBytes > metadataBudget) return VN_PACK_RESIDENT_CAPACITY;
    auto payload = std::make_shared<VerifiedPayload>();
    payload->directory.resize(static_cast<std::size_t>(directoryBytes));
    if (ReadStreamBytes(*source, mediaOffset + headerBytes, payload->directory.data(),
            payload->directory.size(), cancel) != StreamReadStatus::Ok) return VN_BAD_STREAM_FILE;
    media.metadataHash = runtime_media::MetadataHash(header, payload->directory.data());
    if (media.metadataHash != header.metadataHash) return VN_BAD_STREAM_FILE;
    payload->file = std::move(source);
    payload->start = mediaOffset + header.payloadOffset;
    payload->length = header.payloadBytes;
    media.payloadChecksum = header.payloadChecksum;
    media.payload = std::move(payload);
    out = std::move(media);
    return VN_OK;
} catch (const std::bad_alloc&) { return VN_OUT_OF_MEMORY; }

VnResult ReadRuntimeMediaPcmChunk(const RuntimeMedia& media, std::uint32_t chunk, std::span<float> staging,
                         StreamReadCancellation cancel) {
    if (!media.payload || media.info.sampleFormat != HK_PACK_SAMPLE_FORMAT_F32_PLANAR ||
        media.pcmChunkFrames != pcmFrames || !runtime_media::ValidShape(media.info)) return VN_INVALID_ARG;
    const auto count = pcmFrames * media.info.channelCount;
    const auto first = std::uint64_t(chunk) * pcmFrames;
    if (staging.size() < count || first >= media.info.frameCount) return VN_INVALID_ARG;
    const auto size = count * sizeof(float);
    if (ReadStreamBytes(*media.payload, std::uint64_t(chunk) * size, staging.data(), size, cancel)
        != StreamReadStatus::Ok) return VN_BAD_STREAM_FILE;
    const auto valid = std::min<std::uint64_t>(pcmFrames, media.info.frameCount - first);
    for (unsigned i = 0; i < count; ++i) {
        const auto bits = LoadLE32(reinterpret_cast<const std::uint8_t*>(staging.data() + i));
        if ((bits & 0x7f800000u) == 0x7f800000u || (i % pcmFrames >= valid && bits != 0))
            return VN_BAD_STREAM_FILE;
        if constexpr (std::endian::native != std::endian::little) staging[i] = std::bit_cast<float>(bits);
    }
    return VN_OK;
}

VnResult BuildRuntimeMedia(const RuntimeMediaInfo& info, std::span<const std::uint8_t> input,
                       std::vector<std::uint8_t>& out) try {
    HkRuntimeMediaHeader header;
    if (!runtime_media::MakeHeader(info, input.size(), header) || input.empty()) return VN_INVALID_ARG;
    if (info.sampleFormat == HK_PACK_SAMPLE_FORMAT_F32_PLANAR) {
        if (input.size() != info.frameCount * info.channelCount * sizeof(float)) return VN_INVALID_ARG;
    } else {
        VorbisMedia media;
        if (!ParseResidentVorbis(input.data(), input.size(), media) ||
            media.channels != info.channelCount || media.sampleRate != info.sampleRate ||
            media.frames != info.frameCount || media.loopStart != info.loopStartFrame ||
            media.loopEnd != info.loopEndFrame) return VN_INVALID_ARG;
    }
    if (header.payloadOffset + header.payloadBytes > out.max_size()) return VN_PACK_RESIDENT_CAPACITY;
    std::vector<std::uint8_t> image(static_cast<std::size_t>(header.payloadOffset + header.payloadBytes));
    if (!runtime_media::WriteImage(header, input, runtime_media::PcmOrder::Planar, image)) return VN_INVALID_ARG;
    out = std::move(image);
    return VN_OK;
} catch (const std::bad_alloc&) { return VN_OUT_OF_MEMORY; }
}
