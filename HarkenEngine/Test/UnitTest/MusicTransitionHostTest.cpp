#include "Common/MusicPackFixture.h"
#include "Engine.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <thread>

namespace {
using namespace harkentest::musicpack;
constexpr unsigned rate = 48000, block = 256;

VnConfig HostConfig() {
    auto config = harkentest::MakeNullConfigLayout(0, block, rate, VN_CHANNEL_LAYOUT_STEREO, VN_CHANNEL_LAYOUT_STEREO);
    config.maxTriggerDepth = 2;
    config.deviceMode = VN_DEVICE_HOST;
    return config;
}

struct Host {
    Fixture pack;
    VnActionFiringHandle firing{};
    std::vector<float> pcm;
    std::array<float, block * 2> output{};

    void ActivateAndPlay(const char* path = nullptr) {
        ASSERT_TRUE(pack.Build());
        if (path) {
            std::filesystem::create_directories(std::filesystem::path(path).parent_path());
            std::ofstream out(path, std::ios::binary);
            ASSERT_TRUE(out.write(reinterpret_cast<const char*>(pack.content.data()), pack.content.size()));
        }
        VnCanonicalPackSetActivationReportV1 report{};
        ASSERT_EQ(VN_OK, Activate(pack, report, path));
        VnPostActionDesc post{};
        post.structSize = sizeof(post);
        post.actionId = pack.actionId;
        ASSERT_EQ(VN_OK, Vn_PostAction(&post, &firing));
        ASSERT_NE(0, firing);
    }

    void Render(unsigned blocks, bool realtime = false) {
        pcm.reserve(pcm.size() + block * blocks);
        const auto start = std::chrono::steady_clock::now();
        for (unsigned i = 0; i < blocks; ++i) {
            ASSERT_EQ(VN_OK, Vn_RenderHostOutput(output.data(), block, 2)) << "frame " << pcm.size();
            ASSERT_EQ(VN_OK, Vn_Update()) << "frame " << pcm.size();
            for (unsigned j = 0; j < block; ++j) pcm.push_back(output[j * 2]);
            if (realtime) std::this_thread::sleep_until(start + std::chrono::microseconds(
                static_cast<std::uint64_t>(i + 1) * block * 1000000 / rate));
        }
    }
    void CheckEnd(VnActionFiringOutcome expected) {
        VnActionFiringInfo info{};
        info.structSize = sizeof(info);
        ASSERT_EQ(VN_OK, Vn_QueryActionFiring(firing, &info));
        EXPECT_EQ(expected, info.outcome) << "reason " << info.terminalReason << " live " << info.livePlayableCount;
        EXPECT_EQ(0u, info.livePlayableCount);
        EXPECT_EQ(VN_OK, Vn_ReleaseActionFiring(firing));
    }

    std::size_t Onset(std::size_t offset = 0) const {
        return std::find_if(pcm.begin() + std::min(offset, pcm.size()), pcm.end(),
            [](float sample) { return std::abs(sample) > 0.00001f; }) - pcm.begin();
    }
    std::size_t Audible() const {
        return std::count_if(pcm.begin(), pcm.end(), [](float sample) { return std::abs(sample) > 0.00001f; });
    }
};

TEST(MusicTransitionHost, ResidentSegmentPlaysThroughRealPackActionAndClip) {
    Host host;
    host.pack.MakeSegment(std::vector<float>(rate * 2, .25f));
    harkentest::EngineSession session(HostConfig());
    ASSERT_EQ(VN_OK, session.InitResult());
    ASSERT_NE(nullptr, harken::detail::ActiveEngine());
    ASSERT_NO_FATAL_FAILURE(host.ActivateAndPlay());
    ASSERT_NO_FATAL_FAILURE(host.Render(128));
    ASSERT_LT(host.Onset(), host.pcm.size());
    EXPECT_EQ(rate / 2, host.Audible());
    ASSERT_NO_FATAL_FAILURE(host.CheckEnd(VN_ACTION_OUTCOME_SUCCEEDED));
}

TEST(MusicTransitionHost, LiveMatchSurvivesNoneAndCanRestart) {
    Host host;
    host.pack.MakeMatch(std::vector<float>(2 * rate, .25f));
    harkentest::EngineSession session(HostConfig());
    ASSERT_EQ(VN_OK, session.InitResult());
    ASSERT_NE(nullptr, harken::detail::ActiveEngine());
    ASSERT_NO_FATAL_FAILURE(host.ActivateAndPlay());
    ASSERT_NO_FATAL_FAILURE(host.Render(20));
    ASSERT_LT(host.Onset(), host.pcm.size());
    ASSERT_EQ(VN_OK, Vn_SetValue(host.pack.variableId, 1.0f));
    ASSERT_NO_FATAL_FAILURE(host.Render(208));
    EXPECT_EQ(host.pcm.size(), host.Onset(host.pcm.size() - block * 4));
    const auto returning = host.pcm.size();
    ASSERT_EQ(VN_OK, Vn_SetValue(host.pack.variableId, 0.0f));
    ASSERT_NO_FATAL_FAILURE(host.Render(20));
    EXPECT_LT(host.Onset(returning), host.pcm.size());
    ASSERT_EQ(VN_OK, Vn_StopActionFiring(host.firing, 0));
    ASSERT_NO_FATAL_FAILURE(host.Render(24));
    host.CheckEnd(VN_ACTION_OUTCOME_CANCELLED);
}

TEST(MusicTransitionHost, StreamedSegmentPlaysEntireClipWithHostWorker) {
    Host host;
    host.pack.MakeSegment(std::vector<float>(2 * rate, .25f), true);
    const auto path = (std::filesystem::path(HARKEN_TEMP_DIR) / "MusicHost" / "One.stream.pack").string();
    harkentest::EngineSession session(HostConfig());
    ASSERT_EQ(VN_OK, session.InitResult());
    ASSERT_NO_FATAL_FAILURE(host.ActivateAndPlay(path.c_str()));
    ASSERT_NO_FATAL_FAILURE(host.Render(146, true));
    EXPECT_EQ(rate / 2, host.Audible());
    host.CheckEnd(VN_ACTION_OUTCOME_SUCCEEDED);
}
} // namespace
