#include "Common/MusicScore.h"

namespace {
using namespace harkentest::musichost;

struct RevisionHost : Host {
    VnCanonicalPackSetActivationReportV1 report{};
    VnPackHandle content = 0;

    void Start(m::ExitAt exit) {
        pack.MakeTwoSounds(pack.Stereo(rate, .25f, 0), pack.Stereo(2 * rate, 0, .5f));
        pack.music.rules.push_back({.stableRuleOrdinal = 1, .exitAt = exit});
        pack.music.containers.front().rules = {0, 1};
        Launch();
    }

    void Launch() {
        ASSERT_TRUE(pack.Build());
        ASSERT_EQ(VN_OK, Activate(pack, report, nullptr, &content));
        VnPostActionDesc post{};
        post.structSize = sizeof(post);
        post.actionId = pack.actionId;
        ASSERT_EQ(VN_OK, Vn_PostAction(&post, &firing));
        ASSERT_NE(0, firing);
        ASSERT_NO_FATAL_FAILURE(Render(24));
        ASSERT_LT(Onset(), pcm.size());
        ASSERT_GT(pcm.back(), .1f);
        ASSERT_NEAR(0, right.back(), .00001f);
    }

    void Replace() {
        const auto init = report.initHandle;
        const auto previous = report.resultSetRevision;
        ++pack.revision;
        ASSERT_TRUE(pack.Build());
        ASSERT_EQ(VN_OK, Activate(pack, report, nullptr, &content));
        ASSERT_EQ(init, report.initHandle);
        ASSERT_EQ(previous + 1, report.resultSetRevision);
    }

