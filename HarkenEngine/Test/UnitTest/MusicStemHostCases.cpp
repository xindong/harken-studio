#include "Common/MusicHost.h"

namespace {
using namespace harkentest::musichost;
using harkentest::ObjectId;
using Ref = PlayableRefV1;
using Kind = PlayableKindV1;

constexpr unsigned loopSeconds = 16;
constexpr unsigned loopFrames = loopSeconds * rate;
constexpr float drums = .03125f, bass = .0625f;
constexpr float tolerance = .00001f;
constexpr m::I64 ticksPerSecond = 1920;
constexpr m::I64 nsPerSecond = 1'000'000'000;
constexpr m::Fade shortFade{.enabled = 1, .durationNs = 200'000'000};
constexpr m::Endpoint none{m::EndpointKind::None};

// The sign names the version. The level encodes the source second, independent of mix time.
float Marker(unsigned second, bool high = false) {
    return (high ? -1.f : 1.f) * (32.f + second) / 256.f;
}

struct Score {
    Fixture& f;
    m::MusicProgramStorage& music;
    unsigned next = 11000;

    explicit Score(Fixture& pack, float initial = 0) : f(pack), music(pack.music) {
        f.variable = harkentest::MakeVariableDefinition(f.variableId, VariableKindV1::Smooth, 0, 3, initial);
    }

    Ref Sound(std::vector<float> planar) {
        return f.AddSound(f.samples.empty() ? f.soundId : ObjectId(next++), std::move(planar));
    }

    Ref Marked(bool high, bool right = false) {
        auto data = Fixture::Stereo(loopFrames, 0, 0);
        auto plane = data.begin() + (right ? loopFrames : 0);
        for (unsigned i = 0; i < loopSeconds; ++i)
            std::fill_n(plane + i * rate, rate, Marker(i, high));
        return Sound(std::move(data));
    }

    Ref Node(Kind kind, m::U32 detail, std::initializer_list<Ref> children) {
        const auto self = f.AddProperty(kind, ObjectId(next++));
        auto& node = music.nodes.emplace_back();
        node.self = self;
        node.detail = detail;
        node.children.first = static_cast<m::U32>(music.children.size());
        for (const auto& child : children) {
            const auto ordinal = node.children.count++;
            music.children.push_back({ordinal, child});
            if (kind == Kind::Container) f.AddOccurrence(self, child, ordinal);
            for (auto& n : music.nodes)
                if (n.self.stableId == child.stableId) n.parent = self.stableId;
        }
        return self;
    }

    struct Span { unsigned first, seconds; };
    Ref Track(Ref child, std::initializer_list<Span> spans = {{0, loopSeconds}}, bool stem = true) {
        const auto self = Node(Kind::Track, static_cast<m::U32>(music.tracks.size()), {child});
        auto& track = music.tracks.emplace_back();
        const auto units = stem ? ticksPerSecond : nsPerSecond;
        if (!stem) {
            track.ownBounds = static_cast<m::U32>(music.trackBounds.size());
            music.trackBounds.push_back({0, loopSeconds * units, loopSeconds * units});
        }
        track.clips.first = static_cast<m::U32>(music.clips.size());
        for (const auto span : spans) {
            const auto ordinal = track.clips.count++;
            f.AddOccurrence(self, child, ordinal);
            const auto id = ObjectId(next++);
            music.clips.push_back({id, id.high, id.low, ordinal, ordinal, 0,
                                   span.first * units, span.seconds * units});
        }
        return self;
    }

    Ref Segment(std::initializer_list<Ref> stems, unsigned seconds = loopSeconds) {
        const auto index = static_cast<m::U32>(music.segments.size());
        music.segments.push_back({{0, seconds * ticksPerSecond, seconds * ticksPerSecond}, {}});
        return Node(Kind::Segment, index, stems);
    }

