#include <gtest/gtest.h>
#include "Common/VorbisFixture.h"
#include "Common/PackFoundationFixture.h"
#include "Common/StreamBuilder.h"
#include "harken/core/EngineConfig.h"
#include "harken/core/Utf8Path.h"
#include "harken/core/detail/PackDecodeBudget.h"
#include "harken/media/ExternalMediaRoot.h"
#include "harken/media/PackFormat.h"
#include "harken/media/PackFormatV2.h"
#include "harken/media/PackMediaRange.h"
#include "harken/media/RuntimeMedia.h"
#include "harken/media/RuntimeMediaPlayback.h"
#include "harken/media/StreamManager.h"
#include "harken/media/VorbisDecoder.h"
#include <algorithm>
#include <bit>
#include <chrono>
#include <cstring>
#include <fstream>
#include <limits>
#include <thread>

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

TEST(RuntimeMedia, EmbeddedStereoReadsOnlyDirectoryAtOpenAndChecksBothPaddedPlanes) {
    constexpr unsigned frames = HK_RUNTIME_MEDIA_PCM_CHUNK_FRAMES + 3;
    RuntimeMediaInfo info{48000, 2, HK_PACK_SAMPLE_FORMAT_F32_PLANAR, frames, 12, frames};
    std::vector<std::uint8_t> planar(2 * frames * sizeof(float));
    for (unsigned i = 0; i < 2 * frames; ++i)
        StoreLE32(planar.data() + 4 * i, std::bit_cast<std::uint32_t>(float(i)));
    std::vector<std::uint8_t> image;
    ASSERT_EQ(VN_OK, BuildRuntimeMedia(info, planar, image));
    auto file = std::make_shared<ObservedSource>();
    constexpr unsigned base = 57;
    file->bytes.resize(base, 255);
    file->bytes.insert(file->bytes.end(), image.begin(), image.end());
    file->bytes.resize(file->bytes.size() + 15, 17);
    const auto payloadStart = LoadLE64(image.data() + offsetof(HkRuntimeMediaHeader, payloadOffset));
    RuntimeMedia media;
    ASSERT_EQ(VN_OK, OpenRuntimeMedia(file, base, image.size(), SIZE_MAX, media));
    EXPECT_EQ(base + payloadStart, file->furthest);
    std::vector<float> output(2 * HK_RUNTIME_MEDIA_PCM_CHUNK_FRAMES);
    ASSERT_EQ(VN_OK, ReadRuntimeMediaPcmChunk(media, 1, output));
    for (unsigned ch = 0; ch < 2; ++ch)
        for (unsigned i = 0; i < HK_RUNTIME_MEDIA_PCM_CHUNK_FRAMES; ++i)
            ASSERT_EQ(i < 3 ? float(ch * frames + HK_RUNTIME_MEDIA_PCM_CHUNK_FRAMES + i) : 0.0f, output[ch * HK_RUNTIME_MEDIA_PCM_CHUNK_FRAMES + i]);
    std::atomic<bool> cancelled{true};
    EXPECT_NE(VN_OK, ReadRuntimeMediaPcmChunk(media, 0, output, {&cancelled}));
    std::uint8_t across[2];
    ASSERT_EQ(StreamReadStatus::Ok, media.payload->ReadAt(HK_RUNTIME_MEDIA_CHECK_BLOCK_BYTES - 1, across, 2, {}).status);
    file->bytes[base + payloadStart + HK_RUNTIME_MEDIA_CHECK_BLOCK_BYTES + 200] ^= 1;
    auto bad = media.payload->ReadAt(HK_RUNTIME_MEDIA_CHECK_BLOCK_BYTES - 1, across, 2, {});
    EXPECT_EQ(StreamReadStatus::IoError, bad.status);
    EXPECT_EQ(0u, bad.bytes);
    EXPECT_NE(VN_OK, ReadRuntimeMediaPcmChunk(media, 0, output));
    const auto old = media.payload;
    file->bytes[base + sizeof(HkRuntimeMediaHeader)] ^= 1;
    EXPECT_NE(VN_OK, OpenRuntimeMedia(file, base, image.size(), SIZE_MAX, media));
    EXPECT_EQ(old, media.payload);
    info.loopEndFrame = frames + 1;
    EXPECT_NE(VN_OK, BuildRuntimeMedia(info, planar, image));
    info.frameCount = UINT64_MAX;
    EXPECT_NE(VN_OK, BuildRuntimeMedia(info, planar, image));
}

