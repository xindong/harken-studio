#include "Common/ObjectIdTestSupport.h"
#include "Common/PackSoundContent.h"
#include "TrainingPack.h"
#include "Common/TestUtil.h"
#include "Common/VorbisFixture.h"
#include <algorithm>
#include <cmath>
#include <filesystem>
#include <fstream>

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
void Train(const harken::RuntimeMediaInfo& info, std::span<const std::uint8_t> payload,
           unsigned voices, unsigned startInterval) {
    using namespace harkentest::packfoundation;
    const auto project = harkentest::ObjectId(7100);
    const auto action = harkentest::ObjectId(kActionBase);
    const auto sound = harkentest::ObjectId(7101);
    const auto media = harkentest::ObjectId(7102);
    auto packId = [](std::string name) {
        name = "01234567-89ab-cdef-0123-456789abcdef/" + name;
        return harken::Fnv1a64(name.data(), name.size());
    };
    const auto initId = packId("Init");
    const auto contentId = packId("action_" + harken::ObjectIdString(action));
    const auto directory = std::filesystem::path(u8"" HARKEN_TEMP_DIR);
    const auto bus = DefaultRuntimeBusFixture();
    std::uint64_t bodyBytes{};
    auto partition = PartitionPayload(initId, 1, 0, 0, &bodyBytes, 64, project, bus.triple);
    ImageBuilder init(HK_PACK_KIND_INIT);
    init.AddEntry(HK_PACK_ENTRY_KIND_PACK_REQUIREMENT_BLOCK, initId,
        RequirementPayload(initId, 1, 1, 0, bodyBytes, bus.triple));
    init.AddEntry(HK_PACK_ENTRY_KIND_CANONICAL_DEFINITION_PARTITION, initId, std::move(partition));
    init.AddEntry(HK_PACK_ENTRY_KIND_BUS_DEFINITION_SNAPSHOT, 1, bus.snapshot);
    const auto initPath = directory / "Init.pack";
    const auto contentPath = directory / "Content.pack";
    const auto write = [](const std::filesystem::path& path, const std::vector<std::uint8_t>& bytes) {
        std::ofstream output(path, std::ios::binary);
        output.write(reinterpret_cast<const char*>(bytes.data()), bytes.size());
        output.close();
        return output.good();
    };
    std::vector<std::uint8_t> runtimeMedia;
    ASSERT_EQ(VN_OK, harken::BuildRuntimeMedia(info, payload, runtimeMedia));
    const harkentest::packsound::RuntimeMediaReferenceFixture ref{media, false, true, runtimeMedia};
    ASSERT_TRUE(write(initPath, init.Build()));
    ASSERT_TRUE(write(contentPath, harkentest::packsound::BuildSoundContent(project, action, sound,
        initId, contentId, 1, true, {0.0f, 0.0f}, 0, false, 0, nullptr, 0, 0, &ref)));
    auto config = harkentest::MakeNullConfig(32, 256, 48000);
    config.maxTriggerDepth = 2;
    config.prebufferMs = 1;
    harkentest::EngineSession session(config);
    ASSERT_EQ(VN_OK, session.InitResult());
    auto& engine = *session.Engine();
    const std::string args[] = {harken::training::Utf8Path(initPath), std::to_string(initId),
                                harken::training::Utf8Path(contentPath), std::to_string(contentId)};
    const auto report = harken::training::Activate(args);
    std::vector<VnActionFiringHandle> firings;
    double energy = 0.0;
    // Leave the training window before the earliest one-shot reaches its end.
    const auto blocks = static_cast<unsigned>(std::min<std::uint64_t>(192, (info.frameCount - 1) / 256));
    for (unsigned block = 0; block < blocks; ++block) {
        while (firings.size() < voices && block >= firings.size() * startInterval) {
            VnPostActionDesc post{};
            post.structSize = sizeof(post);
            post.actionId = action;
            VnActionFiringHandle firing{};
            ASSERT_EQ(VN_OK, Vn_PostAction(&post, &firing));
            firings.push_back(firing);
        }
        Render(engine, block, energy);
    }
    ASSERT_EQ(voices, firings.size());
    ASSERT_EQ(voices, engine.voices.ActiveCount());
    ASSERT_TRUE(std::isfinite(energy));
    ASSERT_GT(energy, 0.0);
    for (auto firing : firings) ASSERT_EQ(VN_OK, Vn_StopActionFiring(firing, 0));
    for (unsigned block = 0; block < 8; ++block) Render(engine, block, energy);
    for (auto firing : firings) ASSERT_EQ(VN_OK, Vn_ReleaseActionFiring(firing));
    harken::training::Unload(report);
}
} // namespace

TEST(RuntimeProfile, VorbisPlayback) {
    for (unsigned channels : {1u, 2u}) {
        const auto fixture = harken::test::MakeVorbisFixture(channels, false, 0, 0, 4096, true);
        harken::RuntimeMediaInfo info{48000, channels, HK_PACK_SAMPLE_FORMAT_VORBIS_RESIDENT,
                            fixture.reference.size() / channels};
        for (unsigned voices : {1u, 4u, 16u}) Train(info, fixture.media, voices, 0);
    }
}

TEST(RuntimeProfile, PcmStreaming) {
    constexpr unsigned frames = 65536;
    std::vector<float> samples(frames * 2);
    for (unsigned i = 0; i < frames; ++i) {
        samples[i] = std::sin(i * 0.08f) * 0.025f;
        samples[frames + i] = std::sin(i * 0.06f) * 0.025f;
    }
    harken::RuntimeMediaInfo info{48000, 2, HK_PACK_SAMPLE_FORMAT_F32_PLANAR, frames};
    Train(info, {reinterpret_cast<const std::uint8_t*>(samples.data()), samples.size() * sizeof(float)}, 16, 6);
}
