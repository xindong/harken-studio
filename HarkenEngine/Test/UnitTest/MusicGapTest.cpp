#include "Common/MusicScore.h"
#include "Common/MusicStreamSource.h"

#include <string>
#include <tuple>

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

void Start(Host& host, PackBytes& init, PackBytes& content, bool streamed) {
    host.pack.streamed = streamed;
    for (auto& media : host.pack.additionalMedia) media.stream = streamed;
    ASSERT_TRUE(host.pack.Build());
    ASSERT_NO_FATAL_FAILURE(ActivateFromBytes(host, init, content));
}

enum class Upper { Loop, Queue, Match };               // what hands over at the Exit Point, two seconds in
enum class Early { Nothing, FadeOut, FadeIn, Pickup }; // what begins before that
// What follows the other Variable inside of the Segments.
enum class Inner { Part, PartAtExit, PartOrNone, Region, Clip, ClipAtBeat };
enum class When { DuringTheFade, TooLate, AwayAndBack };
using Write = std::tuple<Upper, Early, Inner, When, bool>;

class MusicWriteBeforeAHandOver : public ::testing::TestWithParam<Write> {};

TEST_P(MusicWriteBeforeAHandOver, StillReachesWhatPlaysInside) {
    const auto [upper, early, inner, when, streamed] = GetParam();
    Host host;
    ScoreBuilder score(host.pack);
    auto& music = score.music;
    const auto ticks = [](double seconds) { return static_cast<m::I64>(seconds * 1920); };
    const double pickup = early == Early::Pickup ? .25 : 0;
    const auto track = [&](Ref content) {
        const auto clip = static_cast<m::U32>(music.clips.size());
        music.clips.push_back({ObjectId(score.serial++), 7, 9 + clip, 0, 0, 0, ticks(-pickup), ticks(2 + pickup)});
        music.tracks.push_back({m::absent, {clip, 1}});
        return score.Add(Kind::Track, static_cast<m::U32>(music.tracks.size() - 1), {content});
    };
    const auto segment = [&](float level) {
        const auto a = score.Sound(2 + pickup, level, 0), b = score.Sound(2 + pickup, 0, level);
        const m::Rule atExit{.exitAt = m::ExitAt::ExitPoint}, atBeat{.exitAt = m::ExitAt::NextBeat};
        Ref content;
        if (inner == Inner::Part) content = score.Group({track(a), track(b)}, score.inner, {});
        if (inner == Inner::PartAtExit) content = score.Group({track(a), track(b)}, score.inner, {atExit});
        if (inner == Inner::PartOrNone) content = score.Group({track(a)}, score.inner, {});
        if (inner == Inner::Clip) content = track(score.Group({a, b}, score.inner, {}));
        if (inner == Inner::ClipAtBeat) content = track(score.Group({a, b}, score.inner, {atBeat}));
        if (inner == Inner::Region) {
            content = score.Group({track(a), track(b)}, {}, {});
            auto& blend = music.containers.back();
            blend.mode = m::Mode::Blend;
            blend.response = m::Response::Live;
            blend.axes = {static_cast<m::U32>(music.axes.size()), 1};
            music.axes.push_back({0, 0, score.inner});
            for (m::U32 i = 0; i < 2; ++i) {
                music.rows[blend.rows.first + i].conditions = {static_cast<m::U32>(music.blendCells.size()), 1};
                music.blendCells.push_back({ContinuousCellKindV1::Interval, i * .5f, (i + 1) * .5f, 1, i});
            }
        }
        music.segments.push_back({{ticks(-pickup), ticks(2), ticks(2)}, {}});
        return score.Add(Kind::Segment, static_cast<m::U32>(music.segments.size() - 1), {content});
    };
    m::Rule rule{};
    if (early == Early::FadeOut) rule.fadeOut = {.enabled = 1, .offsetNs = -500000000, .durationNs = 500000000};
    if (early == Early::FadeIn) rule.fadeIn = {.enabled = 1, .offsetNs = -250000000, .durationNs = 250000000};
    Ref root;
    if (upper == Upper::Loop) {
        root = score.Group({segment(.125f)}, {}, {rule});
        music.rows.back().repeat = {0, 1};
    } else if (upper == Upper::Queue) {
        const auto first = segment(.125f), second = segment(.25f);
        root = score.Group({first, second}, {}, {rule});
        music.containers.back().queueLoop = {0, 1};
    } else {
        const auto first = score.Loop(segment(.125f)), second = score.Loop(segment(.25f));
        root = score.Group({first, second}, host.pack.variableId, {rule});
    }
    host.pack.rootId = root.stableId;
    PackBytes init{host.pack.init}, content{host.pack.content};
    harkentest::EngineSession session(HostConfig());
    ASSERT_EQ(VN_OK, session.InitResult());
    ASSERT_NO_FATAL_FAILURE(Start(host, init, content, streamed));
    ASSERT_NO_FATAL_FAILURE(host.Render(30, streamed));
    const auto start = host.Onset() + frame(pickup);
    const auto play = [&](double until) {
        while (host.pcm.size() < start + frame(until)) ASSERT_NO_FATAL_FAILURE(host.Render(1, streamed));
    };
    const auto set = [&](double at, VnVariableId variable, float value) {
        ASSERT_NO_FATAL_FAILURE(play(at));
        ASSERT_EQ(VN_OK, Vn_SetValue(variable, value));
    };
    if (upper == Upper::Match) ASSERT_NO_FATAL_FAILURE(set(.25, host.pack.variableId, 1));
    if (when == When::DuringTheFade) ASSERT_NO_FATAL_FAILURE(set(1.55, score.inner, 1));
    if (when == When::TooLate) ASSERT_NO_FATAL_FAILURE(set(1.98, score.inner, 1));
    if (when == When::AwayAndBack) {
        ASSERT_NO_FATAL_FAILURE(set(.55, score.inner, 1));
        ASSERT_NO_FATAL_FAILURE(set(1.05, score.inner, 0));
    }
    ASSERT_NO_FATAL_FAILURE(play(5.5));
    VnActionFiringInfo info{};
    info.structSize = sizeof(info);
    EXPECT_EQ(VN_OK, Vn_QueryActionFiring(host.firing, &info));
    EXPECT_NE(VN_ACTION_OUTCOME_FAILED, info.outcome) << "the music stopped, reason " << info.terminalReason;
    const auto level = [&](double at) { return host.pcm[start + frame(at)] + host.right[start + frame(at)]; };
    const bool back = when == When::AwayAndBack, none = inner == Inner::PartOrNone && !back;
    const float next = upper == Upper::Loop ? .125f : .25f;
    // One of the two is heard at any time, with the gain of the hand-over.
    EXPECT_NEAR(early == Early::FadeOut ? .125f * .52f : .125f, level(1.74), .00001f);
    EXPECT_NEAR(none ? 0 : next, level(3), .00001f);
    // The last write is followed by the next hand-over at the latest.
    const float last = upper == Upper::Queue ? .125f : next;
    Sample(host, start + frame(5), back ? last : 0, back || none ? 0 : last);
}

