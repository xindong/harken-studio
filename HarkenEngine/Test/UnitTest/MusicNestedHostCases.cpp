#include "Common/MusicHost.h"
#if HARKEN_ENGINE_DEV
#include <harken/HarkenDevelopment.h>
#endif

namespace {
using namespace harkentest::musichost;
using harkentest::ObjectId;
using Ref = PlayableRefV1;
using Kind = PlayableKindV1;

constexpr auto frame(double seconds) { return static_cast<std::uint64_t>(seconds * rate + .5); }
constexpr m::Fade oneSecond{.enabled = 1, .durationNs = 1000000000};
constexpr m::Endpoint firstChild{m::EndpointKind::Child, 0};
constexpr m::Endpoint secondChild{m::EndpointKind::Child, 1};

struct Nested {
    Fixture& pack;
    m::MusicProgramStorage& music;
    unsigned serial = 14000;
    VnVariableId inner = ObjectId(13999);
    VnObjectId phase{}, outer{}, inside{}, outside{};

    Nested(Fixture& f, bool startOutside = false) : pack(f), music(f.music) {
        pack.variable = harkentest::MakeVariableDefinition(pack.variableId, VariableKindV1::Smooth,
                                                          0, 1, startOutside ? 1 : 0);
        pack.variables.push_back(harkentest::MakeVariableDefinition(inner, VariableKindV1::Smooth, 0, 1, 0));
    }

    Ref Add(Kind kind, m::U32 detail, std::initializer_list<Ref> inputs) {
        const auto self = pack.AddProperty(kind, ObjectId(serial++));
        const m::U32 first = static_cast<m::U32>(music.children.size());
        m::U32 i = 0;
        for (auto child : inputs) {
            if (kind != Kind::Segment) pack.AddOccurrence(self, child, i);
            for (auto& node : music.nodes) if (node.self.stableId == child.stableId) node.parent = self.stableId;
            music.children.push_back({i++, child});
        }
        music.nodes.push_back({self, {}, 0, {first, i}, detail});
        return self;
    }

    Ref Part(float left, float right, unsigned seconds, bool pickup = false, unsigned tail = 0) {
        const auto frames = (seconds + tail) * rate + (pickup ? rate / 2 : 0);
        auto data = Fixture::Stereo(frames, left, right);
        if (pickup) {
            std::fill_n(data.begin(), rate / 2, left * .5f);
            std::fill_n(data.begin() + frames, rate / 2, right * .5f);
        }
        const auto id = pack.samples.empty() ? pack.soundId : ObjectId(serial++);
        const auto sound = pack.AddSound(id, std::move(data));
        const auto index = static_cast<m::U32>(music.tracks.size());
        const m::I64 start = pickup ? -960 : 0;
        const m::I64 end = 1920 * (seconds + tail);
        music.tracks.push_back({m::absent, {index, 1}});
        music.clips.push_back({ObjectId(serial++), 7, 9 + index, 0, 0, 0, start, end - start});
        const auto track = Add(Kind::Track, index, {sound});
        music.segments.push_back({{start, end, seconds * 1920}, {}});
        return Add(Kind::Segment, index, {track});
    }

    Ref Group(std::initializer_list<Ref> items, VnVariableId variable, std::initializer_list<m::Rule> rules) {
        const auto index = static_cast<m::U32>(music.containers.size());
        auto& c = music.containers.emplace_back();
        c.mode = m::Mode::Queue;
        c.rows = {static_cast<m::U32>(music.rows.size()), static_cast<m::U32>(items.size())};
        c.rules = {static_cast<m::U32>(music.rules.size()), static_cast<m::U32>(rules.size())};
        if (variable != VnObjectId{}) {
            c.mode = m::Mode::Match;
            c.response = m::Response::Live;
            c.axes = {static_cast<m::U32>(music.axes.size()), 1};
            music.axes.push_back({0, 0, variable});
        }
        for (auto rule : rules) {
            rule.stableRuleOrdinal = static_cast<m::U32>(music.rules.size());
            music.rules.push_back(rule);
        }
        for (m::U32 i = 0; i < items.size(); ++i) {
            music.rows.push_back({i, i, i, i});
            if (c.mode == m::Mode::Match) {
                music.rows.back().conditions = {static_cast<m::U32>(music.matchCells.size()), 1};
                music.matchCells.push_back({DiscreteCellKindV1::Exact, static_cast<std::int32_t>(i)});
            }
        }
        return Add(Kind::Container, index, items);
    }

    Ref Loop(Ref segment) {
        const auto queue = Group({segment}, {}, {});
        music.rows.back().repeat = {0, 1};
        return queue;
    }

