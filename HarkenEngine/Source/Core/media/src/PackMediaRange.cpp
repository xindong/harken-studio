#include "harken/media/PackMediaRange.h"
#include "harken/media/VorbisDecoder.h"

#include "harken/media/PackFormat.h"
#include "harken/core/MediaCodec.h"

#include <algorithm>
#include <bit>
#include <cassert>
#include <cstring>
#include <initializer_list>
#include <limits>

namespace harken {

std::uint32_t PackMediaChunkCount(std::uint64_t frameCount, std::uint32_t chunkFrames) noexcept {
    if (frameCount == 0 || chunkFrames == 0) return 0;
    const std::uint64_t chunks = frameCount / chunkFrames + (frameCount % chunkFrames != 0);
    return chunks > std::numeric_limits<std::uint32_t>::max() ? 0 : static_cast<std::uint32_t>(chunks);
}

StreamReadStatus ReadPlanarMediaChunk(const StreamByteSource& source,
    std::uint64_t blobOffset, std::uint64_t frameCount, std::uint32_t channels,
    std::uint32_t chunkFrames, std::uint32_t chunk, float* staging,
    StreamReadCancellation cancellation) {
    const std::uint64_t first = static_cast<std::uint64_t>(chunk) * chunkFrames;
    if (staging == nullptr || channels == 0 || chunkFrames == 0 || first >= frameCount ||
        frameCount > std::numeric_limits<std::uint64_t>::max() / sizeof(float) / channels)
        return StreamReadStatus::IoError;
    const auto valid = static_cast<std::size_t>(std::min<std::uint64_t>(chunkFrames, frameCount - first));
    const std::uint64_t channelBytes = frameCount * sizeof(float);
    for (std::uint32_t ch = 0; ch < channels; ++ch) {
        float* destination = staging + static_cast<std::size_t>(ch) * chunkFrames;
        const std::uint64_t offset = blobOffset + ch * channelBytes + first * sizeof(float);
        if (offset < blobOffset) return StreamReadStatus::IoError;
        const auto status = ReadStreamBytes(source, offset, destination, valid * sizeof(float), cancellation);
        if (status != StreamReadStatus::Ok) return status;
        if (valid < chunkFrames)
            std::memset(destination + valid, 0, (chunkFrames - valid) * sizeof(float));
    }
    return StreamReadStatus::Ok;
}

bool PlanarChunkChecksumBuilder::Begin(std::uint64_t frameCount, std::uint32_t channels,
                                       std::uint32_t chunkFrames) {
    const auto chunks = PackMediaChunkCount(frameCount, chunkFrames);
    if (chunks == 0 || channels == 0 ||
        frameCount > std::numeric_limits<std::uint64_t>::max() / sizeof(float) / channels)
        return false;
    m_states.assign(chunks, kFnv1a64OffsetBasis);
    m_channelBytes = frameCount * sizeof(float);
    m_chunkBytesPerChannel = static_cast<std::uint64_t>(chunkFrames) * sizeof(float);
    m_position = 0;
    m_total = m_channelBytes * channels;
    return true;
}

void PlanarChunkChecksumBuilder::Add(const std::uint8_t* bytes, std::size_t count) {
    static constexpr std::uint8_t kZeros[256] = {};
    while (count != 0 && m_position < m_total) {
        const std::uint64_t inChannel = m_position % m_channelBytes;
        const auto chunk = static_cast<std::size_t>(inChannel / m_chunkBytesPerChannel);
        const std::uint64_t chunkEnd = std::min(m_channelBytes, (chunk + 1) * m_chunkBytesPerChannel);
        const auto take = static_cast<std::size_t>(std::min<std::uint64_t>(count, chunkEnd - inChannel));
        auto& state = m_states[chunk];
        state = Fnv1a64(bytes, take, state);
        bytes += take;
        count -= take;
        m_position += take;
        if (inChannel + take == m_channelBytes) {
            for (std::uint64_t pad = (chunk + 1) * m_chunkBytesPerChannel - m_channelBytes; pad != 0;) {
                const auto step = static_cast<std::size_t>(std::min<std::uint64_t>(pad, sizeof(kZeros)));
                state = Fnv1a64(kZeros, step, state);
                pad -= step;
            }
        }
    }
}

bool PlanarChunkChecksumBuilder::Complete() const noexcept {
    return !m_states.empty() && m_position == m_total;
}

static std::uint64_t FingerprintPlanes(const float* samples, std::size_t count,
    std::size_t planeFrames, std::size_t planeStride) noexcept {
    // XXH64 over native sample bits. The fingerprints live only in the open
    // Pack, so validation and playback always use the same byte order.
    static_assert(sizeof(float) == sizeof(std::uint32_t));
    constexpr std::uint64_t prime1 = 11400714785074694791ULL;
    constexpr std::uint64_t prime2 = 14029467366897019727ULL;
    constexpr std::uint64_t prime3 = 1609587929392839161ULL;
    constexpr std::uint64_t prime4 = 9650029242287828579ULL;
    constexpr std::uint64_t prime5 = 2870177450012600261ULL;
    const auto readPair = [](const float* pair) {
        std::uint64_t bits;
        std::memcpy(&bits, pair, sizeof(bits));
        return bits;
    };
    const auto mix = [](std::uint64_t lane, std::uint64_t bits) {
        return std::rotl(lane + bits * prime2, 31) * prime1;
    };
    const auto merge = [&](std::uint64_t hash, std::uint64_t lane) {
        return (hash ^ mix(0, lane)) * prime1 + prime4;
    };

    const auto byteCount = static_cast<std::uint64_t>(count) * sizeof(float);
    std::uint64_t hash = prime5;
    if (count >= 8) {
        std::uint64_t lane1 = prime1 + prime2;
        std::uint64_t lane2 = prime2;
        std::uint64_t lane3 = 0;
        std::uint64_t lane4 = std::uint64_t{0} - prime1;
        // A strided view only occurs for complete, eight-sample-aligned Pack
        // chunks. Iterate whole planes without adding a branch per hash lane.
        const auto strideGap = planeStride - planeFrames;
        do {
            const auto runs = (strideGap ? std::min(count, planeFrames) : count) / 8;
            count -= runs * 8;
            for (std::size_t i = 0; i < runs; ++i, samples += 8) {
                lane1 = mix(lane1, readPair(samples));
                lane2 = mix(lane2, readPair(samples + 2));
                lane3 = mix(lane3, readPair(samples + 4));
                lane4 = mix(lane4, readPair(samples + 6));
            }
            if (count >= 8) samples += strideGap;
        } while (count >= 8);
        hash = std::rotl(lane1, 1) + std::rotl(lane2, 7) +
               std::rotl(lane3, 12) + std::rotl(lane4, 18);
        for (const auto lane : {lane1, lane2, lane3, lane4})
            hash = merge(hash, lane);
    }
    hash += byteCount;
    while (count >= 2) {
        hash = std::rotl(hash ^ mix(0, readPair(samples)), 27) * prime1 + prime4;
        samples += 2;
        count -= 2;
    }
    if (count != 0) {
        const auto bits = std::bit_cast<std::uint32_t>(*samples);
        hash = std::rotl(hash ^ (std::uint64_t{bits} * prime1), 23) * prime2 + prime3;
    }
    hash ^= hash >> 33;
    hash *= prime2;
    hash ^= hash >> 29;
    hash *= prime3;
    return hash ^ (hash >> 32);
}

std::uint64_t PackPcmChunkFingerprint(const float* samples, std::size_t count) noexcept {
    return FingerprintPlanes(samples, count, count, count);
}

bool MatchesPackPcmWindow(std::span<const float> data, std::size_t frames,
                          std::uint32_t channels, std::size_t stride,
                          std::uint64_t expected) noexcept {
    if (!frames || !channels || stride < frames || frames > data.size() ||
        channels - 1u > (data.size() - frames) / stride) return false;
    const auto count = frames * channels;
    if (channels == 1 || stride == frames)
        return PackPcmChunkFingerprint(data.data(), count) == expected;
    if (frames % 8 != 0) return false;
    return FingerprintPlanes(data.data(), count, frames, stride) == expected;
}

bool ReadVerifiedPackMediaChunk(const PackMediaRange& range, std::uint32_t chunk,
                       std::vector<float>& staging) {
    staging.resize(static_cast<std::size_t>(range.chunkFrames) * range.channelCount);
    return ReadPlanarMediaChunk(*range.source, range.blobOffset, range.frameCount,
               range.channelCount, range.chunkFrames, chunk, staging.data(), {}) ==
               StreamReadStatus::Ok &&
           PackPcmChunkFingerprint(staging.data(), staging.size()) ==
               range.chunkChecksums[chunk];
}


bool EqualResidentSamples(const PCMView& left, const PCMView& right) noexcept {
    if (left.encoded != nullptr || right.encoded != nullptr) {
        if (left.encoded == nullptr || right.encoded == nullptr) return false;
        if (left.encoded == right.encoded) return true;
        const auto a = left.encoded->ContentBytes();
        const auto b = right.encoded->ContentBytes();
        return a.size() == b.size() && !a.empty() && std::memcmp(a.data(), b.data(), a.size()) == 0;
    }
    assert(left.stride == 1 && right.stride == 1);
    if (right.sampleFormat == PcmSampleFormat::Float32) {
        for (std::uint32_t ch = 0; ch < left.channelCount; ++ch) {
            if (left.sampleFormat == PcmSampleFormat::Float32) {
                if (std::memcmp(left.channels[ch], right.channels[ch],
                                static_cast<std::size_t>(left.frames) * sizeof(float)) != 0)
                    return false;
            } else {
                for (std::uint64_t frame = 0; frame < left.frames; ++frame) {
                    const float sample = left.ReadSample(ch, frame);
                    if (std::memcmp(&sample, right.SamplePtr(ch, frame), sizeof(float)) != 0)
                        return false;
                }
            }
        }
        return true;
    }
    if (left.sampleFormat == PcmSampleFormat::Float32) return EqualResidentSamples(right, left);
    for (std::uint32_t ch = 0; ch < left.channelCount; ++ch) {
        if (std::memcmp(left.channels[ch], right.channels[ch],
                        static_cast<std::size_t>(left.frames) * sizeof(std::int16_t)) != 0)
            return false;
    }
    return true;
}

// Bit-exact sample equality across resident planes and Pack ranges, signed
// zero included. Facts, revisions and chunk checksums only reject.
MediaContentMatch MatchMediaContent(const PCMView& leftResident, const PackMediaRange* leftRange,
                          const PCMView& rightResident, const PackMediaRange* rightRange) {
    // When both sides carry a range, either may be streamed later, so compare
    // the ranges themselves; resident samples must not vouch for a range whose
    // file changed in place.
    if ((leftRange && leftRange->vorbis) || (rightRange && rightRange->vorbis)) {
        const auto size = [](const PackMediaRange* range, const PCMView& view) -> std::uint64_t {
            if (range && range->vorbis) return range->vorbis->prefixBytes + range->vorbis->Media().packetBytes;
            return view.encoded ? view.encoded->ContentBytes().size() : 0;
        };
        const auto bytes = size(leftRange, leftResident);
        if (!bytes || bytes != size(rightRange, rightResident)) return MediaContentMatch::Different;
        const auto copy = [](const PackMediaRange* range, const PCMView& view, std::uint64_t at,
                             std::span<std::uint8_t> destination) {
            if (range && range->vorbis) return ReadStreamBytes(*range->source, range->blobOffset + at,
                destination.data(), destination.size(), {}) == StreamReadStatus::Ok;
            std::memcpy(destination.data(), view.encoded->ContentBytes().data() + at, destination.size());
            return true;
        };
        std::array<std::uint8_t, 8192> left{}, right{};
        std::uint64_t hash = kFnv1a64OffsetBasis;
        for (std::uint64_t at = 0; at < bytes;) {
            const auto n = static_cast<std::size_t>(std::min<std::uint64_t>(bytes - at, left.size()));
            if (!copy(leftRange, leftResident, at, std::span(left).first(n))) return MediaContentMatch::LeftFailed;
            if (!copy(rightRange, rightResident, at, std::span(right).first(n))) return MediaContentMatch::RightFailed;
            if (std::memcmp(left.data(), right.data(), n)) return MediaContentMatch::Different;
            hash = Fnv1a64(left.data(), n, hash);
            at += n;
        }
        if (leftRange && leftRange->vorbis && hash != leftRange->contentRevision) return MediaContentMatch::LeftFailed;
        if (rightRange && rightRange->vorbis && hash != rightRange->contentRevision) return MediaContentMatch::RightFailed;
        return MediaContentMatch::Equal;
    }
    const bool bothRanges = leftRange != nullptr && rightRange != nullptr;
    const PCMView leftView = bothRanges ? PCMView{} : leftResident;
    const PCMView rightView = bothRanges ? PCMView{} : rightResident;
    if (leftView.Valid() && rightView.Valid())
        return EqualResidentSamples(leftView, rightView) ? MediaContentMatch::Equal : MediaContentMatch::Different;
    if (leftView.encoded != nullptr || rightView.encoded != nullptr)
        return MediaContentMatch::Different;
    if (!leftView.Valid() && leftRange == nullptr) return MediaContentMatch::Different;
    if (!rightView.Valid() && rightRange == nullptr) return MediaContentMatch::Different;
    const PCMView* view = leftView.Valid() ? &leftView : rightView.Valid() ? &rightView : nullptr;
    const PackMediaRange& range = leftView.Valid() ? *rightRange : *leftRange;
    const PackMediaRange* other = view == nullptr ? (&range == leftRange ? rightRange : leftRange) : nullptr;
    if (view != nullptr) {
        if (view->sampleRate != range.sampleRate || view->channelCount != range.channelCount ||
            view->frames != range.frameCount || view->loop.startFrame != range.loop.startFrame ||
            view->loop.endFrame != range.loop.endFrame ||
            (view->contentRevision != 0 && view->contentRevision != range.contentRevision))
            return MediaContentMatch::Different;
    } else {
        if (other->sampleRate != range.sampleRate || other->channelCount != range.channelCount ||
            other->frameCount != range.frameCount || other->loop.startFrame != range.loop.startFrame ||
            other->loop.endFrame != range.loop.endFrame ||
            other->contentRevision != range.contentRevision || other->chunkFrames != range.chunkFrames)
            return MediaContentMatch::Different;
        if (other->source == range.source && other->blobOffset == range.blobOffset)
            return MediaContentMatch::Equal;
        if (other->chunkChecksums != range.chunkChecksums) return MediaContentMatch::Different;
    }
    // Only a range-only side is read. When both are, `range` is the left one.
    const auto rangeFailed = leftView.Valid() ? MediaContentMatch::RightFailed : MediaContentMatch::LeftFailed;
    std::vector<float> staging;
    std::vector<float> otherStaging;
    for (std::uint32_t chunk = 0; chunk < range.chunkChecksums.size(); ++chunk) {
        if (!ReadVerifiedPackMediaChunk(range, chunk, staging)) return rangeFailed;
        if (other != nullptr) {
            if (!ReadVerifiedPackMediaChunk(*other, chunk, otherStaging)) return MediaContentMatch::RightFailed;
            if (std::memcmp(staging.data(), otherStaging.data(), staging.size() * sizeof(float)) != 0)
                return MediaContentMatch::Different;
            continue;
        }
        const std::uint64_t first = static_cast<std::uint64_t>(chunk) * range.chunkFrames;
        const auto valid = std::min<std::uint64_t>(range.chunkFrames, range.frameCount - first);
        for (std::uint32_t ch = 0; ch < range.channelCount; ++ch) {
            const float* samples = staging.data() + static_cast<std::size_t>(ch) * range.chunkFrames;
            for (std::uint64_t frame = 0; frame < valid; ++frame) {
                const float sample = view->ReadSample(ch, first + frame);
                if (std::memcmp(&sample, samples + frame, sizeof(float)) != 0)
                    return MediaContentMatch::Different;
            }
        }
    }
    return MediaContentMatch::Equal;
}

} // namespace harken
