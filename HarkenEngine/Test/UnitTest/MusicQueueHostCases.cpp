#include "MusicReceiptProbe.h"
#include "Common/MusicHost.h"
#include "Common/MusicScore.h"
#include "Common/MusicStreamSource.h"
#include "Common/SignalTestSupport.h"
#include "Common/VariableOutcomeCapture.h"
#include "Engine.h"
#include "PlayableRuntime.h"
#include "TimelineControl.h"
#include "container/MusicPlanService.h"
#include "container/MusicRuntime.h"
#include "schedule/TimelineWorker.h"
#include <tuple>
#if HARKEN_ENGINE_DEV
#include <harken/HarkenDevelopment.h>
#endif

namespace {
using namespace harkentest::musichost;
using harkentest::ObjectId;

constexpr std::uint64_t Frames(double seconds) {
    return static_cast<std::uint64_t>(seconds * rate + .5);
}

struct QueueScore {
    Fixture& pack;
    unsigned next = 12000;
    using Ref = PlayableRefV1;
    using Kind = PlayableKindV1;

    Ref Tone(double seconds, float left, float right) {
        const auto id = pack.samples.empty() ? pack.soundId : ObjectId(next++);
        return pack.AddSound(id, Fixture::Stereo(Frames(seconds), left, right));
    }
    Ref Node(Kind kind, m::U32 detail, std::initializer_list<Ref> refs, bool root = false) {
        auto& music = pack.music;
        const auto self = pack.AddProperty(kind, root ? pack.rootId : ObjectId(next++));
        const m::Range range{static_cast<m::U32>(music.children.size()), static_cast<m::U32>(refs.size())};
        music.nodes.push_back({self, {}, 0, range, detail});
        m::U32 index = 0;
        for (const auto& target : refs) {
            if (kind != Kind::Segment) pack.AddOccurrence(self, target, index);
            music.children.push_back({index++, target});
            for (auto& child : music.nodes) if (child.self.stableId == target.stableId) child.parent = self.stableId;
        }
        return self;
    }
    Ref Part(double body, double pickup, double tail, float left, float right) {
        return Part(body, pickup, tail, Tone(body + pickup + tail, left, right));
    }
    Ref Part(double body, double pickup, double tail, Ref sound) {
        const auto start = -static_cast<m::I64>(pickup * 1920);
        const auto end = static_cast<m::I64>((body + tail) * 1920);
        auto& music = pack.music;
        const auto index = static_cast<m::U32>(music.clips.size());
        music.clips.push_back({ObjectId(next++), 1, 2 + index, 0, 0, 0, start, end - start});
        music.tracks.push_back({m::absent, {index, 1}});
        const auto track = Node(Kind::Track, static_cast<m::U32>(music.tracks.size() - 1), {sound});
        music.segments.push_back({{start, end, static_cast<m::I64>(body * 1920)}, {}});
        return Node(Kind::Segment, static_cast<m::U32>(music.segments.size() - 1), {track});
    }
    Ref Match(std::initializer_list<Ref> choices) {
        auto& music = pack.music;
        auto& c = music.containers.emplace_back();
        c.mode = m::Mode::Match;
        c.response = m::Response::Fixed;
        c.axes = {0, 1};
        c.rows = {0, static_cast<m::U32>(choices.size())};
        music.axes.push_back({0, 0, pack.variableId});
        for (m::U32 i = 0; i < choices.size(); ++i) {
            music.rows.push_back({i, i, i, i});
            music.rows.back().conditions = {i, 1};
            music.matchCells.push_back({DiscreteCellKindV1::Exact, static_cast<std::int32_t>(i)});
        }
        return Node(Kind::Container, 0, choices);
    }
    m::Container& Queue(std::initializer_list<Ref> inputs, Ref* other = nullptr) {
        auto& music = pack.music;
        auto& c = music.containers.emplace_back();
        c.mode = m::Mode::Queue;
        c.rows = {static_cast<m::U32>(music.rows.size()), static_cast<m::U32>(inputs.size())};
        for (m::U32 i = 0; i < inputs.size(); ++i) music.rows.push_back({i, i, i, i});
        const auto ref = Node(Kind::Container, static_cast<m::U32>(music.containers.size() - 1), inputs, !other);
        if (other) *other = ref;
        std::sort(music.nodes.begin(), music.nodes.end(), [](const auto& a, const auto& b) {
            return a.self.stableId < b.self.stableId;
        });
        return c;
    }
};

void CheckSample(const Host& host, std::uint64_t frame, float left, float right) {
    ASSERT_LT(frame, host.pcm.size());
    EXPECT_NEAR(left, host.pcm[frame], 0.00001f) << "left frame " << frame;
    EXPECT_NEAR(right, host.right[frame], 0.00001f) << "right frame " << frame;
}

void BindPitch(Fixture& pack, VnObjectId id, float initial, float final,
               unsigned transitionMs = 0, VnVariableId variable = {}) {
    BindVoice(pack, id, VN_TARGET_VOICE_PITCH, initial, final, 0, transitionMs, variable);
}

void ConfigurePitch(Fixture& pack, float initial, float final, unsigned transitionMs = 0) {
    QueueScore score{pack};
    score.Queue({score.Tone(1, .125f, 0), score.Tone(2, 0, .25f)});
    BindPitch(pack, pack.soundId, initial, final, transitionMs);
}

std::size_t FirstRight(const Host& host) {
    return std::find_if(host.right.begin(), host.right.end(),
        [](float sample) { return std::abs(sample) > 0.00001f; }) - host.right.begin();
}

void PullMusicWithoutUpdate(Host& host, unsigned blocks, bool realtime = true) {
    for (unsigned i = 0; i < blocks; ++i) {
        ASSERT_EQ(VN_OK, Vn_RenderHostOutput(host.output.data(), block, 2));
        for (unsigned j = 0; j < block; ++j) {
            host.pcm.push_back(host.output[2 * j]);
            host.right.push_back(host.output[2 * j + 1]);
        }
        if (realtime) harkentest::ElapseHostFrames(block);
    }
}

void PullAndUpdate(Host& host, unsigned frames) {
    std::vector<float> output(frames * 2);
    ASSERT_EQ(VN_OK, Vn_RenderHostOutput(output.data(), frames, 2));
    ASSERT_EQ(VN_OK, Vn_Update());
    for (unsigned i = 0; i < frames; ++i) {
        host.pcm.push_back(output[2 * i]);
        host.right.push_back(output[2 * i + 1]);
    }
}

TEST(MusicQueueHost, ObservingPlaybackDoesNotTakeOverTheTimeline) {
    Host host;
    ConfigurePitch(host.pack, 1200, 1200);
    harkentest::EngineSession session(HostConfig());
    ASSERT_EQ(VN_OK, session.InitResult());
    ASSERT_NO_FATAL_FAILURE(host.ActivateAndPlay());
    {
        harkentest::VariableOutcomeCapture outcomes;
        harken::PlayableControlState state{};
        (void)harken::QueryCurrentPlayable(0, &state);
        ASSERT_TRUE(harken::ObserveCurrentPlaybackPaths(
            [](const harken::PlaybackPathObservation&, void*) {}, nullptr));
#if HARKEN_ENGINE_DEV && HARKEN_DEVELOPMENT_PREVIEW
        EXPECT_TRUE(VnPreview_HasAction(host.pack.actionId));
#endif
    }
    std::lock_guard lock(harken::detail::TimelineControlMutex());
    const auto* engine = harken::detail::EngineForCurrentOperation();
    ASSERT_NE(nullptr, engine);
    EXPECT_FALSE(engine->callerOwnsTimeline);
    EXPECT_EQ(nullptr, engine->variableOutcomeSink);
    EXPECT_EQ(nullptr, engine->variableOutcomeSinkContext);
}

TEST(MusicQueueHost, CallerOwnedTimelineRetriesOnlyTheSpeculativeInstall) {
    for (auto [lead, interval] : {std::pair{4u, 3u}, {4u, 4u}, {8u, 8u}, {4u, 17u}}) {
        SCOPED_TRACE(::testing::Message() << "lead=" << lead << " interval=" << interval);
        const bool late = interval == 17;
        Host host;
        QueueScore score{host.pack};
        score.Queue({score.Tone(.16, .125f, 0), score.Tone(57.0 / rate, 0, .25f),
                     score.Tone(.05, -.125f, 0)});
        BindPitch(host.pack, host.pack.soundId, 1200, 1200);
        auto config = HostConfig();
        config.scheduleLeadBlocks = lead;
        harkentest::EngineSession session(config);
        ASSERT_EQ(VN_OK, session.InitResult());
        ASSERT_NO_FATAL_FAILURE(host.ActivateAndPlay());
        auto* engine = session.Engine();
        ASSERT_TRUE(engine->callerOwnsTimeline);
        ASSERT_NO_FATAL_FAILURE(PullAndUpdate(host, 3 * block));
        ASSERT_NO_FATAL_FAILURE(PullAndUpdate(host, interval * block));
        for (unsigned i = 0; i < 18; ++i) {
            ASSERT_NO_FATAL_FAILURE(PullAndUpdate(host, 3 * block));
        }
        const auto seam = host.Onset() + Frames(.08);
        EXPECT_EQ(late ? host.right.size() : seam, FirstRight(host));
        EXPECT_EQ(late ? 0 : 57, std::count(host.right.begin(), host.right.end(), .25f));
        EXPECT_EQ(late ? 0 : 2400, std::count(host.pcm.begin(), host.pcm.end(), -.125f));
        ASSERT_NO_FATAL_FAILURE(host.CheckEnd(late ? VN_ACTION_OUTCOME_FAILED : VN_ACTION_OUTCOME_SUCCEEDED));
        EXPECT_TRUE(engine->callerOwnsTimeline);
        EXPECT_FALSE(engine->runtimeRecreateRequired);
    }
}

TEST(MusicQueueHost, VirtualFirstItemKeepsTheOriginalMusicSeamWithOrWithoutRecovery) {
    std::size_t reference = 0;
    for (bool elapsed : {false, true}) for (unsigned scenario : {0u, 1u, 2u}) {
        SCOPED_TRACE(elapsed);
        SCOPED_TRACE(scenario);
        Host host;
        QueueScore score{host.pack};
        score.Queue({score.Tone(1, .125f, 0), score.Tone(.25, 0, .25f)});
        BindVoice(host.pack, host.pack.soundId, VN_TARGET_VOICE_VOLUME,
                  scenario ? -80.0f : 0.0f, 0.0f, 0);
        auto config = HostConfig();
        config.maxVoices = 2;
        config.maxParkedVoices = 2;
        config.audibilityParkEnabled = 1;
        config.elapsedVoiceParkEnabled = elapsed;
        config.streamReturnWindowFrames = 8192;
        harkentest::EngineSession session(config);
        ASSERT_EQ(VN_OK, session.InitResult());
        auto* engine = session.Engine();
        ASSERT_NO_FATAL_FAILURE(host.ActivateAndPlay());
        ASSERT_NO_FATAL_FAILURE(host.RenderTo(Frames(.25)));
        if (scenario) {
            EXPECT_EQ(1u, engine->ledger.ParkedCount());
            CheckSample(host, Frames(.2), 0, 0);
        }
        if (scenario == 1) ASSERT_EQ(VN_OK, Vn_SetValue(host.pack.variableId, 1));
        ASSERT_NO_FATAL_FAILURE(host.RenderTo(Frames(1.5)));
        if (!scenario) reference = host.Onset() + Frames(1);
        ASSERT_GT(reference, 0u);
        EXPECT_EQ(reference, FirstRight(host));
        CheckSample(host, reference - 1, scenario == 2 ? 0.0f : .125f, 0);
        CheckSample(host, reference, 0, .25f);
        EXPECT_EQ(scenario == 1 ? 1u : 0u, engine->voiceReturnedCount);
        ASSERT_NO_FATAL_FAILURE(host.CheckEnd(VN_ACTION_OUTCOME_SUCCEEDED));
        EXPECT_EQ(0u, engine->sourceTerminals.OccupiedCount());
        EXPECT_EQ(0u, engine->ledger.ParkedCount());
    }
}

TEST(MusicQueueHost, DisplacedSegmentTrackKeepsItsClipClockAndNeverReplaysAnExpiredClip) {
    for (bool recover : {false, true}) {
        SCOPED_TRACE(recover);
        Host host;
        QueueScore score{host.pack};
        auto samples = Fixture::Stereo(rate, 0, 0);
        for (std::size_t i = 0; i < rate; ++i)
            samples[i] = .125f + static_cast<float>(i) / 131072.f;
        score.Queue({score.Part(1, 0, 0, host.pack.AddSound(samples))});
        auto config = HostConfig();
        config.maxVoices = 1;
        config.maxParkedVoices = 1;
        config.audibilityParkEnabled = 1;
        config.voiceStealPolicy = 1;
        harkentest::EngineSession session(config);
        ASSERT_EQ(VN_OK, session.InitResult());
        auto& engine = *session.Engine();
        ASSERT_NO_FATAL_FAILURE(host.ActivateAndPlay());
        ASSERT_NO_FATAL_FAILURE(host.RenderTo(Frames(.25)));
        const auto onset = host.Onset();
        ASSERT_LT(onset, host.pcm.size());
        const auto end = onset + Frames(1);
        VnVoiceHandle track{};
        engine.ledger.ForEachResource([&](auto source, auto...) { track = source; });
        ASSERT_TRUE(engine.voices.CanYieldRender(track));
        auto* const voice = engine.voices.Resolve(track);
        ASSERT_NE(nullptr, voice);
        const auto before = voice->resampler.SourceFrame();
        const auto frame = host.pcm.size();
        auto play = harkentest::MakePlayDesc(host.pack.soundId);
        play.priority = 200;
        VnVoiceHandle direct{};
        ASSERT_EQ(VN_OK, harkentest::PlayRaw(&play, &direct));
        ASSERT_NO_FATAL_FAILURE(host.RenderTo(Frames(.5)));
        ASSERT_TRUE(engine.voices.IsVirtual(track));
        EXPECT_EQ(1u, engine.voices.ActiveCount());
        EXPECT_EQ(before + host.pcm.size() - frame, voice->resampler.SourceFrame());
        if (!recover) {
            ASSERT_NO_FATAL_FAILURE(host.RenderTo(end + 8 * block));
            EXPECT_FALSE(engine.voices.IsAlive(track));
        }
        ASSERT_EQ(VN_OK, Vn_Stop(direct, 0));
        for (unsigned i = 0; i < 12; ++i) {
            ASSERT_NO_FATAL_FAILURE(host.Render(1));
            if (recover && engine.voices.CanYieldRender(track)) break;
            if (!recover) {
                ASSERT_FALSE(engine.voices.IsAlive(track));
                if (engine.voices.ActiveCount() == 0) break;
            }
        }
        const auto returned = host.pcm.size();
        if (recover) {
            ASSERT_TRUE(engine.voices.CanYieldRender(track));
            EXPECT_EQ(before + returned - frame, voice->resampler.SourceFrame());
        } else {
            ASSERT_EQ(0u, engine.voices.ActiveCount());
        }
        ASSERT_NO_FATAL_FAILURE(host.RenderTo(end + Frames(.5)));
        if (recover) {
            // Include the first block actually rendered by the returning track.
            ASSERT_LT(returned, end);
            for (auto i = returned - block; i < end; ++i)
                ASSERT_NEAR(samples[i - onset], host.pcm[i], .000001f) << "frame " << i;
        }
        EXPECT_EQ(host.pcm.size(), host.Onset(recover ? end : returned));
        ASSERT_NO_FATAL_FAILURE(host.CheckEnd(VN_ACTION_OUTCOME_SUCCEEDED));
        EXPECT_EQ(recover ? 1u : 0u, engine.voiceReturnedCount);
        EXPECT_EQ(0u, engine.voiceStolenCount);
        EXPECT_EQ(0u, engine.ledger.ParkedCount());
        EXPECT_EQ(0u, engine.voices.ActiveCount());
        EXPECT_EQ(0u, engine.timelineArms.LiveCount());
        EXPECT_EQ(0u, engine.sourceTerminals.OccupiedCount());
    }
}

TEST(MusicQueueHost, ResidentHandoffSurvivesAChangeInHostPullSize) {
    for (unsigned lead : {4u, 8u}) {
        for (unsigned frames : {2 * block, 2 * block + 1, lead * block}) {
            SCOPED_TRACE(lead);
            SCOPED_TRACE(frames);
            Host host;
            QueueScore score{host.pack};
            score.Queue({score.Tone(1, .125f, 0), score.Tone(.25, 0, .25f)});
            auto config = HostConfig();
            config.scheduleLeadBlocks = lead;
            harkentest::EngineSession session(config);
            ASSERT_EQ(VN_OK, session.InitResult());
            ASSERT_NO_FATAL_FAILURE(host.ActivateAndPlay());
            ASSERT_NO_FATAL_FAILURE(host.Render(185));
            ASSERT_NO_FATAL_FAILURE(PullAndUpdate(host, frames));
            ASSERT_NO_FATAL_FAILURE(host.RenderTo(Frames(1.5)));
            const auto seam = host.Onset() + Frames(1);
            EXPECT_EQ(seam, FirstRight(host));
            EXPECT_EQ(Frames(.25), std::count_if(host.right.begin(), host.right.end(),
                [](float sample) { return sample > .00001f; }));
            ASSERT_NO_FATAL_FAILURE(host.CheckEnd(VN_ACTION_OUTCOME_SUCCEEDED));
        }
    }
}

TEST(MusicQueueHost, AFullLeadPullDoesNotReserveEveryFutureLoopVoice) {
    Host host;
    QueueScore score{host.pack};
    constexpr unsigned duration = 2100;
    score.Queue({score.Tone(double(duration) / rate, .125f, 0), score.Tone(double(duration) / rate, 0, .25f)});
    host.pack.music.rows.back().repeat = {0, 1};
    auto config = HostConfig();
    config.scheduleLeadBlocks = 8;
    config.maxVoices = 2;
    harkentest::EngineSession session(config);
    ASSERT_EQ(VN_OK, session.InitResult());
    ASSERT_NO_FATAL_FAILURE(host.ActivateAndPlay());
    ASSERT_NO_FATAL_FAILURE(PullAndUpdate(host, config.scheduleLeadBlocks * block));
    ASSERT_NO_FATAL_FAILURE(host.Render(70));
    const auto first = host.Onset();
    ASSERT_EQ(8 * block, first);
    for (auto i = first + duration; i < host.right.size(); ++i)
        ASSERT_FLOAT_EQ(.25f, host.right[i]) << i;
    host.Stop();
}

TEST(MusicQueueHost, FixedChoiceUsesTheLastAcceptedWriteBeforeTheWritableSeam) {
    for (unsigned at : {15u, 17u}) {
        SCOPED_TRACE(at);
        Host host;
        QueueScore score{host.pack};
        const auto intro = score.Tone(.096, .125f, 0);
        const auto choice = score.Match({score.Tone(.1, 0, .25f), score.Tone(.1, 0, .5f)});
        score.Queue({intro, choice, score.Tone(.02, .0625f, 0)});
        auto config = HostConfig();
        config.maxVoices = 2;
        harkentest::EngineSession session(config);
        ASSERT_EQ(VN_OK, session.InitResult());
        ASSERT_NO_FATAL_FAILURE(host.ActivateAndPlay());
        ASSERT_NO_FATAL_FAILURE(host.Render(at));
        ASSERT_EQ(VN_OK, Vn_SetValue(host.pack.variableId, 1));
        ASSERT_NO_FATAL_FAILURE(PullAndUpdate(host, 4 * block));
        ASSERT_NO_FATAL_FAILURE(host.RenderTo(Frames(.3)));
        const auto seam = host.Onset() + Frames(.096);
        CheckSample(host, seam - 1, .125f, 0);
        CheckSample(host, seam, 0, .5f);
        CheckSample(host, seam + Frames(.1) - 1, 0, .5f);
        CheckSample(host, seam + Frames(.1), .0625f, 0);
        ASSERT_NO_FATAL_FAILURE(host.CheckEnd(VN_ACTION_OUTCOME_SUCCEEDED));
    }
}

TEST(MusicQueueHost, FailedLateReselectionPreservesTheAlreadyArmedChoice) {
    for (unsigned voices : {2u, 3u}) {
        SCOPED_TRACE(voices);
        Host host;
        QueueScore score{host.pack};
        const auto intro = score.Tone(.2, .125f, 0);
        const auto choice = score.Match({score.Tone(.1, 0, .25f), score.Tone(.1, 0, .5f)});
        score.Queue({intro, choice});
        auto config = HostConfig();
        config.maxVoices = voices;
        harkentest::EngineSession session(config);
        ASSERT_EQ(VN_OK, session.InitResult());
        ASSERT_NO_FATAL_FAILURE(host.ActivateAndPlay());
        ASSERT_NO_FATAL_FAILURE(host.Render(37));
        ASSERT_EQ(VN_OK, Vn_SetValue(host.pack.variableId, 1));
        ASSERT_NO_FATAL_FAILURE(host.Render(60));
        EXPECT_EQ(host.Onset() + Frames(.2), FirstRight(host));
        EXPECT_EQ(Frames(.1), std::count(host.right.begin(), host.right.end(), voices == 2 ? .25f : .5f));
        ASSERT_NO_FATAL_FAILURE(host.CheckEnd(VN_ACTION_OUTCOME_SUCCEEDED));
    }
}

TEST(MusicQueueHost, PendingFixedChoiceKeepsItsVoiceUntilInstallation) {
    for (bool streaming : {false, true}) for (unsigned voices : {2u, 3u}) {
        SCOPED_TRACE(streaming);
        SCOPED_TRACE(voices);
        Host host;
        QueueScore score{host.pack};
        const auto intro = score.Tone(.2, .125f, 0);
        const auto choice = score.Match({score.Tone(.1, 0, .25f), score.Tone(.1, 0, .5f)});
        score.Queue({intro, choice});
        // A cold stream can play over the fixed choice. Keep the probe on
        // the left so every sample of the choice is measurable on the right.
        auto hit = streaming ? score.Tone(.06, -.0625f, 0) : score.Tone(.002, 0, -.0625f);
        if (streaming) {
            host.pack.additionalMedia.back().stream = true;
            score.Queue({hit}, &hit);
            ASSERT_TRUE(host.pack.RefreshReferences());
            hit = FindNode(host.pack.music.View(), hit.stableId)->self;
        }
        const auto step = Fixture::Play(hit, 2000000);
        ActionProgramViewV1 action{};
        action.actionStableId = ObjectId(harkentest::packfoundation::kActionBase + 1);
        action.steps = &step;
        action.stepCount = action.expandedStepOccurrenceCount = action.expandedFiringCount = 1;
        action.directFeatureMask = action.transitiveFeatureMask = 1;
        action.programSemanticFingerprint = ComputeActionProgramFingerprintV1(action);
        PackBytes init{host.pack.init}, content{host.pack.content};
        auto config = HostConfig();
        config.maxVoices = voices;
        config.maxStreams = 1;
        config.prebufferMs = 1;
        harkentest::EngineSession session(config);
        ASSERT_EQ(VN_OK, session.InitResult());
        ASSERT_TRUE(host.pack.Build(true, &action));
        ASSERT_NO_FATAL_FAILURE(ActivateFromBytes(host, init, content));
        ASSERT_NO_FATAL_FAILURE(host.Render(streaming ? 37 : 36));
        VnPostActionDesc post{};
        post.structSize = sizeof(post);
        post.actionId = action.actionStableId;
        VnActionFiringHandle firing{};
        EXPECT_EQ(!streaming && voices == 2 ? VN_NO_VOICE : VN_OK, Vn_PostAction(&post, &firing));
        if (streaming) {
            ASSERT_NO_FATAL_FAILURE(PullAndUpdate(host, 3 * block));
        }
        ASSERT_NO_FATAL_FAILURE(host.Render(60));
        if (!streaming)
            EXPECT_EQ(voices == 2 ? 0 : 96, std::count(host.right.begin(), host.right.end(), -.0625f));
        EXPECT_EQ(Frames(.1), std::count(host.right.begin(), host.right.end(), .25f));
        ASSERT_NO_FATAL_FAILURE(host.CheckEnd(VN_ACTION_OUTCOME_SUCCEEDED));
    }
}

enum class StreamTiming { BeforePull, AfterUpdate, FailedRead, RepeatedCheck, EarlierDecision, EarlierStream, RetiringStream, NoVoice };

void CheckDelayedStreamPreparation(StreamTiming timing, unsigned streamPostBlock = 28) {
    const bool tight = timing == StreamTiming::EarlierDecision || timing == StreamTiming::NoVoice;
    const bool singleStream = timing == StreamTiming::EarlierStream || timing == StreamTiming::RetiringStream;
    const bool failed = timing == StreamTiming::FailedRead;
    const unsigned postBlock = singleStream ? streamPostBlock : tight ? 34 : 36;
    Host host;
    QueueScore score{host.pack};
    const auto intro = score.Tone(.2, .125f, 0);
    const auto next = score.Tone(.1, .25f, 0);
    if (singleStream) host.pack.additionalMedia.back().stream = true;
    score.Queue({intro, tight ? score.Match({next, score.Tone(.1, .5f, 0)}) : next});
    auto hit = score.Tone(.06, 0, -.0625f);
    host.pack.additionalMedia.back().stream = true;
    score.Queue({hit}, &hit);
    ASSERT_TRUE(host.pack.RefreshReferences());
    hit = FindNode(host.pack.music.View(), hit.stableId)->self;
    const auto delayMs = timing == StreamTiming::EarlierDecision || singleStream ? 200 :
        timing == StreamTiming::RepeatedCheck ? 43 : 28;
    const auto step = Fixture::Play(hit, delayMs * 1000000);
    ActionProgramViewV1 action{};
    action.actionStableId = ObjectId(harkentest::packfoundation::kActionBase + 1);
    action.steps = &step;
    action.stepCount = action.expandedStepOccurrenceCount = action.expandedFiringCount = 1;
    action.directFeatureMask = action.transitiveFeatureMask = 1;
    action.programSemanticFingerprint = ComputeActionProgramFingerprintV1(action);
    PackBytes init{host.pack.init}, content{host.pack.content};
    auto config = HostConfig();
    config.maxVoices = tight ? 2 : 3;
    config.maxStreams = 1;
    config.prebufferMs = 1;
    harkentest::EngineSession session(config);
    ASSERT_EQ(VN_OK, session.InitResult());
    ASSERT_TRUE(host.pack.Build(true, &action));
    ASSERT_NO_FATAL_FAILURE(content.Locate(host.pack.additionalMedia.back().planar));
    ASSERT_NO_FATAL_FAILURE(ActivateFromBytes(host, init, content));
    ASSERT_NO_FATAL_FAILURE(host.Render(postBlock));
    VnPostActionDesc post{};
    post.structSize = sizeof(post);
    post.actionId = action.actionStableId;
    VnActionFiringHandle firing{};
    if (singleStream) {
        ASSERT_EQ(VN_OK, Vn_PostAction(&post, &firing));
        for (unsigned i = postBlock; i < 76; i += 4) {
            // For postBlock 28 the last viable pull crosses the end of the
            // first stream. Keep its retired ring pinned until Update returns.
            if (i == 60) {
                harken::SetStreamWorkerStallReleaseForTests(false);
                const auto before = harken::StreamWorkerStallEntriesForTests();
                harken::SetStreamRequestFaultForTests(harken::StreamRequestFault::WorkerStall);
                const auto limit = std::chrono::steady_clock::now() + std::chrono::seconds(2);
                while (before == harken::StreamWorkerStallEntriesForTests() && std::chrono::steady_clock::now() < limit)
                    std::this_thread::sleep_for(std::chrono::milliseconds(1));
                const bool stalled = before != harken::StreamWorkerStallEntriesForTests();
                // A short observed cadence must not defer the slot watch.
                // The next host pull after the release spans four blocks.
                if (timing == StreamTiming::RetiringStream) {
                    for (unsigned j = 0; j < 4; ++j) PullAndUpdate(host, block);
                } else {
                    PullAndUpdate(host, 4 * block);
                }
                harken::SetStreamRequestFaultForTests(harken::StreamRequestFault::None);
                harken::SetStreamWorkerStallReleaseForTests(true);
                ASSERT_TRUE(stalled);
                ASSERT_FALSE(::testing::Test::HasFatalFailure());
            } else {
                ASSERT_NO_FATAL_FAILURE(PullAndUpdate(host, 4 * block));
            }
            harkentest::ElapseHostFrames(4 * block);
        }
    } else if (timing == StreamTiming::BeforePull || tight) {
        // An idle host has not rendered or called Update since the post.
        content.readOnCaller = false;
        ASSERT_EQ(0u, content.heads.load());
        ASSERT_EQ(VN_OK, Vn_PostAction(&post, &firing));
        const auto limit = std::chrono::steady_clock::now() + std::chrono::seconds(2);
        while (!content.heads.load() && std::chrono::steady_clock::now() < limit)
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        ASSERT_EQ(1u, content.heads.load());
        EXPECT_FALSE(content.readOnCaller.load());
        if (!tight) ASSERT_NO_FATAL_FAILURE(PullAndUpdate(host, 4 * block));
    } else if (timing == StreamTiming::AfterUpdate || failed) {
        content.failPayload = failed;
        content.hold = true;
        const auto posted = Vn_PostAction(&post, &firing);
        PullAndUpdate(host, 4 * block);
        content.hold = false;
        ASSERT_EQ(VN_OK, posted);
        ASSERT_FALSE(::testing::Test::HasFatalFailure());
        // Wait without pumping Update or advancing the audio clock.
        const auto limit = std::chrono::steady_clock::now() + std::chrono::seconds(2);
        for (;;) {
            {
                harken::detail::TimelineControlScope gate;
                auto* engine = harken::detail::EngineForCurrentOperation();
                ASSERT_NE(nullptr, engine);
                if (!engine->actionDeferredRecords.LiveCount()) break;
            }
            ASSERT_LT(std::chrono::steady_clock::now(), limit);
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        ASSERT_NO_FATAL_FAILURE(PullAndUpdate(host, 4 * block));
    } else {
        harken::detail::TimelineControlScope gate;
        content.hold = true;
        const auto posted = Vn_PostAction(&post, &firing);
        // At page 40 the target is eight blocks away. Waiting for the
        // next four-block pull would leave less than the installation lead.
        PullAndUpdate(host, 4 * block);
        content.hold = false;
        ASSERT_EQ(VN_OK, posted);
        ASSERT_FALSE(::testing::Test::HasFatalFailure());
        auto& engine = *harken::detail::EngineForCurrentOperation();
        auto* worker = harken::detail::TimelineWorkerFor(engine);
        ASSERT_NE(nullptr, worker);
        harken::ActionDeferredRecordToken token{};
        harken::ActionDeferredRecord record{};
        harken::ActionDeferredRecordState state{};
        ASSERT_TRUE(engine.actionDeferredRecords.CaptureAt(0, &token, &record, &state));
        ASSERT_EQ(firing, record.firing);
        const auto limit = std::chrono::steady_clock::now() + std::chrono::seconds(2);
        while (!worker->OpenCompleted(token) && std::chrono::steady_clock::now() < limit)
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        EXPECT_TRUE(worker->OpenCompleted(token));
        EXPECT_TRUE(worker->OpenCompleted(token));
        ASSERT_EQ(VN_OK, Vn_Update());
        ASSERT_NO_FATAL_FAILURE(PullAndUpdate(host, 4 * block));
    }
    ASSERT_NO_FATAL_FAILURE(host.Render(tight ? 84 : 60));
    if (failed || timing == StreamTiming::NoVoice) {
        VnActionFiringInfo info{sizeof(info)};
        ASSERT_EQ(VN_OK, Vn_QueryActionFiring(firing, &info));
        EXPECT_EQ(failed ? VN_ACTION_TERMINAL_RUNTIME_ERROR : VN_ACTION_TERMINAL_DEADLINE, info.terminalReason);
        EXPECT_EQ(failed, content.rejected.load());
        EXPECT_EQ(0, std::count(host.right.begin(), host.right.end(), -.0625f));
    } else {
        VnActionStepResult result{sizeof(result)};
        ASSERT_EQ(VN_OK, Vn_QueryActionStep(firing, 0, &result));
        EXPECT_EQ(VN_OK, result.result);
        EXPECT_EQ(host.Onset() + postBlock * block + Frames(delayMs / 1000.), FirstRight(host));
        EXPECT_EQ(1u, content.heads.load());
        EXPECT_EQ(Frames(.06), std::count(host.right.begin(), host.right.end(), -.0625f));
    }
    EXPECT_EQ(Frames(.1), std::count(host.pcm.begin(), host.pcm.end(), .25f));
    ASSERT_NO_FATAL_FAILURE(host.CheckEnd(VN_ACTION_OUTCOME_SUCCEEDED));
}

TEST(MusicQueueHost, CompletedDelayedStreamSurvivesRepeatedReadinessChecks) {
    CheckDelayedStreamPreparation(StreamTiming::RepeatedCheck);
}

TEST(MusicQueueHost, DelayedStreamStartsReadingBeforeTheFirstHostPull) {
    CheckDelayedStreamPreparation(StreamTiming::BeforePull);
}

TEST(MusicQueueHost, CompletedStreamResumesBetweenHostPulls) {
    CheckDelayedStreamPreparation(StreamTiming::AfterUpdate);
}

TEST(MusicQueueHost, LaterStreamLeavesTheLastVoiceForAnEarlierDecision) {
    CheckDelayedStreamPreparation(StreamTiming::EarlierDecision);
}

TEST(MusicQueueHost, RetiredStreamSlotWakesTheLastInstallationBeforeALongerHostPull) {
    CheckDelayedStreamPreparation(StreamTiming::RetiringStream);
}

TEST(MusicQueueHost, LaterStreamYieldsTheOnlyStreamSlotToEarlierMusic) {
    for (unsigned at : {28u, 30u, 31u}) {
        SCOPED_TRACE(at);
        CheckDelayedStreamPreparation(StreamTiming::EarlierStream, at);
    }
}

TEST(MusicQueueHost, AStreamLoanMustLeaveTimeToPrepareTheAcceptedQueueSeam) {
    struct Case { unsigned postBlock, frames, slots; bool fits; unsigned pull = 1; bool slow = false; };
    constexpr Case cases[] = {
        {28, 288, 1, true}, {29, 192, 1, true}, {29, 193, 1, false},
        {29, 288, 1, false}, {29, 480, 1, false}, {30, 288, 1, false},
        {29, 480, 2, true}, {29, 480, 0, true},
        {29, 192, 1, false, 3}, {29, 192, 1, false, 4},
        {23, 480, 1, false, 1, true}, {23, 480, 2, true, 1, true}
    };
    for (const auto [at, frames, slots, fits, pull, slow] : cases) {
        SCOPED_TRACE(::testing::Message() << at << " / " << frames << " / " << slots << " / " << pull);
        Host host;
        QueueScore score{host.pack};
        const auto intro = score.Tone(.2, .125f, 0);
        const auto next = score.Tone(.1, .25f, 0);
        host.pack.additionalMedia.back().stream = true;
        score.Queue({intro, next});
        auto hit = score.Tone(double(frames) / rate, 0, -.0625f);
        host.pack.additionalMedia.back().stream = true;
        if (slow) {
            // The borrower is an upcoming Queue member. A later pitch
            // write stretches its initial forecast across the main seam.
            BindPitch(host.pack, hit.stableId, 0, -2400);
            const auto lead = score.Tone(1600. / rate, 0, 0);
            score.Queue({lead, hit}, &hit);
        } else {
            score.Queue({hit}, &hit);
        }
        ASSERT_TRUE(host.pack.RefreshReferences());
        hit = FindNode(host.pack.music.View(), hit.stableId)->self;
        const auto step = Fixture::Play(hit, slow ? 2000000 : 12000000);
        ActionProgramViewV1 action{};
        action.actionStableId = ObjectId(harkentest::packfoundation::kActionBase + 1);
        action.steps = &step;
        action.stepCount = action.expandedStepOccurrenceCount = action.expandedFiringCount = 1;
        action.directFeatureMask = action.transitiveFeatureMask = 1;
        action.programSemanticFingerprint = ComputeActionProgramFingerprintV1(action);
        PackBytes init{host.pack.init}, content{host.pack.content};
        auto config = HostConfig();
        config.maxVoices = 3;
        config.maxStreams = slots;
        config.prebufferMs = 1;
        harkentest::EngineSession session(config);
        ASSERT_EQ(VN_OK, session.InitResult());
        ASSERT_TRUE(host.pack.Build(true, &action));
        ASSERT_NO_FATAL_FAILURE(ActivateFromBytes(host, init, content));
        ASSERT_NO_FATAL_FAILURE(host.Render(at));
        VnPostActionDesc post{};
        post.structSize = sizeof(post);
        post.actionId = action.actionStableId;
        VnActionFiringHandle firing{};
        ASSERT_EQ(VN_OK, Vn_PostAction(&post, &firing));
        for (unsigned i = 0; i < 16; i += pull) {
            if (slow && i == 4) ASSERT_EQ(VN_OK, Vn_SetValue(host.pack.variableId, 1));
            ASSERT_NO_FATAL_FAILURE(PullAndUpdate(host, pull * block));
            harkentest::ElapseHostFrames(pull * block);
        }
        ASSERT_NO_FATAL_FAILURE(host.Render(40));
        EXPECT_EQ(Frames(.2), std::count(host.pcm.begin(), host.pcm.end(), .125f));
        EXPECT_EQ(host.Onset() + Frames(.2), std::find(host.pcm.begin(), host.pcm.end(), .25f) - host.pcm.begin());
        EXPECT_EQ(Frames(.1), std::count(host.pcm.begin(), host.pcm.end(), .25f));
        EXPECT_EQ(fits ? frames * (slow ? 4 : 1) : 0,
            std::count_if(host.right.begin(), host.right.end(), [](float v) { return v < 0; }));
        VnActionStepResult result{sizeof(result)};
        ASSERT_EQ(VN_OK, Vn_QueryActionStep(firing, 0, &result));
        EXPECT_EQ(fits ? VN_OK : VN_NO_STREAM, result.result);
        ASSERT_NO_FATAL_FAILURE(host.CheckEnd(VN_ACTION_OUTCOME_SUCCEEDED));
    }
}

TEST(MusicQueueHost, DynamicStreamReturnsRespectAnAcceptedQueueSeam) {
    enum class Arrival { VirtualFirst, MusicFirst, AudibleFirst, Seeking, Full };
    for (const bool streamed : {true, false})
    for (const auto arrival : {Arrival::VirtualFirst, Arrival::MusicFirst, Arrival::AudibleFirst,
                               Arrival::Seeking, Arrival::Full})
    for (auto renders : {2u, 3u}) for (auto slots : {1u, 2u}) {
        SCOPED_TRACE(::testing::Message() << streamed << "/" << static_cast<unsigned>(arrival) << "/" << renders << "/" << slots);
        const bool seeking = arrival == Arrival::Seeking;
        const bool full = arrival == Arrival::Full;
        if (seeking && (!streamed || renders != 3 || slots != 1)) continue;
        if (full && (renders != 2 || slots != 1)) continue;
        const bool musicFirst = arrival == Arrival::MusicFirst || full;
        const bool audible = arrival == Arrival::AudibleFirst;
        Host host;
        QueueScore score{host.pack};
        const auto intro = score.Tone(.2, .125f, 0);
        const auto next = score.Tone(.1, .25f, 0);
        host.pack.additionalMedia.back().stream = streamed;
        score.Queue({intro, next});
        const auto ordinary = score.Tone(1., 0, -.0625f);
        host.pack.additionalMedia.back().stream = true;
        ASSERT_TRUE(host.pack.RefreshReferences());
        const auto music = FindNode(host.pack.music.View(), host.pack.rootId)->self;
        host.pack.steps.push_back(Fixture::Play(musicFirst ? music : ordinary));
        const auto step = Fixture::Play(musicFirst ? ordinary : music);
        ActionProgramViewV1 action{};
        action.actionStableId = ObjectId(harkentest::packfoundation::kActionBase + 1);
        action.steps = &step;
        action.stepCount = action.expandedStepOccurrenceCount = action.expandedFiringCount = 1;
        action.programSemanticFingerprint = ComputeActionProgramFingerprintV1(action);
        PackBytes init{host.pack.init}, content{host.pack.content};
        auto config = HostConfig();
        config.maxVoices = renders;
        config.maxLogicalVoices = full ? 3 : 8;
        config.maxStreams = slots;
        config.audibilityParkEnabled = config.elapsedVoiceParkEnabled = 1;
        config.streamReturnWindowFrames = 8192;
        config.prebufferMs = 1;
        harkentest::EngineSession session(config);
        ASSERT_EQ(VN_OK, session.InitResult());
        auto& engine = *session.Engine();
        ASSERT_TRUE(host.pack.Build(true, &action));
        ASSERT_NO_FATAL_FAILURE(ActivateFromBytes(host, init, content));
        VnVoiceHandle source{};
        const auto quiet = [&] {
            ASSERT_EQ(VN_OK, Vn_Update());
            engine.ledger.ForEachResource([&](auto id, auto...) {
                if (engine.voices.DynamicStatus(id) != harken::VoicePool::DynamicState::Off) source = id;
            });
            ASSERT_NE(0u, source);
            engine.params.SetAttenuationSlot(source, harken::kTargetVoiceVolume, -80.f);
            ASSERT_EQ(VN_OK, Vn_Update());
        };
        if (!musicFirst && !audible) ASSERT_NO_FATAL_FAILURE(quiet());
        ASSERT_NO_FATAL_FAILURE(host.Render(10, true));
        if (audible) {
            engine.ledger.ForEachResource([&](auto id, auto...) { source = id; });
            ASSERT_NE(0u, source);
            ASSERT_EQ(-.0625f, host.right.back());
        }
        const auto seekAt = host.pcm.size();
        VnActionSeekTicket seek{};
        if (seeking) {
            engine.params.ClearAttenuationSlot(source, harken::kTargetVoiceVolume);
            ASSERT_EQ(VN_OK, Vn_Update());
            ASSERT_EQ(harken::VoicePool::DynamicState::Queued, engine.voices.DynamicStatus(source));
            ASSERT_EQ(0u, engine.streams.FreeSlotCount());
            VnActionSeekDescV1 desc{sizeof(desc), 0, host.firing, 100., VN_ACTION_SEEK_ABSOLUTE};
            ASSERT_EQ(VN_OK, Vn_SeekActionFiring(&desc, &seek));
            // Publish a music claim between an invalidated ready ring and its retry.
            ASSERT_EQ(VN_OK, Vn_RenderHostOutput(host.output.data(), block, 2));
            for (unsigned i = 0; i < block; ++i) {
                host.pcm.push_back(host.output[i * 2]);
                host.right.push_back(host.output[i * 2 + 1]);
            }
        }
        VnPostActionDesc post{sizeof(post)};
        post.actionId = action.actionStableId;
        VnActionFiringHandle firing{};
        ASSERT_EQ(VN_OK, Vn_PostAction(&post, &firing));
        if (musicFirst) ASSERT_NO_FATAL_FAILURE(quiet());
        else std::swap(host.firing, firing);
        ASSERT_NO_FATAL_FAILURE(host.Render(10, true));
        if (seeking) {
            VnActionSeekInfoV1 info{sizeof(info)};
            ASSERT_EQ(VN_OK, Vn_QueryActionSeek(seek, &info));
            EXPECT_EQ(VN_ACTION_SEEK_APPLIED, info.state);
            EXPECT_EQ(4800u, info.minimumAppliedSourceFrame);
            ASSERT_EQ(VN_OK, Vn_ReleaseActionSeek(seek));
        }
        if (full) {
            VnActionFiringHandle extra{};
            const auto result = Vn_PostAction(&post, &extra);
            if (result == VN_OK) {
                ASSERT_NO_FATAL_FAILURE(host.Render(4, true));
                VnActionFiringInfo info{sizeof(info)};
                ASSERT_EQ(VN_OK, Vn_QueryActionFiring(extra, &info));
                EXPECT_EQ(VN_ACTION_FIRING_TERMINAL_RETAINED, info.state);
                EXPECT_NE(VN_ACTION_OUTCOME_SUCCEEDED, info.outcome);
                EXPECT_EQ(VN_OK, Vn_ReleaseActionFiring(extra));
            } else EXPECT_EQ(VN_NO_VOICE, result);
        }
        if (!audible) {
            ASSERT_TRUE(engine.voices.IsVirtual(source));
            ASSERT_EQ(slots, engine.streams.FreeSlotCount());
            engine.params.ClearAttenuationSlot(source, harken::kTargetVoiceVolume);
        }
        ASSERT_EQ(VN_OK, Vn_Update());
        ASSERT_NO_FATAL_FAILURE(host.Render(6, true));
        const bool waiting = (streamed && slots == 1) || renders == 2;
        EXPECT_EQ(waiting, engine.voices.IsVirtual(source));
        EXPECT_EQ(waiting ? slots : slots - 1, engine.streams.FreeSlotCount());
        ASSERT_NO_FATAL_FAILURE(host.Render(72, true));
        const auto seam = host.Onset() + Frames(.2);
        EXPECT_EQ(Frames(.2), std::count(host.pcm.begin(), host.pcm.end(), .125f));
        EXPECT_EQ(seam, std::find(host.pcm.begin(), host.pcm.end(), .25f) - host.pcm.begin());
        EXPECT_EQ(Frames(.1), std::count(host.pcm.begin(), host.pcm.end(), .25f));
        EXPECT_EQ(0u, engine.voices.ReturnTimeouts());
        if (seeking) {
            auto* voice = engine.voices.Resolve(source);
            ASSERT_NE(nullptr, voice);
            EXPECT_EQ(4800u, voice->streamActivationStartFrame);
            EXPECT_EQ(host.pcm.size() - seekAt + harken::kResampleHistoryPad, voice->resampler.SourceFrame());
        }
        if (!audible && waiting) EXPECT_GE(FirstRight(host), streamed && slots == 1 ? seam + Frames(.1) : seam);
        if (!waiting) EXPECT_LT(FirstRight(host), seam);
        EXPECT_EQ(-.0625f, host.right.back());
        ASSERT_NO_FATAL_FAILURE(host.CheckEnd(VN_ACTION_OUTCOME_SUCCEEDED));
        host.firing = firing;
        ASSERT_NO_FATAL_FAILURE(host.Stop());
        // The reader returns a stopped stream's slot once its last read ends.
        harkentest::ElapseHostFrames(block);
        EXPECT_EQ(slots, engine.streams.FreeSlotCount());
    }
}

TEST(MusicQueueHost, DynamicBatchCannotSpendItsOwnQueueSuccessor) {
    for (const bool prefix : {true, false})
    for (const bool streamed : {false, true}) for (const bool musicFirst : {false, true})
    for (auto logical : {3u, 4u}) {
        SCOPED_TRACE(::testing::Message() << prefix << "/" << streamed << "/" << musicFirst << "/" << logical);
        Host host;
        QueueScore score{host.pack};
        const auto intro = score.Tone(.2, .125f, 0);
        const auto next = score.Tone(.1, .25f, 0);
        host.pack.additionalMedia.back().stream = streamed;
        if (prefix) {
            const auto pickup = score.Tone(.01, .375f, 0);
            score.Queue({pickup, intro, next});
        } else score.Queue({intro, next});
        const auto ordinary = score.Tone(1., 0, -.0625f);
        host.pack.steps.push_back(Fixture::Play(ordinary));
        ASSERT_TRUE(host.pack.RefreshReferences());
        const auto music = FindNode(host.pack.music.View(), host.pack.rootId)->self;
        ActionStepProgramViewV1 steps[] = {Fixture::Play(music), Fixture::Play(ordinary)};
        if (!musicFirst) std::swap(steps[0], steps[1]);
        steps[1].authoredEventIndex = 1;
        ActionProgramViewV1 action{};
        action.actionStableId = ObjectId(harkentest::packfoundation::kActionBase + 1);
        action.steps = steps;
        action.stepCount = action.expandedStepOccurrenceCount = 2;
        action.expandedFiringCount = 1;
        action.programSemanticFingerprint = ComputeActionProgramFingerprintV1(action);
        PackBytes init{host.pack.init}, content{host.pack.content};
        auto config = HostConfig();
        config.maxVoices = 2;
        config.maxLogicalVoices = logical;
        config.maxStreams = 1;
        config.audibilityParkEnabled = config.elapsedVoiceParkEnabled = 1;
        config.streamReturnWindowFrames = 8192;
        config.prebufferMs = 1;
        harkentest::EngineSession session(config);
        ASSERT_EQ(VN_OK, session.InitResult());
        auto& engine = *session.Engine();
        ASSERT_TRUE(host.pack.Build(true, &action));
        ASSERT_NO_FATAL_FAILURE(ActivateFromBytes(host, init, content));
        ASSERT_EQ(VN_OK, Vn_Update());
        VnVoiceHandle first{};
        engine.ledger.ForEachResource([&](auto id, auto...) { first = id; });
        ASSERT_NE(0u, first);
        engine.params.SetAttenuationSlot(first, harken::kTargetVoiceVolume, -80.f);
        ASSERT_EQ(VN_OK, Vn_Update());
        ASSERT_NO_FATAL_FAILURE(host.Render(10, true));
        ASSERT_TRUE(engine.voices.IsVirtual(first));
        VnPostActionDesc post{sizeof(post)};
        post.actionId = action.actionStableId;
        VnActionFiringHandle mixed{};
        const auto result = Vn_PostAction(&post, &mixed);
        ASSERT_NO_FATAL_FAILURE(host.Render(80, true));
        if (logical == 3) {
            EXPECT_EQ(0u, host.Audible());
            if (result == VN_OK) {
                VnActionFiringInfo info{sizeof(info)};
                ASSERT_EQ(VN_OK, Vn_QueryActionFiring(mixed, &info));
                EXPECT_EQ(VN_ACTION_FIRING_TERMINAL_RETAINED, info.state);
                EXPECT_NE(VN_ACTION_OUTCOME_SUCCEEDED, info.outcome);
                EXPECT_EQ(VN_OK, Vn_ReleaseActionFiring(mixed));
            } else EXPECT_EQ(VN_NO_VOICE, result);
        } else {
            EXPECT_EQ(VN_OK, result);
            const auto pickup = prefix ? Frames(.01) : 0u;
            EXPECT_EQ(pickup, std::count(host.pcm.begin(), host.pcm.end(), .375f));
            EXPECT_EQ(host.Onset() + pickup, std::find(host.pcm.begin(), host.pcm.end(), .125f) - host.pcm.begin());
            EXPECT_EQ(Frames(.2), std::count(host.pcm.begin(), host.pcm.end(), .125f));
            EXPECT_EQ(host.Onset() + pickup + Frames(.2), std::find(host.pcm.begin(), host.pcm.end(), .25f) - host.pcm.begin());
            EXPECT_EQ(Frames(.1), std::count(host.pcm.begin(), host.pcm.end(), .25f));
            EXPECT_EQ(-.0625f, host.right.back());
            EXPECT_EQ(VN_OK, Vn_StopActionFiring(mixed, 0));
            ASSERT_NO_FATAL_FAILURE(host.Render(12, true));
            EXPECT_EQ(VN_OK, Vn_ReleaseActionFiring(mixed));
        }
        ASSERT_TRUE(engine.voices.IsVirtual(first));
        engine.params.ClearAttenuationSlot(first, harken::kTargetVoiceVolume);
        ASSERT_NO_FATAL_FAILURE(host.Render(10, true));
        EXPECT_EQ(-.0625f, host.right.back());
        ASSERT_NO_FATAL_FAILURE(host.Stop());
        harkentest::ElapseHostFrames(block);
        EXPECT_EQ(logical, engine.voices.AvailableSlotCount());
        EXPECT_EQ(1u, engine.streams.FreeSlotCount());
    }
}

TEST(MusicQueueHost, LateVoiceDoesNotReviveAnExpiredStream) {
    CheckDelayedStreamPreparation(StreamTiming::NoVoice);
}

TEST(MusicQueueHost, FailedReadBetweenPullsIsNotADeadlineMiss) {
    CheckDelayedStreamPreparation(StreamTiming::FailedRead);
}

TEST(MusicQueueHost, SamePageDelayedStartsCanReuseANaturallyReleasedVoice) {
    for (const int delayMs : {960, 969}) {
        SCOPED_TRACE(delayMs);
        Host host;
        QueueScore score{host.pack};
        score.Queue({score.Tone(1., .125f, 0)});
        const auto hit = score.Tone(.002, 0, -.0625f);
        const auto step = Fixture::Play(hit, delayMs * 1000000);
        ActionProgramViewV1 action{};
        action.actionStableId = ObjectId(harkentest::packfoundation::kActionBase + 1);
        action.steps = &step;
        action.stepCount = action.expandedStepOccurrenceCount = action.expandedFiringCount = 1;
        action.directFeatureMask = action.transitiveFeatureMask = 1;
        action.programSemanticFingerprint = ComputeActionProgramFingerprintV1(action);
        PackBytes init{host.pack.init}, content{host.pack.content};
        auto config = HostConfig();
        config.maxVoices = 2;
        config.scheduleLeadBlocks = 4;
        harkentest::EngineSession session(config);
        ASSERT_EQ(VN_OK, session.InitResult());
        ASSERT_TRUE(host.pack.Build(true, &action));
        ASSERT_NO_FATAL_FAILURE(ActivateFromBytes(host, init, content));
        ASSERT_NO_FATAL_FAILURE(host.Render(9));
        VnPostActionDesc post{};
        post.structSize = sizeof(post);
        post.actionId = action.actionStableId;
        VnActionFiringHandle a{}, b{};
        ASSERT_EQ(VN_OK, Vn_PostAction(&post, &a));
        ASSERT_EQ(VN_OK, Vn_PostAction(&post, &b));
        ASSERT_NO_FATAL_FAILURE(host.Render(179));
        if (delayMs == 960) {
            ASSERT_NO_FATAL_FAILURE(PullAndUpdate(host, 3 * block));
        }
        ASSERT_NO_FATAL_FAILURE(host.Render(25));
        EXPECT_EQ(host.Onset() + 9 * block + Frames(delayMs / 1000.), FirstRight(host));
        EXPECT_EQ(Frames(.002), std::count(host.right.begin(), host.right.end(), -.125f));
        ASSERT_NO_FATAL_FAILURE(host.CheckEnd(VN_ACTION_OUTCOME_SUCCEEDED));
    }
}

TEST(MusicQueueHost, MissedResidentDeadlineHasOneTerminalTransition) {
    Host host;
    QueueScore score{host.pack};
    const auto a = score.Tone(1, .125f, 0);
    const auto b = score.Tone(.25, 0, .25f);
    score.Queue({a, b});
    harkentest::EngineSession session(HostConfig());
    ASSERT_EQ(VN_OK, session.InitResult());
    // Service the timeline only on this thread, then skip the handoff window.
    ASSERT_NE(nullptr, harken::detail::ActiveEngine());
    ASSERT_NO_FATAL_FAILURE(host.ActivateAndPlay());
    ASSERT_NO_FATAL_FAILURE(host.Render(100));
    ASSERT_NO_FATAL_FAILURE(PullMusicWithoutUpdate(host, 90, false));
    ASSERT_NO_FATAL_FAILURE(host.Render(32));
    EXPECT_EQ(Frames(1), host.Audible());
    EXPECT_EQ(host.right.size(), FirstRight(host));
    VnActionFiringInfo info{};
    info.structSize = sizeof(info);
    ASSERT_EQ(VN_OK, Vn_QueryActionFiring(host.firing, &info));
    EXPECT_EQ(VN_ACTION_TERMINAL_DEADLINE, info.terminalReason);
#if HARKEN_ENGINE_DEV
    unsigned failed = 0;
    std::uint64_t cursor = 0;
    for (;;) {
        VnMusicTransitionV1 row{};
        row.structSize = sizeof(row);
        ASSERT_EQ(VN_OK, Vn_MonitorReadMusicTransition(cursor, &row));
        if (!row.sequence) break;
        cursor = row.sequence;
        if (row.firing != host.firing || row.targetId != b.stableId) continue;
        EXPECT_NE(VN_MUSIC_TRANSITION_CANCELLED, row.stage);
        if (row.stage != VN_MUSIC_TRANSITION_FAILED) continue;
        ++failed;
        EXPECT_EQ(VN_BACKPRESSURE, row.result);
        EXPECT_NE(VN_MUSIC_REASON_MEDIA_FAILURE, row.timingReason);
    }
    EXPECT_EQ(1u, failed);
#endif
    ASSERT_NO_FATAL_FAILURE(host.CheckEnd(VN_ACTION_OUTCOME_FAILED));
}

TEST(MusicQueueHost, WorkerWaitsForThePitchPageBeforeMovingTheSuccessor) {
    Host host;
    ConfigurePitch(host.pack, 0, -1200);
    harkentest::EngineSession session(HostConfig());
    ASSERT_EQ(VN_OK, session.InitResult());
    // Keep the automatic timeline worker active while the host audio
    // thread renders three blocks before the next game update.
    ASSERT_NO_FATAL_FAILURE(host.ActivateAndPlay());
    ASSERT_NO_FATAL_FAILURE(host.Render(167));
    ASSERT_NO_FATAL_FAILURE(host.Render(15, true));
    ASSERT_EQ(VN_OK, Vn_SetValue(host.pack.variableId, 1));
    ASSERT_NO_FATAL_FAILURE(PullMusicWithoutUpdate(host, 3));
    ASSERT_NO_FATAL_FAILURE(host.Render(24, true));
    ASSERT_NO_FATAL_FAILURE(host.RenderTo(Frames(3.5)));
    EXPECT_GT(host.Audible(), rate);
    EXPECT_EQ(host.Onset() + host.Audible(), FirstRight(host));
    ASSERT_NO_FATAL_FAILURE(host.CheckEnd(VN_ACTION_OUTCOME_SUCCEEDED));
}

TEST(MusicQueueHost, PitchBindingUsesResolvedInitialRateForTheSeam) {
    for (const auto& [initial, final] : {std::pair{0.f, 0.f}, {1200.f, 1200.f}, {1200.f, 0.f}}) {
        SCOPED_TRACE(initial);
        SCOPED_TRACE(final);
        Host host;
        ConfigurePitch(host.pack, initial, final);
        harkentest::EngineSession session(HostConfig());
        ASSERT_EQ(VN_OK, session.InitResult());
        ASSERT_NO_FATAL_FAILURE(host.ActivateAndPlay());
        ASSERT_NO_FATAL_FAILURE(host.RenderTo(Frames(3.5)));
        const auto seam = host.Onset() + Frames(initial ? .5 : 1);
        EXPECT_EQ(seam, FirstRight(host));
        EXPECT_EQ(seam, host.Onset() + host.Audible());
        ASSERT_NO_FATAL_FAILURE(host.CheckEnd(VN_ACTION_OUTCOME_SUCCEEDED));
    }
}

TEST(MusicQueueHost, PitchChangeMovesSuccessorToActualResamplerEnd) {
    for (float cents : {1200.f, -1200.f}) {
        SCOPED_TRACE(cents);
        Host host;
        ConfigurePitch(host.pack, 0, cents);
        harkentest::EngineSession session(HostConfig());
        ASSERT_EQ(VN_OK, session.InitResult());
        ASSERT_NO_FATAL_FAILURE(host.ActivateAndPlay());
        ASSERT_NO_FATAL_FAILURE(host.Render(48));
        ASSERT_EQ(VN_OK, Vn_SetValue(host.pack.variableId, 1));
        ASSERT_NO_FATAL_FAILURE(host.RenderTo(Frames(4.5)));
        const auto seam = FirstRight(host);
        EXPECT_EQ(host.Onset() + host.Audible(), seam);
        EXPECT_GT(seam, host.Onset() + Frames(cents > 0 ? .6 : 1.6));
        EXPECT_LT(seam, host.Onset() + Frames(cents > 0 ? .7 : 1.8));
        ASSERT_NO_FATAL_FAILURE(host.CheckEnd(VN_ACTION_OUTCOME_SUCCEEDED));
    }
}

TEST(MusicQueueHost, PitchRampUsesConsumedPhaseAtTheSeam) {
    for (unsigned milliseconds : {30u, 60000u}) {
        SCOPED_TRACE(milliseconds);
        Host host;
        ConfigurePitch(host.pack, 0, 1200, milliseconds);
        harkentest::EngineSession session(HostConfig());
        ASSERT_EQ(VN_OK, session.InitResult());
        ASSERT_NO_FATAL_FAILURE(host.ActivateAndPlay());
        ASSERT_NO_FATAL_FAILURE(host.Render(48));
        ASSERT_EQ(VN_OK, Vn_SetValue(host.pack.variableId, 1));
        ASSERT_NO_FATAL_FAILURE(host.RenderTo(Frames(3.5)));
        const auto seam = FirstRight(host);
        EXPECT_EQ(host.Onset() + host.Audible(), seam);
        EXPECT_GT(seam, host.Onset() + Frames(milliseconds == 30 ? .62 : .98));
        EXPECT_LT(seam, host.Onset() + Frames(milliseconds == 30 ? .68 : 1.0));
        ASSERT_NO_FATAL_FAILURE(host.CheckEnd(VN_ACTION_OUTCOME_SUCCEEDED));
    }
}

TEST(MusicQueueHost, PitchRampCanReverseWhilePlaying) {
    Host host;
    ConfigurePitch(host.pack, 0, 1200, 200);
    harkentest::EngineSession session(HostConfig());
    ASSERT_EQ(VN_OK, session.InitResult());
    ASSERT_NO_FATAL_FAILURE(host.ActivateAndPlay());
    ASSERT_NO_FATAL_FAILURE(host.Render(48));
    ASSERT_EQ(VN_OK, Vn_SetValue(host.pack.variableId, 1));
    ASSERT_NO_FATAL_FAILURE(host.Render(18));
    ASSERT_EQ(VN_OK, Vn_SetValue(host.pack.variableId, 0));
    ASSERT_NO_FATAL_FAILURE(host.RenderTo(Frames(3.5)));
    const auto seam = FirstRight(host);
    EXPECT_EQ(host.Onset() + host.Audible(), seam);
    EXPECT_GT(seam, host.Onset() + Frames(.92));
    EXPECT_LT(seam, host.Onset() + Frames(.94));
    ASSERT_NO_FATAL_FAILURE(host.CheckEnd(VN_ACTION_OUTCOME_SUCCEEDED));
}

TEST(MusicQueueHost, PitchWritesOneBlockApartKeepTheIntermediateSourceAdvance) {
    Host host;
    ConfigurePitch(host.pack, 0, 1200);
    harkentest::EngineSession session(HostConfig());
    ASSERT_EQ(VN_OK, session.InitResult());
    ASSERT_NO_FATAL_FAILURE(host.ActivateAndPlay());
    ASSERT_NO_FATAL_FAILURE(host.Render(180));
    ASSERT_EQ(VN_OK, Vn_SetValue(host.pack.variableId, 1));
    ASSERT_NO_FATAL_FAILURE(host.Render(1));
    ASSERT_EQ(VN_OK, Vn_SetValue(host.pack.variableId, 0));
    ASSERT_NO_FATAL_FAILURE(host.RenderTo(Frames(3.5)));
    EXPECT_EQ(rate - block, host.Audible());
    EXPECT_EQ(host.Onset() + rate - block, FirstRight(host));
    ASSERT_NO_FATAL_FAILURE(host.CheckEnd(VN_ACTION_OUTCOME_SUCCEEDED));
}

TEST(MusicQueueHost, PitchWriteAfterSkippedUpdatesRespectsThePublishedSeam) {
    for (unsigned before : {180u, 184u}) {
        SCOPED_TRACE(before);
        Host host;
        ConfigurePitch(host.pack, 0, 1200);
        harkentest::EngineSession session(HostConfig());
        ASSERT_EQ(VN_OK, session.InitResult());
        auto* engine = harken::detail::ActiveEngine();
        ASSERT_NE(nullptr, engine);
        ASSERT_NO_FATAL_FAILURE(host.ActivateAndPlay());
        ASSERT_NO_FATAL_FAILURE(host.Render(before));
        ASSERT_EQ(VN_OK, Vn_SetValue(host.pack.variableId, 1));
        ASSERT_NO_FATAL_FAILURE(PullMusicWithoutUpdate(host, engine->timelinePool.PublishLeadQuanta() - 1, false));
        ASSERT_NO_FATAL_FAILURE(host.RenderTo(Frames(3.5)));
        EXPECT_EQ(host.Onset() + host.Audible(), FirstRight(host));
        if (before == 180) EXPECT_LT(host.Audible(), rate);
        else EXPECT_EQ(host.Audible(), rate);
        ASSERT_NO_FATAL_FAILURE(host.CheckEnd(VN_ACTION_OUTCOME_SUCCEEDED));
    }
}

TEST(MusicQueueHost, EarlySuccessorSurvivesALateArmAcknowledgement) {
    for (const auto& [before, extra] : {std::pair{180u, 1u}, {180u, 2u}, {180u, 4u},
                                       {180u, 5u}, {179u, 6u}, {180u, 10u}}) {
        for (float cents : {0.f, 1200.f, -1200.f}) {
            SCOPED_TRACE(::testing::Message() << before << "/" << extra << "/" << cents);
            Host host;
            ConfigurePitch(host.pack, 0, cents == 0 ? 1200.f : cents);
            harkentest::EngineSession session(HostConfig());
            ASSERT_EQ(VN_OK, session.InitResult());
            auto* engine = harken::detail::ActiveEngine();
            ASSERT_NE(nullptr, engine);
            const auto lead = engine->timelinePool.PublishLeadQuanta();
            ASSERT_NO_FATAL_FAILURE(host.ActivateAndPlay());
            ASSERT_NO_FATAL_FAILURE(host.Render(before));
            if (cents != 0) ASSERT_EQ(VN_OK, Vn_SetValue(host.pack.variableId, 1));
            ASSERT_NO_FATAL_FAILURE(PullMusicWithoutUpdate(host, lead + extra - 1, false));
            ASSERT_NO_FATAL_FAILURE(host.RenderTo(Frames(3.5)));
            const auto seam = FirstRight(host);
            ASSERT_LT(seam, host.right.size());
            EXPECT_EQ(2 * rate, std::count_if(host.right.begin(), host.right.end(),
                [](float sample) { return std::abs(sample) > 0.00001f; }));
            EXPECT_EQ(host.Onset() + host.Audible(), seam);
            if (cents == 0 || (before + lead + extra - 1) * block >= host.Onset() + rate) {
                EXPECT_EQ(rate, host.Audible());
            } else if (cents > 0) {
                EXPECT_LT(host.Audible(), rate);
            } else {
                EXPECT_GT(host.Audible(), rate);
            }
            ASSERT_NO_FATAL_FAILURE(host.CheckEnd(VN_ACTION_OUTCOME_SUCCEEDED));
        }
    }
}

TEST(MusicQueueHost, PendingSuccessorStartsAtItsUpdatedPitchWithoutInterruptingTheQueue) {
    for (const auto& [both, before, extra] : {std::tuple{true, 180u, 0u}, {false, 186u, 0u}, {false, 185u, 1u}})
    for (float cents : {1200.f, -1200.f}) {
        SCOPED_TRACE(::testing::Message() << before << " " << cents);
        Host host;
        QueueScore score{host.pack};
        const auto a = score.Tone(1, .125f, 0);
        const auto b = score.Tone(.5, 0, .25f);
        score.Queue({a, b});
        if (both) BindPitch(host.pack, a.stableId, 0, cents);
        BindVoice(host.pack, b.stableId, VN_TARGET_VOICE_PITCH, 0, cents, both ? 1 : 0);
        harkentest::EngineSession session(HostConfig());
        ASSERT_EQ(VN_OK, session.InitResult());
        ASSERT_NO_FATAL_FAILURE(host.ActivateAndPlay());
        ASSERT_NO_FATAL_FAILURE(host.Render(before));
        ASSERT_EQ(VN_OK, Vn_SetValue(host.pack.variableId, 1));
        ASSERT_NO_FATAL_FAILURE(PullMusicWithoutUpdate(host, extra, false));
        ASSERT_NO_FATAL_FAILURE(host.RenderTo(Frames(2.5)));
        const auto seam = FirstRight(host);
        EXPECT_EQ(host.Onset() + host.Audible(), seam);
        if (!both) EXPECT_EQ(host.Onset() + rate, seam);
        else if (cents > 0) EXPECT_LT(seam, host.Onset() + rate);
        else EXPECT_GT(seam, host.Onset() + rate);
        EXPECT_EQ(Frames(cents > 0 ? .25 : 1.), std::count_if(host.right.begin(), host.right.end(),
            [](float v) { return std::abs(v) > .00001f; }));
        ASSERT_NO_FATAL_FAILURE(host.CheckEnd(VN_ACTION_OUTCOME_SUCCEEDED));
    }
}

TEST(MusicQueueHost, BindingLookaheadLeavesRoomForSerialQueueItems) {
    for (double seconds : {.04, 1.}) {
        SCOPED_TRACE(seconds);
        Host host;
        QueueScore score{host.pack};
        const auto a = score.Tone(seconds, .125f, 0);
        const auto b = score.Tone(.05, 0, .25f);
        score.Queue({a, b, score.Tone(.25, -.0625f, 0)});
        BindVoice(host.pack, b.stableId, VN_TARGET_VOICE_VOLUME, 0, -6.0206f, 0);
        auto config = HostConfig();
        config.maxVoices = 2;
        harkentest::EngineSession session(config);
        ASSERT_EQ(VN_OK, session.InitResult());
        ASSERT_NO_FATAL_FAILURE(host.ActivateAndPlay());
        ASSERT_NO_FATAL_FAILURE(host.RenderTo(Frames(1.5)));
        const auto pivot = host.Onset() + Frames(seconds);
        CheckSample(host, pivot - 1, .125f, 0);
        CheckSample(host, pivot, 0, .25f);
        CheckSample(host, pivot + Frames(.05) - 1, 0, .25f);
        CheckSample(host, pivot + Frames(.05), -.0625f, 0);
        ASSERT_NO_FATAL_FAILURE(host.CheckEnd(VN_ACTION_OUTCOME_SUCCEEDED));
    }
}

TEST(MusicQueueHost, PreparedSuccessorUsesLatestVolumeFromFirstSample) {
    for (bool retime : {false, true}) for (bool fade : {false, true}) {
        SCOPED_TRACE(::testing::Message() << retime << " " << fade);
        Host host;
        QueueScore score{host.pack};
        const auto a = score.Tone(1, .125f, 0);
        const auto b = score.Tone(.5, 0, .25f);
        auto& queue = score.Queue({a, b});
        if (fade) {
            queue.rules = {0, 1};
            host.pack.music.rules.push_back({.stableRuleOrdinal = 0, .exitAt = m::ExitAt::ExitPoint,
                .fadeIn = {.enabled = 1, .durationNs = 50000000}});
        }
        if (retime) BindPitch(host.pack, a.stableId, 0, 1200);
        BindVoice(host.pack, b.stableId, VN_TARGET_VOICE_VOLUME, 0, -6.0206f, retime ? 1 : 0);
        harkentest::EngineSession session(HostConfig());
        ASSERT_EQ(VN_OK, session.InitResult());
        ASSERT_NO_FATAL_FAILURE(host.ActivateAndPlay());
        ASSERT_NO_FATAL_FAILURE(host.Render(retime ? 170 : 186));
        ASSERT_EQ(VN_OK, Vn_SetValue(host.pack.variableId, 1));
        ASSERT_NO_FATAL_FAILURE(host.RenderTo(Frames(2)));
        const auto seam = host.Onset() + host.Audible();
        // The entry rule fades both children, including the first sample of A.
        if (retime) EXPECT_LT(seam, host.Onset() + rate);
        else EXPECT_EQ(host.Onset() + rate, FirstRight(host));
        EXPECT_EQ(seam + (fade ? 1 : 0), FirstRight(host));
        CheckSample(host, seam, 0, fade ? 0 : .125f);
        CheckSample(host, seam + Frames(.05), 0, .125f);
        EXPECT_NEAR(.125f, *std::max_element(host.right.begin(), host.right.end()), .00001f);
        ASSERT_NO_FATAL_FAILURE(host.CheckEnd(VN_ACTION_OUTCOME_SUCCEEDED));
    }
}

TEST(MusicQueueHost, RepeatedPitchWritesRetainTheArmedMiddleItemAtVoiceCapacity) {
    Host host;
    QueueScore score{host.pack};
    const auto a = score.Tone(1, .125f, 0);
    const auto b = score.Tone(.08, 0, .25f);
    score.Queue({a, b, score.Tone(.25, -.0625f, 0)});
    BindPitch(host.pack, a.stableId, 0, 1200);
    BindVoice(host.pack, b.stableId, VN_TARGET_VOICE_PITCH, 0, 1200, 1);
    auto config = HostConfig();
    config.maxVoices = 2;
    harkentest::EngineSession session(config);
    ASSERT_EQ(VN_OK, session.InitResult());
    ASSERT_NO_FATAL_FAILURE(host.ActivateAndPlay());
    ASSERT_NO_FATAL_FAILURE(host.Render(180));
    for (float value : {1.f, 0.f, 1.f}) {
        ASSERT_EQ(VN_OK, Vn_SetValue(host.pack.variableId, value));
        ASSERT_NO_FATAL_FAILURE(host.Render(1));
    }
    ASSERT_NO_FATAL_FAILURE(host.RenderTo(Frames(1.5)));
    const auto seam = FirstRight(host);
    ASSERT_LT(seam, host.Onset() + rate);
    CheckSample(host, seam - 1, .125f, 0);
    CheckSample(host, seam, 0, .25f);
    CheckSample(host, seam + Frames(.04) - 1, 0, .25f);
    CheckSample(host, seam + Frames(.04), -.0625f, 0);
    ASSERT_NO_FATAL_FAILURE(host.CheckEnd(VN_ACTION_OUTCOME_SUCCEEDED));
}

TEST(MusicQueueHost, LatePitchRampKeepsTheActualResamplerSeam) {
    for (float cents : {-1200.f, 1200.f}) {
        Host host;
        ConfigurePitch(host.pack, 0, cents, 50);
        harkentest::EngineSession session(HostConfig());
        ASSERT_EQ(VN_OK, session.InitResult());
        ASSERT_NO_FATAL_FAILURE(host.ActivateAndPlay());
        ASSERT_NO_FATAL_FAILURE(host.Render(184));
        ASSERT_EQ(VN_OK, Vn_SetValue(host.pack.variableId, 1));
        ASSERT_NO_FATAL_FAILURE(host.RenderTo(Frames(3.5)));
        EXPECT_EQ(host.Onset() + host.Audible(), FirstRight(host));
        if (cents < 0) EXPECT_GT(host.Audible(), rate);
        else EXPECT_LT(host.Audible(), rate);
        ASSERT_NO_FATAL_FAILURE(host.CheckEnd(VN_ACTION_OUTCOME_SUCCEEDED));
    }
}

TEST(MusicQueueHost, UnheardStreamChangesRateWithoutOpeningASecondDecoder) {
    for (bool fade : {false, true}) {
        Host host;
        QueueScore score{host.pack};
        const auto a = score.Tone(1, .125f, 0);
        const auto b = score.Tone(.5, 0, .25f);
        auto& queue = score.Queue({a, b});
        if (fade) {
            queue.rules = {0, 1};
            host.pack.music.rules.push_back({.stableRuleOrdinal = 0, .exitAt = m::ExitAt::ExitPoint,
                .fadeIn = {.enabled = 1, .durationNs = 50000000}});
            BindPitch(host.pack, a.stableId, 0, 1200);
        }
        BindVoice(host.pack, b.stableId, VN_TARGET_VOICE_PITCH, 0, 1200, fade ? 1 : 0);
        host.pack.additionalMedia.front().stream = true;
        PackBytes init{host.pack.init}, content{host.pack.content};
        auto config = HostConfig();
        config.maxStreams = 1;
        harkentest::EngineSession session(config);
        ASSERT_EQ(VN_OK, session.InitResult());
        ASSERT_TRUE(host.pack.Build());
        ASSERT_NO_FATAL_FAILURE(content.Locate(host.pack.additionalMedia.front().planar));
        ASSERT_NO_FATAL_FAILURE(ActivateFromBytes(host, init, content));
        ASSERT_NO_FATAL_FAILURE(host.Render(160));
        ASSERT_NO_FATAL_FAILURE(host.Render(26, true));
        ASSERT_EQ(1u, content.heads.load());
        ASSERT_EQ(VN_OK, Vn_SetValue(host.pack.variableId, 1));
        ASSERT_NO_FATAL_FAILURE(host.Render(80, true));
        EXPECT_EQ(1u, content.heads.load());
        const auto seam = host.Onset() + host.Audible();
        EXPECT_EQ(seam + (fade ? 1 : 0), FirstRight(host));
        CheckSample(host, seam + Frames(.25) - 1, 0, .25f);
        CheckSample(host, seam + Frames(.25), 0, 0);
        ASSERT_NO_FATAL_FAILURE(host.CheckEnd(VN_ACTION_OUTCOME_SUCCEEDED));
    }
}

TEST(MusicQueueHost, ABufferedSuccessorSurvivesItsStartMovingOutsideTheReadWindow) {
    struct Case { unsigned prebuffer; bool pending, workerFirst = false; };
    for (const auto& [prebuffer, pending, workerFirst] : {Case{100u, false}, {144u, false}, {145u, false},
                                                          {100u, true}, {100u, true, true}}) {
        SCOPED_TRACE(::testing::Message() << prebuffer << " pending " << pending << " worker " << workerFirst);
        Host host;
        QueueScore score{host.pack};
        const auto a = score.Tone(1, .125f, 0);
        const auto b = score.Tone(.25, 0, .25f);
        score.Queue({a, b});
        BindPitch(host.pack, a.stableId, 0, -1200);
        const bool reverse = pending || prebuffer != 100;
        if (reverse) BindVoice(host.pack, b.stableId, VN_TARGET_VOICE_PITCH, 0, -1200, 1);
        host.pack.additionalMedia.front().stream = true;
        PackBytes init{host.pack.init}, content{host.pack.content};
        auto config = HostConfig();
        config.maxStreams = 1;
        config.maxVoices = 2;
        config.prebufferMs = prebuffer;
        if (prebuffer == 144) config.scheduleHorizonFrames = 8192;
        harkentest::EngineSession session(config);
        ASSERT_EQ(VN_OK, session.InitResult());
        ASSERT_TRUE(host.pack.Build());
        ASSERT_NO_FATAL_FAILURE(content.Locate(host.pack.additionalMedia.front().planar));
        ASSERT_NO_FATAL_FAILURE(ActivateFromBytes(host, init, content));
        content.hold.store(pending);
        ASSERT_NO_FATAL_FAILURE(host.Render(156));
        ASSERT_NO_FATAL_FAILURE(host.Render(14, true));
        ASSERT_EQ(pending ? 0u : 1u, content.heads.load());
        ASSERT_EQ(pending, content.entered.load());
        // The entire successor fits in its ring. Delay either the first
        // read or any accidental second read across a queue replan.
        content.hold.store(true);
        ASSERT_EQ(VN_OK, Vn_SetValue(host.pack.variableId, 1));
        if (reverse) {
            for (unsigned i = 0; i < 10; ++i) {
                if (workerFirst && i == 6) {
                    // Let the worker install the newly buffered successor
                    // before the game thread publishes the pitch page.
                    {
                        std::lock_guard lock(harken::detail::TimelineControlMutex());
                        auto* engine = harken::detail::EngineForCurrentOperation();
                        ASSERT_NE(nullptr, engine);
                        ASSERT_EQ(VN_OK, engine->streams.SyncServe());
                    }
                    ASSERT_NO_FATAL_FAILURE(PullMusicWithoutUpdate(host, 1));
                    ASSERT_EQ(VN_OK, Vn_Update());
                } else {
                    ASSERT_NO_FATAL_FAILURE(host.Render(1, true));
                }
                if (pending && i == 5) content.hold.store(false);
                ASSERT_EQ(VN_OK, Vn_SetValue(host.pack.variableId, static_cast<float>(i % 2)));
            }
        }
        ASSERT_NO_FATAL_FAILURE(host.Render(54, true));
        content.hold.store(false);
        ASSERT_NO_FATAL_FAILURE(host.RenderTo(Frames(2)));
        EXPECT_EQ(pending, content.entered.load());
        EXPECT_FALSE(content.cancelled.load());
        EXPECT_EQ(1u, content.heads.load());
        const auto seam = host.Onset() + host.Audible();
        EXPECT_GT(seam, host.Onset() + rate);
        EXPECT_EQ(seam, FirstRight(host));
        // At half speed the last sample interpolates toward the end of A.
        CheckSample(host, seam - 2, .125f, 0);
        CheckSample(host, seam - 1, .0625f, 0);
        CheckSample(host, seam, 0, .25f);
        EXPECT_EQ(Frames(reverse ? .5 : .25), std::count_if(host.right.begin(), host.right.end(),
            [](float v) { return std::abs(v) > .00001f; }));
        ASSERT_NO_FATAL_FAILURE(host.CheckEnd(VN_ACTION_OUTCOME_SUCCEEDED));
    }
}

TEST(MusicQueueHost, PostponedStreamYieldsCapacityWithoutReadingTheHeadAgain) {
    struct Case { bool streamHit, pending, overlap, secondQueue = false, streamIntro = false; };
    constexpr Case cases[] = {
        {false, false, false}, {true, false, false}, {true, true, false},
        {false, false, true}, {true, false, true}, {false, true, true},
        {true, false, true, true}, {true, false, false, true},
        {false, false, true, true}, {true, false, true, true, true}
    };
    for (auto [streamHit, pending, overlap, secondQueue, streamIntro] : cases) {
        SCOPED_TRACE(::testing::Message() << streamHit << " pending " << pending << " overlap " << overlap
                                         << " queue " << secondQueue << " streamed intro " << streamIntro);
        Host host;
        QueueScore score{host.pack};
        const auto a = score.Tone(1, .125f, 0);
        const auto b = score.Tone(.25, 0, .25f);
        score.Queue({a, b});
        BindPitch(host.pack, a.stableId, 0, -1200);
        BindVoice(host.pack, b.stableId, VN_TARGET_VOICE_PITCH, 0, -1200, 1);
        host.pack.additionalMedia.front().stream = true;
        const auto hit = score.Tone(overlap ? .6 : .01, 0, -.0625f);
        host.pack.additionalMedia.back().stream = streamHit;
        auto target = hit;
        if (secondQueue) {
            score.Queue({score.Tone(.09, 0, 0), hit}, &target);
            host.pack.additionalMedia.back().stream = streamIntro;
            ASSERT_TRUE(host.pack.RefreshReferences());
            target = FindNode(host.pack.music.View(), target.stableId)->self;
        }
        const auto step = Fixture::Play(target);
        ActionProgramViewV1 action{};
        action.actionStableId = ObjectId(harkentest::packfoundation::kActionBase + 1);
        action.steps = &step;
        action.stepCount = action.expandedStepOccurrenceCount = action.expandedFiringCount = 1;
        action.programSemanticFingerprint = ComputeActionProgramFingerprintV1(action);
        PackBytes init{host.pack.init}, content{host.pack.content};
        auto config = HostConfig();
        config.maxStreams = streamIntro ? 2 : 1;
        config.maxVoices = streamIntro ? 4 : (streamHit || secondQueue ? 3 : 2);
        config.prebufferMs = 200;
        harkentest::EngineSession session(config);
        ASSERT_EQ(VN_OK, session.InitResult());
        ASSERT_TRUE(host.pack.Build(true, &action));
        ASSERT_NO_FATAL_FAILURE(content.Locate(host.pack.additionalMedia.front().planar));
        ASSERT_NO_FATAL_FAILURE(ActivateFromBytes(host, init, content));
        content.hold.store(pending);
        ASSERT_NO_FATAL_FAILURE(host.Render(126));
        ASSERT_NO_FATAL_FAILURE(host.Render(24, true));
        ASSERT_EQ(pending ? 0u : 1u, content.heads.load());
        ASSERT_EQ(VN_OK, Vn_SetValue(host.pack.variableId, 1));
        if (overlap) ASSERT_NO_FATAL_FAILURE(PullMusicWithoutUpdate(host, 3, false));
        ASSERT_NO_FATAL_FAILURE(host.Render(10, true));
        if (pending) ASSERT_TRUE(content.entered.load());
        if (pending && !overlap) {
            content.hold.store(false);
            ASSERT_NO_FATAL_FAILURE(host.Render(18, true));
            EXPECT_FALSE(content.cancelled.load());
        }
        VnPostActionDesc post{};
        post.structSize = sizeof(post);
        post.actionId = action.actionStableId;
        VnActionFiringHandle firing{};
        const auto expected = overlap && !secondQueue ? (streamHit ? VN_NO_STREAM : VN_NO_VOICE) : VN_OK;
        const auto posted = Vn_PostAction(&post, &firing);
        content.hold.store(false);
        ASSERT_EQ(expected, posted);
        ASSERT_NO_FATAL_FAILURE(host.Render(110, true));
        ASSERT_NO_FATAL_FAILURE(host.RenderTo(Frames(2)));
        EXPECT_EQ(1u, content.heads.load());
        const auto rejected = overlap && (!secondQueue || (streamHit && !streamIntro));
        // Count both tones independently, including their exact sum during overlap.
        constexpr float mixed = .25f - .0625f;
        EXPECT_EQ(rejected ? 0u : Frames(overlap ? .6 : .01),
            std::count_if(host.right.begin(), host.right.end(),
                [](float v) { return v == -.0625f || v == mixed; }));
        const auto seam = host.Onset() + host.Audible();
        // At half speed the final sample interpolates to silence.
        EXPECT_EQ(Frames(.5) - 1, std::count_if(host.right.begin(), host.right.end(),
            [](float v) { return v == .25f || v == mixed; }));
        CheckSample(host, seam, 0, overlap && !rejected ? mixed : .25f);
        CheckSample(host, seam + Frames(.5) - 1, 0, .125f);
        CheckSample(host, seam + Frames(.5), 0, 0);
        ASSERT_NO_FATAL_FAILURE(host.CheckEnd(VN_ACTION_OUTCOME_SUCCEEDED));
        if (secondQueue) {
            host.firing = firing;
            ASSERT_NO_FATAL_FAILURE(host.CheckEnd(rejected ? VN_ACTION_OUTCOME_FAILED : VN_ACTION_OUTCOME_SUCCEEDED));
        }
    }
}

enum class Handoff { Slow, Restore, Steady, FasterPulse, SlowerPulse, AdjacentTracks, BriefStall, Paused, SparseUpdates };
struct HandoffCase {
    unsigned delayMs = 0;
    Handoff mode = Handoff::Slow;
    bool streamNext = true, streamHit = false;
    unsigned clipTick = 0, clipTicks = 0, secondClipTicks = 0, voices = 8, streams = 8;
    bool rejected = false;
};

void CheckConcurrentHandoff(const HandoffCase& test) {
    SCOPED_TRACE(::testing::Message() << test.delayMs << "ms, mode " << static_cast<int>(test.mode)
        << ", next stream " << test.streamNext
        << ", hit stream " << test.streamHit << ", clip " << test.clipTick << "+" << test.clipTicks
        << ", slots " << test.voices << "/" << test.streams);
    Host host;
    QueueScore score{host.pack};
    const auto a = score.Tone(1, .125f, 0);
    const auto b = score.Tone(.25, 0, .25f);
    const bool retime = test.mode == Handoff::Slow || test.mode == Handoff::Restore;
    const bool pulse = test.mode == Handoff::FasterPulse || test.mode == Handoff::SlowerPulse;
    const bool adjacent = test.mode == Handoff::AdjacentTracks;
    if (adjacent) {
        auto& music = host.pack.music;
        music.tracks.push_back({m::absent, {0, 1}});
        music.clips.push_back({ObjectId(15811), 3, 5, 0, 0, 0, 1920, 480});
        const auto first = score.Node(QueueScore::Kind::Track, 0, {a});
        music.tracks.push_back({m::absent, {1, 1}});
        music.clips.push_back({ObjectId(15812), 3, 6, 0, 0, 0, 1921, 480});
        const auto second = score.Node(QueueScore::Kind::Track, 1, {b});
        music.segments.push_back({{0, 2440, 2440}, {}});
        score.Node(QueueScore::Kind::Segment, 0, {first, second}, true);
        std::sort(music.nodes.begin(), music.nodes.end(), [](const auto& x, const auto& y) {
            return x.self.stableId < y.self.stableId;
        });
    } else {
        score.Queue({a, b});
    }
    if (test.mode == Handoff::SparseUpdates) BindPitch(host.pack, a.stableId, 0, 1200);
    if (pulse) BindPitch(host.pack, a.stableId, 0, test.mode == Handoff::FasterPulse ? 1200 : -1200);
    if (retime) {
        BindPitch(host.pack, a.stableId, 0, -1200);
        BindVoice(host.pack, b.stableId, VN_TARGET_VOICE_PITCH, 0, -1200, 1);
    }
    host.pack.additionalMedia.front().stream = test.streamNext;
    auto target = score.Tone(test.clipTicks ? .5 : .01, 0, -.0625f);
    host.pack.additionalMedia.back().stream = test.streamHit;
    if (test.clipTicks) {
        auto& music = host.pack.music;
        music.tracks.push_back({m::absent, {0, 1}});
        music.clips.push_back({ObjectId(15810), 3, 5, 0, 0, 0, test.clipTick, test.clipTicks});
        const auto track = score.Node(QueueScore::Kind::Track, 0, {target});
        music.segments.push_back({{0, 1920, 1920}, {}});
        if (test.secondClipTicks) {
            music.tracks.push_back({m::absent, {1, 1}});
            music.clips.push_back({ObjectId(15811), 3, 6, 0, 0, 0, 200, test.secondClipTicks});
            const auto second = score.Node(QueueScore::Kind::Track, 1, {target});
            target = score.Node(QueueScore::Kind::Segment, 0, {track, second});
        } else {
            target = score.Node(QueueScore::Kind::Segment, 0, {track});
        }
        std::sort(music.nodes.begin(), music.nodes.end(), [](const auto& x, const auto& y) {
            return x.self.stableId < y.self.stableId;
        });
        ASSERT_TRUE(host.pack.RefreshReferences());
        target = FindNode(music.View(), target.stableId)->self;
    }
    const auto step = Fixture::Play(target, test.delayMs * 1000000ull);
    ActionProgramViewV1 action{};
    action.actionStableId = ObjectId(harkentest::packfoundation::kActionBase + 1);
    action.steps = &step;
    action.stepCount = action.expandedStepOccurrenceCount = action.expandedFiringCount = 1;
    action.directFeatureMask = action.transitiveFeatureMask = test.delayMs ? 1u : 0u;
    action.programSemanticFingerprint = ComputeActionProgramFingerprintV1(action);
    PackBytes init{host.pack.init}, content{host.pack.content};
    auto config = HostConfig();
    config.maxStreams = test.streams;
    config.maxVoices = test.voices;
    config.prebufferMs = 200;
    harkentest::EngineSession session(config);
    ASSERT_EQ(VN_OK, session.InitResult());
    ASSERT_TRUE(host.pack.Build(true, &action));
    if (test.streamNext) {
        ASSERT_NO_FATAL_FAILURE(content.Locate(host.pack.additionalMedia.front().planar));
    }
    ASSERT_NO_FATAL_FAILURE(ActivateFromBytes(host, init, content));
    if (retime) {
        ASSERT_NO_FATAL_FAILURE(host.Render(126));
        ASSERT_NO_FATAL_FAILURE(host.Render(24, true));
        ASSERT_EQ(1u, content.heads.load());
        ASSERT_EQ(VN_OK, Vn_SetValue(host.pack.variableId, 1));
        ASSERT_NO_FATAL_FAILURE(host.Render(10, true));
    } else {
        ASSERT_NO_FATAL_FAILURE(host.Render(68));
    }
    const auto control = [&](VnMusicActionCommand command) {
        VnMusicActionControlV1 request{};
        request.structSize = sizeof(request);
        request.firing = host.firing;
        request.command = command;
        VnMusicActionStatusV1 status{sizeof(status)};
        return Vn_ControlMusicAction(&request, &status);
    };
    if (test.mode == Handoff::Paused) {
        ASSERT_EQ(VN_OK, control(VN_MUSIC_ACTION_PAUSE));
        ASSERT_NO_FATAL_FAILURE(host.Render(10));
    }
    VnPostActionDesc post{};
    post.structSize = sizeof(post);
    post.actionId = action.actionStableId;
    VnActionFiringHandle firing{};
    ASSERT_EQ(VN_OK, Vn_PostAction(&post, &firing));
    const auto posted = host.pcm.size();
    const auto lead = session.Engine()->timelinePool.PublishLeadQuanta();
    VnActionFiringHandle secondHit{};
    if (test.mode == Handoff::SparseUpdates) {
        // The music handoff and the short Action can both retire between updates.
        for (unsigned i = 1; i <= 155; ++i) {
            ASSERT_NO_FATAL_FAILURE(PullMusicWithoutUpdate(host, 1, false));
            if (i % 5 == 0) ASSERT_EQ(VN_OK, Vn_Update());
            if (i == 19 || i == 28) ASSERT_EQ(VN_OK, Vn_SetValue(host.pack.variableId, i == 19 ? 1 : 0));
        }
    } else if (test.mode == Handoff::BriefStall) {
        // The later request must not hide the first hit's pending page.
        ASSERT_NO_FATAL_FAILURE(host.Render(10));
        ASSERT_EQ(VN_OK, Vn_PostAction(&post, &secondHit));
        ASSERT_NO_FATAL_FAILURE(host.Render(test.delayMs * rate / 1000 / block - 10));
        ASSERT_NO_FATAL_FAILURE(PullMusicWithoutUpdate(host, lead + 1));
        ASSERT_EQ(VN_OK, Vn_Update());
    } else if (test.mode == Handoff::Paused) {
        ASSERT_NO_FATAL_FAILURE(host.Render(19));
        ASSERT_EQ(VN_OK, control(VN_MUSIC_ACTION_RESUME));
    } else if (pulse) {
        ASSERT_NO_FATAL_FAILURE(host.Render(19));
        ASSERT_EQ(VN_OK, Vn_SetValue(host.pack.variableId, 1));
        ASSERT_NO_FATAL_FAILURE(host.Render(9));
        ASSERT_EQ(VN_OK, Vn_SetValue(host.pack.variableId, 0));
    } else if (test.mode == Handoff::Restore) {
        ASSERT_NO_FATAL_FAILURE(host.Render(4, true));
        ASSERT_EQ(VN_OK, Vn_SetValue(host.pack.variableId, 0));
    }
    ASSERT_NO_FATAL_FAILURE(host.Render(retime ? 110 : 150, test.streamHit || test.streamNext));
    ASSERT_NO_FATAL_FAILURE(host.RenderTo(Frames(2.25)));
    if (test.streamNext) EXPECT_EQ(1u, content.heads.load());
    const auto hit = std::count_if(host.right.begin(), host.right.end(),
        [](float v) { return v == -.0625f || v == .1875f; });
    const auto expectedHit = test.clipTicks ? 25u * (test.clipTicks + test.secondClipTicks) : Frames(.01);
    const auto beforeFailure = test.secondClipTicks ? 25u * test.clipTicks : 0u;
    EXPECT_EQ(test.rejected ? beforeFailure : expectedHit * (secondHit ? 2 : 1), hit);
    if (test.delayMs) {
        const auto start = std::find_if(host.right.begin(), host.right.end(),
            [](float v) { return v == -.0625f || v == .1875f; });
        EXPECT_EQ(posted + lead * block + test.delayMs * rate / 1000, start - host.right.begin());
    }
    if (test.mode == Handoff::FasterPulse) EXPECT_EQ(Frames(1) - 9 * block, host.Audible());
    if (test.mode == Handoff::SlowerPulse) EXPECT_EQ(Frames(1) + 9 * block / 2, host.Audible());
    if (test.mode == Handoff::Restore) EXPECT_EQ(Frames(1) + 14 * block / 2, host.Audible());
    if (adjacent) EXPECT_EQ(Frames(.25), host.Audible());
    const auto length = test.mode == Handoff::Slow ? Frames(.5) : Frames(.25);
    const auto pause = test.mode == Handoff::Paused ? 29 * block : 0;
    const auto seam = host.Onset() + (adjacent ? 25 : host.Audible() + pause);
    ASSERT_LT(seam + length, host.right.size());
    EXPECT_EQ(length, std::count_if(host.right.begin(), host.right.end(), [](float v) { return v > .01f; }));
    EXPECT_TRUE(std::all_of(host.right.begin() + seam, host.right.begin() + seam + length,
        [](float v) { return v > .01f; }));
    ASSERT_NO_FATAL_FAILURE(host.CheckEnd(VN_ACTION_OUTCOME_SUCCEEDED));
    if (test.rejected) {
        VnActionFiringInfo info{sizeof(info)};
        ASSERT_EQ(VN_OK, Vn_QueryActionFiring(firing, &info));
        EXPECT_EQ(VN_ACTION_TERMINAL_CAPACITY, info.terminalReason);
        VnActionStepResult result{sizeof(result)};
        ASSERT_EQ(VN_OK, Vn_QueryActionStep(firing, 0, &result));
        EXPECT_EQ(VN_NO_STREAM, result.result);
    }
    host.firing = firing;
    ASSERT_NO_FATAL_FAILURE(host.CheckEnd(test.rejected ? VN_ACTION_OUTCOME_FAILED : VN_ACTION_OUTCOME_SUCCEEDED));
    if (secondHit) {
        host.firing = secondHit;
        ASSERT_NO_FATAL_FAILURE(host.CheckEnd(VN_ACTION_OUTCOME_SUCCEEDED));
    }
    EXPECT_EQ(test.voices, session.Engine()->voices.AvailableSlotCount());
    // Firing completion must release every active reader. Detachment
    // runs on the media worker, independently of the last host pull.
    auto& streams = session.Engine()->streams;
    EXPECT_EQ(test.streams, streams.FreeOrRetiringSlotCount());
    ASSERT_EQ(VN_OK, streams.SyncServe());
    EXPECT_EQ(test.streams, streams.FreeSlotCount());
}

TEST(MusicQueueHost, DelayedActionsCannotPublishPastAnUnarmedSuccessor) {
    CheckConcurrentHandoff({.delayMs = 336});
    CheckConcurrentHandoff({.delayMs = 337});
    CheckConcurrentHandoff({.delayMs = 900, .streamHit = true});
    for (bool stream : {false, true})
        CheckConcurrentHandoff({.delayMs = 800, .mode = Handoff::Steady, .streamNext = stream});
}

TEST(MusicQueueHost, DelayedActionsKeepPitchWritesAndAdjacentTracksOnTime) {
    CheckConcurrentHandoff({.delayMs = 599, .mode = Handoff::SparseUpdates, .streamNext = false});
    CheckConcurrentHandoff({.delayMs = 200, .mode = Handoff::BriefStall, .streamNext = false});
    CheckConcurrentHandoff({.delayMs = 720, .mode = Handoff::Paused, .streamNext = false});
    for (auto mode : {Handoff::FasterPulse, Handoff::SlowerPulse, Handoff::AdjacentTracks})
        CheckConcurrentHandoff({.delayMs = 800, .mode = mode});
}

TEST(MusicQueueHost, RestoringPitchKeepsTheGapAvailableToOtherClips) {
    CheckConcurrentHandoff({.mode = Handoff::Restore, .clipTick = 96, .clipTicks = 24,
        .voices = 2, .streams = 1});
    for (auto slots : {1u, 2u})
        CheckConcurrentHandoff({.mode = Handoff::Restore, .streamHit = true, .clipTick = 96, .clipTicks = 24,
            .secondClipTicks = 720, .streams = slots, .rejected = slots == 1});
}

TEST(MusicQueueHost, ConcurrentClipsUseTheirCropAndOnlyClaimNewDecodersOnce) {
    for (auto offset : {0u, 192u}) {
        CheckConcurrentHandoff({.clipTick = offset, .clipTicks = 24, .voices = 2});
        CheckConcurrentHandoff({.streamHit = true, .clipTick = offset, .clipTicks = 24, .streams = 1});
        CheckConcurrentHandoff({.streamHit = true, .clipTick = offset, .clipTicks = 960, .streams = 2});
        CheckConcurrentHandoff({.streamHit = true, .clipTick = offset, .clipTicks = 960,
            .streams = 1, .rejected = true});
    }
}

TEST(MusicQueueHost, StreamingLookaheadLeavesRoomForTheNextSerialVoice) {
    Host host;
    QueueScore score{host.pack};
    score.Queue({score.Tone(1, .125f, 0), score.Tone(.05, 0, .25f), score.Tone(.025, -.0625f, 0)});
    host.pack.additionalMedia.front().stream = true;
    PackBytes init{host.pack.init}, content{host.pack.content};
    auto config = HostConfig();
    config.maxStreams = 1;
    config.maxVoices = 2;
    harkentest::EngineSession session(config);
    ASSERT_EQ(VN_OK, session.InitResult());
    ASSERT_TRUE(host.pack.Build());
    ASSERT_NO_FATAL_FAILURE(content.Locate(host.pack.additionalMedia.front().planar));
    ASSERT_NO_FATAL_FAILURE(ActivateFromBytes(host, init, content));
    ASSERT_NO_FATAL_FAILURE(host.Render(156));
    ASSERT_NO_FATAL_FAILURE(host.Render(68, true));
    ASSERT_NO_FATAL_FAILURE(host.RenderTo(Frames(1.5)));
    EXPECT_EQ(1u, content.heads.load());
    const auto seam = host.Onset() + rate;
    CheckSample(host, seam - 1, .125f, 0);
    CheckSample(host, seam, 0, .25f);
    CheckSample(host, seam + Frames(.05) - 1, 0, .25f);
    CheckSample(host, seam + Frames(.05), -.0625f, 0);
    ASSERT_NO_FATAL_FAILURE(host.CheckEnd(VN_ACTION_OUTCOME_SUCCEEDED));
}

TEST(MusicQueueHost, StreamedSuccessorTracksPitchPlacementBetweenGameUpdates) {
    Host host;
    QueueScore score{host.pack};
    score.Queue({score.Tone(.16, .125f, 0), score.Tone(.08, 0, .25f), score.Tone(.065, -.125f, 0)});
    host.pack.additionalMedia.front().stream = true;
    BindPitch(host.pack, host.pack.soundId, 0, 1200);
    PackBytes init{host.pack.init}, content{host.pack.content};
    harkentest::EngineSession session(HostConfig());
    ASSERT_EQ(VN_OK, session.InitResult());
    ASSERT_TRUE(host.pack.Build());
    ASSERT_NO_FATAL_FAILURE(ActivateFromBytes(host, init, content));

    // Write midway between updates. The command frontier can postpone
    // placement, so the rendered samples define the actual handoff.
    for (unsigned i = 0; i < 48; ++i) {
        if (i == 14) ASSERT_EQ(VN_OK, Vn_SetValue(host.pack.variableId, 1));
        ASSERT_NO_FATAL_FAILURE(PullMusicWithoutUpdate(host, 1));
        if (i % 4 == 3) ASSERT_EQ(VN_OK, Vn_Update());
    }
    ASSERT_NO_FATAL_FAILURE(host.RenderTo(Frames(.5)));
    const auto first = host.Onset();
    const auto seam = FirstRight(host);
    ASSERT_GT(seam, first + Frames(.08));
    ASSERT_LT(seam, first + Frames(.16));
    EXPECT_EQ(seam - first, std::count(host.pcm.begin(), host.pcm.end(), .125f));
    EXPECT_EQ(Frames(.08), std::count(host.right.begin(), host.right.end(), .25f));
    CheckSample(host, seam + Frames(.08), -.125f, 0);
    ASSERT_NO_FATAL_FAILURE(host.CheckEnd(VN_ACTION_OUTCOME_SUCCEEDED));
}

TEST(MusicQueueHost, RestoringPitchBeforeAStreamedHandoffPlaysTheTailOfTheSource) {
    Host host;
    QueueScore score{host.pack};
    score.Queue({score.Tone(.16, .125f, 0), score.Tone(.08, 0, .25f), score.Tone(.065, -.125f, 0)});
    for (auto& media : host.pack.additionalMedia) media.stream = true;
    // Encode the source position. A gapless handoff can still clip the
    // outgoing row if the second pitch cut is lost during a decoder retry.
    const auto frames = Frames(.16);
    for (unsigned i = 0; i < frames; ++i) host.pack.samples[i] += static_cast<float>(i) / 65536.f;
    BindPitch(host.pack, host.pack.soundId, 0, 1200);
    PackBytes init{host.pack.init}, content{host.pack.content};
    harkentest::EngineSession session(HostConfig());
    ASSERT_EQ(VN_OK, session.InitResult());
    ASSERT_TRUE(host.pack.Build());
    ASSERT_NO_FATAL_FAILURE(ActivateFromBytes(host, init, content));
    for (unsigned i = 0; i < 48; ++i) {
        if (i == 12 || i == 19) ASSERT_EQ(VN_OK, Vn_SetValue(host.pack.variableId, i == 12 ? 1.f : 0.f));
        ASSERT_NO_FATAL_FAILURE(PullMusicWithoutUpdate(host, 1));
        if (i % 3 == 2) ASSERT_EQ(VN_OK, Vn_Update());
    }
    ASSERT_NO_FATAL_FAILURE(host.RenderTo(Frames(.5)));
    const auto seam = FirstRight(host);
    ASSERT_GT(seam, host.Onset());
    ASSERT_LT(seam, host.pcm.size());
    // At 1x or 2x the last rendered sample must be one of the final two.
    const auto position = (host.pcm[seam - 1] - .125f) * 65536.f;
    EXPECT_GE(position, frames - 2);
    EXPECT_LT(position, frames);
    EXPECT_EQ(Frames(.08), std::count(host.right.begin(), host.right.end(), .25f));
    CheckSample(host, seam + Frames(.08), -.125f, 0);
    ASSERT_NO_FATAL_FAILURE(host.CheckEnd(VN_ACTION_OUTCOME_SUCCEEDED));
}

TEST(MusicQueueHost, CoveredStreamCanJoinInsideThePublicationLead) {
    Host host;
    QueueScore score{host.pack};
    constexpr unsigned first = 38 * block + block / 2;
    score.Queue({score.Tone(double(first) / rate, .125f, 0), score.Tone(.05, 0, .25f)});
    host.pack.additionalMedia.front().stream = true;
    PackBytes init{host.pack.init}, content{host.pack.content};
    auto config = HostConfig();
    config.prebufferMs = 90;
    config.scheduleLeadBlocks = 4;
    harkentest::EngineSession session(config);
    ASSERT_EQ(VN_OK, session.InitResult());
    auto* engine = session.Engine();
    ASSERT_TRUE(host.pack.Build());
    ASSERT_NO_FATAL_FAILURE(content.Locate(host.pack.additionalMedia.front().planar));
    ASSERT_NO_FATAL_FAILURE(ActivateFromBytes(host, init, content, &content));
    ASSERT_NO_FATAL_FAILURE(host.Render(36));
    const auto wait = [](auto ready) {
        const auto limit = std::chrono::steady_clock::now() + std::chrono::seconds(2);
        while (!ready() && std::chrono::steady_clock::now() < limit)
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        return ready();
    };
    ASSERT_TRUE(wait([&] { return content.entered.load(); }));
    // Hold the timeline on the caller so the next Update is the first
    // chance to observe the completed read. The seam is then 3.5 blocks away.
    engine->streams.WatchPreparation();
    content.hold.store(false);
    ASSERT_TRUE(wait([&] { return engine->streams.PreparationAdvanced(); }));
    ASSERT_NO_FATAL_FAILURE(PullAndUpdate(host, 3 * block));
    ASSERT_NO_FATAL_FAILURE(host.Render(32));
    ASSERT_EQ(4u * block, host.Onset());
    EXPECT_EQ(host.Onset() + first, FirstRight(host));
    EXPECT_EQ(Frames(.05), std::count(host.right.begin(), host.right.end(), .25f));
    ASSERT_NO_FATAL_FAILURE(host.CheckEnd(VN_ACTION_OUTCOME_SUCCEEDED));
}

TEST(MusicQueueHost, PitchChangeReusesBothBufferedSuccessors) {
    constexpr unsigned middle = block + 3;
    for (unsigned monitored : {0u, 1u}) {
        SCOPED_TRACE(monitored);
        Host host;
        QueueScore score{host.pack};
        score.Queue({score.Tone(.3, .125f, 0), score.Tone(double(middle) / rate, 0, .25f),
                     score.Tone(.065, -.125f, 0)});
        for (auto& media : host.pack.additionalMedia) media.stream = true;
        BindPitch(host.pack, host.pack.soundId, 0, 1200);
        PackBytes init{host.pack.init}, content{host.pack.content};
        auto config = HostConfig();
        config.prebufferMs = 190;
        harkentest::EngineSession session(config);
        ASSERT_EQ(VN_OK, session.InitResult());
        ASSERT_TRUE(host.pack.Build());
        ASSERT_NO_FATAL_FAILURE(content.Locate(host.pack.additionalMedia[monitored].planar));
        ASSERT_NO_FATAL_FAILURE(ActivateFromBytes(host, init, content));
        // Both short streams fit in the lookahead. Only their start frames move.
        ASSERT_NO_FATAL_FAILURE(host.Render(28, true));
        ASSERT_EQ(1u, content.heads.load());
        ASSERT_EQ(VN_OK, Vn_SetValue(host.pack.variableId, 1));
        ASSERT_NO_FATAL_FAILURE(host.Render(52, true));
        EXPECT_EQ(1u, content.heads.load());
        const auto seam = FirstRight(host);
        EXPECT_LT(seam, host.Onset() + Frames(.3));
        EXPECT_EQ(seam - host.Onset(), std::count(host.pcm.begin(), host.pcm.end(), .125f));
        EXPECT_EQ(middle, std::count(host.right.begin(), host.right.end(), .25f));
        CheckSample(host, seam + middle, -.125f, 0);
        EXPECT_EQ(Frames(.065), std::count(host.pcm.begin(), host.pcm.end(), -.125f));
        ASSERT_NO_FATAL_FAILURE(host.CheckEnd(VN_ACTION_OUTCOME_SUCCEEDED));
    }
}

TEST(MusicQueueHost, ADelayedThirdRowCannotBlockThePitchAdjustedSecondRow) {
    for (auto [streamed, live] : {std::pair{false, false}, {true, false}, {true, true}}) {
        SCOPED_TRACE(::testing::Message() << "streamed=" << streamed << " live=" << live);
        Host host;
        ScoreBuilder score{host.pack};
        const auto queue = score.Group({score.Sound(.3, .125f, 0), score.Sound(.1, 0, .25f),
                                        score.Sound(.065, -.125f, 0)}, {}, {});
        host.pack.rootId = (live ? score.Group({queue}, host.pack.variableId, {}) : queue).stableId;
        host.pack.additionalMedia.front().stream = streamed;
        host.pack.additionalMedia.back().stream = true;
        // Keep the live selector unchanged while A's pitch changes.
        BindPitch(host.pack, host.pack.soundId, 0, 1200, 0, score.inner);
        PackBytes init{host.pack.init}, content{host.pack.content};
        auto config = HostConfig();
        config.prebufferMs = 190;
        harkentest::EngineSession session(config);
        ASSERT_EQ(VN_OK, session.InitResult());
        ASSERT_TRUE(host.pack.Build());
        ASSERT_NO_FATAL_FAILURE(content.Locate(host.pack.additionalMedia.back().planar));
        ASSERT_NO_FATAL_FAILURE(ActivateFromBytes(host, init, content, &content));
        // Only C is blocked. Moving the A/B seam must not make B wait for C.
        ASSERT_NO_FATAL_FAILURE(host.Render(20, true));
        ASSERT_EQ(VN_OK, Vn_SetValue(score.inner, 1));
        ASSERT_NO_FATAL_FAILURE(host.Render(58, true));
        content.hold.store(false);
        ASSERT_TRUE(content.entered.load());
        ASSERT_NO_FATAL_FAILURE(host.Render(24, true));

        const auto first = host.Onset();
        const auto seam = FirstRight(host);
        EXPECT_GT(seam, first + Frames(.15));
        EXPECT_LT(seam, first + Frames(.3));
        EXPECT_EQ(seam - first, std::count(host.pcm.begin(), host.pcm.end(), .125f));
        EXPECT_EQ(Frames(.1), std::count(host.right.begin(), host.right.end(), .25f));
        const auto second = host.right.begin() + seam;
        const auto end = std::find_if(second, host.right.end(), [](float s) { return s != .25f; });
        EXPECT_EQ(Frames(.1), end - second);
        EXPECT_TRUE(std::none_of(host.pcm.begin(), host.pcm.end(), [](float s) { return s < 0; }));
        VnActionFiringInfo info{sizeof(info)};
        ASSERT_EQ(VN_OK, Vn_QueryActionFiring(host.firing, &info));
        EXPECT_EQ(VN_ACTION_TERMINAL_DEADLINE, info.terminalReason);
        ASSERT_NO_FATAL_FAILURE(host.CheckEnd(VN_ACTION_OUTCOME_FAILED));
    }
}

TEST(MusicQueueHost, ARefusedPrefixKeepsItsReadAndPitchSeamForTheRetry) {
    std::size_t expected = 0;
    // The run without a refusal shows that the first update after the pitch
    // change does try the prefix, and where the moved seam belongs.
    for (unsigned refusals : {0u, 6u}) {
        SCOPED_TRACE(refusals);
        Host host;
        ScoreBuilder score{host.pack};
        // B is already published when the pitch changes. The boundary moves it
        // with A, and without one it would be built a second time. C is new in
        // the same prefix, and D waits for its read.
        host.pack.rootId = score.Group({score.Sound(.3, .125f, 0), score.Sound(.04, 0, .25f),
                                        score.Sound(.03, .5f, 0), score.Sound(.065, -.125f, 0)}, {}, {}).stableId;
        host.pack.additionalMedia.back().stream = true;
        BindPitch(host.pack, host.pack.soundId, 0, 1200, 0, score.inner);
        PackBytes init{host.pack.init}, content{host.pack.content};
        auto config = HostConfig();
        config.prebufferMs = 190;
        harkentest::EngineSession session(config);
        ASSERT_EQ(VN_OK, session.InitResult());
        ASSERT_TRUE(host.pack.Build());
        ASSERT_NO_FATAL_FAILURE(content.Locate(host.pack.additionalMedia.back().planar));
        ASSERT_NO_FATAL_FAILURE(ActivateFromBytes(host, init, content, &content));
        ASSERT_NO_FATAL_FAILURE(host.Render(20, true));
        auto& tree = *session.Engine()->musicSession->trees.front();
        ASSERT_EQ(2u, tree.leaves.size());

        const auto ordinal = tree.nextOrdinal;
        // Without a free ordinal C is refused, and the whole prefix with it.
        if (refusals) tree.nextOrdinal = UINT32_MAX;
        ASSERT_EQ(VN_OK, Vn_SetValue(score.inner, 1));
        const auto reading = [&]() -> const void* {
            for (const auto& item : tree.proposal->media)
                if (item.reservation) return item.reservation.get();
            return nullptr;
        };
        const void* read = nullptr;
        for (unsigned i = 0; i < refusals; ++i) {
            ASSERT_NO_FATAL_FAILURE(host.Render(1, true));
            ASSERT_NE(nullptr, tree.proposal);
            ASSERT_FALSE(tree.proposal->write);
            ASSERT_FALSE(tree.proposal->hasPrefix);
            ASSERT_EQ(2u, tree.leaves.size());
            EXPECT_EQ(1u, tree.proposal->pitchBoundaries.size());
            ASSERT_NE(nullptr, reading());
            if (i) EXPECT_EQ(read, reading());
            read = reading();
        }
        if (refusals) tree.nextOrdinal = ordinal;
        ASSERT_NO_FATAL_FAILURE(host.Render(1, true));
        ASSERT_NE(nullptr, tree.proposal);
        EXPECT_TRUE(tree.proposal->hasPrefix);
        EXPECT_TRUE(tree.proposal->pitchBoundaries.empty());
        EXPECT_EQ(3u, tree.leaves.size());
        EXPECT_NE(nullptr, reading());
        if (refusals) EXPECT_EQ(read, reading());

        content.hold.store(false);
        ASSERT_NO_FATAL_FAILURE(host.Render(60, true));
        const auto seam = FirstRight(host);
        EXPECT_LT(seam, host.Onset() + Frames(.3));
        if (refusals) EXPECT_EQ(expected, seam);
        expected = seam;
        CheckSample(host, seam - 1, .125f, 0);
        CheckSample(host, seam + Frames(.04) - 1, 0, .25f);
        CheckSample(host, seam + Frames(.04), .5f, 0);
        CheckSample(host, seam + Frames(.07) - 1, .5f, 0);
        CheckSample(host, seam + Frames(.07), -.125f, 0);
        ASSERT_NO_FATAL_FAILURE(host.CheckEnd(VN_ACTION_OUTCOME_SUCCEEDED));
    }
}

TEST(MusicQueueHost, WaitingLiveSwitchFollowsPitchAndCutsOnlyAtTheNextExit) {
    for (unsigned release : {0u, 30u, 47u}) {
        SCOPED_TRACE(release);
        Host host;
        ScoreBuilder score{host.pack};
        const auto queue = score.Group({score.Sound(.3, .125f, 0), score.Sound(.1, 0, .25f),
                                        score.Sound(.065, -.125f, 0)}, {}, {});
        const auto target = score.Sound(.09, 0, -.375f);
        host.pack.rootId = score.Group({queue, target}, host.pack.variableId, {}).stableId;
        host.pack.additionalMedia.back().stream = true;
        BindPitch(host.pack, host.pack.soundId, 0, 1200, 0, score.inner);
        PackBytes init{host.pack.init}, content{host.pack.content};
        auto config = HostConfig();
        config.prebufferMs = 190;
        harkentest::EngineSession session(config);
        ASSERT_EQ(VN_OK, session.InitResult());
        ASSERT_TRUE(host.pack.Build());
        ASSERT_NO_FATAL_FAILURE(content.Locate(host.pack.additionalMedia.back().planar));
        ASSERT_NO_FATAL_FAILURE(ActivateFromBytes(host, init, content, release ? &content : nullptr));
        ASSERT_NO_FATAL_FAILURE(host.Render(20, true));
        ASSERT_EQ(VN_OK, Vn_SetValue(score.inner, 1));
        ASSERT_EQ(VN_OK, Vn_SetValue(host.pack.variableId, 1));
        if (release == 30) {
            // Move the same exit twice while the target's read is in flight.
            ASSERT_NO_FATAL_FAILURE(host.Render(3, true));
            ASSERT_EQ(VN_OK, Vn_SetValue(score.inner, 0));
            ASSERT_NO_FATAL_FAILURE(host.Render(3, true));
            ASSERT_EQ(VN_OK, Vn_SetValue(score.inner, 1));
            ASSERT_NO_FATAL_FAILURE(host.Render(4, true));
        } else if (release) {
            ASSERT_NO_FATAL_FAILURE(host.Render(release - 20, true));
        }
        if (release) {
            content.hold.store(false);
            ASSERT_TRUE(content.entered.load());
        }
        ASSERT_NO_FATAL_FAILURE(host.Render(104 - std::max(20u, release), true));

        // A ready target enters at A's new exit. A waiting target lets
        // B run in full and replaces C, which must never start.
        const auto seam = FirstRight(host);
        const auto start = seam + (release == 47 ? Frames(.1) : 0);
        ASSERT_LT(start + Frames(.09), host.pcm.size());
        EXPECT_LT(seam, host.Onset() + Frames(.3));
        EXPECT_EQ(seam - host.Onset(), std::count(host.pcm.begin(), host.pcm.end(), .125f));
        EXPECT_TRUE(std::all_of(host.pcm.begin() + seam, host.pcm.end(), [](float x) { return x == 0; }));
        EXPECT_TRUE(std::all_of(host.right.begin() + seam, host.right.begin() + start,
                                [](float x) { return x == .25f; }));
        EXPECT_TRUE(std::all_of(host.right.begin() + start, host.right.begin() + start + Frames(.09),
                                [](float x) { return x == -.375f; }));
        EXPECT_TRUE(std::all_of(host.right.begin() + start + Frames(.09), host.right.end(),
                                [](float x) { return x == 0; }));
        ASSERT_NO_FATAL_FAILURE(host.Stop());
    }
}

TEST(MusicQueueHost, LateStreamReadKeepsThePlayingRowsPitchClock) {
    Host host;
    QueueScore score{host.pack};
    score.Queue({score.Tone(.16, .125f, 0), score.Tone(.08, 0, .25f), score.Tone(.065, -.125f, 0)});
    host.pack.streamed = host.pack.additionalMedia.front().stream = true;
    BindPitch(host.pack, host.pack.soundId, 0, 1200);
    PackBytes init{host.pack.init}, content{host.pack.content};
    auto config = HostConfig();
    config.prebufferMs = 115;
    harkentest::EngineSession session(config);
    ASSERT_EQ(VN_OK, session.InitResult());
    ASSERT_TRUE(host.pack.Build());
    ASSERT_NO_FATAL_FAILURE(content.Locate(host.pack.additionalMedia.front().planar));
    ASSERT_NO_FATAL_FAILURE(ActivateFromBytes(host, init, content, &content));
    // Keep B's read pending while A starts, then let the queue extend
    // before changing A's pitch. The extension must retain A's receipt.
    // A cold async start has no fixed onset. Keep the initial nine
    // blocks, then wait for audible A before releasing the read barrier.
    for (unsigned i = 0; i < 12 && (i < 3 || !host.Audible()); ++i) {
        ASSERT_NO_FATAL_FAILURE(PullMusicWithoutUpdate(host, 3));
        ASSERT_EQ(VN_OK, Vn_Update());
    }
    content.hold.store(false);
    ASSERT_TRUE(content.entered.load());
    ASSERT_GT(host.Audible(), 0u);
    ASSERT_NO_FATAL_FAILURE(host.Render(5, true));
    ASSERT_EQ(VN_OK, Vn_SetValue(host.pack.variableId, 1));
    ASSERT_NO_FATAL_FAILURE(host.Render(32, true));
    ASSERT_NO_FATAL_FAILURE(host.RenderTo(Frames(.5)));
    const auto first = host.Onset();
    const auto seam = FirstRight(host);
    ASSERT_LT(seam, first + Frames(.16));
    EXPECT_EQ(seam - first, std::count(host.pcm.begin(), host.pcm.end(), .125f));
    EXPECT_EQ(Frames(.08), std::count(host.right.begin(), host.right.end(), .25f));
    CheckSample(host, seam + Frames(.08), -.125f, 0);
    ASSERT_NO_FATAL_FAILURE(host.CheckEnd(VN_ACTION_OUTCOME_SUCCEEDED));
}

TEST(MusicQueueHost, LatePitchChangeReusesTheUnheardStreamAtTheNewSeam) {
    for (float cents : {1200.f, -1200.f}) {
        SCOPED_TRACE(cents);
        Host host;
        QueueScore score{host.pack};
        score.Queue({score.Tone(1, .125f, 0), score.Tone(.5, 0, .25f)});
        host.pack.additionalMedia.front().stream = true;
        BindPitch(host.pack, host.pack.soundId, 0, cents);
        PackBytes init{host.pack.init}, content{host.pack.content};
        harkentest::EngineSession session(HostConfig());
        ASSERT_EQ(VN_OK, session.InitResult());
        auto* engine = harken::detail::ActiveEngine();
        ASSERT_NE(nullptr, engine);
        ASSERT_TRUE(host.pack.Build());
        ASSERT_NO_FATAL_FAILURE(content.Locate(host.pack.additionalMedia.front().planar));
        ASSERT_NO_FATAL_FAILURE(ActivateFromBytes(host, init, content));
        ASSERT_NO_FATAL_FAILURE(host.Render(160));
        ASSERT_NO_FATAL_FAILURE(host.Render(20, true));
        ASSERT_EQ(VN_OK, Vn_SetValue(host.pack.variableId, 1));
        ASSERT_NO_FATAL_FAILURE(PullMusicWithoutUpdate(host, engine->timelinePool.PublishLeadQuanta() + 1));
        ASSERT_NO_FATAL_FAILURE(host.Render(144, true));
        const auto seam = FirstRight(host);
        EXPECT_EQ(host.Onset() + host.Audible(), seam);
        if (cents > 0) EXPECT_LT(host.Audible(), rate);
        else EXPECT_GT(host.Audible(), rate);
        EXPECT_EQ(Frames(.5), std::count_if(host.right.begin(), host.right.end(),
            [](float v) { return std::abs(v) > .00001f; }));
        ASSERT_NO_FATAL_FAILURE(host.CheckEnd(VN_ACTION_OUTCOME_SUCCEEDED));
    }
}

TEST(MusicQueueHost, PitchChangeInsidePublicationLeadKeepsTheSeam) {
    for (float cents : {1200.f, -1200.f}) {
        SCOPED_TRACE(cents);
        Host host;
        ConfigurePitch(host.pack, 0, cents);
        harkentest::EngineSession session(HostConfig());
        ASSERT_EQ(VN_OK, session.InitResult());
        ASSERT_NO_FATAL_FAILURE(host.ActivateAndPlay());
        ASSERT_NO_FATAL_FAILURE(host.Render(186));
        ASSERT_EQ(VN_OK, Vn_SetValue(host.pack.variableId, 1));
        ASSERT_NO_FATAL_FAILURE(host.RenderTo(Frames(3.5)));
        const auto original = host.Onset() + rate;
        const auto seam = FirstRight(host);
        EXPECT_EQ(host.Onset() + host.Audible(), seam);
        if (cents > 0) EXPECT_LT(seam, original);
        else EXPECT_GT(seam, original);
        ASSERT_NO_FATAL_FAILURE(host.CheckEnd(VN_ACTION_OUTCOME_SUCCEEDED));
    }
}

TEST(MusicQueueHost, PitchSeekUsesCurrentRateAndFractionalSourcePhase) {
    for (float cents : {1200.f, -1200.f}) {
        SCOPED_TRACE(cents);
        Host host;
        ConfigurePitch(host.pack, 0, cents);
        auto& second = host.pack.additionalMedia.front().planar;
        std::fill_n(second.begin() + 2 * rate, rate + 1, .0625f);
        harkentest::EngineSession session(HostConfig());
        ASSERT_EQ(VN_OK, session.InitResult());
        ASSERT_NO_FATAL_FAILURE(host.ActivateAndPlay());
        ASSERT_NO_FATAL_FAILURE(host.Render(16));
        ASSERT_EQ(VN_OK, Vn_SetValue(host.pack.variableId, 1));
        ASSERT_NO_FATAL_FAILURE(host.Render(16));
        VnMusicActionControlV1 seek{};
        seek.structSize = sizeof(seek);
        seek.firing = host.firing;
        seek.command = VN_MUSIC_ACTION_SEEK;
        constexpr auto position = Frames(1.5) + 1;
        seek.positionFrame = position;
        VnMusicActionStatusV1 status{};
        status.structSize = sizeof(status);
        ASSERT_EQ(VN_OK, Vn_ControlMusicAction(&seek, &status));
        seek.command = VN_MUSIC_ACTION_QUERY;
        seek.positionFrame = 0;
        for (int i = 0; i < 128 && status.state == VN_MUSIC_ACTION_SEEKING; ++i) {
            ASSERT_NO_FATAL_FAILURE(host.Render(1));
            ASSERT_EQ(VN_OK, Vn_ControlMusicAction(&seek, &status));
        }
        ASSERT_EQ(VN_MUSIC_ACTION_PLAYING, status.state);
        ASSERT_NO_FATAL_FAILURE(host.RenderTo(Frames(3)));
        const auto seam = status.effectiveMixFrame + (cents > 0 ? 0 : Frames(2) - position);
        EXPECT_EQ(seam, FirstRight(host));
        CheckSample(host, seam, 0, cents > 0 ? .25f : .0625f);
        ASSERT_NO_FATAL_FAILURE(host.CheckEnd(VN_ACTION_OUTCOME_SUCCEEDED));
    }
}

TEST(MusicResponse, PitchChangeAndLiveMatchUseTheActualLoopExit) {
    enum class Timing { Immediate, Paced, Coalesced };
    for (auto timing : {Timing::Immediate, Timing::Paced, Timing::Coalesced}) {
        SCOPED_TRACE(static_cast<int>(timing));
        const bool paced = timing != Timing::Immediate;
        Host host;
        auto& pack = host.pack;
        pack.MakeTwoSounds(Fixture::Stereo(rate, .125f, 0), Fixture::Stereo(rate, 0, .25f));
        pack.properties.front().payload.presentMask |= 1ull << 3;
        pack.properties.front().payload.values[3].bits = 0;
        pack.music.containers.front().rules = {0, 1};
        pack.music.rules.push_back({.stableRuleOrdinal = 1, .exitAt = m::ExitAt::ExitPoint});
        const auto pitch = timing == Timing::Coalesced ? ObjectId(9995) : pack.variableId;
        if (timing == Timing::Coalesced)
            pack.variables.push_back(harkentest::MakeVariableDefinition(pitch, VariableKindV1::Smooth, 0, 1, 0));
        BindPitch(pack, pack.soundId, 0, 1200, 0, pitch);
        harkentest::EngineSession session(HostConfig());
        ASSERT_EQ(VN_OK, session.InitResult());
        ASSERT_NO_FATAL_FAILURE(host.ActivateAndPlay());
        ASSERT_NO_FATAL_FAILURE(host.Render(48, paced));
        // The last write in this cut can be a different selection variable.
        if (timing == Timing::Coalesced) ASSERT_EQ(VN_OK, Vn_SetValue(pitch, 1));
        ASSERT_EQ(VN_OK, Vn_SetValue(host.pack.variableId, 1));
        if (paced) {
            ASSERT_NO_FATAL_FAILURE(PullMusicWithoutUpdate(host, 3));
            ASSERT_NO_FATAL_FAILURE(host.Render(24, true));
        }
        ASSERT_NO_FATAL_FAILURE(host.RenderTo(Frames(1.5)));
        const auto seam = FirstRight(host);
        EXPECT_EQ(host.Onset() + host.Audible(), seam);
        EXPECT_GT(seam, host.Onset() + Frames(.6));
        EXPECT_LT(seam, host.Onset() + Frames(.7));
    }
}

TEST(MusicQueueHost, PitchWriteBeforeStreamStartsReplansItsRate) {
    Host host;
    QueueScore score{host.pack};
    const auto first = score.Tone(.5, .125f, 0);
    const auto second = score.Tone(.5, 0, .25f);
    host.pack.additionalMedia.front().stream = true;
    score.Queue({first, second});
    BindPitch(host.pack, second.stableId, 0, 1200);
    PackBytes init{host.pack.init}, content{host.pack.content};
    harkentest::EngineSession session(HostConfig());
    ASSERT_EQ(VN_OK, session.InitResult());
    ASSERT_TRUE(host.pack.Build());
    ASSERT_NO_FATAL_FAILURE(content.Locate(host.pack.additionalMedia.front().planar));
    ASSERT_NO_FATAL_FAILURE(ActivateFromBytes(host, init, content));
    ASSERT_NO_FATAL_FAILURE(host.Render(24));
    ASSERT_EQ(VN_OK, Vn_SetValue(host.pack.variableId, 1));
    ASSERT_NO_FATAL_FAILURE(host.Render(186, true));
    EXPECT_EQ(host.Onset() + Frames(.5), FirstRight(host));
    EXPECT_EQ(Frames(.25), std::count_if(host.right.begin(), host.right.end(),
        [](float v) { return std::abs(v) > .00001f; }));
    ASSERT_NO_FATAL_FAILURE(host.CheckEnd(VN_ACTION_OUTCOME_SUCCEEDED));
}

TEST(MusicQueueHost, Case1IntroAndInfiniteMainKeepBothSeams) {
    Host host;
    QueueScore score{host.pack};
    score.Queue({score.Part(8, 0, 1.5, .125f, 0), score.Part(32, .5, 2, 0, .25f)});
    host.pack.music.rows.back().repeat = {0, 1};
    harkentest::EngineSession session(HostConfig());
    ASSERT_EQ(VN_OK, session.InitResult());
    ASSERT_NO_FATAL_FAILURE(host.ActivateAndPlay());
    ASSERT_NO_FATAL_FAILURE(host.RenderTo(Frames(43)));
    const auto first = host.Onset();
    ASSERT_LT(first, Frames(1));
    CheckSample(host, first + Frames(7.5) - 1, .125f, 0);
    CheckSample(host, first + Frames(7.5), .125f, .25f);
    CheckSample(host, first + Frames(9.5) - 1, .125f, .25f);
    CheckSample(host, first + Frames(9.5), 0, .25f);
    CheckSample(host, first + Frames(39.5) - 1, 0, .25f);
    CheckSample(host, first + Frames(39.5), 0, .5f);
    CheckSample(host, first + Frames(42) - 1, 0, .5f);
    CheckSample(host, first + Frames(42), 0, .25f);
    ASSERT_NO_FATAL_FAILURE(host.Stop());
}

TEST(MusicQueueHost, Case2WholeListReentersFirstItemWithItsPickup) {
    Host host;
    QueueScore score{host.pack};
    auto& queue = score.Queue({score.Part(16, .5, 2, .125f, 0), score.Part(16, .5, 2, 0, .25f)});
    queue.queueLoop = {0, 1};
    harkentest::EngineSession session(HostConfig());
    ASSERT_EQ(VN_OK, session.InitResult());
    ASSERT_NO_FATAL_FAILURE(host.ActivateAndPlay());
    ASSERT_NO_FATAL_FAILURE(host.RenderTo(Frames(35)));
    const auto first = host.Onset();
    ASSERT_LT(first, Frames(.5));
    CheckSample(host, first, .125f, 0);
    CheckSample(host, first + Frames(16) - 1, .125f, 0);
    CheckSample(host, first + Frames(16), .125f, .25f);
    CheckSample(host, first + Frames(18.5), 0, .25f);
    CheckSample(host, first + Frames(32) - 1, 0, .25f);
    CheckSample(host, first + Frames(32), .125f, .25f);
    CheckSample(host, first + Frames(34.5), .125f, 0);
    ASSERT_NO_FATAL_FAILURE(host.Stop());
}

TEST(MusicQueueHost, Case3LatchLidAndIndependentTrackReleaseAtExactFrames) {
    Host host;
    QueueScore score{host.pack};
    auto latch = score.Tone(.4, .125f, 0);
    auto lid = score.Tone(1.8, .25f, 0);
    auto reveal = score.Tone(2.8, 0, .375f);
    auto& music = host.pack.music;
    music.trackBounds.push_back({-300000000, 2500000000, 1000000000});
    music.tracks.push_back({0, {0, 1}});
    music.clips.push_back({host.pack.clipId, 1, 2, 0, 0, 0, -300000000, 2800000000});
    auto track = score.Node(PlayableKindV1::Track, 0, {reveal});
    score.Queue({latch, lid, track});
    harkentest::EngineSession session(HostConfig());
    ASSERT_EQ(VN_OK, session.InitResult());
    ASSERT_NO_FATAL_FAILURE(host.ActivateAndPlay());
    ASSERT_NO_FATAL_FAILURE(host.RenderTo(Frames(5)));
    auto first = host.Onset();
    ASSERT_LT(first, Frames(.3));
    CheckSample(host, first + Frames(.4) - 1, .125f, 0);
    CheckSample(host, first + Frames(.4), .25f, 0);
    CheckSample(host, first + Frames(1.9) - 1, .25f, 0);
    CheckSample(host, first + Frames(1.9), .25f, .375f);
    CheckSample(host, first + Frames(2.2), 0, .375f);
    CheckSample(host, first + Frames(4.7) - 1, 0, .375f);
    CheckSample(host, first + Frames(4.7), 0, 0);
    ASSERT_NO_FATAL_FAILURE(host.CheckEnd(VN_ACTION_OUTCOME_SUCCEEDED));
}

TEST(MusicQueueHost, GapBeforeTwoSuccessorsDoesNotFinishTheFiring) {
    Host host;
    QueueScore score{host.pack};
    const auto first = score.Part(.125, 0, 0, .125f, 0);
    host.pack.music.segments.front().ticks.exit = 960;
    score.Queue({first, score.Tone(.125, .25f, 0), score.Tone(.125, .5f, 0)});
    harkentest::EngineSession session(HostConfig());
    ASSERT_EQ(VN_OK, session.InitResult());
    ASSERT_NO_FATAL_FAILURE(host.ActivateAndPlay());
    ASSERT_NO_FATAL_FAILURE(host.RenderTo(Frames(.25)));
    VnActionFiringInfo info{};
    info.structSize = sizeof(info);
    ASSERT_EQ(VN_OK, Vn_QueryActionFiring(host.firing, &info));
    EXPECT_EQ(VN_ACTION_OUTCOME_PENDING, info.outcome);
    ASSERT_NO_FATAL_FAILURE(host.RenderTo(Frames(1)));
    const auto firstFrame = host.Onset();
    ASSERT_LT(firstFrame, Frames(.125));
    CheckSample(host, firstFrame + Frames(.125), 0, 0);
    CheckSample(host, firstFrame + Frames(.5) - 1, 0, 0);
    CheckSample(host, firstFrame + Frames(.5), .25f, 0);
    CheckSample(host, firstFrame + Frames(.625), .5f, 0);
    EXPECT_EQ(Frames(.375), host.Audible());
    host.CheckEnd(VN_ACTION_OUTCOME_SUCCEEDED);
}

TEST(MusicQueueHost, EntrySeekUsesTheNewSelectionForBothLongerAndShorterQueues) {
    for (bool grow : {true, false})
    for (bool pause : {false, true}) {
        SCOPED_TRACE(grow);
        SCOPED_TRACE(pause);
        Host host;
        QueueScore score{host.pack};
        const auto intro = score.Tone(.5, .125f, 0);
        const auto zone = score.Match({score.Tone(.5, .25f, 0)});
        host.pack.music.matchCells.front().exact = grow ? 1 : 0;
        score.Queue({intro, zone});
        harkentest::EngineSession session(HostConfig());
        ASSERT_EQ(VN_OK, session.InitResult());
        ASSERT_NO_FATAL_FAILURE(host.ActivateAndPlay());
        ASSERT_NO_FATAL_FAILURE(host.RenderTo(Frames(.125)));
        VnMusicActionStatusV1 status{sizeof(status)};
        auto control = [&](VnMusicActionCommand op, std::int64_t position = 0) {
            VnMusicActionControlV1 command{sizeof(command), op, host.firing, position};
            return Vn_ControlMusicAction(&command, &status);
        };
        if (pause) ASSERT_EQ(VN_OK, control(VN_MUSIC_ACTION_PAUSE));
        ASSERT_EQ(VN_OK, Vn_SetValue(host.pack.variableId, 1));
        ASSERT_NO_FATAL_FAILURE(host.RenderTo(Frames(.25)));
        EXPECT_EQ(grow ? VN_OK : VN_INVALID_ARG, control(VN_MUSIC_ACTION_SEEK, 36000));
        if (pause) {
            ASSERT_NO_FATAL_FAILURE(host.RenderTo(Frames(.375)));
            ASSERT_EQ(VN_OK, control(VN_MUSIC_ACTION_QUERY));
            EXPECT_EQ(VN_MUSIC_ACTION_PAUSED, status.state);
            ASSERT_EQ(VN_OK, control(VN_MUSIC_ACTION_RESUME));
        }
        ASSERT_NO_FATAL_FAILURE(host.RenderTo(Frames(1.25)));
        EXPECT_EQ(grow ? Frames(.25) : 0u, std::count(host.pcm.begin(), host.pcm.end(), .25f));
        if (!grow) EXPECT_EQ(Frames(.5), host.Audible());
        host.CheckEnd(VN_ACTION_OUTCOME_SUCCEEDED);
    }
}

TEST(MusicQueueHost, SeekClampsToTheNewPickupAndKeepsEntryTimeAcrossRepeats) {
    Host host;
    QueueScore score{host.pack};
    const auto zone = score.Match({score.Part(1, 0, 0, .125f, 0), score.Part(1, .25, 0, .25f, 0)});
    score.Queue({zone});
    host.pack.music.rows.back().repeat.total = 3;
    harkentest::EngineSession session(HostConfig());
    ASSERT_EQ(VN_OK, session.InitResult());
    ASSERT_NO_FATAL_FAILURE(host.ActivateAndPlay());
    ASSERT_NO_FATAL_FAILURE(host.RenderTo(Frames(.125)));
    ASSERT_EQ(VN_OK, Vn_SetValue(host.pack.variableId, 1));
    ASSERT_NO_FATAL_FAILURE(host.RenderTo(Frames(.25)));

    VnMusicActionStatusV1 status{sizeof(status)};
    VnMusicActionControlV1 query{sizeof(query), VN_MUSIC_ACTION_QUERY, host.firing, 0};
    for (const auto position : {-12001, -12000, -6000, 102000}) {
        SCOPED_TRACE(position);
        VnMusicActionControlV1 seek{sizeof(seek), VN_MUSIC_ACTION_SEEK, host.firing, position};
        ASSERT_EQ(VN_OK, Vn_ControlMusicAction(&seek, &status));
        const auto cut = status.effectiveMixFrame;
        ASSERT_NO_FATAL_FAILURE(host.Render(16));
        ASSERT_LT(cut, host.pcm.size());
        CheckSample(host, cut, .25f, 0);
        ASSERT_EQ(VN_OK, Vn_ControlMusicAction(&query, &status));
        EXPECT_EQ(std::max(position, -12000) + static_cast<std::int64_t>(host.pcm.size() - cut),
                  status.positionFrame);
    }
    ASSERT_NO_FATAL_FAILURE(host.Stop());
}

TEST(MusicQueueHost, Case4FixedChoosesAtOnsetAndFreezesAfterEntry) {
    Host host;
    QueueScore score{host.pack};
    auto intro = score.Tone(2, .125f, 0);
    auto zone = score.Match({score.Tone(3, .25f, 0), score.Part(3, 0, .25, 0, .375f)});
    score.Queue({intro, zone, score.Tone(1, .5f, 0)});
    harkentest::EngineSession session(HostConfig());
    ASSERT_EQ(VN_OK, session.InitResult());
    ASSERT_NO_FATAL_FAILURE(host.ActivateAndPlay());
    ASSERT_NO_FATAL_FAILURE(host.RenderTo(Frames(1)));
    ASSERT_EQ(VN_OK, Vn_SetValue(host.pack.variableId, 1));
    ASSERT_NO_FATAL_FAILURE(host.RenderTo(Frames(3)));
    ASSERT_EQ(VN_OK, Vn_SetValue(host.pack.variableId, 0));
    ASSERT_NO_FATAL_FAILURE(host.RenderTo(Frames(6.5)));
    const auto first = host.Onset();
    ASSERT_LT(first, Frames(.5));
    CheckSample(host, first + Frames(2) - 1, .125f, 0);
    CheckSample(host, first + Frames(2), 0, .375f);
    CheckSample(host, first + Frames(4), 0, .375f);
    CheckSample(host, first + Frames(5), .5f, .375f);
    CheckSample(host, first + Frames(5.25) - 1, .5f, .375f);
    CheckSample(host, first + Frames(5.25), .5f, 0);
    CheckSample(host, first + Frames(6), 0, 0);
    ASSERT_NO_FATAL_FAILURE(host.CheckEnd(VN_ACTION_OUTCOME_SUCCEEDED));
}

TEST(MusicQueueHost, Case1ClosedPickupAndTailMeetAtTheSeam) {
    Host host;
    QueueScore score{host.pack};
    auto& queue = score.Queue({score.Part(1, 0, .25, .125f, 0), score.Part(1, .25, 0, 0, .25f)});
    queue.rules = {0, 1};
    auto& rule = host.pack.music.rules.emplace_back();
    rule.stableRuleOrdinal = 0;
    rule.preEntry = rule.postExit = 0;
    harkentest::EngineSession session(HostConfig());
    ASSERT_EQ(VN_OK, session.InitResult());
    ASSERT_NO_FATAL_FAILURE(host.ActivateAndPlay());
    ASSERT_NO_FATAL_FAILURE(host.RenderTo(Frames(2.5)));
    const auto first = host.Onset();
    ASSERT_LT(first, Frames(.5));
    CheckSample(host, first + Frames(.75), .125f, 0);
    CheckSample(host, first + Frames(1) - 1, .125f, 0);
    CheckSample(host, first + Frames(1), 0, .25f);
    CheckSample(host, first + Frames(2) - 1, 0, .25f);
    CheckSample(host, first + Frames(2), 0, 0);
    ASSERT_NO_FATAL_FAILURE(host.CheckEnd(VN_ACTION_OUTCOME_SUCCEEDED));
}

TEST(MusicQueueHost, Case2RandomRotationAvoidsLastAndRepeatsDoNotDrawAgain) {
    Host host;
    QueueScore score{host.pack};
    auto& queue = score.Queue({score.Tone(.5, .125f, 0), score.Tone(.5, .25f, 0)});
    queue.order = m::Order::Random;
    queue.discipline = RandomDisciplineV1::Rotation;
    queue.queueLoop = {2, 0};
    queue.avoidLastN = 1;
    for (auto& row : host.pack.music.rows) row.repeat = {2, 0};
    harkentest::EngineSession session(HostConfig());
    ASSERT_EQ(VN_OK, session.InitResult());
    ASSERT_NO_FATAL_FAILURE(host.ActivateAndPlay());
    ASSERT_NO_FATAL_FAILURE(host.RenderTo(Frames(4.5)));
    const auto first = host.Onset();
    ASSERT_LT(first, Frames(.5));
    const auto a = host.pcm[first];
    ASSERT_TRUE(a == .125f || a == .25f);
    for (unsigned n = 0; n < 4; ++n) {
        const float expected = n % 2 ? .375f - a : a;
        CheckSample(host, first + Frames(n), expected, 0);
        CheckSample(host, first + Frames(n + .5), expected, 0);
        CheckSample(host, first + Frames(n + 1) - 1, expected, 0);
    }
    EXPECT_EQ(Frames(4), host.Audible());
    ASSERT_NO_FATAL_FAILURE(host.CheckEnd(VN_ACTION_OUTCOME_SUCCEEDED));
}

TEST(MusicQueueHost, Case4UnmatchedFixedSkipsInfiniteRepeatWithoutLosingNextPickup) {
    Host host;
    QueueScore score{host.pack};
    auto common = score.Tone(2, .125f, 0);
    auto zone = score.Match({score.Tone(1, .25f, 0)});
    auto& queue = score.Queue({common, zone, score.Part(2, .5, 0, 0, .375f)});
    host.pack.music.rows[queue.rows.first + 1].repeat = {0, 1};
    harkentest::EngineSession session(HostConfig());
    ASSERT_EQ(VN_OK, session.InitResult());
    ASSERT_NO_FATAL_FAILURE(host.ActivateAndPlay());
    ASSERT_NO_FATAL_FAILURE(host.RenderTo(Frames(.5)));
    ASSERT_EQ(VN_OK, Vn_SetValue(host.pack.variableId, 1));
    ASSERT_NO_FATAL_FAILURE(host.RenderTo(Frames(4.5)));
    const auto first = host.Onset();
    ASSERT_LT(first, Frames(.5));
    CheckSample(host, first + Frames(1.5) - 1, .125f, 0);
    CheckSample(host, first + Frames(1.5), .125f, .375f);
    CheckSample(host, first + Frames(2), 0, .375f);
    CheckSample(host, first + Frames(4) - 1, 0, .375f);
    CheckSample(host, first + Frames(4), 0, 0);
    ASSERT_NO_FATAL_FAILURE(host.CheckEnd(VN_ACTION_OUTCOME_SUCCEEDED));
}

TEST(MusicQueueHost, Case4AllEmptyPassEndsAnInfiniteList) {
    Host host;
    QueueScore score{host.pack};
    auto zone = score.Match({score.Tone(1, .125f, 0)});
    score.Queue({zone}).queueLoop = {0, 1};
    harkentest::EngineSession session(HostConfig());
    ASSERT_EQ(VN_OK, session.InitResult());
    ASSERT_NO_FATAL_FAILURE(host.ActivateAndPlay());
    ASSERT_NO_FATAL_FAILURE(host.RenderTo(Frames(.5)));
    ASSERT_EQ(VN_OK, Vn_SetValue(host.pack.variableId, 1));
    ASSERT_NO_FATAL_FAILURE(host.RenderTo(Frames(1.5)));
    ASSERT_EQ(VN_OK, Vn_SetValue(host.pack.variableId, 0));
    ASSERT_NO_FATAL_FAILURE(host.RenderTo(Frames(2)));
    EXPECT_EQ(Frames(1), host.Audible());
    ASSERT_NO_FATAL_FAILURE(host.CheckEnd(VN_ACTION_OUTCOME_SUCCEEDED));
}

TEST(MusicQueueHost, ShortSourceEitherDelaysTheSyncOrKeepsOnlyTheRestOfThePickup) {
    for (const auto policy : {m::Late::Postpone, m::Late::StayOnTime}) {
        SCOPED_TRACE(static_cast<int>(policy));
        Host host;
        QueueScore score{host.pack};
        auto incoming = score.Part(1, .5, 0, 0, .25f);
        auto right = host.pack.samples.begin() + Frames(1.5);
        std::fill_n(right, Frames(.25), .0625f);
        std::fill_n(right + Frames(.25), Frames(.25), .125f);
        auto& queue = score.Queue({score.Tone(.25, .125f, 0), incoming, score.Tone(.5, .375f, 0)});
        queue.rules = {0, 1};
        host.pack.music.rules.push_back({.stableRuleOrdinal = 0, .whenLate = policy});
        harkentest::EngineSession session(HostConfig());
        ASSERT_EQ(VN_OK, session.InitResult());
        ASSERT_NO_FATAL_FAILURE(host.ActivateAndPlay());
        ASSERT_NO_FATAL_FAILURE(host.RenderTo(Frames(2.5)));
        const auto first = host.Onset();
        ASSERT_LT(first, Frames(.25));
        const bool delayed = policy == m::Late::Postpone;
        const auto sync = first + Frames(delayed ? .5 : .25);
        CheckSample(host, first, .125f, delayed ? .0625f : .125f);
        CheckSample(host, first + Frames(.25) - 1, .125f, delayed ? .0625f : .125f);
        CheckSample(host, first + Frames(.25), 0, delayed ? .125f : .25f);
        CheckSample(host, sync - 1, delayed ? 0 : .125f, .125f);
        CheckSample(host, sync, 0, .25f);
        CheckSample(host, sync + Frames(1) - 1, 0, .25f);
        CheckSample(host, sync + Frames(1), .375f, 0);
        CheckSample(host, sync + Frames(1.5), 0, 0);
        ASSERT_NO_FATAL_FAILURE(host.CheckEnd(VN_ACTION_OUTCOME_SUCCEEDED));
    }
}

TEST(MusicQueueHost, ReselectingAnUnheardFixedRowReplacesItsPostExitPolicy) {
    for (const m::U32 postExit : {0u, 1u}) {
        SCOPED_TRACE(postExit);
        Host host;
        QueueScore score{host.pack};
        auto source = score.Part(1, 0, .5, .125f, 0);
        auto optional = score.Match({score.Tone(1, 0, .375f)});
        auto& queue = score.Queue({source, optional, score.Tone(1, 0, .25f)});
        queue.rules = {0, 3};
        using End = m::EndpointKind;
        host.pack.music.rules = {
            {.stableRuleOrdinal = 0, .from = {End::Child, 0}, .to = {End::Child, 1}, .postExit = 1u - postExit},
            {.stableRuleOrdinal = 1, .from = {End::Child, 0}, .to = {End::Child, 2}, .postExit = postExit},
            {.stableRuleOrdinal = 2}};
        harkentest::EngineSession session(HostConfig());
        ASSERT_EQ(VN_OK, session.InitResult());
        ASSERT_NO_FATAL_FAILURE(host.ActivateAndPlay());
        ASSERT_NO_FATAL_FAILURE(host.RenderTo(Frames(.5)));
        ASSERT_EQ(VN_OK, Vn_SetValue(host.pack.variableId, 1));
        ASSERT_NO_FATAL_FAILURE(host.RenderTo(Frames(2.5)));
        const auto first = host.Onset();
        ASSERT_LT(first, Frames(.25));
        CheckSample(host, first + Frames(1) - 1, .125f, 0);
        CheckSample(host, first + Frames(1), postExit ? .125f : 0, .25f);
        CheckSample(host, first + Frames(1.5) - 1, postExit ? .125f : 0, .25f);
        CheckSample(host, first + Frames(1.5), 0, .25f);
        CheckSample(host, first + Frames(2), 0, 0);
        ASSERT_NO_FATAL_FAILURE(host.CheckEnd(VN_ACTION_OUTCOME_SUCCEEDED));
    }
}

TEST(MusicResponse, ALongerHostUpdateGapKeepsTheAcceptedLiveWrite) {
    for (const bool stretch : {false, true}) {
        SCOPED_TRACE(stretch);
        Host host;
        auto& f = host.pack;
        f.MakeTwoSounds(f.Stereo(2 * rate, .125f, 0), f.Stereo(2 * rate, 0, .25f));
        f.music.containers.front().rules = {0, 1};
        f.music.rules.push_back({.stableRuleOrdinal = 1, .exitAt = m::ExitAt::Immediate});
        harkentest::EngineSession session(HostConfig());
        ASSERT_EQ(VN_OK, session.InitResult());
        auto* engine = harken::detail::ActiveEngine();
        ASSERT_NE(nullptr, engine);
        harkentest::VariableOutcomeCapture outcomes(*engine);
        ASSERT_NO_FATAL_FAILURE(host.ActivateAndPlay());
        ASSERT_NO_FATAL_FAILURE(host.Render(12));
        const auto lead = engine->timelinePool.PublishLeadQuanta();
        ASSERT_GT(lead, 1u);
        const auto received = host.pcm.size();
        const auto due = engine->timelinePool.PublishCutoffFrame();
        ASSERT_EQ(received + lead * block, due);
        ASSERT_EQ(VN_OK, Vn_SetValue(f.variableId, 1));

        // First warm up at one update per block. Stretch only this interval.
        // At a full lead, the ordinary variable reservation must move past due.
        const auto gap = stretch ? lead : lead - 1;
        for (unsigned i = 1; i < gap; ++i) {
            ASSERT_EQ(VN_OK, Vn_RenderHostOutput(host.output.data(), block, 2));
            for (unsigned j = 0; j < block; ++j) {
                host.pcm.push_back(host.output[2 * j]);
                host.right.push_back(host.output[2 * j + 1]);
            }
        }
        ASSERT_NO_FATAL_FAILURE(host.Render(lead + 12));
        harken::VariableOutcomeRecord applied{};
        ASSERT_TRUE(outcomes.Pop(&applied));
        ASSERT_EQ(f.variableId, applied.variableId);
        ASSERT_EQ(harken::VariableOutcomeKind::Applied, applied.outcome);
        ASSERT_GE(applied.actualFrame, due);
        if (stretch) EXPECT_GT(applied.actualFrame, due);
        SCOPED_TRACE(::testing::Message() << "received " << received << ", due " << due
            << ", applied " << applied.actualFrame);
        const auto decision = received + gap * block;
        const auto expected = decision + lead * block;
        const auto first = std::find_if(host.right.begin() + received, host.right.end(),
            [](float value) { return value > .00001f; });
        EXPECT_EQ(expected, first - host.right.begin());
        CheckSample(host, expected - 1, .125f, 0);
        CheckSample(host, expected, 0, .25f);
#if HARKEN_ENGINE_DEV
        unsigned synced = 0;
        std::uint64_t cursor = 0;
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
            EXPECT_EQ(due, row.dueFrame);
            EXPECT_EQ(decision, row.decisionFrame);
            EXPECT_EQ(expected, row.immutableThroughExclusive);
            EXPECT_EQ(expected, row.actualStartFrame);
            EXPECT_EQ(expected, row.actualSyncFrame);
            ++synced;
        }
        EXPECT_EQ(1u, synced);
#endif
        host.Stop();
    }
}

TEST(MusicQueueHost, LongRandomSeekYieldsWhileOldRowsContinueAcrossSeams) {
    Host host;
    auto& f = host.pack;
    constexpr unsigned shortFrames = 4 * block, longFrames = 8 * block;
    constexpr unsigned cycle = shortFrames + longFrames, marker = 17;
    constexpr std::uint64_t position = 600ull * rate + marker;
    static_assert((position - marker) % cycle == 0);
    auto tone = [](unsigned count, float level) {
        auto pcm = Fixture::Stereo(count, level, 0);
        pcm[count + marker] = .5f;
        return pcm;
    };
    const auto a = f.AddSound(tone(shortFrames, .125f));
    const auto b = f.AddSound(f.secondSoundId, tone(longFrames, .25f));
    QueueScore score{f};
    auto& queue = score.Queue({a, b});
    queue.order = m::Order::Random;
    queue.avoidLastN = 1;
    queue.queueLoop = {0, 1};
    harkentest::EngineSession session(HostConfig());
    ASSERT_EQ(VN_OK, session.InitResult());
    ASSERT_NE(nullptr, harken::detail::ActiveEngine());
    ASSERT_NO_FATAL_FAILURE(host.ActivateAndPlay());
    ASSERT_NO_FATAL_FAILURE(host.Render(10));
    const auto first = host.Onset();
    const auto requested = host.pcm.size();
    ASSERT_LT(first, requested);
    const bool shortFirst = host.pcm[first] == .125f;
    VnMusicActionStatusV1 status{};
    const auto control = [&](VnMusicActionCommand command, std::uint64_t at = 0) {
        VnMusicActionControlV1 request{};
        request.structSize = sizeof(request);
        request.firing = host.firing;
        request.command = command;
        request.positionFrame = at;
        status = {};
        status.structSize = sizeof(status);
        return Vn_ControlMusicAction(&request, &status);
    };
    ASSERT_EQ(VN_OK, control(VN_MUSIC_ACTION_QUERY));
    const auto generation = status.transportGeneration;
    ASSERT_EQ(VN_OK, control(VN_MUSIC_ACTION_SEEK, position));
    ASSERT_EQ(VN_MUSIC_ACTION_SEEKING, status.state);
    EXPECT_EQ(UINT64_MAX, status.effectiveMixFrame);
    EXPECT_EQ(generation, status.transportGeneration);
    for (unsigned pass = 0; pass < 2048 && status.state == VN_MUSIC_ACTION_SEEKING; ++pass) {
        ASSERT_NO_FATAL_FAILURE(host.Render(1));
        ASSERT_EQ(VN_OK, control(VN_MUSIC_ACTION_QUERY));
        ASSERT_EQ(VN_OK, status.result);
    }
    ASSERT_EQ(VN_MUSIC_ACTION_PLAYING, status.state);
    ASSERT_EQ(generation + 1, status.transportGeneration);
    const auto at = status.effectiveMixFrame;
    ASSERT_LT(at, host.pcm.size());
    EXPECT_GT(at, requested + longFrames);
    EXPECT_EQ(position + host.pcm.size() - at, status.positionFrame);
    ASSERT_NO_FATAL_FAILURE(host.Render(10));

    // AvoidLast1 makes the unequal rows alternate. A skipped draw must
    // neither silence the outgoing row nor advance the target by a block.
    for (auto i = first; i < at; ++i) {
        const auto offset = (i - first + (shortFirst ? 0 : shortFrames)) % cycle;
        const auto row = offset < shortFrames ? offset : offset - shortFrames;
        const auto expected = offset < shortFrames ? .125f : .25f;
        ASSERT_NEAR(expected, host.pcm[i], .00001f) << "old row at " << i << ", seek at " << at;
        ASSERT_NEAR(row == marker ? .5f : 0, host.right[i], .00001f) << "old cursor at " << i;
    }
    const auto level = host.pcm[at];
    ASSERT_TRUE(level == .125f || level == .25f);
    CheckSample(host, at, level, .5f);
    CheckSample(host, at + 1, level, 0);
    const auto seam = at + (level == .125f ? shortFrames : longFrames) - marker;
    CheckSample(host, seam - 1, level, 0);
    CheckSample(host, seam, .375f - level, 0);
    CheckSample(host, seam + marker, .375f - level, .5f);
    host.Stop();
}

void BuildLegacySequence(Fixture& legacy, unsigned delayMs = 0) {
    namespace pf = harkentest::packfoundation;
    legacy.actionId = ObjectId(pf::kActionBase + 1);
    legacy.contentId = PackId("action_" + ObjectIdString(legacy.actionId));
    const auto first = legacy.AddSound(ObjectId(15100), Fixture::Stereo(rate / 4, .125f, 0));
    const auto second = legacy.AddSound(ObjectId(15101), Fixture::Stereo(rate, .25f, 0));
    const auto root = legacy.AddProperty(PlayableKindV1::Container, ObjectId(15102));
    ContainerChildProgramViewV2 children[2]{};
    for (unsigned i = 0; i < 2; ++i) {
        auto& child = children[i];
        child.playable = i ? second : first;
        child.stableChildOrdinal = 7 + i;
        child.authoredStableOrder = i;
        child.queueStopPolicy = QueueStopPolicyV1::AdvanceQueue;
        AuthoredCompletionLeafV1 leaf{};
        leaf.startOffset = {AuthoredTimeDomainV1::SourceFrames, 0, 1};
        leaf.duration = {AuthoredTimeDomainV1::NaturalMediaEnd, 0, 1};
        harkentest::CopyLeafTimingToHint(child, leaf);
        legacy.AddOccurrence(root, child.playable, child.stableChildOrdinal);
    }
    ContainerProgramViewV3 queue{};
    queue.containerStableId = root.stableId;
    queue.programSemanticFingerprint = root.expectedProgramSemanticFingerprint;
    queue.mode = ContainerModeV1::SequenceQueue;
    queue.authoredStableOrder = legacy.properties.back().authoredStableOrder;
    queue.childCount = 2;
    queue.children = children;
    const auto play = Fixture::Play(root, delayMs * 1000000ull);
    ActionProgramViewV1 action{};
    action.directFeatureMask = action.transitiveFeatureMask = delayMs ? 1u : 0u;
    action.actionStableId = legacy.actionId;
    action.steps = &play;
    action.stepCount = action.expandedStepOccurrenceCount = action.expandedFiringCount = 1;
    action.programSemanticFingerprint = ComputeActionProgramFingerprintV1(action);
    ContainerWorldInstallViewV1 world{};
    world.sourceBodyVintage = kCurrentWorldBodyVintageV21;
    world.identity.projectId = legacy.project;
    world.playableProperties = legacy.properties.data();
    world.playablePropertyCount = static_cast<unsigned>(legacy.properties.size());
    world.playableOccurrences = legacy.occurrences.data();
    world.playableOccurrenceCount = static_cast<unsigned>(legacy.occurrences.size());
    world.containers = &queue;
    world.containerCount = 1;
    world.actions = &action;
    world.actionCount = 1;
    pf::ImageBuilder image(HK_PACK_KIND_CANONICAL_CONTENT);
    ASSERT_TRUE(AddPartition(image, world, legacy.contentId, legacy.revision));
    image.AddEntry(HK_PACK_ENTRY_KIND_PACK_DEPENDENCY_EDGE, VnObjectId{},
        pf::DependencyPayload(legacy.initId, 1, pf::DefaultRuntimeBusFixture().triple),
        HK_PACK_PACK_DEPENDENCY_EDGE_VINTAGE);
    for (const auto& media : legacy.additionalMedia) image.AddMedia(media.id, media.planar, {}, 2);
    legacy.content = image.Build();
}

void ActivateLegacyAndMusicSet(Fixture& legacy, Fixture& music) {
    VnCanonicalPackSetMemberV2 members[3]{};
    VnCanonicalPackSetMemberResultV1 results[3]{};
    const auto add = [&](unsigned index, std::uint64_t id, std::vector<std::uint8_t>& image, unsigned vintage) {
        SCOPED_TRACE(index);
        PackCanonicalImage parsed;
        ASSERT_EQ(VN_OK, ParsePackCanonicalImage(image.data(), image.size(), &parsed));
        ASSERT_EQ(vintage, parsed.partitionHeader.bodyVintage);
        auto& member = members[index];
        member.structSize = sizeof(member);
        member.operation = VN_PACK_MEMBER_CONTENT;
        auto& source = member.source;
        source.structSize = sizeof(source);
        source.packKind = index ? VN_CANONICAL_PACK_SET_MEMBER_CONTENT : VN_CANONICAL_PACK_SET_MEMBER_INIT;
        source.packStableId = id;
        source.flags = VN_CANONICAL_PACK_SET_MEMBER_PROVIDER;
        source.providerUserData = &image;
        source.provide = [](void* data, std::uint64_t, const char*, std::uint32_t, std::uint64_t,
                            VnPackByteSpan* span) -> VnResult {
            auto& bytes = *static_cast<std::vector<std::uint8_t>*>(data);
            *span = {sizeof(*span), 0, bytes.data(), bytes.size()};
            return VN_OK;
        };
        source.release = [](void*, std::uint64_t, VnPackByteSpan) {};
        results[index].structSize = sizeof(results[index]);
    };
    ASSERT_NO_FATAL_FAILURE(add(0, music.initId, music.init, kCurrentWorldBodyVintageV21));
    ASSERT_NO_FATAL_FAILURE(add(1, legacy.contentId, legacy.content, kCurrentWorldBodyVintageV21));
    ASSERT_NO_FATAL_FAILURE(add(2, music.contentId, music.content, kCurrentWorldBodyVintageV22));
    if (legacy.contentId > music.contentId) std::swap(members[1], members[2]);
    VnCanonicalPackSetActivationDescV2 set{};
    set.structSize = sizeof(set);
    set.setRevision = 1;
    set.memberCount = set.outputMemberCapacity = 3;
    set.memberStructSize = sizeof(members[0]);
    set.members = members;
    set.outputMemberStructSize = sizeof(results[0]);
    set.outputMembers = results;
    VnCanonicalPackSetActivationReportV1 report{};
    report.structSize = sizeof(report);
    ASSERT_EQ(VN_OK, Vn_ActivateCanonicalPackSetV2(&set, &report));
    ASSERT_EQ(3u, report.memberCount);
}

TEST(MusicQueueHost, FiledLegacyQueueSurvivesAnotherDelayedQueueAndAHostGap) {
    Fixture legacy;
    ASSERT_NO_FATAL_FAILURE(BuildLegacySequence(legacy, 200));
    Host host;
    auto& pack = host.pack;
    QueueScore score{pack};
    const auto a = score.Tone(2, 0, .375f);
    const auto b = score.Tone(2, 0, .25f);
    score.Queue({a, b}).queueLoop = {0, 1};
    for (auto& property : pack.properties)
        property.authoredStableOrder += static_cast<m::U32>(legacy.properties.size());
    ASSERT_TRUE(pack.Build());
    harkentest::EngineSession session(HostConfig());
    ASSERT_EQ(VN_OK, session.InitResult());
    ASSERT_NO_FATAL_FAILURE(ActivateLegacyAndMusicSet(legacy, pack));
    VnPostActionDesc post{};
    post.structSize = sizeof(post);
    post.actionId = pack.actionId;
    ASSERT_EQ(VN_OK, Vn_PostAction(&post, &host.firing));
    ASSERT_NO_FATAL_FAILURE(host.Render(68));
    const auto lead = session.Engine()->timelinePool.PublishLeadQuanta();
    const auto onset = host.pcm.size() + lead * block + rate / 5;
    post.actionId = legacy.actionId;
    VnActionFiringHandle first{}, second{};
    ASSERT_EQ(VN_OK, Vn_PostAction(&post, &first));
    ASSERT_NO_FATAL_FAILURE(host.Render(3));
    ASSERT_EQ(VN_OK, Vn_PostAction(&post, &second));
    ASSERT_NO_FATAL_FAILURE(host.Render(rate / 5 / block - 3));
    ASSERT_EQ(VN_OK, Vn_StopActionFiring(second, 0));
    ASSERT_NO_FATAL_FAILURE(PullMusicWithoutUpdate(host, lead + 1, false));
    ASSERT_EQ(VN_OK, Vn_Update());
    ASSERT_NO_FATAL_FAILURE(host.RenderTo(onset + Frames(1.4)));
    EXPECT_EQ(onset, host.Onset());
    EXPECT_EQ(Frames(1.25), host.Audible());
    CheckSample(host, onset + rate / 4, .25f, .375f);
    host.Stop();
    host.firing = first;
    ASSERT_NO_FATAL_FAILURE(host.CheckEnd(VN_ACTION_OUTCOME_SUCCEEDED));
    host.firing = second;
    ASSERT_NO_FATAL_FAILURE(host.CheckEnd(VN_ACTION_OUTCOME_CANCELLED));
}

TEST(MusicQueueHost, V21InitServesLegacyQueueAndV22LiveMusicInTheSameActiveSet) {
    Fixture legacy;
    ASSERT_NO_FATAL_FAILURE(BuildLegacySequence(legacy));
    Host host;
    auto& f = host.pack;
    f.MakeMatch(Fixture::Stereo(rate * 2, 0, .375f));
    f.music.rules.push_back({.stableRuleOrdinal = 1, .exitAt = m::ExitAt::Immediate});
    f.music.containers.front().rules = {0, 1};
    // Authored order belongs to the project, including properties in other partitions.
    for (auto& property : f.properties)
        property.authoredStableOrder += static_cast<m::U32>(legacy.properties.size());
    ASSERT_TRUE(f.Build());
    harkentest::EngineSession session(HostConfig());
    ASSERT_EQ(VN_OK, session.InitResult());
    ASSERT_NE(nullptr, harken::detail::ActiveEngine());
    ASSERT_NO_FATAL_FAILURE(ActivateLegacyAndMusicSet(legacy, f));
    VnPostActionDesc post{};
    post.structSize = sizeof(post);
    post.actionId = legacy.actionId;
    VnActionFiringHandle old{};
    ASSERT_EQ(VN_OK, Vn_PostAction(&post, &old));
    post.actionId = f.actionId;
    ASSERT_EQ(VN_OK, Vn_PostAction(&post, &host.firing));
    ASSERT_NE(old, host.firing);
    ASSERT_NO_FATAL_FAILURE(host.RenderTo(rate / 2));
    const auto onset = host.Onset();
    ASSERT_LT(onset, rate / 8);
    CheckSample(host, onset + rate / 8, .125f, .375f);
    CheckSample(host, onset + rate / 4 - 1, .125f, .375f);
    CheckSample(host, onset + rate / 4, .25f, .375f);
    ASSERT_EQ(VN_OK, Vn_SetValue(f.variableId, 1));
    ASSERT_NO_FATAL_FAILURE(host.Render(12));
    CheckSample(host, host.pcm.size() - 1, .25f, 0);
    ASSERT_EQ(VN_OK, Vn_SetValue(f.variableId, 0));
    ASSERT_NO_FATAL_FAILURE(host.Render(12));
    CheckSample(host, host.pcm.size() - 1, .25f, .375f);
    ASSERT_EQ(VN_OK, Vn_StopActionFiring(old, 0));
    ASSERT_NO_FATAL_FAILURE(host.Render(24));
    CheckSample(host, host.pcm.size() - 1, 0, .375f);
    VnActionFiringInfo info{};
    info.structSize = sizeof(info);
    ASSERT_EQ(VN_OK, Vn_QueryActionFiring(old, &info));
    EXPECT_EQ(VN_ACTION_OUTCOME_CANCELLED, info.outcome);
    EXPECT_EQ(0u, info.livePlayableCount);
    ASSERT_EQ(VN_OK, Vn_ReleaseActionFiring(old));
    host.Stop();
    CheckSample(host, host.pcm.size() - 1, 0, 0);
}

// Fails one allocation while the next row is planned and installed. Stops
// counting once the tree owns that row, so later work cannot take the fault.
struct JoinFault {
    const harken::EngineMusicTree* tree = nullptr;
    std::size_t leaves = 0, added = 0;
    std::uint64_t through = 0;
    std::uint32_t ordinal = 0;
    bool registeredOnly = false;

