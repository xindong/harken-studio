#include "Common/MusicScore.h"
#include "container/MusicRuntime.h"
#include "Common/MusicStreamSource.h"
#include "TimelineControl.h"
#if HARKEN_ENGINE_DEV
#include <harken/HarkenDevelopment.h>
#endif

namespace {
using namespace harkentest::musichost;
using harkentest::ObjectId;
using namespace std::chrono_literals;
constexpr float source = .125f, head = .25f, body = .0625f;
constexpr float seekMarker = .1875f;
constexpr float otherSource = .03125f, otherTarget = .015625f;
constexpr float otherSeek = .09375f;
constexpr float epsilon = .00001f;
constexpr unsigned frames = 4 * rate;

void SecondRoot(Fixture& f) {
    const auto root = f.AddProperty(PlayableKindV1::Container, ObjectId(12001));
    const auto left = f.AddSound(ObjectId(12002), Fixture::Stereo(frames, otherSource, 0));
    auto selected = Fixture::Stereo(frames, otherTarget, 0);
    selected[rate] = otherSeek;
    const auto right = f.AddSound(ObjectId(12003), std::move(selected));
    f.AddOccurrence(root, left);
    f.AddOccurrence(root, right, 1);
    auto& p = f.music;
    p.nodes.push_back({root, {}, 0, {2, 2}, 1});
    p.children.push_back({0, left});
    p.children.push_back({1, right});
    auto second = p.containers.front();
    second.axes = {1, 1};
    second.rows = {2, 2};
    second.rules = {1, 1};
    p.containers.push_back(second);
    p.rules.push_back(p.rules.front());
    p.axes.push_back({0, 0, f.variableId});
    for (m::U32 i = 0; i < 2; ++i) {
        p.rows.push_back({i, i, i, i});
        p.rows.back().conditions = {2 + i, 1};
        p.matchCells.push_back({DiscreteCellKindV1::Exact, static_cast<std::int32_t>(i)});
    }
    f.steps = {f.Play(p.nodes.front().self), f.Play(root)};
}

struct ColdSwitch {
    Host host;
    PackBytes init{host.pack.init}, content{host.pack.content};

    void Start(bool sibling, std::uint64_t siblingDelayNs = 0) {
        auto& f = host.pack;
        auto target = Fixture::Stereo(frames, 0, body);
        target[frames] = head;
        target[frames + rate] = seekMarker;
        f.MakeTwoSounds(Fixture::Stereo(frames, source, 0), std::move(target));
        f.additionalMedia.front().stream = true;
        f.music.containers.front().rules = {0, 1};
        f.music.rules.push_back({.stableRuleOrdinal = 1, .exitAt = m::ExitAt::Immediate});
        if (sibling) {
            SecondRoot(f);
            f.steps.back().delay.numerator = siblingDelayNs;
        }
        ASSERT_TRUE(f.Build());
        ASSERT_NO_FATAL_FAILURE(content.Locate(f.additionalMedia.front().planar));
        ASSERT_NO_FATAL_FAILURE(ActivateFromBytes(host, init, content));
        host.pcm.reserve(rate * 2);
        host.right.reserve(rate * 2);
        ASSERT_NO_FATAL_FAILURE(host.Render(20));
        ASSERT_LT(host.Onset(), host.pcm.size());
        ASSERT_NEAR(source + (sibling && !siblingDelayNs ? otherSource : 0), host.pcm.back(), epsilon);
        content.heads.store(0);
        content.hold.store(true);
        ASSERT_EQ(VN_OK, Vn_SetValue(f.variableId, 1.f));
        for (unsigned i = 0; i < 160 && !content.entered.load(); ++i) {
            ASSERT_NO_FATAL_FAILURE(host.Render(1, true));
        }
        ASSERT_TRUE(content.entered.load());
        ASSERT_NO_FATAL_FAILURE(host.Render(48));
        ASSERT_FALSE(content.failed.load());
        EXPECT_NEAR(source + (sibling && !siblingDelayNs ? otherTarget : 0), host.pcm.back(), epsilon);
        EXPECT_TRUE(std::all_of(host.right.begin(), host.right.end(), [](float v) { return v == 0; }));
    }

