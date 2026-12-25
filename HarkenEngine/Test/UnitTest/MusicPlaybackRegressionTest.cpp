#include "Common/MusicScore.h"
#include "Common/MusicStreamSource.h"
#include "TimelineControl.h"
#include "schedule/TimelineWorker.h"

#include <gtest/gtest.h>

namespace {
using namespace harkentest::musichost;

void ColdStart(unsigned blocksPerUpdate, bool write) {
    Host host;
    auto& pack = host.pack;
    pack.MakeTwoSounds(Fixture::Stereo(rate, .125f, 0), Fixture::Stereo(rate, .25f, 0), true);
    ASSERT_TRUE(pack.Build());
    PackBytes init{pack.init}, content{pack.content};
    ASSERT_NO_FATAL_FAILURE(content.Locate(pack.samples));
    harkentest::EngineSession session(HostConfig());
    ASSERT_EQ(VN_OK, session.InitResult());
    for (unsigned update = 0; update < 4; ++update) {
        for (unsigned i = 0; i < blocksPerUpdate; ++i)
            ASSERT_EQ(VN_OK, Vn_RenderHostOutput(host.output.data(), block, 2));
        ASSERT_EQ(VN_OK, Vn_Update());
    }

    // Complete the first open between game updates without allowing the
    // timeline worker to service it early. Only advance the host clock.
    {
        harken::detail::TimelineControlScope gate;
        ASSERT_NO_FATAL_FAILURE(ActivateFromBytes(host, init, content, &content));
        if (write) ASSERT_EQ(VN_OK, Vn_SetValue(pack.variableId, 0.f));
        ASSERT_EQ(VN_OK, Vn_Update());
        content.hold = false;
        auto& engine = *session.Engine();
        auto* worker = harken::detail::TimelineWorkerFor(engine);
        ASSERT_NE(nullptr, worker);
        harken::ActionDeferredRecordToken token{};
        harken::ActionDeferredRecord record{};
        harken::ActionDeferredRecordState state{};
        ASSERT_TRUE(engine.actionDeferredRecords.CaptureAt(0, &token, &record, &state));
        ASSERT_EQ(host.firing, record.firing);
        const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(2);
        while (!worker->OpenCompleted(token) && std::chrono::steady_clock::now() < until)
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        ASSERT_TRUE(worker->OpenCompleted(token));
        for (unsigned i = 0; i < blocksPerUpdate; ++i)
            ASSERT_EQ(VN_OK, Vn_RenderHostOutput(host.output.data(), block, 2));
        ASSERT_EQ(VN_OK, Vn_Update());
    }
    ASSERT_NO_FATAL_FAILURE(host.Render(32));
    ASSERT_LT(host.Onset(), host.pcm.size());
    Sample(host, host.Onset() + block, .125f, 0);
    ASSERT_NO_FATAL_FAILURE(host.Stop());
}

TEST(MusicPlaybackRegression, FirstStreamedPlayAfterSixBlocks) { ColdStart(6, false); }
TEST(MusicPlaybackRegression, FirstStreamedPlayWithVariableWrite) { ColdStart(3, true); }

TEST(MusicPlaybackRegression, EarlyQueueFadeHandsOffToSegmentWithoutPickup) {
    Host host;
    ScoreBuilder score(host.pack);
    const auto first = score.Part(.125f, 0, 2);
    const auto second = score.Part(0, .25f, 2);
    constexpr m::Fade fade{.enabled = 1, .offsetNs = -500000000, .durationNs = 500000000};
    host.pack.rootId = score.Group({first, second}, {}, {{.fadeOut = fade}}).stableId;
    harkentest::EngineSession session(HostConfig());
    ASSERT_EQ(VN_OK, session.InitResult());
    ASSERT_NO_FATAL_FAILURE(host.ActivateAndPlay());
    ASSERT_NO_FATAL_FAILURE(host.Render(700));
    const auto start = host.Onset();
    Sample(host, start + frame(1.5), .125f, 0);
    Sample(host, start + frame(1.75), .0625f, 0);
    Sample(host, start + frame(2), 0, .25f);
    Sample(host, start + frame(3), 0, .25f);
    ASSERT_NO_FATAL_FAILURE(host.Render(100));
    ASSERT_NO_FATAL_FAILURE(host.CheckEnd(VN_ACTION_OUTCOME_SUCCEEDED));
}

TEST(MusicPlaybackRegression, RandomQueueKeepsPlayingAcrossSegmentLoops) {
    Host host;
    ScoreBuilder score(host.pack);
    auto& music = score.music;
    const auto fills = score.Group({score.Sound(.3, .125f, .125f)}, {}, {});
    auto& queue = music.containers.back();
    queue.order = m::Order::Random;
    queue.discipline = harken::RandomDisciplineV1::Rotation;
    queue.queueLoop = {2, 0};
    music.rows.back().repeat = {3, 0};
    constexpr double start = -.75;
    const auto ticks = [](double seconds) { return static_cast<m::I64>(seconds * 1920); };
    const auto clip = static_cast<m::U32>(music.clips.size());
    music.clips.push_back({ObjectId(score.serial++), 7, 9, 0, 0, 0, ticks(start), ticks(1)});
    music.tracks.push_back({m::absent, {clip, 1}});
    const auto track = score.Add(Kind::Track, 0, {fills});
    music.segments.push_back({{ticks(start), ticks(start + 1), ticks(2)}, {}});
    host.pack.rootId = score.Loop(score.Add(Kind::Segment, 0, {track})).stableId;
    harkentest::EngineSession session(HostConfig());
    ASSERT_EQ(VN_OK, session.InitResult());
    ASSERT_NO_FATAL_FAILURE(host.ActivateAndPlay());
    ASSERT_NO_FATAL_FAILURE(host.Render(2000));
    const auto first = host.Onset();
    for (unsigned i = 0; i < 5; ++i)
        Sample(host, first + frame(2 * i + .1), .125f, .125f);
    ASSERT_NO_FATAL_FAILURE(host.Stop());
}

enum class StopVia { Firing, All, Emitter, Step };

void StopWithFade(StopVia via) {
    Host host;
    ScoreBuilder score(host.pack);
    host.pack.rootId = score.Loop(score.Part(.25f, .25f, 4)).stableId;
    harkentest::EngineSession session(HostConfig());
    ASSERT_EQ(VN_OK, session.InitResult());
    ASSERT_TRUE(host.pack.RefreshReferences());
    auto step = Fixture::Play(FindNode(host.pack.music.View(), host.pack.rootId)->self);
    step.opcode = ActionOpcodeV1::Stop;
    step.fade.numerator = 1000000000;
    ActionProgramViewV1 stop{};
    stop.actionStableId = ObjectId(harkentest::packfoundation::kActionBase + 1);
    stop.steps = &step;
    stop.stepCount = stop.expandedStepOccurrenceCount = stop.expandedFiringCount = 1;
    stop.programSemanticFingerprint = ComputeActionProgramFingerprintV1(stop);
    ASSERT_TRUE(host.pack.Build(false, via == StopVia::Step ? &stop : nullptr));
    VnCanonicalPackSetActivationReportV1 report{};
    ASSERT_EQ(VN_OK, Activate(host.pack, report));
    VnPostActionDesc post{sizeof(post)};
    post.actionId = host.pack.actionId;
    if (via == StopVia::Emitter) ASSERT_EQ(VN_OK, Vn_CreateEmitter(&post.emitter));
    ASSERT_EQ(VN_OK, Vn_PostAction(&post, &host.firing));
    ASSERT_NO_FATAL_FAILURE(host.Render(200));
    const auto stopped = host.pcm.size();
    VnActionFiringHandle stopFiring{};
    switch (via) {
    case StopVia::Firing: ASSERT_EQ(VN_OK, Vn_StopActionFiring(host.firing, 1000)); break;
    case StopVia::All: ASSERT_EQ(VN_OK, Vn_StopAll(1000)); break;
    case StopVia::Emitter: ASSERT_EQ(VN_OK, Vn_StopEmitter(post.emitter, 1000)); break;
    case StopVia::Step:
        post.actionId = stop.actionStableId;
        ASSERT_EQ(VN_OK, Vn_PostAction(&post, &stopFiring));
        break;
    }
    ASSERT_NO_FATAL_FAILURE(host.Render(300));
    Sample(host, stopped - 1, .25f, .25f);
    EXPECT_NEAR(.125f, host.pcm[stopped + frame(.5)], .005f);
    EXPECT_GT(host.pcm[stopped + frame(.95)], 0.f);
    EXPECT_EQ(host.pcm.size(), host.Onset(stopped + frame(1.02)));
    const bool cancelled = via == StopVia::Firing || via == StopVia::All;
    ASSERT_NO_FATAL_FAILURE(host.CheckEnd(cancelled ? VN_ACTION_OUTCOME_CANCELLED : VN_ACTION_OUTCOME_SUCCEEDED));
    if (post.emitter) EXPECT_EQ(VN_OK, Vn_DestroyEmitter(post.emitter));
    if (stopFiring) EXPECT_EQ(VN_OK, Vn_ReleaseActionFiring(stopFiring));
}

TEST(MusicPlaybackRegression, StopActionFiringPreservesFade) { StopWithFade(StopVia::Firing); }
TEST(MusicPlaybackRegression, StopAllPreservesFade) { StopWithFade(StopVia::All); }
TEST(MusicPlaybackRegression, StopEmitterPreservesFade) { StopWithFade(StopVia::Emitter); }
TEST(MusicPlaybackRegression, AuthoredStopPreservesFade) { StopWithFade(StopVia::Step); }
} // namespace