    bool Joined() const noexcept { return tree->leaves.size() > leaves && tree->through != through; }

    void Update(std::size_t& remaining) {
        leaves = tree->leaves.size();
        through = tree->through;
        ordinal = tree->nextOrdinal;
        allocation_probe::count = 0;
        allocation_probe::failAt = remaining;
        allocation_probe::countContext = this;
        allocation_probe::countIf = [](void* context) noexcept {
            auto& fault = *static_cast<JoinFault*>(context);
            if (allocation_probe::failAt == 0 || fault.Joined()) return false;
            fault.added = fault.tree->leaves.size() - fault.leaves;
            return fault.added != 0 || !fault.registeredOnly;
        };
        allocation_probe::enabled = true;
        const auto result = Vn_Update();
        allocation_probe::enabled = false;
        allocation_probe::countIf = nullptr;
        allocation_probe::countContext = nullptr;
        remaining = allocation_probe::failAt ? remaining - allocation_probe::count : 0;
        allocation_probe::failAt = 0;
        ASSERT_EQ(VN_OK, result);
    }
};

void CheckMusicReleased(Host& host, harken::Engine& engine, std::uint32_t freeStreams) {
    for (unsigned i = 0; i < 200 && engine.streams.FreeSlotCount() != freeStreams; ++i) {
        ASSERT_NO_FATAL_FAILURE(host.Render(1, true));
    }
    EXPECT_EQ(freeStreams, engine.streams.FreeSlotCount());
    EXPECT_EQ(0u, engine.pendingStreamReservations);
    EXPECT_EQ(0u, engine.voices.ActiveCount());
    EXPECT_TRUE(engine.musicSession->trees.empty());
    EXPECT_TRUE(engine.musicSession->history.pending.empty());
    EXPECT_FALSE(engine.runtimeRecreateRequired);
}

// The third row can wait for its read, which leaves the second row to be
// published on its own as a covered prefix.
void CheckFaultsWhileStemsJoin(bool blockedTail) {
    // A stream makes the tree plan further ahead. One long gap between updates
    // then brings the short second row and the third into the same plan.
    const double intro = blockedTail ? .3 : .1, body = blockedTail ? .025 : .1;
    bool betweenStems = false, afterStems = false, finished = false;
    for (std::size_t point = 1; !finished; ++point) {
        ASSERT_LT(point, 5000u);
        SCOPED_TRACE(::testing::Message() << "allocation " << point);
        Host host;
        ScoreBuilder score{host.pack};
        const auto first = score.Sound(intro, .125f, 0);
        // The draw gives the plan a pending choice to roll back as well.
        const auto stems = score.Group({score.Stems(body, {0, .25f}, {.0625f, 0})}, {}, {});
        score.music.containers.back().order = m::Order::Random;
        const auto root = score.Group({first, stems, score.Sound(.1, .5f, 0)}, {}, {});
        host.pack.rootId = root.stableId;
        host.pack.additionalMedia.back().stream = blockedTail;
        PackBytes init{host.pack.init}, content{host.pack.content};
        harkentest::EngineSession session(HostConfig());
        ASSERT_EQ(VN_OK, session.InitResult());
        auto& engine = *session.Engine();
        ASSERT_TRUE(host.pack.Build());
        const auto freeStreams = engine.streams.FreeSlotCount();
        if (blockedTail) ASSERT_NO_FATAL_FAILURE(content.Locate(host.pack.additionalMedia.back().planar));
        ASSERT_NO_FATAL_FAILURE(ActivateFromBytes(host, init, content, blockedTail ? &content : nullptr));
        ASSERT_NO_FATAL_FAILURE(host.Render(blockedTail ? 28 : 8));
        ASSERT_LT(host.Onset(), host.pcm.size());
        ASSERT_EQ(1u, engine.musicSession->trees.size());

        JoinFault fault{engine.musicSession->trees.front().get()};
        // Both cases plan alike, so this one starts at the first new track.
        fault.registeredOnly = blockedTail;
        auto remaining = point;
        while (remaining && host.pcm.size() < Frames(intro)) {
            ASSERT_NO_FATAL_FAILURE(PullMusicWithoutUpdate(host, blockedTail ? 10 : 1, false));
            ASSERT_NO_FATAL_FAILURE(fault.Update(remaining));
            if (fault.Joined()) break;
        }
        if (remaining) {
            // Every allocation up to the installed row has been tried.
            finished = true;
            ASSERT_TRUE(fault.Joined());
            const auto& waiting = fault.tree->proposal;
            ASSERT_EQ(blockedTail, waiting && waiting->hasPrefix);
            content.hold.store(false);
            ASSERT_NO_FATAL_FAILURE(host.Render(80, blockedTail));
            const auto seam = host.Onset() + Frames(intro);
            CheckSample(host, seam - 1, .125f, 0);
            CheckSample(host, seam, .0625f, .25f);
            CheckSample(host, seam + Frames(body) - 1, .0625f, .25f);
            CheckSample(host, seam + Frames(body), .5f, 0);
            ASSERT_NO_FATAL_FAILURE(host.CheckEnd(VN_ACTION_OUTCOME_SUCCEEDED));
            ASSERT_NO_FATAL_FAILURE(CheckMusicReleased(host, engine, freeStreams));
            break;
        }
        // A track which was registered by the failed plan has no record left.
        ASSERT_EQ(1u, engine.musicSession->trees.size());
        ASSERT_EQ(fault.leaves, fault.tree->leaves.size());
        ASSERT_EQ(fault.ordinal, fault.tree->nextOrdinal);
        betweenStems |= fault.added == 1;
        afterStems |= fault.added == 2;

        ASSERT_NO_FATAL_FAILURE(host.Render(24));
        VnActionStepResult step{sizeof(step)};
        ASSERT_EQ(VN_OK, Vn_QueryActionStep(host.firing, 0, &step));
        ASSERT_EQ(VN_OUT_OF_MEMORY, step.result);
        ASSERT_NO_FATAL_FAILURE(host.CheckEnd(VN_ACTION_OUTCOME_FAILED));
        ASSERT_NO_FATAL_FAILURE(CheckMusicReleased(host, engine, freeStreams));

        // The same music has to reach both stems when it is started again.
        host.pcm.clear();
        host.right.clear();
        VnPostActionDesc post{};
        post.structSize = sizeof(post);
        post.actionId = host.pack.actionId;
        ASSERT_EQ(VN_OK, Vn_PostAction(&post, &host.firing));
        ASSERT_NO_FATAL_FAILURE(host.Render(blockedTail ? 62 : 36));
        const auto seam = host.Onset() + Frames(intro);
        CheckSample(host, seam - 1, .125f, 0);
        CheckSample(host, seam, .0625f, .25f);
        ASSERT_NO_FATAL_FAILURE(host.Stop());
        ASSERT_NO_FATAL_FAILURE(CheckMusicReleased(host, engine, freeStreams));
        ASSERT_FALSE(::testing::Test::HasFailure());
    }
    EXPECT_TRUE(betweenStems);
    EXPECT_TRUE(afterStems);
}

TEST(MusicQueueHost, RunningOutOfMemoryWhileStemsJoinEndsTheMusicCleanly) {
    CheckFaultsWhileStemsJoin(false);
}

TEST(MusicQueueHost, RunningOutOfMemoryWhileStemsJoinAheadOfABlockedReadEndsTheMusicCleanly) {
    CheckFaultsWhileStemsJoin(true);
}

#if HARKEN_ENGINE_DEV && defined(HARKEN_TEST_CORE_INJECTION)
enum class ClipRace { Pair, Together, Adjacent, Collect, Staggered };

const auto nextClipAction = ObjectId(harkentest::packfoundation::kActionBase + 1);

void BuildClipPack(Fixture& f, bool reset, ClipRace race, Ref& selected, Ref& last) {
    const bool third = race != ClipRace::Pair && race != ClipRace::Staggered;
    ScoreBuilder score{f};
    auto& music = f.music;
    score.Range(2);
    const auto bed = score.Sound(2, .125f, 0);
    selected = score.Sound(.25, 0, .5f);
    last = score.Sound(.25, 0, .25f);
    const auto choice = score.Group({score.Sound(.25, .25f, 0), selected, last}, {}, {});
    music.containers.back().mode = m::Mode::Single;
    music.containers.back().memoryScope = MemoryScopeV1::Global;
    music.tracks.push_back({m::absent, {0, 1}});
    music.clips.push_back({ObjectId(score.serial++), 7, 9, 0, 0, 0, 0, 3840});
    const auto base = score.Add(Kind::Track, 0, {bed});
    const auto count = third ? 3u : 2u;
    music.tracks.push_back({m::absent, {1, count}});
    for (unsigned i = 0; i < count; ++i) {
        const bool later = (i == 2 && race == ClipRace::Adjacent) || (i == 1 && race == ClipRace::Staggered);
        music.clips.push_back({ObjectId(score.serial++), 7, 10 + i, i, i, 0, later ? 11 : 10, 480});
    }
    const auto clips = score.Add(Kind::Track, 1, {choice});
    f.AddOccurrence(clips, choice, 1);
    if (third) f.AddOccurrence(clips, choice, 2);
    music.segments.push_back({{0, 3840, 3840}, {}});
    const auto night = score.Add(Kind::Segment, 0, {base, clips});
    const auto day = score.Part(.0625f, 0, 2);
    const auto root = score.Group({day, night, score.Part(.125f, 0, 2)}, f.variableId,
        {{.exitAt = m::ExitAt::NextBeat}});
    f.rootId = root.stableId;
    f.steps = {f.Play(root), f.Play(choice)};
    ASSERT_TRUE(f.RefreshReferences());
    std::array steps{f.steps.back(), f.steps.back()};
    f.steps.pop_back();
    steps[0].opcode = ActionOpcodeV1::Reset;
    steps[0].scope = ActionScopeV1::Global;
    steps[1].authoredEventIndex = reset ? 1 : 0;
    ActionProgramViewV1 next{};
    next.actionStableId = nextClipAction;
    next.steps = &steps[reset ? 0 : 1];
    next.stepCount = next.expandedStepOccurrenceCount = reset ? 2 : 1;
    next.expandedFiringCount = 1;
    next.programSemanticFingerprint = ComputeActionProgramFingerprintV1(next);
    ASSERT_TRUE(f.Build(false, &next));
}

// Count only allocations after the first cancelled clip and before its
// reservation disappears. The last allocation builds the repaired suffix.
struct WithdrawalProbe {
    std::size_t refuse = 0, allocations = 0, lastBytes = 0;

