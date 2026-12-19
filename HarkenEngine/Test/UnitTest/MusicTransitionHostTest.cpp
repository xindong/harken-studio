#include "Common/MusicHost.h"

namespace {
using namespace harkentest::musichost;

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

TEST(MusicTransitionHost, DeepMatchCarriesTheLastOccurrenceThroughPlayback) {
    Host host;
    auto& f = host.pack;
    f.MakeMatch(f.Stereo(rate, .25f, .125f), false, 73);
    harkentest::EngineSession session(HostConfig());
    ASSERT_EQ(VN_OK, session.InitResult());
    ASSERT_NE(nullptr, harken::detail::ActiveEngine());
    ASSERT_NO_FATAL_FAILURE(host.ActivateAndPlay());
    ASSERT_NO_FATAL_FAILURE(host.Render(20));
    ASSERT_LT(host.Onset(), host.pcm.size());
    EXPECT_GT(host.pcm.back(), .001f);
    EXPECT_NEAR(2 * host.right.back(), host.pcm.back(), .00001f);
    host.Stop();
}

TEST(MusicTransitionHost, ImmediateSwitchKeepsTheTargetHeadAndCutsTheSource) {
    Host host;
    auto& f = host.pack;
    f.MakeTwoSounds(f.Stereo(rate, .25f, 0), f.Stereo(rate, 0, .25f));
    f.music.containers.front().rules = {0, 1};
    f.music.rules.push_back({.stableRuleOrdinal = 1, .exitAt = m::ExitAt::Immediate});
    harkentest::EngineSession session(HostConfig());
    ASSERT_EQ(VN_OK, session.InitResult());
    ASSERT_NE(nullptr, harken::detail::ActiveEngine());
    ASSERT_NO_FATAL_FAILURE(host.ActivateAndPlay());
    ASSERT_NO_FATAL_FAILURE(host.Render(20));
    ASSERT_LT(host.Onset(), host.pcm.size());
    const auto at = host.pcm.size();
    const float reference = host.pcm.back();
    ASSERT_GT(reference, .001f);
    ASSERT_EQ(VN_OK, Vn_SetValue(f.variableId, 1.0f));
    ASSERT_NO_FATAL_FAILURE(host.Render(20));
    const auto it = std::find_if(host.right.begin() + at, host.right.end(), [](float s) { return s > .001f; });
    ASSERT_NE(host.right.end(), it);
    const auto cut = std::size_t(it - host.right.begin());
    EXPECT_NEAR(reference, host.pcm[cut - 1], .00001f);
    EXPECT_NEAR(reference, *it, .00001f);
    EXPECT_NEAR(0.f, host.pcm[cut], .00001f);
    EXPECT_NEAR(0.f, host.pcm.back(), .00001f);
    host.Stop();
}

TEST(MusicTransitionHost, ConsecutiveFixedPlaysUseTheirOwnActionVariablePrefixes) {
    Host host;
    auto& f = host.pack;
    f.MakeTwoSounds(f.Stereo(rate, .25f, 0), f.Stereo(rate, 0, .25f));
    f.music.containers.front().response = m::Response::Fixed;
    const auto play = f.Play(f.music.nodes.front().self);
    f.steps = {play, f.Set(f.variableId, 1.0f), play};
    harkentest::EngineSession session(HostConfig());
    ASSERT_EQ(VN_OK, session.InitResult());
    ASSERT_NE(nullptr, harken::detail::ActiveEngine());
    ASSERT_NO_FATAL_FAILURE(host.ActivateAndPlay());
    ASSERT_NO_FATAL_FAILURE(host.Render(20));
    ASSERT_LT(host.Onset(), host.pcm.size());
    EXPECT_GT(host.pcm.back(), .001f);
    EXPECT_NEAR(host.right.back(), host.pcm.back(), .00001f);
    host.Stop();
}
} // namespace
