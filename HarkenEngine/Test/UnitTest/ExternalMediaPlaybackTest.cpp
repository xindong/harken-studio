#include "Common/DirectSoundActionWorld.h"
#include "Common/StreamBuilder.h"
#include "Common/TestUtil.h"
#include "Common/VorbisFixture.h"
#include "harken/media/ExternalMediaFile.h"
#include "harken/media/PackFormatV2.h"

namespace {
constexpr auto kSound = VN_OBJECT_ID(1, 236);
const std::string kPath = HARKEN_TEMP_DIR "/external_media_matrix.vcm";

std::vector<std::uint8_t> FileImage(harken::PackTocEntry media, const std::vector<std::uint8_t>& payload) {
    const auto offset = harken::kExternalMediaHeaderBytes;
    std::vector<std::uint8_t> bytes(offset);
    std::memcpy(bytes.data(), harken::kExternalMediaMagic, 8);
    media.soundId = kSound;
    media.blobOffset = offset;
    media.blobBytes = payload.size();
    media.blobChecksum = harken::Fnv1a64(payload.data(), payload.size());
    harken::SerializePackRow<HkPackMedia>(media, bytes.data() + 8);
    harken::StoreLE64(bytes.data() + 88, harken::Fnv1a64(bytes.data(), 88));
    bytes.insert(bytes.end(), payload.begin(), payload.end());
    return bytes;
}

void Render(const harken::PackTocEntry& media, std::uint32_t mode, harkentest::Capture& output) {
    auto cfg = harkentest::MakeNullConfig(0, 256, media.sampleRate);
    cfg.prebufferMs = 1;
    harkentest::EngineSession session(cfg);
    ASSERT_EQ(session.InitResult(), VN_OK);
    ASSERT_EQ(Vn_RegisterMediaFile(kSound, kPath.c_str(), mode), VN_OK);
    if (mode == VN_MEDIA_LOAD_RESIDENT)
        ASSERT_TRUE(std::filesystem::remove(kPath));
    auto& engine = *session.Engine();
    const bool streamed = mode == VN_MEDIA_LOAD_STREAM;
    std::uint64_t revision;
    if (streamed) {
        harken::StreamManager::StreamFacts facts{};
        ASSERT_TRUE(engine.streams.FindFile(kSound, &facts));
        revision = facts.contentRevision;
    } else {
        revision = engine.registry.Lookup(kSound).contentRevision;
    }
    constexpr auto action = VN_OBJECT_ID(1, 237);
    harken::PlayablePropertyPayloadViewV1 properties{};
    properties.presentMask = harken::kResolvedSectionGroupPropertyMaskV1 | UINT64_C(0x10);
    properties.values[3].bits = 1;
    properties.values[4].bits = streamed ? 1u : 0u;
    properties.values[6].objectId = VN_BUS_MASTER;
    properties.values[11].bits = std::bit_cast<std::uint32_t>(1.0f);
    properties.values[16].bits = std::bit_cast<std::uint32_t>(1.0f);
    harkentest::DirectSoundActionWorld image(revision, kSound, action,
        harkentest::MakeVariableDefinition(VN_OBJECT_ID(1, 238), harken::VariableKindV1::Smooth,
            0.0f, 1.0f, 0.0f), properties);
    ASSERT_EQ(harken::WorldInstallStatus::Ok, harken::InstallContainerWorldV1(engine, image.world).status);
    VnPostActionDesc post{};
    post.structSize = sizeof(post);
    post.actionId = action;
    VnActionFiringHandle firing{};
    ASSERT_EQ(Vn_PostAction(&post, &firing), VN_OK);
    for (std::size_t i = 0; i < media.frameCount / 256 + 24; ++i) {
        ASSERT_EQ(Vn_Update(), VN_OK);
        engine.streams.SyncServe();
        harkentest::PumpAndCapture(&engine, 1, output);
    }
    ASSERT_EQ(Vn_ReleaseActionFiring(firing), VN_OK);
    ASSERT_EQ(Vn_PostAction(&post, &firing), VN_OK);
    auto pump = [&] {
        EXPECT_EQ(Vn_Update(), VN_OK);
        engine.streams.SyncServe();
        engine.nullBackend.Pump(1);
    };
    for (unsigned block = 0; block < 8; ++block) pump();
    EXPECT_EQ(Vn_UnregisterMediaFile(kSound, mode), VN_IN_USE);
    VnActionSeekDescV1 seek{};
    seek.structSize = sizeof(seek);
    seek.firing = firing;
    seek.mode = VN_ACTION_SEEK_ABSOLUTE;
    seek.positionMs = 125.0;
    VnActionSeekTicket ticket{};
    ASSERT_EQ(Vn_SeekActionFiring(&seek, &ticket), VN_OK);
    VnActionSeekInfoV1 info{sizeof(info)};
    for (unsigned block = 0; block < 32; ++block) {
        pump();
        ASSERT_EQ(Vn_QueryActionSeek(ticket, &info), VN_OK);
        if (info.state == VN_ACTION_SEEK_APPLIED) break;
    }
    ASSERT_EQ(info.state, VN_ACTION_SEEK_APPLIED);
    EXPECT_EQ(info.minimumAppliedSourceFrame, media.sampleRate / 8);
    ASSERT_EQ(Vn_ReleaseActionSeek(ticket), VN_OK);
    ASSERT_EQ(Vn_StopActionFiring(firing, 0), VN_OK);
    for (unsigned block = 0; block < 8; ++block) pump();
    ASSERT_EQ(Vn_ReleaseActionFiring(firing), VN_OK);
    ASSERT_EQ(Vn_UnregisterMediaFile(kSound, mode), VN_OK);
}

void CheckSignal(const std::vector<float>& samples, const std::vector<float>& reference,
                 unsigned channel, unsigned channels) {
    const auto frames = reference.size() / channels;
    const auto peak = std::find_if(samples.begin(), samples.end(),
        [](float sample) { return std::abs(sample) > 0.01f; });
    ASSERT_NE(peak, samples.end());
    std::size_t refPeak = 0;
    while (refPeak < frames && std::abs(reference[refPeak * channels + channel]) <= 0.01f) ++refPeak;
    ASSERT_LT(refPeak, frames);
    const auto peakIndex = static_cast<std::size_t>(peak - samples.begin());
    ASSERT_GE(peakIndex, refPeak);
    const auto start = peakIndex - refPeak;
    ASSERT_GE(samples.size() - start, frames);
    for (std::size_t f = 0; f < frames; ++f)
        ASSERT_NEAR(samples[start + f], reference[f * channels + channel], 0.0001f) << f;
}

TEST(ExternalMediaPlayback, SameFilePlaysFromMemoryOrDiskForBothCodecs) {
    auto fixture = harken::test::MakeVorbisFixture(2, false, 0, 0, HK_PACK_VORBIS_SEEK_GRAIN, true);
    for (bool encoded : {false, true}) {
        SCOPED_TRACE(encoded ? "Vorbis" : "PCM");
        harken::PackTocEntry media{};
        media.sampleRate = harken::LoadLE32(fixture.media.data() + offsetof(HkPackVorbisHeader, sampleRate));
        media.channelCount = 2;
        media.frameCount = fixture.reference.size() / media.channelCount;
        media.sampleFormat = encoded ? HK_PACK_SAMPLE_FORMAT_VORBIS_RESIDENT : HK_PACK_SAMPLE_FORMAT_F32_PLANAR;
        std::vector<std::uint8_t> payload;
        if (encoded) {
            payload = fixture.media;
        } else {
            for (unsigned ch = 0; ch < media.channelCount; ++ch)
                for (std::size_t f = 0; f < media.frameCount; ++f) {
                    const auto bits = std::bit_cast<std::array<std::uint8_t, 4>>(fixture.reference[f * 2 + ch]);
                    payload.insert(payload.end(), bits.begin(), bits.end());
                }
        }
        const auto bytes = FileImage(media, payload);
        for (const auto mode : {VN_MEDIA_LOAD_STREAM, VN_MEDIA_LOAD_RESIDENT}) {
            SCOPED_TRACE(mode);
            harkentest::WriteFileBytes(kPath, bytes);
            harkentest::Capture output;
            ASSERT_NO_FATAL_FAILURE(Render(media, mode, output));
            ASSERT_NO_FATAL_FAILURE(CheckSignal(output.left, fixture.reference, 0, 2));
            ASSERT_NO_FATAL_FAILURE(CheckSignal(output.right, fixture.reference, 1, 2));
        }
    }
}
} // namespace
