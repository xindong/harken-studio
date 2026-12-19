#include "Common/MusicHost.h"

namespace {
using namespace harkentest::musichost;
using harkentest::ObjectId;

constexpr std::uint64_t Frames(double seconds) {
    return static_cast<std::uint64_t>(seconds * rate + .5);
}

struct QueueScore {
    Fixture& pack;
    unsigned next = 12000;
    using Ref = PlayableRefV1;
    using Kind = PlayableKindV1;

    Ref Tone(double seconds, float left, float right) {
        const auto id = pack.samples.empty() ? pack.soundId : ObjectId(next++);
        return pack.AddSound(id, Fixture::Stereo(Frames(seconds), left, right));
    }
    Ref Node(Kind kind, m::U32 detail, std::initializer_list<Ref> refs, bool root = false) {
        auto& music = pack.music;
        const auto self = pack.AddProperty(kind, root ? pack.rootId : ObjectId(next++));
        const m::Range range{static_cast<m::U32>(music.children.size()), static_cast<m::U32>(refs.size())};
        music.nodes.push_back({self, {}, 0, range, detail});
        m::U32 index = 0;
        for (const auto& target : refs) {
            if (kind != Kind::Segment) pack.AddOccurrence(self, target, index);
            music.children.push_back({index++, target});
            for (auto& child : music.nodes) if (child.self.stableId == target.stableId) child.parent = self.stableId;
        }
        return self;
    }
    Ref Part(double body, double pickup, double tail, float left, float right) {
        const auto sound = Tone(body + pickup + tail, left, right);
        const auto start = -static_cast<m::I64>(pickup * 1920);
        const auto end = static_cast<m::I64>((body + tail) * 1920);
        auto& music = pack.music;
        const auto index = static_cast<m::U32>(music.clips.size());
        music.clips.push_back({ObjectId(next++), 1, 2 + index, 0, 0, 0, start, end - start});
        music.tracks.push_back({m::absent, {index, 1}});
        const auto track = Node(Kind::Track, static_cast<m::U32>(music.tracks.size() - 1), {sound});
        music.segments.push_back({{start, end, static_cast<m::I64>(body * 1920)}, {}});
        return Node(Kind::Segment, static_cast<m::U32>(music.segments.size() - 1), {track});
    }
    Ref Match(std::initializer_list<Ref> choices) {
        auto& music = pack.music;
        auto& c = music.containers.emplace_back();
        c.mode = m::Mode::Match;
        c.response = m::Response::Fixed;
        c.axes = {0, 1};
        c.rows = {0, static_cast<m::U32>(choices.size())};
        music.axes.push_back({0, 0, pack.variableId});
        for (m::U32 i = 0; i < choices.size(); ++i) {
            music.rows.push_back({i, i, i, i});
            music.rows.back().conditions = {i, 1};
            music.matchCells.push_back({DiscreteCellKindV1::Exact, static_cast<std::int32_t>(i)});
        }
        return Node(Kind::Container, 0, choices);
    }
    m::Container& Queue(std::initializer_list<Ref> inputs) {
        auto& music = pack.music;
        auto& c = music.containers.emplace_back();
        c.mode = m::Mode::Queue;
        c.rows = {static_cast<m::U32>(music.rows.size()), static_cast<m::U32>(inputs.size())};
        for (m::U32 i = 0; i < inputs.size(); ++i) music.rows.push_back({i, i, i, i});
        Node(Kind::Container, static_cast<m::U32>(music.containers.size() - 1), inputs, true);
        std::sort(music.nodes.begin(), music.nodes.end(), [](const auto& a, const auto& b) {
            return a.self.stableId < b.self.stableId;
        });
        return c;
    }
};

void CheckSample(const Host& host, std::uint64_t frame, float left, float right) {
    ASSERT_LT(frame, host.pcm.size());
    EXPECT_NEAR(left, host.pcm[frame], 0.00001f) << "left frame " << frame;
    EXPECT_NEAR(right, host.right[frame], 0.00001f) << "right frame " << frame;
}

TEST(MusicQueueHost, Case1IntroAndInfiniteMainKeepBothSeams) {
    Host host;
    QueueScore score{host.pack};
    score.Queue({score.Part(8, 0, 1.5, .125f, 0), score.Part(32, .5, 2, 0, .25f)});
    host.pack.music.rows.back().repeat = {0, 1};
    harkentest::EngineSession session(HostConfig());
    ASSERT_EQ(VN_OK, session.InitResult());
    ASSERT_NO_FATAL_FAILURE(host.ActivateAndPlay());
    ASSERT_NO_FATAL_FAILURE(host.RenderTo(Frames(43)));
    const auto first = host.Onset();
    ASSERT_LT(first, Frames(1));
    CheckSample(host, first + Frames(7.5) - 1, .125f, 0);
    CheckSample(host, first + Frames(7.5), .125f, .25f);
    CheckSample(host, first + Frames(9.5) - 1, .125f, .25f);
    CheckSample(host, first + Frames(9.5), 0, .25f);
    CheckSample(host, first + Frames(39.5) - 1, 0, .25f);
    CheckSample(host, first + Frames(39.5), 0, .5f);
    CheckSample(host, first + Frames(42) - 1, 0, .5f);
    CheckSample(host, first + Frames(42), 0, .25f);
    ASSERT_NO_FATAL_FAILURE(host.Stop());
}

TEST(MusicQueueHost, Case2WholeListReentersFirstItemWithItsPickup) {
    Host host;
    QueueScore score{host.pack};
    auto& queue = score.Queue({score.Part(16, .5, 2, .125f, 0), score.Part(16, .5, 2, 0, .25f)});
    queue.queueLoop = {0, 1};
    harkentest::EngineSession session(HostConfig());
    ASSERT_EQ(VN_OK, session.InitResult());
    ASSERT_NO_FATAL_FAILURE(host.ActivateAndPlay());
    ASSERT_NO_FATAL_FAILURE(host.RenderTo(Frames(35)));
    const auto first = host.Onset();
    ASSERT_LT(first, Frames(.5));
    CheckSample(host, first, .125f, 0);
    CheckSample(host, first + Frames(16) - 1, .125f, 0);
    CheckSample(host, first + Frames(16), .125f, .25f);
    CheckSample(host, first + Frames(18.5), 0, .25f);
    CheckSample(host, first + Frames(32) - 1, 0, .25f);
    CheckSample(host, first + Frames(32), .125f, .25f);
    CheckSample(host, first + Frames(34.5), .125f, 0);
    ASSERT_NO_FATAL_FAILURE(host.Stop());
}

TEST(MusicQueueHost, Case3LatchLidAndIndependentTrackReleaseAtExactFrames) {
    Host host;
    QueueScore score{host.pack};
    auto latch = score.Tone(.4, .125f, 0);
    auto lid = score.Tone(1.8, .25f, 0);
    auto reveal = score.Tone(2.8, 0, .375f);
    auto& music = host.pack.music;
    music.trackBounds.push_back({-300000000, 2500000000, 1000000000});
    music.tracks.push_back({0, {0, 1}});
    music.clips.push_back({host.pack.clipId, 1, 2, 0, 0, 0, -300000000, 2800000000});
    auto track = score.Node(PlayableKindV1::Track, 0, {reveal});
    score.Queue({latch, lid, track});
    harkentest::EngineSession session(HostConfig());
    ASSERT_EQ(VN_OK, session.InitResult());
    ASSERT_NO_FATAL_FAILURE(host.ActivateAndPlay());
    ASSERT_NO_FATAL_FAILURE(host.RenderTo(Frames(5)));
    auto first = host.Onset();
    ASSERT_LT(first, Frames(.3));
    CheckSample(host, first + Frames(.4) - 1, .125f, 0);
    CheckSample(host, first + Frames(.4), .25f, 0);
    CheckSample(host, first + Frames(1.9) - 1, .25f, 0);
    CheckSample(host, first + Frames(1.9), .25f, .375f);
    CheckSample(host, first + Frames(2.2), 0, .375f);
    CheckSample(host, first + Frames(4.7) - 1, 0, .375f);
    CheckSample(host, first + Frames(4.7), 0, 0);
    ASSERT_NO_FATAL_FAILURE(host.CheckEnd(VN_ACTION_OUTCOME_SUCCEEDED));
}

TEST(MusicQueueHost, Case4FixedChoosesAtOnsetAndFreezesAfterEntry) {
    Host host;
    QueueScore score{host.pack};
    auto intro = score.Tone(2, .125f, 0);
    auto zone = score.Match({score.Tone(3, .25f, 0), score.Tone(3, 0, .375f)});
    score.Queue({intro, zone, score.Tone(1, .5f, 0)});
    harkentest::EngineSession session(HostConfig());
    ASSERT_EQ(VN_OK, session.InitResult());
    ASSERT_NO_FATAL_FAILURE(host.ActivateAndPlay());
    ASSERT_NO_FATAL_FAILURE(host.RenderTo(Frames(1)));
    ASSERT_EQ(VN_OK, Vn_SetValue(host.pack.variableId, 1));
    ASSERT_NO_FATAL_FAILURE(host.RenderTo(Frames(3)));
    ASSERT_EQ(VN_OK, Vn_SetValue(host.pack.variableId, 0));
    ASSERT_NO_FATAL_FAILURE(host.RenderTo(Frames(6.5)));
    const auto first = host.Onset();
    ASSERT_LT(first, Frames(.5));
    CheckSample(host, first + Frames(2) - 1, .125f, 0);
    CheckSample(host, first + Frames(2), 0, .375f);
    CheckSample(host, first + Frames(4), 0, .375f);
    CheckSample(host, first + Frames(5), .5f, 0);
    CheckSample(host, first + Frames(6), 0, 0);
    ASSERT_NO_FATAL_FAILURE(host.CheckEnd(VN_ACTION_OUTCOME_SUCCEEDED));
}

TEST(MusicQueueHost, Case1ClosedPickupAndTailMeetAtTheSeam) {
    Host host;
    QueueScore score{host.pack};
    auto& queue = score.Queue({score.Part(1, 0, .25, .125f, 0), score.Part(1, .25, 0, 0, .25f)});
    queue.rules = {0, 1};
    auto& rule = host.pack.music.rules.emplace_back();
    rule.stableRuleOrdinal = 0;
    rule.preEntry = rule.postExit = 0;
    harkentest::EngineSession session(HostConfig());
    ASSERT_EQ(VN_OK, session.InitResult());
    ASSERT_NO_FATAL_FAILURE(host.ActivateAndPlay());
    ASSERT_NO_FATAL_FAILURE(host.RenderTo(Frames(2.5)));
    const auto first = host.Onset();
    ASSERT_LT(first, Frames(.5));
    CheckSample(host, first + Frames(.75), .125f, 0);
    CheckSample(host, first + Frames(1) - 1, .125f, 0);
    CheckSample(host, first + Frames(1), 0, .25f);
    CheckSample(host, first + Frames(2) - 1, 0, .25f);
    CheckSample(host, first + Frames(2), 0, 0);
    ASSERT_NO_FATAL_FAILURE(host.CheckEnd(VN_ACTION_OUTCOME_SUCCEEDED));
}

TEST(MusicQueueHost, Case2RandomRotationAvoidsLastAndRepeatsDoNotDrawAgain) {
    Host host;
    QueueScore score{host.pack};
    auto& queue = score.Queue({score.Tone(.5, .125f, 0), score.Tone(.5, .25f, 0)});
    queue.order = m::Order::Random;
    queue.discipline = RandomDisciplineV1::Rotation;
    queue.queueLoop = {2, 0};
    queue.avoidLastN = 1;
    for (auto& row : host.pack.music.rows) row.repeat = {2, 0};
    harkentest::EngineSession session(HostConfig());
    ASSERT_EQ(VN_OK, session.InitResult());
    ASSERT_NO_FATAL_FAILURE(host.ActivateAndPlay());
    ASSERT_NO_FATAL_FAILURE(host.RenderTo(Frames(4.5)));
    const auto first = host.Onset();
    ASSERT_LT(first, Frames(.5));
    const auto a = host.pcm[first];
    ASSERT_TRUE(a == .125f || a == .25f);
    for (unsigned n = 0; n < 4; ++n) {
        const float expected = n % 2 ? .375f - a : a;
        CheckSample(host, first + Frames(n), expected, 0);
        CheckSample(host, first + Frames(n + .5), expected, 0);
        CheckSample(host, first + Frames(n + 1) - 1, expected, 0);
    }
    EXPECT_EQ(Frames(4), host.Audible());
    ASSERT_NO_FATAL_FAILURE(host.CheckEnd(VN_ACTION_OUTCOME_SUCCEEDED));
}

TEST(MusicQueueHost, Case4UnmatchedFixedSkipsInfiniteRepeatWithoutLosingNextPickup) {
    Host host;
    QueueScore score{host.pack};
    auto common = score.Tone(2, .125f, 0);
    auto zone = score.Match({score.Tone(1, .25f, 0)});
    auto& queue = score.Queue({common, zone, score.Part(2, .5, 0, 0, .375f)});
    host.pack.music.rows[queue.rows.first + 1].repeat = {0, 1};
    harkentest::EngineSession session(HostConfig());
    ASSERT_EQ(VN_OK, session.InitResult());
    ASSERT_NO_FATAL_FAILURE(host.ActivateAndPlay());
    ASSERT_NO_FATAL_FAILURE(host.RenderTo(Frames(.5)));
    ASSERT_EQ(VN_OK, Vn_SetValue(host.pack.variableId, 1));
    ASSERT_NO_FATAL_FAILURE(host.RenderTo(Frames(4.5)));
    const auto first = host.Onset();
    ASSERT_LT(first, Frames(.5));
    CheckSample(host, first + Frames(1.5) - 1, .125f, 0);
    CheckSample(host, first + Frames(1.5), .125f, .375f);
    CheckSample(host, first + Frames(2), 0, .375f);
    CheckSample(host, first + Frames(4) - 1, 0, .375f);
    CheckSample(host, first + Frames(4), 0, 0);
    ASSERT_NO_FATAL_FAILURE(host.CheckEnd(VN_ACTION_OUTCOME_SUCCEEDED));
}

TEST(MusicQueueHost, Case4AllEmptyPassEndsAnInfiniteList) {
    Host host;
    QueueScore score{host.pack};
    auto zone = score.Match({score.Tone(1, .125f, 0)});
    score.Queue({zone}).queueLoop = {0, 1};
    harkentest::EngineSession session(HostConfig());
    ASSERT_EQ(VN_OK, session.InitResult());
    ASSERT_NO_FATAL_FAILURE(host.ActivateAndPlay());
    ASSERT_NO_FATAL_FAILURE(host.RenderTo(Frames(.5)));
    ASSERT_EQ(VN_OK, Vn_SetValue(host.pack.variableId, 1));
    ASSERT_NO_FATAL_FAILURE(host.RenderTo(Frames(1.5)));
    ASSERT_EQ(VN_OK, Vn_SetValue(host.pack.variableId, 0));
    ASSERT_NO_FATAL_FAILURE(host.RenderTo(Frames(2)));
    EXPECT_EQ(Frames(1), host.Audible());
    ASSERT_NO_FATAL_FAILURE(host.CheckEnd(VN_ACTION_OUTCOME_SUCCEEDED));
}

TEST(MusicQueueHost, ShortSourceEitherDelaysTheSyncOrKeepsOnlyTheRestOfThePickup) {
    for (const auto policy : {m::Late::Postpone, m::Late::StayOnTime}) {
        SCOPED_TRACE(static_cast<int>(policy));
        Host host;
        QueueScore score{host.pack};
        auto incoming = score.Part(1, .5, 0, 0, .25f);
        auto right = host.pack.samples.begin() + Frames(1.5);
        std::fill_n(right, Frames(.25), .0625f);
        std::fill_n(right + Frames(.25), Frames(.25), .125f);
        auto& queue = score.Queue({score.Tone(.25, .125f, 0), incoming, score.Tone(.5, .375f, 0)});
        queue.rules = {0, 1};
        host.pack.music.rules.push_back({.stableRuleOrdinal = 0, .whenLate = policy});
        harkentest::EngineSession session(HostConfig());
        ASSERT_EQ(VN_OK, session.InitResult());
        ASSERT_NO_FATAL_FAILURE(host.ActivateAndPlay());
        ASSERT_NO_FATAL_FAILURE(host.RenderTo(Frames(2.5)));
        const auto first = host.Onset();
        ASSERT_LT(first, Frames(.25));
        const bool delayed = policy == m::Late::Postpone;
        const auto sync = first + Frames(delayed ? .5 : .25);
        CheckSample(host, first, .125f, delayed ? .0625f : .125f);
        CheckSample(host, first + Frames(.25) - 1, .125f, delayed ? .0625f : .125f);
        CheckSample(host, first + Frames(.25), 0, delayed ? .125f : .25f);
        CheckSample(host, sync - 1, delayed ? 0 : .125f, .125f);
        CheckSample(host, sync, 0, .25f);
        CheckSample(host, sync + Frames(1) - 1, 0, .25f);
        CheckSample(host, sync + Frames(1), .375f, 0);
        CheckSample(host, sync + Frames(1.5), 0, 0);
        ASSERT_NO_FATAL_FAILURE(host.CheckEnd(VN_ACTION_OUTCOME_SUCCEEDED));
    }
}

TEST(MusicQueueHost, ReselectingAnUnheardFixedRowReplacesItsPostExitPolicy) {
    for (const m::U32 postExit : {0u, 1u}) {
        SCOPED_TRACE(postExit);
        Host host;
        QueueScore score{host.pack};
        auto source = score.Part(1, 0, .5, .125f, 0);
        auto optional = score.Match({score.Tone(1, 0, .375f)});
        auto& queue = score.Queue({source, optional, score.Tone(1, 0, .25f)});
        queue.rules = {0, 3};
        using End = m::EndpointKind;
        host.pack.music.rules = {
            {.stableRuleOrdinal = 0, .from = {End::Child, 0}, .to = {End::Child, 1}, .postExit = 1u - postExit},
            {.stableRuleOrdinal = 1, .from = {End::Child, 0}, .to = {End::Child, 2}, .postExit = postExit},
            {.stableRuleOrdinal = 2}};
        harkentest::EngineSession session(HostConfig());
        ASSERT_EQ(VN_OK, session.InitResult());
        ASSERT_NO_FATAL_FAILURE(host.ActivateAndPlay());
        ASSERT_NO_FATAL_FAILURE(host.RenderTo(Frames(.5)));
        ASSERT_EQ(VN_OK, Vn_SetValue(host.pack.variableId, 1));
        ASSERT_NO_FATAL_FAILURE(host.RenderTo(Frames(2.5)));
        const auto first = host.Onset();
        ASSERT_LT(first, Frames(.25));
        CheckSample(host, first + Frames(1) - 1, .125f, 0);
        CheckSample(host, first + Frames(1), postExit ? .125f : 0, .25f);
        CheckSample(host, first + Frames(1.5) - 1, postExit ? .125f : 0, .25f);
        CheckSample(host, first + Frames(1.5), 0, .25f);
        CheckSample(host, first + Frames(2), 0, 0);
        ASSERT_NO_FATAL_FAILURE(host.CheckEnd(VN_ACTION_OUTCOME_SUCCEEDED));
    }
}

} // namespace
