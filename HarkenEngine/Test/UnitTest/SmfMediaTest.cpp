#include <gtest/gtest.h>
#include "Common/VorbisFixture.h"
#include "harken/media/PackFormat.h"
#include "harken/media/SmfMedia.h"
#include "harken/media/VorbisDecoder.h"
#include <algorithm>
#include <bit>
#include <cstring>
#include <limits>

namespace harken {
namespace {
struct ObservedSource final : StreamByteSource {
    std::vector<std::uint8_t> bytes;
    mutable std::uint64_t furthest = 0;
    std::uint64_t ByteCount() const noexcept override { return bytes.size(); }
    StreamReadResult ReadAt(std::uint64_t at, void* out, std::size_t count, StreamReadCancellation c) const override {
        if (c.IsCancelled()) return {StreamReadStatus::Cancelled, 0};
        if (at > bytes.size() || count > bytes.size() - at) return {};
        std::memcpy(out, bytes.data() + at, count);
        furthest = std::max(furthest, at + count);
        return {StreamReadStatus::Ok, count};
    }
};

TEST(SmfMedia, EmbeddedStereoReadsOnlyDirectoryAtOpenAndChecksBothPaddedPlanes) {
    constexpr unsigned frames = HK_SMF_PCM_CHUNK_FRAMES + 3;
    SmfInfo info{48000, 2, HK_PACK_SAMPLE_FORMAT_F32_PLANAR, frames, 12, frames};
    std::vector<std::uint8_t> planar(2 * frames * sizeof(float));
    for (unsigned i = 0; i < 2 * frames; ++i)
        StoreLE32(planar.data() + 4 * i, std::bit_cast<std::uint32_t>(float(i)));
    std::vector<std::uint8_t> image;
    ASSERT_EQ(VN_OK, BuildSmfMedia(info, planar, image));
    auto file = std::make_shared<ObservedSource>();
    constexpr unsigned base = 57;
    file->bytes.resize(base, 255);
    file->bytes.insert(file->bytes.end(), image.begin(), image.end());
    file->bytes.resize(file->bytes.size() + 15, 17);
    const auto payloadStart = LoadLE64(image.data() + offsetof(HkSmfHeader, payloadOffset));
    SmfMedia media;
    ASSERT_EQ(VN_OK, OpenSmfMedia(file, base, image.size(), SIZE_MAX, media));
    EXPECT_EQ(base + payloadStart, file->furthest);
    std::vector<float> output(2 * HK_SMF_PCM_CHUNK_FRAMES);
    ASSERT_EQ(VN_OK, ReadSmfPcmChunk(media, 1, output));
    for (unsigned ch = 0; ch < 2; ++ch)
        for (unsigned i = 0; i < HK_SMF_PCM_CHUNK_FRAMES; ++i)
            ASSERT_EQ(i < 3 ? float(ch * frames + HK_SMF_PCM_CHUNK_FRAMES + i) : 0.0f, output[ch * HK_SMF_PCM_CHUNK_FRAMES + i]);
    std::atomic<bool> cancelled{true};
    EXPECT_NE(VN_OK, ReadSmfPcmChunk(media, 0, output, {&cancelled}));
    std::uint8_t across[2];
    ASSERT_EQ(StreamReadStatus::Ok, media.payload->ReadAt(HK_SMF_CHECK_BLOCK_BYTES - 1, across, 2, {}).status);
    file->bytes[base + payloadStart + HK_SMF_CHECK_BLOCK_BYTES + 200] ^= 1;
    auto bad = media.payload->ReadAt(HK_SMF_CHECK_BLOCK_BYTES - 1, across, 2, {});
    EXPECT_EQ(StreamReadStatus::IoError, bad.status);
    EXPECT_EQ(0u, bad.bytes);
    EXPECT_NE(VN_OK, ReadSmfPcmChunk(media, 0, output));
    const auto old = media.payload;
    file->bytes[base + sizeof(HkSmfHeader)] ^= 1;
    EXPECT_NE(VN_OK, OpenSmfMedia(file, base, image.size(), SIZE_MAX, media));
    EXPECT_EQ(old, media.payload);
    info.loopEndFrame = frames + 1;
    EXPECT_NE(VN_OK, BuildSmfMedia(info, planar, image));
    info.frameCount = UINT64_MAX;
    EXPECT_NE(VN_OK, BuildSmfMedia(info, planar, image));
}

TEST(SmfMedia, VorbisPreparesFromIndexAndChecksSeekLoopAndTrimOnRead) {
    constexpr unsigned channels = 6;
    const auto fixture = test::MakeVorbisFixture(channels, false, 8001, 10037,
        HK_PACK_VORBIS_SEEK_GRAIN, true, 31);
    const auto* header = fixture.media.data();
    SmfInfo info{LoadLE32(header + offsetof(HkPackVorbisHeader, sampleRate)), channels,
        HK_PACK_SAMPLE_FORMAT_VORBIS_RESIDENT, LoadLE64(header + offsetof(HkPackVorbisHeader, frameCount)), 8001, 10037};
    auto file = std::make_shared<ObservedSource>();
    ASSERT_EQ(VN_OK, BuildSmfMedia(info, fixture.media, file->bytes));
    const auto payload = LoadLE64(file->bytes.data() + offsetof(HkSmfHeader, payloadOffset));
    SmfMedia smf;
    ASSERT_EQ(VN_OK, OpenSmfMedia(file, 0, file->ByteCount(), SIZE_MAX, smf));
    EXPECT_EQ(payload, file->furthest);
    VorbisCodec codec(1);
    VorbisPrepareResult result{};
    const auto stream = VorbisStreamMedia::PrepareSmf(codec, smf, SIZE_MAX, result);
    ASSERT_NE(nullptr, stream);
    EXPECT_LT(file->furthest, file->ByteCount());
    const auto& media = stream->Media();
    ASSERT_GT(media.seek.size(), 1u);
    for (std::size_t i = 0; i < media.seek.size(); ++i) {
        const auto begin = i ? media.seek[i].PacketOffset() : 0;
        const auto end = i + 1 == media.seek.size() ? media.packetBytes : media.seek[i + 1].PacketOffset();
        std::vector<std::uint8_t> bytes(end - begin);
        ASSERT_EQ(StreamReadStatus::Ok, smf.payload->ReadAt(stream->prefixBytes + begin, bytes.data(), bytes.size(), {}).status);
        EXPECT_TRUE(stream->ValidateSmfSegment(static_cast<std::uint32_t>(i), bytes.data(), bytes.size(),
            *smf.payload, {})) << i;
        std::fill_n(bytes.begin(), 4, 255);
        EXPECT_FALSE(stream->ValidateSmfSegment(static_cast<std::uint32_t>(i), bytes.data(), bytes.size(), *smf.payload, {}));
    }
    file->bytes.back() ^= 1;
    std::uint8_t last = 0;
    EXPECT_EQ(StreamReadStatus::IoError, smf.payload->ReadAt(smf.payload->ByteCount() - 1, &last, 1, {}).status);
}
}
}
