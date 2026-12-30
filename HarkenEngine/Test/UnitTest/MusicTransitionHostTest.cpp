#include "Common/MusicScore.h"
#include "DeviceBackend.h"
#include "container/MusicRuntime.h"
#if HARKEN_ENGINE_DEV
#include <harken/HarkenDevelopment.h>
#endif

namespace {
using namespace harkentest::musichost;

TEST(MusicTransitionHost, FirstMusicAfterIdleStartsAtDeviceAcknowledgement) {
    Host host;
    ScoreBuilder score(host.pack);
    host.pack.rootId = score.Group({score.Sound(.04, .125f, 0), score.Sound(.04, -.125f, 0)}, {}, {}).stableId;
    ASSERT_TRUE(host.pack.Build());
    harken::DeviceBackendTestState device{};
    harken::SetDeviceBackendTestState(&device);
    struct ResetDevice {
        ~ResetDevice() { harken::SetDeviceBackendTestState(nullptr); }
    } reset;
    auto config = HostConfig();
    config.deviceMode = VN_DEVICE_REAL;
    harkentest::EngineSession session(config);
    ASSERT_EQ(VN_OK, session.InitResult());
    auto* engine = session.Engine();
    ASSERT_NE(nullptr, engine);
    VnCanonicalPackSetActivationReportV1 report{};
    ASSERT_EQ(VN_OK, Activate(host.pack, report));

    // Let the device outrun the idle window without a control update.
    std::array<float, 4 * block * 2> burst{};
    for (unsigned i = 0; i < 32; ++i)
        ASSERT_TRUE(engine->device.PumpCallbackForTests(burst.data(), 4 * block));
    const auto rendered = engine->mixer.BlocksRendered();
    const auto target = engine->device.EarliestAcknowledgedStartQuantum();
    ASSERT_EQ(rendered + 8, target);
    ASSERT_LT(engine->timelinePool.WindowEndFrame(), rendered * block);
    VnPostActionDesc post{};
    post.structSize = sizeof(post);
    post.actionId = host.pack.actionId;
    ASSERT_EQ(VN_OK, Vn_PostAction(&post, &host.firing));
    EXPECT_LT(engine->timelinePool.PublishCutoffFrame(), target * block);
    for (unsigned i = 0; i < 48; ++i) {
        ASSERT_EQ(VN_OK, Vn_Update());
        ASSERT_TRUE(engine->device.PumpCallbackForTests(host.output.data(), block));
        for (unsigned j = 0; j < block; ++j) host.pcm.push_back(host.output[2 * j]);
    }
    ASSERT_EQ(VN_OK, Vn_Update());
    const auto start = (target - rendered) * block;
    EXPECT_EQ(start, host.Onset());
    EXPECT_EQ(frame(.08), host.Audible());
    for (auto i = start; i < start + frame(.08); ++i)
        ASSERT_TRUE(i < start + frame(.04) ? host.pcm[i] > .01f : host.pcm[i] < -.01f) << i;
    host.CheckEnd(VN_ACTION_OUTCOME_SUCCEEDED);
}

TEST(MusicTransitionHost, ResidentSegmentPlaysThroughRealPackActionAndClip) {
    Host host;
    host.pack.MakeSegment(std::vector<float>(rate * 2, .25f));
    harkentest::EngineSession session(HostConfig());
    ASSERT_EQ(VN_OK, session.InitResult());
    ASSERT_NE(nullptr, harken::detail::ActiveEngine());
    ASSERT_NO_FATAL_FAILURE(host.ActivateAndPlay());
    ASSERT_NO_FATAL_FAILURE(host.Render(128));
    ASSERT_LT(host.Onset(), host.pcm.size());
    EXPECT_EQ(rate / 2, host.Audible());
    ASSERT_NO_FATAL_FAILURE(host.CheckEnd(VN_ACTION_OUTCOME_SUCCEEDED));
}

TEST(MusicTransitionHost, LiveMatchSurvivesNoneAndCanRestart) {
    Host host;
    host.pack.MakeMatch(std::vector<float>(2 * rate, .25f));
    harkentest::EngineSession session(HostConfig());
    ASSERT_EQ(VN_OK, session.InitResult());
    ASSERT_NE(nullptr, harken::detail::ActiveEngine());
    ASSERT_NO_FATAL_FAILURE(host.ActivateAndPlay());
    ASSERT_NO_FATAL_FAILURE(host.Render(20));
    ASSERT_LT(host.Onset(), host.pcm.size());
    ASSERT_EQ(VN_OK, Vn_SetValue(host.pack.variableId, 1.0f));
    ASSERT_NO_FATAL_FAILURE(host.Render(208));
    EXPECT_EQ(host.pcm.size(), host.Onset(host.pcm.size() - block * 4));
    const auto returning = host.pcm.size();
    ASSERT_EQ(VN_OK, Vn_SetValue(host.pack.variableId, 0.0f));
    ASSERT_NO_FATAL_FAILURE(host.Render(20));
    EXPECT_LT(host.Onset(returning), host.pcm.size());
    ASSERT_EQ(VN_OK, Vn_StopActionFiring(host.firing, 0));
    ASSERT_NO_FATAL_FAILURE(host.Render(24));
    host.CheckEnd(VN_ACTION_OUTCOME_CANCELLED);
}

TEST(MusicTransitionHost, StreamedSegmentPlaysEntireClipWithHostWorker) {
    Host host;
    host.pack.MakeSegment(std::vector<float>(2 * rate, .25f), true);
    const auto path = (std::filesystem::path(HARKEN_TEMP_DIR) / "MusicHost" / "One.stream.pack").string();
    harkentest::EngineSession session(HostConfig());
    ASSERT_EQ(VN_OK, session.InitResult());
    ASSERT_NO_FATAL_FAILURE(host.ActivateAndPlay(path.c_str()));
    ASSERT_NO_FATAL_FAILURE(host.Render(146, true));
    EXPECT_EQ(rate / 2, host.Audible());
    host.CheckEnd(VN_ACTION_OUTCOME_SUCCEEDED);
}

TEST(MusicTransitionHost, DeepMatchCarriesTheLastOccurrenceThroughPlayback) {
    Host host;
    auto& f = host.pack;
    f.MakeMatch(f.Stereo(rate, .25f, .125f), false, 73);
    harkentest::EngineSession session(HostConfig());
    ASSERT_EQ(VN_OK, session.InitResult());
    ASSERT_NE(nullptr, harken::detail::ActiveEngine());
    ASSERT_NO_FATAL_FAILURE(host.ActivateAndPlay());
    ASSERT_NO_FATAL_FAILURE(host.Render(20));
    ASSERT_LT(host.Onset(), host.pcm.size());
    EXPECT_GT(host.pcm.back(), .001f);
    EXPECT_NEAR(2 * host.right.back(), host.pcm.back(), .00001f);
    host.Stop();
}

TEST(MusicTransitionHost, ImmediateSwitchKeepsTheTargetHeadAndCutsTheSource) {
    Host host;
    auto& f = host.pack;
    f.MakeTwoSounds(f.Stereo(rate, .25f, 0), f.Stereo(rate, 0, .25f));
    f.music.containers.front().rules = {0, 1};
    f.music.rules.push_back({.stableRuleOrdinal = 1, .exitAt = m::ExitAt::Immediate});
    harkentest::EngineSession session(HostConfig());
    ASSERT_EQ(VN_OK, session.InitResult());
    ASSERT_NE(nullptr, harken::detail::ActiveEngine());
    ASSERT_NO_FATAL_FAILURE(host.ActivateAndPlay());
    ASSERT_NO_FATAL_FAILURE(host.Render(20));
    ASSERT_LT(host.Onset(), host.pcm.size());
    const auto at = host.pcm.size();
    const float reference = host.pcm.back();
    ASSERT_GT(reference, .001f);
    ASSERT_EQ(VN_OK, Vn_SetValue(f.variableId, 1.0f));
    ASSERT_NO_FATAL_FAILURE(host.Render(20));
    const auto it = std::find_if(host.right.begin() + at, host.right.end(), [](float s) { return s > .001f; });
    ASSERT_NE(host.right.end(), it);
    const auto cut = std::size_t(it - host.right.begin());
    EXPECT_NEAR(reference, host.pcm[cut - 1], .00001f);
    EXPECT_NEAR(reference, *it, .00001f);
    EXPECT_NEAR(0.f, host.pcm[cut], .00001f);
    EXPECT_NEAR(0.f, host.pcm.back(), .00001f);
#if HARKEN_ENGINE_DEV
    std::uint64_t cursor = 0;
    bool announced = false, acknowledged = false;
    for (;;) {
        VnMusicTransitionV1 row{};
        row.structSize = sizeof(row);
        ASSERT_EQ(VN_OK, Vn_MonitorReadMusicTransition(cursor, &row));
        if (!row.sequence) break;
        ASSERT_GT(row.sequence, cursor);
        cursor = row.sequence;
        ASSERT_EQ(0u, row.droppedBefore);
        if (row.firing != host.firing || row.targetId != f.secondSoundId) continue;
        EXPECT_EQ(f.soundId, row.sourceId);
        EXPECT_EQ(f.rootId, row.ownerId);
        EXPECT_EQ(1u, row.ruleOrdinal);
        EXPECT_EQ(VN_MUSIC_EXIT_IMMEDIATE, row.requestedExit);
        EXPECT_EQ(VN_MUSIC_EXIT_IMMEDIATE, row.actualExit);
        EXPECT_EQ(at, row.receivedFrame);
        EXPECT_EQ(cut, row.syncFrame);
        EXPECT_EQ(cut, row.lockFrame);
        if (row.stage == VN_MUSIC_TRANSITION_PREPARED) announced = true;
        if (row.stage == VN_MUSIC_TRANSITION_SYNCED) {
            EXPECT_EQ(cut, row.actualStartFrame);
            EXPECT_EQ(cut, row.actualSyncFrame);
            acknowledged = true;
        }
    }
    EXPECT_TRUE(announced);
    EXPECT_TRUE(acknowledged);
#endif
    host.Stop();
}

TEST(MusicTransitionHost, ConsecutiveFixedPlaysUseTheirOwnActionVariablePrefixes) {
    Host host;
    auto& f = host.pack;
    f.MakeTwoSounds(f.Stereo(rate, .25f, 0), f.Stereo(rate, 0, .25f));
    f.music.containers.front().response = m::Response::Fixed;
    const auto play = f.Play(f.music.nodes.front().self);
    f.steps = {play, f.Set(f.variableId, 1.0f), play};
    harkentest::EngineSession session(HostConfig());
    ASSERT_EQ(VN_OK, session.InitResult());
    ASSERT_NE(nullptr, harken::detail::ActiveEngine());
    ASSERT_NO_FATAL_FAILURE(host.ActivateAndPlay());
    ASSERT_NO_FATAL_FAILURE(host.Render(20));
    ASSERT_LT(host.Onset(), host.pcm.size());
    EXPECT_GT(host.pcm.back(), .001f);
    EXPECT_NEAR(host.right.back(), host.pcm.back(), .00001f);
    host.Stop();
}

VnResult Control(Host& host, VnMusicActionCommand command, VnMusicActionStatusV1& status, std::int64_t at = 0) {
    VnMusicActionControlV1 request{};
    request.structSize = sizeof(request);
    request.firing = host.firing;
    request.command = command;
    request.positionFrame = at;
    status = {};
    status.structSize = sizeof(status);
    return Vn_ControlMusicAction(&request, &status);
}

TEST(MusicTransitionHost, PauseFreezesClipCursorAndRemainingDuration) {
    Host host;
    auto& f = host.pack;
    auto samples = f.Stereo(rate, .25f, 0);
    std::fill(samples.begin() + 12000, samples.begin() + rate, .125f);
    f.MakeSegment(std::move(samples));
    harkentest::EngineSession session(HostConfig());
    ASSERT_EQ(VN_OK, session.InitResult());
    ASSERT_NE(nullptr, harken::detail::ActiveEngine());
    ASSERT_NO_FATAL_FAILURE(host.ActivateAndPlay());
    ASSERT_NO_FATAL_FAILURE(host.Render(20));
    ASSERT_LT(host.Onset(), host.pcm.size());
    VnMusicActionStatusV1 status{};
    ASSERT_EQ(VN_OK, Control(host, VN_MUSIC_ACTION_PAUSE, status));
    const auto start = host.Onset(), pause = status.effectiveMixFrame;
    ASSERT_GE(pause, host.pcm.size());
    ASSERT_NO_FATAL_FAILURE(host.Render(110));
    ASSERT_EQ(VN_OK, Control(host, VN_MUSIC_ACTION_QUERY, status));
    ASSERT_EQ(VN_MUSIC_ACTION_PAUSED, status.state);
    EXPECT_EQ(pause - start, status.positionFrame);
    EXPECT_GT(host.pcm[pause - 1], .1f);
    EXPECT_EQ(host.pcm.size(), host.Onset(pause));
    ASSERT_EQ(VN_OK, Control(host, VN_MUSIC_ACTION_RESUME, status));
    const auto resume = status.effectiveMixFrame;
    const auto middle = start + resume - pause + 12000;
    ASSERT_NO_FATAL_FAILURE(host.RenderTo(middle + 16000));
    EXPECT_EQ(resume, host.Onset(pause));
    EXPECT_NEAR(.25f, host.pcm[middle - 1], .00001f);
    EXPECT_NEAR(.125f, host.pcm[middle], .00001f);
    EXPECT_EQ(24000, host.Audible());
    host.CheckEnd(VN_ACTION_OUTCOME_SUCCEEDED);
}

TEST(MusicTransitionHost, SingleSeekKeepsTheFinalTailButDoesNotReviveSkippedRepeats) {
    Host host;
    ScoreBuilder score(host.pack);
    const auto part = score.Part(.125f, 0, 1, false, 1, true);
    host.pack.rootId = score.Group({part}, {}, {}).stableId;
    score.music.containers.back().mode = m::Mode::Single;
    score.music.rows.front().repeat = {2, 0};
    harkentest::EngineSession session(HostConfig());
    ASSERT_EQ(VN_OK, session.InitResult());
    ASSERT_NO_FATAL_FAILURE(host.ActivateAndPlay());
    ASSERT_NO_FATAL_FAILURE(host.RenderTo(frame(1.5)));
    const auto start = host.Onset();
    // Continuous playback includes the first release. A seek has no previous body.
    Sample(host, start + frame(1.25), host.pack.samples[frame(1.25)] + host.pack.samples[frame(.25)], 0);
    VnMusicActionStatusV1 status{};
    ASSERT_EQ(VN_OK, Control(host, VN_MUSIC_ACTION_SEEK, status, frame(1.25)));
    const auto body = status.effectiveMixFrame;
    ASSERT_NO_FATAL_FAILURE(host.RenderTo(body + block));
    Sample(host, body, host.pack.samples[frame(.25)], 0);
    ASSERT_EQ(VN_OK, Control(host, VN_MUSIC_ACTION_SEEK, status, frame(2.25)));
    const auto tail = status.effectiveMixFrame;
    ASSERT_NO_FATAL_FAILURE(host.RenderTo(tail + frame(1)));
    ASSERT_GT(host.pcm.size(), tail + frame(.75));
    for (std::uint64_t i = 0; i < frame(.75); ++i)
        ASSERT_NEAR(host.pack.samples[frame(1.25) + i], host.pcm[tail + i], .00001f) << i;
    Sample(host, tail + frame(.75), 0, 0);
    ASSERT_NO_FATAL_FAILURE(host.CheckEnd(VN_ACTION_OUTCOME_SUCCEEDED));
}

TEST(MusicTransitionHost, QueryAndRepeatedSeeksShareEntryAsZero) {
    for (const bool wrapped : {false, true}) {
        SCOPED_TRACE(wrapped);
        Host host;
        ScoreBuilder score(host.pack);
        const auto part = score.Part(.25f, 0, 4, true);
        constexpr std::int64_t pickup = rate / 2;
        host.pack.rootId = (wrapped ? score.Group({part}, {}, {}) : part).stableId;
        auto& samples = host.pack.samples;
        for (unsigned i = 0; i < samples.size() / 2; ++i)
            samples[i] = .125f + static_cast<float>(i % 16381) / 65536.f;
        harkentest::EngineSession session(HostConfig());
        ASSERT_EQ(VN_OK, session.InitResult());
        ASSERT_NO_FATAL_FAILURE(host.ActivateAndPlay());
        ASSERT_NO_FATAL_FAILURE(host.Render(20));
        const auto start = host.Onset();
        ASSERT_LT(start, host.pcm.size());
        VnMusicActionStatusV1 status{};
        for (const auto position : {frame(.2), frame(1.6)}) {
            ASSERT_NO_FATAL_FAILURE(host.RenderTo(start + position));
            ASSERT_EQ(VN_OK, Control(host, VN_MUSIC_ACTION_QUERY, status));
            const auto cursor = static_cast<std::size_t>(status.positionFrame + pickup);
            ASSERT_GT(cursor, 0u);
            ASSERT_LT(cursor + block, samples.size() / 2);
            Sample(host, host.pcm.size() - 1, samples[cursor - 1], 0);
            ASSERT_EQ(VN_OK, Control(host, VN_MUSIC_ACTION_SEEK, status, status.positionFrame));
            const auto at = status.effectiveMixFrame;
            ASSERT_NO_FATAL_FAILURE(host.RenderTo(at + block));
            Sample(host, at, samples[cursor], 0);
            Sample(host, at + block - 1, samples[cursor + block - 1], 0);
        }
        ASSERT_EQ(VN_OK, Control(host, VN_MUSIC_ACTION_PAUSE, status));
        ASSERT_NO_FATAL_FAILURE(host.RenderTo(status.effectiveMixFrame + block));
        ASSERT_EQ(VN_OK, Control(host, VN_MUSIC_ACTION_SEEK, status, -2 * pickup));
        ASSERT_NO_FATAL_FAILURE(host.RenderTo(status.effectiveMixFrame + block));
        ASSERT_EQ(VN_OK, Control(host, VN_MUSIC_ACTION_QUERY, status));
        EXPECT_EQ(-pickup, status.positionFrame);
        ASSERT_EQ(VN_OK, Control(host, VN_MUSIC_ACTION_RESUME, status));
        const auto resumed = status.effectiveMixFrame;
        ASSERT_NO_FATAL_FAILURE(host.RenderTo(resumed + block));
        Sample(host, resumed, samples.front(), 0);
        ASSERT_NO_FATAL_FAILURE(host.Stop());
    }
}

TEST(MusicTransitionHost, SeekIntoClipAndSeekAgainWhileFrozen) {
    Host host;
    auto& f = host.pack;
    auto samples = f.Stereo(rate, .25f, 0);
    std::fill(samples.begin() + 12000, samples.begin() + rate, .125f);
    f.MakeSegment(std::move(samples));
    harkentest::EngineSession session(HostConfig());
    ASSERT_EQ(VN_OK, session.InitResult());
    ASSERT_NE(nullptr, harken::detail::ActiveEngine());
    ASSERT_NO_FATAL_FAILURE(host.ActivateAndPlay());
    ASSERT_NO_FATAL_FAILURE(host.Render(20));
    ASSERT_LT(host.Onset(), host.pcm.size());
    VnMusicActionStatusV1 status{};
    ASSERT_EQ(VN_OK, Control(host, VN_MUSIC_ACTION_SEEK, status, 16000));
    auto at = status.effectiveMixFrame;
    ASSERT_EQ(2u, status.transportGeneration);
    ASSERT_NO_FATAL_FAILURE(host.RenderTo(at + 1500));
    EXPECT_NEAR(.25f, host.pcm[at - 1], .00001f);
    EXPECT_NEAR(.125f, host.pcm[at], .00001f);
    ASSERT_EQ(VN_OK, Control(host, VN_MUSIC_ACTION_PAUSE, status));
    const auto pause = status.effectiveMixFrame;
    ASSERT_NO_FATAL_FAILURE(host.RenderTo(pause + 1200));
    ASSERT_EQ(VN_OK, Control(host, VN_MUSIC_ACTION_SEEK, status, 4000));
    ASSERT_EQ(3u, status.transportGeneration);
    ASSERT_NO_FATAL_FAILURE(host.Render(50));
    ASSERT_EQ(VN_OK, Control(host, VN_MUSIC_ACTION_QUERY, status));
    EXPECT_EQ(VN_MUSIC_ACTION_PAUSED, status.state);
    EXPECT_EQ(4000u, status.positionFrame);
    ASSERT_EQ(VN_OK, Control(host, VN_MUSIC_ACTION_RESUME, status));
    at = status.effectiveMixFrame;
    ASSERT_NO_FATAL_FAILURE(host.RenderTo(at + 24000));
    EXPECT_EQ(at, host.Onset(pause));
    EXPECT_NEAR(.25f, host.pcm[at], .00001f);
    EXPECT_NEAR(.25f, host.pcm[at + 7999], .00001f);
    EXPECT_NEAR(.125f, host.pcm[at + 8000], .00001f);
    EXPECT_EQ(host.pcm.size(), host.Onset(at + 20000));
    host.CheckEnd(VN_ACTION_OUTCOME_SUCCEEDED);
}

TEST(MusicTransitionHost, DeclinedSeekDoesNotCutAnActiveVoice) {
    Host host;
    auto& f = host.pack;
    f.MakeSegment(f.Stereo(rate, .25f, 0));
    auto config = HostConfig();
    config.maxVoices = 1;
    harkentest::EngineSession session(config);
    ASSERT_EQ(VN_OK, session.InitResult());
    ASSERT_NE(nullptr, harken::detail::ActiveEngine());
    ASSERT_NO_FATAL_FAILURE(host.ActivateAndPlay());
    ASSERT_NO_FATAL_FAILURE(host.Render(20));
    const auto before = host.Onset();
    ASSERT_LT(before, host.pcm.size());
    VnMusicActionStatusV1 status{};
    ASSERT_NE(VN_OK, Control(host, VN_MUSIC_ACTION_SEEK, status, 16000));
    ASSERT_EQ(VN_OK, Control(host, VN_MUSIC_ACTION_QUERY, status));
    EXPECT_EQ(1u, status.transportGeneration);
    ASSERT_NO_FATAL_FAILURE(host.Render(120));
    EXPECT_EQ(24000u, host.Audible());
    EXPECT_NEAR(.25f, host.pcm[before + 23999], .00001f);
    host.CheckEnd(VN_ACTION_OUTCOME_SUCCEEDED);
}

TEST(MusicTransitionHost, OneSeekMovesAllParallelMusicRootsTogether) {
    Host host;
    auto& f = host.pack;
    auto samples = f.Stereo(rate, .125f, 0);
    std::fill(samples.begin() + 12000, samples.begin() + rate, .0625f);
    f.MakeSegment(std::move(samples));
    const auto play = f.Play(f.music.nodes.front().self);
    f.steps = {play, play};
    harkentest::EngineSession session(HostConfig());
    ASSERT_EQ(VN_OK, session.InitResult());
    ASSERT_NE(nullptr, harken::detail::ActiveEngine());
    ASSERT_NO_FATAL_FAILURE(host.ActivateAndPlay());
    ASSERT_NO_FATAL_FAILURE(host.Render(20));
    ASSERT_LT(host.Onset(), host.pcm.size());
    VnMusicActionStatusV1 status{};
    ASSERT_EQ(VN_OK, Control(host, VN_MUSIC_ACTION_SEEK, status, 12000));
    ASSERT_EQ(2u, status.rootCount);
    const auto at = status.effectiveMixFrame;
    ASSERT_NO_FATAL_FAILURE(host.RenderTo(at + 16000));
    EXPECT_NEAR(.25f, host.pcm[at - 1], .00001f);
    EXPECT_NEAR(.125f, host.pcm[at], .00001f);
    EXPECT_NEAR(.125f, host.pcm[at + 11999], .00001f);
    EXPECT_EQ(host.pcm.size(), host.Onset(at + 12000));
    host.CheckEnd(VN_ACTION_OUTCOME_SUCCEEDED);
}

TEST(MusicTransitionHost, RepeatedSeeksAndLiveChangesReleaseEntireSupersededTrees) {
    Host host;
    auto& f = host.pack;
    f.MakeTwoSounds(f.Stereo(rate, .25f, 0), f.Stereo(rate, 0, .25f));
    f.music.containers.front().rules = {0, 1};
    f.music.rules.push_back({.stableRuleOrdinal = 1, .exitAt = m::ExitAt::Immediate});
    harkentest::EngineSession session(HostConfig());
    ASSERT_EQ(VN_OK, session.InitResult());
    ASSERT_NE(nullptr, harken::detail::ActiveEngine());
    ASSERT_NO_FATAL_FAILURE(host.ActivateAndPlay());
    ASSERT_NO_FATAL_FAILURE(host.Render(20));
    ASSERT_LT(host.Onset(), host.pcm.size());
    auto* engine = harken::detail::ActiveEngine();
    ASSERT_NE(nullptr, engine);
    VnMusicActionStatusV1 status{};
    for (unsigned i = 0; i < 48; ++i) {
        SCOPED_TRACE(i);
        ASSERT_EQ(VN_OK, Vn_SetValue(f.variableId, (i & 1) ? 0.f : 1.f));
        ASSERT_NO_FATAL_FAILURE(host.Render(16));
        ASSERT_GT(((i & 1) ? host.pcm : host.right).back(), .1f);
        if ((i & 3) == 3) {
            ASSERT_EQ(VN_OK, Control(host, VN_MUSIC_ACTION_SEEK, status, (i + 1) * block));
            ASSERT_NO_FATAL_FAILURE(host.Render(16));
            EXPECT_GT(host.pcm.back(), .1f);
        }
        const auto& sessionState = *engine->musicSession;
        ASSERT_LE(sessionState.trees.size(), 2u);
        for (const auto& tree : sessionState.trees) {
            EXPECT_LE(tree->leaves.size(), 2u);
            EXPECT_LE(tree->operations.size(), 8u);
            EXPECT_LE(tree->retiring.size(), 1u);
            const auto* row = engine->ResolvePlayableService(tree->service);
            ASSERT_NE(nullptr, row);
            EXPECT_LE(row->scheduleAggregate->musicTree->batches.size(), 2u);
        }
    }
    ASSERT_NO_FATAL_FAILURE(host.Stop());
    EXPECT_TRUE(engine->musicSession->trees.empty());
}

TEST(MusicTransitionHost, VariableAcceptedWhilePausedKeepsBothClockDomainsAcrossResume) {
    Host host;
    auto& f = host.pack;
    f.MakeTwoSounds(f.Stereo(4 * rate, .125f, 0), f.Stereo(4 * rate, 0, .25f));
    f.music.containers.front().rules = {0, 1};
    f.music.rules.push_back({.stableRuleOrdinal = 1, .exitAt = m::ExitAt::Immediate,
        .fadeOut = {.enabled = 1, .durationNs = 200'000'000}});
    harkentest::EngineSession session(HostConfig());
    ASSERT_EQ(VN_OK, session.InitResult());
    auto* engine = harken::detail::ActiveEngine();
    ASSERT_NE(nullptr, engine);
    ASSERT_NO_FATAL_FAILURE(host.ActivateAndPlay());
    ASSERT_NO_FATAL_FAILURE(host.Render(24));
    VnMusicActionStatusV1 status{};
    ASSERT_EQ(VN_OK, Control(host, VN_MUSIC_ACTION_PAUSE, status));
    const auto pause = status.effectiveMixFrame;
    ASSERT_NO_FATAL_FAILURE(host.Render(16));
    ASSERT_EQ(VN_OK, Control(host, VN_MUSIC_ACTION_QUERY, status));
    ASSERT_EQ(VN_MUSIC_ACTION_PAUSED, status.state);
    const auto write = host.pcm.size();
    ASSERT_EQ(VN_OK, Vn_SetValue(f.variableId, 1.f));
    auto& tree = *engine->musicSession->trees.front();
    ASSERT_EQ(1u, tree.writes.size());
    const auto due = tree.writes.front().due;
    ASSERT_GE(due, write);
    ASSERT_NO_FATAL_FAILURE(host.Render(128));
    ASSERT_EQ(VN_OK, Control(host, VN_MUSIC_ACTION_RESUME, status));
    const auto resume = status.effectiveMixFrame;
    ASSERT_NO_FATAL_FAILURE(host.Render(10));
    ASSERT_FALSE(tree.plan.changes.empty());
    const auto& c = tree.plan.changes.back();
    EXPECT_EQ(pause, c.received);
    EXPECT_EQ(pause, c.due);
    const auto at = tree.transport.ToMixFrame(c.sync);
    ASSERT_GE(at, resume);
    ASSERT_LT(at, host.right.size());
    EXPECT_EQ(0.f, host.right[at - 1]);
    EXPECT_NEAR(.25f, host.right[at], .00001f);
    EXPECT_EQ(resume, host.Onset(pause));
#if HARKEN_ENGINE_DEV
    std::uint64_t cursor = 0;
    bool synced = false;
    for (;;) {
        VnMusicTransitionV1 row{};
        row.structSize = sizeof(row);
        ASSERT_EQ(VN_OK, Vn_MonitorReadMusicTransition(cursor, &row));
        if (!row.sequence) break;
        ASSERT_GT(row.sequence, cursor);
        cursor = row.sequence;
        if (row.firing != host.firing || row.targetId != f.secondSoundId) continue;
        EXPECT_EQ(write, row.receivedFrame);
        EXPECT_EQ(due, row.dueFrame);
        EXPECT_GE(row.decisionFrame, resume);
        EXPECT_EQ(at, row.syncFrame);
        if (row.stage == VN_MUSIC_TRANSITION_SYNCED) {
            EXPECT_EQ(at, row.actualSyncFrame);
            synced = true;
        }
    }
    EXPECT_TRUE(synced);
#endif
    host.Stop();
}

TEST(MusicTransitionHost, PendingBeatKeepsItsRemainingFramesAndItsOriginalDecisionWhileFrozen) {
    for (const bool bounce : {false, true}) {
        SCOPED_TRACE(bounce);
        Host host;
        auto& f = host.pack;
        ScoreBuilder s(f);
        const auto day = s.Part(.125f, 0, 4);
        const auto night = s.Part(0, .25f, 4);
        const auto root = s.Group({day, night}, f.variableId, {{.exitAt = m::ExitAt::NextBeat}});
        f.rootId = root.stableId;
        harkentest::EngineSession session(HostConfig());
        ASSERT_EQ(VN_OK, session.InitResult());
        auto* engine = harken::detail::ActiveEngine();
        ASSERT_NE(nullptr, engine);
        ASSERT_NO_FATAL_FAILURE(host.ActivateAndPlay());
        ASSERT_NO_FATAL_FAILURE(host.Render(24));
        const auto write = host.pcm.size();
        ASSERT_EQ(VN_OK, Vn_SetValue(f.variableId, 1.f));
        ASSERT_NO_FATAL_FAILURE(host.Render(9));
        auto& tree = *engine->musicSession->trees.front();
        ASSERT_FALSE(tree.plan.changes.empty());
        const auto pending = tree.plan.changes.back();
        const auto beat = host.Onset() + rate / 2;
        ASSERT_EQ(beat, pending.sync);
        VnMusicActionStatusV1 status{};
        ASSERT_EQ(VN_OK, Control(host, VN_MUSIC_ACTION_PAUSE, status));
        const auto pause = status.effectiveMixFrame;
        ASSERT_LT(pause, beat);
        ASSERT_NO_FATAL_FAILURE(host.Render(100));
        if (bounce) {
            ASSERT_EQ(VN_OK, Vn_SetValue(f.variableId, 0));
            ASSERT_NO_FATAL_FAILURE(host.Render(16));
            ASSERT_EQ(VN_OK, Vn_SetValue(f.variableId, 1));
            ASSERT_NO_FATAL_FAILURE(host.Render(16));
        }
        ASSERT_EQ(VN_OK, Control(host, VN_MUSIC_ACTION_RESUME, status));
        const auto resume = status.effectiveMixFrame;
        const auto sync = resume + (beat - pause);
        ASSERT_NO_FATAL_FAILURE(host.RenderTo(sync + block * 4));
        Sample(host, pause - 1, .125f, 0);
        Sample(host, pause, 0, 0);
        Sample(host, resume - 1, 0, 0);
        Sample(host, resume, .125f, 0);
        Sample(host, sync - 1, .125f, 0);
        Sample(host, sync, 0, .25f);
#if HARKEN_ENGINE_DEV
        std::uint64_t cursor = 0;
        unsigned fired = 0;
        for (;;) {
            VnMusicTransitionV1 row{};
            row.structSize = sizeof(row);
            ASSERT_EQ(VN_OK, Vn_MonitorReadMusicTransition(cursor, &row));
            if (!row.sequence) break;
            ASSERT_GT(row.sequence, cursor);
            cursor = row.sequence;
            if (row.firing != host.firing || row.targetId != night.stableId) continue;
            EXPECT_EQ(write, row.receivedFrame);
            EXPECT_EQ(pending.due, row.dueFrame);
            EXPECT_EQ(pending.decided, row.decisionFrame);
            EXPECT_EQ(pending.immutableThroughExclusive, row.immutableThroughExclusive);
            EXPECT_NE(VN_MUSIC_TRANSITION_CANCELLED, row.stage);
            if (row.stage == VN_MUSIC_TRANSITION_SYNCED) {
                EXPECT_EQ(sync, row.actualSyncFrame);
                ++fired;
            }
        }
        EXPECT_EQ(1u, fired);
#endif
        host.Stop();
    }
}

TEST(MusicTransitionHost, OnePauseMovesEveryRootInTheSameOutputFrame) {
    Host host;
    auto& f = host.pack;
    f.MakeSegment(f.Stereo(rate, .125f, 0));
    const auto play = f.Play(f.music.nodes.front().self);
    f.steps = {play, play, play};
    harkentest::EngineSession session(HostConfig());
    ASSERT_EQ(VN_OK, session.InitResult());
    ASSERT_NO_FATAL_FAILURE(host.ActivateAndPlay());
    ASSERT_NO_FATAL_FAILURE(host.Render(18));
    VnMusicActionStatusV1 status{};
    for (unsigned cycle = 0; cycle < 4; ++cycle) {
        SCOPED_TRACE(cycle);
        ASSERT_EQ(VN_OK, Control(host, VN_MUSIC_ACTION_PAUSE, status));
        ASSERT_EQ(3u, status.rootCount);
        const auto paused = status.effectiveMixFrame;
        ASSERT_NO_FATAL_FAILURE(host.Render(12));
        ASSERT_EQ(VN_OK, Control(host, VN_MUSIC_ACTION_QUERY, status));
        ASSERT_EQ(VN_MUSIC_ACTION_PAUSED, status.state);
        ASSERT_EQ(paused, status.effectiveMixFrame);
        Sample(host, paused - 1, .375f, 0);
        Sample(host, paused, 0, 0);
        ASSERT_EQ(VN_OK, Control(host, VN_MUSIC_ACTION_RESUME, status));
        const auto resumed = status.effectiveMixFrame;
        ASSERT_NO_FATAL_FAILURE(host.Render(10));
        Sample(host, resumed - 1, 0, 0);
        Sample(host, resumed, .375f, 0);
    }
    ASSERT_NO_FATAL_FAILURE(host.Render(100));
    EXPECT_EQ(rate / 2, host.Audible());
    host.CheckEnd(VN_ACTION_OUTCOME_SUCCEEDED);
}

TEST(MusicTransitionHost, AJoiningFirstRootCannotReportCompletionBeforeTheControlFrame) {
    std::uint64_t joined = 0;
    for (const auto command : {VN_MUSIC_ACTION_QUERY, VN_MUSIC_ACTION_PAUSE,
                               VN_MUSIC_ACTION_RESUME, VN_MUSIC_ACTION_SEEK}) {
        SCOPED_TRACE(command);
        Host host;
        auto& f = host.pack;
        ScoreBuilder score(f);
        const auto first = score.Part(0, .25f, 3);
        const auto second = score.Part(.125f, 0, 4);
        f.steps = {f.Play(first, 1000000000ull), f.Play(second)};
        harkentest::EngineSession session(HostConfig());
        ASSERT_EQ(VN_OK, session.InitResult());
        ASSERT_NO_FATAL_FAILURE(host.ActivateAndPlay());
        ASSERT_NO_FATAL_FAILURE(host.Render(18));
        VnMusicActionStatusV1 status{};
        if (command == VN_MUSIC_ACTION_QUERY) {
            // Discover the preparation window without assuming its size.
            do {
                ASSERT_NO_FATAL_FAILURE(host.Render(1));
                ASSERT_EQ(VN_OK, Control(host, VN_MUSIC_ACTION_QUERY, status));
                ASSERT_LT(host.pcm.size(), rate);
            } while (status.rootCount < 2);
            joined = host.pcm.size();
        } else {
            if (command == VN_MUSIC_ACTION_RESUME)
                ASSERT_EQ(VN_OK, Control(host, VN_MUSIC_ACTION_PAUSE, status));
            ASSERT_NO_FATAL_FAILURE(host.RenderTo(joined - block));
            const auto position = command == VN_MUSIC_ACTION_SEEK ? rate / 4 : 0;
            ASSERT_EQ(VN_OK, Control(host, command, status, position));
            ASSERT_EQ(1u, status.rootCount);
            const auto edge = status.effectiveMixFrame;
            const auto pending = command == VN_MUSIC_ACTION_PAUSE ? VN_MUSIC_ACTION_PAUSING :
                                 command == VN_MUSIC_ACTION_RESUME ? VN_MUSIC_ACTION_RESUMING : VN_MUSIC_ACTION_SEEKING;
            ASSERT_EQ(pending, status.state);
            const auto generation = status.transportGeneration;
            ASSERT_NO_FATAL_FAILURE(host.Render(1));
            ASSERT_LE(host.pcm.size(), edge);
            ASSERT_EQ(VN_OK, Control(host, VN_MUSIC_ACTION_QUERY, status));
            ASSERT_EQ(2u, status.rootCount);
            EXPECT_EQ(edge, status.effectiveMixFrame);
            EXPECT_EQ(pending, status.state);
            EXPECT_EQ(generation, status.transportGeneration);
            EXPECT_EQ(position, status.positionFrame);
            ASSERT_NO_FATAL_FAILURE(host.RenderTo(edge + block));
            ASSERT_EQ(VN_OK, Control(host, VN_MUSIC_ACTION_QUERY, status));
            EXPECT_EQ(command == VN_MUSIC_ACTION_PAUSE ? VN_MUSIC_ACTION_PAUSED : VN_MUSIC_ACTION_PLAYING, status.state);
        }
        ASSERT_NO_FATAL_FAILURE(host.RenderTo(frame(1.2)));
        host.Stop();
    }
}

TEST(MusicTransitionHost, ResumePreparesTheQueueSuccessorBeforeTheFirstUnfrozenBlock) {
    Host host;
    ScoreBuilder score(host.pack);
    auto& f = host.pack;
    f.steps = {f.Play(score.Group({score.Sound(.1, .125f, 0), score.Sound(.05, 0, .25f)}, {}, {}))};
    auto config = HostConfig();
    config.scheduleLeadBlocks = 4;
    harkentest::EngineSession session(config);
    ASSERT_EQ(VN_OK, session.InitResult());
    ASSERT_NO_FATAL_FAILURE(host.ActivateAndPlay());
    ASSERT_NO_FATAL_FAILURE(host.Render(16));
    VnMusicActionStatusV1 status{};
    ASSERT_EQ(VN_OK, Control(host, VN_MUSIC_ACTION_PAUSE, status));
    const auto pause = status.effectiveMixFrame;
    ASSERT_NO_FATAL_FAILURE(host.Render(11));
    ASSERT_EQ(VN_OK, Control(host, VN_MUSIC_ACTION_RESUME, status));
    const auto resume = status.effectiveMixFrame;
    const auto seam = host.Onset() + frame(.1) + resume - pause;
    ASSERT_NO_FATAL_FAILURE(host.RenderTo(seam + frame(.05) + 16 * block));
    Sample(host, pause - 1, .125f, 0);
    Sample(host, resume - 1, 0, 0);
    Sample(host, resume, .125f, 0);
    Sample(host, seam - 1, .125f, 0);
    Sample(host, seam, 0, .25f);
    EXPECT_EQ(frame(.1), host.Audible());
    EXPECT_EQ(frame(.05), std::count(host.right.begin(), host.right.end(), .25f));
    host.CheckEnd(VN_ACTION_OUTCOME_SUCCEEDED);
}


TEST(MusicTransitionHost, PausePreservesTheUnelapsedDelayOfALaterMusicRoot) {
    Host host;
    auto& f = host.pack;
    ScoreBuilder score(f);
    const auto a = score.Group({score.Sound(3, .125f, 0)}, {}, {});
    const auto b = score.Group({score.Sound(2, 0, .25f)}, {}, {});
    f.steps = {f.Play(a), f.Play(b, 1000000000ull)};
    harkentest::EngineSession session(HostConfig());
    ASSERT_EQ(VN_OK, session.InitResult());
    ASSERT_NO_FATAL_FAILURE(host.ActivateAndPlay());
    ASSERT_NO_FATAL_FAILURE(host.Render(18));
    VnMusicActionStatusV1 status{};
    ASSERT_EQ(VN_OK, Control(host, VN_MUSIC_ACTION_PAUSE, status));
    const auto pause = status.effectiveMixFrame;
    ASSERT_NO_FATAL_FAILURE(host.RenderTo(frame(1.2)));
    Sample(host, pause - 1, .125f, 0);
    Sample(host, pause, 0, 0);
    Sample(host, frame(1.1), 0, 0);
    ASSERT_EQ(VN_OK, Control(host, VN_MUSIC_ACTION_QUERY, status));
    EXPECT_EQ(VN_MUSIC_ACTION_PAUSED, status.state);
    ASSERT_EQ(VN_OK, Control(host, VN_MUSIC_ACTION_RESUME, status));
    const auto resume = status.effectiveMixFrame;
    const auto bStart = host.Onset() + frame(1) + (resume - pause);
    ASSERT_NO_FATAL_FAILURE(host.RenderTo(bStart + 1));
    Sample(host, resume, .125f, 0);
    Sample(host, bStart - 1, .125f, 0);
    Sample(host, bStart, .125f, .25f);
    host.Stop();
}

TEST(MusicTransitionHost, ADelayedChoiceDrawsOnlyWhenTheResumedRootStarts) {
    Host host;
    auto& f = host.pack;
    ScoreBuilder score(f);
    const auto a = score.Group({score.Sound(3, .125f, 0)}, {}, {});
    const auto b = score.Group({score.Sound(.1, 0, .25f), score.Sound(.1, 0, .125f)}, {}, {});
    f.music.containers.back().mode = m::Mode::Single;
    f.music.containers.back().memoryScope = MemoryScopeV1::Global;
    f.steps = {f.Play(a), f.Play(b, 1000000000ull), f.Play(b, 1250000000ull)};
    harkentest::EngineSession session(HostConfig());
    ASSERT_EQ(VN_OK, session.InitResult());
    ASSERT_NO_FATAL_FAILURE(host.ActivateAndPlay());
    ASSERT_NO_FATAL_FAILURE(host.Render(18));
    VnMusicActionStatusV1 status{};
    ASSERT_EQ(VN_OK, Control(host, VN_MUSIC_ACTION_PAUSE, status));
    const auto pause = status.effectiveMixFrame;
    ASSERT_NO_FATAL_FAILURE(host.RenderTo(frame(1.4)));
    ASSERT_EQ(VN_OK, Control(host, VN_MUSIC_ACTION_RESUME, status));
    const auto first = host.Onset() + rate + (status.effectiveMixFrame - pause);
    ASSERT_NO_FATAL_FAILURE(host.RenderTo(first + frame(.3)));
    Sample(host, first, .125f, .25f);
    Sample(host, first + frame(.25), .125f, .125f);
    host.Stop();
}

TEST(MusicTransitionHost, ASeekRetainsTheStartDelayOfBothArmedAndDeferredRoots) {
    for (const bool armed : {false, true}) {
        SCOPED_TRACE(armed);
        Host host;
        auto& f = host.pack;
        ScoreBuilder score(f);
        const auto a = score.Part(.125f, 0, 4);
        const auto b = score.Part(0, .25f, 3, true, 0, true);
        auto& target = f.additionalMedia.front().planar;
        target[target.size() / 2 + rate * 3 / 2] = .1875f;
        f.steps = {f.Play(a), f.Play(b, 1000000000ull)};
        harkentest::EngineSession session(HostConfig());
        ASSERT_EQ(VN_OK, session.InitResult());
        ASSERT_NO_FATAL_FAILURE(host.ActivateAndPlay());
        ASSERT_NO_FATAL_FAILURE(host.Render(18));
        VnMusicActionStatusV1 status{};
        const auto original = host.Onset() + rate;
        if (armed) {
            do {
                ASSERT_NO_FATAL_FAILURE(host.Render(1));
                ASSERT_EQ(VN_OK, Control(host, VN_MUSIC_ACTION_QUERY, status));
                ASSERT_LT(host.pcm.size(), original);
            } while (status.rootCount < 2);
        }
        ASSERT_EQ(VN_OK, Control(host, VN_MUSIC_ACTION_PAUSE, status));
        const auto pause = status.effectiveMixFrame;
        ASSERT_LT(pause, original);
        ASSERT_NO_FATAL_FAILURE(host.RenderTo(pause + block));
        ASSERT_EQ(VN_OK, Control(host, VN_MUSIC_ACTION_SEEK, status, rate));
        ASSERT_NO_FATAL_FAILURE(host.RenderTo(status.effectiveMixFrame + block));
        ASSERT_EQ(VN_OK, Control(host, VN_MUSIC_ACTION_QUERY, status));
        ASSERT_EQ(VN_MUSIC_ACTION_PAUSED, status.state);
        EXPECT_EQ(rate, status.positionFrame);
        ASSERT_EQ(VN_OK, Control(host, VN_MUSIC_ACTION_RESUME, status));
        const auto resumed = status.effectiveMixFrame;
        const auto start = original + (resumed - pause);
        ASSERT_NO_FATAL_FAILURE(host.RenderTo(start + block));
        Sample(host, resumed, .125f, 0);
        Sample(host, start - 1, .125f, 0);
        Sample(host, start, .125f, .1875f);
        Sample(host, start + 1, .125f, .25f * 1.0625f);
        host.Stop();
    }
}

TEST(MusicTransitionHost, ADeferredPlayAloneHasNoMusicTransportYet) {
    Host host;
    auto& f = host.pack;
    f.MakeSegment(f.Stereo(rate, .125f, 0));
    f.steps = {f.Play(f.music.nodes.front().self, 1000000000ull)};
    harkentest::EngineSession session(HostConfig());
    ASSERT_EQ(VN_OK, session.InitResult());
    ASSERT_NO_FATAL_FAILURE(host.ActivateAndPlay());
    VnMusicActionStatusV1 status{};
    EXPECT_EQ(VN_CAPABILITY_UNAVAILABLE, Control(host, VN_MUSIC_ACTION_PAUSE, status));
    EXPECT_EQ(VN_CAPABILITY_UNAVAILABLE, Control(host, VN_MUSIC_ACTION_SEEK, status, 100));
    ASSERT_NO_FATAL_FAILURE(host.RenderTo(frame(1.1)));
    Sample(host, frame(1.1) - 1, .125f, 0);
    host.Stop();
}

TEST(MusicTransitionHost, AShortFirstRootCannotStrandALaterPausedPlay) {
    Host host;
    auto& f = host.pack;
    ScoreBuilder score(f);
    const auto a = score.Group({score.Sound(.025, .125f, 0)}, {}, {});
    const auto b = score.Group({score.Sound(.2, 0, .25f)}, {}, {});
    f.steps = {f.Play(a), f.Play(b, 1000000000ull)};
    harkentest::EngineSession session(HostConfig());
    ASSERT_EQ(VN_OK, session.InitResult());
    ASSERT_NO_FATAL_FAILURE(host.ActivateAndPlay());
    ASSERT_NO_FATAL_FAILURE(host.Render(5));
    ASSERT_GT(host.pcm.back(), .1f);
    VnMusicActionStatusV1 status{};
    ASSERT_EQ(VN_OK, Control(host, VN_MUSIC_ACTION_PAUSE, status));
    const auto pause = status.effectiveMixFrame;
    ASSERT_NO_FATAL_FAILURE(host.Render(20));
    ASSERT_EQ(VN_OK, Control(host, VN_MUSIC_ACTION_RESUME, status));
    const auto start = host.Onset() + rate + (status.effectiveMixFrame - pause);
    ASSERT_NO_FATAL_FAILURE(host.RenderTo(start + frame(.3)));
    Sample(host, start - 1, 0, 0);
    Sample(host, start, 0, .25f);
    host.CheckEnd(VN_ACTION_OUTCOME_SUCCEEDED);
}

TEST(MusicTransitionHost, ASharedPauseLeavesPlainSoundsAndFiringStopOnMixTime) {
    Host host;
    auto& f = host.pack;
    ScoreBuilder score(f);
    const auto a = score.Group({score.Sound(2, .125f, 0)}, {}, {});
    const auto b = score.Group({score.Sound(1, 0, .25f)}, {}, {});
    const auto sound = score.Sound(.2, 0, .0625f);
    f.steps = {f.Play(a), f.Play(b, 1000000000ull), f.Play(sound, 400000000ull), f.Play(b, 2000000000ull)};
    harkentest::EngineSession session(HostConfig());
    ASSERT_EQ(VN_OK, session.InitResult());
    ASSERT_NO_FATAL_FAILURE(host.ActivateAndPlay());
    ASSERT_NO_FATAL_FAILURE(host.Render(18));
    VnMusicActionStatusV1 status{};
    ASSERT_EQ(VN_OK, Control(host, VN_MUSIC_ACTION_PAUSE, status));
    ASSERT_NO_FATAL_FAILURE(host.RenderTo(frame(.51)));
    Sample(host, frame(.5), 0, .0625f);
    ASSERT_EQ(VN_OK, Vn_StopActionFiring(host.firing, 0));
    for (unsigned i = 0; i < f.steps.size(); ++i) {
        VnActionStepResult step{sizeof(step)};
        ASSERT_EQ(VN_OK, Vn_QueryActionStep(host.firing, i, &step));
        EXPECT_EQ(VN_ACTION_STEP_CANCELLED, step.state);
    }
    ASSERT_NO_FATAL_FAILURE(host.RenderTo(frame(2.1)));
    Sample(host, frame(1.09), 0, 0);
    Sample(host, frame(2.09), 0, 0);
    host.CheckEnd(VN_ACTION_OUTCOME_CANCELLED);
}

TEST(MusicTransitionHost, AnAbsoluteStopKeepsItsMixFrameAcrossPauseAndSeek) {
    Host host;
    auto& f = host.pack;
    ScoreBuilder score(f);
    const auto a = score.Part(.125f, 0, 3);
    const auto b = score.Part(0, .25f, 3);
    auto stop = f.Play(a, 800000000ull);
    stop.opcode = ActionOpcodeV1::Stop;
    f.steps = {f.Play(a), f.Play(b, 1000000000ull), stop};
    harkentest::EngineSession session(HostConfig());
    ASSERT_EQ(VN_OK, session.InitResult());
    ASSERT_NO_FATAL_FAILURE(host.ActivateAndPlay());
    ASSERT_NO_FATAL_FAILURE(host.Render(18));
    VnMusicActionStatusV1 status{};
    ASSERT_EQ(VN_OK, Control(host, VN_MUSIC_ACTION_PAUSE, status));
    const auto pause = status.effectiveMixFrame;
    ASSERT_NO_FATAL_FAILURE(host.Render(12));
    ASSERT_EQ(VN_OK, Control(host, VN_MUSIC_ACTION_SEEK, status, rate));
    ASSERT_NO_FATAL_FAILURE(host.RenderTo(frame(1.1)));
    VnActionStepResult stopped{sizeof(stopped)};
    ASSERT_EQ(VN_OK, Vn_QueryActionStep(host.firing, 2, &stopped));
    EXPECT_EQ(VN_ACTION_STEP_SUCCEEDED, stopped.state) << stopped.result;
    ASSERT_EQ(VN_OK, Control(host, VN_MUSIC_ACTION_RESUME, status));
    ASSERT_EQ(1u, status.rootCount);
    const auto start = host.Onset() + rate + (status.effectiveMixFrame - pause);
    ASSERT_NO_FATAL_FAILURE(host.RenderTo(start + block));
    Sample(host, start - 1, 0, 0);
    Sample(host, start, 0, .25f);
    host.Stop();
}

TEST(MusicTransitionHost, DelayedWritesAreObservedInBothActionOrdersAndAfterSeek) {
    for (int scenario = 0; scenario < 4; ++scenario) {
        SCOPED_TRACE(scenario);
        Host host;
        auto& f = host.pack;
        f.MakeTwoSounds(f.Stereo(rate, .125f, 0), f.Stereo(rate, 0, .25f));
        f.music.containers.front().rules = {0, 1};
        f.music.rules.push_back({.stableRuleOrdinal = 1, .exitAt = m::ExitAt::Immediate});
        const auto play = f.Play(f.music.nodes.front().self);
        const auto set = f.Set(f.variableId, 1.f, 200000000);
        f.steps = {play, set};
        if (scenario & 1) std::swap(f.steps.front(), f.steps.back());
        harkentest::EngineSession session(HostConfig());
        ASSERT_EQ(VN_OK, session.InitResult());
        ASSERT_NO_FATAL_FAILURE(host.ActivateAndPlay());
        ASSERT_NO_FATAL_FAILURE(host.Render(16));
        ASSERT_GT(host.pcm.back(), .1f);
        if (scenario >= 2) {
            VnMusicActionStatusV1 status{};
            ASSERT_EQ(VN_OK, Control(host, VN_MUSIC_ACTION_SEEK, status, 2400));
        }
        ASSERT_NO_FATAL_FAILURE(host.Render(44));
        const auto it = std::find_if(host.right.begin(), host.right.end(), [](float s) { return s != 0; });
        EXPECT_NE(it, host.right.end());
        const auto at = static_cast<std::size_t>(it - host.right.begin());
        EXPECT_GE(at, host.Onset() + frame(.2));
        EXPECT_LT(at, host.Onset() + frame(.24));
        Sample(host, host.Onset() + frame(.15), .125f, 0);
        Sample(host, host.Onset() + frame(.25), 0, .25f);
        host.Stop();
    }
}

TEST(MusicTransitionHost, ANewListenerFindsWritesAcceptedBeforeItsSubtreeWasSelected) {
    Host host;
    ScoreBuilder s(host.pack);
    auto& f = host.pack;
    const m::Rule immediate{.exitAt = m::ExitAt::Immediate};
    const auto low = s.Sound(1, 0, .125f);
    const auto high = s.Sound(1, 0, .25f);
    const auto intro = s.Sound(1, .125f, 0);
    const auto inner = s.Group({low, high}, s.inner, {immediate});
    const auto root = s.Group({intro, inner}, f.variableId, {immediate});
    f.steps = {f.Play(root), f.Set(s.inner, 1.f, 400000000)};
    harkentest::EngineSession session(HostConfig());
    ASSERT_EQ(VN_OK, session.InitResult());
    ASSERT_NO_FATAL_FAILURE(host.ActivateAndPlay());
    ASSERT_NO_FATAL_FAILURE(host.Render(16));
    ASSERT_EQ(VN_OK, Vn_SetValue(f.variableId, 1));
    ASSERT_NO_FATAL_FAILURE(host.Render(100));
    Sample(host, host.Onset() + frame(.25), 0, .125f);
    Sample(host, host.Onset() + frame(.45), 0, .25f);
    host.Stop();
}

#if HARKEN_ENGINE_DEV
TEST(MusicResponse, ImmediateCutTracksThePublicationFrontierForEveryHostPhase) {
    for (unsigned roots : {1u, 4u}) for (unsigned stride : {1u, 2u, 3u, 4u}) {
        for (unsigned offset = 0; offset < stride; ++offset) {
            SCOPED_TRACE(roots * 100 + stride * 10 + offset);
            Host host;
            auto& f = host.pack;
            f.MakeTwoSounds(f.Stereo(2 * rate, .0625f, 0), f.Stereo(2 * rate, 0, .0625f));
            f.music.containers.front().rules = {0, 1};
            f.music.rules.push_back({.stableRuleOrdinal = 1, .exitAt = m::ExitAt::Immediate});
            f.steps.assign(roots, f.Play(f.music.nodes.front().self));
            harkentest::EngineSession session(HostConfig());
            ASSERT_EQ(VN_OK, session.InitResult());
            ASSERT_NO_FATAL_FAILURE(host.ActivateAndPlay());
            const auto* engine = harken::detail::ActiveEngine();
            ASSERT_NE(nullptr, engine);
            const auto lead = engine->timelinePool.PublishLeadQuanta();
            const auto pump = [&](unsigned blocks) {
                for (unsigned i = 0; i < blocks; ++i) {
                    ASSERT_EQ(VN_OK, Vn_RenderHostOutput(host.output.data(), block, 2));
                    for (unsigned j = 0; j < block; ++j) {
                        host.pcm.push_back(host.output[2 * j]);
                        host.right.push_back(host.output[2 * j + 1]);
                    }
                    if (host.pcm.size() % (stride * block) == 0) {
                        ASSERT_EQ(VN_OK, Vn_Update());
                    }
                }
            };
            ASSERT_NO_FATAL_FAILURE(pump(12 * stride + offset));
            const auto received = host.pcm.size();
            const auto cutoff = engine->timelinePool.PublishCutoffFrame();
            ASSERT_NEAR(roots * .0625f, host.pcm.back(), .00001f);
            ASSERT_EQ(VN_OK, Vn_SetValue(f.variableId, 1));
            ASSERT_NO_FATAL_FAILURE(pump(lead + 5 * stride + 8));
            const auto first = std::find_if(host.right.begin() + received, host.right.end(), [](float v) { return v > .00001f; });
            const auto cut = static_cast<std::uint64_t>(first - host.right.begin());
            std::uint64_t cursor = 0;
            unsigned synced = 0;
            for (;;) {
                VnMusicTransitionV1 row{};
                row.structSize = sizeof(row);
                ASSERT_EQ(VN_OK, Vn_MonitorReadMusicTransition(cursor, &row));
                if (!row.sequence) break;
                cursor = row.sequence;
                if (row.firing != host.firing || row.targetId != f.secondSoundId) continue;
                ASSERT_NE(VN_MUSIC_TRANSITION_FAILED, row.stage);
                if (row.stage != VN_MUSIC_TRANSITION_SYNCED) continue;
                EXPECT_EQ(received, row.receivedFrame);
                EXPECT_EQ(cutoff, row.dueFrame);
                EXPECT_LE(row.decisionFrame - received, stride * block);
                EXPECT_EQ(std::max(row.dueFrame, row.immutableThroughExclusive), cut);
                EXPECT_LE(cut - received, (lead + stride) * block);
                EXPECT_EQ(cut, row.actualStartFrame);
                EXPECT_EQ(cut, row.actualSyncFrame);
                ++synced;
            }
            ASSERT_EQ(roots, synced);
            ASSERT_LT(cut, host.pcm.size());
            Sample(host, cut - 1, roots * .0625f, 0);
            Sample(host, cut, 0, roots * .0625f);
            host.Stop();
        }
    }
}
#endif

TEST(MusicTransitionHost, SelectedNestedClipsCannotOverrunTheAdmissionWindow) {
    for (const bool delayed : {false, true}) {
        SCOPED_TRACE(delayed);
        Host host;
        auto& f = host.pack;
        f.MakeNestedClips(25);
        if (delayed) f.steps = {f.Play(f.music.nodes.front().self, 1000000000)};
        ASSERT_TRUE(f.Build());
        auto config = HostConfig();
        config.maxVoices = 4;
        harkentest::EngineSession session(config);
        ASSERT_EQ(VN_OK, session.InitResult());
        VnCanonicalPackSetActivationReportV1 report{};
        ASSERT_EQ(VN_OK, Activate(f, report));
        VnPostActionDesc post{};
        post.structSize = sizeof(post);
        post.actionId = f.actionId;
        const auto rc = Vn_PostAction(&post, &host.firing);
        if (delayed) {
            ASSERT_EQ(VN_OK, rc);
            ASSERT_NO_FATAL_FAILURE(host.Render(235));
            VnActionStepResult result{sizeof(result)};
            ASSERT_EQ(VN_OK, Vn_QueryActionStep(host.firing, 0, &result));
            EXPECT_EQ(VN_PACK_RESIDENT_CAPACITY, result.result);
            EXPECT_EQ(VN_ACTION_STEP_FAILED, result.state);
            EXPECT_EQ(0u, host.Audible());
            host.CheckEnd(VN_ACTION_OUTCOME_FAILED);
        } else {
            EXPECT_EQ(VN_PACK_RESIDENT_CAPACITY, rc);
            EXPECT_EQ(0u, host.firing);
        }
    }
}

TEST(MusicTransitionHost, UnselectedWideBranchDoesNotBlockANarrowChoice) {
    for (const bool delayed : {false, true}) {
        SCOPED_TRACE(delayed);
        Host host;
        auto& f = host.pack;
        ScoreBuilder score(f);
        score.serial = 31000;
        f.MakeNestedClips(25);
        const auto wide = f.music.nodes.front().self;
        const auto low = score.Sound(2, .125f, 0);
        const auto root = score.Group({low, wide}, f.variableId, {});
        f.rootId = root.stableId;
        if (delayed) f.steps = {f.Play(root, 1000000000)};
        auto config = HostConfig();
        config.maxVoices = 4;
        harkentest::EngineSession session(config);
        ASSERT_EQ(VN_OK, session.InitResult());
        ASSERT_NO_FATAL_FAILURE(host.ActivateAndPlay());
        ASSERT_NO_FATAL_FAILURE(host.Render(226));
        EXPECT_FLOAT_EQ(.125f, host.pcm.back());
        ASSERT_EQ(VN_OK, Vn_SetValue(f.variableId, 1));
        ASSERT_NO_FATAL_FAILURE(host.Render(12));
        EXPECT_FLOAT_EQ(.125f, host.pcm.back());
#if HARKEN_ENGINE_DEV
        std::uint64_t cursor = 0;
        unsigned refusals = 0;
        for (;;) {
            VnMusicTransitionV1 change{};
            change.structSize = sizeof(change);
            ASSERT_EQ(VN_OK, Vn_MonitorReadMusicTransition(cursor, &change));
            if (!change.sequence) break;
            ASSERT_GT(change.sequence, cursor);
            cursor = change.sequence;
            if (change.firing != host.firing || change.ownerId != root.stableId ||
                change.stage != VN_MUSIC_TRANSITION_FAILED) continue;
            EXPECT_EQ(VN_PACK_RESIDENT_CAPACITY, change.result);
            EXPECT_EQ(wide.stableId, change.targetId);
            ++refusals;
        }
        EXPECT_EQ(1u, refusals);
#endif
        host.Stop();
    }
}

TEST(MusicTransitionHost, AVoiceLimitRejectsOnlyTheLiveTargetAndPreservesThePlayingSource) {
    for (const bool elapsed : {false, true})
    for (const bool beat : {false, true}) for (const bool pair : {false, true}) for (unsigned limit : {1u, 2u, 3u}) {
        SCOPED_TRACE(beat);
        SCOPED_TRACE(pair);
        SCOPED_TRACE(limit);
        Host host;
        auto& f = host.pack;
        ScoreBuilder score(f);
        const auto a = score.Part(.125f, 0, 2);
        auto b = score.Sound(2, 0, .25f);
        if (pair) {
            auto& m = f.music;
            const auto stem = [&](Ref sound) {
                const auto index = static_cast<m::U32>(m.tracks.size());
                m.tracks.push_back({m::absent, {index, 1}});
                m.clips.push_back({ObjectId(15810 + index), 3, 5 + index, 0, 0, 0, 0, 3840});
                return score.Add(Kind::Track, index, {sound});
            };
            const auto first = stem(score.Sound(2, .0625f, 0));
            const auto second = stem(b);
            m.segments.push_back({{0, 3840, 3840}, {}});
            b = score.Add(Kind::Segment, 1, {first, second});
        }
        const auto cut = beat ? m::ExitAt::NextBeat : m::ExitAt::Immediate;
        f.rootId = score.Group({a, b}, f.variableId, {{.exitAt = cut}}).stableId;
        auto config = HostConfig();
        config.maxVoices = limit;
        SCOPED_TRACE(elapsed);
        if (elapsed) {
            config.maxParkedVoices = 2;
            config.audibilityParkEnabled = config.elapsedVoiceParkEnabled = 1;
            config.streamReturnWindowFrames = 8192;
        }
        harkentest::EngineSession session(config);
        ASSERT_EQ(VN_OK, session.InitResult());
        ASSERT_NO_FATAL_FAILURE(host.ActivateAndPlay());
        ASSERT_NO_FATAL_FAILURE(host.Render(24));
        const auto start = host.pcm.size();
        ASSERT_FLOAT_EQ(.125f, host.pcm.back());
        ASSERT_EQ(VN_OK, Vn_SetValue(f.variableId, 1));
        ASSERT_NO_FATAL_FAILURE(host.Render(114));
        const bool canPlay = limit >= (pair ? 3u : 2u);
        if (canPlay) {
            EXPECT_FLOAT_EQ(pair ? .0625f : 0, host.pcm.back());
            EXPECT_FLOAT_EQ(.25f, host.right.back());
        } else {
            EXPECT_TRUE(std::all_of(host.pcm.begin() + start, host.pcm.end(), [](float value) { return value == .125f; }));
            EXPECT_TRUE(std::all_of(host.right.begin(), host.right.end(), [](float value) { return value == 0; }));
        }
#if HARKEN_ENGINE_DEV
        unsigned failures = 0;
        std::uint64_t cursor = 0;
        for (;;) {
            VnMusicTransitionV1 e{sizeof(e)};
            ASSERT_EQ(VN_OK, Vn_MonitorReadMusicTransition(cursor, &e));
            if (!e.sequence) break;
            ASSERT_GT(e.sequence, cursor);
            cursor = e.sequence;
            if (e.firing != host.firing || e.stage != VN_MUSIC_TRANSITION_FAILED) continue;
            EXPECT_EQ(VN_NO_VOICE, e.result);
            ++failures;
        }
        EXPECT_EQ(canPlay ? 0u : 1u, failures);
#endif
        host.Stop();
    }
}

TEST(MusicTransitionHost, DeferredTrackReservesBothShortClipsWithinOneWindow) {
    for (const auto delay : {0ull, 1000000000ull}) {
        SCOPED_TRACE(delay);
        Host host;
        auto& f = host.pack;
        ScoreBuilder score(f);
        const auto a = score.Sound(.25, .125f, 0);
        const auto b = score.Sound(.25, 0, .25f);
        f.music.trackBounds.push_back({0, 10000000, 10000000});
        f.music.tracks.push_back({0, {0, 2}});
        f.music.clips.push_back({ObjectId(36001), 1, 11, 0, 0, 0, 0, 5000000});
        f.music.clips.push_back({ObjectId(36002), 1, 12, 1, 1, 1, 5000000, 5000000});
        const auto track = score.Add(Kind::Track, 0, {a, b});
        f.steps = {f.Play(track, delay)};
        auto config = HostConfig();
        config.maxVoices = 4;
        harkentest::EngineSession session(config);
        ASSERT_EQ(VN_OK, session.InitResult());
        ASSERT_NO_FATAL_FAILURE(host.ActivateAndPlay());
        ASSERT_NO_FATAL_FAILURE(host.Render(225));
        VnActionStepResult r{sizeof(r)};
        EXPECT_EQ(VN_OK, Vn_QueryActionStep(host.firing, 0, &r));
        EXPECT_EQ(VN_OK, r.result);
        EXPECT_EQ(VN_ACTION_STEP_SUCCEEDED, r.state);
        const auto start = host.Onset();
        ASSERT_LT(start, host.pcm.size());
        Sample(host, start, .125f, 0);
        Sample(host, start + 239, .125f, 0);
        Sample(host, start + 240, 0, .25f);
        Sample(host, start + 479, 0, .25f);
        Sample(host, start + 480, 0, 0);
        host.CheckEnd(VN_ACTION_OUTCOME_SUCCEEDED);
    }
}


TEST(MusicTransitionHost, DeferredQueuePreparesEveryShortRowInItsInitialWindow) {
    enum Scenario { RepeatRow, LoopQueue, Sequence, Random, OverrideNested };
    for (const auto scenario : {RepeatRow, LoopQueue, Sequence, Random, OverrideNested}) {
        SCOPED_TRACE(scenario);
        Host host;
        auto& f = host.pack;
        ScoreBuilder score(f);
        auto a = score.Sound(.005, .125f, 0);
        auto group = scenario == Sequence || scenario == Random
            ? score.Group({a, score.Sound(.005, .125f, 0), score.Sound(.005, .125f, 0)}, {}, {})
            : score.Group({a}, {}, {});
        if (scenario == RepeatRow) f.music.rows.front().repeat = {3, 0};
        if (scenario == LoopQueue) f.music.containers.front().queueLoop = {3, 0};
        if (scenario == Random) f.music.containers.front().order = m::Order::Random;
        if (scenario == OverrideNested) {
            group = score.Group({group}, {}, {});
            auto& edge = f.occurrences.back();
            edge.payload.presentMask |= UINT64_C(1) << (HK_PACK_PROPERTY_LOOP_COUNT - 1);
            edge.payload.values[HK_PACK_PROPERTY_LOOP_COUNT - 1].bits = 3;
            edge.occurrenceSemanticFingerprint = ComputePlayableOccurrenceFingerprintV1(edge);
        }
        f.steps = {f.Play(group, 1000000000ull)};
        auto config = HostConfig();
        config.maxVoices = 4;
        harkentest::EngineSession session(config);
        ASSERT_EQ(VN_OK, session.InitResult());
        ASSERT_NO_FATAL_FAILURE(host.ActivateAndPlay());
        ASSERT_NO_FATAL_FAILURE(host.Render(225));
        VnActionStepResult r{sizeof(r)};
        EXPECT_EQ(VN_OK, Vn_QueryActionStep(host.firing, 0, &r));
        EXPECT_EQ(VN_OK, r.result);
        EXPECT_EQ(VN_ACTION_STEP_SUCCEEDED, r.state);
        const auto start = host.Onset();
        ASSERT_LT(start + 720, host.pcm.size());
        EXPECT_EQ(720u, host.Audible());
        Sample(host, start + 719, .125f, 0);
        Sample(host, start + 720, 0, 0);
        host.CheckEnd(VN_ACTION_OUTCOME_SUCCEEDED);
    }
}

TEST(MusicTransitionHost, RepeatedFractionalQuarterKeepsTheOriginalSampleClock) {
    Host host;
    auto& f = host.pack;
    ScoreBuilder score(f);
    const auto a = score.Part(.125f, 0, 1);
    f.samples[0] = .25f;
    auto& segment = f.music.segments.front();
    segment.clock.microsPerQuarter = 500003;
    segment.ticks = {0, 960, 960};
    f.music.clips.front().duration = 960;
    f.rootId = score.Loop(a).stableId;
    auto config = HostConfig();
    config.maxVoices = 4;
    harkentest::EngineSession session(config);
    ASSERT_EQ(VN_OK, session.InitResult());
    ASSERT_NO_FATAL_FAILURE(host.ActivateAndPlay());
    constexpr std::uint64_t quarters = 1200;
    constexpr auto length = rate * UINT64_C(500003);
    std::uint64_t rendered = 0, next = 0, onset = 0, heard = 0;
    for (; rendered < rate * UINT64_C(602) && heard <= quarters; rendered += block) {
        ASSERT_EQ(VN_OK, Vn_RenderHostOutput(host.output.data(), block, 2));
        ASSERT_EQ(VN_OK, Vn_Update());
        for (unsigned j = 0; j < block; ++j) {
            const auto sample = host.output[2 * j];
            if (!heard && sample == 0) continue;
            const auto time = rendered + j;
            if (!heard) onset = next = time;
            const float expected = time == next ? .25f : .125f;
            if (sample != expected || host.output[2 * j + 1] != 0) {
                FAIL() << "PCM mismatch at " << time << " next " << next << " heard " << heard
                       << " sample " << sample << " expected " << expected;
            }
            if (time == next) next = onset + (++heard * length) / 1000000;
        }
    }
    ASSERT_EQ(quarters + 1, heard);
#if HARKEN_ENGINE_DEV
    VnMusicTransitionV1 oldest{}, repeated{}, following{};
    oldest.structSize = repeated.structSize = following.structSize = sizeof(oldest);
    ASSERT_EQ(VN_OK, Vn_MonitorReadMusicTransition(0, &oldest));
    ASSERT_GT(oldest.droppedBefore, 0u);
    EXPECT_EQ(oldest.droppedBefore + 1, oldest.sequence);
    ASSERT_EQ(VN_OK, Vn_MonitorReadMusicTransition(0, &repeated));
    EXPECT_EQ(oldest.sequence, repeated.sequence);
    EXPECT_EQ(oldest.droppedBefore, repeated.droppedBefore);
    ASSERT_EQ(VN_OK, Vn_MonitorReadMusicTransition(oldest.sequence, &following));
    EXPECT_EQ(oldest.sequence + 1, following.sequence);
    EXPECT_EQ(0u, following.droppedBefore);
#endif
    host.Stop();
}

TEST(MusicTransitionHost, FiniteBlendReportsPendingExitThenOnePreparedSeam) {
    for (const bool withdraw : {false, true}) {
        SCOPED_TRACE(withdraw);
        Host host;
        auto& f = host.pack;
        ScoreBuilder score(f);
        const auto body = score.Group({score.Sound(1, .25f, 0)}, {}, {});
        f.music.rows.back().repeat.total = 12;
        const auto blend = score.Group({body}, score.inner, {});
        f.music.containers.back().mode = m::Mode::Blend;
        f.music.containers.back().response = m::Response::Fixed;
        f.music.matchCells.clear();
        f.music.blendCells.emplace_back();
        const auto target = score.Part(0, .25f, 4, true);
        const auto root = score.Group({blend, target}, f.variableId, {});
        f.steps = {f.Play(root)};
        harkentest::EngineSession session(HostConfig());
        ASSERT_EQ(VN_OK, session.InitResult());
        ASSERT_NO_FATAL_FAILURE(host.ActivateAndPlay());
        ASSERT_NO_FATAL_FAILURE(WriteAt(host, rate / 4, f.variableId, 1));
        const auto exit = host.Onset() + 12 * rate;
        if (withdraw) {
            ASSERT_NO_FATAL_FAILURE(WriteAt(host, rate / 2, f.variableId, 0));
        }
        ASSERT_NO_FATAL_FAILURE(host.RenderTo(exit + rate / 4));
        Sample(host, exit - rate / 2 - 1, .25f, 0);
        Sample(host, exit - rate / 2, .25f, withdraw ? 0 : .125f);
        Sample(host, exit, 0, withdraw ? 0 : .25f);
#if HARKEN_ENGINE_DEV
        std::uint64_t cursor = 0;
        unsigned waiting = 0, prepared = 0, synced = 0, cancelled = 0;
        for (;;) {
            VnMusicTransitionV1 row{};
            row.structSize = sizeof(row);
            ASSERT_EQ(VN_OK, Vn_MonitorReadMusicTransition(cursor, &row));
            if (!row.sequence) break;
            ASSERT_GT(row.sequence, cursor);
            cursor = row.sequence;
            if (row.ownerId != root.stableId || row.targetOrdinal != 1) continue;
            if (row.stage == VN_MUSIC_TRANSITION_WAITING) {
                ++waiting;
                EXPECT_EQ(VN_MUSIC_REASON_NONE, row.timingReason);
                EXPECT_EQ(UINT64_MAX, row.syncFrame);
            } else if (row.stage == VN_MUSIC_TRANSITION_PREPARED) {
                ++prepared;
                EXPECT_EQ(exit, row.syncFrame);
            } else if (row.stage == VN_MUSIC_TRANSITION_SYNCED) {
                ++synced;
                EXPECT_EQ(exit, row.actualSyncFrame);
            } else if (row.stage == VN_MUSIC_TRANSITION_CANCELLED) ++cancelled;
        }
        EXPECT_EQ(1u, waiting);
        EXPECT_EQ(withdraw ? 0u : 1u, prepared);
        EXPECT_EQ(withdraw ? 0u : 1u, synced);
        EXPECT_EQ(withdraw ? 1u : 0u, cancelled);
#endif
        host.Stop();
    }
}

TEST(MusicTransitionHost, ActionQuantizationFollowsCurrentSegmentEntryAndTransport) {
    using Timing = ActionQuantizeTimingV1;
    enum Case { Beat, Pickup, Resumed, Seek, Marker, Frozen, Freezing, Restarting, ArmedSeek, ArmedGrid };
    for (const auto mode : {Beat, Pickup, Resumed, Seek, Marker, Frozen, Freezing, Restarting, ArmedSeek, ArmedGrid}) {
        SCOPED_TRACE(mode);
        Host host;
        auto& f = host.pack;
        ScoreBuilder score(f);
        const auto segment = score.Part(.25f, 0, 4, mode == Pickup);
        const auto hit = score.Sound(.125, 0, .25f);
        f.rootId = segment.stableId;
        const bool armed = mode == ArmedSeek || mode == ArmedGrid;
        if (armed) {
            const auto lead = score.Part(.125f, 0, 4);
            f.steps = {f.Play(lead), f.Play(segment, 1'000'000'000), f.Play(hit)};
        } else {
            f.steps = {f.Play(segment), f.Play(hit)};
        }
        ASSERT_TRUE(f.RefreshReferences());
        auto step = f.steps.back();
        f.steps.pop_back();
        step.quantizeTiming = mode == Pickup ? Timing::NextBar : mode == Marker ? Timing::NextMarker : Timing::NextBeat;
        step.quantizeReference = f.steps.back().target;
        step.ifSilent = ActionIfSilentV1::Drop;
        ActionProgramViewV1 action{};
        action.actionStableId = ObjectId(harkentest::packfoundation::kActionBase + 1);
        action.steps = &step;
        action.stepCount = action.expandedStepOccurrenceCount = action.expandedFiringCount = 1;
        action.directFeatureMask = action.transitiveFeatureMask = 2 | 8;
        action.programSemanticFingerprint = ComputeActionProgramFingerprintV1(action);
        harkentest::EngineSession session(HostConfig());
        ASSERT_EQ(VN_OK, session.InitResult());
        ASSERT_TRUE(f.Build(false, &action));
        VnCanonicalPackSetActivationReportV1 report{};
        ASSERT_EQ(VN_OK, Activate(f, report));
        VnPostActionDesc post{};
        post.structSize = sizeof(post);
        post.actionId = f.actionId;
        ASSERT_EQ(VN_OK, Vn_PostAction(&post, &host.firing));
        ASSERT_NO_FATAL_FAILURE(host.Render(20));
        auto origin = host.Onset();
        ASSERT_LT(origin, host.pcm.size());
        if (mode == Pickup) {
            origin += rate / 2;
            ASSERT_NO_FATAL_FAILURE(host.RenderTo(origin + 4096));
        }
        VnMusicActionStatusV1 status{};
        if (armed) {
            ASSERT_EQ(VN_OK, Control(host, VN_MUSIC_ACTION_PAUSE, status));
            const auto freeze = status.effectiveMixFrame;
            ASSERT_NO_FATAL_FAILURE(host.RenderTo(frame(1.2)));
            ASSERT_EQ(VN_OK, Control(host, VN_MUSIC_ACTION_QUERY, status));
            ASSERT_EQ(2u, status.rootCount);
            const auto position = mode == ArmedGrid ? rate / 2 : rate / 4;
            ASSERT_EQ(VN_OK, Control(host, VN_MUSIC_ACTION_SEEK, status, position));
            ASSERT_NO_FATAL_FAILURE(host.RenderTo(status.effectiveMixFrame + block));
            ASSERT_EQ(VN_OK, Control(host, VN_MUSIC_ACTION_RESUME, status));
            origin += rate + status.effectiveMixFrame - freeze;
        } else if (mode == Resumed || mode == Restarting) {
            ASSERT_EQ(VN_OK, Control(host, VN_MUSIC_ACTION_PAUSE, status));
            const auto freeze = status.effectiveMixFrame;
            ASSERT_NO_FATAL_FAILURE(host.Render(32));
            ASSERT_EQ(VN_OK, Control(host, VN_MUSIC_ACTION_RESUME, status));
            origin += status.effectiveMixFrame - freeze;
            if (mode == Resumed) {
                ASSERT_NO_FATAL_FAILURE(host.Render(12));
            }
        } else if (mode == Seek) {
            ASSERT_EQ(VN_OK, Control(host, VN_MUSIC_ACTION_SEEK, status, rate / 4));
            origin = status.effectiveMixFrame;
            ASSERT_NO_FATAL_FAILURE(host.Render(12));
        }
        if (mode == Frozen || mode == Freezing) {
            ASSERT_EQ(VN_OK, Control(host, VN_MUSIC_ACTION_PAUSE, status));
            if (mode == Frozen) {
                ASSERT_NO_FATAL_FAILURE(host.Render(16));
            }
        }
        auto expected = origin + rate / 2;
        if (mode == Marker) expected = origin + 4 * rate;
        if (mode == Pickup) expected = origin + 2 * rate;
        if (mode == ArmedGrid) expected = origin;
        if (mode == ArmedSeek || mode == Seek) expected = origin + rate / 4;
        post.actionId = action.actionStableId;
        VnActionFiringHandle firing{};
        ASSERT_EQ(VN_OK, Vn_PostAction(&post, &firing));
        ASSERT_NO_FATAL_FAILURE(host.RenderTo(expected + rate / 4));
        const auto audible = std::find_if(host.right.begin(), host.right.end(),
            [](float sample) { return sample > .00001f; });
        if (mode == Frozen || mode == Freezing) {
            EXPECT_EQ(host.right.end(), audible);
            ASSERT_EQ(VN_OK, Control(host, VN_MUSIC_ACTION_RESUME, status));
            ASSERT_NO_FATAL_FAILURE(host.Render(16));
        } else {
            EXPECT_EQ(expected, static_cast<std::size_t>(audible - host.right.begin()));
            EXPECT_NEAR(.25f, host.right[expected], .00001f);
        }
        ASSERT_EQ(VN_OK, Vn_ReleaseActionFiring(firing));
        if (mode == Marker) host.CheckEnd(VN_ACTION_OUTCOME_SUCCEEDED);
        else host.Stop();
    }
}
} // namespace