// Every two of the first four are combined with each other.
std::vector<Write> Writes() {
    std::vector<Write> out;
    for (int upper = 0; upper < 3; ++upper)
        for (int inner = 0; inner < 6; ++inner)
            for (int when = 0; when < 3; ++when) {
                const auto early = static_cast<Early>((upper + inner + when) % 4);
                out.push_back({static_cast<Upper>(upper), early, static_cast<Inner>(inner), static_cast<When>(when), false});
                if (when == 1) out.push_back({static_cast<Upper>(upper), early, static_cast<Inner>(inner), When::TooLate, true});
            }
    return out;
}

std::string WriteName(const ::testing::TestParamInfo<Write>& info) {
    const auto [upper, early, inner, when, streamed] = info.param;
    constexpr const char* uppers[] = {"Loop", "Queue", "Match"};
    constexpr const char* earlies[] = {"Nothing", "FadeOut", "FadeIn", "Pickup"};
    constexpr const char* inners[] = {"Part", "PartAtExit", "PartOrNone", "Region", "Clip", "ClipAtBeat"};
    constexpr const char* whens[] = {"DuringTheFade", "TooLate", "AwayAndBack"};
    return std::string(uppers[static_cast<int>(upper)]) + "_" + earlies[static_cast<int>(early)] + "_" +
           inners[static_cast<int>(inner)] + "_" + whens[static_cast<int>(when)] + (streamed ? "_Streamed" : "");
}

INSTANTIATE_TEST_SUITE_P(Music, MusicWriteBeforeAHandOver, ::testing::ValuesIn(Writes()), WriteName);

enum class List { SequenceSingle, ShuffleSingle, DrawSingle, SequenceQueue, RandomQueue };
enum class Use { Again, Repeat, Loop, LoopWithAnother }; // played again and again, or inside a Queue that never ends
enum class Empty { NoRow, NoneRow, NoChildren, All };    // why the second child is empty; with All, none has a row
using EmptyDraw = std::tuple<List, Use, Empty>;

class MusicEmptyChild : public ::testing::TestWithParam<EmptyDraw> {};