TEST(RuntimeMedia, InspectionListsEachExternalIdAndLanguageWithoutOpeningFiles) {
    using namespace harkentest::packfoundation;
    std::uint64_t bodyBytes = 0;
    auto partition = PartitionPayload(kResidentPackStableId, 1, 0, 0, &bodyBytes, 64);
    ImageBuilder image(HK_PACK_KIND_CANONICAL_CONTENT);
    image.AddEntry(HK_PACK_ENTRY_KIND_PACK_REQUIREMENT_BLOCK, kResidentPackStableId,
        RequirementPayload(kResidentPackStableId, 1, 1, 0, bodyBytes));
    image.AddEntry(HK_PACK_ENTRY_KIND_CANONICAL_DEFINITION_PARTITION, kResidentPackStableId, std::move(partition));
    const VnObjectId media{73, 99};
    unsigned sound = 0;
    for (std::string_view language : {"en", "", "en", "fr"}) {
        std::vector<std::uint8_t> ref(sizeof(HkPackSoundMediaReference) + language.size());
        StoreObjectId(ref.data(), media);
        StoreLE32(ref.data() + offsetof(HkPackSoundMediaReference, location), HK_PACK_MEDIA_LOCATION_EXTERNAL);
        StoreLE32(ref.data() + offsetof(HkPackSoundMediaReference, languageBytes), static_cast<std::uint32_t>(language.size()));
        std::memcpy(ref.data() + sizeof(HkPackSoundMediaReference), language.data(), language.size());
        image.AddEntry(HK_PACK_ENTRY_KIND_SOUND_MEDIA_REFERENCE, VnObjectId{77, ++sound}, std::move(ref));
    }
    const auto bytes = image.Build();
    VnPackExternalMediaInspectDescV1 desc{sizeof(desc)};
    desc.pack = {sizeof(desc.pack), 0, bytes.data(), bytes.size()};
    desc.maxMetadataBytes = 1;
    VnPackExternalMediaInspectReportV1 report{sizeof(report)};
    EXPECT_EQ(VN_PACK_RESIDENT_CAPACITY, Vn_InspectPackExternalMediaV1(&desc, &report));
    desc.maxMetadataBytes = 1 << 20;
    ASSERT_EQ(VN_OK, Vn_InspectPackExternalMediaV1(&desc, &report));
    ASSERT_EQ(3u, report.rowCount);
    ASSERT_EQ(7u, report.languageBytes);
    std::array<VnPackExternalMediaRowV1, 3> rows{};
    std::array<char, 7> languages{};
    desc.rows = rows.data(); desc.rowCapacity = 3;
    desc.languages = languages.data(); desc.languageCapacity = 6;
    EXPECT_EQ(VN_PACK_RESIDENT_CAPACITY, Vn_InspectPackExternalMediaV1(&desc, &report));
    EXPECT_EQ(VnObjectId{}, rows[0].mediaId);
    desc.languageCapacity = 7;
    ASSERT_EQ(VN_OK, Vn_InspectPackExternalMediaV1(&desc, &report));
    const std::string_view expected[] = {"", "en", "fr"};
    for (unsigned i = 0; i < 3; ++i) {
        EXPECT_EQ(media, rows[i].mediaId);
        EXPECT_EQ(expected[i].size(), rows[i].languageBytes);
        EXPECT_EQ(expected[i], languages.data() + rows[i].languageOffset);
    }
}

