#include "Common/MusicScore.h"
#include "Common/MusicStreamSource.h"

namespace {
using namespace harkentest::musichost;

void ActivateScore(Host& host) {
    ASSERT_TRUE(host.pack.Build());
    VnCanonicalPackSetActivationReportV1 report{};
    ASSERT_EQ(VN_OK, Activate(host.pack, report, nullptr));
}

VnResult PostAt(Host& host, std::int64_t position) {
    VnPostActionDesc desc{};
    desc.structSize = sizeof(desc);
    desc.actionId = host.pack.actionId;
    return Vn_PostActionAtPosition(&desc, position, &host.firing);
}

void PositionedMusic(Kind kind, std::int64_t position) {
    Host host;
    ScoreBuilder score(host.pack);
    const auto segment = score.Part(.25f, 0, 2, true, 1, true);
    host.pack.rootId = kind == Kind::Segment ? segment.stableId : score.music.nodes.front().self.stableId;
    harkentest::EngineSession session(HostConfig());
    ASSERT_EQ(VN_OK, session.InitResult());
    ASSERT_NO_FATAL_FAILURE(ActivateScore(host));
    ASSERT_EQ(VN_OK, PostAt(host, position));
    VnMusicActionControlV2 control{sizeof(control), VN_MUSIC_ACTION_QUERY, host.firing, 0};
    VnMusicActionStatusV2 status{};
    status.structSize = sizeof(status);
    ASSERT_EQ(VN_OK, Vn_ControlMusicActionV2(&control, &status));
    EXPECT_EQ(position, status.positionFrame);
    VnMusicActionControlV1 legacy{sizeof(legacy), VN_MUSIC_ACTION_QUERY, host.firing, 0};
    VnMusicActionStatusV1 prior{};
    prior.structSize = sizeof(prior);
    ASSERT_EQ(VN_OK, Vn_ControlMusicAction(&legacy, &prior));
    EXPECT_EQ(position + 24000, prior.positionFrame);
    ASSERT_NO_FATAL_FAILURE(host.Render(16));
    const auto start = host.Onset();
    ASSERT_LT(start, host.pcm.size());
    EXPECT_FLOAT_EQ(host.pack.samples[static_cast<std::size_t>(position + 24000)], host.pcm[start]);
    ASSERT_EQ(VN_OK, Vn_ControlMusicActionV2(&control, &status));
    EXPECT_EQ(position + static_cast<std::int64_t>(host.pcm.size() - start), status.positionFrame);
    control.command = VN_MUSIC_ACTION_SEEK;
    control.positionFrame = -12000;
    ASSERT_EQ(VN_OK, Vn_ControlMusicActionV2(&control, &status));
    const auto cut = status.effectiveMixFrame;
    ASSERT_NO_FATAL_FAILURE(host.Render(24));
    ASSERT_LT(cut, host.pcm.size());
    Sample(host, cut, .125f, 0);
    control.command = VN_MUSIC_ACTION_QUERY;
    control.positionFrame = 0;
    ASSERT_EQ(VN_OK, Vn_ControlMusicActionV2(&control, &status));
    EXPECT_EQ(-12000 + static_cast<std::int64_t>(host.pcm.size() - cut), status.positionFrame);
    ASSERT_NO_FATAL_FAILURE(host.Stop());
}

TEST(MusicEntryPosition, SegmentStartsInsideClipWithoutOpeningSamples) {
    PositionedMusic(Kind::Segment, 72000);
}
TEST(MusicEntryPosition, TrackStartsInPickup) {
    PositionedMusic(Kind::Track, -18000);
}
TEST(MusicEntryPosition, TailIsPartOfTheTimeline) {
    PositionedMusic(Kind::Segment, 120000);
}

TEST(MusicEntryPosition, SkippedExternalClipDoesNotNeedAnAvailableSource) {
    Host host;
    auto& f = host.pack;
    ScoreBuilder score(f);
    const auto first = f.AddSound(f.soundId, Fixture::Stereo(rate, .125f, 0), true);
    const auto second = f.AddSound(f.secondSoundId, Fixture::Stereo(rate, .375f, 0));
    f.externalMediaId = f.soundId;
    f.music.tracks.push_back({m::absent, {0, 2}});
    f.music.clips.push_back({f.clipId, 1, 2, 0, 0, 0, 0, 960});
    f.music.clips.push_back({ObjectId(15801), 1, 3, 1, 1, 1, 960, 960});
    const auto track = score.Add(Kind::Track, 0, {first, second});
    f.music.segments.push_back({{0, 1920, 1920}, {}});
    f.rootId = score.Add(Kind::Segment, 0, {track}).stableId;
    ASSERT_TRUE(f.Build());
    PackBytes init{f.init}, content{f.content};
    std::atomic<unsigned> opens{0};
    harkentest::EngineSession session(HostConfig());
    ASSERT_EQ(VN_OK, session.InitResult());
    const VnMediaSourceResolverV1 resolver{sizeof(resolver), 0, &opens,
        +[](void* context, VnObjectId, const char*, VnByteSourceDescV1* out) -> VnResult {
            if (!out) return VN_OK;
            ++*static_cast<std::atomic<unsigned>*>(context);
            return VN_CONTENT_NOT_LOADED;
        }, +[](void*) {}};
    ASSERT_EQ(VN_OK, Vn_SetMediaSourceResolverV1(&resolver));
    ASSERT_NO_FATAL_FAILURE(ActivateMusicBytes(host, init, content));
    ASSERT_EQ(VN_OK, PostAt(host, rate / 2));
    ASSERT_NO_FATAL_FAILURE(host.Render(16));
    Sample(host, host.Onset(), .375f, 0);
    ASSERT_NO_FATAL_FAILURE(host.Stop());
    EXPECT_EQ(0u, opens.load());
}

TEST(MusicEntryPosition, InvalidPositionsDoNotPublishAnOpening) {
    Host host;
    ScoreBuilder score(host.pack);
    host.pack.rootId = score.Part(.25f, 0, 2, true, 1).stableId;
    harkentest::EngineSession session(HostConfig());
    ASSERT_EQ(VN_OK, session.InitResult());
    ASSERT_NO_FATAL_FAILURE(ActivateScore(host));
    for (auto position : std::array<std::int64_t, 4>{INT64_MIN, -24001, 144000, INT64_MAX}) {
        EXPECT_EQ(VN_INVALID_ARG, PostAt(host, position));
        EXPECT_EQ(0u, host.firing);
    }
    ASSERT_NO_FATAL_FAILURE(host.Render(16));
    EXPECT_EQ(0u, host.Audible());
    ASSERT_EQ(VN_OK, PostAt(host, 0));
    ASSERT_NO_FATAL_FAILURE(host.Render(16));
    Sample(host, host.Onset(), .25f, 0);
    ASSERT_NO_FATAL_FAILURE(host.Stop());
}

TEST(MusicEntryPosition, SoundStartsAtExactSourceFrame) {
    Host host;
    auto& f = host.pack;
    f.MakeSegment(Fixture::Stereo(rate, .125f, 0));
    f.samples[12345] = .375f;
    f.steps.push_back(Fixture::Play(f.music.children.back().target));
    harkentest::EngineSession session(HostConfig());
    ASSERT_EQ(VN_OK, session.InitResult());
    ASSERT_NO_FATAL_FAILURE(ActivateScore(host));
    EXPECT_EQ(VN_INVALID_ARG, PostAt(host, -1));
    EXPECT_EQ(VN_INVALID_ARG, PostAt(host, rate));
    ASSERT_EQ(VN_OK, PostAt(host, 12345));
    ASSERT_NO_FATAL_FAILURE(host.Render(16));
    Sample(host, host.Onset(), .375f, 0);
    ASSERT_NO_FATAL_FAILURE(host.Stop());
}

void StartInOutro(bool streamed, unsigned loops, unsigned position) {
    Host host;
    auto& f = host.pack;
    f.MakeSegment(Fixture::Stereo(rate, .125f, 0), streamed);
    f.soundLoop = {rate / 4, rate / 2};
    std::fill(f.samples.begin() + rate / 2, f.samples.begin() + rate, .375f);
    const auto index = static_cast<unsigned>(playableproperties::PlayablePropertyIdV1::LoopCount) - 1;
    auto& payload = f.properties.front().payload;
    payload.presentMask |= UINT64_C(1) << index;
    payload.values[index].bits = loops;
    f.steps.push_back(Fixture::Play(f.music.children.back().target));
    ASSERT_TRUE(f.Build());
    PackBytes init{f.init}, content{f.content};
    harkentest::EngineSession session(HostConfig());
    ASSERT_EQ(VN_OK, session.InitResult());
    ASSERT_NO_FATAL_FAILURE(ActivateMusicBytes(host, init, content));
    ASSERT_EQ(VN_OK, PostAt(host, position));
    ASSERT_NO_FATAL_FAILURE(host.Render((rate - position) / block + 48, streamed));
    ASSERT_EQ(rate - position, host.Audible());
    Sample(host, host.Onset(), .375f, 0);
    host.CheckEnd(VN_ACTION_OUTCOME_SUCCEEDED);
}

TEST(MusicEntryPosition, StreamedOutroStartsOnLastPassAtLoopEnd) {
    StartInOutro(true, 2, rate / 2);
}

TEST(MusicEntryPosition, ResidentInfiniteLoopCanStartAtLastFrame) {
    StartInOutro(false, 0, rate - 1);
}

TEST(MusicEntryPosition, StreamedSoundAndSegmentDoNotLeakTheirOpening) {
    for (bool sound : {true, false}) {
        SCOPED_TRACE(sound);
        Host host;
        auto& f = host.pack;
        auto data = Fixture::Stereo(rate, .125f, 0);
        data[12000] = .375f;
        f.MakeSegment(std::move(data), true);
        if (sound) f.steps.push_back(Fixture::Play(f.music.children.back().target));
        ASSERT_TRUE(f.Build());
        PackBytes init{f.init}, content{f.content};
        harkentest::EngineSession session(HostConfig());
        ASSERT_EQ(VN_OK, session.InitResult());
        ASSERT_NO_FATAL_FAILURE(ActivateMusicBytes(host, init, content));
        ASSERT_EQ(VN_OK, PostAt(host, 12000));
        ASSERT_NO_FATAL_FAILURE(host.Render(48, true));
        Sample(host, host.Onset(), .375f, 0);
        ASSERT_NO_FATAL_FAILURE(host.Stop());
    }
}
} // namespace
