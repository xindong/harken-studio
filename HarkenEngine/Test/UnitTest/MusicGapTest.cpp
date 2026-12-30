#include "Common/MusicScore.h"
#include "Common/MusicStreamSource.h"

namespace {
using namespace harkentest::musichost;

void QueueFade(bool stream, bool match, bool nested) {
    Host host;
    ScoreBuilder score(host.pack);
    const auto first = nested ? score.Group({score.Sound(.5, .125f, 0), score.Sound(.5, .125f, 0),
        score.Sound(.5, .125f, 0), score.Sound(.5, .125f, 0)}, {}, {}) : score.Part(.125f, 0, 2);
    const auto second = score.Part(0, .25f, 2);
    const auto duration = nested ? 1500000000 : 500000000;
    const m::Fade fade{.enabled = 1, .offsetNs = -duration, .durationNs = static_cast<m::U64>(duration)};
    const auto queue = score.Group({first, second}, {}, {{.fadeOut = fade}});
    host.pack.rootId = (match ? score.Group({queue}, host.pack.variableId, {}) : queue).stableId;
    host.pack.streamed = stream;
    for (auto& item : host.pack.additionalMedia) item.stream = stream;
    ASSERT_TRUE(host.pack.Build());
    PackBytes init{host.pack.init}, content{host.pack.content};
    harkentest::EngineSession session(HostConfig());
    ASSERT_EQ(VN_OK, session.InitResult());
    ASSERT_NO_FATAL_FAILURE(ActivateFromBytes(host, init, content));
    ASSERT_NO_FATAL_FAILURE(host.Render(800, stream));
    const auto start = host.Onset();
    Sample(host, start + frame(nested ? 1.25 : 1.75), .0625f, 0);
    Sample(host, start + frame(2), 0, .25f);
    Sample(host, start + frame(2.25), 0, .25f);
    if (nested) Sample(host, start + frame(.75), .125f * 5 / 6, 0);
    if (match) {
        ASSERT_NO_FATAL_FAILURE(host.Stop());
    } else {
        ASSERT_NO_FATAL_FAILURE(host.CheckEnd(VN_ACTION_OUTCOME_SUCCEEDED));
    }
}

TEST(MusicGaps, QueueFadesEarlyWhenStreamed) { QueueFade(true, false, false); }
TEST(MusicGaps, QueueFadesEarlyUnderAMatch) { QueueFade(false, true, false); }
TEST(MusicGaps, StreamedNestedListUnderAMatch) { QueueFade(true, true, true); }
TEST(MusicGaps, NestedListFadesEarly) { QueueFade(false, false, true); }
TEST(MusicGaps, NestedListFadesEarlyUnderAMatch) { QueueFade(false, true, true); }

TEST(MusicGaps, ThreeStreamedHandoffsInBlendClampFadeToEachRowStart) {
    Host host;
    ScoreBuilder score(host.pack);
    const auto first = score.Part(.125f, 0, 2);
    const auto second = score.Part(0, .25f, 2);
    const auto third = score.Part(.125f, 0, 2);
    const auto fourth = score.Part(0, .25f, 2);
    const m::Fade fade{.enabled = 1, .offsetNs = -3000000000LL, .durationNs = 2000000000};
    const auto queue = score.Group({first, second, third, fourth}, {}, {{.fadeOut = fade}});
    host.pack.rootId = score.Group({queue}, host.pack.variableId, {}).stableId;
    score.music.containers.back().mode = m::Mode::Blend;
    score.music.matchCells.clear();
    score.music.blendCells.emplace_back();
    host.pack.streamed = true;
    for (auto& item : host.pack.additionalMedia) item.stream = true;
    ASSERT_TRUE(host.pack.Build());
    PackBytes init{host.pack.init}, content{host.pack.content};
    harkentest::EngineSession session(HostConfig());
    ASSERT_EQ(VN_OK, session.InitResult());
    ASSERT_NO_FATAL_FAILURE(ActivateFromBytes(host, init, content));
    ASSERT_NO_FATAL_FAILURE(host.Render(1400, true));
    const auto start = host.Onset();
    for (unsigned i = 0; i < 4; ++i) {
        const auto at = start + frame(i * 2);
        const float left = i % 2 ? 0 : .125f;
        const float right = i % 2 ? .25f : 0;
        Sample(host, at, left, right);
        Sample(host, at + frame(1), left * .5f, right * .5f);
    }
    ASSERT_NO_FATAL_FAILURE(host.Stop());
}

TEST(MusicGaps, AWriteBeforeTheFadeChangesTheNestedQueueHandoff) {
    Host host;
    ScoreBuilder score(host.pack, true);
    const auto inner = score.Group({score.Sound(.2, .125f, 0)}, {}, {});
    score.music.rows.back().repeat.total = 10;
    const auto match = score.Group({score.Sound(1, 0, .25f)}, host.pack.variableId, {});
    score.music.containers.back().response = m::Response::Fixed;
    const m::Fade fade{.enabled = 1, .offsetNs = -1500000000, .durationNs = 1500000000};
    host.pack.rootId = score.Group({inner, match, score.Sound(1, .375f, 0)}, {},
        {{.from = firstChild, .to = secondChild, .fadeOut = fade}, {}}).stableId;
    harkentest::EngineSession session(HostConfig());
    ASSERT_NO_FATAL_FAILURE(host.ActivateAndPlay());
    ASSERT_NO_FATAL_FAILURE(host.Render(16));
    const auto start = host.Onset();
    ASSERT_NO_FATAL_FAILURE(WriteAt(host, start + frame(.125), host.pack.variableId, 0));
    ASSERT_NO_FATAL_FAILURE(host.RenderTo(start + frame(4.25)));
    Sample(host, start + frame(.25), .125f, 0);
    Sample(host, start + frame(1.25), .0625f, 0);
    Sample(host, start + frame(2), 0, .25f);
    Sample(host, start + frame(3), .375f, 0);
    ASSERT_NO_FATAL_FAILURE(host.CheckEnd(VN_ACTION_OUTCOME_SUCCEEDED));
}

TEST(MusicGaps, EmptyRepeatHandsOffToTheNextAudibleRow) {
    Host host;
    ScoreBuilder score(host.pack);
    const auto inner = score.Group({score.Sound(.2, .125f, 0)}, {}, {});
    score.music.rows.back().repeat.total = 10;
    const auto empty = score.Part(0, 0, 1);
    score.music.segments.back().ticks.exit = 0;
    const auto single = score.Group({inner, empty}, {}, {});
    score.music.containers.back().mode = m::Mode::Single;
    score.music.containers.back().sequenceEnd = harken::SequenceEndPolicyV1::StopAtEnd;
    const m::Fade fade{.enabled = 1, .offsetNs = -1500000000, .durationNs = 1500000000};
    host.pack.rootId = score.Group({single, score.Sound(1, 0, .25f)}, {},
        {{.from = firstChild, .to = secondChild, .fadeOut = fade}, {}}).stableId;
    score.music.rows[score.music.containers.back().rows.first].repeat.total = 2;
    harkentest::EngineSession session(HostConfig());
    ASSERT_NO_FATAL_FAILURE(host.ActivateAndPlay());
    ASSERT_NO_FATAL_FAILURE(host.Render(640));
    const auto start = host.Onset();
    Sample(host, start + frame(.25), .125f, 0);
    Sample(host, start + frame(1.25), .0625f, 0);
    Sample(host, start + frame(2), 0, .25f);
    ASSERT_NO_FATAL_FAILURE(host.CheckEnd(VN_ACTION_OUTCOME_SUCCEEDED));
}

void TwoParts(bool loop) {
    Host host;
    ScoreBuilder score(host.pack);
    auto& msc = score.music;
    auto track = [&](float a, float b) {
        const auto sound = score.Sound(4, a, b);
        const auto i = static_cast<m::U32>(msc.tracks.size());
        msc.clips.push_back({ObjectId(score.serial++), 7, 9 + i, 0, 0, 0, 0, 7680});
        msc.tracks.push_back({m::absent, {i, 1}});
        return score.Add(Kind::Track, i, {sound});
    };
    const auto left = score.Group({track(.125f, 0)}, host.pack.variableId, {});
    const auto right = score.Group({track(0, .25f), track(0, .375f)}, score.inner, {});
    msc.segments.push_back({{0, 7680, 7680}, {}});
    const auto seg = score.Add(Kind::Segment, 0, {left, right});
    host.pack.rootId = (loop ? score.Loop(seg) : seg).stableId;
    harkentest::EngineSession session(HostConfig());
    ASSERT_EQ(VN_OK, session.InitResult());
    ASSERT_NO_FATAL_FAILURE(host.ActivateAndPlay());
    ASSERT_NO_FATAL_FAILURE(host.Render(16));
    const auto start = host.Onset();
    WriteAt(host, start + frame(1), host.pack.variableId, 1);
    WriteAt(host, start + frame(1.25), score.inner, 1);
    WriteAt(host, start + frame(1.75), score.inner, 0);
    host.RenderTo(start + frame(loop ? 6 : 3.5));
    Sample(host, start + frame(.5), .125f, .25f);
    Sample(host, start + frame(1.8), 0, .375f);
    Sample(host, start + frame(3), 0, .25f);
    if (loop) Sample(host, start + frame(5), 0, .25f);
    ASSERT_NO_FATAL_FAILURE(host.Stop());
}
TEST(MusicGaps, TwoPartsChangeInALoop) { TwoParts(true); }
TEST(MusicGaps, TwoPartsChangeOnce) { TwoParts(false); }
}