TEST(RuntimeMedia, VorbisPreparesFromIndexAndChecksSeekLoopAndTrimOnRead) {
    constexpr unsigned channels = 6;
    const auto fixture = test::MakeVorbisFixture(channels, false, 8001, 10037,
        HK_PACK_VORBIS_SEEK_GRAIN, true, 31);
    const auto* header = fixture.media.data();
    RuntimeMediaInfo info{LoadLE32(header + offsetof(HkPackVorbisHeader, sampleRate)), channels,
        HK_PACK_SAMPLE_FORMAT_VORBIS_RESIDENT, LoadLE64(header + offsetof(HkPackVorbisHeader, frameCount)), 8001, 10037};
    auto file = std::make_shared<ObservedSource>();
    ASSERT_EQ(VN_OK, BuildRuntimeMedia(info, fixture.media, file->bytes));
    const auto payload = LoadLE64(file->bytes.data() + offsetof(HkRuntimeMediaHeader, payloadOffset));
    RuntimeMedia runtimeMedia;
    ASSERT_EQ(VN_OK, OpenRuntimeMedia(file, 0, file->ByteCount(), SIZE_MAX, runtimeMedia));
    EXPECT_EQ(payload, file->furthest);
    VorbisCodec codec(1);
    VorbisPrepareResult result{};
    const auto stream = VorbisStreamMedia::PrepareRuntimeMedia(codec, runtimeMedia, SIZE_MAX, result);
    ASSERT_NE(nullptr, stream);
    EXPECT_LT(file->furthest, file->ByteCount());
    const auto& media = stream->Media();
    ASSERT_GT(media.seek.size(), 1u);
    for (std::size_t i = 0; i < media.seek.size(); ++i) {
        const auto begin = i ? media.seek[i].PacketOffset() : 0;
        const auto end = i + 1 == media.seek.size() ? media.packetBytes : media.seek[i + 1].PacketOffset();
        const auto segmentBytes = static_cast<std::size_t>(end - begin);
        const std::size_t lookahead = i + 1 == media.seek.size() ? 0 : 5;
        std::vector<std::uint8_t> bytes(segmentBytes + lookahead);
        ASSERT_EQ(StreamReadStatus::Ok, runtimeMedia.payload->ReadAt(stream->prefixBytes + begin, bytes.data(), bytes.size(), {}).status);
        for (std::size_t available = 0; available < lookahead; ++available)
            EXPECT_FALSE(stream->ValidateRuntimeMediaSegment(static_cast<std::uint32_t>(i), bytes.data(), segmentBytes + available));
        EXPECT_TRUE(stream->ValidateRuntimeMediaSegment(static_cast<std::uint32_t>(i), bytes.data(), bytes.size())) << i;
        std::fill_n(bytes.begin(), 4, 255);
        EXPECT_FALSE(stream->ValidateRuntimeMediaSegment(static_cast<std::uint32_t>(i), bytes.data(), bytes.size()));
    }
    file->bytes.back() ^= 1;
    std::uint8_t last = 0;
    EXPECT_EQ(StreamReadStatus::IoError, runtimeMedia.payload->ReadAt(runtimeMedia.payload->ByteCount() - 1, &last, 1, {}).status);
}

constexpr VnObjectId kExternalMediaId = VN_OBJECT_ID(0xaaa, 0x1234);
constexpr VnObjectId kExternalSoundId = VN_OBJECT_ID(0xbbb, 0x1234);

