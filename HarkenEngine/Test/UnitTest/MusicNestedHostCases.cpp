#include "Common/MusicScore.h"
#if HARKEN_ENGINE_DEV
#include <harken/HarkenDevelopment.h>
#endif

namespace {
using namespace harkentest::musichost;

struct Nested : ScoreBuilder {
    using ScoreBuilder::ScoreBuilder;
    VnObjectId phase{}, outer{}, inside{}, outside{};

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

TEST(MusicNestedHost, SyncReevaluatesTheVariableWrittenDuringTheTargetsPickup) {
    Host host;
    Nested scene(host.pack);
    const auto old = scene.Part(.125f, 0, 8);
    const auto x = scene.Part(0, .25f, 8, true);
    const auto y = scene.Part(.375f, 0, 8);
    const auto inner = scene.Group({x, y}, scene.inner, {{.exitAt = m::ExitAt::NextBeat}});
    const auto root = scene.Group({old, inner}, host.pack.variableId, {{.exitAt = m::ExitAt::NextMeasure}});
    host.pack.rootId = root.stableId;
    harkentest::EngineSession session(HostConfig());
    ASSERT_EQ(VN_OK, session.InitResult());
    ASSERT_NO_FATAL_FAILURE(host.ActivateAndPlay());
    ASSERT_NO_FATAL_FAILURE(host.Render(24));
    const auto start = host.Onset();
    ASSERT_LT(start, host.pcm.size());
    ASSERT_NO_FATAL_FAILURE(WriteAt(host, start + frame(4.5), host.pack.variableId, 1));
    ASSERT_NO_FATAL_FAILURE(WriteAt(host, start + frame(5.75), scene.inner, 1));
    ASSERT_NO_FATAL_FAILURE(host.RenderTo(start + frame(7)));
    Sample(host, start + frame(5.5) - 1, .125f, 0);
    Sample(host, start + frame(5.5), .125f, .125f);
    Sample(host, start + frame(6) - 1, .125f, .125f);
    Sample(host, start + frame(6), 0, .25f);
    Sample(host, start + frame(6.5) - 1, 0, .25f);
    Sample(host, start + frame(6.5), .375f, 0);
#if HARKEN_ENGINE_DEV
    CheckJournal(host, root.stableId, old.stableId, inner.stableId, VN_MUSIC_TRANSITION_SYNCED,
                 start + frame(6), start + frame(5.5));
    CheckJournal(host, inner.stableId, x.stableId, y.stableId, VN_MUSIC_TRANSITION_SYNCED,
                 start + frame(6.5), start + frame(6.5));
#endif
    ASSERT_NO_FATAL_FAILURE(host.Stop());
}

TEST(MusicNestedHost, UnheardTargetReselectionDoesNotDoubleTheOldSourceFade) {
    Host host;
    Nested scene(host.pack);
    const auto old = scene.Part(.25f, 0, 8);
    const auto x = scene.Part(0, .125f, 8);
    const auto y = scene.Part(0, .375f, 8);
    const auto inner = scene.Group({x, y}, scene.inner, {});
    scene.music.containers.back().response = m::Response::Fixed;
    const auto root = scene.Group({old, inner}, host.pack.variableId, {
        {.from = firstChild, .to = secondChild, .exitAt = m::ExitAt::NextMeasure,
         .fadeOut = {.enabled = 1, .offsetNs = -1000000000, .durationNs = 1000000000}}, {}});
    host.pack.rootId = root.stableId;
    harkentest::EngineSession session(HostConfig());
    ASSERT_EQ(VN_OK, session.InitResult());
    ASSERT_NO_FATAL_FAILURE(host.ActivateAndPlay());
    ASSERT_NO_FATAL_FAILURE(host.Render(24));
    const auto start = host.Onset();
    ASSERT_LT(start, host.pcm.size());
    ASSERT_NO_FATAL_FAILURE(WriteAt(host, start + frame(4.5), host.pack.variableId, 1));
    ASSERT_NO_FATAL_FAILURE(WriteAt(host, start + frame(5.25), scene.inner, 1));
    ASSERT_NO_FATAL_FAILURE(host.RenderTo(start + frame(6.5)));
    Sample(host, start + frame(5), .25f, 0);
    Sample(host, start + frame(5.25), .1875f, 0);
    Sample(host, start + frame(5.375), .15625f, 0);
    Sample(host, start + frame(5.5), .125f, 0);
    Sample(host, start + frame(5.75), .0625f, 0);
    Sample(host, start + frame(6), 0, .375f);
#if HARKEN_ENGINE_DEV
    CheckJournal(host, root.stableId, old.stableId, inner.stableId, VN_MUSIC_TRANSITION_SYNCED,
                 start + frame(6), start + frame(6));
#endif
    ASSERT_NO_FATAL_FAILURE(host.Stop());
}

} // namespace