    std::size_t RightOnset() const {
        return std::find_if(right.begin(), right.end(),
            [](float sample) { return std::abs(sample) > .00001f; }) - right.begin();
    }
};

TEST(MusicRevisionHost, ScheduledTargetCanGrowAndChangeModeBeforeItsFirstInstance) {
    RevisionHost host;
    harkentest::EngineSession session(HostConfig());
    ASSERT_EQ(VN_OK, session.InitResult());
    auto& f = host.pack;
    auto& p = f.music;
    ScoreBuilder build(f);
    const auto a = build.Sound(1, .25f, 0);
    const auto b = build.Group({build.Sound(2, 0, .125f)}, {}, {});
    p.containers[0].mode = m::Mode::Single;
    const auto root = build.Group({a, b}, f.variableId, {m::Rule{}});
    f.rootId = root.stableId;
    ASSERT_NO_FATAL_FAILURE(host.Launch());
    const auto boundary = host.Onset() + rate;
    const auto reference = host.pcm.back();
    ASSERT_EQ(VN_OK, Vn_SetValue(f.variableId, 1));
    ASSERT_NO_FATAL_FAILURE(host.Render(16));

    // Keep the A -> B rule and its scheduled seam. B has not begun, so its
    // first instance must use the new Queue, including the new first row.
    const auto first = build.Sound(1, 0, .75f);
    f.AddOccurrence(b, first, 1);
    p.children.insert(p.children.begin() + 1, m::Child{1, first});
    ++p.nodes[0].children.count;
    ++p.nodes[1].children.first;
    p.rows[0].authoredOrder = 1;
    p.rows.insert(p.rows.begin(), m::SelectionRow{1, 0, 1, 1});
    ++p.containers[0].rows.count;
    ++p.containers[1].rows.first;
    p.containers[0].mode = m::Mode::Queue;
    p.rules[0].exitAt = m::ExitAt::Immediate;
    const auto edit = host.pcm.size();
    ASSERT_NO_FATAL_FAILURE(host.Replace());
    ASSERT_NO_FATAL_FAILURE(host.RenderTo(boundary + 16 * block));
    ASSERT_EQ(boundary, host.RightOnset());
    for (auto i = edit; i < boundary; ++i) ASSERT_NEAR(reference, host.pcm[i], .00001f);
    EXPECT_NEAR(3 * reference, host.right.back(), .00001f);
    ASSERT_NO_FATAL_FAILURE(host.RenderTo(boundary + rate + 12 * block));
    EXPECT_NEAR(.5f * reference, host.right.back(), .00001f);
    ASSERT_NO_FATAL_FAILURE(host.Stop());
}

TEST(MusicRevisionHost, ScheduledExitSurvivesReplacementAndNextChangeUsesNewRuleAndContent) {
    RevisionHost host;
    harkentest::EngineSession session(HostConfig());
    ASSERT_EQ(VN_OK, session.InitResult());
    ASSERT_NO_FATAL_FAILURE(host.Start(m::ExitAt::ExitPoint));
    const auto first = host.Onset();
    const auto reference = host.pcm.back();
    ASSERT_EQ(VN_OK, Vn_SetValue(host.pack.variableId, 1));
    ASSERT_NO_FATAL_FAILURE(host.Render(24));
    ASSERT_EQ(host.right.size(), host.RightOnset());

    // The A -> B transition already owns the Exit Point rule. Editing A
    // changes only its next instance, even while the old A is still playing.
    host.pack.music.rules.front().exitAt = m::ExitAt::Immediate;
    host.pack.samples = host.pack.Stereo(rate, .75f, 0);
    const auto changed = host.pcm.size();
    ASSERT_NO_FATAL_FAILURE(host.Replace());
    const auto boundary = first + rate;
    ASSERT_LT(changed, boundary);
    ASSERT_NO_FATAL_FAILURE(host.RenderTo(boundary + block * 16));
    ASSERT_EQ(boundary, host.RightOnset());
    for (auto i = changed; i < boundary; ++i)
        ASSERT_NEAR(reference, host.pcm[i], .00001f) << "source frame " << i;
    ASSERT_NEAR(0, host.pcm.back(), .00001f);
    ASSERT_GT(host.right.back(), .2f);

    // B has almost two seconds left. Its return to A must use the new
    // Immediate rule and the new A media, without restarting the root.
    const auto requested = host.pcm.size();
    ASSERT_EQ(VN_OK, Vn_SetValue(host.pack.variableId, 0));
    ASSERT_NO_FATAL_FAILURE(host.Render(24));
    ASSERT_LT(host.Onset(requested), host.pcm.size());
    EXPECT_LT(host.Onset(requested), boundary + 2 * rate);
    EXPECT_NEAR(reference * 3, host.pcm.back(), .00001f);
    EXPECT_NEAR(0, host.right.back(), .00001f);
    ASSERT_NO_FATAL_FAILURE(host.Stop());
}

TEST(MusicRevisionHost, NewTargetReadsRevisedMediaWithoutChangingSelectionOrActiveSource) {
    RevisionHost host;
    harkentest::EngineSession session(HostConfig());
    ASSERT_EQ(VN_OK, session.InitResult());
    ASSERT_NO_FATAL_FAILURE(host.Start(m::ExitAt::Immediate));
    const auto reference = host.pcm.back();
    ASSERT_EQ(1u, host.pack.additionalMedia.size());
    host.pack.additionalMedia.front().planar = host.pack.Stereo(rate, 0, .125f);
    ASSERT_NO_FATAL_FAILURE(host.Replace());
    ASSERT_NO_FATAL_FAILURE(host.Render(16));
    ASSERT_EQ(host.right.size(), host.RightOnset());
    EXPECT_NEAR(reference, host.pcm.back(), .00001f);
    const auto requested = host.pcm.size();
    ASSERT_EQ(VN_OK, Vn_SetValue(host.pack.variableId, 1));
    ASSERT_NO_FATAL_FAILURE(host.Render(24));
    ASSERT_GE(host.RightOnset(), requested);
    ASSERT_LT(host.RightOnset(), host.right.size());
    EXPECT_NEAR(0, host.pcm.back(), .00001f);
    EXPECT_NEAR(reference * .5f, host.right.back(), .00001f);
    const auto last = host.RightOnset() + rate;
    ASSERT_NO_FATAL_FAILURE(host.RenderTo(last + block * 8));
    EXPECT_GT(host.right[last - 1], .05f);
    EXPECT_NEAR(0, host.right[last], .00001f);
    ASSERT_NO_FATAL_FAILURE(host.Stop());
}
} // namespace