    void Finish(bool sibling) {
        const auto released = host.pcm.size();
        content.hold.store(false);
        for (unsigned i = 0; i < 192 && host.right.back() == 0; ++i) {
            ASSERT_NO_FATAL_FAILURE(host.Render(1, true));
        }
        const auto first = std::find_if(host.right.begin(), host.right.end(), [](float v) { return v != 0; });
        EXPECT_EQ(1u, content.heads.load()) << "Reopened a covered stream during postponement";
        ASSERT_NE(host.right.end(), first);
        const auto onset = static_cast<std::size_t>(first - host.right.begin());
        ASSERT_GE(onset, released);
        ASSERT_NO_FATAL_FAILURE(host.Render(2));
        ASSERT_NEAR(head, host.right[onset], epsilon);
        EXPECT_NEAR(body, host.right[onset + 1], epsilon);
        EXPECT_NEAR(source + (sibling ? otherTarget : 0), host.pcm[onset - 1], epsilon);
        EXPECT_NEAR(sibling ? otherTarget : 0, host.pcm[onset], epsilon);
        for (auto i = host.Onset(); i < onset; ++i) {
            const float extra = host.pcm[i] - source;
            ASSERT_TRUE(std::abs(extra - (sibling ? otherSource : 0)) < epsilon ||
                        std::abs(extra - (sibling ? otherTarget : 0)) < epsilon) << i;
        }
        host.Stop();
    }
};

#if HARKEN_ENGINE_DEV
std::vector<VnMusicTransitionV1> ReadChanges(const Host& host, VnObjectId owner, m::U32 target = 1) {
    std::vector<VnMusicTransitionV1> out;
    std::uint64_t cursor = 0;
    for (;;) {
        VnMusicTransitionV1 change{};
        change.structSize = sizeof(change);
        const auto result = Vn_MonitorReadMusicTransition(cursor, &change);
        EXPECT_EQ(VN_OK, result);
        if (result != VN_OK || !change.sequence || change.sequence <= cursor) return out;
        cursor = change.sequence;
        if (change.firing == host.firing && change.ownerId == owner &&
            (target == m::absent || change.targetOrdinal == target))
            out.push_back(change);
    }
}
#endif

void RunCold(bool sibling, bool retract) {
    ColdSwitch test;
    {
        auto config = HostConfig();
        config.prebufferMs = 1;
        harkentest::EngineSession session(config);
        ASSERT_EQ(VN_OK, session.InitResult());
        ASSERT_NE(nullptr, harken::detail::ActiveEngine());
        ASSERT_NO_FATAL_FAILURE(test.Start(sibling));
        auto& host = test.host;
        if (retract) {
            ASSERT_EQ(VN_OK, Vn_SetValue(host.pack.variableId, 0.f));
            for (unsigned i = 0; i < 160 && !test.content.cancelled.load(); ++i) {
                ASSERT_NO_FATAL_FAILURE(host.Render(1, true));
            }
            EXPECT_TRUE(test.content.cancelled.load());
            test.content.hold.store(false);
            ASSERT_NO_FATAL_FAILURE(host.Render(48));
            EXPECT_TRUE(std::all_of(host.right.begin(), host.right.end(), [](float v) { return v == 0; }));
            EXPECT_NEAR(source, host.pcm.back(), epsilon);
            ASSERT_EQ(VN_OK, Vn_SetValue(host.pack.variableId, 1.f));
        }
        ASSERT_NO_FATAL_FAILURE(test.Finish(sibling));
#if HARKEN_ENGINE_DEV
        if (retract) {
            const auto changes = ReadChanges(host, host.pack.rootId);
            const auto stage = [&](auto type) {
                return std::find_if(changes.begin(), changes.end(), [type](const auto& c) { return c.stage == type; });
            };
            const auto wait = stage(VN_MUSIC_TRANSITION_WAITING);
            const auto cancel = stage(VN_MUSIC_TRANSITION_CANCELLED);
            const auto started = stage(VN_MUSIC_TRANSITION_STARTED);
            ASSERT_NE(changes.end(), wait);
            ASSERT_NE(changes.end(), cancel);
            ASSERT_NE(changes.end(), started);
            EXPECT_EQ(wait->transition, cancel->transition);
            EXPECT_LT(cancel->sequence, started->sequence);
            EXPECT_NE(started->transition, wait->transition);
        }
#endif
    }
    EXPECT_FALSE(test.content.failed.load());
    EXPECT_EQ(1u, test.init.releases.load());
    EXPECT_EQ(1u, test.content.releases.load());
}

void ColdRegion(bool withdraw) {
    Host host;
    auto& f = host.pack;
    auto playing = Fixture::Stereo(frames, source, 0);
    for (unsigned i = 0; i < frames; ++i) playing[i] += static_cast<float>(i % 8191) / 65536;
    auto cold = Fixture::Stereo(frames, 0, body);
    cold[frames] = head;
    f.MakeTwoSounds(std::move(playing), std::move(cold));
    f.additionalMedia.front().stream = true;
    auto& blend = f.music.containers.front();
    blend.mode = m::Mode::Blend;
    blend.response = m::Response::Live;
    blend.blendPlay = m::BlendPlay::ByRegion;
    f.music.matchCells.clear();
    const auto interval = ContinuousCellKindV1::Interval;
    f.music.blendCells = {{interval, 0, 1, 1, 1}, {interval, .5f, 1, 1, 1}};
    ASSERT_TRUE(f.Build());
    PackBytes init{f.init}, content{f.content};
    ASSERT_NO_FATAL_FAILURE(content.Locate(f.additionalMedia.front().planar));
    auto config = HostConfig();
    config.prebufferMs = 1;
    harkentest::EngineSession session(config);
    ASSERT_EQ(VN_OK, session.InitResult());
    ASSERT_NE(nullptr, harken::detail::ActiveEngine());
    ASSERT_NO_FATAL_FAILURE(ActivateFromBytes(host, init, content));
    ASSERT_NO_FATAL_FAILURE(host.Render(20));
    const auto start = host.Onset();
    ASSERT_LT(start, host.pcm.size());
    content.heads.store(0);
    content.hold.store(true);
    ASSERT_EQ(VN_OK, Vn_SetValue(f.variableId, .75f));
    for (unsigned i = 0; i < 160 && !content.entered.load(); ++i) {
        ASSERT_NO_FATAL_FAILURE(host.Render(1, true));
    }
    ASSERT_TRUE(content.entered.load());
    ASSERT_NO_FATAL_FAILURE(host.Render(48));
    ASSERT_FALSE(content.failed.load());
    ASSERT_NEAR(f.samples[host.pcm.size() - start - 1], host.pcm.back(), epsilon);
    ASSERT_FALSE(content.cancelled.load());
    if (withdraw) {
        ASSERT_EQ(VN_OK, Vn_SetValue(f.variableId, 0.f));
        for (unsigned i = 0; i < 160 && !content.cancelled.load(); ++i) {
            ASSERT_NO_FATAL_FAILURE(host.Render(1, true));
        }
        ASSERT_TRUE(content.cancelled.load());
        content.hold.store(false);
        ASSERT_NO_FATAL_FAILURE(host.Render(48));
        ASSERT_EQ(VN_OK, Vn_SetValue(f.variableId, .75f));
    }
    const auto earliest = host.pcm.size();
    content.hold.store(false);
    for (unsigned i = 0; i < 192 && host.right.back() == 0; ++i) {
        ASSERT_NO_FATAL_FAILURE(host.Render(1, true));
    }
    const auto first = std::find_if(host.right.begin(), host.right.end(), [](float v) { return v != 0; });
    ASSERT_NE(host.right.end(), first);
    const auto entered = static_cast<std::size_t>(first - host.right.begin());
    ASSERT_GE(entered, earliest);
    ASSERT_NO_FATAL_FAILURE(host.Render(2));
    EXPECT_NEAR(head, host.right[entered], epsilon);
    EXPECT_NEAR(body, host.right[entered + 1], epsilon);
    EXPECT_EQ(1u, content.heads.load());
    // The continuously active row must not restart, pause, or jump across the late entry.
    ASSERT_LE(host.pcm.size() - start, frames);
    for (auto i = start; i < host.pcm.size(); ++i)
        ASSERT_NEAR(f.samples[i - start], host.pcm[i], epsilon) << "mix frame " << i;
    host.Stop();
}

TEST(MusicStreamHost, PitchHandoffSurvivesWaitingForTheItemAfterAShortStream) {
    Host host;
    ScoreBuilder score{host.pack};
    const auto a = score.Sound(.16, .125f, 0);
    const auto b = score.Sound(.005, 0, .25f);
    const auto c = score.Sound(.065, -.125f, 0);
    host.pack.rootId = score.Group({a, b, c}, {}, {}).stableId;
    for (auto& item : host.pack.additionalMedia) item.stream = true;
    BindVoice(host.pack, a.stableId, VN_TARGET_VOICE_PITCH, 0, 1200, 0);
    PackBytes init{host.pack.init}, content{host.pack.content};
    harkentest::EngineSession session(HostConfig());
    ASSERT_EQ(VN_OK, session.InitResult());
    ASSERT_TRUE(host.pack.Build());
    ASSERT_NO_FATAL_FAILURE(content.Locate(host.pack.additionalMedia.back().planar));
    ASSERT_NO_FATAL_FAILURE(ActivateFromBytes(host, init, content, &content));

    // Hold only C across the control write. The new seam and the old
    // selection must both survive more than one service pass.
    for (unsigned i = 0; i < 36; ++i) {
        if (i == 12) ASSERT_EQ(VN_OK, Vn_SetValue(host.pack.variableId, 1));
        if (i == 18) {
            content.hold.store(false);
            EXPECT_TRUE(content.entered.load());
        }
        ASSERT_EQ(VN_OK, Vn_RenderHostOutput(host.output.data(), block, 2));
        for (unsigned j = 0; j < block; ++j) {
            host.pcm.push_back(host.output[2 * j]);
            host.right.push_back(host.output[2 * j + 1]);
        }
        harkentest::ElapseHostFrames(block);
        if (i % 3 == 2) ASSERT_EQ(VN_OK, Vn_Update());
    }
    ASSERT_NO_FATAL_FAILURE(host.Render(48));
    EXPECT_FALSE(content.failed.load());
    const auto first = host.Onset();
    const auto length = std::count(host.pcm.begin(), host.pcm.end(), .125f);
    ASSERT_GT(length, frame(.08));
    ASSERT_LT(length, frame(.16));
    const auto seam = first + length;
    ASSERT_LT(seam + frame(.07), host.pcm.size());
    for (auto i = first; i < host.pcm.size(); ++i) {
        const auto left = i < seam ? .125f : i >= seam + frame(.005) && i < seam + frame(.07) ? -.125f : 0.f;
        const auto right = i >= seam && i < seam + frame(.005) ? .25f : 0.f;
        ASSERT_FLOAT_EQ(left, host.pcm[i]) << i;
        ASSERT_FLOAT_EQ(right, host.right[i]) << i;
    }
    host.CheckEnd(VN_ACTION_OUTCOME_SUCCEEDED);
}

TEST(MusicStreamHost, WithdrawingOuterSwitchRestoresBufferedQueueWithoutReadingItsHeadAgain) {
    for (bool pitch : {false, true}) {
        SCOPED_TRACE(pitch);
        Host host;
        ScoreBuilder score{host.pack};
        const auto a = score.Sound(.3, source, 0);
        const auto b = score.Sound(259. / rate, 0, head);
        const auto c = score.Sound(3125. / rate, -source, 0);
        const auto other = score.Sound(4321. / rate, 0, -head);
        const auto queue = score.Group({a, b, c}, {}, {});
        host.pack.rootId = score.Group({queue, other}, host.pack.variableId, {}).stableId;
        for (auto& item : host.pack.additionalMedia) item.stream = true;
        BindVoice(host.pack, a.stableId, VN_TARGET_VOICE_PITCH, 0, 1200, 0, 0, score.inner);
        PackBytes init{host.pack.init}, content{host.pack.content};
        auto config = HostConfig();
        config.prebufferMs = 190;
        harkentest::EngineSession session(config);
        ASSERT_EQ(VN_OK, session.InitResult());
        ASSERT_TRUE(host.pack.Build());
        ASSERT_NO_FATAL_FAILURE(content.Locate(host.pack.additionalMedia.front().planar));
        ASSERT_NO_FATAL_FAILURE(ActivateFromBytes(host, init, content));
        ASSERT_NO_FATAL_FAILURE(host.Render(20, true));
        ASSERT_EQ(1u, content.heads.load());
        if (pitch) ASSERT_EQ(VN_OK, Vn_SetValue(score.inner, 1));
        ASSERT_EQ(VN_OK, Vn_SetValue(host.pack.variableId, 1));
        ASSERT_NO_FATAL_FAILURE(host.Render(3, true));
        if (pitch) ASSERT_EQ(VN_OK, Vn_SetValue(score.inner, 0));
        ASSERT_NO_FATAL_FAILURE(host.Render(11, true));
        // A second read cannot rescue the original handoff.
        content.hold.store(true);
        ASSERT_EQ(VN_OK, Vn_SetValue(host.pack.variableId, 0));
        host.Render(48, true);
        content.hold.store(false);
        ASSERT_FALSE(content.entered.load());
        EXPECT_EQ(1u, content.heads.load());
        const auto start = host.Onset();
        const auto seam = std::find(host.right.begin(), host.right.end(), head) - host.right.begin();
        ASSERT_LT(seam + 259 + 3125, host.pcm.size());
        ASSERT_GT(seam, start);
        if (pitch) EXPECT_LT(seam - start, frame(.3));
        else EXPECT_EQ(seam - start, frame(.3));
        for (auto i = start; i < host.pcm.size(); ++i) {
            const auto left = i < seam ? source : i >= seam + 259 && i < seam + 259 + 3125 ? -source : 0.f;
            ASSERT_FLOAT_EQ(left, host.pcm[i]) << i;
            ASSERT_FLOAT_EQ(i >= seam && i < seam + 259 ? head : 0.f, host.right[i]) << i;
        }
        ASSERT_NO_FATAL_FAILURE(host.Stop());
    }
}


TEST(MusicStreamHost, InFlightQueueReadYieldsItsSlotToTheOuterSwitch) {
    for (const bool withdraw : {false, true}) {
        SCOPED_TRACE(withdraw);
        Host host;
        ScoreBuilder score{host.pack};
        const auto a = score.Sound(.3, source, 0);
        const auto b = score.Sound(259. / rate, 0, head);
        const auto c = score.Sound(3125. / rate, -source, 0);
        const auto other = score.Sound(4321. / rate, 0, -head);
        const auto queue = score.Group({a, b, c}, {}, {});
        host.pack.rootId = score.Group({queue, other}, host.pack.variableId, {}).stableId;
        for (auto& item : host.pack.additionalMedia) item.stream = true;
        BindVoice(host.pack, a.stableId, VN_TARGET_VOICE_PITCH, 0, 1200, 0, 0, score.inner);
        PackBytes init{host.pack.init}, content{host.pack.content};
        auto config = HostConfig();
        config.maxStreams = 2;
        config.prebufferMs = 190;
        harkentest::EngineSession session(config);
        ASSERT_EQ(VN_OK, session.InitResult());
        ASSERT_TRUE(host.pack.Build());
        ASSERT_NO_FATAL_FAILURE(content.Locate(host.pack.additionalMedia[1].planar));
        ASSERT_NO_FATAL_FAILURE(ActivateFromBytes(host, init, content, &content));
        for (unsigned i = 0; i < 28 && !content.entered.load(); ++i) host.Render(1, true);
        const bool inFlight = content.entered.load();
        const auto switched = Vn_SetValue(host.pack.variableId, 1);
        host.Render(1, true);
        content.hold.store(false);
        ASSERT_TRUE(inFlight);
        ASSERT_EQ(VN_OK, switched);
        ASSERT_EQ(VN_OK, session.Engine()->streams.SyncServe());
        ASSERT_NO_FATAL_FAILURE(host.Render(12, true));
        if (withdraw) ASSERT_EQ(VN_OK, Vn_SetValue(host.pack.variableId, 0));
        ASSERT_NO_FATAL_FAILURE(host.Render(54, true));
        EXPECT_EQ(1u, content.heads.load());
        EXPECT_FALSE(content.cancelled.load());
        const auto start = host.Onset();
        const auto seam = start + frame(.3);
        ASSERT_LT(seam + 4321, host.pcm.size());
        for (auto i = start; i < host.pcm.size(); ++i) {
            const auto left = i < seam ? source : withdraw && i >= seam + 259 && i < seam + 3384 ? -source : 0.f;
            const auto right = withdraw ? (i >= seam && i < seam + 259 ? head : 0.f)
                                        : (i >= seam && i < seam + 4321 ? -head : 0.f);
            ASSERT_FLOAT_EQ(left, host.pcm[i]) << i;
            ASSERT_FLOAT_EQ(right, host.right[i]) << i;
        }
        ASSERT_NO_FATAL_FAILURE(host.Stop());
    }
}

TEST(MusicStreamHost, ColdLiveRegionStartsAtHeadWithoutInterruptingPlayingRow) {
    ColdRegion(false);
}

TEST(MusicStreamHost, ColdLiveRegionWithdrawsWhileReadingAndReentersOnce) {
    ColdRegion(true);
}

enum class StemRead { Resident, Delayed, Failed, Header, FailedHeader };

enum class Companion { Resident, Unchanged, Stream };

void RenderWithBatchedReads(Host& host, PackBytes& content, unsigned batch, unsigned blocks, bool repeatWrite) {
    for (unsigned i = 0; i < blocks; i += batch) {
        if (repeatWrite && host.right.back() == 0) ASSERT_EQ(VN_OK, Vn_SetValue(host.pack.variableId, 1));
        content.hold.store(true);
        host.Render(batch);
        // Let the first pending read reach the gate even if the host ran
        // the whole batch before the reader was scheduled. No audio time elapses.
        if (!content.entered.load()) harkentest::ElapseHostTime(0us);
        content.hold.store(false);
        ASSERT_FALSE(testing::Test::HasFatalFailure());
        harkentest::ElapseHostFrames(batch * block);
    }
    EXPECT_TRUE(content.entered.load());
    EXPECT_FALSE(content.failed.load());
}

TEST(MusicStreamHost, ReadyImmediateTargetKeepsTheResidentHandoffFrame) {
    std::size_t resident = 0;
    for (bool stream : {false, true}) {
        Host host;
        ScoreBuilder score(host.pack);
        const auto a = score.Part(source, 0, 4);
        const auto b = score.Part(0, head, 4);
        host.pack.rootId = score.Group({a, b}, host.pack.variableId, {{.exitAt = m::ExitAt::Immediate}}).stableId;
        auto& target = host.pack.additionalMedia.front();
        target.stream = stream;
        ASSERT_TRUE(host.pack.Build());
        PackBytes init{host.pack.init}, content{host.pack.content};
        if (stream) ASSERT_NO_FATAL_FAILURE(content.Locate(target.planar));
        harkentest::EngineSession session(HostConfig());
        ASSERT_EQ(VN_OK, session.InitResult());
        ASSERT_NO_FATAL_FAILURE(ActivateFromBytes(host, init, content));
        ASSERT_NO_FATAL_FAILURE(host.Render(24));
        ASSERT_LT(host.Onset(), host.pcm.size());
        ASSERT_EQ(VN_OK, Vn_SetValue(host.pack.variableId, 1.f));
        ASSERT_EQ(VN_OK, Vn_Update());
        harkentest::ElapseHostFrames(block);
        ASSERT_NO_FATAL_FAILURE(host.Render(16, true));
        const auto first = std::find_if(host.right.begin(), host.right.end(), [](float v) { return v > 0; });
        ASSERT_NE(host.right.end(), first);
        const auto onset = static_cast<std::size_t>(first - host.right.begin());
        if (stream) EXPECT_EQ(resident, onset);
        else resident = onset;
        ASSERT_NO_FATAL_FAILURE(host.Stop());
    }
}

TEST(MusicStreamHost, StayOnTimeTrimsThePickupOnlyWhenTheStreamMeetsTheOriginalBeat) {
    enum class Timing { Ready, Batched, Missed };
    for (const auto timing : {Timing::Ready, Timing::Batched, Timing::Missed}) {
        SCOPED_TRACE(static_cast<unsigned>(timing));
        const bool missed = timing == Timing::Missed;
        Host host;
        ScoreBuilder score(host.pack);
        const auto a = score.Part(source, 0, 4);
        const auto b = score.Part(0, head, 4, true);
        const m::Rule rule{.exitAt = m::ExitAt::NextBeat, .whenLate = m::Late::StayOnTime,
            .fadeIn = {.enabled = 1, .offsetNs = -500000000, .durationNs = 500000000}};
        host.pack.rootId = score.Group({a, b}, host.pack.variableId, {rule}).stableId;
        auto& target = host.pack.additionalMedia.front();
        target.stream = true;
        ASSERT_TRUE(host.pack.Build());
        PackBytes init{host.pack.init}, content{host.pack.content};
        ASSERT_NO_FATAL_FAILURE(content.Locate(target.planar));
        harkentest::EngineSession session(HostConfig());
        ASSERT_EQ(VN_OK, session.InitResult());
        ASSERT_NO_FATAL_FAILURE(ActivateFromBytes(host, init, content));
        ASSERT_NO_FATAL_FAILURE(host.Render(20));
        const auto start = host.Onset();
        ASSERT_LT(start, host.pcm.size());
        ASSERT_NO_FATAL_FAILURE(host.RenderTo(start + frame(.7)));
        content.hold = true;
        ASSERT_EQ(VN_OK, Vn_SetValue(host.pack.variableId, 1.f));
        for (unsigned i = 0; i < 16 && !content.entered; ++i)
            ASSERT_NO_FATAL_FAILURE(host.Render(1, true));
        ASSERT_TRUE(content.entered);
        ASSERT_NO_FATAL_FAILURE(host.RenderTo(start + frame(missed ? 1.1 : .83)));
        const auto released = host.pcm.size();
        content.hold = false;
        const auto sync = start + frame(missed ? 2 : 1);
        const auto blocks = static_cast<unsigned>((sync - released) / block + 8);
        if (timing == Timing::Batched) {
            ASSERT_NO_FATAL_FAILURE(RenderWithBatchedReads(host, content, 4, blocks, false));
        } else {
            ASSERT_NO_FATAL_FAILURE(host.Render(blocks, true));
        }
        ASSERT_FALSE(content.failed);
        const auto audible = std::find_if(host.right.begin(), host.right.end(), [](float v) { return v > 0; });
        ASSERT_NE(host.right.end(), audible);
        const auto first = static_cast<std::size_t>(audible - host.right.begin()) - 1;
        ASSERT_GE(first, released);
        ASSERT_LT(first, sync);
        if (missed) EXPECT_EQ(sync - rate / 2, first);
        const auto middle = first + (sync - first) / 2;
        Sample(host, middle, source, head * .5f * float(middle - first) / float(sync - first));
        Sample(host, sync - 1, source, head * .5f * (1.f - 1.f / (sync - first)));
        Sample(host, sync, 0, head);
        ASSERT_NO_FATAL_FAILURE(host.Stop());
    }
}

void CheckIndependentStems(StemRead read, Companion companion = Companion::Resident, bool batched = false) {
    Host host;
    auto& f = host.pack;
    ScoreBuilder score(f);
    constexpr unsigned length = 2 * rate;
    constexpr auto ticks = 2 * 1920;
    const auto phase = [](std::size_t frame) { return head + static_cast<float>(frame) / 131072.f; };
    const auto track = [&](Ref sound) {
        const auto index = static_cast<m::U32>(f.music.tracks.size());
        f.music.tracks.push_back({m::absent, {index, 1}});
        f.music.clips.push_back({ObjectId(16000 + index), 1, 1 + index, 0, 0, 0, 0, ticks});
        return score.Add(Kind::Track, index, {sound});
    };
    // Both listeners observe the same write, but each owns its own exit and entry.
    const auto stem = [&](bool right) {
        auto low = Fixture::Stereo(length, right ? 0 : source, right ? body : 0);
        auto high = Fixture::Stereo(length, 0, 0);
        for (unsigned i = 0; i < length; ++i) high[(right ? length : 0) + i] = phase(i);
        const auto a = track(f.AddSound(right ? ObjectId(16012) : f.soundId, std::move(low)));
        const auto b = track(f.AddSound(right ? ObjectId(16013) : ObjectId(16011), std::move(high),
                                        right ? read != StemRead::Resident : companion == Companion::Stream));
        return score.Group({a, b}, !right && companion == Companion::Unchanged ? score.inner : f.variableId, {{.exitAt = m::ExitAt::Immediate}});
    };
    const auto left = stem(false);
    const auto right = stem(true);
    f.music.segments.push_back({{0, ticks, ticks}, {}});
    f.rootId = score.Add(Kind::Segment, 0, {left, right}).stableId;
    const bool header = read == StemRead::Header || read == StemRead::FailedHeader;
    const bool fail = read == StemRead::FailedHeader || read == StemRead::Failed;
    if (header) f.externalMediaId = ObjectId(16013);
    ASSERT_TRUE(f.Build());
    PackBytes init{f.init}, content{f.content}, external{f.externalBytes};
    auto& delayed = header ? external : content;
    if (read != StemRead::Resident) ASSERT_NO_FATAL_FAILURE(delayed.Locate(f.additionalMedia.back().planar));
    auto config = HostConfig();
    config.prebufferMs = 1;
    harkentest::EngineSession session(config);
    ASSERT_EQ(VN_OK, session.InitResult());
    if (header) {
        VnMediaSourceResolverV1 resolver{sizeof(resolver), 0, &external,
            +[](void* context, VnObjectId id, const char* language, VnByteSourceDescV1* out) -> VnResult {
                if (id != ObjectId(16013) || !language || *language) return VN_CONTENT_NOT_LOADED;
                if (out) *out = static_cast<PackBytes*>(context)->Source();
                return VN_OK;
            }, +[](void*) {}};
        ASSERT_EQ(VN_OK, Vn_SetMediaSourceResolverV1(&resolver));
    }
    ASSERT_NO_FATAL_FAILURE(ActivateFromBytes(host, init, content));
    ASSERT_NO_FATAL_FAILURE(host.Render(20, true));
    const auto start = host.Onset();
    ASSERT_LT(start, host.pcm.size());
    const auto sent = host.pcm.size();
    Sample(host, sent - 1, source, body);
    (header ? delayed.holdHeader : delayed.hold).store(read != StemRead::Resident);
    delayed.readOnCaller.store(false);
    ASSERT_EQ(VN_OK, Vn_SetValue(f.variableId, 1.f));
    ASSERT_NO_FATAL_FAILURE(host.Render(28, true));
    const auto released = host.pcm.size();
    EXPECT_EQ(read != StemRead::Resident, (header ? delayed.enteredHeader : delayed.entered).load());
    EXPECT_FALSE(delayed.failed.load() || delayed.readOnCaller.load());
    // A cold sibling must never postpone the left stem's ready switch.
    if (companion == Companion::Unchanged) EXPECT_FLOAT_EQ(source, host.pcm.back());
    else EXPECT_NEAR(phase(released - 1 - start), host.pcm.back(), .000001f);
    (header ? delayed.failHeader : delayed.failPayload).store(fail);
    (header ? delayed.holdHeader : delayed.hold).store(false);
    if (batched) {
        content.entered.store(false);
        ASSERT_NO_FATAL_FAILURE(RenderWithBatchedReads(host, content, 4, 36, false));
    } else {
        ASSERT_NO_FATAL_FAILURE(host.Render(36, true));
    }
    EXPECT_EQ(fail, delayed.rejected.load());
    // Find the first new sample separately from a possible intervening gap.
    const auto entered = [&](const auto& channel) {
        return static_cast<std::size_t>(std::find_if(channel.begin() + sent, channel.end(),
            [](float v) { return v >= head; }) - channel.begin());
    };
    const auto a = entered(host.pcm);
    const auto b = entered(host.right);
    if (companion == Companion::Unchanged) EXPECT_EQ(host.pcm.size(), a);
    else EXPECT_LT(a, released);
    if (fail) EXPECT_EQ(host.right.size(), b);
    else if (read == StemRead::Resident) EXPECT_EQ(a, b);
    else {
        EXPECT_GE(b, released);
        EXPECT_LT(b, host.right.size());
    }
    // The late stem must join at the Segment's current frame, even after I/O.
    const auto check = [&](const auto& channel, float low, std::size_t at, const char* side) {
        SCOPED_TRACE(side);
        for (auto i = start; i < channel.size(); ++i)
            ASSERT_NEAR(i < at ? low : phase(i - start), channel[i], .000001f)
                << "at frame " << i << ", first target " << at << ", last sample " << channel.back();
    };
    check(host.pcm, source, a, "left stem");
    check(host.right, body, b, "right stem");
    host.Stop();
}

TEST(MusicStreamHost, ResidentLiveStemsFollowTheSameSegmentPosition) {
    CheckIndependentStems(StemRead::Resident);
}

TEST(MusicStreamHost, ADelayedLiveStemCannotPostponeItsIndependentSibling) {
    CheckIndependentStems(StemRead::Delayed);
}

TEST(MusicStreamHost, AFailedLiveStemCannotDiscardItsIndependentSibling) {
    CheckIndependentStems(StemRead::Failed);
}

TEST(MusicStreamHost, DelayedLiveStemCatchesTheClockWithNoOtherPendingListener) {
    CheckIndependentStems(StemRead::Delayed, Companion::Unchanged);
}

TEST(MusicStreamHost, LateStemCatchesTheSegmentWithBatchedReads) {
    CheckIndependentStems(StemRead::Delayed, Companion::Stream, true);
}

TEST(MusicStreamHost, IndependentlyStreamingLiveStemsCanCatchTheClockAtDifferentTimes) {
    CheckIndependentStems(StemRead::Delayed, Companion::Stream);
}

TEST(MusicStreamHost, ExternalLiveStemHeaderCannotBlockAnotherListener) {
    CheckIndependentStems(StemRead::Header);
    CheckIndependentStems(StemRead::FailedHeader);
}

void BindExternalMedia(PackBytes& external) {
    VnMediaSourceResolverV1 resolver{sizeof(resolver), 0, &external,
        +[](void* context, VnObjectId, const char*, VnByteSourceDescV1* out) -> VnResult {
            if (out) *out = static_cast<PackBytes*>(context)->Source();
            return VN_OK;
        }, +[](void*) {}};
    ASSERT_EQ(VN_OK, Vn_SetMediaSourceResolverV1(&resolver));
}

void CheckPending(bool header, bool together, bool twin = false) {
    for (const bool withdraw : {false, true}) {
        if (together && withdraw) continue;
        SCOPED_TRACE(withdraw);
        Host host;
        auto& f = host.pack;
        ScoreBuilder score(f);
        score.Range(2);
        Ref shared{};
        auto makeStem = [&](bool right, bool reuse = false) {
            const auto track = [&](Ref sound) {
                auto& m = f.music;
                const auto i = static_cast<m::U32>(m.tracks.size());
                m.tracks.push_back({m::absent, {i, 1}});
                m.clips.push_back({ObjectId(16800 + i), 1, 1 + i, 0, 0, 0, 0, 3840});
                return score.Add(Kind::Track, i, {sound});
            };
            const auto a = track(score.Sound(2, right ? 0 : source, right ? body : 0));
            const auto target = reuse ? shared : f.AddSound(ObjectId(score.serial++),
                Fixture::Stereo(2 * rate, right ? 0 : head, right ? head : 0), right);
            if (right) shared = target;
            const auto b = track(target);
            const auto ref = score.Group({a, b}, right || withdraw ? f.variableId : score.inner,
                {{.exitAt = !right && withdraw ? m::ExitAt::NextBeat : m::ExitAt::Immediate}});
            if (withdraw) {
                if (right) f.music.matchCells.back().exact = 2;
                score.ExtraCondition(right ? 1 : 2, 0);
            }
            return ref;
        };
        const auto first = makeStem(false);
        const auto second = makeStem(true);
        const auto targetIndex = f.additionalMedia.size() - 1;
        const auto third = twin ? makeStem(true, true) : Ref{};
        f.music.segments.push_back({{0, 3840, 3840}, {}});
        const auto song = twin ? score.Add(Kind::Segment, 0, {second, third, first}) :
                                 score.Add(Kind::Segment, 0, {second, first});
        f.rootId = song.stableId;
        const auto step = f.Set(score.inner, 1, 200000000);
        ActionProgramViewV1 other{};
        other.actionStableId = ObjectId(harkentest::packfoundation::kActionBase + 1);
        other.steps = &step;
        other.stepCount = other.expandedStepOccurrenceCount = other.expandedFiringCount = 1;
        other.directFeatureMask = other.transitiveFeatureMask = 1;
        other.programSemanticFingerprint = ComputeActionProgramFingerprintV1(other);
        if (header) f.externalMediaId = f.additionalMedia[targetIndex].id;
        if (together && !withdraw) f.steps = {f.Play(song), step};
        ASSERT_TRUE(f.Build(true, (together || withdraw) ? nullptr : &other));
        PackBytes init{f.init}, content{f.content}, external{f.externalBytes};
        auto& delayed = header ? external : content;
        ASSERT_NO_FATAL_FAILURE(delayed.Locate(f.additionalMedia[targetIndex].planar));
        auto config = HostConfig();
        config.prebufferMs = 1;
        harkentest::EngineSession session(config);
        ASSERT_EQ(VN_OK, session.InitResult());
        if (header) ASSERT_NO_FATAL_FAILURE(BindExternalMedia(external));
        ASSERT_NO_FATAL_FAILURE(ActivateFromBytes(host, init, content));
        ASSERT_NO_FATAL_FAILURE(host.Render(20, true));
        const auto start = host.Onset();
        ASSERT_LT(start, host.pcm.size());
        (header ? delayed.holdHeader : delayed.hold) = true;
        ASSERT_EQ(VN_OK, Vn_SetValue(f.variableId, 1));
        ASSERT_NO_FATAL_FAILURE(host.Render(9, true));
        VnActionFiringHandle writer{};
        if (withdraw) ASSERT_EQ(VN_OK, Vn_SetValue(f.variableId, 2));
        else if (!together) {
            VnPostActionDesc post{};
            post.structSize = sizeof(post);
            post.actionId = other.actionStableId;
            ASSERT_EQ(VN_OK, Vn_PostAction(&post, &writer));
        }
        ASSERT_NO_FATAL_FAILURE(host.Render(100, true));
        EXPECT_TRUE((header ? delayed.enteredHeader : delayed.entered).load());
        EXPECT_FALSE(delayed.cancelled.load());
        const auto released = host.pcm.size();
        EXPECT_FLOAT_EQ(withdraw ? source : head, host.pcm.back());
        EXPECT_FLOAT_EQ(twin ? body * 2 : body, host.right.back());
        (header ? delayed.holdHeader : delayed.hold) = false;
        ASSERT_NO_FATAL_FAILURE(host.Render(36, true));
        if (withdraw) {
            EXPECT_TRUE(std::all_of(host.pcm.begin() + start, host.pcm.end(), [](float v) { return v == source; }));
        }
        EXPECT_FLOAT_EQ(twin ? head * 2 : head, host.right.back());
#if HARKEN_ENGINE_DEV
        const auto changes = ReadChanges(host, second.stableId);
        const auto wait = std::find_if(changes.begin(), changes.end(),
            [](const auto& c) { return c.stage == VN_MUSIC_TRANSITION_WAITING; });
        const auto started = std::find_if(changes.begin(), changes.end(),
            [](const auto& c) { return c.stage == VN_MUSIC_TRANSITION_STARTED; });
        ASSERT_NE(changes.end(), wait);
        ASSERT_NE(changes.end(), started);
        EXPECT_EQ(wait->transition, started->transition);
        EXPECT_EQ(wait->receivedFrame, started->receivedFrame);
        EXPECT_EQ(wait->dueFrame, started->dueFrame);
        EXPECT_GE(started->actualStartFrame, released);
        EXPECT_EQ(1u, std::count_if(changes.begin(), changes.end(),
            [](const auto& c) { return c.stage == VN_MUSIC_TRANSITION_WAITING; }));
        if (twin) {
            const auto sibling = ReadChanges(host, third.stableId);
            const auto otherWait = std::find_if(sibling.begin(), sibling.end(),
                [](const auto& c) { return c.stage == VN_MUSIC_TRANSITION_WAITING; });
            ASSERT_NE(sibling.end(), otherWait);
            EXPECT_NE(wait->transition, otherWait->transition);
            EXPECT_EQ(wait->receivedFrame, otherWait->receivedFrame);
            EXPECT_EQ(1u, std::count_if(sibling.begin(), sibling.end(), [&](const auto& c) {
                return c.transition == otherWait->transition && c.stage == VN_MUSIC_TRANSITION_STARTED;
            }));
        }
#endif
        if (writer) EXPECT_EQ(VN_OK, Vn_ReleaseActionFiring(writer));
        host.Stop();
    }
}

TEST(MusicStreamHost, WaitingForOneListenerNeverReplacesTheMotiveOrWithdrawalOfAnother) {
    CheckPending(false, false);
}

TEST(MusicStreamHost, ADelayedIndependentWriteKeepsTheUnchangedHeaderRead) {
    CheckPending(true, false);
}

TEST(MusicStreamHost, ADelayedWriteInTheSameActionPreservesTheMotive) {
    CheckPending(false, true);
}

TEST(MusicStreamHost, TwoListenersSharingAnExternalHeaderKeepDistinctTransitionsWhileAThirdChanges) {
    CheckPending(true, false, true);
}

VnResult Control(Host& host, VnMusicActionCommand command, VnMusicActionStatusV1& status,
                 std::uint64_t position = 0) {
    VnMusicActionControlV1 control{};
    control.structSize = sizeof(control);
    control.firing = host.firing;
    control.command = command;
    control.positionFrame = position;
    status = {};
    status.structSize = sizeof(status);
    return Vn_ControlMusicAction(&control, &status);
}

enum class PausedChoice { None, Stream, Prefix, ChangedPrefix, ChangedPrefixAtCapacity, NestedAtCapacity };

void ClipAcrossPause(PausedChoice choice) {
    Host host;
    auto& f = host.pack;
    ScoreBuilder score(f);
    const auto bed = score.Sound(2, source, 0);
    auto clip = score.Sound(.125, body, 0);
    f.additionalMedia.front().stream = true;
    const bool nested = choice == PausedChoice::NestedAtCapacity;
    const bool atCapacity = choice == PausedChoice::ChangedPrefixAtCapacity || nested;
    const bool changed = choice == PausedChoice::ChangedPrefix || atCapacity;
    const bool prefix = choice == PausedChoice::Prefix || changed;
    if (choice == PausedChoice::Stream) {
        clip = score.Group({clip, score.Sound(.125, otherTarget, 0)}, {}, {});
        f.music.containers.back().mode = m::Mode::Single;
    }
    f.music.tracks.push_back({m::absent, {0, 1}});
    f.music.tracks.push_back({m::absent, {1, 1}});
    f.music.clips.push_back({ObjectId(score.serial++), 7, 17, 0, 0, 0, 0, 3840});
    f.music.clips.push_back({ObjectId(score.serial++), 7, 18, 0, 0, 0, 2400, 240});
    const auto first = score.Add(Kind::Track, 0, {bed});
    const auto second = score.Add(Kind::Track, 1, {clip});
    Ref third{}, sibling{}, single{};
    if (prefix) {
        // One tick (25 frames) earlier, this resident choice can be
        // reserved before the blocked stream in the same render block.
        single = score.Group({score.Sound(.125, otherSource, 0),
                              score.Sound(.125, otherTarget, 0)}, {}, {});
        f.music.containers.back().mode = m::Mode::Single;
        f.music.tracks.push_back({m::absent, {2, 1}});
        f.music.clips.push_back({ObjectId(score.serial++), 7, 19, 0, 0, 0, 2399, 240});
        const auto entry = nested ? score.Group({single}, {}, {}) : single;
        third = score.Add(Kind::Track, 2, {entry});
        // This independent sibling shares the same published entry.
        f.music.tracks.push_back({m::absent, {3, 1}});
        f.music.clips.push_back({ObjectId(score.serial++), 7, 20, 0, 0, 0, 2399, 240});
        sibling = score.Add(Kind::Track, 3, {score.Sound(.125, otherSeek, 0)});
    }
    f.music.segments.push_back({{0, 3840, 3840}, {}});
    const auto segment = prefix ? score.Add(Kind::Segment, 0, {first, second, third, sibling}) :
                                  score.Add(Kind::Segment, 0, {first, second});
    const auto hit = changed ? single : score.Sound(.125, 0, head);
    f.rootId = segment.stableId;
    f.steps = {f.Play(segment), f.Play(hit)};
    ASSERT_TRUE(f.RefreshReferences());
    auto step = f.steps.back();
    f.steps.pop_back();
    ActionProgramViewV1 action{};
    if (!changed) {
        step.quantizeTiming = ActionQuantizeTimingV1::NextBeat;
        step.quantizeReference = f.steps.back().target;
        step.ifSilent = ActionIfSilentV1::Drop;
        action.directFeatureMask = action.transitiveFeatureMask = 2 | 8;
    }
    action.actionStableId = ObjectId(harkentest::packfoundation::kActionBase + 1);
    action.steps = &step;
    action.stepCount = action.expandedStepOccurrenceCount = action.expandedFiringCount = 1;
    action.programSemanticFingerprint = ComputeActionProgramFingerprintV1(action);
    ASSERT_TRUE(f.Build(false, &action));
    PackBytes init{f.init}, content{f.content};
    auto config = HostConfig();
    if (atCapacity) config.maxVoices = 4;
    harkentest::EngineSession session(config);
    ASSERT_EQ(VN_OK, session.InitResult());
    ASSERT_NO_FATAL_FAILURE(content.Locate(f.additionalMedia.front().planar));
    ASSERT_NO_FATAL_FAILURE(ActivateFromBytes(host, init, content, &content));
    ASSERT_NO_FATAL_FAILURE(host.RenderTo(rate));
    const auto onset = host.Onset();
    ASSERT_LT(onset, host.pcm.size());
    while (!content.entered.load() && host.pcm.size() < onset + frame(1.25)) {
        ASSERT_NO_FATAL_FAILURE(host.Render(1, true));
    }
    ASSERT_TRUE(content.entered.load());
    if (prefix) {
        harken::detail::TimelineControlScope scope;
        ASSERT_EQ(1u, harken::detail::ActiveEngine()->musicSession->history.pending.size());
    }
    if (atCapacity) {
        // Leave only ten blocks before the stream joins the bed and both resident Clips.
        ASSERT_NO_FATAL_FAILURE(host.RenderTo(onset + frame(1.25) - 10 * block));
    }
    VnMusicActionStatusV1 status{};
    ASSERT_EQ(VN_OK, Control(host, VN_MUSIC_ACTION_PAUSE, status));
    const auto freeze = status.effectiveMixFrame;
    ASSERT_NO_FATAL_FAILURE(host.Render(31));
    ASSERT_LT(freeze, host.pcm.size());
    VnPostActionDesc post{};
    post.structSize = sizeof(post);
    post.actionId = action.actionStableId;
    VnActionFiringHandle firing{};
    std::size_t otherStart = 0;
    if (changed) {
        // Spend the first row on a different firing while the original
        // choice is released. Only its sibling should survive unchanged.
        const auto sent = host.pcm.size();
        ASSERT_EQ(VN_OK, Vn_PostAction(&post, &firing));
        ASSERT_NO_FATAL_FAILURE(host.Render(64));
        otherStart = host.Onset(sent);
        ASSERT_LT(otherStart, host.pcm.size());
    }
    content.hold.store(false);
    for (unsigned i = 0; i < 250 && !content.heads.load(); ++i)
        std::this_thread::sleep_for(1ms);
    ASSERT_EQ(1u, content.heads.load());
    ASSERT_EQ(VN_OK, Control(host, VN_MUSIC_ACTION_RESUME, status));
    const auto resume = status.effectiveMixFrame;
    const auto origin = onset + resume - freeze;
    const auto clipAt = origin + frame(1.25);
    const auto beat = origin + frame(1.5);
    // Post only once the delayed Clip has actually joined the Segment.
    ASSERT_NO_FATAL_FAILURE(host.Render(4, true));
    ASSERT_NO_FATAL_FAILURE(host.RenderTo(clipAt + 1));
    const auto aheadLevel = prefix ? (changed ? otherTarget : otherSource) + otherSeek : 0.f;
    ASSERT_NEAR(source + body + aheadLevel, host.pcm[clipAt], epsilon);
    if (!changed) ASSERT_EQ(VN_OK, Vn_PostAction(&post, &firing));
    ASSERT_NO_FATAL_FAILURE(host.RenderTo(beat + frame(.25)));
    for (auto i = onset; i < host.pcm.size(); ++i) {
        const auto base = i >= freeze && i < resume ? 0.f : source;
        const auto layer = i >= clipAt && i < clipAt + frame(.125) ? body : 0.f;
        const auto ahead = i >= clipAt - 25 && i < clipAt - 25 + frame(.125) ? aheadLevel : 0.f;
        const auto other = changed && i >= otherStart && i < otherStart + frame(.125) ? otherSource : 0.f;
        ASSERT_NEAR(base + layer + ahead + other, host.pcm[i], epsilon) << i;
        ASSERT_NEAR(!changed && i >= beat && i < beat + frame(.125) ? head : 0.f, host.right[i], epsilon) << i;
    }
    EXPECT_EQ(1u, content.heads.load());
    EXPECT_FALSE(content.failed.load());
    if (choice != PausedChoice::None) {
        harken::detail::TimelineControlScope scope;
        const auto& history = harken::detail::ActiveEngine()->musicSession->history;
        ASSERT_EQ(1u, history.committed.size());
        EXPECT_EQ(changed ? 2u : 1u, history.committed.front().draws);
        EXPECT_TRUE(history.pending.empty());
    }
    ASSERT_EQ(VN_OK, Vn_ReleaseActionFiring(firing));
    host.Stop();
}

TEST(MusicStreamHost, AClipReadAcrossPauseKeepsTheResumedBeatGrid) {
    ClipAcrossPause(PausedChoice::None);
}

TEST(MusicStreamHost, AClipReadAcrossPauseReusesTheUnchangedSelection) {
    ClipAcrossPause(PausedChoice::Stream);
}

TEST(MusicStreamHost, AClipReadAcrossPauseRestoresTheEarlierReservedChoice) {
    ClipAcrossPause(PausedChoice::Prefix);
}

TEST(MusicStreamHost, AClipReadAcrossPauseReplacesOnlyTheChangedChoiceAtASharedStart) {
    ClipAcrossPause(PausedChoice::ChangedPrefix);
}

TEST(MusicStreamHost, AClipReadAcrossPauseReplacesTheChoiceWithoutASpareVoice) {
    ClipAcrossPause(PausedChoice::ChangedPrefixAtCapacity);
    ClipAcrossPause(PausedChoice::NestedAtCapacity);
}

TEST(MusicStreamHost, AReadyTargetCannotStartWhileThePendingSwitchIsFrozen) {
    ColdSwitch test;
    auto config = HostConfig();
    config.prebufferMs = 1;
    harkentest::EngineSession session(config);
    ASSERT_EQ(VN_OK, session.InitResult());
    ASSERT_NE(nullptr, harken::detail::ActiveEngine());
    ASSERT_NO_FATAL_FAILURE(test.Start(false));
    auto& host = test.host;
    VnMusicActionStatusV1 status;
    ASSERT_EQ(VN_OK, Control(host, VN_MUSIC_ACTION_PAUSE, status));
    const auto pause = status.effectiveMixFrame;
    ASSERT_GE(pause, host.pcm.size());
    ASSERT_NO_FATAL_FAILURE(host.Render(24));
    ASSERT_LT(pause, host.pcm.size());
    ASSERT_EQ(VN_OK, Control(host, VN_MUSIC_ACTION_QUERY, status));
    ASSERT_EQ(VN_MUSIC_ACTION_PAUSED, status.state);
    const auto position = status.positionFrame;
    test.content.hold.store(false);
    for (unsigned i = 0; i < 160 && !test.content.heads.load(); ++i)
        std::this_thread::sleep_for(1ms);
    ASSERT_EQ(1u, test.content.heads.load());
    ASSERT_NO_FATAL_FAILURE(host.Render(96));
    ASSERT_EQ(VN_OK, Control(host, VN_MUSIC_ACTION_QUERY, status));
    EXPECT_EQ(position, status.positionFrame);
    ASSERT_EQ(VN_OK, Control(host, VN_MUSIC_ACTION_RESUME, status));
    const auto resume = status.effectiveMixFrame;
    ASSERT_GE(resume, host.pcm.size());
    ASSERT_NO_FATAL_FAILURE(host.Render(48));
    ASSERT_LT(resume, host.pcm.size());
    ASSERT_NEAR(source, host.pcm[pause - 1], epsilon);
    EXPECT_TRUE(std::all_of(host.pcm.begin() + pause, host.pcm.begin() + resume, [](float x) { return x == 0; }));
    const auto first = std::find_if(host.right.begin(), host.right.end(), [](float x) { return x != 0; });
    ASSERT_NE(host.right.end(), first);
    ASSERT_GE(static_cast<unsigned>(first - host.right.begin()), resume);
    EXPECT_NEAR(head, *first, epsilon);
    EXPECT_EQ(1u, test.content.heads.load());
    host.Stop();
}

TEST(MusicStreamHost, SeekingWhileTheSwitchWaitsInvalidatesTheOldStartAndRejectsConcurrentControls) {
    ColdSwitch test;
    auto config = HostConfig();
    config.prebufferMs = 1;
    harkentest::EngineSession session(config);
    ASSERT_EQ(VN_OK, session.InitResult());
    ASSERT_NE(nullptr, harken::detail::ActiveEngine());
    ASSERT_NO_FATAL_FAILURE(test.Start(false));
    auto& host = test.host;
    VnMusicActionStatusV1 status;
    ASSERT_EQ(VN_OK, Control(host, VN_MUSIC_ACTION_QUERY, status));
    const auto generation = status.transportGeneration;
    test.content.holdSeek.store(true);
    // Complete the old I/O while its result is still private. Submit the
    // new control before allowing another service window to adopt the old one.
    test.content.hold.store(false);
    for (unsigned i = 0; i < 160 && !test.content.heads.load(); ++i)
        std::this_thread::sleep_for(1ms);
    ASSERT_EQ(1u, test.content.heads.load());
    ASSERT_EQ(VN_OK, Control(host, VN_MUSIC_ACTION_SEEK, status, rate));
    ASSERT_EQ(VN_MUSIC_ACTION_SEEKING, status.state);
    EXPECT_EQ(VN_IN_USE, Control(host, VN_MUSIC_ACTION_PAUSE, status));
    EXPECT_EQ(VN_IN_USE, Control(host, VN_MUSIC_ACTION_SEEK, status, 2 * rate));
    ASSERT_NO_FATAL_FAILURE(host.Render(24));
    EXPECT_NEAR(source, host.pcm.back(), epsilon);
    for (unsigned i = 0; i < 160 && !test.content.enteredSeek.load(); ++i) {
        ASSERT_NO_FATAL_FAILURE(host.Render(1, true));
    }
    ASSERT_TRUE(test.content.enteredSeek.load());
    ASSERT_NO_FATAL_FAILURE(host.Render(32));
    ASSERT_EQ(VN_OK, Control(host, VN_MUSIC_ACTION_QUERY, status));
    EXPECT_EQ(VN_MUSIC_ACTION_SEEKING, status.state);
    EXPECT_NEAR(source, host.pcm.back(), epsilon);
    const auto release = host.pcm.size();
    test.content.holdSeek.store(false);
    for (unsigned i = 0; i < 192; ++i) {
        ASSERT_NO_FATAL_FAILURE(host.Render(1, true));
        ASSERT_EQ(VN_OK, Control(host, VN_MUSIC_ACTION_QUERY, status));
        if (status.state != VN_MUSIC_ACTION_SEEKING) break;
    }
    ASSERT_EQ(VN_OK, status.result);
    ASSERT_EQ(VN_MUSIC_ACTION_PLAYING, status.state);
    ASSERT_GT(status.transportGeneration, generation);
    const auto at = status.effectiveMixFrame;
    ASSERT_GE(at, release);
    ASSERT_LT(at, host.pcm.size());
    ASSERT_NO_FATAL_FAILURE(host.Render(8));
    EXPECT_TRUE(std::all_of(host.right.begin(), host.right.begin() + at, [](float value) { return value == 0; }));
    EXPECT_NEAR(source, host.pcm[at - 1], epsilon);
    EXPECT_NEAR(0.f, host.pcm[at], epsilon);
    EXPECT_NEAR(seekMarker, host.right[at], epsilon);
    EXPECT_NEAR(body, host.right[at + 1], epsilon);
    EXPECT_EQ(host.right.end(), std::find(host.right.begin(), host.right.end(), head));
    host.Stop();
}

TEST(MusicStreamHost, APausedFiringStillSettlesAMissedFixedRead) {
    Host host;
    auto& f = host.pack;
    ScoreBuilder score(f);
    const auto a = score.Group({score.Sound(2, source, 0)}, {}, {});
    const auto b = score.Group({score.Sound(1, 0, body)}, {}, {});
    f.additionalMedia.front().stream = true;
    f.steps = {f.Play(a), f.Play(b, 1000000000ull)};
    PackBytes init{f.init}, content{f.content};
    harkentest::EngineSession session(HostConfig());
    ASSERT_EQ(VN_OK, session.InitResult());
    ASSERT_TRUE(f.Build());
    ASSERT_NO_FATAL_FAILURE(content.Locate(f.additionalMedia.front().planar));
    ASSERT_NO_FATAL_FAILURE(ActivateFromBytes(host, init, content, &content));
    ASSERT_NO_FATAL_FAILURE(host.Render(18));
    VnMusicActionStatusV1 status{};
    ASSERT_EQ(VN_OK, Control(host, VN_MUSIC_ACTION_PAUSE, status));
    ASSERT_NO_FATAL_FAILURE(host.RenderTo(frame(1.2)));
    VnActionStepResult missed{sizeof(missed)};
    ASSERT_EQ(VN_OK, Vn_QueryActionStep(host.firing, 1, &missed));
    EXPECT_EQ(VN_ACTION_STEP_FAILED, missed.state);
    content.hold.store(false);
    ASSERT_EQ(VN_OK, Control(host, VN_MUSIC_ACTION_RESUME, status));
    EXPECT_EQ(1u, status.rootCount);
    const auto resume = status.effectiveMixFrame;
    ASSERT_NO_FATAL_FAILURE(host.RenderTo(resume + frame(2.1)));
    Sample(host, resume, source, 0);
    EXPECT_TRUE(std::all_of(host.right.begin(), host.right.end(), [](float s) { return s == 0; }));
    VnActionFiringInfo info{sizeof(info)};
    ASSERT_EQ(VN_OK, Vn_QueryActionFiring(host.firing, &info));
    EXPECT_EQ(VN_ACTION_TERMINAL_DEADLINE, info.terminalReason);
    host.CheckEnd(VN_ACTION_OUTCOME_SUCCEEDED_WITH_STEP_FAILURE);
}

TEST(MusicStreamHost, ADelayedRootJoiningDuringIOSharesThePendingSeekCut) {
    ColdSwitch test;
    auto config = HostConfig();
    config.prebufferMs = 1;
    harkentest::EngineSession session(config);
    ASSERT_EQ(VN_OK, session.InitResult());
    ASSERT_NO_FATAL_FAILURE(test.Start(true, 1500000000ull));
    auto& host = test.host;
    test.content.holdSeek.store(true);
    test.content.hold.store(false);
    for (unsigned i = 0; i < 160 && !test.content.heads.load(); ++i)
        std::this_thread::sleep_for(1ms);
    ASSERT_EQ(1u, test.content.heads.load());
    VnMusicActionStatusV1 status{};
    ASSERT_EQ(VN_OK, Control(host, VN_MUSIC_ACTION_SEEK, status, rate));
    ASSERT_EQ(VN_MUSIC_ACTION_SEEKING, status.state);
    ASSERT_EQ(1u, status.rootCount);
    ASSERT_NO_FATAL_FAILURE(host.RenderTo(frame(1.6)));
    VnActionStepResult second{sizeof(second)};
    ASSERT_EQ(VN_OK, Vn_QueryActionStep(host.firing, 1, &second));
    ASSERT_EQ(VN_ACTION_STEP_ACTIVE, second.state) << second.result;
    ASSERT_EQ(VN_OK, Control(host, VN_MUSIC_ACTION_QUERY, status));
    ASSERT_EQ(2u, status.rootCount);
    ASSERT_EQ(VN_MUSIC_ACTION_SEEKING, status.state);
    test.content.holdSeek.store(false);
    for (unsigned i = 0; i < 192 && status.state == VN_MUSIC_ACTION_SEEKING; ++i) {
        ASSERT_NO_FATAL_FAILURE(host.Render(1, true));
        ASSERT_EQ(VN_OK, Control(host, VN_MUSIC_ACTION_QUERY, status));
    }
    ASSERT_EQ(VN_OK, status.result);
    ASSERT_EQ(VN_MUSIC_ACTION_PLAYING, status.state);
    Sample(host, status.effectiveMixFrame, otherSeek, seekMarker);
    host.Stop();
}

TEST(MusicStreamHost, SeekingWhileFrozenRestartsBothRootsAtOneResumeSample) {
    ColdSwitch test;
    auto config = HostConfig();
    config.prebufferMs = 1;
    harkentest::EngineSession session(config);
    ASSERT_EQ(VN_OK, session.InitResult());
    ASSERT_NE(nullptr, harken::detail::ActiveEngine());
    ASSERT_NO_FATAL_FAILURE(test.Start(true));
    auto& host = test.host;
    VnMusicActionStatusV1 status;
    ASSERT_EQ(VN_OK, Control(host, VN_MUSIC_ACTION_PAUSE, status));
    const auto pause = status.effectiveMixFrame;
    ASSERT_EQ(2u, status.rootCount);
    const auto generation = status.transportGeneration;
    ASSERT_NO_FATAL_FAILURE(host.Render(24));
    ASSERT_LT(pause, host.pcm.size());
    test.content.holdSeek.store(true);
    ASSERT_EQ(VN_OK, Control(host, VN_MUSIC_ACTION_SEEK, status, rate));
    ASSERT_EQ(VN_MUSIC_ACTION_SEEKING, status.state);
    EXPECT_EQ(VN_IN_USE, Control(host, VN_MUSIC_ACTION_RESUME, status));
    EXPECT_EQ(VN_IN_USE, Control(host, VN_MUSIC_ACTION_SEEK, status, rate / 2));
    ASSERT_NO_FATAL_FAILURE(host.Render(32));
    ASSERT_EQ(VN_OK, Control(host, VN_MUSIC_ACTION_QUERY, status));
    ASSERT_EQ(VN_MUSIC_ACTION_SEEKING, status.state);
    test.content.hold.store(false);
    test.content.holdSeek.store(false);
    for (unsigned i = 0; i < 192; ++i) {
        ASSERT_NO_FATAL_FAILURE(host.Render(1, true));
        ASSERT_EQ(VN_OK, Control(host, VN_MUSIC_ACTION_QUERY, status));
        if (status.state != VN_MUSIC_ACTION_SEEKING) break;
    }
    ASSERT_EQ(VN_OK, status.result);
    ASSERT_EQ(VN_MUSIC_ACTION_PAUSED, status.state);
    EXPECT_EQ(2u, status.rootCount);
    EXPECT_EQ(rate, status.positionFrame);
    EXPECT_GT(status.transportGeneration, generation);
    ASSERT_NO_FATAL_FAILURE(host.Render(24));
    ASSERT_EQ(VN_OK, Control(host, VN_MUSIC_ACTION_RESUME, status));
    const auto resume = status.effectiveMixFrame;
    ASSERT_GE(resume, host.pcm.size());
    ASSERT_NO_FATAL_FAILURE(host.Render(24));
    ASSERT_LT(resume + 1, host.pcm.size());
    EXPECT_TRUE(std::all_of(host.pcm.begin() + pause, host.pcm.begin() + resume, [](float x) { return x == 0; }));
    EXPECT_TRUE(std::all_of(host.right.begin(), host.right.begin() + resume, [](float x) { return x == 0; }));
    EXPECT_NEAR(otherSeek, host.pcm[resume], epsilon);
    EXPECT_NEAR(seekMarker, host.right[resume], epsilon);
    EXPECT_NEAR(otherTarget, host.pcm[resume + 1], epsilon);
    EXPECT_NEAR(body, host.right[resume + 1], epsilon);
    host.Stop();
}

TEST(MusicStreamHost, LateTargetKeepsSourceAndTransfersTheExactFirstSample) {
    RunCold(false, false);
}

TEST(MusicStreamHost, ReversingWhileThePayloadIsBlockedCancelsAndCanRetry) {
    RunCold(false, true);
}

TEST(MusicStreamHost, ResidentRootSwitchesWhileItsSiblingIsStillBuffering) {
    RunCold(true, false);
}

void CheckFrozenSeekCapacity(bool audible) {
    ColdSwitch test;
    auto config = HostConfig();
    config.maxStreams = 1;
    config.prebufferMs = 1;
    harkentest::EngineSession session(config);
    ASSERT_EQ(VN_OK, session.InitResult());
    auto* engine = harken::detail::ActiveEngine();
    ASSERT_NE(nullptr, engine);
    ASSERT_NO_FATAL_FAILURE(test.Start(true));
    auto& host = test.host;
    if (audible) {
        test.content.hold.store(false);
        for (unsigned i = 0; i < 96 && host.right.back() != body; ++i)
            ASSERT_NO_FATAL_FAILURE(host.Render(1, true));
        ASSERT_FLOAT_EQ(body, host.right.back());
    }
    // The only ring belongs either to an unheard switch or to a live voice.
    ASSERT_EQ(0u, engine->streams.FreeSlotCount());
    VnMusicActionStatusV1 status;
    ASSERT_EQ(VN_OK, Control(host, VN_MUSIC_ACTION_PAUSE, status));
    const auto pause = status.effectiveMixFrame;
    ASSERT_NO_FATAL_FAILURE(host.Render(24));
    ASSERT_EQ(VN_OK, Control(host, VN_MUSIC_ACTION_QUERY, status));
    ASSERT_EQ(VN_MUSIC_ACTION_PAUSED, status.state);
    const auto position = status.positionFrame;
    const auto generation = status.transportGeneration;
    EXPECT_EQ(VN_NO_STREAM, Control(host, VN_MUSIC_ACTION_SEEK, status, rate));
    ASSERT_NO_FATAL_FAILURE(host.Render(24));
    ASSERT_EQ(VN_OK, Control(host, VN_MUSIC_ACTION_QUERY, status));
    EXPECT_EQ(2u, status.rootCount);
    EXPECT_EQ(VN_MUSIC_ACTION_PAUSED, status.state);
    EXPECT_EQ(position, status.positionFrame);
    EXPECT_EQ(generation, status.transportGeneration);
    ASSERT_EQ(VN_OK, Control(host, VN_MUSIC_ACTION_RESUME, status));
    const auto resume = status.effectiveMixFrame;
    ASSERT_NO_FATAL_FAILURE(host.Render(24, true));
    ASSERT_LT(resume, host.pcm.size());
    EXPECT_TRUE(std::all_of(host.pcm.begin() + pause, host.pcm.begin() + resume, [](float x) { return x == 0; }));
    EXPECT_TRUE(std::all_of(host.right.begin() + pause, host.right.begin() + resume, [](float x) { return x == 0; }));
    EXPECT_FLOAT_EQ(audible ? otherTarget : source + otherTarget, host.pcm[resume]);
    EXPECT_FLOAT_EQ(audible ? body : 0.f, host.right[resume]);

    // Withdraw the old switch, then retry at the very same position with
    // a delayed read. A free ring with no payload yet must still be awaited.
    ASSERT_EQ(VN_OK, Vn_SetValue(host.pack.variableId, 0.f));
    for (unsigned i = 0; i < 96 && (!engine->streams.FreeSlotCount() ||
            host.pcm.back() != source + otherSource); ++i)
        ASSERT_NO_FATAL_FAILURE(host.Render(1, true));
    ASSERT_EQ(1u, engine->streams.FreeSlotCount());
    ASSERT_FLOAT_EQ(source + otherSource, host.pcm.back());
    test.content.hold.store(false);
    ASSERT_EQ(VN_OK, Control(host, VN_MUSIC_ACTION_PAUSE, status));
    ASSERT_NO_FATAL_FAILURE(host.Render(24));
    test.content.holdSeek.store(true);
    ASSERT_EQ(VN_OK, Vn_SetValue(host.pack.variableId, 1.f));
    ASSERT_EQ(VN_OK, Control(host, VN_MUSIC_ACTION_SEEK, status, rate));
    ASSERT_EQ(VN_MUSIC_ACTION_SEEKING, status.state);
    for (unsigned i = 0; i < 96 && !test.content.enteredSeek.load(); ++i)
        ASSERT_NO_FATAL_FAILURE(host.Render(1, true));
    ASSERT_TRUE(test.content.enteredSeek.load());
    ASSERT_EQ(VN_IN_USE, Control(host, VN_MUSIC_ACTION_RESUME, status));
    test.content.holdSeek.store(false);
    for (unsigned i = 0; i < 96; ++i) {
        ASSERT_NO_FATAL_FAILURE(host.Render(1, true));
        ASSERT_EQ(VN_OK, Control(host, VN_MUSIC_ACTION_QUERY, status));
        if (status.state != VN_MUSIC_ACTION_SEEKING) break;
    }
    ASSERT_EQ(VN_MUSIC_ACTION_PAUSED, status.state);
    ASSERT_EQ(VN_OK, status.result);
    EXPECT_EQ(rate, status.positionFrame);
    EXPECT_GT(status.transportGeneration, generation);
    ASSERT_EQ(VN_OK, Control(host, VN_MUSIC_ACTION_RESUME, status));
    const auto second = status.effectiveMixFrame;
    ASSERT_NO_FATAL_FAILURE(host.Render(24, true));
    ASSERT_LT(second, host.pcm.size());
    EXPECT_FLOAT_EQ(otherSeek, host.pcm[second]);
    EXPECT_FLOAT_EQ(seekMarker, host.right[second]);
    host.Stop();
}

TEST(MusicStreamHost, PausedSeekCannotWaitForItsOwnPlayingStreamSlot) {
    CheckFrozenSeekCapacity(true);
}

TEST(MusicStreamHost, PausedSeekCannotWaitForItsOwnUnheardTargetSlot) {
    CheckFrozenSeekCapacity(false);
}

TEST(MusicStreamHost, FailedSecondSeekRootReleasesTheFirstPrivateRing) {
    Host host;
    auto& f = host.pack;
    f.MakeTwoSounds(Fixture::Stereo(frames, source, 0), Fixture::Stereo(frames, 0, body));
    f.additionalMedia.front().stream = true;
    f.music.containers.front().rules = {0, 1};
    f.music.rules.push_back({.stableRuleOrdinal = 1, .exitAt = m::ExitAt::Immediate});
    SecondRoot(f);
    f.additionalMedia.back().stream = true;
    f.externalMediaId = f.additionalMedia.back().id;
    ASSERT_TRUE(f.Build());
    PackBytes init{f.init}, content{f.content}, external{f.externalBytes};
    ASSERT_NO_FATAL_FAILURE(external.Locate(f.additionalMedia.back().planar));
    auto config = HostConfig();
    config.maxStreams = 1;
    config.prebufferMs = 1;
    harkentest::EngineSession session(config);
    ASSERT_EQ(VN_OK, session.InitResult());
    auto* engine = harken::detail::ActiveEngine();
    ASSERT_NE(nullptr, engine);
    const VnMediaSourceResolverV1 resolver{sizeof(VnMediaSourceResolverV1), 0, &external,
        +[](void* context, VnObjectId id, const char*, VnByteSourceDescV1* out) -> VnResult {
            if (id != ObjectId(12003)) return VN_CONTENT_NOT_LOADED;
            if (out) *out = static_cast<PackBytes*>(context)->Source();
            return VN_OK;
        }, +[](void*) {}};
    ASSERT_EQ(VN_OK, Vn_SetMediaSourceResolverV1(&resolver));
    ASSERT_NO_FATAL_FAILURE(ActivateFromBytes(host, init, content));
    ASSERT_NO_FATAL_FAILURE(host.Render(24));
    ASSERT_FLOAT_EQ(source + otherSource, host.pcm.back());
    ASSERT_EQ(1u, engine->streams.FreeSlotCount());
    VnMusicActionStatusV1 status;
    ASSERT_EQ(VN_OK, Control(host, VN_MUSIC_ACTION_PAUSE, status));
    const auto generation = status.transportGeneration;
    ASSERT_NO_FATAL_FAILURE(host.Render(24));
    external.holdHeader.store(true);
    ASSERT_EQ(VN_OK, Vn_SetValue(f.variableId, 1.f));
    ASSERT_EQ(VN_OK, Control(host, VN_MUSIC_ACTION_SEEK, status, rate));
    ASSERT_EQ(VN_MUSIC_ACTION_SEEKING, status.state);
    for (unsigned i = 0; i < 96 && !external.enteredHeader.load(); ++i)
        ASSERT_NO_FATAL_FAILURE(host.Render(1, true));
    ASSERT_TRUE(external.enteredHeader.load());
    // Root one has privately acquired the sole ring. The second root's
    // capacity deficit becomes known only after its external header arrives.
    ASSERT_EQ(0u, engine->streams.FreeSlotCount());
    ASSERT_EQ(VN_IN_USE, Control(host, VN_MUSIC_ACTION_RESUME, status));
    external.holdHeader.store(false);
    for (unsigned i = 0; i < 96; ++i) {
        ASSERT_NO_FATAL_FAILURE(host.Render(1, true));
        ASSERT_EQ(VN_OK, Control(host, VN_MUSIC_ACTION_QUERY, status));
        if (status.state != VN_MUSIC_ACTION_SEEKING && engine->streams.FreeSlotCount()) break;
    }
    EXPECT_EQ(VN_NO_STREAM, status.result);
    EXPECT_EQ(1u, engine->streams.FreeSlotCount());
    EXPECT_EQ(2u, status.rootCount);
    EXPECT_EQ(VN_MUSIC_ACTION_PAUSED, status.state);
    EXPECT_EQ(generation, status.transportGeneration);
    ASSERT_EQ(VN_OK, Vn_SetValue(f.variableId, 0.f));
    ASSERT_EQ(VN_OK, Control(host, VN_MUSIC_ACTION_RESUME, status));
    const auto resume = status.effectiveMixFrame;
    ASSERT_NO_FATAL_FAILURE(host.Render(24));
    ASSERT_LT(resume, host.pcm.size());
    EXPECT_FLOAT_EQ(source + otherSource, host.pcm[resume]);
    EXPECT_FLOAT_EQ(0.f, host.right[resume]);
    host.Stop();
}


TEST(MusicStreamHost, AnOccupiedStreamSlotRejectsTheSwitchWithoutStoppingItsSource) {
    Host host;
    auto& f = host.pack;
    f.MakeTwoSounds(Fixture::Stereo(frames, source, 0), Fixture::Stereo(frames, 0, body), true);
    f.music.containers.front().rules = {0, 1};
    f.music.rules.push_back({.stableRuleOrdinal = 1, .exitAt = m::ExitAt::Immediate});
    ASSERT_TRUE(f.Build());
    PackBytes init{f.init}, content{f.content};
    auto config = HostConfig();
    config.maxStreams = 1;
    config.prebufferMs = 1;
    harkentest::EngineSession session(config);
    ASSERT_EQ(VN_OK, session.InitResult());
    ASSERT_NO_FATAL_FAILURE(ActivateFromBytes(host, init, content));
    ASSERT_NO_FATAL_FAILURE(host.Render(24, true));
    ASSERT_FLOAT_EQ(source, host.pcm.back());
    const auto start = host.pcm.size();
    ASSERT_EQ(VN_OK, Vn_SetValue(f.variableId, 1));
    ASSERT_NO_FATAL_FAILURE(host.Render(40, true));
    EXPECT_TRUE(std::all_of(host.pcm.begin() + start, host.pcm.end(), [](float v) { return v == source; }));
    EXPECT_TRUE(std::all_of(host.right.begin() + start, host.right.end(), [](float v) { return v == 0; }));
#if HARKEN_ENGINE_DEV
    const auto changes = ReadChanges(host, f.rootId);
    EXPECT_EQ(1, std::count_if(changes.begin(), changes.end(), [](const auto& c) {
        return c.stage == VN_MUSIC_TRANSITION_FAILED && c.result == VN_NO_STREAM;
    }));
    EXPECT_TRUE(std::none_of(changes.begin(), changes.end(), [](const auto& c) {
        return c.stage == VN_MUSIC_TRANSITION_STARTED;
    }));
#endif
    host.Stop();
}

// Each independent listener owns one bit of the mix. Its source is on the
// left and its target on the right, so gaps and double starts are observable.
std::array<Ref, 3> AddListenerStems(Fixture& f, unsigned count, unsigned streamMask, m::ExitAt exit,
                                   bool splitLast = false) {
    ScoreBuilder score(f);
    constexpr auto ticks = 3 * 1920;
    const auto track = [&](Ref sound) {
        const auto index = static_cast<m::U32>(f.music.tracks.size());
        if (splitLast && index == 3) {
            // The first beat and the next one use different Sounds.
            f.additionalMedia.back().stream = true;
            const auto more = score.Sound(2.5, 0, 2 * otherSource);
            f.music.tracks.push_back({m::absent, {index, 2}});
            f.music.clips.push_back({ObjectId(16800 + index), 1, 1 + index, 0, 0, 0, 0, 1728});
            f.music.clips.push_back({ObjectId(16801 + index), 1, 2 + index, 1, 1, 1, 1728, ticks - 1728});
            return score.Add(Kind::Track, index, {sound, more});
        }
        f.music.tracks.push_back({m::absent, {index, 1}});
        f.music.clips.push_back({ObjectId(16800 + index), 1, 1 + index, 0, 0, 0, 0, ticks});
        return score.Add(Kind::Track, index, {sound});
    };
    std::array<Ref, 3> owners{};
    for (unsigned i = 0; i < count; ++i) {
        const auto weight = otherSource * (1u << i);
        const auto a = track(score.Sound(3, weight, 0));
        const auto b = track(score.Sound(3, 0, splitLast && i == 1 ? weight * .25f : weight));
        f.additionalMedia.back().stream = (streamMask & (1u << i)) != 0;
        owners[i] = score.Group({a, b}, f.variableId, {{.exitAt = exit}});
    }
    f.music.segments.push_back({{0, ticks, ticks}, {}});
    f.rootId = (count == 2 ? score.Add(Kind::Segment, 0, {owners[0], owners[1]}) :
        score.Add(Kind::Segment, 0, {owners[0], owners[1], owners[2]})).stableId;
    return owners;
}

void CheckListenerCapacity(unsigned count, unsigned spareVoices, unsigned streamMask, m::ExitAt exit, bool batched = false) {
    Host host;
    auto& f = host.pack;
    const auto owners = AddListenerStems(f, count, streamMask, exit);
    ASSERT_TRUE(f.Build());
    PackBytes init{f.init}, content{f.content};
    if (batched) {
        PackBytes other{f.content};
        ASSERT_NO_FATAL_FAILURE(content.Locate(f.additionalMedia[0].planar));
        ASSERT_NO_FATAL_FAILURE(other.Locate(f.additionalMedia[2].planar));
        content.first = std::min(content.first, other.first);
        content.last = std::max(content.last, other.last);
    }
    auto config = HostConfig();
    config.prebufferMs = 1;
    config.maxStreams = 1;
    config.maxVoices = count + spareVoices;
    harkentest::EngineSession session(config);
    ASSERT_EQ(VN_OK, session.InitResult());
    ASSERT_NO_FATAL_FAILURE(ActivateFromBytes(host, init, content));
    ASSERT_NO_FATAL_FAILURE(host.Render(24));
    const auto all = (1u << count) - 1;
    const auto sent = host.pcm.size();
    Sample(host, sent - 1, all * otherSource, 0);
    ASSERT_EQ(VN_OK, Vn_SetValue(f.variableId, 1));
    if (batched) {
        ASSERT_NO_FATAL_FAILURE(RenderWithBatchedReads(host, content, 8, 96, true));
    } else {
        ASSERT_NO_FATAL_FAILURE(host.Render(exit == m::ExitAt::Immediate ? 56 : 120, streamMask != 0));
    }

    // Do not prescribe a winner between independent listeners. Each can
    // move at most once, and all Source bits must survive until that move.
    unsigned switched = 0;
    for (auto i = sent; i < host.pcm.size(); ++i) {
        const auto bits = static_cast<unsigned>(std::lround(host.right[i] / otherSource));
        ASSERT_LE(bits, all) << i;
        ASSERT_EQ(switched, bits & switched) << i;
        ASSERT_FLOAT_EQ(bits * otherSource, host.right[i]) << i;
        ASSERT_FLOAT_EQ((all ^ bits) * otherSource, host.pcm[i]) << i;
        switched = bits;
    }
    const bool streamLimit = streamMask == 3 && spareVoices > 1;
    unsigned successes = 0;
    for (unsigned i = 0; i < count; ++i) {
        SCOPED_TRACE(i);
        const bool entered = (switched & (1u << i)) != 0;
        successes += entered;
#if HARKEN_ENGINE_DEV
        const auto changes = ReadChanges(host, owners[i].stableId);
        const auto total = [&](auto stage) {
            return std::count_if(changes.begin(), changes.end(), [stage](const auto& c) { return c.stage == stage; });
        };
        EXPECT_EQ(entered, total(VN_MUSIC_TRANSITION_STARTED));
        EXPECT_EQ(entered, total(VN_MUSIC_TRANSITION_SYNCED));
        EXPECT_EQ(entered, total(VN_MUSIC_TRANSITION_COMPLETE));
        EXPECT_EQ(!entered, total(VN_MUSIC_TRANSITION_FAILED));
        for (const auto& row : changes) {
            if (row.stage != VN_MUSIC_TRANSITION_FAILED) continue;
            EXPECT_EQ(streamLimit ? VN_NO_STREAM : VN_NO_VOICE, row.result);
            EXPECT_TRUE(std::none_of(changes.begin(), changes.end(), [&](const auto& c) {
                return c.transition == row.transition && c.attempt == row.attempt &&
                       c.stage == VN_MUSIC_TRANSITION_CANCELLED;
            }));
        }
#endif
    }
    EXPECT_EQ(streamLimit ? 1u : spareVoices, successes);
    host.Stop();
}

TEST(MusicStreamHost, ThreeIndependentListenersUseEveryAvailableVoiceAndReportEachRefusal) {
    for (unsigned extra : {0u, 1u, 2u}) {
        SCOPED_TRACE(extra);
        ASSERT_NO_FATAL_FAILURE(CheckListenerCapacity(3, extra, 0, m::ExitAt::Immediate));
    }
}

TEST(MusicStreamHost, TheOnlyStreamSlotMakesProgressWithBatchedReads) {
    CheckListenerCapacity(2, 2, 3, m::ExitAt::Immediate, true);
}

TEST(MusicStreamHost, LosingOneStreamSlotDoesNotDiscardTheOtherListenersRead) {
    CheckListenerCapacity(2, 2, 3, m::ExitAt::Immediate);
}

TEST(MusicStreamHost, AStreamAndResidentListenerCanUseTheLastVoiceOnce) {
    CheckListenerCapacity(2, 1, 1, m::ExitAt::Immediate);
}

TEST(MusicStreamHost, RefusingAPreparedBeatReportsFailureWithoutASecondCancellation) {
    CheckListenerCapacity(2, 1, 0, m::ExitAt::NextBeat);
}

enum class ReadTiming { SecondBeat, ThirdBeat, AcrossClips, DuringOpening };

void CheckScheduledLiveReads(unsigned delayedMask, bool bothStreaming = false, unsigned held = 0,
                             ReadTiming timing = ReadTiming::SecondBeat) {
    const bool splitLast = timing == ReadTiming::AcrossClips;
    const bool opening = timing == ReadTiming::DuringOpening;
    const bool waitAnotherBeat = timing == ReadTiming::ThirdBeat || opening;
    Host host;
    auto& f = host.pack;
    const auto owners = AddListenerStems(f, 2, bothStreaming ? 3u : delayedMask, m::ExitAt::NextBeat, splitLast);
    ASSERT_TRUE(f.Build());
    PackBytes init{f.init}, content{f.content};
    ASSERT_NO_FATAL_FAILURE(content.Locate(f.additionalMedia[delayedMask == 2 ? 2 : 0].planar));
    if (delayedMask == 3) {
        PackBytes other{f.content};
        ASSERT_NO_FATAL_FAILURE(other.Locate(f.additionalMedia[2].planar));
        if (held) {
            const auto& lastReader = held == 1 && !splitLast ? content : other;
            const auto chunk = lastReader.chunkFrames;
            content.seek = lastReader.first + (rate / 2 / chunk) * chunk * 2 * sizeof(float);
            content.holdSeek.store(true);
        }
        content.first = std::min(content.first, other.first);
        content.last = std::max(content.last, other.last);
        if (splitLast) {
            PackBytes later{f.content};
            ASSERT_NO_FATAL_FAILURE(later.Locate(f.additionalMedia[3].planar));
            content.first = std::min(content.first, later.first);
            content.last = std::max(content.last, later.last);
        }
    }
    auto config = HostConfig();
    config.prebufferMs = 1;
    config.maxVoices = 4;
    config.maxStreams = 2;
    harkentest::EngineSession session(config);
    ASSERT_EQ(VN_OK, session.InitResult());
    ASSERT_NO_FATAL_FAILURE(ActivateFromBytes(host, init, content));
    ASSERT_NO_FATAL_FAILURE(host.Render(24));
    const auto onset = host.Onset();
    ASSERT_LT(onset, host.pcm.size());
    const auto first = onset + rate / 2;
    const auto second = onset + rate;
    content.readOnCaller.store(false);
    content.hold.store(true);
    ASSERT_EQ(VN_OK, Vn_SetValue(f.variableId, 1));
    // Release the payload between the two beats. The other listener
    // must be free to use the first beat while this read is in flight.
    ASSERT_NO_FATAL_FAILURE(host.Render(110, true));
    (splitLast ? content.holdSeek : content.hold).store(false);
    ASSERT_TRUE(content.entered.load());
    ASSERT_FALSE(content.failed.load() || content.readOnCaller.load());
    ASSERT_GT(host.pcm.size(), first);
    ASSERT_LT(host.pcm.size(), second);
    const unsigned ready = 3u ^ delayedMask;
    Sample(host, first, delayedMask * otherSource, ready * otherSource);
    const auto third = second + rate / 2;
    const auto secondPending = waitAnotherBeat ? held : 0u;
    if (held) {
        // Let exactly one of the two readers request its next beat.
        ASSERT_TRUE(content.enteredSeek.load());
        if (opening) {
            // At block 182 the scheduled sibling enters the preparation
            // window. Resolve the other read just before that pass, but
            // keep its new sample range unavailable until after beat two.
            ASSERT_NO_FATAL_FAILURE(host.Render(47, true));
            content.hold.store(true);
            content.holdSeek.store(false);
            harkentest::ElapseHostTime(std::chrono::milliseconds(18));
            ASSERT_NO_FATAL_FAILURE(host.Render(18, true));
            content.hold.store(false);
        } else {
            ASSERT_NO_FATAL_FAILURE(host.Render(waitAnotherBeat ? 92 : 12, true));
            (splitLast ? content.hold : content.holdSeek).store(false);
        }
    }
    ASSERT_NO_FATAL_FAILURE(host.Render(opening ? 122 : held ? 108 : 120, true));
    if (splitLast) EXPECT_EQ(1u, content.seekReads.load());
    ASSERT_GT(host.pcm.size(), second);
    Sample(host, second, secondPending * otherSource, (3u ^ secondPending) * otherSource);
    if (waitAnotherBeat) {
        ASSERT_GT(host.pcm.size(), third);
        Sample(host, third, 0, 3 * otherSource);
    }
#if HARKEN_ENGINE_DEV
    for (unsigned i = 0; i < 2; ++i) {
        SCOPED_TRACE(i);
        const auto changes = ReadChanges(host, owners[i].stableId);
        unsigned started = 0, synced = 0;
        const auto bit = 1u << i;
        const auto due = secondPending & bit ? third : delayedMask & bit ? second : first;
        for (const auto& change : changes) {
            EXPECT_NE(VN_MUSIC_TRANSITION_FAILED, change.stage) << change.result;
            if (change.stage == VN_MUSIC_TRANSITION_STARTED) {
                EXPECT_EQ(due, change.actualStartFrame);
                ++started;
            }
            if (change.stage == VN_MUSIC_TRANSITION_SYNCED) {
                EXPECT_EQ(due, change.actualSyncFrame);
                ++synced;
            }
        }
        EXPECT_EQ(1u, started);
        EXPECT_EQ(1u, synced);
    }
#endif
    for (auto i = onset; i < host.pcm.size(); ++i) {
        const auto switched = i < first ? 0u : i < second ? ready : i < third ? (3u ^ secondPending) : 3u;
        ASSERT_FLOAT_EQ((3u ^ switched) * otherSource, host.pcm[i]) << i;
        ASSERT_FLOAT_EQ(switched * otherSource, host.right[i]) << i;
    }
    host.Stop();
}

TEST(MusicStreamHost, ADelayedScheduledStemCannotPostponeItsSiblingsBeat) {
    for (unsigned mask : {1u, 2u}) {
        SCOPED_TRACE(mask);
        CheckScheduledLiveReads(mask);
    }
}

TEST(MusicStreamHost, BothLateScheduledStemsRetainTheirSourcesUntilTheNextBeat) {
    CheckScheduledLiveReads(3);
}

TEST(MusicStreamHost, StaggeredReadsAtFullCapacityRetargetOnlyTheirOwnStream) {
    for (const auto held : {1u, 2u}) {
        SCOPED_TRACE(held);
        CheckScheduledLiveReads(3, true, held);
    }
}

TEST(MusicStreamHost, APreparedSecondBeatDoesNotWaitForAThirdBeatRead) {
    for (const auto held : {1u, 2u}) {
        SCOPED_TRACE(held);
        CheckScheduledLiveReads(3, true, held, ReadTiming::ThirdBeat);
    }
}

TEST(MusicStreamHost, ReplanningAcrossClipsNeverReopensTheOldBeat) {
    CheckScheduledLiveReads(3, true, 1, ReadTiming::AcrossClips);
}

TEST(MusicStreamHost, AWaitingWriteCannotTakeTheOpeningSiblingsPrebuffer) {
    for (const auto held : {1u, 2u}) {
        SCOPED_TRACE(held);
        CheckScheduledLiveReads(3, true, held, ReadTiming::DuringOpening);
    }
}

TEST(MusicStreamHost, TheReadyStreamUsesItsOriginalSlotWhileTheOtherWaitsForTheNextBeat) {
    for (unsigned mask : {1u, 2u}) {
        SCOPED_TRACE(mask);
        CheckScheduledLiveReads(mask, true);
    }
}

TEST(MusicStreamHost, RestoredPickupStreamFollowsTheSameQueueClockAcrossDecoderLatency) {
    for (const bool delay : {false, true}) {
        SCOPED_TRACE(delay);
        Host host;
        auto& f = host.pack;
        ScoreBuilder score(f);
        const auto current = score.Part(.125f, 0, 2);
        const auto next = score.Part(0, .25f, 2, true);
        const auto queue = score.Group({current, next}, {}, {});
        const auto cave = score.Part(.5f, 0, 8);
        auto& incoming = f.additionalMedia.front();
        incoming.stream = true;
        std::fill_n(incoming.planar.begin() + incoming.planar.size() / 2, frame(.25), .0625f);
        f.rootId = score.Group({queue, cave}, f.variableId, {{.exitAt = m::ExitAt::ExitPoint}}).stableId;
        ASSERT_TRUE(f.Build());
        PackBytes init{f.init}, content{f.content};
        ASSERT_NO_FATAL_FAILURE(content.Locate(incoming.planar));
        auto config = HostConfig();
        config.prebufferMs = 1;
        harkentest::EngineSession session(config);
        ASSERT_EQ(VN_OK, session.InitResult());
        ASSERT_NO_FATAL_FAILURE(ActivateFromBytes(host, init, content));
        ASSERT_NO_FATAL_FAILURE(host.Render(24));
        const auto start = host.Onset();
        ASSERT_LT(start, host.pcm.size());
        ASSERT_NO_FATAL_FAILURE(WriteAt(host, start + frame(.25), f.variableId, 1));
        ASSERT_NO_FATAL_FAILURE(host.RenderTo(start + frame(1.75)));
        content.hold.store(delay);
        ASSERT_EQ(VN_OK, Vn_SetValue(f.variableId, 0));
        ASSERT_NO_FATAL_FAILURE(host.Render(8, true));
        const auto released = host.pcm.size();
        content.hold.store(false);
        if (delay) ASSERT_TRUE(content.entered.load());
        // A late host wake must not trigger a burst of catch-up pulls. Each
        // decode follows the queue position and needs a distinct service tick.
        constexpr unsigned remaining = 70;
        host.pcm.reserve(released + remaining * block);
        host.right.reserve(released + remaining * block);
        for (unsigned i = 0; i < remaining; ++i) {
            ASSERT_NO_FATAL_FAILURE(host.Render(1, true));
        }
        const auto resume = std::find_if(host.right.begin(), host.right.end(), [](float v) { return v != 0; });
        const auto at = static_cast<std::size_t>(resume - host.right.begin());
        EXPECT_GE(at, start + frame(1.75));
        if (delay) EXPECT_GE(at, released);
        EXPECT_LT(at, start + frame(1.90));
        if (resume != host.right.end()) Sample(host, at, .125f, .125f);
        Sample(host, start + frame(2) - 1, .125f, .125f);
        Sample(host, start + frame(2), 0, .25f);
        Sample(host, start + frame(2.10), 0, .25f);
        host.Stop();
    }
}

enum class ReplaceRead { Ready, Withdraw, Payload, Header };

void CheckReplacedStream(ReplaceRead read, bool nested, bool priorStream) {
    SCOPED_TRACE(static_cast<int>(read));
    SCOPED_TRACE(nested);
    SCOPED_TRACE(priorStream);
    const bool header = read == ReplaceRead::Header;
    const bool wait = header || read == ReplaceRead::Payload;
    Host host;
    auto& f = host.pack;
    ScoreBuilder score(f);
    score.Range(2);
    const auto a = score.Part(.125f, 0, 3);
    const auto b = score.Part(0, .25f, 3);
    const auto c = score.Part(0, .375f, 3);
    f.additionalMedia[0].stream = priorStream;
    f.additionalMedia[1].stream = true;
    if (header) f.externalMediaId = f.additionalMedia[1].id;
    const m::Rule rule{.exitAt = m::ExitAt::NextBeat};
    const auto owner = nested ? score.Group({a, score.Group({b, c}, score.inner, {})}, f.variableId, {rule}) :
        score.Group({a, b, c}, f.variableId, {rule});
    f.rootId = owner.stableId;
    ASSERT_TRUE(f.Build());
    PackBytes init{f.init}, content{f.content}, external{f.externalBytes};
    auto& delayed = header ? external : content;
    ASSERT_NO_FATAL_FAILURE(delayed.Locate(f.additionalMedia[1].planar));
    auto config = HostConfig();
    config.prebufferMs = 1;
    config.maxStreams = 1;
    harkentest::EngineSession session(config);
    ASSERT_EQ(VN_OK, session.InitResult());
    if (header) ASSERT_NO_FATAL_FAILURE(BindExternalMedia(external));
    auto* engine = harken::detail::ActiveEngine();
    ASSERT_NE(nullptr, engine);
    ASSERT_NO_FATAL_FAILURE(ActivateFromBytes(host, init, content));
    ASSERT_NO_FATAL_FAILURE(host.Render(24));
    const auto onset = host.Onset();
    ASSERT_LT(onset, host.pcm.size());
    ASSERT_EQ(VN_OK, Vn_SetValue(f.variableId, 1));
    ASSERT_NO_FATAL_FAILURE(host.Render(20, true));
    ASSERT_EQ(priorStream ? 0u : 1u, engine->streams.FreeSlotCount());
    if (read == ReplaceRead::Withdraw) {
        ASSERT_EQ(VN_OK, Vn_SetValue(f.variableId, 0));
        ASSERT_NO_FATAL_FAILURE(host.Render(8, true));
        ASSERT_EQ(1u, engine->streams.FreeSlotCount());
    }
    auto& barrier = header ? delayed.holdHeader : delayed.hold;
    barrier.store(wait);
    ASSERT_EQ(VN_OK, Vn_SetValue(nested ? score.inner : f.variableId, nested ? 1 : 2));
    ASSERT_NO_FATAL_FAILURE(host.Render(80, true));
    barrier.store(false);
    if (wait) {
        ASSERT_TRUE((header ? delayed.enteredHeader : delayed.entered).load());
        ASSERT_NO_FATAL_FAILURE(host.Render(100, true));
    }
    const auto beat = onset + (wait ? rate : rate / 2);
    ASSERT_GT(host.pcm.size(), beat);
    for (auto i = onset; i < host.pcm.size(); ++i) {
        ASSERT_FLOAT_EQ(i < beat ? .125f : 0, host.pcm[i]) << i;
        ASSERT_FLOAT_EQ(i < beat ? 0 : .375f, host.right[i]) << i;
    }
#if HARKEN_ENGINE_DEV
    auto changes = ReadChanges(host, f.rootId, m::absent);
    std::erase_if(changes, [](const auto& c) { return c.targetOrdinal == 0; });
    ASSERT_FALSE(changes.empty());
    const auto total = [&](auto stage) {
        return std::count_if(changes.begin(), changes.end(), [stage](const auto& c) { return c.stage == stage; });
    };
    EXPECT_EQ(1u, total(VN_MUSIC_TRANSITION_STARTED));
    EXPECT_EQ(1u, total(VN_MUSIC_TRANSITION_CANCELLED));
    EXPECT_EQ(0u, total(VN_MUSIC_TRANSITION_FAILED));

    for (const auto& change : changes) {
        if (change.stage == VN_MUSIC_TRANSITION_STARTED) {
            EXPECT_EQ(beat, change.actualStartFrame);
            EXPECT_EQ(nested, change.transition == changes.front().transition);
            if (wait) {
                EXPECT_TRUE(std::any_of(changes.begin(), changes.end(), [&](const auto& pending) {
                    return pending.stage == VN_MUSIC_TRANSITION_WAITING &&
                        pending.transition == change.transition && (!nested || pending.attempt != changes.front().attempt);
                }));
            }
        }
    }
#endif
    host.Stop();
}

TEST(MusicStreamHost, ReplacingAnUnheardBeatCanReuseTheOnlyPrebuffer) {
    CheckReplacedStream(ReplaceRead::Ready, false, true);
    CheckReplacedStream(ReplaceRead::Withdraw, false, true);
}

TEST(MusicStreamHost, LateReplacementCannotStartTheWithdrawnTarget) {
    CheckReplacedStream(ReplaceRead::Payload, false, false);
    CheckReplacedStream(ReplaceRead::Payload, false, true);
    CheckReplacedStream(ReplaceRead::Header, false, true);
}

TEST(MusicStreamHost, ReselectingInsideAnUnheardTargetRetainsOnlyTheTransition) {
    CheckReplacedStream(ReplaceRead::Ready, true, true);
    CheckReplacedStream(ReplaceRead::Payload, true, true);
    CheckReplacedStream(ReplaceRead::Header, true, true);
}

enum class FadeRead { ResidentToStream, StreamToStream, StreamToResident, Return, Late, Header, FailedHeader };

Ref TwoPartTarget(ScoreBuilder& score) {
    const auto phrase = score.Sound(12, 0, .125f);
    const auto stray = score.Sound(1, 0, .0625f);
    auto& music = score.music;
    music.tracks.push_back({m::absent, {1, 1}});
    music.tracks.push_back({m::absent, {2, 1}});
    music.clips.push_back({ObjectId(score.serial++), 7, 17, 0, 0, 0, 0, 23040});
    music.clips.push_back({ObjectId(score.serial++), 7, 18, 0, 0, 0, 96, 1920});
    const auto first = score.Add(Kind::Track, 1, {phrase});
    const auto second = score.Add(Kind::Track, 2, {stray});
    music.segments.push_back({{0, 23040, 23040}, {}});
    return score.Add(Kind::Segment, 1, {first, second});
}

void CheckFadeReselection(FadeRead mode) {
    SCOPED_TRACE(static_cast<int>(mode));
    const bool late = mode == FadeRead::Late || mode == FadeRead::Header;
    const bool fail = mode == FadeRead::FailedHeader;
    const bool header = mode == FadeRead::Header || fail;
    const bool reenter = mode == FadeRead::Return;
    Host host;
    auto& f = host.pack;
    ScoreBuilder score(f);
    const auto old = score.Part(.25f, 0, 10);
    const auto x = header ? TwoPartTarget(score) : score.Part(0, .125f, 10);
    const auto y = score.Part(0, .375f, 10);
    const auto inner = score.Group({x, y}, score.inner, {});
    f.music.containers.back().response = m::Response::Fixed;
    f.rootId = score.Group({old, inner}, f.variableId, {
        {.from = firstChild, .to = secondChild, .exitAt = m::ExitAt::NextMeasure,
         .fadeOut = {.enabled = 1, .offsetNs = -1000000000, .durationNs = 1000000000}}, {}}).stableId;
    f.additionalMedia[0].stream = mode != FadeRead::ResidentToStream;
    f.additionalMedia.back().stream = mode != FadeRead::StreamToResident;
    if (header) f.externalMediaId = f.additionalMedia.back().id;
    ASSERT_TRUE(f.Build());
    PackBytes init{f.init}, content{f.content}, external{f.externalBytes};
    auto& delayed = header ? external : content;
    ASSERT_NO_FATAL_FAILURE(delayed.Locate(f.additionalMedia.back().planar));
    auto config = HostConfig();
    config.prebufferMs = 1;
    config.maxStreams = 1;
    if (mode == FadeRead::StreamToResident) config.maxVoices = 2;
    harkentest::EngineSession session(config);
    ASSERT_EQ(VN_OK, session.InitResult());
    if (header) ASSERT_NO_FATAL_FAILURE(BindExternalMedia(external));
    ASSERT_NO_FATAL_FAILURE(ActivateFromBytes(host, init, content));
    ASSERT_NO_FATAL_FAILURE(host.Render(24));
    const auto start = host.Onset();
    ASSERT_LT(start, host.pcm.size());
    ASSERT_NO_FATAL_FAILURE(WriteAt(host, start + frame(4.5), f.variableId, 1));
    ASSERT_NO_FATAL_FAILURE(host.Render(145, true));
    auto& barrier = header ? delayed.holdHeader : delayed.hold;
    barrier.store(late || reenter);
    delayed.failHeader.store(fail);
    ASSERT_EQ(VN_OK, Vn_SetValue(score.inner, 1));
    if (fail) {
        ASSERT_NO_FATAL_FAILURE(host.Render(18, true));
        ASSERT_TRUE(external.rejected.load());
        const auto turn = host.pcm.size();
        ASSERT_NO_FATAL_FAILURE(host.Render(24, true));
        EXPECT_GT(host.pcm.back(), host.pcm[turn]);
        ASSERT_EQ(VN_OK, Vn_SetValue(score.inner, 0));
        ASSERT_NO_FATAL_FAILURE(host.Render(260, true));
        const auto beat = start + frame(6);
        ASSERT_GT(host.pcm.size(), beat);
        EXPECT_GT(host.pcm[beat], 0);
        EXPECT_FLOAT_EQ(.125f, host.right[beat]);
        Sample(host, start + frame(6.75), 0, .1875f);
        ASSERT_NO_FATAL_FAILURE(host.Stop());
        return;
    }
    if (reenter || late) {
        ASSERT_NO_FATAL_FAILURE(host.Render(late ? 165 : 26, true));
        if (reenter) {
            ASSERT_EQ(VN_OK, Vn_SetValue(score.inner, 0));
            ASSERT_NO_FATAL_FAILURE(host.Render(6, true));
        }
        barrier.store(false);
        ASSERT_TRUE((header ? delayed.enteredHeader : delayed.entered).load());
    }
    ASSERT_NO_FATAL_FAILURE(host.Render(late ? 385 : 190, true));
    const auto beat = start + frame(late ? 8 : 6);
    ASSERT_GT(host.pcm.size(), beat);
    for (auto i = start; i < beat; ++i) ASSERT_EQ(0, host.right[i]) << i;
    Sample(host, start + frame(5), .25f, 0);
    Sample(host, start + frame(5.25), .1875f, 0);
    Sample(host, start + frame(5.375), .15625f, 0);
    Sample(host, start + frame(5.5), .125f, 0);
    Sample(host, start + frame(5.75), .0625f, 0);
    Sample(host, beat, 0, reenter ? .125f : .375f);
    const auto& sessionState = *harken::detail::ActiveEngine()->musicSession;
    for (const auto& tree : sessionState.trees) {
        for (const auto& op : tree->operations)
            EXPECT_FALSE(op->audio.RecoveryComplete() && op->audio.Receipt().invalidated != m::forever);
    }
    ASSERT_NO_FATAL_FAILURE(host.Stop());
}

TEST(MusicStreamHost, UnheardStreamReselectionContinuesTheOldSourceFade) {
    CheckFadeReselection(FadeRead::ResidentToStream);
    CheckFadeReselection(FadeRead::StreamToStream);
    CheckFadeReselection(FadeRead::StreamToResident);
}

TEST(MusicStreamHost, ReversingAWaitingInnerChoiceReopensTheReleasedStream) {
    CheckFadeReselection(FadeRead::Return);
    CheckFadeReselection(FadeRead::FailedHeader);
}

TEST(MusicStreamHost, LateInnerReselectionKeepsTheOuterRuleAndMissesOnlyOneMeasure) {
    CheckFadeReselection(FadeRead::Late);
    CheckFadeReselection(FadeRead::Header);
}

TEST(MusicStreamHost, TerminalReplacementFailureUnlocksTheSourceAtTheLatestValue) {
    enum class Read { Header, Payload, ColdSource, BothFail };
    for (auto read : {Read::Header, Read::Payload, Read::ColdSource, Read::BothFail}) {
        SCOPED_TRACE(static_cast<int>(read));
        const bool header = read == Read::Header;
        const bool nested = read == Read::ColdSource || read == Read::BothFail;
        const bool failedTwice = read == Read::BothFail;
        Host host;
        auto& f = host.pack;
        ScoreBuilder score(f);
        score.Range(2);
        const auto day = score.Part(.125f, 0, 3);
        const auto night = score.Part(0, .25f, 3);
        const auto cave = score.Part(.375f, 0, 3);
        const auto cold = score.Part(0, .375f, 3);
        const m::Rule rule{.exitAt = m::ExitAt::NextBeat};
        const auto forest = score.Group({day, night}, score.inner, {rule});
        const auto owner = score.Group({forest, cave, cold}, f.variableId, {rule});
        f.rootId = owner.stableId;
        f.additionalMedia[2].stream = true;
        if (header) f.externalMediaId = f.additionalMedia[2].id;
        if (nested) {
            f.additionalMedia[0].stream = true;
            f.externalMediaId = f.additionalMedia[0].id;
        }
        ASSERT_TRUE(f.Build());
        PackBytes init{f.init}, content{f.content}, external{f.externalBytes};
        auto& delayed = header ? external : content;
        ASSERT_NO_FATAL_FAILURE(delayed.Locate(f.additionalMedia[2].planar));
        auto config = HostConfig();
        config.prebufferMs = 1;
        config.maxStreams = 1;
        harkentest::EngineSession session(config);
        ASSERT_EQ(VN_OK, session.InitResult());
        if (nested) ASSERT_NO_FATAL_FAILURE(external.Locate(f.additionalMedia[0].planar));
        if (header || nested) ASSERT_NO_FATAL_FAILURE(BindExternalMedia(external));
        ASSERT_NO_FATAL_FAILURE(ActivateFromBytes(host, init, content));
        ASSERT_NO_FATAL_FAILURE(host.Render(24));
        const auto onset = host.Onset();
        ASSERT_LT(onset, host.pcm.size());
        ASSERT_NO_FATAL_FAILURE(WriteAt(host, onset + frame(.125), f.variableId, 1));
        ASSERT_NO_FATAL_FAILURE(WriteAt(host, onset + frame(.25), score.inner, 1));
        (header ? delayed.failHeader : delayed.failPayload).store(true);
        if (failedTwice) external.failHeader.store(true);
        ASSERT_NO_FATAL_FAILURE(WriteAt(host, onset + frame(.35), f.variableId, 2));
        ASSERT_NO_FATAL_FAILURE(host.Render(65, true));
        ASSERT_TRUE(delayed.rejected.load());
        Sample(host, onset + frame(.5) - 1, .125f, 0);
        if (nested) EXPECT_EQ(failedTwice, external.rejected.load());
        Sample(host, onset + frame(.5), failedTwice ? .125f : 0, failedTwice ? 0 : .25f);
        // The failed read is one-shot. A change inside the survivor must
        // not retry the rejected parent, but an explicit new choice may.
        ASSERT_EQ(VN_OK, Vn_SetValue(score.inner, 0));
        ASSERT_NO_FATAL_FAILURE(host.Render(85, true));
        Sample(host, onset + frame(1), .125f, 0);
#if HARKEN_ENGINE_DEV
        const auto outer = ReadChanges(host, owner.stableId, m::absent);
        const auto inner = ReadChanges(host, forest.stableId, m::absent);
        const auto count = [](const auto& changes, auto stage) {
            return std::count_if(changes.begin(), changes.end(), [stage](const auto& c) { return c.stage == stage; });
        };
        EXPECT_EQ(1, count(outer, VN_MUSIC_TRANSITION_STARTED));
        for (const auto& event : outer) {
            if (event.stage == VN_MUSIC_TRANSITION_STARTED) EXPECT_EQ(onset, event.actualStartFrame);
            if (event.stage == VN_MUSIC_TRANSITION_FAILED) EXPECT_EQ(2u, event.targetOrdinal);
        }
        EXPECT_EQ(1, count(outer, VN_MUSIC_TRANSITION_FAILED));
        EXPECT_EQ(failedTwice ? 1 : 0, count(inner, VN_MUSIC_TRANSITION_FAILED));
        EXPECT_EQ(failedTwice ? 0 : 2, count(inner, VN_MUSIC_TRANSITION_SYNCED));
#endif
        ASSERT_EQ(VN_OK, Vn_SetValue(f.variableId, 0));
        ASSERT_NO_FATAL_FAILURE(host.Render(5, true));
        ASSERT_EQ(VN_OK, Vn_SetValue(f.variableId, 2));
        ASSERT_NO_FATAL_FAILURE(host.Render(90, true));
        Sample(host, onset + frame(1.5), 0, .375f);
        ASSERT_NO_FATAL_FAILURE(host.Stop());
    }
}
} // namespace
