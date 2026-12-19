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
} // namespace
