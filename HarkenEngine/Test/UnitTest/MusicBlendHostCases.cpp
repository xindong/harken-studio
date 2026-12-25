#include "Common/MusicHost.h"
#include "Common/MusicGainProbe.h"
#include "Engine.h"

namespace {
using namespace harkentest::musichost;
using harkentest::ObjectId;
constexpr float tolerance = .00001f;
constexpr auto interval = ContinuousCellKindV1::Interval;

// A nonzero sample labels each source frame. Resetting, duplicating or moving
// a voice by a single frame must change at least one sample in the checked span.
float Marker(std::size_t frame) {
    return .0625f + static_cast<float>(frame % 8191) / 65536.f;
}

std::vector<float> Marked(bool right, unsigned frames, unsigned pickup) {
    auto plane = Fixture::Stereo(frames + pickup, 0, 0);
    auto* samples = plane.data() + (right ? frames + pickup : 0);
    std::fill_n(samples, pickup, -.125f);
    for (unsigned i = 0; i < frames; ++i) samples[i + pickup] = Marker(i);
    return plane;
}

void ExpectPhase(const std::vector<float>& channel, std::size_t first, std::size_t origin,
                 float gain = 1.f) {
    ASSERT_GE(first, origin);
    ASSERT_LT(first, channel.size());
    for (auto i = first; i < channel.size(); ++i) {
        const auto expected = gain * Marker(i - origin);
        if (!(std::abs(channel[i] - expected) <= tolerance)) {
            FAIL() << "Frame " << i << " expected " << expected << " heard " << channel[i]
                   << " at source frame " << i - origin;
        }
    }
}

std::size_t AudibleFrom(const std::vector<float>& channel, std::size_t first) {
    return std::find_if(channel.begin() + first, channel.end(), [](float value) {
        return std::abs(value) > tolerance;
    }) - channel.begin();
}

void Blend(Fixture& f, m::BlendPlay play = m::BlendPlay::ByRegion,
           m::Response response = m::Response::Live, unsigned frames = rate,
           unsigned pickup = 0) {
    f.variable = harkentest::MakeVariableDefinition(f.variableId, VariableKindV1::Smooth, 0, 2, 0);
    f.MakeTwoSounds(Marked(false, frames, pickup), Marked(true, frames, pickup));
    auto& c = f.music.containers.front();
    c.mode = m::Mode::Blend;
    c.blendPlay = play;
    c.response = response;
    f.music.matchCells.clear();
    f.music.blendCells = {{interval, 0, .5f, 1, 1}, {interval, .5f, 1, 1, 1}};
}

void Change(Host& host, float value) {
    ASSERT_EQ(VN_OK, Vn_SetValue(host.pack.variableId, value));
    ASSERT_NO_FATAL_FAILURE(host.Render(20));
}

TEST(MusicBlendHost, FailedSecondLayerRestoresTheIncumbentAndBothReservations) {
    Host host;
    Blend(host.pack, m::BlendPlay::Simultaneous);
    auto config = HostConfig();
    config.maxVoices = 1;
    config.maxParkedVoices = 2;
    config.audibilityParkEnabled = 1;
    config.voiceStealPolicy = 1;
    harkentest::EngineSession session(config);
    ASSERT_EQ(VN_OK, session.InitResult());
    auto* engine = session.Engine();
    ASSERT_TRUE(host.pack.Build());
    VnCanonicalPackSetActivationReportV1 report{};
    ASSERT_EQ(VN_OK, Activate(host.pack, report, nullptr));
    auto play = harkentest::MakePlayDesc(host.pack.soundId);
    play.priority = 128;
    VnVoiceHandle live{};
    ASSERT_EQ(VN_OK, harkentest::PlayRaw(&play, &live));
    ASSERT_NO_FATAL_FAILURE(host.Render(8));
    const auto render = harkentest::RenderHandle(engine, live);
    ASSERT_TRUE(engine->voices.CanYieldRender(render));
    const auto onset = host.Onset();
    ASSERT_LT(onset, host.pcm.size());
    VnPostActionDesc post{sizeof(post)};
    post.actionId = host.pack.actionId;
    for (unsigned attempt = 0; attempt < 2; ++attempt) {
        EXPECT_EQ(VN_NO_VOICE, Vn_PostAction(&post, &host.firing));
        EXPECT_EQ(0u, host.firing);
        ASSERT_NO_FATAL_FAILURE(host.Render(4));
        EXPECT_TRUE(engine->voices.CanYieldRender(render));
        EXPECT_EQ(0u, engine->voices.ReservedVirtualCount());
        EXPECT_EQ(0u, engine->voiceParkedCount);
        EXPECT_EQ(0u, engine->voiceStolenCount);
        EXPECT_EQ(0u, engine->sourceTerminals.OccupiedCount());
        EXPECT_EQ(0u, engine->timelineArms.LiveCount());
        EXPECT_FALSE(engine->runtimeRecreateRequired);
    }
    ExpectPhase(host.pcm, onset, onset);
    ASSERT_EQ(VN_OK, Vn_Stop(live, 0));
    ASSERT_NO_FATAL_FAILURE(host.Render(8));
    EXPECT_EQ(0u, engine->voices.ActiveCount());
}

TEST(MusicBlendHost, AQuietLayerDoesNotConsumeTheOnlyRenderSeat) {
    Host host;
    Blend(host.pack, m::BlendPlay::Simultaneous);
    BindVoice(host.pack, host.pack.soundId, VN_TARGET_VOICE_VOLUME, -80, -80, 0);
    auto config = HostConfig();
    config.maxVoices = 1;
    config.maxParkedVoices = 1;
    config.audibilityParkEnabled = 1;
    harkentest::EngineSession session(config);
    ASSERT_EQ(VN_OK, session.InitResult());
    auto* engine = session.Engine();
    ASSERT_NO_FATAL_FAILURE(host.ActivateAndPlay());
    ASSERT_NO_FATAL_FAILURE(host.Render(12));
    ASSERT_EQ(1u, engine->ledger.ParkedCount());
    ASSERT_EQ(1u, engine->voices.ActiveCount());
    EXPECT_EQ(host.pcm.size(), AudibleFrom(host.pcm, 0));
    ASSERT_NO_FATAL_FAILURE(Change(host, 1));
    ASSERT_LT(AudibleFrom(host.right, 0), host.right.size());
    ASSERT_NO_FATAL_FAILURE(host.RenderTo(3 * rate / 2));
    ASSERT_NO_FATAL_FAILURE(host.CheckEnd(VN_ACTION_OUTCOME_SUCCEEDED));
    EXPECT_EQ(0u, engine->ledger.ParkedCount());
    EXPECT_EQ(0u, engine->voices.ActiveCount());
    EXPECT_EQ(0u, engine->timelineArms.LiveCount());
}

TEST(MusicBlendHost, LiveRegionsKeepExistingPhaseStopDeparturesAndReenterFromEntry) {
    Host host;
    Blend(host.pack);
    harkentest::EngineSession session(HostConfig());
    ASSERT_EQ(VN_OK, session.InitResult());
    ASSERT_NO_FATAL_FAILURE(host.ActivateAndPlay());
    ASSERT_NO_FATAL_FAILURE(host.Render(20));
    const auto start = host.Onset();
    ASSERT_LT(start, host.pcm.size());
    EXPECT_EQ(host.right.size(), AudibleFrom(host.right, 0));

    // Both intervals include their common boundary. Only the right side enters.
    const auto overlap = host.pcm.size();
    ASSERT_NO_FATAL_FAILURE(Change(host, .5f));
    const auto right = AudibleFrom(host.right, overlap);
    ASSERT_LT(right, host.right.size());
    ExpectPhase(host.pcm, start, start);
    ExpectPhase(host.right, right, right);

    ASSERT_NO_FATAL_FAILURE(Change(host, 1));
    ExpectPhase(host.pcm, host.pcm.size() - block * 4, 0, 0);
    ExpectPhase(host.right, right, right);
    ASSERT_NO_FATAL_FAILURE(Change(host, 2));
    ExpectPhase(host.pcm, host.pcm.size() - block * 4, 0, 0);
    ExpectPhase(host.right, host.right.size() - block * 4, 0, 0);

    const auto silent = host.pcm.size();
    ASSERT_NO_FATAL_FAILURE(Change(host, .5f));
    const auto reentry = host.Onset(silent);
    ASSERT_LT(reentry, host.pcm.size());
    EXPECT_EQ(reentry, AudibleFrom(host.right, silent));
    ExpectPhase(host.pcm, reentry, reentry);
    ExpectPhase(host.right, reentry, reentry);
    host.Stop();
}

TEST(MusicBlendHost, ReplanningOnTheExitFrameStillStopsEachDepartedRegion) {
    for (const auto period : {1u, 2u}) {
        SCOPED_TRACE(period);
        Host host;
        Blend(host.pack);
        auto config = HostConfig();
        config.maxVoices = 8;
        harkentest::EngineSession session(config);
        ASSERT_EQ(VN_OK, session.InitResult());
        ASSERT_NO_FATAL_FAILURE(host.ActivateAndPlay());
        ASSERT_NO_FATAL_FAILURE(host.Render(15));
        ASSERT_GT(host.Audible(), 0u);

        // The next edit coincides with a previous member's last exclusive
        // frame. Its stop must reach the mixer even after the plan forgets it.
        for (unsigned i = 0; i < 4; ++i) {
            ASSERT_EQ(VN_OK, Vn_SetValue(host.pack.variableId, 1));
            ASSERT_NO_FATAL_FAILURE(host.Render(period));
            ASSERT_EQ(VN_OK, Vn_SetValue(host.pack.variableId, 2));
            ASSERT_NO_FATAL_FAILURE(host.Render(period));
        }
        ASSERT_NO_FATAL_FAILURE(host.Render(24));
        EXPECT_EQ(4 * period * block, std::count_if(host.right.begin(), host.right.end(),
            [](float value) { return std::abs(value) > tolerance; }));
        EXPECT_EQ(host.right.size(), AudibleFrom(host.right, host.right.size() - block * 4));
        EXPECT_EQ(config.maxVoices, session.Engine()->voices.AvailableSlotCount());

        const auto reentry = host.pcm.size();
        ASSERT_NO_FATAL_FAILURE(Change(host, .5f));
        const auto origin = host.Onset(reentry);
        ASSERT_LT(origin, host.pcm.size());
        EXPECT_EQ(origin, AudibleFrom(host.right, reentry));
        ExpectPhase(host.pcm, origin, origin);
        ExpectPhase(host.right, origin, origin);
        host.Stop();
    }
}

TEST(MusicBlendHost, LiveRegionsCanStartSilentAndWaitForTheirFirstMember) {
    Host host;
    Blend(host.pack);
    host.pack.variable.defaultValue = 2.f;
    harkentest::EngineSession session(HostConfig());
    ASSERT_EQ(VN_OK, session.InitResult());
    ASSERT_NO_FATAL_FAILURE(host.ActivateAndPlay());
    ASSERT_NO_FATAL_FAILURE(host.Render(20));
    EXPECT_EQ(0u, host.Audible());
    EXPECT_EQ(host.right.size(), AudibleFrom(host.right, 0));
    ASSERT_NO_FATAL_FAILURE(Change(host, 1));
    const auto start = AudibleFrom(host.right, 0);
    ASSERT_LT(start, host.right.size());
    ExpectPhase(host.right, start, start);
    EXPECT_EQ(0u, host.Audible());
    host.Stop();
}

TEST(MusicBlendHost, SamePositionAlignsCurrentMembersButLaterRegionEntryStartsFromZero) {
    for (auto play : {m::BlendPlay::Simultaneous, m::BlendPlay::ByRegion}) {
        SCOPED_TRACE(static_cast<unsigned>(play));
        Host host;
        auto& f = host.pack;
        Blend(f, play);
        const auto outer = ObjectId(12600);
        f.variables.push_back(harkentest::MakeVariableDefinition(outer, VariableKindV1::Smooth, 0, 1, 0));
        auto& p = f.music;
        const auto target = p.nodes.front().self;
        const auto source = f.AddSound(ObjectId(12601), f.Stereo(rate, -.125f, 0));
        f.rootId = ObjectId(12602);
        const auto match = f.AddProperty(PlayableKindV1::Container, f.rootId);
        p.nodes.front().parent = f.rootId;
        p.nodes.push_back({match, {}, 0, {2, 2}, 1});
        p.children.push_back({0, source});
        p.children.push_back({1, target});
        f.AddOccurrence(match, source, 0);
        f.AddOccurrence(match, target, 1);
        p.containers.push_back({.mode = m::Mode::Match, .response = m::Response::Live,
                                .rows = {2, 2}, .axes = {1, 1}, .rules = {0, 1}});
        p.axes.push_back({0, 0, outer});
        for (m::U32 i = 0; i < 2; ++i) {
            p.rows.push_back({i, i, i, i});
            p.rows.back().conditions = {i, 1};
            p.matchCells.push_back({DiscreteCellKindV1::Exact, static_cast<std::int32_t>(i)});
        }
        p.rules.push_back({.stableRuleOrdinal = 1, .exitAt = m::ExitAt::Immediate,
                           .enterAt = m::EnterAt::SamePosition});
        harkentest::EngineSession session(HostConfig());
        ASSERT_EQ(VN_OK, session.InitResult());
        ASSERT_NO_FATAL_FAILURE(host.ActivateAndPlay());
        ASSERT_NO_FATAL_FAILURE(host.Render(20));
        const auto origin = host.Onset(), request = host.pcm.size();
        ASSERT_LT(origin, request);
        ASSERT_EQ(VN_OK, Vn_SetValue(outer, 1));
        ASSERT_NO_FATAL_FAILURE(host.Render(20));
        const auto first = std::find_if(host.pcm.begin() + request, host.pcm.end(),
            [](float s) { return s > tolerance; });
        ASSERT_NE(host.pcm.end(), first);
        const auto entered = static_cast<std::size_t>(first - host.pcm.begin());
        EXPECT_NEAR(-.125f, host.pcm[entered - 1], tolerance);
        EXPECT_EQ(host.right.size(), AudibleFrom(host.right, 0));
        const auto overlap = host.pcm.size();
        ASSERT_NO_FATAL_FAILURE(Change(host, .5f));
        const auto right = AudibleFrom(host.right, overlap);
        ASSERT_LT(right, host.right.size());
        ExpectPhase(host.pcm, entered, origin);
        ExpectPhase(host.right, right, play == m::BlendPlay::ByRegion ? right : origin);
        host.Stop();
    }
}

TEST(MusicBlendHost, SeekPastShortLiveChildDoesNotReopenItUntilReentry) {
    Host host;
    constexpr unsigned length = 2048;
    Blend(host.pack, m::BlendPlay::ByRegion, m::Response::Live, length);
    harkentest::EngineSession session(HostConfig());
    ASSERT_EQ(VN_OK, session.InitResult());
    ASSERT_NO_FATAL_FAILURE(host.ActivateAndPlay());
    ASSERT_NO_FATAL_FAILURE(host.Render(20));
    ASSERT_EQ(length, host.Audible());
    VnMusicActionControlV1 seek{};
    seek.structSize = sizeof(seek);
    seek.command = VN_MUSIC_ACTION_SEEK;
    seek.firing = host.firing;
    seek.positionFrame = length * 3;
    VnMusicActionStatusV1 status{};
    status.structSize = sizeof(status);
    ASSERT_EQ(VN_OK, Vn_ControlMusicAction(&seek, &status));
    ASSERT_NO_FATAL_FAILURE(host.Render(20));
    ASSERT_NO_FATAL_FAILURE(Change(host, .25f));
    EXPECT_EQ(length, host.Audible());
    ASSERT_NO_FATAL_FAILURE(Change(host, 2));
    ASSERT_NO_FATAL_FAILURE(Change(host, 0));
    EXPECT_EQ(2 * length, host.Audible());
    host.Stop();
}

TEST(MusicBlendHost, FiniteChildDoesNotRetriggerInsideLiveRegionAndCanReenterAfterSilence) {
    Host host;
    constexpr unsigned length = 2048;
    Blend(host.pack, m::BlendPlay::ByRegion, m::Response::Live, length);
    harkentest::EngineSession session(HostConfig());
    ASSERT_EQ(VN_OK, session.InitResult());
    ASSERT_NO_FATAL_FAILURE(host.ActivateAndPlay());
    ASSERT_NO_FATAL_FAILURE(host.Render(20));
    ASSERT_EQ(length, host.Audible());
    ASSERT_NO_FATAL_FAILURE(Change(host, .25f));
    EXPECT_EQ(length, host.Audible());
    ASSERT_NO_FATAL_FAILURE(Change(host, 2));
    ASSERT_NO_FATAL_FAILURE(Change(host, 0));
    EXPECT_EQ(2 * length, host.Audible());
    EXPECT_EQ(host.right.size(), AudibleFrom(host.right, 0));
    host.Stop();
}

// Under a Segment, By Region is stored as authored but its Tracks run together.
// A paragraph Track owns its bounds instead. Its pickup must be skipped by Blend.
void AddTracks(Fixture& f, bool stem) {
    auto& p = f.music;
    const auto blend = p.nodes.front().self;
    for (m::U32 i = 0; i < 2; ++i) {
        const auto sound = p.children[i].target;
        const auto track = f.AddProperty(PlayableKindV1::Track, ObjectId(12100 + i));
        p.children[i].target = f.occurrences[i].childPlayable = track;
        f.AddOccurrence(track, sound);
        p.nodes.push_back({track, blend.stableId, 0, {2 + i, 1}, i});
        p.children.push_back({0, sound});
        p.tracks.push_back({stem ? m::absent : i, {i, 1}});
        const auto id = ObjectId(12200 + i);
        if (!stem) p.trackBounds.push_back({-1'000'000'000, 1'000'000'000, 1'000'000'000});
        p.clips.push_back({id, id.high, id.low, 0, 0, 0, stem ? 0 : -1'000'000'000,
                           stem ? 1920 : 2'000'000'000});
    }
    if (stem) {
        f.rootId = ObjectId(12300);
        const auto segment = f.AddProperty(PlayableKindV1::Segment, f.rootId);
        p.nodes.front().parent = f.rootId;
        p.nodes.push_back({segment, {}, 0, {4, 1}, 0});
        p.segments.push_back({{0, 1920, 1920}, {}});
        p.children.push_back({0, blend});
    }
}

TEST(MusicBlendHost, FixedKeepsInitialGainsWhileLiveSimultaneousAndStemsRetainAllPhases) {
    enum class Playback { Region, Together, Stem };
    for (const auto kind : {Playback::Region, Playback::Together, Playback::Stem})
    for (const auto response : {m::Response::Fixed, m::Response::Live}) {
        const bool fixed = response == m::Response::Fixed;
        if (kind == Playback::Region && !fixed) continue; // Live region entry is checked separately.
        SCOPED_TRACE(static_cast<unsigned>(kind));
        SCOPED_TRACE(fixed);
        Host host;
        Blend(host.pack, kind == Playback::Together ? m::BlendPlay::Simultaneous : m::BlendPlay::ByRegion, response);
        if (kind == Playback::Stem) AddTracks(host.pack, true);
        harkentest::EngineSession session(HostConfig());
        ASSERT_EQ(VN_OK, session.InitResult());
        ASSERT_NO_FATAL_FAILURE(host.ActivateAndPlay());
        ASSERT_NO_FATAL_FAILURE(host.Render(20));
        const auto start = host.Onset();
        ASSERT_LT(start, host.pcm.size());
        ExpectPhase(host.pcm, start, start);
        EXPECT_EQ(host.right.size(), AudibleFrom(host.right, 0));
        ASSERT_NO_FATAL_FAILURE(Change(host, 1));
        if (fixed) {
            ExpectPhase(host.pcm, start, start);
            EXPECT_EQ(host.right.size(), AudibleFrom(host.right, 0));
        } else {
            ExpectPhase(host.pcm, host.pcm.size() - block * 4, 0, 0);
            ExpectPhase(host.right, host.right.size() - block * 4, start);
        }
        ASSERT_NO_FATAL_FAILURE(Change(host, 0));
        ExpectPhase(host.pcm, host.pcm.size() - block * 4, start);
        ExpectPhase(host.right, host.right.size() - block * 4, 0, 0);
        ASSERT_NO_FATAL_FAILURE(host.RenderTo(start + rate + 24 * block));
        EXPECT_NEAR(Marker(rate - 1), host.pcm[start + rate - 1], tolerance);
        EXPECT_EQ(host.pcm.size(), host.Onset(start + rate));
        host.CheckEnd(VN_ACTION_OUTCOME_SUCCEEDED);
    }
}

TEST(MusicBlendHost, ParagraphRegionSkipsPickupAtInitialAndLaterEntries) {
    Host host;
    Blend(host.pack, m::BlendPlay::ByRegion, m::Response::Live, rate, rate);
    AddTracks(host.pack, false);
    harkentest::EngineSession session(HostConfig());
    ASSERT_EQ(VN_OK, session.InitResult());
    ASSERT_NO_FATAL_FAILURE(host.ActivateAndPlay());
    ASSERT_NO_FATAL_FAILURE(host.Render(20));
    const auto start = host.Onset();
    ASSERT_LT(start, host.pcm.size());
    const auto enter = host.pcm.size();
    ASSERT_NO_FATAL_FAILURE(Change(host, .5f));
    const auto right = AudibleFrom(host.right, enter);
    ASSERT_LT(right, host.right.size());
    ExpectPhase(host.pcm, start, start);
    ExpectPhase(host.right, right, right);
    host.Stop();
}

TEST(MusicBlendHost, RegionCurvesMultiplyAcrossAxesAndRepeatedRowsSumBeforeNormalization) {
    for (unsigned normalize : {0u, 1u}) for (const bool fixed : {false, true}) {
        SCOPED_TRACE(normalize);
        SCOPED_TRACE(fixed);
        Host host;
        auto& f = host.pack;
        Blend(f, m::BlendPlay::ByRegion, fixed ? m::Response::Fixed : m::Response::Live);
        const auto y = ObjectId(12400);
        f.variable.defaultValue = .25f;
        f.variables.push_back(harkentest::MakeVariableDefinition(y, VariableKindV1::Smooth, 0, 1, .5f));
        auto& p = f.music;
        p.containers[0].rows.count = 3;
        p.containers[0].axes.count = 2;
        p.containers[0].normalization = normalize;
        p.axes.push_back({1, 1, y});
        p.rows.push_back({2, 2, 0, 0});
        for (m::U32 i = 0; i < 3; ++i) p.rows[i].conditions = {i * 2, 2};
        p.points = {{0, 0}, {1, 1}};
        p.handles = {{.25f, .25f, .75f, .75f}};
        p.curves.push_back({7, {0, 2}, {0, 1}});
        p.blendCells = {{}, {},
                        {interval, 0, 1, 1, 1, 0}, {interval, 0, 1, 1, 1, m::absent, 0},
                        {interval, .5f, 1, 1, 1}, {}};
        harkentest::EngineSession session(HostConfig());
        ASSERT_EQ(VN_OK, session.InitResult());
        ASSERT_NO_FATAL_FAILURE(host.ActivateAndPlay());
        ASSERT_NO_FATAL_FAILURE(host.Render(20));
        const auto start = host.Onset();
        ASSERT_LT(start, host.pcm.size());
        ASSERT_EQ(start, AudibleFrom(host.right, 0));
        const auto verify = [&](float left, float right) {
            const auto total = normalize ? left + right : 1.f;
            ExpectPhase(host.pcm, host.pcm.size() - block * 4, start, left / total);
            ExpectPhase(host.right, host.right.size() - block * 4, start, right / total);
        };
        verify(1, .125f);
        ASSERT_NO_FATAL_FAILURE(Change(host, .75f));
        verify(fixed ? 1 : 2, fixed ? .125f : .375f);
        ASSERT_EQ(VN_OK, Vn_SetValue(y, 1.f));
        ASSERT_NO_FATAL_FAILURE(host.Render(20));
        verify(fixed ? 1 : 2, fixed ? .125f : .75f);
        ASSERT_NO_FATAL_FAILURE(Change(host, .25f));
        verify(1, fixed ? .125f : .25f);
        host.Stop();
    }
}

TEST(MusicBlendHost, SeventeenPointAreaCurvesReachTheThirteenthSegmentAndKeepPhase) {
    using namespace harkentest::musicgain;
    Host host;
    auto& f = host.pack;
    Blend(f);
    f.variable.defaultValue = .25f;
    AddCurves(f.music);
    f.music.blendCells = {{interval, 0, 1, 1, 1, 0}, {interval, 0, 1, 1, 1, m::absent, 1}};
    harkentest::EngineSession session(HostConfig());
    ASSERT_EQ(VN_OK, session.InitResult());
    ASSERT_NO_FATAL_FAILURE(host.ActivateAndPlay());
    ASSERT_NO_FATAL_FAILURE(host.Render(20));
    const auto start = host.Onset();
    ASSERT_LT(start, host.pcm.size());
    ASSERT_EQ(start, AudibleFrom(host.right, 0));
    const auto verify = [&](float left) {
        ExpectPhase(host.pcm, host.pcm.size() - block * 4, start, left);
        ExpectPhase(host.right, host.right.size() - block * 4, start, 1 - left);
    };
    verify(.0625f);
    ASSERT_NO_FATAL_FAILURE(Change(host, quarterX));
    verify(quarterY);
    ASSERT_NO_FATAL_FAILURE(Change(host, middleX));
    verify(middleY);
    host.Stop();
}

TEST(MusicBlendHost, SeventeenPointFadesRenderTheSameInterKnotShapeAsRegionControl) {
    using namespace harkentest::musicgain;
    Host host;
    auto& f = host.pack;
    f.MakeTwoSounds(f.Stereo(2 * rate, .25f, 0), f.Stereo(2 * rate, 0, .25f));
    AddCurves(f.music);
    f.music.containers[0].rules = {0, 2};
    f.music.rules.push_back({.stableRuleOrdinal = 1, .exitAt = m::ExitAt::Immediate});
    // 1.024 s at 48 kHz is exactly divisible by 512, including the probe phases.
    constexpr m::U64 duration = 1'024'000'000;
    constexpr auto frames = duration * rate / 1'000'000'000;
    f.music.rules.push_back({.stableRuleOrdinal = 2, .from = {m::EndpointKind::Child, 0},
        .to = {m::EndpointKind::Child, 1}, .exitAt = m::ExitAt::Immediate,
        .fadeOut = {1, 1, 0, duration}, .fadeIn = {1, 0, 0, duration}});
    harkentest::EngineSession session(HostConfig());
    ASSERT_EQ(VN_OK, session.InitResult());
    ASSERT_NO_FATAL_FAILURE(host.ActivateAndPlay());
    ASSERT_NO_FATAL_FAILURE(host.Render(20));
    ASSERT_NEAR(.25f, host.pcm.back(), tolerance);
    const auto change = host.right.size();
    ASSERT_NO_FATAL_FAILURE(Change(host, 1));
    const auto positive = std::find_if(host.right.begin() + change, host.right.end(),
        [](float s) { return s > 0; });
    ASSERT_NE(host.right.end(), positive);
    const auto start = static_cast<std::size_t>(positive - host.right.begin()) - 1;
    ASSERT_NO_FATAL_FAILURE(host.RenderTo(start + frames + block));
    const auto verify = [&](float phase, float level) {
        const auto frame = start + static_cast<std::size_t>(phase * frames);
        EXPECT_NEAR(.25f * (1 - level), host.pcm[frame], tolerance) << frame;
        EXPECT_NEAR(.25f * level, host.right[frame], tolerance) << frame;
    };
    for (unsigned i = 0; i <= 16; ++i) {
        const float x = static_cast<float>(i) / 16;
        verify(x, x * x);
    }
    verify(quarterX, quarterY);
    verify(middleX, middleY);
    host.Stop();
}

constexpr float bird = .125f, rain = .125f, heavy = .25f, thunder = .0625f;
constexpr unsigned fadeLength = 3 * rate;

void Weather(Fixture& f, m::ExitAt exit) {
    f.variable = harkentest::MakeVariableDefinition(f.variableId, VariableKindV1::Smooth, 0, 2, 0);
    auto birds = Fixture::Stereo(40 * rate, bird, 0);
    // Half level during the first second of each loop proves that playback
    // wrapped during a fade that crosses the 40-second boundary.
    std::fill_n(birds.begin(), rate, bird * .5f);
    f.MakeTwoSounds(std::move(birds), Fixture::Stereo(60 * rate, 0, rain));
    auto& p = f.music;
    const auto storm = f.AddProperty(PlayableKindV1::Container, ObjectId(12500));
    const auto heavyRain = f.AddSound(ObjectId(12501), Fixture::Stereo(4 * rate, heavy, 0));
    const auto thunderRoll = f.AddSound(ObjectId(12502), Fixture::Stereo(5 * rate, 0, thunder));
    for (auto& prop : f.properties) {
        if (prop.contentPropertyKind != Property::Sound) continue;
        prop.payload.presentMask |= UINT64_C(1) << (HK_PACK_PROPERTY_LOOP_COUNT - 1);
        prop.payload.values[HK_PACK_PROPERTY_LOOP_COUNT - 1].bits = 0;
    }
    f.AddOccurrence(p.nodes[0].self, storm, 2);
    f.AddOccurrence(storm, heavyRain, 0);
    f.AddOccurrence(storm, thunderRoll, 1);
    p.nodes[0].children.count = 3;
    p.nodes.push_back({storm, f.rootId, 0, {3, 2}, 1});
    p.children.push_back({2, storm});
    p.children.push_back({0, heavyRain});
    p.children.push_back({1, thunderRoll});
    p.containers[0].rows.count = 3;
    p.rows.push_back({2, 2, 2, 2});
    p.rows.back().conditions = {2, 1};
    p.matchCells.push_back({DiscreteCellKindV1::Exact, 2});
    if (exit != m::ExitAt::ExitPoint) {
        constexpr m::Fade fade{.enabled = 1, .durationNs = 3'000'000'000};
        p.containers[0].rules = {0, 1};
        p.rules.push_back({.stableRuleOrdinal = 1, .exitAt = exit, .fadeOut = fade, .fadeIn = fade});
    }
    auto& layers = p.containers.emplace_back();
    layers.mode = m::Mode::Blend;
    layers.rows = {3, 2};
    layers.axes = {1, 1};
    p.axes.push_back({0, 0, f.variableId});
    for (m::U32 i = 0; i < 2; ++i) {
        p.rows.push_back({i, i, i, i});
        p.rows.back().conditions = {i, 1};
        p.blendCells.emplace_back();
    }
}

void WeatherFade(m::ExitAt exit, unsigned firstChange) {
    Host host;
    Weather(host.pack, exit);
    harkentest::EngineSession session(HostConfig());
    ASSERT_EQ(VN_OK, session.InitResult());
    ASSERT_NO_FATAL_FAILURE(host.ActivateAndPlay());
    ASSERT_NO_FATAL_FAILURE(host.RenderTo(firstChange * rate));
    EXPECT_NEAR(bird, host.pcm.back(), tolerance);
    EXPECT_NEAR(0.f, host.right.back(), tolerance);
    const auto change = host.pcm.size();
    ASSERT_NO_FATAL_FAILURE(Change(host, 1));
    // Measure the ramp origin from the first positive sample. A 3 s fade
    // starts below the generic audibility threshold for several frames.
    const auto positive = std::find_if(host.right.begin() + change, host.right.end(),
        [](float value) { return value > 0; });
    ASSERT_NE(host.right.end(), positive);
    const auto start = static_cast<std::size_t>(positive - host.right.begin()) - 1;
    ASSERT_NO_FATAL_FAILURE(host.RenderTo(start + fadeLength + 8 * block));
    for (const auto offset : {rate / 2, 3 * rate / 2, 5 * rate / 2, fadeLength}) {
        const auto x = static_cast<float>(offset) / fadeLength;
        const float level = firstChange == 39 && offset == 3 * rate / 2 ? bird * .5f : bird;
        EXPECT_NEAR(level * (1 - x), host.pcm[start + offset], tolerance);
        EXPECT_NEAR(rain * x, host.right[start + offset], tolerance);
    }
    EXPECT_NEAR(0.f, host.pcm.back(), tolerance);
    EXPECT_NEAR(rain, host.right.back(), tolerance);

    const auto next = host.pcm.size();
    ASSERT_NO_FATAL_FAILURE(Change(host, 2));
    const auto attack = std::find_if(host.pcm.begin() + next, host.pcm.end(),
        [](float value) { return value > 0; });
    ASSERT_NE(host.pcm.end(), attack);
    const auto storm = static_cast<std::size_t>(attack - host.pcm.begin()) - 1;
    ASSERT_NO_FATAL_FAILURE(host.RenderTo(storm + 6 * rate));
    for (const auto offset : {0u, rate / 2, 3 * rate / 2, 5 * rate / 2, fadeLength}) {
        const auto x = static_cast<float>(offset) / fadeLength;
        EXPECT_NEAR(heavy * x, host.pcm[storm + offset], tolerance);
        EXPECT_NEAR(rain * (1 - x) + thunder * x, host.right[storm + offset], tolerance);
    }
    // Both layers have independently crossed their respective 4 s / 5 s loop boundary.
    EXPECT_NEAR(heavy, host.pcm.back(), tolerance);
    EXPECT_NEAR(thunder, host.right.back(), tolerance);
    host.Stop();
}

TEST(MusicBlendHost, Case9ImmediateCrossfadeContinuesAcrossTheBirdLoopAndStartsBothStormLayers) {
    WeatherFade(m::ExitAt::Immediate, 39);
}

TEST(MusicBlendHost, Case9NextBeatWithoutClockStartsTheSameThreeSecondFadeImmediately) {
    WeatherFade(m::ExitAt::NextBeat, 20);
}

TEST(MusicBlendHost, Case9DefaultWaitsForEachSoundCycleAndLeavesContinuousStormImmediately) {
    Host host;
    Weather(host.pack, m::ExitAt::ExitPoint);
    harkentest::EngineSession session(HostConfig());
    ASSERT_EQ(VN_OK, session.InitResult());
    ASSERT_NO_FATAL_FAILURE(host.ActivateAndPlay());
    ASSERT_NO_FATAL_FAILURE(host.Render(20));
    const auto start = host.Onset();
    ASSERT_LT(start, host.pcm.size());
    const auto wet = start + 40 * rate, storm = wet + 60 * rate;
    ASSERT_NO_FATAL_FAILURE(host.RenderTo(wet - rate));
    ASSERT_EQ(VN_OK, Vn_SetValue(host.pack.variableId, 1));
    ASSERT_NO_FATAL_FAILURE(host.RenderTo(wet + 8 * block));
    EXPECT_EQ(wet, AudibleFrom(host.right, 0));
    EXPECT_NEAR(bird, host.pcm[wet - 1], tolerance);
    EXPECT_NEAR(0.f, host.pcm[wet], tolerance);
    EXPECT_NEAR(rain, host.right[wet], tolerance);
    ASSERT_NO_FATAL_FAILURE(host.RenderTo(storm - rate));
    ASSERT_EQ(VN_OK, Vn_SetValue(host.pack.variableId, 2));
    ASSERT_NO_FATAL_FAILURE(host.RenderTo(storm + rate));
    EXPECT_EQ(storm, host.Onset(wet));
    EXPECT_NEAR(rain, host.right[storm - 1], tolerance);
    EXPECT_NEAR(heavy, host.pcm[storm], tolerance);
    EXPECT_NEAR(thunder, host.right[storm], tolerance);
    const auto clear = host.pcm.size();
    ASSERT_NO_FATAL_FAILURE(Change(host, 0));
    const auto cut = std::find_if(host.right.begin() + clear, host.right.end(),
        [](float sample) { return std::abs(sample) < tolerance; });
    ASSERT_NE(host.right.end(), cut);
    const auto at = static_cast<std::size_t>(cut - host.right.begin());
    EXPECT_NEAR(thunder, host.right[at - 1], tolerance);
    EXPECT_NEAR(heavy, host.pcm[at - 1], tolerance);
    EXPECT_NEAR(bird * .5f, host.pcm[at], tolerance);
    host.Stop();
}

} // namespace
