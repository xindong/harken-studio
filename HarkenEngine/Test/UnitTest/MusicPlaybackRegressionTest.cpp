#include "Common/MusicScore.h"
#include "Common/MusicStreamSource.h"
#include "TimelineControl.h"
#include "container/MusicOperation.h"
#include "schedule/TimelineWorker.h"

#include <gtest/gtest.h>

#include <atomic>
#include <chrono>
#include <thread>
#include <tuple>

#if defined(HARKEN_TEST_PACK_RESOURCE_OBSERVATION)
namespace harken::detail {
void SetMusicStartedHookForTest(void (*hook)(void*), void* context) noexcept;
}
#endif

namespace {
using namespace harkentest::musichost;

enum class ColdStartTiming { Normal, BeforeFirstRender, BetweenUpdates };

void ColdStart(unsigned blocksPerUpdate, bool write, ColdStartTiming timing = ColdStartTiming::Normal) {
    Host host;
    auto& pack = host.pack;
    pack.MakeTwoSounds(Fixture::Stereo(rate, .125f, 0), Fixture::Stereo(rate, .25f, 0), true);
    ASSERT_TRUE(pack.Build());
    PackBytes init{pack.init}, content{pack.content};
    ASSERT_NO_FATAL_FAILURE(content.Locate(pack.samples));
    harkentest::EngineSession session(HostConfig());
    ASSERT_EQ(VN_OK, session.InitResult());
    const bool firstRender = timing == ColdStartTiming::BeforeFirstRender;
    for (unsigned update = 0; !firstRender && update < 4; ++update) {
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
        const auto advance = firstRender ? 1u : blocksPerUpdate;
        for (unsigned i = 0; i < advance; ++i)
            ASSERT_EQ(VN_OK, Vn_RenderHostOutput(host.output.data(), block, 2));
        ASSERT_EQ(VN_OK, Vn_Update());
        if (timing != ColdStartTiming::Normal) {
            // Pin this firing's accepted onset before rendering. Neither the
            // timeline worker nor another control update may help it start.
            ASSERT_NE(nullptr, engine.musicSession);
            ASSERT_EQ(1u, engine.musicSession->trees.size());
            const auto& tree = *engine.musicSession->trees.front();
            ASSERT_TRUE(tree.activated);
            ASSERT_EQ(host.firing, tree.plan.origin.identity.firing);
            const auto start = tree.base;
            const auto now = engine.mixer.BlocksRendered() * block;
            ASSERT_GE(start, now);
            ASSERT_LT(start, engine.timelinePool.WindowEndFrame());
            for (auto frame = now; frame <= start; frame += block) {
                ASSERT_EQ(VN_OK, Vn_RenderHostOutput(host.output.data(), block, 2));
                for (unsigned i = 0; i < block && frame + i <= start; ++i)
                    ASSERT_EQ(frame + i == start ? .125f : 0.f, host.output[2 * i]) << "frame " << frame + i;
            }
        }
    }
    ASSERT_NO_FATAL_FAILURE(host.Render(32));
    ASSERT_LT(host.Onset(), host.pcm.size());
    Sample(host, host.Onset() + block, .125f, 0);
    ASSERT_NO_FATAL_FAILURE(host.Stop());
}

TEST(MusicPlaybackRegression, ColdStreamReadyBeforeFirstRender) {
    ColdStart(7, false, ColdStartTiming::BeforeFirstRender);
}
TEST(MusicPlaybackRegression, ColdStreamStartsBetweenSparseUpdates) {
    ColdStart(7, false, ColdStartTiming::BetweenUpdates);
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

TEST(MusicPlaybackRegression, StopBetweenClaimAndReceiptFadesTheSourceAndBlocksTheFutureTarget) {
    using namespace harken::music;
    constexpr VnVoiceHandle playing = 0x100000003ULL, future = 0x200000003ULL;
    MusicLeafReceipt receipt;
    harken::EngineMusicOperation entry, transition;
    entry.bindings = {{playing, MusicVoiceRole::Target, 6, forever, {}, &receipt}};
    transition.bindings = {{playing, MusicVoiceRole::Source}, {future, MusicVoiceRole::Target, 20}};
    entry.desc = {{.sequence = 1, .attempt = 1}, forever, 6, 6, forever, entry.bindings};
    transition.desc = {{.sequence = 2, .attempt = 1}, 10, 20, 20, forever, transition.bindings};
    ASSERT_EQ(VN_OK, entry.audio.Prepare(entry.desc));
    ASSERT_EQ(VN_OK, transition.audio.Prepare(transition.desc));
    MusicAudioQueue queue;
    MusicAudioOperation* ops[]{&entry.audio, &transition.audio};
    ASSERT_EQ(VN_OK, queue.Publish(ops));
    queue.BeginQuantum(0, 16);
    queue.View(playing).Observe(6, 6, false);
    EXPECT_TRUE(entry.audio.Receipt().locked);
    EXPECT_EQ(forever, receipt.firstRendered.load());
    harken_api::StopMusicOperation(entry, 0, 24);
    harken_api::StopMusicOperation(transition, 0, 24);
    EXPECT_TRUE(queue.TargetClaimed(playing));
    EXPECT_FALSE(queue.TargetClaimed(future));
    queue.EndQuantum();

    queue.BeginQuantum(16, 16);
    std::uint64_t first = 16, last = 32;
    bool terminal = false;
    queue.View(playing).Window(first, last, terminal);
    EXPECT_EQ(16u, first);
    EXPECT_EQ(24u, last);
    EXPECT_TRUE(terminal);
    first = 16;
    last = 32;
    queue.View(future).Window(first, last, terminal);
    EXPECT_EQ(first, last);
    queue.EndQuantum();
    EXPECT_EQ(6u, receipt.firstRendered.load());
    EXPECT_EQ(forever, transition.audio.Receipt().targetStarted);
    EXPECT_EQ(VN_OK, queue.Retire(entry.audio));
    EXPECT_EQ(VN_OK, queue.Retire(transition.audio));
}

#if defined(HARKEN_TEST_PACK_RESOURCE_OBSERVATION)
void StopAfterCommandCut(bool firstBlock) {
    Host host;
    ScoreBuilder score(host.pack);
    host.pack.rootId = score.Loop(score.Part(.25f, .25f, 4)).stableId;
    harkentest::EngineSession session(HostConfig());
    ASSERT_EQ(VN_OK, session.InitResult());
    ASSERT_NO_FATAL_FAILURE(host.ActivateAndPlay());
    auto& engine = *session.Engine();
    ASSERT_EQ(1u, engine.musicSession->trees.size());
    const auto& tree = *engine.musicSession->trees.front();
    ASSERT_NO_FATAL_FAILURE(host.Render(static_cast<unsigned>(tree.base / block) + (firstBlock ? 0 : 4)));

    // Hold the actual host callback after the input cut and target claim,
    // but before the first Start event reaches the voice cascade.
    struct Barrier {
        std::atomic<bool> entered{}, resume{}, done{};
        bool timedOut = false;
    } barrier;
    harken::detail::SetMusicStartedHookForTest([](void* context) {
        auto& b = *static_cast<Barrier*>(context);
        b.entered.store(true, std::memory_order_release);
        const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(5);
        while (!b.resume.load(std::memory_order_acquire)) {
            if (std::chrono::steady_clock::now() >= until) {
                b.timedOut = true;
                break;
            }
            std::this_thread::yield();
        }
    }, &barrier);
    VnResult rendered = VN_DEVICE_ERROR;
    std::thread audio([&] {
        rendered = Vn_RenderHostOutput(host.output.data(), block, 2);
        barrier.done.store(true, std::memory_order_release);
    });
    const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(3);
    while (!barrier.entered.load(std::memory_order_acquire) && !barrier.done.load(std::memory_order_acquire) &&
           std::chrono::steady_clock::now() < until) std::this_thread::yield();
    const bool entered = barrier.entered.load(std::memory_order_acquire);
    if (entered) {
        EXPECT_EQ(VN_OK, Vn_StopActionFiring(host.firing, 1));
        EXPECT_EQ(VN_OK, Vn_Update());
    }
    barrier.resume.store(true, std::memory_order_release);
    audio.join();
    harken::detail::SetMusicStartedHookForTest(nullptr, nullptr);
    ASSERT_TRUE(entered);
    ASSERT_FALSE(barrier.timedOut);
    ASSERT_EQ(VN_OK, rendered);
    EXPECT_FLOAT_EQ(.25f, host.output.back());
    const auto next = host.pcm.size();
    ASSERT_NO_FATAL_FAILURE(host.Render(24));
    // Stop was queued after the current cut. All 48 ramp samples must
    // begin at the next callback, even for a newly claimed voice.
    for (unsigned i = 0; i < 48; ++i)
        EXPECT_NEAR(.25f * (47 - i) / 48.f, host.pcm[next + i], .00001f) << i;
    EXPECT_EQ(host.pcm.size(), host.Onset(next + 48));
    ASSERT_NO_FATAL_FAILURE(host.CheckEnd(VN_ACTION_OUTCOME_CANCELLED));
    EXPECT_TRUE(engine.musicSession->trees.empty());
}

TEST(MusicPlaybackRegression, ShortStopAfterTheCommandCutStartsOnTheNextBlock) {
    StopAfterCommandCut(false);
}

TEST(MusicPlaybackRegression, ShortStopAfterTheFirstClaimPreservesTheWholeRamp) {
    StopAfterCommandCut(true);
}
#endif

TEST(MusicPlaybackRegression, StopWithFadeDisarmsTheUnheardFirstEntry) {
    Host host;
    ScoreBuilder score(host.pack);
    host.pack.rootId = score.Loop(score.Part(.25f, .25f, 4)).stableId;
    harkentest::EngineSession session(HostConfig());
    ASSERT_EQ(VN_OK, session.InitResult());
    ASSERT_NO_FATAL_FAILURE(host.ActivateAndPlay());
    ASSERT_EQ(VN_OK, Vn_StopActionFiring(host.firing, 1000));
    ASSERT_NO_FATAL_FAILURE(host.Render(32));
    EXPECT_EQ(0u, host.Audible());
    ASSERT_NO_FATAL_FAILURE(host.CheckEnd(VN_ACTION_OUTCOME_CANCELLED));
    EXPECT_TRUE(session.Engine()->musicSession->trees.empty());
}

TEST(MusicPlaybackRegression, StopWithFadeReleasesAnAlreadyPausedVoice) {
    Host host;
    ScoreBuilder score(host.pack);
    host.pack.rootId = score.Loop(score.Part(.25f, .25f, 4)).stableId;
    harkentest::EngineSession session(HostConfig());
    ASSERT_EQ(VN_OK, session.InitResult());
    ASSERT_NO_FATAL_FAILURE(host.ActivateAndPlay());
    ASSERT_NO_FATAL_FAILURE(host.Render(24));
    ASSERT_LT(host.Onset(), host.pcm.size());
    VnMusicActionControlV1 request{sizeof(request)};
    request.firing = host.firing;
    request.command = VN_MUSIC_ACTION_PAUSE;
    VnMusicActionStatusV1 status{sizeof(status)};
    ASSERT_EQ(VN_OK, Vn_ControlMusicAction(&request, &status));
    ASSERT_NO_FATAL_FAILURE(host.RenderTo(status.effectiveMixFrame + block));
    const auto stopped = host.pcm.size();
    ASSERT_EQ(VN_OK, Vn_StopActionFiring(host.firing, 1000));
    ASSERT_NO_FATAL_FAILURE(host.Render(32));
    EXPECT_EQ(host.pcm.size(), host.Onset(stopped));
    ASSERT_NO_FATAL_FAILURE(host.CheckEnd(VN_ACTION_OUTCOME_CANCELLED));
    EXPECT_TRUE(session.Engine()->musicSession->trees.empty());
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

TEST(MusicPlaybackRegression, SingleOverlapsOnlyTheChosenRowAndAdvancesOnTheNextPlay) {
    Host host;
    ScoreBuilder score(host.pack);
    const auto first = score.Part(.125f, 0, 1, true, 1);
    const auto second = score.Part(.25f, .5f, 1);
    host.pack.rootId = score.Group({first, second}, {}, {}).stableId;
    score.music.containers.back().mode = m::Mode::Single;
    score.music.rows.front().repeat = {2, 0};
    harkentest::EngineSession session(HostConfig());
    ASSERT_EQ(VN_OK, session.InitResult());
    ASSERT_NO_FATAL_FAILURE(host.ActivateAndPlay());
    ASSERT_NO_FATAL_FAILURE(host.RenderTo(frame(4)));
    const auto start = host.Onset();
    Sample(host, start + frame(.25), .0625f, 0);
    Sample(host, start + frame(.75), .125f, 0);
    Sample(host, start + frame(1.25), .1875f, 0);
    Sample(host, start + frame(1.5), .25f, 0);
    Sample(host, start + frame(2.5), .125f, 0);
    Sample(host, start + frame(3.5), 0, 0);
    ASSERT_NO_FATAL_FAILURE(host.CheckEnd(VN_ACTION_OUTCOME_SUCCEEDED));
    const auto next = host.pcm.size();
    VnPostActionDesc post{sizeof(post)};
    post.actionId = host.pack.actionId;
    ASSERT_EQ(VN_OK, Vn_PostAction(&post, &host.firing));
    ASSERT_NO_FATAL_FAILURE(host.RenderTo(next + frame(1.5)));
    Sample(host, host.Onset(next) + frame(.5), .25f, .5f);
    ASSERT_NO_FATAL_FAILURE(host.CheckEnd(VN_ACTION_OUTCOME_SUCCEEDED));
}

TEST(MusicPlaybackRegression, InfiniteRandomSingleHoldsItsFirstDrawUntilStopped) {
    Host host;
    ScoreBuilder score(host.pack);
    host.pack.rootId = score.Group({score.Sound(.1, .125f, 0), score.Sound(.1, .25f, .5f)}, {}, {}).stableId;
    auto& config = score.music.containers.back();
    config.mode = m::Mode::Single;
    config.order = m::Order::Random;
    config.avoidLastN = 1;
    for (auto& row : score.music.rows) row.repeat = {0, 1};
    harkentest::EngineSession session(HostConfig());
    ASSERT_EQ(VN_OK, session.InitResult());
    ASSERT_NO_FATAL_FAILURE(host.ActivateAndPlay());
    ASSERT_NO_FATAL_FAILURE(host.RenderTo(frame(2)));
    const auto start = host.Onset();
    ASSERT_LT(start, host.pcm.size());
    const bool first = host.pcm[start] < .2f;
    for (unsigned n = 0; n < 18; ++n)
        Sample(host, start + frame(.05 + n * .1), first ? .125f : .25f, first ? 0.f : .5f);
    ASSERT_NO_FATAL_FAILURE(host.Stop());
}

TEST(MusicPlaybackRegression, UnlistedStemAndSegmentRemainIndependentlyPlayableInEitherPackOrder) {
    Host host;
    auto& song = host.pack;
    ScoreBuilder score(song);
    song.music.clips.push_back({ObjectId(score.serial++), 7, 9, 0, 0, 0, 0, 1920});
    song.music.tracks.push_back({m::absent, {0, 1}});
    const auto track = score.Add(Kind::Track, 0, {score.Sound(1, .125f, 0)});
    const auto group = score.Group({track}, {}, {});
    song.music.containers.back().mode = m::Mode::Single;
    song.music.segments.push_back({{0, 1920, 1920}, {}});
    const auto segment = score.Add(Kind::Segment, 0, {group});
    song.rootId = segment.stableId;
    ASSERT_TRUE(song.Build());

    std::vector<StructuralAncestorRefV1> ancestors;
    for (const auto& ref : {segment, group}) {
        const auto it = std::find_if(song.properties.begin(), song.properties.end(),
            [&](const auto& property) { return property.stableId == ref.stableId; });
        ASSERT_NE(song.properties.end(), it);
        ancestors.push_back({it->contentPropertyKind, 0, it->stableId, it->programSemanticFingerprint,
                             MakeStructuralAncestorPayloadV1(it->payload)});
    }
    Fixture part;
    part.actionId = ObjectId(9990);
    part.contentId = PackId("action_" + ObjectIdString(part.actionId));
    part.soundId = ObjectId(9991);
    part.rootId = part.trackId = ObjectId(9992);
    const auto sound = part.AddSound(Fixture::Stereo(rate, .25f, .5f));
    const auto stem = part.AddProperty(Kind::Track, part.trackId);
    part.AddOccurrence(stem, sound);
    for (auto& property : part.properties) property.authoredStableOrder += 100;
    part.properties.back().structuralAncestors = ancestors.data();
    part.properties.back().structuralAncestorCount = 2;
    part.music.nodes = {{stem, group.stableId, 0, {0, 1}, 0}};
    part.music.children = {{0, sound}};
    part.music.tracks.push_back({m::absent, {0, 1}});
    part.music.clips.push_back({ObjectId(9993), 1, 2, 0, 0, 0, 0, 1920});
    auto& context = part.music.isolatedContexts.emplace_back();
    context = {segment.stableId, song.music.segments[0].ticks, song.music.segments[0].clock};
    context.timingFingerprint = m::ComputeTimingFingerprint(context);
    part.music.isolatedStems.push_back({0, 0, {0, 2}, context.timingFingerprint});
    part.music.ancestors = {segment.stableId, group.stableId};

    for (const bool reverse : {false, true}) {
        // Canonical activation requires ascending pack IDs. Exchange the
        // actions, so both owner orders use a well-formed descriptor.
        if (reverse) {
            std::swap(song.actionId, part.actionId);
            std::swap(song.contentId, part.contentId);
            ASSERT_TRUE(song.Build());
        }
        ASSERT_TRUE(part.Build());
        harkentest::EngineSession session(HostConfig());
        ASSERT_EQ(VN_OK, session.InitResult());
        VnCanonicalPackSetActivationReportV1 report{};
        ASSERT_EQ(VN_OK, Activate(song, report, nullptr, nullptr, &part));
        for (const bool solo : {false, true}) {
            const auto offset = host.pcm.size();
            VnPostActionDesc post{sizeof(post)};
            post.actionId = solo ? part.actionId : song.actionId;
            ASSERT_EQ(VN_OK, Vn_PostAction(&post, &host.firing));
            ASSERT_NO_FATAL_FAILURE(host.RenderTo(offset + frame(1.5)));
            Sample(host, host.Onset(offset) + frame(.5), solo ? .25f : .125f, solo ? .5f : 0.f);
            ASSERT_NO_FATAL_FAILURE(host.CheckEnd(VN_ACTION_OUTCOME_SUCCEEDED));
        }
    }

    harkentest::EngineSession session(HostConfig());
    ASSERT_EQ(VN_OK, session.InitResult());
    VnCanonicalPackSetActivationReportV1 report{};
    context.clock.microsPerQuarter = 750000;
    context.timingFingerprint = m::ComputeTimingFingerprint(context);
    part.music.isolatedStems.front().effectiveTimingFingerprint = context.timingFingerprint;
    ASSERT_TRUE(part.Build());
    EXPECT_EQ(VN_BAD_PACK, Activate(song, report, nullptr, nullptr, &part));
    context.clock = song.music.segments[0].clock;
    context.timingFingerprint = m::ComputeTimingFingerprint(context);
    part.music.isolatedStems.front().effectiveTimingFingerprint = context.timingFingerprint;
    ++ancestors.back().programSemanticFingerprint;
    ASSERT_TRUE(part.Build());
    EXPECT_EQ(VN_BAD_PACK, Activate(song, report, nullptr, nullptr, &part));
    --ancestors.back().programSemanticFingerprint;
    part.music.isolatedStems.clear();
    part.music.isolatedContexts.clear();
    part.music.ancestors.clear();
    ASSERT_TRUE(part.Build());
    EXPECT_EQ(VN_BAD_PACK, Activate(song, report, nullptr, nullptr, &part));

    song.music.rows.front().repeat = {2, 0};
    ASSERT_TRUE(song.Build());
    EXPECT_EQ(VN_BAD_PACK, Activate(song, report));
}

// While a start is still being prepared, audio can already reach its frame.
// It is taken back then. Whatever shares its block must not get stuck with
// it, and if the cleanup takes a while, nobody else may notice.
enum class Then { Nothing, StopIt, StopTheOther, PlayAgain };
enum class InTheBlock { Nothing, Write, UnfinishedGroup };

class MissedMusicStart : public ::testing::TestWithParam<std::tuple<Then, InTheBlock>> {};

TEST_P(MissedMusicStart, DisturbsNothingElse) {
    const auto [then, neighbor] = GetParam();
    Host host;
    ScoreBuilder score(host.pack);
    const auto music = score.Loop(score.Part(.125f, .25f, 1));
    host.pack.rootId = music.stableId;
    host.pack.steps = {Fixture::Play(music)};
    // The second pass is installed in the last whole block before it starts.
    if (neighbor == InTheBlock::Write) host.pack.steps.push_back(Fixture::Set(score.inner, 1, 993500000));
    harkentest::EngineSession session(HostConfig());
    ASSERT_EQ(VN_OK, session.InitResult());
    auto& engine = *session.Engine();
    ASSERT_NO_FATAL_FAILURE(host.ActivateAndPlay());
    ASSERT_NO_FATAL_FAILURE(host.RenderTo(frame(.4)));
    const auto post = [&] {
        VnPostActionDesc desc{sizeof(desc), 0, host.pack.actionId};
        VnActionFiringHandle firing = 0;
        EXPECT_EQ(VN_OK, Vn_PostAction(&desc, &firing));
        return firing;
    };
    const auto pass = [&](unsigned blocks) {
        for (unsigned i = 0; i < blocks; ++i) {
            ASSERT_NO_FATAL_FAILURE(host.Render(1));
            ASSERT_TRUE(engine.commands.HasInitialSourceRoom()) << "block " << host.pcm.size() / block;
            ASSERT_FALSE(engine.runtimeRecreateRequired) << engine.runtimeFault.function << ":" << engine.runtimeFault.line;
        }
    };
    const auto cleaning = [&] {
        return std::any_of(engine.actionPlayScratch.begin(), engine.actionPlayScratch.end(), [](const auto& attempt) {
            return attempt.storage.phase == EngineFrontierAttemptPhase::CancelPending; });
    };
    const auto other = post();
    ASSERT_NO_FATAL_FAILURE(host.RenderTo(host.Onset() + frame(.95)));
    PreparedScheduleGroupSlice group;
    if (neighbor == InTheBlock::UnfinishedGroup) {
        const auto at = ((host.Onset() + rate) / block - 1) * block;
        ASSERT_EQ(ScheduleGroupReserveStatus::Committed,
                  engine.timelinePool.PrepareScheduleGroupSlice({.executeFrame = at, .decision = {1u << 20, 1}}, engine.timelineArms, &group));
    }
    engine.forceMissedMusicStartForTest = true;
    while (engine.forceMissedMusicStartForTest) {
        ASSERT_LT(host.pcm.size(), host.Onset() + rate);
        ASSERT_NO_FATAL_FAILURE(pass(1));
    }
    EXPECT_EQ(neighbor == InTheBlock::UnfinishedGroup, cleaning());
    VnActionFiringHandle again = 0;
    switch (then) {
    case Then::Nothing: break;
    case Then::StopIt: EXPECT_EQ(VN_OK, Vn_StopActionFiring(host.firing, 0)); break;
    case Then::StopTheOther: EXPECT_EQ(VN_OK, Vn_StopActionFiring(other, 0)); break;
    case Then::PlayAgain: again = post(); break;
    }
    ASSERT_NO_FATAL_FAILURE(pass(1));
    if (group.Valid()) ASSERT_TRUE(engine.timelinePool.CancelPreparedScheduleGroupSlice(&group));
    ASSERT_NO_FATAL_FAILURE(pass(300));
    EXPECT_FALSE(cleaning());
    EXPECT_EQ(then == Then::StopTheOther ? 0 : then == Then::PlayAgain ? .25f : .125f, host.pcm.back());
    for (const auto firing : {host.firing, other, again}) if (firing) {
        const auto result = Vn_StopActionFiring(firing, 0);
        EXPECT_TRUE(result == VN_OK || result == VN_STALE_HANDLE) << result;
    }
    ASSERT_NO_FATAL_FAILURE(pass(40));
    EXPECT_EQ(0u, engine.playableInstances.LiveCount());
    EXPECT_EQ(0u, engine.voices.ActiveCount());
}

std::string MissedName(const ::testing::TestParamInfo<MissedMusicStart::ParamType>& info) {
    constexpr const char* thens[] = {"Nothing", "StopIt", "StopTheOther", "PlayAgain"};
    constexpr const char* neighbors[] = {"Alone", "WithAWrite", "WithAGroup"};
    return std::string(thens[static_cast<int>(std::get<0>(info.param))]) + "_" + neighbors[static_cast<int>(std::get<1>(info.param))];
}
INSTANTIATE_TEST_SUITE_P(Music, MissedMusicStart, ::testing::Combine(
    ::testing::Values(Then::Nothing, Then::StopIt, Then::StopTheOther, Then::PlayAgain),
    ::testing::Values(InTheBlock::Nothing, InTheBlock::Write, InTheBlock::UnfinishedGroup)), MissedName);
} // namespace