    VnResult Update(harken::EngineMusicTree& tree, const m::SelectionHistory& history) {
        struct Watch {
            const harken::EngineMusicTree& tree;
            const m::SelectionHistory& history;
            std::size_t refuse, before = 0;
        } watch{tree, history, refuse};
        allocation_probe::count = allocation_probe::bytes = 0;
        allocation_probe::countContext = &watch;
        allocation_probe::countIf = [](void* context) noexcept {
            auto& w = *static_cast<Watch*>(context);
            if (w.tree.afterWithdrawalForTest || w.history.pending.size() != 2 ||
                (w.refuse && allocation_probe::count >= w.refuse)) return false;
            w.before = allocation_probe::bytes;
            return true;
        };
        allocation_probe::failAt = refuse;
        allocation_probe::enabled = true;
        const auto result = Vn_Update();
        allocation_probe::enabled = false;
        allocation_probe::countIf = nullptr;
        allocation_probe::countContext = nullptr;
        allocation_probe::failAt = 0;
        allocations = allocation_probe::count;
        lastBytes = allocation_probe::bytes - watch.before;
        return result;
    }
};

void CheckClaimedClip(bool reset, ClipRace race = ClipRace::Pair, std::size_t* faultProbe = nullptr,
    WithdrawalProbe* withdrawal = nullptr) {
    SCOPED_TRACE(static_cast<int>(race));
    SCOPED_TRACE(reset);
    const bool third = race != ClipRace::Pair;
    const auto count = third ? 3u : 2u;
    Host host;
    auto& f = host.pack;
    Ref selected{}, last{};
    ASSERT_NO_FATAL_FAILURE(BuildClipPack(f, reset, race, selected, last));
    PackBytes init{f.init}, content{f.content};
    harkentest::EngineSession session(HostConfig());
    ASSERT_EQ(VN_OK, session.InitResult());
    auto& engine = *session.Engine();
    const auto freeStreams = engine.streams.FreeSlotCount();
    ASSERT_NO_FATAL_FAILURE(ActivateFromBytes(host, init, content));
    auto& history = engine.musicSession->history;
    ASSERT_NO_FATAL_FAILURE(host.Render(24));
    auto& tree = *engine.musicSession->trees.front();
    ASSERT_EQ(VN_OK, Vn_SetValue(f.variableId, 1));
    const auto entries = [&] {
        std::vector<harken::EngineMusicOperation*> result;
        for (auto& op : tree.operations)
            if (op->entryClip && op->published && !op->cancelled && !op->retired) result.push_back(op.get());
        return result;
    };
    while (entries().size() < count && host.pcm.size() < host.Onset() + rate / 2)
        ASSERT_NO_FATAL_FAILURE(host.Render(1));
    const auto ops = entries();
    ASSERT_EQ(count, ops.size()) << history.pending.size();
    ASSERT_EQ(count, history.pending.size());
    ASSERT_NE(ops[0]->entryClip, ops[1]->entryClip);
    ASSERT_EQ(ops[0]->anchor, ops[1]->anchor);
    ASSERT_EQ(history.pending[0].proposed.key, history.pending[1].proposed.key);
    ASSERT_EQ(0u, history.pending[0].expectedVersion);
    ASSERT_EQ(1u, history.pending[1].expectedVersion);
    const auto firstDraw = history.pending[0];
    const auto draw = history.pending[1];
    ASSERT_EQ(0u, history.pending[0].row);
    ASSERT_EQ(1u, draw.row);
    ASSERT_EQ(1u, ops[1]->members.size());
    ASSERT_EQ(selected.stableId, ops[1]->members.front()->planned.need.leaf.sound);
    ASSERT_TRUE(std::any_of(ops[1]->events.begin(), ops[1]->events.end(), [&](const auto& event) {
        return event.kind == m::EventKind::Start && !event.leaf && event.instance == draw.instance &&
            event.attempt == draw.attempt && event.frame == draw.start;
    }));
    if (third) {
        if (race == ClipRace::Adjacent) ASSERT_LT(ops[1]->anchor, ops[2]->anchor);
        else ASSERT_EQ(ops[1]->anchor, ops[2]->anchor);
        ASSERT_EQ(1u, ops[2]->members.size());
        ASSERT_EQ(last.stableId, ops[2]->members.front()->planned.need.leaf.sound);
        ASSERT_NE(ops[1]->entryClip, ops[2]->entryClip);
        ASSERT_EQ(draw.proposed.key, history.pending[2].proposed.key);
        ASSERT_EQ(2u, history.pending[2].expectedVersion);
        ASSERT_EQ(2u, history.pending[2].row);
    }
    // All entries and reservations came from the pack. Only the mixer
    // interleaving is forced, between the first and second cancellation.
    tree.afterWithdrawalForTest = [](auto& owner, auto& original) {
        if (!original.entryClip) return;
        owner.afterWithdrawalForTest = nullptr;
        auto& current = *harken::detail::ActiveEngine();
        auto& queue = current.voices.MusicAudio();
        auto first = current.mixer.BlocksRendered() * block;
        // Consume every preceding frame, including the cancelled parent
        // transition. Jumping ahead would skip its real cancellation point.
        while (first < original.anchor) {
            const auto count = static_cast<unsigned>(std::min<std::uint64_t>(block, original.anchor - first));
            queue.BeginQuantum(first, count);
            queue.EndQuantum();
            first += count;
        }
        queue.BeginQuantum(original.anchor, 1);
    };
    const auto anchor = ops[0]->anchor;
    SCOPED_TRACE(::testing::Message() << "anchor " << anchor << " now " << host.pcm.size());
    ASSERT_EQ(VN_OK, Vn_SetValue(f.variableId, 2));
    for (unsigned i = 0; i < 12; ++i) {
        const auto result = withdrawal ? withdrawal->Update(tree, history) : Vn_Update();
        if (!tree.afterWithdrawalForTest) break;
        ASSERT_EQ(VN_OK, result);
        ASSERT_EQ(VN_OK, Vn_RenderHostOutput(host.output.data(), block, 2));
    }
    const bool claimed = !tree.afterWithdrawalForTest;
    tree.afterWithdrawalForTest = nullptr;
    if (claimed && race == ClipRace::Collect) {
        harken::detail::TimelineControlScope control;
        tree.afterReceiptForTest = [](auto& owner, const auto& op, const auto& receipt) {
            if (!owner.claim || owner.claim->key != op.desc.key) return;
            owner.afterReceiptForTest = nullptr;
            EXPECT_TRUE(receipt.locked);
            EXPECT_EQ(m::forever, receipt.targetStarted);
            harken::detail::ActiveEngine()->voices.MusicAudio().EndQuantum();
        };
        // B was sampled before publication. C will be sampled after it.
        harken_api::ObserveMusicAudio(engine);
        if (tree.afterReceiptForTest) engine.voices.MusicAudio().EndQuantum();
        ASSERT_FALSE(tree.afterReceiptForTest);
        ASSERT_FALSE(tree.failed);
        ASSERT_TRUE(tree.claim);
        EXPECT_TRUE(history.committed.empty());
        EXPECT_EQ(2u, history.pending.size());
        for (unsigned i : {1u, 2u}) {
            EXPECT_FALSE(ops[i]->claimObserved);
            EXPECT_FALSE(ops[i]->retired);
            EXPECT_EQ(anchor, ops[i]->audio.Receipt().targetStarted);
        }
    } else if (claimed) engine.voices.MusicAudio().EndQuantum();
    ASSERT_TRUE(claimed) << entries().size() << " entries, " << history.pending.size() << " tickets";
    ASSERT_TRUE(ops[0]->cancelled);
    ASSERT_EQ(ops[1]->anchor, ops[1]->audio.Receipt().targetStarted);
    if (withdrawal && withdrawal->refuse) {
        ASSERT_EQ(withdrawal->refuse, withdrawal->allocations);
        ASSERT_TRUE(ops[0]->withdrawnFromCurrentPlan);
        EXPECT_EQ(m::forever, ops[0]->audio.Receipt().targetStarted);
        EXPECT_TRUE(ops[1]->audio.Receipt().locked);
        EXPECT_TRUE(history.committed.empty());
        ASSERT_EQ(2u, history.pending.size());
        ::testing::Test::RecordProperty("refused_index", std::to_string(withdrawal->allocations));
        ::testing::Test::RecordProperty("refused_bytes", std::to_string(withdrawal->lastBytes));
        ::testing::Test::RecordProperty("start_frame", std::to_string(ops[1]->audio.Receipt().targetStarted));
        auto owner = engine.musicSession->trees.front();
        std::weak_ptr<harken::EngineMusicTree> retired = owner;
        const auto actual = [&](const auto& ticket) {
            const auto& instances = tree.plan.instances;
            const auto it = std::find_if(instances.begin(), instances.end(), [&](const auto& instance) {
                return instance.id == ticket.instance && instance.attempt == ticket.attempt;
            });
            EXPECT_NE(instances.end(), it);
            return it == instances.end() ? m::forever : it->actualStart;
        };
        ASSERT_EQ(VN_OK, Vn_Update());
        for (unsigned pass = 0; pass < 2; ++pass) {
            ASSERT_EQ(VN_OK, Vn_Update());
            EXPECT_EQ(m::forever, actual(firstDraw));
            EXPECT_EQ(draw.start, actual(draw));
            EXPECT_TRUE(history.pending.empty());
            EXPECT_EQ(1u, history.committed.size());
            if (history.committed.size() == 1) {
                const auto& done = history.committed.front();
                EXPECT_EQ(draw.proposed.key, done.key);
                EXPECT_EQ(1u, done.lastRow);
                EXPECT_EQ(1u, done.version);
                EXPECT_EQ(1u, done.draws);
                ::testing::Test::RecordProperty("row", std::to_string(done.lastRow));
                ::testing::Test::RecordProperty("version", std::to_string(done.version));
                ::testing::Test::RecordProperty("draws", std::to_string(done.draws));
            }
        }
        owner.reset();
        ASSERT_NO_FATAL_FAILURE(host.Render(32));
        VnActionStepResult step{sizeof(step)};
        ASSERT_EQ(VN_OK, Vn_QueryActionStep(host.firing, 0, &step));
        ::testing::Test::RecordProperty("terminal", std::to_string(step.result));
        EXPECT_EQ(VN_OUT_OF_MEMORY, step.result);
        ASSERT_NO_FATAL_FAILURE(host.CheckEnd(VN_ACTION_OUTCOME_FAILED));
        ASSERT_NO_FATAL_FAILURE(host.Render(2));
        EXPECT_TRUE(retired.expired());
        EXPECT_TRUE(history.pendingResets.empty());
        ASSERT_NO_FATAL_FAILURE(CheckMusicReleased(host, engine, freeStreams));
        return;
    }
    ASSERT_TRUE(tree.claim);
    if (race == ClipRace::Adjacent) {
        auto& queue = engine.voices.MusicAudio();
        ASSERT_FALSE(ops[2]->audio.Receipt().locked);
        const auto frames = static_cast<unsigned>(ops[2]->anchor - anchor);
        if (faultProbe) {
            // C alone is unavailable. B's Start is already published.
            auto render = ops[2]->bindings.front().render;
            queue.BeginQuantum(anchor + 1, frames, [](void* context, VnVoiceHandle voice, std::uint64_t) noexcept {
                return voice == *static_cast<const VnVoiceHandle*>(context) ?
                    m::MusicAudioFault::Unavailable : m::MusicAudioFault::None;
            }, &render);
        } else queue.BeginQuantum(anchor + 1, frames);
        queue.EndQuantum();
    }
    if (faultProbe) {
        const auto fault = ops[2]->audio.Receipt();
        ASSERT_EQ(m::MusicAudioFault::Unavailable, fault.fault);
        ASSERT_EQ(ops[2]->anchor, fault.faultFrame);
        ASSERT_EQ(ops[2]->anchor, fault.invalidated);
        ASSERT_EQ(m::forever, fault.targetStarted);
        ASSERT_EQ(2u, history.pending.size());
        const auto unheard = history.pending.back();
        const auto actual = [&](const auto& ticket) {
            const auto& instances = tree.plan.instances;
            const auto it = std::find_if(instances.begin(), instances.end(), [&](const auto& i) {
                return i.id == ticket.instance && i.attempt == ticket.attempt;
            });
            EXPECT_NE(instances.end(), it);
            return it == instances.end() ? m::forever : it->actualStart;
        };
        {
            harken::detail::TimelineControlScope control;
            const bool fail = *faultProbe != 0;
            ASSERT_NO_FATAL_FAILURE(ProbeHistoryInsertion(history, 0, *faultProbe, [&] {
                harken_api::ObserveMusicAudio(engine);
            }));
            ASSERT_TRUE(tree.failed);
            EXPECT_EQ(VN_DEVICE_ERROR, tree.failureResult);
            if (fail) {
                EXPECT_EQ(m::forever, actual(draw));
                ASSERT_EQ(2u, history.pending.size());
            }
            for (unsigned pass = 0; pass < 2; ++pass) {
                harken_api::ObserveMusicAudio(engine);
                ASSERT_EQ(1u, history.committed.size());
                const auto& state = history.committed.front();
                EXPECT_EQ(draw.proposed.key, state.key);
                EXPECT_EQ(1u, state.lastRow);
                EXPECT_EQ(1u, state.version);
                EXPECT_EQ(1u, state.draws);
                EXPECT_EQ(draw.start, actual(draw));
                EXPECT_EQ(m::forever, actual(unheard));
                EXPECT_EQ(VN_DEVICE_ERROR, tree.failureResult);
            }
        }
        ASSERT_NO_FATAL_FAILURE(host.Render(32));
        VnActionStepResult step{sizeof(step)};
        ASSERT_EQ(VN_OK, Vn_QueryActionStep(host.firing, 0, &step));
        EXPECT_EQ(VN_DEVICE_ERROR, step.result);
        ASSERT_NO_FATAL_FAILURE(host.CheckEnd(VN_ACTION_OUTCOME_FAILED));
        ASSERT_NO_FATAL_FAILURE(host.Render(2));
        EXPECT_TRUE(engine.musicSession->trees.empty());
        EXPECT_TRUE(history.pending.empty());
        EXPECT_TRUE(history.pendingResets.empty());
        return;
    }
    if (third) ASSERT_EQ(ops[2]->anchor, ops[2]->audio.Receipt().targetStarted);
    const auto heard = count - 1;
    const auto pending = history.pending;
    EXPECT_EQ(heard, pending.size());
    for (unsigned i = 0; i < heard && i < pending.size(); ++i) {
        const auto& ticket = pending[i];
        EXPECT_EQ(i + 1, ticket.row);
        EXPECT_EQ(i, ticket.expectedVersion);
        EXPECT_EQ(i + 1, ticket.proposed.version);
        ASSERT_TRUE(std::any_of(ops[i + 1]->events.begin(), ops[i + 1]->events.end(), [&](const auto& event) {
            return event.kind == m::EventKind::Start && !event.leaf && event.instance == ticket.instance &&
                event.attempt == ticket.attempt && event.frame == ticket.start;
        }));
    }
    EXPECT_TRUE(history.committed.empty());
    ASSERT_EQ(VN_OK, Vn_Update());
    EXPECT_FALSE(tree.failed);
    ASSERT_EQ(1u, history.committed.size());
    EXPECT_EQ(third ? 2u : draw.row, history.committed.front().lastRow);
    EXPECT_EQ(heard, history.committed.front().version);
    EXPECT_EQ(heard, history.committed.front().draws);
    for (const auto& ticket : pending) {
        const auto& instances = tree.plan.instances;
        const auto it = std::find_if(instances.begin(), instances.end(), [&](const auto& instance) {
            return instance.id == ticket.instance && instance.attempt == ticket.attempt;
        });
        ASSERT_NE(instances.end(), it);
        EXPECT_EQ(ticket.start, it->actualStart);
    }
    ASSERT_EQ(VN_OK, Vn_Update());
    EXPECT_EQ(heard, history.committed.front().version);
    ASSERT_NO_FATAL_FAILURE(host.RenderTo(anchor + block));
    EXPECT_FALSE(tree.claim);
    EXPECT_FALSE(tree.failed);
    VnActionFiringInfo live{sizeof(live)};
    ASSERT_EQ(VN_OK, Vn_QueryActionFiring(host.firing, &live));
    EXPECT_EQ(1u, live.livePlayableCount);
    VnPostActionDesc post{};
    post.structSize = sizeof(post);
    post.actionId = nextClipAction;
    VnActionFiringHandle again{};
    ASSERT_EQ(VN_OK, Vn_PostAction(&post, &again));
    ASSERT_NO_FATAL_FAILURE(host.Render(32));
    ASSERT_EQ(1u, history.committed.size());
    EXPECT_EQ(reset || third ? 0u : 2u, history.committed.front().lastRow);
    EXPECT_EQ(reset ? 1u : heard + 1, history.committed.front().version);
    EXPECT_TRUE(history.pendingResets.empty());
    ASSERT_NO_FATAL_FAILURE(host.Render(64));
    ASSERT_EQ(VN_OK, Vn_ReleaseActionFiring(again));
    ASSERT_NO_FATAL_FAILURE(host.Stop());
    EXPECT_TRUE(history.pending.empty());
}

TEST(MusicQueueHost, ClaimedClipKeepsItsActualDrawWhenTheEarlierClipWasWithdrawn) {
    CheckClaimedClip(false);
    CheckClaimedClip(true);
}

TEST(MusicQueueHost, CollectFailureAfterWithdrawalKeepsTheClaimedDraw) {
    WithdrawalProbe collect{1};
    CheckClaimedClip(false, ClipRace::Pair, nullptr, &collect);
}

TEST(MusicQueueHost, RepairFailureAfterWithdrawalKeepsTheClaimedDraw) {
    WithdrawalProbe control;
    ASSERT_NO_FATAL_FAILURE(CheckClaimedClip(false, ClipRace::Pair, nullptr, &control));
    ASSERT_GT(control.allocations, 1u);
    ::testing::Test::RecordProperty("repair_bytes", std::to_string(control.lastBytes));
    WithdrawalProbe repair{control.allocations};
    ASSERT_NO_FATAL_FAILURE(CheckClaimedClip(false, ClipRace::Pair, nullptr, &repair));
    EXPECT_EQ(control.lastBytes, repair.lastBytes);
}

TEST(MusicQueueHost, PublishedClipCanClaimAfterTheEarlierWithdrawalSample) {
    CheckClaimedClip(false, ClipRace::Adjacent);
    CheckClaimedClip(false, ClipRace::Together);
}

TEST(MusicQueueHost, EndQuantumBetweenReceiptReadsDefersBothClaimedClips) {
    CheckClaimedClip(false, ClipRace::Collect);
}

TEST(MusicQueueHost, LaterClipFailureKeepsTheEarlierStartedDraw) {
    std::size_t insertion = 0;
    for (bool fail : {false, true}) {
        SCOPED_TRACE(fail);
        ASSERT_EQ(fail, insertion != 0);
        ASSERT_NO_FATAL_FAILURE(CheckClaimedClip(false, ClipRace::Adjacent, &insertion));
    }
}

enum class ClipClose { Fault, Stop, Detached, DuringClaim };

void CheckClipClose(ClipClose close, bool reset) {
    m::SelectionReset barrier{};
    for (bool calibrate : {true, false}) {
        Host host;
        Ref selected{}, last{};
        ASSERT_NO_FATAL_FAILURE(BuildClipPack(host.pack, false, ClipRace::Staggered, selected, last));
        PackBytes init{host.pack.init}, content{host.pack.content};
        harkentest::EngineSession session(HostConfig());
        ASSERT_EQ(VN_OK, session.InitResult());
        auto& engine = *session.Engine();
        const auto freeStreams = engine.streams.FreeSlotCount();
        ASSERT_NO_FATAL_FAILURE(ActivateFromBytes(host, init, content));
        ASSERT_NO_FATAL_FAILURE(host.Render(24));
        harken::detail::TimelineControlScope control;
        auto& state = *engine.musicSession;
        auto& history = state.history;
        ASSERT_EQ(1u, state.trees.size());
        auto owner = state.trees.front();
        auto& tree = *owner;
        ASSERT_TRUE(history.pending.empty());
        barrier.key.world = tree.plan.origin.identity.world;
        if (!calibrate && reset) {
            // The reset must precede planning. Inserting it after publication
            // would invalidate the very reservation this test needs to keep.
            ASSERT_EQ(VN_OK, m::ReserveSelectionReset(barrier, history));
            ASSERT_EQ(1u, history.pendingResets.size());
        }
        ASSERT_EQ(VN_OK, Vn_SetValue(host.pack.variableId, 1));
        const auto entries = [&] {
            std::vector<harken::EngineMusicOperation*> result;
            for (auto& op : tree.operations)
                if (op->entryClip && op->published && !op->cancelled && !op->retired) result.push_back(op.get());
            return result;
        };
        while (entries().size() < 2 && host.pcm.size() < host.Onset() + rate / 2)
            ASSERT_NO_FATAL_FAILURE(host.Render(1));
        const auto ops = entries();
        ASSERT_EQ(2u, ops.size());
        ASSERT_EQ(2u, history.pending.size());
        const auto a = history.pending.front();
        const auto b = history.pending.back();
        ASSERT_LT(a.mixFrame + 1, b.mixFrame);
        ASSERT_EQ(a.proposed.key, b.proposed.key);
        ASSERT_NE(a.instance, b.instance);
        ASSERT_EQ(a.attempt, b.attempt);
        ASSERT_NE(ops[0]->entryClip, ops[1]->entryClip);
        for (unsigned i = 0; i < 2; ++i) {
            const auto& draw = history.pending[i];
            ASSERT_TRUE(std::any_of(ops[i]->events.begin(), ops[i]->events.end(), [&](const auto& event) {
                return event.kind == m::EventKind::Start && !event.leaf && event.instance == draw.instance &&
                    event.attempt == draw.attempt && event.frame == draw.start;
            }));
        }
        ASSERT_EQ(ops[0]->anchor, a.mixFrame);
        ASSERT_EQ(ops[1]->anchor, b.mixFrame);
        if (calibrate) {
            barrier = {a.proposed.key, (a.mixFrame + b.mixFrame) / 2, a.sequence, a.ordinal};
            owner.reset();
            ASSERT_NO_FATAL_FAILURE(host.Stop());
            continue;
        }
        ASSERT_EQ(barrier.key, a.proposed.key);
        ASSERT_LT(a.mixFrame, barrier.mixFrame);
        ASSERT_LT(barrier.mixFrame, b.mixFrame);
        ASSERT_EQ(0u, a.expectedVersion);
        ASSERT_EQ(0u, a.proposed.resetInterval);
        ASSERT_EQ(reset ? 0u : 1u, b.expectedVersion);
        ASSERT_EQ(reset ? 0u : 1u, b.row);
        ASSERT_EQ(reset ? 1u : 0u, history.pendingResets.size());
        const auto interval = reset ? history.pendingResets.front().interval : 0;
        ASSERT_EQ(interval, b.proposed.resetInterval);
        ASSERT_EQ(1u, ops[0]->bindings.size());
        ASSERT_EQ(1u, ops[1]->bindings.size());
        auto first = ops[0]->bindings.front().render;
        ASSERT_NE(first, ops[1]->bindings.front().render);
        auto& queue = engine.voices.MusicAudio();
        const bool fault = close == ClipClose::Fault;
        if (!fault) ASSERT_EQ(VN_OK, ops[0]->audio.Stop(ops[0]->desc.key, a.mixFrame));
        // No control pass between the two real target gates.
        auto frame = engine.mixer.BlocksRendered() * block;
        ASSERT_LE(frame, a.mixFrame);
        while (frame <= b.mixFrame) {
            const auto frames = static_cast<unsigned>(std::min<std::uint64_t>(block, b.mixFrame + 1 - frame));
            queue.BeginQuantum(frame, frames, [](void* context, VnVoiceHandle voice, std::uint64_t) noexcept {
                return context && voice == *static_cast<const VnVoiceHandle*>(context) ?
                    m::MusicAudioFault::Unavailable : m::MusicAudioFault::None;
            }, fault ? &first : nullptr);
            if (close == ClipClose::DuringClaim && frame + frames > b.mixFrame) {
                EXPECT_TRUE(ops[1]->audio.Receipt().locked);
                EXPECT_EQ(m::forever, ops[1]->audio.Receipt().targetStarted);
                EXPECT_EQ(VN_OK, Vn_StopActionFiring(host.firing, 0));
                EXPECT_EQ(VN_OK, Vn_Update());
                EXPECT_EQ(VN_OK, Vn_Update());
                EXPECT_TRUE(tree.cancelled);
                EXPECT_TRUE(history.committed.empty());
                EXPECT_TRUE(std::any_of(history.pending.begin(), history.pending.end(), [&](const auto& t) {
                    return t.attempt == b.attempt && t.instance == b.instance;
                }));
            }
            queue.EndQuantum();
            frame += frames;
        }
        const auto left = ops[0]->audio.Receipt();
        const auto right = ops[1]->audio.Receipt();
        ASSERT_FALSE(left.locked);
        ASSERT_EQ(a.mixFrame, left.invalidated);
        ASSERT_EQ(m::forever, left.targetStarted);
        ASSERT_EQ(fault ? m::MusicAudioFault::Unavailable : m::MusicAudioFault::None, left.fault);
        ASSERT_TRUE(right.locked);
        ASSERT_EQ(b.mixFrame, right.targetStarted);
        ASSERT_LT(b.mixFrame, queue.CompletedThrough());
        ::testing::Test::RecordProperty("a_frame", std::to_string(a.mixFrame));
        ::testing::Test::RecordProperty("reset_frame", std::to_string(reset ? barrier.mixFrame : 0));
        ::testing::Test::RecordProperty("b_frame", std::to_string(b.mixFrame));
        ::testing::Test::RecordProperty("b_interval", std::to_string(interval));
        ::testing::Test::RecordProperty("completed", std::to_string(queue.CompletedThrough()));
        ::testing::Test::RecordProperty("a_invalidated", std::to_string(left.invalidated));
        ::testing::Test::RecordProperty("b_started", std::to_string(right.targetStarted));
        ::testing::Test::RecordProperty("b_expected_version", std::to_string(b.expectedVersion));
        const auto service = tree.service;
        if (close == ClipClose::Detached) tree.service = {};
        if (close == ClipClose::Stop) ASSERT_EQ(VN_OK, Vn_StopActionFiring(host.firing, 0));
        harken_api::ObserveMusicAudio(engine);
        harken_api::ObserveMusicAudio(engine);
        if (close == ClipClose::Detached) {
            tree.service = service;
            EXPECT_TRUE(history.pending.empty());
            EXPECT_TRUE(history.pendingResets.empty());
            EXPECT_EQ(1u, history.committed.size());
        }
        if (fault) {
            ASSERT_TRUE(tree.failed);
            EXPECT_EQ(VN_DEVICE_ERROR, tree.failureResult);
        } else EXPECT_FALSE(tree.failed);
        if (close == ClipClose::Detached) ASSERT_EQ(VN_OK, Vn_StopActionFiring(host.firing, 0));
        ASSERT_EQ(VN_OK, Vn_Update());
        ASSERT_EQ(VN_OK, Vn_Update());
        const auto actual = [&](const auto& ticket) {
            const auto& instances = tree.plan.instances;
            const auto it = std::find_if(instances.begin(), instances.end(), [&](const auto& i) {
                return i.id == ticket.instance && i.attempt == ticket.attempt;
            });
            EXPECT_NE(instances.end(), it);
            return it == instances.end() ? m::forever : it->actualStart;
        };
        for (unsigned pass = 0; pass < 2; ++pass) {
            harken_api::ObserveMusicAudio(engine);
            EXPECT_EQ(m::forever, actual(a));
            EXPECT_EQ(b.start, actual(b));
            EXPECT_TRUE(history.pending.empty()) << history.pending.size();
            EXPECT_TRUE(history.pendingResets.empty());
            ASSERT_EQ(1u, history.committed.size()) << tree.startDeferred << " " << tree.cancelled;
            const auto& done = history.committed.front();
            EXPECT_EQ(b.proposed.key, done.key);
            EXPECT_EQ(b.row, done.lastRow);
            EXPECT_EQ(interval, done.resetInterval);
            ::testing::Test::RecordProperty("committed_row", std::to_string(done.lastRow));
            ::testing::Test::RecordProperty("version", std::to_string(done.version));
            ::testing::Test::RecordProperty("draws", std::to_string(done.draws));
            EXPECT_EQ(1u, done.version);
            EXPECT_EQ(1u, done.draws);
        }
        std::weak_ptr<harken::EngineMusicTree> retired = owner;
        owner.reset();
        ASSERT_NO_FATAL_FAILURE(host.Render(32));
        if (fault) {
            VnActionStepResult step{sizeof(step)};
            ASSERT_EQ(VN_OK, Vn_QueryActionStep(host.firing, 0, &step));
            EXPECT_EQ(VN_DEVICE_ERROR, step.result);
        }
        ASSERT_NO_FATAL_FAILURE(host.CheckEnd(fault ? VN_ACTION_OUTCOME_FAILED : VN_ACTION_OUTCOME_CANCELLED));
        ASSERT_NO_FATAL_FAILURE(host.Render(2));
        EXPECT_TRUE(retired.expired());
        EXPECT_TRUE(history.pendingResets.empty());
        ASSERT_NO_FATAL_FAILURE(CheckMusicReleased(host, engine, freeStreams));
    }
}

TEST(MusicQueueHost, UnheardClipCannotBlockAStartedSiblingAcrossReset) {
    CheckClipClose(ClipClose::Fault, true);
}

TEST(MusicQueueHost, StoppingClipsKeepsOnlyTheStartedSiblingAcrossReset) {
    CheckClipClose(ClipClose::Stop, true);
}

TEST(MusicQueueHost, UnheardClipRepairsTheStartedSiblingInTheSameInterval) {
    CheckClipClose(ClipClose::Fault, false);
    CheckClipClose(ClipClose::Stop, false);
}

TEST(MusicQueueHost, DetachedClipsKeepTheStartedSiblingAcrossReset) {
    CheckClipClose(ClipClose::Detached, true);
}

TEST(MusicQueueHost, ClosingBetweenClaimAndReceiptKeepsTheLaterClip) {
    CheckClipClose(ClipClose::DuringClaim, true);
    CheckClipClose(ClipClose::DuringClaim, false);
}

#endif

enum class ReplacementRace { Hold, Join, Stop, Seek, Deadline, Stale, Unclaimed };

void CheckClaimedReplacement(ReplacementRace race) {
    Host host;
    auto& f = host.pack;
    ScoreBuilder score{f};
    score.Range(3);
    const auto day = score.Part(.125f, 0, 3);
    const auto night = score.Stems(2, {0, .25f}, {.0625f, 0});
    const auto cave = score.Group({score.Stems(1, {0, .5f}, {.25f, 0}), score.Stems(1, {0, .5f}, {.25f, 0})}, {}, {});
    score.music.containers.back().order = m::Order::Random;
    // Never selected. A tree with streams plans far enough ahead to replace
    // a transition which is already published.
    const auto streamed = score.Part(-.125f, 0, 1);
    f.additionalMedia.back().stream = true;
    f.rootId = score.Group({day, night, cave, streamed}, f.variableId, {{.exitAt = m::ExitAt::NextBeat}}).stableId;
    ASSERT_TRUE(f.Build());
    PackBytes init{f.init}, content{f.content};
    harkentest::EngineSession session(HostConfig());
    ASSERT_EQ(VN_OK, session.InitResult());
    auto& engine = *session.Engine();
    ASSERT_NO_FATAL_FAILURE(ActivateFromBytes(host, init, content));
    ASSERT_NO_FATAL_FAILURE(host.Render(24));
    const auto beat = host.Onset() + rate / 2;
    ASSERT_EQ(VN_OK, Vn_SetValue(f.variableId, 1));
    auto& tree = *engine.musicSession->trees.front();
    while (tree.leaves.size() < 3 && host.pcm.size() < beat) ASSERT_NO_FATAL_FAILURE(host.Render(1));
    ASSERT_EQ(3u, tree.leaves.size());
    const auto pending = std::find_if(tree.operations.begin(), tree.operations.end(), [&](const auto& op) {
        return op->purpose == harken::EngineMusicPurpose::Transition && op->anchor == beat;
    });
    ASSERT_NE(tree.operations.end(), pending);
    auto& claimed = (*pending)->audio;
#if HARKEN_ENGINE_DEV && defined(HARKEN_TEST_CORE_INJECTION)
    if (race != ReplacementRace::Hold) {
        auto& transition = **pending;
        ASSERT_TRUE(transition.published);
        ASSERT_EQ(beat, transition.desc.targetFrame);
        auto& queue = engine.voices.MusicAudio();
        // Publish a separate unheard clock before the transition in the
        // withdrawal order. Its cancellation is irreversible even when
        // the genuine transition is claimed in the very next iteration.
        auto clock = std::make_unique<harken::EngineMusicOperation>();
        clock->attempt = transition.attempt;
        clock->attempt.op.sequence = tree.nextOperation + 1024;
        clock->anchor = beat;
        clock->desc.key = transition.desc.key;
        clock->desc.key.sequence = tree.nextOperation++;
        clock->desc.targetFrame = beat;
        clock->desc.transport = &tree.transport;
        ASSERT_EQ(VN_OK, clock->audio.Prepare(clock->desc));
        ASSERT_EQ(VN_OK, queue.Publish(clock->audio));
        clock->published = true;
        auto& withdrawn = *clock;
        tree.operations.insert(pending, std::move(clock));
        const bool refused = race == ReplacementRace::Stale || race == ReplacementRace::Unclaimed;
        if (race == ReplacementRace::Stale) {
            ++withdrawn.desc.key.attempt;
        } else if (race == ReplacementRace::Unclaimed) {
            // A second cancel returns IN_USE with no mixer claim.
            ASSERT_EQ(VN_OK, withdrawn.audio.Cancel(withdrawn.desc.key, beat));
        } else {
            tree.afterWithdrawalForTest = [](auto& owner, auto& original) {
                owner.afterWithdrawalForTest = nullptr;
                harken::detail::ActiveEngine()->voices.MusicAudio().BeginQuantum(original.anchor, 1);
            };
        }
        struct Join {
            harken::music::MusicAudioQueue& queue;
            bool active = false;
            void End() { if (active) queue.EndQuantum(); active = false; }
            ~Join() { End(); }
        } join{queue};
        auto* row = engine.ResolvePlayableService(tree.service);
        ASSERT_NE(nullptr, row);
        const auto ordinal = tree.nextOrdinal;
        ASSERT_EQ(VN_OK, Vn_SetValue(f.variableId, 2));
        for (unsigned i = 0; i < 12; ++i) {
            const auto status = Vn_Update();
            join.active = !refused && !tree.afterWithdrawalForTest;
            ASSERT_EQ(VN_OK, status);
            if (join.active || row->scheduleAggregate->failureReason != harken::PlayableControlReason::None) break;
            ASSERT_EQ(VN_OK, Vn_RenderHostOutput(host.output.data(), block, 2));
        }
        if (refused) {
            EXPECT_FALSE(tree.claim);
            EXPECT_FALSE(withdrawn.cancelled);
            if (race == ReplacementRace::Stale) --withdrawn.desc.key.attempt;
            EXPECT_EQ(harken::PlayableControlReason::StartRefused, row->scheduleAggregate->failureReason);
            EXPECT_EQ(race == ReplacementRace::Stale ? VN_STALE_HANDLE : VN_IN_USE, row->Invocation().actionTerminalResult);
            ASSERT_NO_FATAL_FAILURE(host.Render(32));
            VnActionFiringInfo info{sizeof(info)};
            ASSERT_EQ(VN_OK, Vn_QueryActionFiring(host.firing, &info));
            EXPECT_EQ(0u, info.livePlayableCount);
            ASSERT_EQ(VN_OK, Vn_ReleaseActionFiring(host.firing));
            EXPECT_TRUE(engine.musicSession->history.pending.empty());
            return;
        }
        ASSERT_TRUE(join.active);
        ASSERT_TRUE(withdrawn.cancelled);
        ASSERT_TRUE(claimed.Receipt().locked);
        ASSERT_EQ(harken::music::forever, claimed.Receipt().targetStarted);
        ASSERT_TRUE(tree.claim);
        EXPECT_EQ(transition.desc.key, tree.claim->key);
        EXPECT_EQ(transition.attempt, tree.claim->attempt);
        EXPECT_EQ(ordinal, tree.nextOrdinal);
        const auto count = tree.operations.size();
        const auto now = engine.mixer.BlocksRendered() * block;
        ASSERT_EQ(VN_OK, Vn_Update());
        ASSERT_EQ(VN_OK, harken_api::AdvanceMusicTree(engine, *row, now, false));
        tree.needsAudio = true;
        ASSERT_EQ(VN_OK, harken_api::PublishMusicTree(engine, *row, now));
        EXPECT_EQ(count, tree.operations.size());
        EXPECT_EQ(ordinal, tree.nextOrdinal);
        EXPECT_TRUE(engine.musicSession->history.pending.empty());
        EXPECT_TRUE(tree.claim);
        EXPECT_EQ(harken::PlayableControlReason::None, row->scheduleAggregate->failureReason);
        VnMusicActionStatusV1 seekStatus{sizeof(seekStatus)};
        VnMusicActionControlV1 seek{sizeof(seek), VN_MUSIC_ACTION_SEEK, host.firing, rate / 10};
        if (race == ReplacementRace::Stop) {
            ASSERT_EQ(VN_OK, Vn_StopActionFiring(host.firing, 0));
        } else if (race == ReplacementRace::Seek) {
            ASSERT_EQ(VN_OK, Vn_ControlMusicAction(&seek, &seekStatus));
        } else if (race == ReplacementRace::Deadline) {
            tree.failureAt = tree.transport.ToLogicalFrame(now);
            tree.failureResult = VN_BAD_STREAM_FILE;
            EXPECT_EQ(VN_BAD_STREAM_FILE, harken_api::AdvanceMusicTree(engine, *row, now, false));
        }
        join.End();
        EXPECT_EQ(beat, claimed.Receipt().targetStarted);
        ASSERT_EQ(VN_OK, Vn_Update());
        if (race == ReplacementRace::Join) {
            EXPECT_FALSE(tree.claim);
            EXPECT_FALSE(tree.failed);
        }
        if (race == ReplacementRace::Seek) {
            ASSERT_NO_FATAL_FAILURE(host.Render(12));
            seek.command = VN_MUSIC_ACTION_QUERY;
            seek.positionFrame = 0;
            ASSERT_EQ(VN_OK, Vn_ControlMusicAction(&seek, &seekStatus));
            EXPECT_EQ(VN_MUSIC_ACTION_PLAYING, seekStatus.state);
        }
        if (race == ReplacementRace::Stop || race == ReplacementRace::Deadline) {
            ASSERT_NO_FATAL_FAILURE(host.Render(32));
            VnActionFiringInfo info{sizeof(info)};
            ASSERT_EQ(VN_OK, Vn_QueryActionFiring(host.firing, &info));
            EXPECT_EQ(0u, info.livePlayableCount);
            ASSERT_EQ(VN_OK, Vn_ReleaseActionFiring(host.firing));
        } else ASSERT_NO_FATAL_FAILURE(host.Stop());
        EXPECT_TRUE(engine.musicSession->history.pending.empty());
        return;
    }
#endif
    // Stands in for the mixer taking the start while control is replanning.
    ASSERT_EQ(VN_OK, claimed.HoldTarget((*pending)->desc.key));
    const auto ordinal = tree.nextOrdinal;
    ASSERT_EQ(VN_OK, Vn_SetValue(f.variableId, 2));
    for (unsigned i = 0; i < 12; ++i) {
        ASSERT_NO_FATAL_FAILURE(host.Render(1));
        ASSERT_EQ(3u, tree.leaves.size());
        ASSERT_EQ(ordinal, tree.nextOrdinal);
        ASSERT_TRUE(engine.musicSession->history.pending.empty());
    }
    ASSERT_TRUE(tree.refresh);
    claimed.ReleaseTargetHold();

    ASSERT_NO_FATAL_FAILURE(host.Render(4));
    ASSERT_LT(host.pcm.size(), beat);
    EXPECT_EQ(ordinal + 2, tree.nextOrdinal);
    std::vector<std::uint32_t> ordinals;
    for (const auto& leaf : tree.leaves) {
        ASSERT_NE(nullptr, leaf->child);
        EXPECT_EQ(leaf.get(), leaf->child->musicLeaf);
        ordinals.push_back(leaf->child->stableLeafOrdinal);
    }
    std::sort(ordinals.begin(), ordinals.end());
    EXPECT_EQ(ordinals.end(), std::adjacent_find(ordinals.begin(), ordinals.end()));

    ASSERT_NO_FATAL_FAILURE(host.RenderTo(beat + rate / 4));
    for (auto i = host.Onset(); i < host.pcm.size(); ++i) {
        ASSERT_NEAR(i < beat ? .125f : .25f, host.pcm[i], .00001f) << i;
        ASSERT_NEAR(i < beat ? 0.f : .5f, host.right[i], .00001f) << i;
    }
    const auto& history = engine.musicSession->history;
    ASSERT_EQ(1u, history.committed.size());
    EXPECT_EQ(1u, history.committed.front().draws);
    EXPECT_TRUE(history.pending.empty());
    host.Stop();
}

TEST(MusicResponse, AClaimedTransitionPostponesItsReplacementWithoutUsingUpAChoice) {
    CheckClaimedReplacement(ReplacementRace::Hold);
}

#if HARKEN_ENGINE_DEV
TEST(MusicResponse, PartialWithdrawalWaitsForTheActualMixerReceiptBeforeReplanning) {
    for (auto race : {ReplacementRace::Join, ReplacementRace::Stop, ReplacementRace::Seek,
                      ReplacementRace::Deadline, ReplacementRace::Stale, ReplacementRace::Unclaimed}) {
        SCOPED_TRACE(static_cast<int>(race));
        EXPECT_NO_FATAL_FAILURE(CheckClaimedReplacement(race));
    }
}
#endif

} // namespace