    void Boss() {
        auto intro = Part(.125f, 0, 8, false, 2);
        auto one = Loop(Part(.25f, 0, 16));
        auto two = Loop(Part(.375f, 0, 16, true));
        auto phases = Group({one, two}, inner, {{.exitAt = m::ExitAt::NextMeasure}});
        auto fight = Group({intro, phases}, {}, {
            {.from = firstChild, .to = secondChild, .postExit = 0}, {}});
        auto victory = Part(0, .125f, 8);
        auto boss = Group({fight, victory}, pack.variableId, {
            {.from = firstChild, .to = secondChild, .exitAt = m::ExitAt::NextBeat, .fadeOut = oneSecond}, {}});
        pack.rootId = outer = boss.stableId;
        phase = phases.stableId;
        inside = fight.stableId;
        outside = victory.stableId;
    }

    void Forest(bool pickup = false, m::Late late = m::Late::Postpone) {
        auto day = Loop(Part(.125f, 0, 32));
        auto night = Loop(Part(0, .25f, 32, pickup));
        auto forest = Group({day, night}, inner, {
            {.exitAt = m::ExitAt::NextBeat, .enterAt = m::EnterAt::SamePosition,
             .fadeOut = oneSecond, .fadeIn = oneSecond}});
        auto cave = Loop(Part(.375f, 0, 32));
        auto region = Group({forest, cave}, pack.variableId, {
            {.exitAt = m::ExitAt::NextMeasure, .whenLate = late}});
        pack.rootId = outer = region.stableId;
        phase = forest.stableId;
        inside = forest.stableId;
        outside = cave.stableId;
    }
};

void Sample(const Host& host, std::uint64_t at, float left, float right) {
    ASSERT_LT(at, host.pcm.size());
    EXPECT_NEAR(left, host.pcm[at], .00001f) << "left frame " << at;
    EXPECT_NEAR(right, host.right[at], .00001f) << "right frame " << at;
}

void WriteAt(Host& host, std::uint64_t at, VnVariableId id, float value) {
    ASSERT_NO_FATAL_FAILURE(host.RenderTo(at));
    ASSERT_EQ(VN_OK, Vn_SetValue(id, value));
}

#if HARKEN_ENGINE_DEV
void CheckJournal(const Host& host, VnObjectId owner, VnObjectId source, VnObjectId target,
                  VnMusicTransitionStage stage, std::uint64_t sync, std::uint64_t lock,
                  std::uint64_t sourceEnd = UINT64_MAX) {
    std::uint64_t cursor = 0;
    VnMusicTransitionV1 found{};
    for (;;) {
        VnMusicTransitionV1 record{};
        record.structSize = sizeof(record);
        ASSERT_EQ(VN_OK, Vn_MonitorReadMusicTransition(cursor, &record));
        if (!record.sequence) break;
        ASSERT_GT(record.sequence, cursor);
        ASSERT_EQ(0u, record.droppedBefore);
        cursor = record.sequence;
        if (record.firing == host.firing && record.ownerId == owner && record.stage == stage &&
            record.sourceId == source && record.targetId == target) found = record;
    }
    ASSERT_NE(0u, found.sequence) << "stage " << stage << " records " << cursor;
    EXPECT_EQ(VN_OK, found.result);
    EXPECT_EQ(sync, found.syncFrame);
    EXPECT_EQ(lock, found.lockFrame);
    EXPECT_NE(0u, found.ownerInstance);
    EXPECT_NE(found.sourceInstance, found.targetInstance);
    if (sourceEnd != UINT64_MAX) EXPECT_EQ(sourceEnd, found.sourceEndFrame);
    if (stage == VN_MUSIC_TRANSITION_SYNCED) EXPECT_EQ(sync, found.actualSyncFrame);
    if (stage == VN_MUSIC_TRANSITION_STARTED) EXPECT_EQ(lock, found.actualStartFrame);
    if (stage == VN_MUSIC_TRANSITION_CANCELLED) EXPECT_EQ(UINT64_MAX, found.actualStartFrame);
}
#endif

TEST(MusicNestedHost, Case13BossDefeatAndPhaseResetShareTheSameInputCut) {
    Host host;
    Nested scene(host.pack);
    scene.Boss();
    harkentest::EngineSession session(HostConfig());
    ASSERT_EQ(VN_OK, session.InitResult());
    ASSERT_NO_FATAL_FAILURE(host.ActivateAndPlay());
    ASSERT_NO_FATAL_FAILURE(host.Render(24));
    auto start = host.Onset();
    ASSERT_LT(start, host.pcm.size());
    ASSERT_NO_FATAL_FAILURE(WriteAt(host, start + frame(10.25), scene.inner, 1));
    ASSERT_NO_FATAL_FAILURE(WriteAt(host, start + frame(13.25), host.pack.variableId, 1));
    ASSERT_EQ(VN_OK, Vn_SetValue(scene.inner, 0));
    ASSERT_NO_FATAL_FAILURE(host.RenderTo(start + frame(15)));
    Sample(host, start + frame(8) - 1, .125f, 0);
    Sample(host, start + frame(8), .25f, 0);
    Sample(host, start + frame(11.5) - 1, .25f, 0);
    Sample(host, start + frame(11.5), .4375f, 0);
    Sample(host, start + frame(12), .375f, 0);
    Sample(host, start + frame(13.5) - 1, .375f, 0);
    Sample(host, start + frame(13.5), .375f, .125f);
    Sample(host, start + frame(14), .1875f, .125f);
    Sample(host, start + frame(14.5), 0, .125f);
#if HARKEN_ENGINE_DEV
    CheckJournal(host, scene.outer, scene.inside, scene.outside, VN_MUSIC_TRANSITION_SYNCED,
        start + frame(13.5), start + frame(13.5), start + frame(14.5));
#endif
    ASSERT_NO_FATAL_FAILURE(host.Stop());
}

TEST(MusicNestedHost, Case14CaveLocksTheForestAndWithdrawalUsesTheLatestTime) {
    for (bool returnToForest : {false, true}) {
        SCOPED_TRACE(returnToForest);
        Host host;
        Nested scene(host.pack);
        scene.Forest();
        harkentest::EngineSession session(HostConfig());
        ASSERT_EQ(VN_OK, session.InitResult());
        ASSERT_NO_FATAL_FAILURE(host.ActivateAndPlay());
        ASSERT_NO_FATAL_FAILURE(host.Render(24));
        const auto start = host.Onset();
        ASSERT_LT(start, host.pcm.size());
        ASSERT_NO_FATAL_FAILURE(WriteAt(host, start + frame(22.5), host.pack.variableId, 1));
        ASSERT_NO_FATAL_FAILURE(WriteAt(host, start + frame(23), scene.inner, 1));
        if (returnToForest) ASSERT_NO_FATAL_FAILURE(WriteAt(host, start + frame(23.25), host.pack.variableId, 0));
        ASSERT_NO_FATAL_FAILURE(host.RenderTo(start + frame(25)));
        Sample(host, start, .125f, 0);
        Sample(host, start + frame(23.5) - 1, .125f, 0);
#if HARKEN_ENGINE_DEV
        CheckJournal(host, scene.outer, scene.inside, scene.outside,
            returnToForest ? VN_MUSIC_TRANSITION_CANCELLED : VN_MUSIC_TRANSITION_SYNCED,
            start + frame(24), start + frame(24));
#endif
        if (returnToForest) {
            Sample(host, start + frame(23.5), .125f, 0);
            Sample(host, start + frame(24), .0625f, .125f);
            Sample(host, start + frame(24.5), 0, .25f);
        } else {
            Sample(host, start + frame(24) - 1, .125f, 0);
            Sample(host, start + frame(24), .375f, 0);
            Sample(host, start + frame(24.5), .375f, 0);
        }
        ASSERT_NO_FATAL_FAILURE(host.Stop());
    }
}

TEST(MusicNestedHost, Case14LateReselectionRetainsOnlyTheOuterEntryRule) {
    for (auto policy : {m::Late::Postpone, m::Late::StayOnTime}) {
        SCOPED_TRACE(static_cast<int>(policy));
        Host host;
        Nested scene(host.pack, true);
        scene.Forest(true, policy);
        harkentest::EngineSession session(HostConfig());
        ASSERT_EQ(VN_OK, session.InitResult());
        ASSERT_NO_FATAL_FAILURE(host.ActivateAndPlay());
        ASSERT_NO_FATAL_FAILURE(host.Render(24));
        const auto start = host.Onset();
        ASSERT_LT(start, host.pcm.size());
        ASSERT_NO_FATAL_FAILURE(WriteAt(host, start + frame(22.5), host.pack.variableId, 0));
        ASSERT_NO_FATAL_FAILURE(WriteAt(host, start + frame(23.75), scene.inner, 1));
        ASSERT_NO_FATAL_FAILURE(host.RenderTo(start + frame(26.5)));
        const auto at = policy == m::Late::Postpone ? frame(26) : frame(24);
        Sample(host, start + frame(23.5), .375f, 0);
        Sample(host, start + at - 1, .375f, .125f);
        Sample(host, start + at, 0, .25f);
        Sample(host, start + at + frame(.25), 0, .25f);
#if HARKEN_ENGINE_DEV
        const auto pickup = std::find_if(host.right.begin(), host.right.end(), [](float value) {
            return value > .01f;
        });
        ASSERT_NE(host.right.end(), pickup);
        const auto lock = static_cast<std::uint64_t>(pickup - host.right.begin());
        CheckJournal(host, scene.outer, scene.outside, scene.inside, VN_MUSIC_TRANSITION_STARTED,
                     start + at, lock);
        CheckJournal(host, scene.outer, scene.outside, scene.inside, VN_MUSIC_TRANSITION_SYNCED,
                     start + at, lock);
#endif
        ASSERT_NO_FATAL_FAILURE(host.Stop());
    }
}

} // namespace
