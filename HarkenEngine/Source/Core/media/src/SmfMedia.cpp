#include "harken/media/SmfMedia.h"
#include "ObservedStreamRead.h"
#include "harken/media/PackFormat.h"
#include "harken/media/VorbisMedia.h"
#include <bit>
#include <limits>

namespace harken {
namespace {
static_assert(sizeof(HkSmfHeader) == 104);
constexpr auto blockBytes = HK_SMF_CHECK_BLOCK_BYTES;
constexpr auto pcmFrames = HK_SMF_PCM_CHUNK_FRAMES;
constexpr auto headerBytes = sizeof(HkSmfHeader);

std::uint64_t DivUp(std::uint64_t n, std::uint64_t d) noexcept { return n / d + (n % d != 0); }

bool ValidShape(const SmfInfo& info) noexcept {
    return info.sampleRate && info.sampleRate <= 1000000 && info.channelCount && info.channelCount <= 8 &&
        info.frameCount && ((!info.loopStartFrame && !info.loopEndFrame) ||
        (info.loopStartFrame < info.loopEndFrame && info.loopEndFrame <= info.frameCount)) &&
        (info.sampleFormat == HK_PACK_SAMPLE_FORMAT_F32_PLANAR ||
         info.sampleFormat == HK_PACK_SAMPLE_FORMAT_VORBIS_RESIDENT);
}

bool PcmLayout(const SmfInfo& info, std::uint64_t& bytes) noexcept {
    const auto chunks = DivUp(info.frameCount, pcmFrames);
    if (chunks > UINT32_MAX) return false;
    bytes = chunks * pcmFrames * info.channelCount * sizeof(float);
    return true;
}

class VerifiedPayload final : public StreamByteSource {
public:
    std::shared_ptr<const StreamByteSource> file;
    std::uint64_t start = 0, length = 0;
    std::vector<std::uint8_t> directory;
    std::uint64_t ByteCount() const noexcept override { return length; }
    StreamReadResult ReadAt(std::uint64_t offset, void* destination, std::size_t bytes,
                            StreamReadCancellation cancel) const override {
#if HARKEN_ENGINE_DEV
        if (auto* facts = ScopedSmfReadObservation::Current()) {
            ObservedStreamRead observed(*file, *facts);
            return ReadVerified(observed, offset, destination, bytes, cancel);
        }
#endif
        return ReadVerified(*file, offset, destination, bytes, cancel);
    }
private:
    StreamReadResult InvalidChecksum() const noexcept {
        file->NoteSmfChecksumFailure();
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

VnResult OpenSmfMedia(std::shared_ptr<const StreamByteSource> source,
        std::uint64_t mediaOffset, std::uint64_t mediaBytes, std::size_t metadataBudget,
        SmfMedia& out, StreamReadCancellation cancel) try {
    if (!source) return VN_INVALID_ARG;
    const auto length = source->ByteCount();
    std::array<std::uint8_t, headerBytes> bytes;
    if (mediaOffset > length || mediaBytes > length - mediaOffset || mediaBytes < bytes.size() ||
        ReadStreamBytes(*source, mediaOffset, bytes.data(), bytes.size(), cancel) != StreamReadStatus::Ok)
        return VN_BAD_STREAM_FILE;
    const auto* h = bytes.data();
    SmfMedia media;
    media.info = {LoadLE32(h + 20), LoadLE32(h + 24), LoadLE32(h + 16), LoadLE64(h + 32),
                  LoadLE64(h + 40), LoadLE64(h + 48)};
    media.pcmChunkFrames = LoadLE32(h + 28);
    const auto count = LoadLE32(h + 60);
    const auto directoryBytes = std::uint64_t(count) * 8;
    const auto begin = LoadLE64(h + 72);
    const auto payloadBytes = LoadLE64(h + 80);
    const bool pcm = media.info.sampleFormat == HK_PACK_SAMPLE_FORMAT_F32_PLANAR;
    std::uint64_t pcmSize;
    if (std::memcmp(h, HK_SMF_MAGIC, 8) || LoadLE32(h + 8) != HK_SMF_VERSION ||
        LoadLE32(h + 12) != headerBytes || !ValidShape(media.info) || LoadLE32(h + 56) != blockBytes ||
        LoadLE64(h + 64) != headerBytes || begin != headerBytes + directoryBytes || begin > mediaBytes ||
        !payloadBytes || payloadBytes != mediaBytes - begin || count != DivUp(payloadBytes, blockBytes) ||
        media.pcmChunkFrames != (pcm ? pcmFrames : 0) ||
        (pcm && (!PcmLayout(media.info, pcmSize) || pcmSize != payloadBytes)) ||
        (!pcm && payloadBytes < sizeof(HkPackVorbisHeader))) return VN_BAD_STREAM_FILE;
    media.metadataBytes = sizeof(VerifiedPayload) + directoryBytes;
    if (media.metadataBytes > metadataBudget) return VN_PACK_RESIDENT_CAPACITY;
    auto payload = std::make_shared<VerifiedPayload>();
    payload->directory.resize(static_cast<std::size_t>(directoryBytes));
    if (ReadStreamBytes(*source, mediaOffset + headerBytes, payload->directory.data(),
            payload->directory.size(), cancel) != StreamReadStatus::Ok) return VN_BAD_STREAM_FILE;
    media.metadataHash = Fnv1a64(payload->directory.data(), payload->directory.size(),
        Fnv1a64(h, offsetof(HkSmfHeader, metadataHash)));
    if (media.metadataHash != LoadLE64(h + 96)) return VN_BAD_STREAM_FILE;
    payload->file = std::move(source);
    payload->start = mediaOffset + begin;
    payload->length = payloadBytes;
    media.payloadChecksum = LoadLE64(h + 88);
    media.payload = std::move(payload);
    out = std::move(media);
    return VN_OK;
} catch (const std::bad_alloc&) { return VN_OUT_OF_MEMORY; }

VnResult ReadSmfPcmChunk(const SmfMedia& media, std::uint32_t chunk, std::span<float> staging,
                         StreamReadCancellation cancel) {
    if (!media.payload || media.info.sampleFormat != HK_PACK_SAMPLE_FORMAT_F32_PLANAR ||
        media.pcmChunkFrames != pcmFrames || !ValidShape(media.info)) return VN_INVALID_ARG;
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

VnResult BuildSmfMedia(const SmfInfo& info, std::span<const std::uint8_t> input,
                       std::vector<std::uint8_t>& out) try {
    if (!ValidShape(info) || input.empty()) return VN_INVALID_ARG;
    const bool pcm = info.sampleFormat == HK_PACK_SAMPLE_FORMAT_F32_PLANAR;
    std::uint64_t size = input.size();
    if (pcm) {
        if (!PcmLayout(info, size) || input.size() != info.frameCount * info.channelCount * sizeof(float))
            return VN_INVALID_ARG;
        for (std::size_t i = 0; i < input.size(); i += sizeof(float))
            if ((LoadLE32(input.data() + i) & 0x7f800000u) == 0x7f800000u) return VN_INVALID_ARG;
    } else {
        VorbisMedia media;
        if (!ParseResidentVorbis(input.data(), input.size(), media) ||
            media.channels != info.channelCount || media.sampleRate != info.sampleRate ||
            media.frames != info.frameCount || media.loopStart != info.loopStartFrame ||
            media.loopEnd != info.loopEndFrame) return VN_INVALID_ARG;
    }
    const auto blocks = DivUp(size, blockBytes);
    const auto begin = headerBytes + blocks * 8;
    if (blocks > UINT32_MAX || begin > out.max_size() || size > out.max_size() - begin)
        return VN_PACK_RESIDENT_CAPACITY;
    std::vector<std::uint8_t> image(static_cast<std::size_t>(begin + size));
    auto* h = image.data();
    std::memcpy(h, HK_SMF_MAGIC, 8);
    StoreLE32(h + 8, HK_SMF_VERSION); StoreLE32(h + 12, headerBytes);
    StoreLE32(h + 16, info.sampleFormat); StoreLE32(h + 20, info.sampleRate);
    StoreLE32(h + 24, info.channelCount); StoreLE32(h + 28, pcm ? pcmFrames : 0);
    StoreLE64(h + 32, info.frameCount); StoreLE64(h + 40, info.loopStartFrame);
    StoreLE64(h + 48, info.loopEndFrame); StoreLE32(h + 56, blockBytes);
    StoreLE32(h + 60, static_cast<std::uint32_t>(blocks)); StoreLE64(h + 64, headerBytes);
    StoreLE64(h + 72, begin); StoreLE64(h + 80, size);
    auto* payload = h + begin;
    if (pcm) {
        auto* dest = payload;
        for (std::uint64_t first = 0; first < info.frameCount; first += pcmFrames) {
            const auto n = std::min<std::uint64_t>(pcmFrames, info.frameCount - first);
            for (unsigned ch = 0; ch < info.channelCount; ++ch) {
                std::memcpy(dest, input.data() + (ch * info.frameCount + first) * sizeof(float), n * sizeof(float));
                dest += pcmFrames * sizeof(float);
            }
        }
    } else std::memcpy(payload, input.data(), input.size());
    StoreLE64(h + 88, Fnv1a64(payload, static_cast<std::size_t>(size)));
    for (std::uint64_t i = 0; i < blocks; ++i) {
        const auto at = i * blockBytes;
        StoreLE64(h + headerBytes + i * 8, Fnv1a64(payload + at,
            static_cast<std::size_t>(std::min<std::uint64_t>(blockBytes, size - at))));
    }
    StoreLE64(h + 96, Fnv1a64(h + headerBytes, static_cast<std::size_t>(blocks * 8),
        Fnv1a64(h, offsetof(HkSmfHeader, metadataHash))));
    out = std::move(image);
    return VN_OK;
} catch (const std::bad_alloc&) { return VN_OUT_OF_MEMORY; }
}
