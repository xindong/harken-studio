#include "Common/MusicHost.h"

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

TEST(MusicBlendHost, FixedRegionKeepsOnlyInitialMemberWhileSimultaneousAndStemsRetainAllPhases) {
    enum class Playback { Fixed, Together, Stem };
    for (const auto kind : {Playback::Fixed, Playback::Together, Playback::Stem}) {
        SCOPED_TRACE(static_cast<unsigned>(kind));
        Host host;
        Blend(host.pack, kind == Playback::Together ? m::BlendPlay::Simultaneous : m::BlendPlay::ByRegion,
              kind == Playback::Fixed ? m::Response::Fixed : m::Response::Live);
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
        ExpectPhase(host.pcm, host.pcm.size() - block * 4, 0, 0);
        if (kind == Playback::Fixed)
            EXPECT_EQ(host.right.size(), AudibleFrom(host.right, 0));
        else
            ExpectPhase(host.right, host.right.size() - block * 4, start);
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
    for (unsigned normalize : {0u, 1u}) {
        SCOPED_TRACE(normalize);
        Host host;
        auto& f = host.pack;
        Blend(f);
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
        verify(2, .375f);
        ASSERT_EQ(VN_OK, Vn_SetValue(y, 1.f));
        ASSERT_NO_FATAL_FAILURE(host.Render(20));
        verify(2, .75f);
        ASSERT_NO_FATAL_FAILURE(Change(host, .25f));
        verify(1, .25f);
        host.Stop();
    }
}

} // namespace
