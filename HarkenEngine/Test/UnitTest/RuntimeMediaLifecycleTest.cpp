#include "Common/StreamBuilder.h"
#include "harken/core/EngineConfig.h"
#include "harken/core/Utf8Path.h"
#include "harken/core/detail/PackDecodeBudget.h"
#include "harken/media/PackFormatV2.h"
#include "harken/media/PackMediaRange.h"
#include "harken/media/ExternalMediaRoot.h"
#include "harken/media/RuntimeMediaPlayback.h"
#include "harken/media/StreamManager.h"
#include <gtest/gtest.h>
#include <chrono>
#include <fstream>
#include <thread>

namespace {
constexpr VnObjectId mediaId = VN_OBJECT_ID(0xaaa, 0x1234);
constexpr VnObjectId soundId = VN_OBJECT_ID(0xbbb, 0x1234);

class ExternalRuntimeMedia : public ::testing::Test {
protected:
    std::filesystem::path dir, path;
    std::shared_ptr<harken::ExternalMediaRoot> root;
    void SetUp() override {
        dir = std::filesystem::path(HARKEN_TEMP_DIR) /
            ("runtime-media-lifecycle-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
        std::filesystem::create_directories(dir / "English");
        path = dir / "English" / (harken::ObjectIdString(mediaId) + ".smf");
        ASSERT_EQ(VN_OK, harken::ExternalMediaRoot::Create(harken::Utf8PathString(dir).c_str(), root));
    }
    void TearDown() override {
        std::error_code ec;
        std::filesystem::remove_all(dir, ec);
    }
    void Write(float left) {
        harken::RuntimeMediaInfo info{48000, 2, HK_PACK_SAMPLE_FORMAT_F32_PLANAR, 4097, 0, 0};
        std::vector<float> audio(info.frameCount * 2, -left);
        std::fill_n(audio.begin(), info.frameCount, left);
        audio[4096] = left / 2;
        std::vector<std::uint8_t> bytes;
        ASSERT_EQ(VN_OK, harken::BuildRuntimeMedia(info,
            {reinterpret_cast<const std::uint8_t*>(audio.data()), audio.size() * sizeof(float)}, bytes));
        harkentest::WriteFileBytes(harken::Utf8PathString(path), bytes);
    }
};

TEST_F(ExternalRuntimeMedia, StreamingOpensOnFirstUseSharesTheReaderAndDropsItWhenBothSlotsRetire) {
    harken::EngineConfig config{};
    config.maxStreams = 2;
    config.streamRingFrames = 256;
    harken::StreamManager streams(config);
    std::shared_ptr<const harken::PackMediaRange> locator, secondLocator, first, second;
    EXPECT_EQ(VN_CONTENT_NOT_LOADED, root->Locate(mediaId, "English", locator));
    EXPECT_EQ(VN_BAD_PACK, root->Locate(mediaId, "../English", locator));
    path.replace_extension(".audio");
    std::ofstream(path, std::ios::binary) << "invalid";
    ASSERT_EQ(VN_OK, root->Locate(mediaId, "English", locator));
    const auto bare = path.parent_path() / path.stem();
    std::ofstream(bare, std::ios::binary) << "duplicate";
    std::shared_ptr<const harken::StreamByteSource> opened;
    EXPECT_EQ(VN_BAD_PACK, root->Locate(mediaId, "English", secondLocator));
    EXPECT_EQ(VN_BAD_PACK, root->Open(mediaId, "English", opened));
    ASSERT_TRUE(std::filesystem::remove(path));
    path = bare;
    ASSERT_EQ(VN_OK, root->Locate(mediaId, "English", secondLocator));
    harken::StreamManager::StreamFacts a{}, b{};
    EXPECT_NE(VN_OK, streams.ResolvePackSource(locator, &a, &first));
    ASSERT_NO_FATAL_FAILURE(Write(0.25f));
    const auto sidecar = path.parent_path() / (harken::ObjectIdString(mediaId) + ".meta");
    ASSERT_TRUE(std::filesystem::copy_file(path, sidecar));
    harken::ExternalMediaRoot::DirectoryIndex activation;
    EXPECT_EQ(VN_BAD_PACK, root->Locate(mediaId, "English", secondLocator, &activation));
    EXPECT_EQ(VN_BAD_PACK, root->Open(mediaId, "English", opened));
    std::ofstream(sidecar) << "Unity metadata";
    ASSERT_EQ(VN_OK, root->Locate(mediaId, "English", secondLocator, &activation));
    ASSERT_EQ(VN_OK, streams.ResolvePackSource(locator, &a, &first));
    ASSERT_EQ(VN_OK, streams.ResolvePackSource(secondLocator, &b, &second));
    ASSERT_EQ(first, second);
    ASSERT_EQ(a.fileIndex, b.fileIndex);
    ASSERT_EQ(2u, a.channelCount);
    std::weak_ptr<const harken::StreamByteSource> live = first->source;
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
    ASSERT_EQ(VN_OK, harken::ReadRuntimeMediaPcmChunk(*second->runtimeMedia, 0, chunk));
    EXPECT_FLOAT_EQ(0.5f, chunk.front());
}

#ifdef _WIN32
TEST_F(ExternalRuntimeMedia, RootCanBeInstalledAfterRegistrationWithItsOnDiskCasing) {
    const auto requested = dir / "late_media";
    const auto installed = dir / "Late_Media";
    ASSERT_EQ(VN_OK, harken::ExternalMediaRoot::Create(harken::Utf8PathString(requested).c_str(), root));
    std::filesystem::create_directories(installed / "English");
    path = installed / "English" / path.filename();
    ASSERT_NO_FATAL_FAILURE(Write(0.25f));

    std::error_code error;
    const auto sameDirectory = std::filesystem::equivalent(requested, installed, error);
    std::shared_ptr<const harken::PackMediaRange> locator;
    std::shared_ptr<const harken::StreamByteSource> source;
    const auto expected = sameDirectory ? VN_OK : VN_CONTENT_NOT_LOADED;
    EXPECT_EQ(expected, root->Locate(mediaId, "English", locator));
    EXPECT_EQ(expected, root->Open(mediaId, "English", source));
}
#endif

TEST_F(ExternalRuntimeMedia, ResidentSnapshotPreservesBothChannelsAndTailAfterFileRemoval) {
    path.replace_extension(".meta");
    ASSERT_NO_FATAL_FAILURE(Write(0.75f));
    std::shared_ptr<const harken::StreamByteSource> opened;
    ASSERT_EQ(VN_OK, root->Open(mediaId, "English", opened));
    harken::RuntimeMedia media;
    ASSERT_EQ(VN_OK, harken::OpenRuntimeMedia(opened, 0, opened->ByteCount(), 1u << 20, media));
    harken::PCMRegistry registry;
    harken::PCMRegistry::PreparedPackSamples prepared;
    for (const auto limit : {1u, 65537u}) {
        harken::detail::PackDecodeCharge small(harken::detail::MakePackDecodeBudget(limit));
        ASSERT_EQ(VN_PACK_RESIDENT_CAPACITY, harken::PrepareRuntimeMediaResident(registry, soundId, media, prepared, small));
        EXPECT_FALSE(prepared.IsPrepared());
        EXPECT_EQ(0u, small.Budget()->live);
    }
    harken::detail::PackDecodeCharge staging(harken::detail::MakePackDecodeBudget(1u << 20));
    ASSERT_EQ(VN_OK, harken::PrepareRuntimeMediaResident(registry, soundId, media, prepared, staging));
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
