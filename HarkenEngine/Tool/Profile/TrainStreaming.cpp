#include "Common/ObjectIdTestSupport.h"
#include "Common/StreamBuilder.h"
#include "Common/TestUtil.h"
#include "Common/VorbisFixture.h"
#include "harken/media/PackMediaRange.h"
#include "harken/media/PackFormatV2.h"
#include <cmath>

namespace {
void Render(harken::Engine& engine, unsigned block, double& energy) {
    engine.streams.SyncServe();
    if (block % 3 == 0) ASSERT_EQ(VN_OK, Vn_Update());
    const auto before = engine.mixer.BlocksRendered();
    engine.nullBackend.Pump(1);
    ASSERT_EQ(before + 1, engine.mixer.BlocksRendered());
    for (unsigned n = 0; n < 512; ++n) {
        const float sample = engine.nullBackend.LastBlock()[n];
        energy += sample * sample;
    }
}
}

TEST(RuntimeProfile, VorbisPlayback) {
    for (unsigned channels : {1u, 2u}) {
        const auto fixture = harken::test::MakeVorbisFixture(channels, false, 0, 0, 4096, true);
        for (unsigned count : {1u, 4u, 16u}) {
            harkentest::EngineSession session(harkentest::MakeNullConfig(32, 256, 48000));
            ASSERT_EQ(VN_OK, session.InitResult());
            auto& engine = *session.Engine();
            const std::string path = HARKEN_TEMP_DIR "/training-vorbis.bin";
            harkentest::WriteFileBytes(path, fixture.media);
            auto range = std::make_shared<harken::PackMediaRange>();
            range->source = harken::OpenStreamByteSource(path.c_str());
            range->sampleRate = 48000;
            range->channelCount = channels;
            range->frameCount = fixture.reference.size() / channels;
            harken::PCMRegistry::PreparedPackSamples samples;
            ASSERT_EQ(VN_OK, engine.registry.PrepareStreamVorbis(harkentest::ObjectId(7103),
                range, fixture.media.size(), harken::Fnv1a64(fixture.media.data(), fixture.media.size()),
                SIZE_MAX, &samples));
            harken::StreamManager::StreamFacts facts{};
            ASSERT_EQ(VN_OK, engine.streams.ResolvePackSource(range, &facts));
            for (unsigned i = 0; i < count; ++i) {
                harken::StreamManager::ReplacementRequest request{};
                request.fileIndex = facts.fileIndex;
                request.sourceGeneration = facts.sourceGeneration;
                request.contentRevision = facts.contentRevision;
                request.targetFrame = i * 71;
                request.loopEndFrame = facts.frameCount;
                request.loopCount = 0;
                request.prebufferTargetFrames = 1024;
                harken::StreamManager::PreparedToken token;
                ASSERT_EQ(VN_OK, engine.streams.BeginReplacement(request, &token));
                harken::StreamManager::PreparedStream owned;
                ASSERT_EQ(VN_OK, engine.streams.TransferReplacement(token, &owned));
                VnVoiceHandle handle{};
                ASSERT_EQ(VN_OK, engine.voices.PlayStream(owned.ring, facts.channelCount,
                    facts.sampleRate, request.prebufferTargetFrames, -24.0f, i % 4 ? 1.0 : 1.125,
                    0, false, 0, 0, 0, harken::ResolvePanGains(engine.config.mixChannelLayout, 0.0f),
                    request.targetFrame, facts.frameCount, 0, facts.frameCount, 0,
                    harken::ResampleProfile::LegacyCompatibility, &handle));
                ASSERT_TRUE(engine.voices.BindStreamRingToken(handle, owned.ring, owned.ringToken));
                engine.voices.ApplyPlay(handle, handle, request.targetFrame, engine.mixer.BlocksRendered());
            }
            double energy = 0.0;
            for (unsigned block = 0; block < 192; ++block) Render(engine, block, energy);
            EXPECT_EQ(count, engine.voices.ActiveCount());
            EXPECT_TRUE(std::isfinite(energy));
            EXPECT_GT(energy, 0.0);
        }
    }
}
TEST(RuntimeProfile, PcmStreaming) {
    constexpr unsigned frames = 65536;
    auto config = harkentest::MakeNullConfig(32, 256, 48000);
    harkentest::EngineSession session(config);
    ASSERT_EQ(VN_OK, session.InitResult());
    auto& engine = *session.Engine();
    harkentest::StreamSpec spec{};
    spec.soundId = harkentest::ObjectId(7102);
    spec.sampleRate = 48000;
    spec.channelCount = 2;
    spec.chunkFrames = 256;
    const std::string path = HARKEN_TEMP_DIR "/train.stream";
    std::vector<float> samples(frames * 2);
    for (unsigned i = 0; i < frames; ++i) {
        samples[i] = std::sin(i * 0.08f) * 0.025f;
        samples[frames + i] = std::sin(i * 0.06f) * 0.025f;
    }
    harkentest::WriteFileBytes(path, harkentest::BuildStreamBytes(spec, samples));
    ASSERT_EQ(VN_OK, Vn_RegisterStreamFile(spec.soundId, path.c_str()));
    double energy = 0.0;
    for (unsigned block = 0; block < 192; ++block) {
        if (block < 96 && block % 6 == 0) {
            const auto play = (block % 12 == 0)
                ? harkentest::MakePlayDesc3D(spec.soundId, 1.0f, 0.0f, 1.0f)
                : harkentest::MakePlayDesc(spec.soundId);
            VnVoiceHandle handle{};
            ASSERT_EQ(VN_OK, harkentest::PlayRaw(&play, &handle));
        }
        Render(engine, block, energy);
    }
    EXPECT_EQ(16u, engine.voices.ActiveCount());
    EXPECT_TRUE(std::isfinite(energy));
    EXPECT_GT(energy, 0.0);
}
