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

TEST(MusicRevisionHost, ReorderedRulesUseChildIdentityAndRetainThePlayingParentGain) {
    RevisionHost host;
    harkentest::EngineSession session(HostConfig());
    ASSERT_EQ(VN_OK, session.InitResult());
    ASSERT_NO_FATAL_FAILURE(host.Start(m::ExitAt::ExitPoint));
    const auto reference = host.pcm.back();
    auto& f = host.pack;
    auto& p = f.music;
    // A and B exchange ordinals in the new Match. The old Match still maps
    // value 1 to B, whose next instance reads the new media under the old gain.
    std::swap(p.children[0].target, p.children[1].target);
    std::swap(f.occurrences[0].childPlayable, f.occurrences[1].childPlayable);
    p.rules.insert(p.rules.begin(), {.stableRuleOrdinal = 0,
        .from = {m::EndpointKind::Child, 1}, .to = {m::EndpointKind::Child, 0},
        .exitAt = m::ExitAt::Immediate});
    ++p.containers[0].rules.count;
    const auto root = std::find_if(f.properties.begin(), f.properties.end(),
        [&](const auto& property) { return property.stableId == f.rootId; });
    ASSERT_NE(f.properties.end(), root);
    root->payload.values[HK_PACK_PROPERTY_VOLUME - 1].bits = std::bit_cast<std::uint32_t>(-6.f);
    f.additionalMedia.front().planar = f.Stereo(rate, 0, .125f);
    ASSERT_NO_FATAL_FAILURE(host.Replace());
    ASSERT_NO_FATAL_FAILURE(host.Render(12));
    ASSERT_NEAR(reference, host.pcm.back(), .00001f);
    ASSERT_EQ(VN_OK, Vn_SetValue(f.variableId, 1));
    ASSERT_NO_FATAL_FAILURE(host.Render(24));
    ASSERT_LT(host.RightOnset(), host.right.size());
    ASSERT_LT(host.RightOnset(), host.Onset() + rate);
    EXPECT_NEAR(0, host.pcm.back(), .00001f);
    EXPECT_NEAR(reference * .5f, host.right.back(), .00001f);
    ASSERT_NO_FATAL_FAILURE(host.Stop());
}

TEST(MusicRevisionHost, ReparentedContainerDoesNotLeakItsNewGainIntoTheOldPath) {
    RevisionHost host;
    harkentest::EngineSession session(HostConfig());
    ASSERT_EQ(VN_OK, session.InitResult());
    auto& f = host.pack;
    auto& p = f.music;
    ScoreBuilder build(f);
    const auto a = build.Sound(1, .25f, 0);
    const auto b = build.Group({build.Sound(2, 0, .5f)}, {}, {});
    p.containers[0].mode = m::Mode::Single;
    const auto root = build.Group({a, b}, f.variableId, {{.exitAt = m::ExitAt::Immediate}});
    f.rootId = root.stableId;
    ASSERT_NO_FATAL_FAILURE(host.Launch());
    const auto reference = host.pcm.back();

    // B is still in the same pack, now below a new intermediate parent.
    const auto wrapper = build.Group({b}, {}, {});
    p.containers.back().mode = m::Mode::Single;
    p.nodes.back().parent = root.stableId;
    p.children[2].target = wrapper;
    for (auto& occurrence : f.occurrences)
        if (occurrence.parentStableId == root.stableId && occurrence.stableOccurrenceOrdinal == 1)
            occurrence.childPlayable = wrapper;
    for (auto& property : f.properties)
        if (property.stableId == b.stableId || property.stableId == wrapper.stableId)
            property.payload.values[HK_PACK_PROPERTY_VOLUME - 1].bits = std::bit_cast<std::uint32_t>(-6.f);
    f.additionalMedia.front().planar = f.Stereo(rate, 0, .125f);
    ASSERT_NO_FATAL_FAILURE(host.Replace());
    ASSERT_NO_FATAL_FAILURE(host.Render(12));
    ASSERT_EQ(VN_OK, Vn_SetValue(f.variableId, 1));
    ASSERT_NO_FATAL_FAILURE(host.Render(24));
    ASSERT_LT(host.RightOnset(), host.right.size());
    EXPECT_NEAR(0, host.pcm.back(), .00001f);
    EXPECT_NEAR(2 * reference, host.right.back(), .00001f);
    ASSERT_NO_FATAL_FAILURE(host.Stop());
}