// The list holds A, the empty child and B. Nothing takes the place of the empty one. A Single is silent for this once,
// a Queue passes over it in no time, and a Queue only ends when nothing in it could be drawn that has something to play.
TEST_P(MusicEmptyChild, IsDrawnLikeAnyOther) {
    const auto [list, use, empty] = GetParam();
    const bool single = list < List::SequenceQueue, all = empty == Empty::All;
    const bool random = list != List::SequenceSingle && list != List::SequenceQueue;
    Host host;
    ScoreBuilder score(host.pack);
    auto& music = score.music;
    // The only child of a Match asks for 0, while the Variable is 1.
    host.pack.variables.back() = harkentest::MakeVariableDefinition(score.inner, VariableKindV1::Smooth, 0, 1, 1);
    const auto unmatched = [&](float left, float right) {
        const auto match = score.Group({score.Sound(.1, left, right)}, score.inner, {});
        music.containers.back().response = m::Response::Fixed;
        if (empty == Empty::NoneRow) score.ExtraCondition(1, m::absent);
        return match;
    };
    const auto a = all ? unmatched(.125f, 0) : score.Sound(.1, .125f, 0);
    const auto nothing = empty == Empty::NoChildren ? score.Group({}, {}, {}) : unmatched(.125f, .125f);
    const auto b = all ? unmatched(0, .125f) : score.Sound(.1, 0, .125f);
    const auto c = score.Sound(.1, .125f, .125f);
    auto root = score.Group({a, nothing, b}, {}, {});
    auto& config = music.containers.back();
    if (single) config.mode = m::Mode::Single;
    if (random) config.order = m::Order::Random;
    if (list == List::DrawSingle) config.avoidLastN = 2; // leaves one candidate, so three draws take each row once
    else if (random) config.discipline = RandomDisciplineV1::Rotation;
    if (use != Use::Again) {
        root = use == Use::Loop ? score.Group({root}, {}, {}) : score.Group({root, c}, {}, {});
        auto& queue = music.containers.back();
        (use == Use::Repeat ? music.rows[queue.rows.first].repeat : queue.queueLoop) = {0, 1};
    }
    host.pack.steps = {host.pack.Play(c)}; // shows where the time of the other steps begins
    for (m::U32 i = 0; i < (use == Use::Again ? 6u : 1u); ++i)
        host.pack.steps.push_back(host.pack.Play(root, 200000000ull + i * 400000000ull));
    harkentest::EngineSession session(HostConfig());
    ASSERT_NO_FATAL_FAILURE(host.ActivateAndPlay());
    ASSERT_NO_FATAL_FAILURE(host.Render(520));
    std::string heard; // a letter for every tenth of a second, starting with the second step
    const auto start = host.Onset() + frame(.2);
    ASSERT_LT(start + frame(2.4), host.pcm.size());
    for (int i = 0; i < 24; ++i) {
        const auto at = start + frame(.1 * i + .05);
        const bool left = host.pcm[at] > .1f, right = host.right[at] > .1f;
        heard += left ? right ? 'C' : 'A' : right ? 'B' : '.';
    }
    std::string round = "AB"; // in which each of the three rows is drawn once
    if (use == Use::Again) round = single ? "A.......B..." : "AB..";
    if (use == Use::LoopWithAnother) round = single ? "ACCBC" : "ABC";
    if (all) round = use == Use::LoopWithAnother ? "C" : ".";
    std::string expected = all && use == Use::Repeat ? "C" : "", actual = heard;
    const auto first = expected.size();
    while (expected.size() + round.size() <= heard.size()) expected += round;
    actual.resize(expected.size());
    for (auto i = first; random && i < expected.size(); i += round.size()) // in any order
        for (auto* text : {&expected, &actual}) std::sort(text->begin() + i, text->begin() + i + round.size());
    EXPECT_EQ(expected, actual) << "heard " << heard;
    if (all && (use == Use::Repeat || use == Use::Loop)) host.CheckEnd(VN_ACTION_OUTCOME_SUCCEEDED);
}

std::string EmptyDrawName(const ::testing::TestParamInfo<EmptyDraw>& info) {
    const auto [list, use, empty] = info.param;
    constexpr const char* lists[] = {"SequenceSingle", "ShuffleSingle", "DrawSingle", "SequenceQueue", "RandomQueue"};
    constexpr const char* uses[] = {"Again", "Repeat", "Loop", "LoopWithAnother"};
    constexpr const char* reasons[] = {"NoRow", "NoneRow", "NoChildren", "All"};
    return std::string(lists[static_cast<int>(list)]) + "_" + uses[static_cast<int>(use)] + "_" +
           reasons[static_cast<int>(empty)];
}

INSTANTIATE_TEST_SUITE_P(Music, MusicEmptyChild,
    ::testing::Combine(::testing::Values(List::SequenceSingle, List::ShuffleSingle, List::DrawSingle,
                                         List::SequenceQueue, List::RandomQueue),
                       ::testing::Values(Use::Again, Use::Repeat, Use::Loop, Use::LoopWithAnother),
                       ::testing::Values(Empty::NoRow, Empty::NoneRow, Empty::NoChildren, Empty::All)),
    EmptyDrawName);
}