class ExternalRuntimeMedia : public ::testing::Test {
protected:
    std::filesystem::path dir, path;
    std::shared_ptr<ExternalMediaRoot> root;
    void SetUp() override {
        dir = std::filesystem::path(HARKEN_TEMP_DIR) /
            ("runtime-media-lifecycle-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
        std::filesystem::create_directories(dir / "English");
        path = dir / "English" / (ObjectIdString(kExternalMediaId) + ".smf");
        ASSERT_EQ(VN_OK, ExternalMediaRoot::Create(Utf8PathString(dir).c_str(), root));
    }
    void TearDown() override {
        std::error_code ec;
        std::filesystem::remove_all(dir, ec);
    }
    void Write(float left) {
        RuntimeMediaInfo info{48000, 2, HK_PACK_SAMPLE_FORMAT_F32_PLANAR, 4097, 0, 0};
        std::vector<float> audio(info.frameCount * 2, -left);
        std::fill_n(audio.begin(), info.frameCount, left);
        audio[4096] = left / 2;
        std::vector<std::uint8_t> bytes;
        ASSERT_EQ(VN_OK, BuildRuntimeMedia(info,
            {reinterpret_cast<const std::uint8_t*>(audio.data()), audio.size() * sizeof(float)}, bytes));
        harkentest::WriteFileBytes(Utf8PathString(path), bytes);
    }
};

TEST_F(ExternalRuntimeMedia, StreamingOpensOnFirstUseSharesTheReaderAndDropsItWhenBothSlotsRetire) {
    EngineConfig config{};
    config.maxStreams = 2;
    config.streamRingFrames = 256;
    StreamManager streams(config);
    std::shared_ptr<const PackMediaRange> locator, secondLocator, first, second;
    EXPECT_EQ(VN_CONTENT_NOT_LOADED, root->Locate(kExternalMediaId, "English", locator));
    EXPECT_EQ(VN_BAD_PACK, root->Locate(kExternalMediaId, "../English", locator));
    path.replace_extension(".audio");
    std::ofstream(path, std::ios::binary) << "invalid";
    ASSERT_EQ(VN_OK, root->Locate(kExternalMediaId, "English", locator));
    const auto bare = path.parent_path() / path.stem();
    std::ofstream(bare, std::ios::binary) << "duplicate";
    std::shared_ptr<const StreamByteSource> opened;
    EXPECT_EQ(VN_BAD_PACK, root->Locate(kExternalMediaId, "English", secondLocator));
    EXPECT_EQ(VN_BAD_PACK, root->Open(kExternalMediaId, "English", opened));
    ASSERT_TRUE(std::filesystem::remove(path));
    path = bare;
    ASSERT_EQ(VN_OK, root->Locate(kExternalMediaId, "English", secondLocator));
    StreamManager::StreamFacts a{}, b{};
    EXPECT_NE(VN_OK, streams.ResolvePackSource(locator, &a, &first));
    ASSERT_NO_FATAL_FAILURE(Write(0.25f));
    const auto sidecar = path.parent_path() / (ObjectIdString(kExternalMediaId) + ".meta");
    ASSERT_TRUE(std::filesystem::copy_file(path, sidecar));
    ExternalMediaRoot::DirectoryIndex activation;
    EXPECT_EQ(VN_BAD_PACK, root->Locate(kExternalMediaId, "English", secondLocator, &activation));
    EXPECT_EQ(VN_BAD_PACK, root->Open(kExternalMediaId, "English", opened));
    std::ofstream(sidecar) << "Unity metadata";
    ASSERT_EQ(VN_OK, root->Locate(kExternalMediaId, "English", secondLocator, &activation));
    ASSERT_EQ(VN_OK, streams.ResolvePackSource(locator, &a, &first));
    ASSERT_EQ(VN_OK, streams.ResolvePackSource(secondLocator, &b, &second));
    ASSERT_EQ(first, second);
    ASSERT_EQ(a.fileIndex, b.fileIndex);
    ASSERT_EQ(2u, a.channelCount);
    std::weak_ptr<const StreamByteSource> live = first->source;
    std::uint64_t tokens[2]{};
    for (unsigned i = 0; i != 2; ++i) {
        ASSERT_TRUE(streams.PrepareSlotWorkingSet(i, 2));
        ASSERT_EQ(VN_OK, streams.ActivateSlot(i, a.fileIndex, 0, 0, a.frameCount, 0, &tokens[i]));
        auto* ring = streams.RingOf(i);
        streams.SyncServe();
        ASSERT_GT(ring->ReadAvailable(), 0u);
        EXPECT_FLOAT_EQ(0.25f, ring->planes[0][0]);
        EXPECT_FLOAT_EQ(-0.25f, ring->planes[1][0]);
    }
    first.reset();
    second.reset();
    streams.RingOf(0)->Retire();
    streams.SyncServe();
    EXPECT_FALSE(live.expired());
    streams.RingOf(1)->Retire();
    ASSERT_NO_FATAL_FAILURE(Write(0.5f));
    ASSERT_EQ(VN_OK, streams.ResolvePackSource(locator, &b, &second));
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(3);
    while (!live.expired() && std::chrono::steady_clock::now() < deadline) {
        streams.SyncServe();
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    ASSERT_TRUE(live.expired());
    EXPECT_NE(a.sourceGeneration, b.sourceGeneration);
    EXPECT_NE(a.contentRevision, b.contentRevision);
    std::vector<float> chunk(second->chunkFrames * second->channelCount);
    ASSERT_EQ(VN_OK, ReadRuntimeMediaPcmChunk(*second->runtimeMedia, 0, chunk));
    EXPECT_FLOAT_EQ(0.5f, chunk.front());
}

#ifdef _WIN32
TEST_F(ExternalRuntimeMedia, RootCanBeInstalledAfterRegistrationWithItsOnDiskCasing) {
    const auto requested = dir / "late_media";
    const auto installed = dir / "Late_Media";
    ASSERT_EQ(VN_OK, ExternalMediaRoot::Create(Utf8PathString(requested).c_str(), root));
    std::filesystem::create_directories(installed / "English");
    path = installed / "English" / path.filename();
    ASSERT_NO_FATAL_FAILURE(Write(0.25f));

    std::error_code error;
    const auto sameDirectory = std::filesystem::equivalent(requested, installed, error);
    std::shared_ptr<const PackMediaRange> locator;
    std::shared_ptr<const StreamByteSource> source;
    const auto expected = sameDirectory ? VN_OK : VN_CONTENT_NOT_LOADED;
    EXPECT_EQ(expected, root->Locate(kExternalMediaId, "English", locator));
    EXPECT_EQ(expected, root->Open(kExternalMediaId, "English", source));
}
#endif

TEST_F(ExternalRuntimeMedia, ResidentSnapshotPreservesBothChannelsAndTailAfterFileRemoval) {
    path.replace_extension(".meta");
    ASSERT_NO_FATAL_FAILURE(Write(0.75f));
    std::shared_ptr<const StreamByteSource> opened;
    ASSERT_EQ(VN_OK, root->Open(kExternalMediaId, "English", opened));
    RuntimeMedia media;
    ASSERT_EQ(VN_OK, OpenRuntimeMedia(opened, 0, opened->ByteCount(), 1u << 20, media));
    PCMRegistry registry;
    PCMRegistry::PreparedPackSamples prepared;
    for (const auto limit : {1u, 65537u}) {
        detail::PackDecodeCharge small(detail::MakePackDecodeBudget(limit));
        ASSERT_EQ(VN_PACK_RESIDENT_CAPACITY, PrepareRuntimeMediaResident(registry, kExternalSoundId, media, prepared, small));
        EXPECT_FALSE(prepared.IsPrepared());
        EXPECT_EQ(0u, small.Budget()->live);
    }
    detail::PackDecodeCharge staging(detail::MakePackDecodeBudget(1u << 20));
    ASSERT_EQ(VN_OK, PrepareRuntimeMediaResident(registry, kExternalSoundId, media, prepared, staging));
    EXPECT_EQ(media.metadataHash, prepared.View().contentRevision);
    media = {};
    opened.reset();
    ASSERT_TRUE(std::filesystem::remove(path));
    const auto view = prepared.View();
    ASSERT_EQ(4097u, view.frames);
    for (std::uint64_t f = 0; f < view.frames; ++f) {
        ASSERT_FLOAT_EQ(f == 4096 ? 0.375f : 0.75f, view.ReadSample(0, f));
        ASSERT_FLOAT_EQ(-0.75f, view.ReadSample(1, f));
    }
}
}
}