TEST(MusicRevisionHost, LegacySeekPreservesQueriedPositionWhenPickupGrows) {
    RevisionHost host;
    auto& f = host.pack;
    f.MakeSegment(f.Stereo(2 * rate, .25f, 0));
    std::fill(f.samples.begin() + rate / 2, f.samples.begin() + 2 * rate, .625f);
    auto& clip = f.music.clips.front();
    f.music.segments.front().ticks = {-960, 1920, 1920};
    clip.start = -960;
    clip.duration = 2880;
    harkentest::EngineSession session(HostConfig());
    ASSERT_EQ(VN_OK, session.InitResult());
    ASSERT_NO_FATAL_FAILURE(host.Launch());
    f.music.segments.front().ticks.contentStart = -1920;
    clip.start = -1920;
    clip.duration = 3840;
    ASSERT_NO_FATAL_FAILURE(host.Replace());
    ASSERT_NO_FATAL_FAILURE(host.Render(16));

    VnMusicActionControlV1 legacy{sizeof(legacy), VN_MUSIC_ACTION_QUERY, host.firing, 0};
    VnMusicActionStatusV1 prior{sizeof(prior)};
    ASSERT_EQ(VN_OK, Vn_ControlMusicAction(&legacy, &prior));
    ASSERT_LT(prior.positionFrame, rate / 2);
    legacy.command = VN_MUSIC_ACTION_SEEK;
    legacy.positionFrame = prior.positionFrame;
    ASSERT_EQ(VN_OK, Vn_ControlMusicAction(&legacy, &prior));
    ASSERT_NO_FATAL_FAILURE(host.Render(24));
    // Entry has moved in the new source. The same musical position is now
    // in the second half of its pickup, not the newly added first half.
    Sample(host, prior.effectiveMixFrame, .625f, 0);
    VnMusicActionControlV2 seek{sizeof(seek), VN_MUSIC_ACTION_QUERY, host.firing, 0};
    VnMusicActionStatusV2 status{sizeof(status)};
    ASSERT_EQ(VN_OK, Vn_ControlMusicActionV2(&seek, &status));
    const auto elapsed = host.pcm.size() - prior.effectiveMixFrame;
    EXPECT_EQ(static_cast<std::int64_t>(legacy.positionFrame + elapsed) - rate / 2, status.positionFrame);
    seek.command = VN_MUSIC_ACTION_SEEK;
    seek.positionFrame = -36000;
    ASSERT_EQ(VN_OK, Vn_ControlMusicActionV2(&seek, &status));
    ASSERT_NO_FATAL_FAILURE(host.Render(24));
    Sample(host, status.effectiveMixFrame, .25f, 0);
    ASSERT_NO_FATAL_FAILURE(host.Stop());
}

TEST(MusicRevisionHost, EntrySeekUsesBoundsOfReplacementScore) {
    for (bool track : {false, true}) {
        SCOPED_TRACE(track);
        RevisionHost host;
        auto& f = host.pack;
        f.MakeSegment(f.Stereo(2 * rate, .25f, 0));
        f.music.segments.front().ticks = {0, 1920, 1920};
        f.music.clips.front().duration = 1920;
        if (track) f.steps.push_back(Fixture::Play(f.music.nodes[1].self));
        harkentest::EngineSession session(HostConfig());
        ASSERT_EQ(VN_OK, session.InitResult());
        ASSERT_NO_FATAL_FAILURE(host.Launch());
        f.music.segments.front().ticks = {0, 3840, 3840};
        f.music.clips.front().duration = 3840;
        std::fill(f.samples.begin() + rate, f.samples.begin() + 2 * rate, .625f);
        ASSERT_NO_FATAL_FAILURE(host.Replace());
        ASSERT_NO_FATAL_FAILURE(host.Render(16));
        VnMusicActionControlV2 seek{sizeof(seek), VN_MUSIC_ACTION_SEEK, host.firing, rate * 3 / 2};
        VnMusicActionStatusV2 status{sizeof(status)};
        ASSERT_EQ(VN_OK, Vn_ControlMusicActionV2(&seek, &status));
        ASSERT_NO_FATAL_FAILURE(host.Render(24));
        Sample(host, status.effectiveMixFrame, .625f, 0);
        ASSERT_NO_FATAL_FAILURE(host.Stop());
    }
}