    Ref Repeat(Ref part) {
        const auto index = static_cast<m::U32>(music.containers.size());
        auto& c = music.containers.emplace_back();
        c.mode = m::Mode::Queue;
        c.rows = {static_cast<m::U32>(music.rows.size()), 1};
        music.rows.push_back({0, 0, 0, 0});
        music.rows.back().repeat = {0, 1};
        return Node(Kind::Container, index, {part});
    }

    Ref Match(Ref low, Ref high, std::initializer_list<m::Rule> rules) {
        const auto index = static_cast<m::U32>(music.containers.size());
        auto& c = music.containers.emplace_back();
        c.mode = m::Mode::Match;
        c.response = m::Response::Live;
        c.axes = {static_cast<m::U32>(music.axes.size()), 1};
        music.axes.push_back({0, 0, f.variableId});
        c.rows = {static_cast<m::U32>(music.rows.size()), 3};
        for (m::U32 i = 0; i < 3; ++i) {
            const auto child = i == 2 ? m::absent : i;
            music.rows.push_back({i, i, child, child});
            music.rows.back().conditions = {static_cast<m::U32>(music.matchCells.size()), 1};
            music.matchCells.push_back({DiscreteCellKindV1::Exact, static_cast<std::int32_t>(i)});
        }
        c.rules = {static_cast<m::U32>(music.rules.size()), static_cast<m::U32>(rules.size())};
        music.rules.insert(music.rules.end(), rules);
        return Node(Kind::Container, index, {low, high});
    }

    Ref Battle(Ref lead) {
        const auto drumTrack = Track(Sound(Fixture::Stereo(loopFrames, drums, 0)));
        const auto bassTrack = Track(Sound(Fixture::Stereo(loopFrames, bass, 0)));
        return Segment({drumTrack, bassTrack, lead});
    }

    void BattleLoop(bool gaps = false) {
        const auto low = Track(Marked(false, true));
        const auto high = gaps ? Track(Marked(true, true), {{0, 4}, {8, 4}}) : Track(Marked(true, true));
        const auto lead = Match(low, high, {
            {.stableRuleOrdinal = 1, .exitAt = m::ExitAt::NextBeat, .enterAt = m::EnterAt::SamePosition,
             .fadeOut = shortFade, .fadeIn = shortFade},
            {.stableRuleOrdinal = 2, .to = none, .exitAt = m::ExitAt::NextMeasure, .fadeOut = shortFade},
            {.stableRuleOrdinal = 3, .from = none, .exitAt = m::ExitAt::NextMeasure,
             .enterAt = m::EnterAt::SamePosition, .fadeIn = shortFade}
        });
        f.rootId = Repeat(Battle(lead)).stableId;
    }