TEST(MusicRevisionHost, SegmentRootKeepsActiveClipAndAdoptsNextMediaRevision) {
    RevisionHost host;
    auto& f = host.pack;
    f.MakeSegment(f.Stereo(rate, .25f, 0));
    f.music.segments[0].ticks = {0, 3840, 3840};
    f.music.tracks[0].clips.count = 2;
    const auto nextSound = f.AddSound(ObjectId(15836), f.Stereo(rate, .25f, 0));
    f.AddOccurrence(f.music.nodes[1].self, nextSound, 1);
    f.music.nodes[1].children.count = 2;
    f.music.children.push_back({1, nextSound});
    f.music.clips.push_back({ObjectId(15835), 1, 3, 1, 1, 1, 1920, 960});
    harkentest::EngineSession session(HostConfig());
    ASSERT_EQ(VN_OK, session.InitResult());
    ASSERT_NO_FATAL_FAILURE(host.Launch());
    const auto origin = host.Onset();
    const auto before = host.pcm.back();
    f.samples = f.Stereo(rate, .75f, 0);
    f.additionalMedia.front().planar = f.Stereo(rate, .75f, 0);
    ASSERT_NO_FATAL_FAILURE(host.Replace());
    ASSERT_NO_FATAL_FAILURE(host.RenderTo(origin + rate + block * 4));
    EXPECT_NEAR(before, host.pcm[origin + rate / 2 - 1], .00001f);
    EXPECT_NEAR(0, host.pcm[origin + rate - 1], .00001f);
    EXPECT_NEAR(before * 3, host.pcm[origin + rate], .00001f);
    ASSERT_NO_FATAL_FAILURE(host.Stop());
}

TEST(MusicRevisionHost, RemovedTargetCanStillBeSelectedByItsRetainedOwner) {
    RevisionHost host;
    harkentest::EngineSession session(HostConfig());
    ASSERT_EQ(VN_OK, session.InitResult());
    ASSERT_NO_FATAL_FAILURE(host.Start(m::ExitAt::Immediate));
    const auto reference = host.pcm.back();
    auto& f = host.pack;
    // A new Match would now choose silence. The retained one still owns B.
    f.music.nodes[0].children.count = 1;
    f.music.children.resize(1);
    f.music.rows[1].childOrdinal = f.music.rows[1].occurrenceOrdinal = m::absent;
    f.occurrences.resize(1);
    f.additionalMedia.clear();
    std::erase_if(f.properties, [&](const auto& prop) { return prop.stableId == f.secondSoundId; });
    ASSERT_NO_FATAL_FAILURE(host.Replace());
    ASSERT_NO_FATAL_FAILURE(host.Render(12));
    ASSERT_NEAR(reference, host.pcm.back(), .00001f);
    ASSERT_EQ(VN_OK, Vn_SetValue(f.variableId, 1));
    ASSERT_NO_FATAL_FAILURE(host.Render(24));
    ASSERT_LT(host.RightOnset(), host.right.size());
    EXPECT_NEAR(0, host.pcm.back(), .00001f);
    EXPECT_NEAR(reference * 2.f, host.right.back(), .00001f);
    ASSERT_NO_FATAL_FAILURE(host.Stop());
}
} // namespace