    void Cutscene() {
        const auto calm = Repeat(Segment({Track(Marked(false))}));
        const auto tense = Repeat(Segment({Track(Marked(true))}));
        const auto cue = Match(calm, tense, {
            {.stableRuleOrdinal = 1, .exitAt = m::ExitAt::NextMeasure},
            {.stableRuleOrdinal = 2, .to = none, .exitAt = m::ExitAt::NextMeasure,
             .fadeOut = {.enabled = 1, .durationNs = 2'000'000'000}}
        });
        f.rootId = Segment({Track(cue, {{5, 40}})}, 48).stableId;
    }
};

void Change(Host& host, std::size_t frame, float value) {
    ASSERT_NO_FATAL_FAILURE(host.RenderTo(frame));
    ASSERT_EQ(VN_OK, Vn_SetValue(host.pack.variableId, value));
}

void CheckBed(const Host& host, std::size_t onset, std::size_t until) {
    ASSERT_LE(until, host.pcm.size());
    const auto end = host.pcm.begin() + until;
    const auto firstMismatch = std::find_if(host.pcm.begin() + onset, end, [](float value) {
        return std::abs(value - (drums + bass)) > tolerance;
    });
    EXPECT_EQ(end, firstMismatch) << "Backing changed at " << firstMismatch - host.pcm.begin() - onset;
}

TEST(MusicStemHost, Case15BeatSwitchBarMuteAndResumeKeepBackingAndLeadPhase) {
    Host host;
    Score(host.pack).BattleLoop();
    harkentest::EngineSession session(HostConfig());
    ASSERT_EQ(VN_OK, session.InitResult());
    ASSERT_NE(nullptr, harken::detail::ActiveEngine());
    ASSERT_NO_FATAL_FAILURE(host.ActivateAndPlay());
    ASSERT_NO_FATAL_FAILURE(host.Render(20));
    const auto at = host.Onset();
    ASSERT_LT(at, host.pcm.size());
    ASSERT_NO_FATAL_FAILURE(Change(host, at + 19 * rate / 4, 1));
    ASSERT_NO_FATAL_FAILURE(Change(host, at + 9 * rate, 2));
    ASSERT_NO_FATAL_FAILURE(Change(host, at + 25 * rate / 2, 1));
    ASSERT_NO_FATAL_FAILURE(Change(host, at + 29 * rate / 2, 0));
    ASSERT_NO_FATAL_FAILURE(host.RenderTo(at + 17 * rate));
    CheckBed(host, at, at + 17 * rate);
    const auto* lead = host.right.data() + at;
    EXPECT_NEAR(Marker(4), lead[5 * rate - 1], tolerance);
    EXPECT_NEAR(Marker(5), lead[5 * rate], tolerance);
    EXPECT_NEAR(0.f, lead[5 * rate + rate / 10], tolerance);
    EXPECT_NEAR(Marker(5, true), lead[5 * rate + rate / 5], tolerance);
    EXPECT_NEAR(Marker(9, true), lead[10 * rate - 1], tolerance);
    EXPECT_NEAR(Marker(10, true) * .5f, lead[10 * rate + rate / 10], tolerance);
    EXPECT_NEAR(0.f, lead[10 * rate + rate / 5], tolerance);
    EXPECT_NEAR(0.f, lead[14 * rate - 1], tolerance);
    EXPECT_NEAR(Marker(14, true) * .5f, lead[14 * rate + rate / 10], tolerance);
    EXPECT_NEAR(Marker(14, true), lead[15 * rate - 1], tolerance);
    EXPECT_NEAR(Marker(15), lead[15 * rate + rate / 5], tolerance);
    EXPECT_NEAR(Marker(0), lead[loopFrames], tolerance);
    host.Stop();
}

TEST(MusicStemHost, Case15EnteringAGapLeavesLaterClipsAndNextIterationIntact) {
    Host host;
    Score(host.pack).BattleLoop(true);
    harkentest::EngineSession session(HostConfig());
    ASSERT_EQ(VN_OK, session.InitResult());
    ASSERT_NE(nullptr, harken::detail::ActiveEngine());
    ASSERT_NO_FATAL_FAILURE(host.ActivateAndPlay());
    ASSERT_NO_FATAL_FAILURE(host.Render(20));
    const auto at = host.Onset();
    ASSERT_LT(at, host.pcm.size());
    ASSERT_NO_FATAL_FAILURE(Change(host, at + 19 * rate / 4, 1));
    ASSERT_NO_FATAL_FAILURE(host.RenderTo(at + 17 * rate));
    CheckBed(host, at, at + 17 * rate);
    const auto* lead = host.right.data() + at;
    EXPECT_NEAR(Marker(4), lead[5 * rate - 1], tolerance);
    EXPECT_NEAR(0.f, lead[5 * rate + rate / 5], tolerance);
    EXPECT_NEAR(0.f, lead[8 * rate - 1], tolerance);
    EXPECT_NEAR(Marker(0, true), lead[8 * rate], tolerance);
    EXPECT_NEAR(Marker(3, true), lead[12 * rate - 1], tolerance);
    EXPECT_NEAR(0.f, lead[12 * rate], tolerance);
    EXPECT_NEAR(0.f, lead[loopFrames - 1], tolerance);
    EXPECT_NEAR(Marker(0, true), lead[loopFrames], tolerance);
    host.Stop();
}

TEST(MusicStemHost, Case16CutsceneFollowsTheInnerClockAndFadesBeforeTheClipBoundary) {
    Host host;
    Score(host.pack).Cutscene();
    harkentest::EngineSession session(HostConfig());
    ASSERT_EQ(VN_OK, session.InitResult());
    ASSERT_NE(nullptr, harken::detail::ActiveEngine());
    ASSERT_NO_FATAL_FAILURE(host.ActivateAndPlay());
    ASSERT_NO_FATAL_FAILURE(host.RenderTo(5 * rate + 20 * block));
    const auto music = host.Onset();
    ASSERT_GE(music, 5 * rate);
    ASSERT_LT(music, host.pcm.size());
    const auto at = music - 5 * rate;
    ASSERT_NO_FATAL_FAILURE(Change(host, at + 20 * rate, 1));
    ASSERT_NO_FATAL_FAILURE(Change(host, at + 40 * rate, 2));
    ASSERT_NO_FATAL_FAILURE(host.RenderTo(at + 49 * rate));
    const auto* cue = host.pcm.data() + at;
    EXPECT_NEAR(Marker(0), cue[5 * rate], tolerance);
    EXPECT_NEAR(Marker(15), cue[21 * rate - 1], tolerance);
    EXPECT_NEAR(Marker(0, true), cue[21 * rate], tolerance);
    EXPECT_NEAR(Marker(15, true), cue[37 * rate - 1], tolerance);
    EXPECT_NEAR(Marker(0, true), cue[37 * rate], tolerance);
    EXPECT_NEAR(Marker(4, true), cue[41 * rate], tolerance);
    EXPECT_NEAR(Marker(5, true) * .5f, cue[42 * rate], tolerance);
    EXPECT_EQ(host.pcm.size(), host.Onset(at + 43 * rate));
    host.CheckEnd(VN_ACTION_OUTCOME_SUCCEEDED);
}

TEST(MusicStemHost, Case16StoppingTheOuterTimelineDiscardsItsPendingSwitch) {
    Host host;
    Score(host.pack).Cutscene();
    harkentest::EngineSession session(HostConfig());
    ASSERT_EQ(VN_OK, session.InitResult());
    ASSERT_NE(nullptr, harken::detail::ActiveEngine());
    ASSERT_NO_FATAL_FAILURE(host.ActivateAndPlay());
    ASSERT_NO_FATAL_FAILURE(host.RenderTo(5 * rate + 20 * block));
    const auto music = host.Onset();
    ASSERT_LT(music, host.pcm.size());
    ASSERT_NO_FATAL_FAILURE(Change(host, music + rate, 1));
    ASSERT_NO_FATAL_FAILURE(host.Render(12));
    EXPECT_NEAR(Marker(1), host.pcm.back(), tolerance);
    ASSERT_NO_FATAL_FAILURE(host.Stop());
    const auto stopped = host.pcm.size();
    ASSERT_NO_FATAL_FAILURE(host.RenderTo(music + 3 * rate));
    EXPECT_EQ(host.pcm.size(), host.Onset(stopped));
}

TEST(MusicStemHost, Case18OneStoredRuleFollowsTheCurrentParentAndKeepsNone) {
    enum class Layout { Sounds, InsideBattle, OutsideTracks };
    for (const auto layout : {Layout::Sounds, Layout::InsideBattle, Layout::OutsideTracks}) {
        SCOPED_TRACE(static_cast<int>(layout));
        const bool stem = layout == Layout::InsideBattle;
        Host host;
        Score score(host.pack);
        const auto voice = [&](bool high) {
            const auto sound = score.Marked(high, stem);
            return layout == Layout::Sounds ? sound : score.Track(sound, {{0, loopSeconds}}, stem);
        };
        const auto low = voice(false);
        const auto high = voice(true);
        const auto lead = score.Match(low, high, {
            {.stableRuleOrdinal = 1, .exitAt = m::ExitAt::NextMeasure, .enterAt = m::EnterAt::EntryPoint},
            {.stableRuleOrdinal = 2, .to = none, .exitAt = m::ExitAt::NextMeasure, .fadeOut = shortFade}
        });
        host.pack.rootId = (stem ? score.Battle(lead) : lead).stableId;
        harkentest::EngineSession session(HostConfig());
        ASSERT_EQ(VN_OK, session.InitResult());
        ASSERT_NE(nullptr, harken::detail::ActiveEngine());
        ASSERT_NO_FATAL_FAILURE(host.ActivateAndPlay());
        ASSERT_NO_FATAL_FAILURE(host.Render(20));
        const auto at = host.Onset();
        ASSERT_LT(at, host.pcm.size());
        ASSERT_NO_FATAL_FAILURE(Change(host, at + 19 * rate / 4, 1));
        const auto switchRequest = host.pcm.size() - at;
        ASSERT_NO_FATAL_FAILURE(Change(host, at + 13 * rate / 2, 2));
        const auto fadeRequest = host.pcm.size() - at;
        ASSERT_NO_FATAL_FAILURE(host.RenderTo(at + 9 * rate));
        const auto* output = (stem ? host.right : host.pcm).data() + at;
        EXPECT_NEAR(Marker(4), output[19 * rate / 4 - 1], tolerance);
        if (stem) {
            CheckBed(host, at, at + 9 * rate);
            EXPECT_NEAR(Marker(5), output[6 * rate - 1], tolerance);
            EXPECT_NEAR(Marker(6, true), output[6 * rate], tolerance);
            EXPECT_NEAR(Marker(7, true), output[8 * rate - 1], tolerance);
            EXPECT_NEAR(Marker(8, true) * .5f, output[8 * rate + rate / 10], tolerance);
            EXPECT_NEAR(0.f, output[8 * rate + rate / 5], tolerance);
        } else {
            // The next update makes the decision after one rendered block.
            const auto latency = (1u + session.Engine()->timelinePool.PublishLeadQuanta()) * block;
            const auto change = switchRequest + latency;
            const auto fade = fadeRequest + latency;
            ASSERT_LT(fade + rate / 5, 9 * rate);
            EXPECT_NEAR(Marker(4), output[change - 1], tolerance);
            EXPECT_NEAR(Marker(0, true), output[change], tolerance);
            EXPECT_NEAR(Marker(1, true), output[fade], tolerance);
            EXPECT_NEAR(Marker(1, true) * .5f, output[fade + rate / 10], tolerance);
            EXPECT_NEAR(0.f, output[fade + rate / 5], tolerance);
            EXPECT_NEAR(Marker(0, true), output[5 * rate], tolerance);
            EXPECT_NEAR(Marker(1, true), output[13 * rate / 2 - 1], tolerance);
            EXPECT_EQ(host.pcm.size(), host.Onset(at + 7 * rate));
        }
        host.Stop();
    }
}

TEST(MusicStemHost, Case16SeekIntoTheSecondIterationRetainsSourcePhaseAndCutsAtClipEnd) {
    Host host;
    Score(host.pack, 1).Cutscene();
    harkentest::EngineSession session(HostConfig());
    ASSERT_EQ(VN_OK, session.InitResult());
    ASSERT_NE(nullptr, harken::detail::ActiveEngine());
    ASSERT_NO_FATAL_FAILURE(host.ActivateAndPlay());
    ASSERT_NO_FATAL_FAILURE(host.RenderTo(6 * rate));
    ASSERT_LT(host.Onset(), host.pcm.size());
    EXPECT_NEAR(Marker(0, true), host.pcm.back(), tolerance);

    VnMusicActionControlV1 ctrl{};
    ctrl.structSize = sizeof(ctrl);
    ctrl.firing = host.firing;
    ctrl.command = VN_MUSIC_ACTION_SEEK;
    ctrl.positionFrame = 30u * rate;
    VnMusicActionStatusV1 status{};
    status.structSize = sizeof(status);
    ASSERT_EQ(VN_OK, Vn_ControlMusicAction(&ctrl, &status));
    const auto at = status.effectiveMixFrame;
    ASSERT_GE(at, host.pcm.size());
    ASSERT_LT(at, host.pcm.size() + rate);
    ASSERT_NO_FATAL_FAILURE(host.RenderTo(at + 19 * rate));
    const auto* cue = host.pcm.data() + at;
    EXPECT_NEAR(Marker(9, true), cue[0], tolerance);
    EXPECT_NEAR(Marker(15, true), cue[7 * rate - 1], tolerance);
    EXPECT_NEAR(Marker(0, true), cue[7 * rate], tolerance);
    EXPECT_NEAR(Marker(7, true), cue[15 * rate - 1], tolerance);
    EXPECT_EQ(host.pcm.size(), host.Onset(at + 15 * rate));
    host.CheckEnd(VN_ACTION_OUTCOME_SUCCEEDED);
}

TEST(MusicStemHost, Case15EmptyTrackUsesItsOwnRuleAndAnUnmatchedValueUsesNone) {
    for (const bool empty : {true, false}) {
        SCOPED_TRACE(empty);
        Host host;
        Score s(host.pack);
        const auto low = s.Track(s.Marked(false, true));
        const auto index = static_cast<m::U32>(s.music.tracks.size());
        s.music.tracks.emplace_back();
        const auto off = s.Node(Kind::Track, index, {});
        const auto lead = s.Match(low, off, {
            {.stableRuleOrdinal = 2, .to = {m::EndpointKind::Child, 1}, .exitAt = m::ExitAt::NextMeasure,
             .enterAt = m::EnterAt::SamePosition},
            {.stableRuleOrdinal = 1, .exitAt = m::ExitAt::NextBeat, .enterAt = m::EnterAt::SamePosition}
        });
        host.pack.rootId = s.Battle(lead).stableId;
        harkentest::EngineSession session(HostConfig());
        ASSERT_EQ(VN_OK, session.InitResult());
        ASSERT_NO_FATAL_FAILURE(host.ActivateAndPlay());
        ASSERT_NO_FATAL_FAILURE(host.Render(24));
        const auto start = host.Onset();
        ASSERT_LT(start, host.pcm.size());
        ASSERT_NO_FATAL_FAILURE(Change(host, start + rate * 3 / 4, empty ? 1.f : 3.f));
        ASSERT_NO_FATAL_FAILURE(host.RenderTo(start + 3 * rate));
        const auto end = start + (empty ? 2u : 1u) * rate;
        EXPECT_FLOAT_EQ(Marker(empty ? 1 : 0), host.right[end - 1]);
        EXPECT_FLOAT_EQ(0, host.right[end]);
        CheckBed(host, start, host.pcm.size());
        host.Stop();
    }
}

TEST(MusicStemHost, Case15ChangingAtExitLeavesOnlyThePerformedTails) {
    Host host;
    Score s(host.pack);
    const auto part = [&](float body, float tail) {
        auto data = Fixture::Stereo(18 * rate, 0, body);
        std::fill_n(data.end() - 2 * rate, 2 * rate, tail);
        return s.Track(s.Sound(std::move(data)), {{0, 18}});
    };
    const auto low = part(.125f, .0625f);
    const auto high = part(-.25f, -.125f);
    const auto lead = s.Match(low, high, {
        {.stableRuleOrdinal = 1, .exitAt = m::ExitAt::ExitPoint, .enterAt = m::EnterAt::SamePosition}
    });
    const auto song = s.Battle(lead);
    s.music.segments.front().ticks.contentEnd = 18 * ticksPerSecond;
    host.pack.rootId = s.Repeat(song).stableId;
    harkentest::EngineSession session(HostConfig());
    ASSERT_EQ(VN_OK, session.InitResult());
    ASSERT_NO_FATAL_FAILURE(host.ActivateAndPlay());
    ASSERT_NO_FATAL_FAILURE(host.Render(24));
    const auto start = host.Onset();
    ASSERT_LT(start, host.pcm.size());
    ASSERT_NO_FATAL_FAILURE(Change(host, start + 4 * rate, 1));
    ASSERT_NO_FATAL_FAILURE(host.RenderTo(start + 19 * rate));
    EXPECT_FLOAT_EQ(.125f, host.right[start + loopFrames - 1]);
    EXPECT_FLOAT_EQ(-.25f + .0625f, host.right[start + loopFrames]);
    EXPECT_FLOAT_EQ(-.25f + .0625f, host.right[start + 18 * rate - 1]);
    EXPECT_FLOAT_EQ(-.25f, host.right[start + 18 * rate]);
    CheckBed(host, start, host.pcm.size());
    host.Stop();
}

TEST(MusicStemHost, Case15LateEntryIntoASequenceOrRandomPhraseKeepsTheBeatAndRestartsNextPass) {
    for (const bool random : {false, true}) {
        SCOPED_TRACE(random);
        Host host;
        Score s(host.pack);
        const auto phrase = [&](bool high) {
            auto data = Fixture::Stereo(8 * rate, 0, 0);
            for (unsigned i = 0; i < 8; ++i)
                std::fill_n(data.begin() + (8 + i) * rate, rate, Marker(i, high));
            return s.Sound(std::move(data));
        };
        const auto a = phrase(false);
        const auto b = phrase(true);
        auto& queue = s.music.containers.emplace_back();
        queue.mode = m::Mode::Queue;
        queue.order = random ? m::Order::Random : m::Order::Sequence;
        queue.avoidLastN = random ? 1u : 0u;
        queue.rows = {0, 2};
        s.music.rows = {{0, 0, 0, 0}, {1, 1, 1, 1}};
        const auto lyrics = s.Node(Kind::Container, 0, {a, b});
        const auto low = s.Track(s.Sound(Fixture::Stereo(loopFrames, 0, .0625f)));
        const auto high = s.Track(lyrics);
        const auto lead = s.Match(low, high, {});
        host.pack.rootId = s.Repeat(s.Battle(lead)).stableId;
        harkentest::EngineSession session(HostConfig());
        ASSERT_EQ(VN_OK, session.InitResult());
        ASSERT_NO_FATAL_FAILURE(host.ActivateAndPlay());
        ASSERT_NO_FATAL_FAILURE(host.Render(24));
        const auto start = host.Onset();
        ASSERT_LT(start, host.pcm.size());
        ASSERT_NO_FATAL_FAILURE(Change(host, start + 39 * rate / 4, 1));
        ASSERT_NO_FATAL_FAILURE(host.RenderTo(start + 25 * rate));
        const auto cue = host.right.data() + start;
        EXPECT_FLOAT_EQ(.0625f, cue[10 * rate - 1]);
        const bool second = random ? cue[10 * rate] < 0 : true;
        EXPECT_FLOAT_EQ(Marker(2, second), cue[10 * rate]);
        EXPECT_FLOAT_EQ(Marker(7, second), cue[16 * rate - 1]);
        const bool first = random && cue[16 * rate] < 0;
        EXPECT_FLOAT_EQ(Marker(0, first), cue[16 * rate]);
        EXPECT_FLOAT_EQ(Marker(7, first), cue[24 * rate - 1]);
        EXPECT_FLOAT_EQ(Marker(0, !first), cue[24 * rate]);
        CheckBed(host, start, host.pcm.size());
        host.Stop();
    }
}

TEST(MusicStemHost, Case16SeekingDoesNotFreezeSubsequentMoodChanges) {
    Host host;
    Score(host.pack, 1).Cutscene();
    harkentest::EngineSession session(HostConfig());
    ASSERT_EQ(VN_OK, session.InitResult());
    ASSERT_NO_FATAL_FAILURE(host.ActivateAndPlay());
    ASSERT_NO_FATAL_FAILURE(host.RenderTo(6 * rate));
    VnMusicActionControlV1 ctrl{sizeof(ctrl)};
    ctrl.firing = host.firing;
    ctrl.command = VN_MUSIC_ACTION_SEEK;
    ctrl.positionFrame = 30 * rate;
    VnMusicActionStatusV1 status{sizeof(status)};
    ASSERT_EQ(VN_OK, Vn_ControlMusicAction(&ctrl, &status));
    const auto at = status.effectiveMixFrame;
    ASSERT_NO_FATAL_FAILURE(Change(host, at + rate / 4, 0));
    ASSERT_NO_FATAL_FAILURE(host.RenderTo(at + 19 * rate));
    EXPECT_FLOAT_EQ(Marker(9, true), host.pcm[at]);
    EXPECT_FLOAT_EQ(Marker(9, true), host.pcm[at + rate - 1]);
    EXPECT_FLOAT_EQ(Marker(0), host.pcm[at + rate]);
    EXPECT_FLOAT_EQ(Marker(13), host.pcm[at + 15 * rate - 1]);
    EXPECT_EQ(host.pcm.size(), host.Onset(at + 15 * rate));
    host.CheckEnd(VN_ACTION_OUTCOME_SUCCEEDED);
}

TEST(MusicStemHost, Case16PendingOuterExitDoesNotLockTheMusicInsideAClip) {
    Host host;
    auto& f = host.pack;
    Score s(f);
    s.Cutscene();
    const auto cutscene = f.music.nodes.back().self;
    const auto after = s.Sound(Fixture::Stereo(3 * rate, 0, .25f));
    f.rootId = s.Match(cutscene, after, {}).stableId;
    const auto state = ObjectId(16901);
    f.variables.push_back(harkentest::MakeVariableDefinition(state, VariableKindV1::Smooth, 0, 3, 0));
    f.music.axes.back().variable = state;
    harkentest::EngineSession session(HostConfig());
    ASSERT_EQ(VN_OK, session.InitResult());
    ASSERT_NO_FATAL_FAILURE(host.ActivateAndPlay());
    ASSERT_NO_FATAL_FAILURE(host.RenderTo(6 * rate));
    ASSERT_LT(host.Onset(), host.pcm.size());
    ASSERT_GE(host.Onset(), 5 * rate);
    const auto start = host.Onset() - 5 * rate;
    ASSERT_NO_FATAL_FAILURE(host.RenderTo(start + 30 * rate));
    ASSERT_EQ(VN_OK, Vn_SetValue(state, 1));
    ASSERT_NO_FATAL_FAILURE(Change(host, start + 35 * rate, 1));
    ASSERT_NO_FATAL_FAILURE(host.RenderTo(start + 49 * rate));
    EXPECT_FLOAT_EQ(Marker(15), host.pcm[start + 37 * rate - 1]);
    EXPECT_FLOAT_EQ(Marker(0, true), host.pcm[start + 37 * rate]);
    EXPECT_FLOAT_EQ(Marker(7, true), host.pcm[start + 45 * rate - 1]);
    EXPECT_FLOAT_EQ(0, host.pcm[start + 45 * rate]);
    EXPECT_FLOAT_EQ(0, host.right[start + 48 * rate - 1]);
    EXPECT_FLOAT_EQ(.25f, host.right[start + 48 * rate]);
    host.Stop();
}
} // namespace
