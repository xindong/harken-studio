#include "Common/MusicScore.h"
#include "Common/MusicStreamSource.h"
#if HARKEN_ENGINE_DEV
#include <harken/HarkenDevelopment.h>
#endif

namespace {
using namespace harkentest::musichost;
using Frame = std::uint64_t;
constexpr float source = .125f, head = .25f, body = .0625f, companion = .375f;
constexpr Frame extent = rate / 2;
enum class Layout { Queue, Track, Live, LoopingLive, FiniteExit, AlignedExit, AlignedImmediate, Adjacent, Stems, InitialStems };
enum class Supply { First, Second, Resident, Header, SeekHeader };

struct Boundary : Host {
    PackBytes init{pack.init}, content{pack.content}, external{pack.externalBytes};
    std::atomic<unsigned> opens{0}, releases{0};
    PackBytes* target{};
    bool resolverInstalled{};
    std::unique_ptr<harkentest::EngineSession> session;
    Frame start{}, seam{};

    ~Boundary() {
        if (target) {
            target->hold.store(false);
            target->holdSeek.store(false);
            target->holdHeader.store(false);
        }
        session.reset();
        EXPECT_FALSE(external.failed.load() || content.failed.load());
        EXPECT_EQ(opens.load(), external.releases.load());
        if (resolverInstalled) EXPECT_EQ(1u, releases.load());
    }

    static VnResult Resolve(void* context, VnObjectId id, const char* language, VnByteSourceDescV1* out) {
        auto& scene = *static_cast<Boundary*>(context);
        if (id != scene.pack.externalMediaId || !language || *language) return VN_CONTENT_NOT_LOADED;
        if (out) {
            ++scene.opens;
            *out = scene.external.Source();
        }
        return VN_OK;
    }

    void Start(Layout layout, bool outside, Supply supply = Supply::First, unsigned ring = 0,
               const ActionProgramViewV1* extra = nullptr) {
        ScoreBuilder score(pack);
        const auto duration = layout == Layout::Stems ? 2. : layout == Layout::InitialStems ? 1. : .5;
        const bool aligned = layout == Layout::AlignedExit || layout == Layout::AlignedImmediate;
        const auto alignedExtent = ((extent + block - 1) / block) * block;
        auto first = score.Sound(aligned ? double(alignedExtent) / rate : duration, source, 0);
        if (layout == Layout::LoopingLive) first = score.Loop(first);
        if (layout == Layout::FiniteExit) first = score.Group({first}, {}, {});
        auto targetPcm = Fixture::Stereo(rate, 0, body);
        targetPcm[rate] = head;
        if (layout == Layout::AlignedExit) targetPcm[rate + alignedExtent] = .1875f;
        const auto second = pack.AddSound(pack.secondSoundId, std::move(targetPcm), supply != Supply::Resident);
        if (layout == Layout::Track || layout == Layout::Adjacent) {
            auto& music = pack.music;
            const bool adjacent = layout == Layout::Adjacent;
            music.tracks.push_back({m::absent, {0, adjacent ? 3u : 2u}});
            music.clips.push_back({pack.clipId, 1, 2, 0, 0, 0, 0, adjacent ? 955 : 960});
            if (adjacent) {
                const auto marker = score.Sound(.5, companion, 0);
                music.clips.push_back({ObjectId(15800), 1, 4, 1, 1, 1, 955, 5});
                music.clips.push_back({ObjectId(15801), 1, 3, 2, 2, 2, 960, 960});
                score.Add(Kind::Track, 0, {first, marker, second});
            } else {
                music.clips.push_back({ObjectId(15801), 1, 3, 1, 1, 1, 960, 960});
                score.Add(Kind::Track, 0, {first, second});
            }
            const auto track = music.nodes.back().self;
            music.segments.push_back({{0, 1920, 1920}, {}});
            pack.rootId = score.Add(Kind::Segment, 0, {track}).stableId;
        } else if (layout == Layout::Stems || layout == Layout::InitialStems) {
            auto& music = pack.music;
            const auto stem = [&](Ref sound) {
                const auto index = static_cast<m::U32>(music.tracks.size());
                music.tracks.push_back({m::absent, {index, 1}});
                music.clips.push_back({ObjectId(15810 + index), 3, 5 + index, 0, 0, 0, 0, 1920});
                return score.Add(Kind::Track, index, {sound});
            };
            const auto resident = stem(layout == Layout::InitialStems ? first : score.Sound(1, companion, 0));
            const auto streamed = stem(second);
            music.segments.push_back({{0, 1920, 1920}, {}});
            const auto segment = score.Add(Kind::Segment, 0, {resident, streamed});
            pack.rootId = layout == Layout::InitialStems ? segment.stableId :
                score.Group({first, segment}, pack.variableId, {{.exitAt = m::ExitAt::Immediate}}).stableId;
        } else if (layout == Layout::Queue) {
            pack.rootId = score.Group({first, second}, {}, {}).stableId;
        } else {
            const auto exit = layout == Layout::AlignedExit || layout == Layout::FiniteExit ? m::ExitAt::ExitPoint : m::ExitAt::Immediate;
            const auto entry = layout == Layout::AlignedExit ? m::EnterAt::SamePosition : m::EnterAt::EntryPoint;
            pack.rootId = score.Group({first, second}, pack.variableId, {{.exitAt = exit, .enterAt = entry}}).stableId;
        }
        if (outside) pack.externalMediaId = pack.secondSoundId;
        ASSERT_TRUE(pack.Build(true, extra));
        target = outside ? &external : &content;
        ASSERT_NO_FATAL_FAILURE(target->Locate(pack.additionalMedia.front().planar));
        auto config = HostConfig();
        config.prebufferMs = 1;
        if (ring) config.streamRingFrames = ring;
        session = std::make_unique<harkentest::EngineSession>(config);
        ASSERT_EQ(VN_OK, session->InitResult());
        if (outside) {
            const VnMediaSourceResolverV1 resolver{sizeof(VnMediaSourceResolverV1), 0, this, &Resolve,
                +[](void* context) { ++static_cast<Boundary*>(context)->releases; }};
            ASSERT_EQ(VN_OK, Vn_SetMediaSourceResolverV1(&resolver));
            resolverInstalled = true;
        }
        const bool delayHeader = supply == Supply::Header || supply == Supply::SeekHeader;
        ASSERT_NO_FATAL_FAILURE(ActivateFromBytes(*this, init, content,
            supply == Supply::Resident || delayHeader ? nullptr : target, supply == Supply::Second));
        ASSERT_NO_FATAL_FAILURE(Render(20, true));
        if (layout == Layout::InitialStems) return;
        start = Onset();
        ASSERT_LT(start, pcm.size());
        seam = start + (aligned ? alignedExtent : extent);
        ASSERT_NEAR(source, pcm.back(), .00001f);
        if (delayHeader) {
            ASSERT_TRUE(outside);
            ASSERT_EQ(0u, opens.load());
            target->readOnCaller.store(false);
            target->holdHeader.store(true);
            if (supply == Supply::SeekHeader) return;
        }
        if (layout == Layout::Live || layout == Layout::LoopingLive ||
            layout == Layout::FiniteExit || aligned || layout == Layout::Stems)
            ASSERT_EQ(VN_OK, Vn_SetValue(pack.variableId, 1.f));
    }

    void Until(Frame mix) {
        if (mix > pcm.size()) Render(static_cast<unsigned>((mix - pcm.size() + block - 1) / block), true);
    }

    VnResult Control(VnMusicActionCommand command, VnMusicActionStatusV1& status, Frame position = 0) const {
        VnMusicActionControlV1 request{};
        request.structSize = sizeof(request);
        request.firing = firing;
        request.command = command;
        request.positionFrame = position;
        status = {};
        status.structSize = sizeof(status);
        return Vn_ControlMusicAction(&request, &status);
    }

    void BeginPausedSeek(Frame& paused, Frame& generation, const ActionProgramViewV1* extra = nullptr) {
        ASSERT_NO_FATAL_FAILURE(Start(Layout::LoopingLive, true, Supply::SeekHeader, 0, extra));
        VnMusicActionStatusV1 status{};
        ASSERT_EQ(VN_OK, Control(VN_MUSIC_ACTION_PAUSE, status));
        paused = status.effectiveMixFrame;
        ASSERT_NO_FATAL_FAILURE(Render(12, true));
        ASSERT_EQ(VN_OK, Control(VN_MUSIC_ACTION_QUERY, status));
        ASSERT_EQ(VN_MUSIC_ACTION_PAUSED, status.state);
        generation = status.transportGeneration;
        ASSERT_EQ(VN_OK, Vn_SetValue(pack.variableId, 1.f));
        ASSERT_NO_FATAL_FAILURE(Render(8, true));
        ASSERT_EQ(0u, opens.load());
        ASSERT_EQ(VN_OK, Control(VN_MUSIC_ACTION_SEEK, status));
        ASSERT_EQ(VN_MUSIC_ACTION_SEEKING, status.state);
        ASSERT_NO_FATAL_FAILURE(WaitForHeader());
        ASSERT_EQ(VN_IN_USE, Control(VN_MUSIC_ACTION_RESUME, status));
    }

    void ResumeAfterSeek(Frame paused, Frame generation, Frame& resumed) {
        VnMusicActionStatusV1 status{};
        for (unsigned i = 0; i < 100; ++i) {
            ASSERT_NO_FATAL_FAILURE(Render(1, true));
            ASSERT_EQ(VN_OK, Control(VN_MUSIC_ACTION_QUERY, status));
            if (status.state != VN_MUSIC_ACTION_SEEKING) break;
        }
        ASSERT_EQ(VN_MUSIC_ACTION_PAUSED, status.state);
        ASSERT_EQ(VN_OK, status.result);
        ASSERT_GT(status.transportGeneration, generation);
        ASSERT_EQ(0u, status.positionFrame);
        ASSERT_EQ(VN_OK, Control(VN_MUSIC_ACTION_RESUME, status));
        resumed = status.effectiveMixFrame;
        ASSERT_GE(resumed, pcm.size());
        ASSERT_NO_FATAL_FAILURE(Render(12, true));
        ASSERT_LT(resumed, pcm.size());
        ASSERT_NO_FATAL_FAILURE(SourceOnly(paused));
        for (Frame i = paused; i < resumed; ++i) {
            ASSERT_EQ(0.f, pcm[i]) << i;
            ASSERT_EQ(0.f, right[i]) << i;
        }
    }

    void WaitForHeader() {
        for (unsigned i = 0; i < 120 && !target->enteredHeader.load(); ++i)
            ASSERT_NO_FATAL_FAILURE(Render(1, true));
        ASSERT_TRUE(target->enteredHeader.load());
        EXPECT_FALSE(target->readOnCaller.load());
        EXPECT_EQ(0u, target->heads.load());
    }

    void WaitForPayload() {
        for (unsigned i = 0; i < 120 && !target->entered.load(); ++i) {
            ASSERT_NO_FATAL_FAILURE(Render(1, true));
        }
        ASSERT_TRUE(target->entered.load());
        EXPECT_FALSE(target->readOnCaller.load());
    }

    void SourceOnly(Frame until) const {
        ASSERT_LE(until, pcm.size());
        for (Frame i = start; i < until; ++i) {
            ASSERT_NEAR(source, pcm[i], .00001f) << i;
            ASSERT_EQ(0.f, right[i]) << i;
        }
    }

    void NoTarget() const {
        const auto found = std::find_if(right.begin(), right.end(), [](auto value) { return value != 0; });
        EXPECT_EQ(right.end(), found) << "unexpected target at frame " << (found - right.begin());
    }

    void ExpectFailure(bool started, Frame by = UINT64_MAX) const {
#if HARKEN_ENGINE_DEV
        Frame cursor = 0;
        unsigned failures = 0;
        for (;;) {
            VnMusicTransitionV1 row{};
            row.structSize = sizeof(row);
            ASSERT_EQ(VN_OK, Vn_MonitorReadMusicTransition(cursor, &row));
            if (!row.sequence) break;
            ASSERT_GT(row.sequence, cursor);
            cursor = row.sequence;
            ASSERT_EQ(0u, row.droppedBefore);
            if (row.firing != firing || row.targetId != pack.secondSoundId) continue;
            if (!started) EXPECT_NE(VN_MUSIC_TRANSITION_STARTED, row.stage);
            if (row.stage != VN_MUSIC_TRANSITION_FAILED) continue;
            ++failures;
            EXPECT_NE(VN_OK, row.result);
            EXPECT_EQ(VN_MUSIC_REASON_MEDIA_FAILURE, row.timingReason);
            if (started) EXPECT_EQ(by, row.observedFrame);
            else EXPECT_LE(row.observedFrame, by);
            if (!started) EXPECT_EQ(UINT64_MAX, row.actualStartFrame);
        }
        EXPECT_EQ(1u, failures);
#endif
    }
};

void ExpectTerminalFailure(Host& host, VnResult result, VnActionTerminalReason reason) {
    VnActionFiringInfo info{};
    info.structSize = sizeof(info);
    ASSERT_EQ(VN_OK, Vn_QueryActionFiring(host.firing, &info));
    EXPECT_EQ(VN_ACTION_OUTCOME_FAILED, info.outcome);
    EXPECT_EQ(reason, info.terminalReason);
    VnActionStepResult step{};
    step.structSize = sizeof(step);
    ASSERT_EQ(VN_OK, Vn_QueryActionStep(host.firing, 0, &step));
    EXPECT_EQ(VN_ACTION_STEP_FAILED, step.state);
    EXPECT_EQ(result, step.result);
    VnRuntimeFaultInfoV1 fault{};
    fault.structSize = sizeof(fault);
    ASSERT_EQ(VN_OK, Vn_GetRuntimeFaultInfo(&fault));
    EXPECT_EQ(VN_RUNTIME_FAULT_NONE, fault.category);
}

void ExpectFailedPrefix(Host& host, unsigned length, VnResult failure, VnActionTerminalReason reason) {
    const auto start = host.Onset();
    const auto seam = start + length;
    ASSERT_LT(seam, host.pcm.size());
    EXPECT_NE(0u, seam % block);
    EXPECT_EQ(length, host.Audible());
    for (auto i = start; i < seam; ++i)
        ASSERT_NEAR(source, host.pcm[i], .00001f) << i;
    EXPECT_TRUE(std::all_of(host.pcm.begin() + seam, host.pcm.end(), [](float v) { return v == 0; }));
    EXPECT_TRUE(std::all_of(host.right.begin(), host.right.end(), [](float v) { return v == 0; }));
    ExpectTerminalFailure(host, failure, reason);
    host.CheckEnd(VN_ACTION_OUTCOME_FAILED);
}

TEST(MusicBufferBoundaryHost, QueueSuccessorReportsTheExhaustedResourceWithoutFaultingTheEngine) {
    struct Case { bool streamA, streamB; unsigned voices, streams, steal; };
    constexpr Case cases[]{
        {false, false, 1, 1, 0}, {false, true, 1, 1, 0}, {true, false, 1, 1, 0}, {true, true, 2, 1, 0},
        // Both streams fit but the first music voice cannot yield its seat.
        {true, true, 1, 2, 0}, {true, true, 1, 2, 1}, {true, true, 1, 2, 2},
    };
    for (bool elapsed : {false, true})
    for (const auto [streamA, streamB, voices, streams, steal] : cases) {
        SCOPED_TRACE(::testing::Message() << "elapsed " << elapsed << ", stream A " << streamA
            << ", B " << streamB << ", seats " << voices << ", streams " << streams << ", steal " << steal);
        Host host;
        ScoreBuilder score(host.pack);
        const auto a = score.Sound(.25, source, 0);
        const auto b = score.Sound(.25, 0, body);
        host.pack.streamed = streamA;
        host.pack.additionalMedia.front().stream = streamB;
        host.pack.rootId = score.Group({a, b}, {}, {}).stableId;
        ASSERT_TRUE(host.pack.Build());
        PackBytes init{host.pack.init}, content{host.pack.content};
        auto config = HostConfig();
        config.maxVoices = voices;
        config.maxStreams = streams;
        config.voiceStealPolicy = steal;
        if (elapsed) {
            config.maxParkedVoices = 2;
            config.audibilityParkEnabled = config.elapsedVoiceParkEnabled = 1;
            config.streamReturnWindowFrames = 8192;
        }
        harkentest::EngineSession session(config);
        ASSERT_EQ(VN_OK, session.InitResult());
        ASSERT_NO_FATAL_FAILURE(ActivateFromBytes(host, init, content));
        ASSERT_NO_FATAL_FAILURE(host.Render(90, streamA || streamB));
        // A failed reservation for B must not truncate A to its install
        // boundary. Its last 224 frames lie in the block containing the seam.
        ExpectFailedPrefix(host, rate / 4, voices == 2 ? VN_NO_STREAM : VN_NO_VOICE,
                           VN_ACTION_TERMINAL_CAPACITY);
        // Extra logical rows cannot replace a render seat or consume B's
        // one-shot stream proof when retrying a capacity miss.
        EXPECT_EQ(config.maxVoices, session.Engine()->voices.RenderCapacity());
        EXPECT_EQ(0u, session.Engine()->voices.OccupiedRenderCount());
        EXPECT_EQ(session.Engine()->voices.Capacity(), session.Engine()->voices.AvailableSlotCount());
        EXPECT_EQ(config.maxStreams, session.Engine()->streams.FreeSlotCount());
    }
}

TEST(MusicBufferBoundaryHost, QueueRetriesAPreparedStreamAtItsOriginalSeam) {
    for (bool streamA : {false, true}) {
        SCOPED_TRACE(streamA);
        Host host;
        ScoreBuilder score(host.pack);
        const auto a = score.Sound(.25, source, 0);
        auto samples = Fixture::Stereo(rate / 4, 0, body);
        samples[rate / 4] = head;
        const auto b = host.pack.AddSound(host.pack.secondSoundId, std::move(samples), true);
        host.pack.streamed = streamA;
        host.pack.rootId = score.Group({a, b}, {}, {}).stableId;
        ASSERT_TRUE(host.pack.Build());
        PackBytes init{host.pack.init}, content{host.pack.content};
        auto config = HostConfig();
        config.maxVoices = 2;
        config.maxStreams = streamA ? 2 : 1;
        config.maxParkedVoices = 2;
        config.audibilityParkEnabled = config.elapsedVoiceParkEnabled = 1;
        config.streamReturnWindowFrames = 8192;
        config.voiceStealPolicy = 1;
        harkentest::EngineSession session(config);
        ASSERT_EQ(VN_OK, session.InitResult());
        ASSERT_NO_FATAL_FAILURE(ActivateFromBytes(host, init, content));
        ASSERT_NO_FATAL_FAILURE(host.Render(8, true));
        const auto start = host.Onset();
        ASSERT_LT(start, host.pcm.size());
        auto* engine = session.Engine();
        // Refuse the first private install after reserving its seat, before publication.
        engine->forceTimelineInheritedStopPreparationRefusalForTest = true;
        ASSERT_NO_FATAL_FAILURE(host.Render(120, true));
        ASSERT_FALSE(engine->forceTimelineInheritedStopPreparationRefusalForTest);
        ASSERT_LE(start + rate / 2, host.pcm.size());
        for (auto frame = start; frame < start + rate / 2; ++frame) {
            const bool first = frame < start + rate / 4;
            ASSERT_NEAR(first ? source : 0.f, host.pcm[frame], .00001f) << frame;
            const auto expected = first ? 0.f : frame == start + rate / 4 ? head : body;
            ASSERT_NEAR(expected, host.right[frame], .00001f) << frame;
        }
        host.CheckEnd(VN_ACTION_OUTCOME_SUCCEEDED);
        EXPECT_EQ(config.maxStreams, engine->streams.FreeSlotCount());
        EXPECT_EQ(0u, engine->voices.OccupiedRenderCount());
    }
}

TEST(MusicBufferBoundaryHost, FailedSecondTrackCutsTheLongTrackAtItsExactDecisionFrame) {
    struct Case { bool stream; int tick; VnResult failure; VnActionTerminalReason reason; };
    constexpr Case cases[]{
        {false, 481, VN_NO_VOICE, VN_ACTION_TERMINAL_CAPACITY},
        {true, 481, VN_NO_VOICE, VN_ACTION_TERMINAL_CAPACITY},
        {true, 482, VN_BAD_STREAM_FILE, VN_ACTION_TERMINAL_MEDIA_NOT_READY},
        {true, 482, VN_BACKPRESSURE, VN_ACTION_TERMINAL_DEADLINE},
    };
    for (const auto [stream, tick, failure, reason] : cases) {
        SCOPED_TRACE(::testing::Message() << "stream " << stream << ", failure " << failure);
        Host host;
        ScoreBuilder score(host.pack);
        const auto a = score.Sound(1, source, 0);
        const auto b = score.Sound(.25, 0, body);
        host.pack.additionalMedia.front().stream = stream;
        auto& music = host.pack.music;
        music.tracks.push_back({m::absent, {0, 1}});
        music.clips.push_back({ObjectId(15810), 3, 5, 0, 0, 0, 0, 1920});
        const auto first = score.Add(Kind::Track, 0, {a});
        music.tracks.push_back({m::absent, {1, 1}});
        music.clips.push_back({ObjectId(15811), 3, 6, 0, 0, 0, tick, 480});
        const auto second = score.Add(Kind::Track, 1, {b});
        music.segments.push_back({{0, 1920, 1920}, {}});
        host.pack.rootId = score.Add(Kind::Segment, 0, {first, second}).stableId;
        ASSERT_TRUE(host.pack.Build());
        PackBytes init{host.pack.init}, content{host.pack.content};
        auto config = HostConfig();
        config.maxVoices = failure == VN_NO_VOICE ? 1 : 2;
        harkentest::EngineSession session(config);
        ASSERT_EQ(VN_OK, session.InitResult());
        if (stream) ASSERT_NO_FATAL_FAILURE(content.Locate(host.pack.additionalMedia.front().planar));
        ASSERT_NO_FATAL_FAILURE(ActivateFromBytes(host, init, content));
        content.failPayload.store(failure == VN_BAD_STREAM_FILE);
        content.hold.store(failure == VN_BACKPRESSURE);
        host.Render(90, stream);
        content.hold.store(false);
        ASSERT_FALSE(::testing::Test::HasFatalFailure());
        if (failure == VN_BAD_STREAM_FILE) EXPECT_TRUE(content.rejected.load());
        if (failure == VN_BACKPRESSURE) EXPECT_TRUE(content.entered.load());
        ExpectFailedPrefix(host, tick * 25, failure, reason);
        EXPECT_EQ(config.maxVoices, session.Engine()->voices.AvailableSlotCount());
    }
}

TEST(MusicBufferBoundaryHost, QueueSecondItemHasNoGapAndNeverReopensItsExternalMedia) {
    for (const auto supply : {Supply::Resident, Supply::First}) {
        SCOPED_TRACE(static_cast<int>(supply));
        Boundary scene;
        ASSERT_NO_FATAL_FAILURE(scene.Start(Layout::Queue, true, supply));
        if (supply == Supply::First) {
            ASSERT_NO_FATAL_FAILURE(scene.WaitForPayload());
            ASSERT_LT(scene.pcm.size(), scene.seam);
            scene.target->hold.store(false);
        }
        ASSERT_NO_FATAL_FAILURE(scene.Until(scene.seam + 2 * block));
        ASSERT_NO_FATAL_FAILURE(scene.SourceOnly(scene.seam));
        Sample(scene, scene.seam, 0, head);
        Sample(scene, scene.seam + 1, 0, body);
        EXPECT_EQ(1u, scene.opens.load());
        ASSERT_NO_FATAL_FAILURE(scene.Stop());
    }
}

void CheckLateFixed(Layout kind) {
    Boundary scene;
    ASSERT_NO_FATAL_FAILURE(scene.Start(kind, kind == Layout::Queue));
    ASSERT_NO_FATAL_FAILURE(scene.WaitForPayload());
    ASSERT_NO_FATAL_FAILURE(scene.Until(scene.seam + 4 * block));
    ASSERT_NO_FATAL_FAILURE(scene.SourceOnly(scene.seam));
    scene.ExpectFailure(false, scene.seam);
    scene.target->hold.store(false);
    ASSERT_NO_FATAL_FAILURE(scene.Render(36, true));
    scene.NoTarget();
    EXPECT_TRUE(std::all_of(scene.pcm.begin() + scene.seam, scene.pcm.end(), [](float v) { return v == 0; }));
    ExpectTerminalFailure(scene, VN_BACKPRESSURE, VN_ACTION_TERMINAL_DEADLINE);
    scene.CheckEnd(VN_ACTION_OUTCOME_FAILED);
}

TEST(MusicBufferBoundaryHost, MissedExternalQueueEntryFailsWithoutPlayingOnlyTheSuffix) {
    CheckLateFixed(Layout::Queue);
}

TEST(MusicBufferBoundaryHost, MissedEmbeddedClipFailsWithoutPlayingOnlyTheSuffix) {
    CheckLateFixed(Layout::Track);
}

void CheckMissedAdjacentClip(unsigned ring) {
    Boundary scene;
    ASSERT_NO_FATAL_FAILURE(scene.Start(Layout::Adjacent, false, Supply::First, ring));
    if (!ring) {
        ASSERT_NO_FATAL_FAILURE(scene.WaitForPayload());
    }
    const auto marker = scene.seam - 125;
    ASSERT_EQ(marker / block, scene.seam / block);
    ASSERT_LT(scene.pcm.size(), marker);
    ASSERT_NO_FATAL_FAILURE(scene.Until(scene.seam + 4 * block));
    if (ring) EXPECT_FALSE(scene.target->entered.load());
    scene.ExpectFailure(false, scene.seam);
    scene.target->hold.store(false);
    ASSERT_NO_FATAL_FAILURE(scene.Render(36, true));
    scene.NoTarget();
    EXPECT_TRUE(std::all_of(scene.pcm.begin() + scene.seam, scene.pcm.end(), [](float v) { return v == 0; }));
    scene.CheckEnd(VN_ACTION_OUTCOME_FAILED);
    ASSERT_NO_FATAL_FAILURE(scene.SourceOnly(marker));
    for (Frame i = marker; i < scene.seam; ++i) {
        ASSERT_NEAR(companion, scene.pcm[i], .00001f) << i;
        ASSERT_EQ(0.f, scene.right[i]) << i;
    }
}

TEST(MusicBufferBoundaryHost, MissedStreamingClipCannotSuppressThePriorAttackInTheSameQuantum) {
    CheckMissedAdjacentClip(0);
}

TEST(MusicBufferBoundaryHost, ImmediateStreamCapacityFailureCannotSuppressThePriorAttack) {
    CheckMissedAdjacentClip(block / 2);
}

TEST(MusicBufferBoundaryHost, LateLiveTargetCannotArtificiallyExtendAFiniteSource) {
    Boundary scene;
    ASSERT_NO_FATAL_FAILURE(scene.Start(Layout::Live, false));
    ASSERT_NO_FATAL_FAILURE(scene.WaitForPayload());
    ASSERT_NO_FATAL_FAILURE(scene.Until(scene.seam + 4 * block));
    ASSERT_NO_FATAL_FAILURE(scene.SourceOnly(scene.seam));
    scene.ExpectFailure(false, scene.seam);
    scene.target->hold.store(false);
    ASSERT_NO_FATAL_FAILURE(scene.Render(36, true));
    scene.NoTarget();
    EXPECT_TRUE(std::all_of(scene.pcm.begin() + scene.seam, scene.pcm.end(), [](float v) { return v == 0; }));
    scene.Stop();
}

TEST(MusicBufferBoundaryHost, ExternalReadFailureLeavesLoopingSourceAvailableForReselection) {
    Boundary scene;
    ASSERT_NO_FATAL_FAILURE(scene.Start(Layout::LoopingLive, true));
    ASSERT_NO_FATAL_FAILURE(scene.WaitForPayload());
    ASSERT_NO_FATAL_FAILURE(scene.Until(scene.seam + 8 * block));
    ASSERT_NO_FATAL_FAILURE(scene.SourceOnly(scene.pcm.size()));
    scene.target->failPayload.store(true);
    scene.target->hold.store(false);
    ASSERT_NO_FATAL_FAILURE(scene.Render(24, true));
    ASSERT_TRUE(scene.target->rejected.load());
    ASSERT_NO_FATAL_FAILURE(scene.SourceOnly(scene.pcm.size()));
    scene.ExpectFailure(false);
    ASSERT_EQ(VN_OK, Vn_SetValue(scene.pack.variableId, 0.f));
    ASSERT_NO_FATAL_FAILURE(scene.Render(8, true));
    ASSERT_EQ(VN_OK, Vn_SetValue(scene.pack.variableId, 1.f));
    ASSERT_NO_FATAL_FAILURE(scene.Render(32, true));
    const auto first = std::find_if(scene.right.begin(), scene.right.end(), [](float v) { return v != 0; });
    ASSERT_NE(scene.right.end(), first);
    const Frame at = first - scene.right.begin();
    ASSERT_NO_FATAL_FAILURE(scene.SourceOnly(at));
    Sample(scene, at, 0, head);
    Sample(scene, at + 1, 0, body);
    scene.Stop();
}

TEST(MusicBufferBoundaryHost, StarvationAfterTheFirstChunkIsReportedAtTheFirstMissingFrame) {
    Boundary scene;
    ASSERT_NO_FATAL_FAILURE(scene.Start(Layout::Live, false, Supply::Second));
    ASSERT_NO_FATAL_FAILURE(scene.Render(56, true));
    ASSERT_TRUE(scene.target->enteredSeek.load());
    const auto first = std::find_if(scene.right.begin(), scene.right.end(), [](float v) { return v != 0; });
    ASSERT_NE(scene.right.end(), first);
    const Frame at = first - scene.right.begin();
    Sample(scene, at, 0, head);
    ASSERT_NO_FATAL_FAILURE(scene.SourceOnly(at));
    ASSERT_LT(at + scene.target->chunkFrames, scene.right.size());
    const auto dry = std::find(first, scene.right.end(), 0.f);
    ASSERT_NE(scene.right.end(), dry);
    const Frame missing = dry - scene.right.begin();
    ASSERT_GE(missing - at, scene.target->chunkFrames - 1);
    ASSERT_LE(missing - at, scene.target->chunkFrames);
    for (Frame i = at + 1; i < missing; ++i)
        ASSERT_NEAR(body, scene.right[i], .00001f) << i;
    scene.ExpectFailure(true, missing);
    scene.target->holdSeek.store(false);
    ASSERT_NO_FATAL_FAILURE(scene.Render(16, true));
    ExpectTerminalFailure(scene, VN_DEVICE_ERROR, VN_ACTION_TERMINAL_RUNTIME_ERROR);
    scene.CheckEnd(VN_ACTION_OUTCOME_FAILED);
}

TEST(MusicBufferBoundaryHost, EarlierResidentClipAndItsStreamingNeighborShareOnePreparationWindow) {
    Boundary scene;
    ASSERT_NO_FATAL_FAILURE(scene.Start(Layout::Adjacent, false));
    ASSERT_NO_FATAL_FAILURE(scene.WaitForPayload());
    // Both attacks are in the same device quantum. Hold the worker until
    // a real payload read is pending, then let it finish before rendering.
    const Frame marker = scene.seam - 125;
    ASSERT_EQ(marker / block, scene.seam / block);
    ASSERT_LT(scene.pcm.size(), marker);
    scene.target->hold.store(false);
    for (unsigned i = 0; i < 250 && !scene.target->heads.load(); ++i)
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    ASSERT_EQ(1u, scene.target->heads.load());
    ASSERT_NO_FATAL_FAILURE(scene.Until(scene.seam + 2 * block));
    ASSERT_NO_FATAL_FAILURE(scene.SourceOnly(marker));
    for (Frame i = marker; i < scene.seam; ++i) {
        ASSERT_NEAR(companion, scene.pcm[i], .00001f) << i;
        ASSERT_EQ(0.f, scene.right[i]) << i;
    }
    Sample(scene, scene.seam, 0, head);
    Sample(scene, scene.seam + 1, 0, body);
    scene.Stop();
}

TEST(MusicBufferBoundaryHost, ResidentAndColdTargetStemsCanOnlyReplaceTheirSourceTogether) {
    for (const bool fail : {false, true}) {
        SCOPED_TRACE(fail);
        Boundary scene;
        ASSERT_NO_FATAL_FAILURE(scene.Start(Layout::Stems, false));
        ASSERT_NO_FATAL_FAILURE(scene.WaitForPayload());
        ASSERT_NO_FATAL_FAILURE(scene.Render(16, true));
        ASSERT_NO_FATAL_FAILURE(scene.SourceOnly(scene.pcm.size()));
        scene.target->failPayload.store(fail);
        scene.target->hold.store(false);
        ASSERT_NO_FATAL_FAILURE(scene.Render(32, true));
        EXPECT_EQ(fail, scene.target->rejected.load());
        if (fail) {
            ASSERT_NO_FATAL_FAILURE(scene.SourceOnly(scene.pcm.size()));
        } else {
            const auto first = std::find_if(scene.right.begin(), scene.right.end(), [](float v) { return v != 0; });
            ASSERT_NE(scene.right.end(), first);
            const auto at = first - scene.right.begin();
            ASSERT_NO_FATAL_FAILURE(scene.SourceOnly(at));
            Sample(scene, at, companion, head);
            Sample(scene, at + 1, companion, body);
        }
        scene.Stop();
    }
}

TEST(MusicBufferBoundaryHost, InitialStemsWaitTogetherAndCancelledStartsLeaveNoReaders) {
    for (const bool cancel : {false, true}) {
        SCOPED_TRACE(cancel);
        Boundary scene;
        ASSERT_NO_FATAL_FAILURE(scene.Start(Layout::InitialStems, false));
        ASSERT_NO_FATAL_FAILURE(scene.WaitForPayload());
        ASSERT_EQ(scene.pcm.size(), scene.Onset());
        ASSERT_NO_FATAL_FAILURE(scene.NoTarget());
        if (cancel) {
            ASSERT_NO_FATAL_FAILURE(scene.Stop());
            for (unsigned i = 0; i < 100 && !scene.target->cancelled.load(); ++i)
                ASSERT_NO_FATAL_FAILURE(scene.Render(1, true));
            EXPECT_TRUE(scene.target->cancelled.load());
            ASSERT_EQ(scene.pcm.size(), scene.Onset());
            ASSERT_NO_FATAL_FAILURE(scene.NoTarget());
        }
        const auto released = scene.pcm.size();
        scene.target->hold.store(false);
        if (cancel) {
            VnPostActionDesc post{};
            post.structSize = sizeof(post);
            post.actionId = scene.pack.actionId;
            ASSERT_EQ(VN_OK, Vn_PostAction(&post, &scene.firing));
        }
        ASSERT_NO_FATAL_FAILURE(scene.Render(32, true));
        const auto at = scene.Onset();
        ASSERT_GE(at, released);
        ASSERT_LT(at + 1, scene.pcm.size());
        ASSERT_TRUE(std::all_of(scene.right.begin(), scene.right.begin() + at, [](float v) { return v == 0; }));
        Sample(scene, at, source, head);
        Sample(scene, at + 1, source, body);
        EXPECT_EQ(1u, scene.target->heads.load());
        scene.Stop();
    }
}

TEST(MusicBufferBoundaryHost, FirstBlockNeedsTheCompleteFastSourceWindowBeforeItCanStart) {
    Host host;
    auto& f = host.pack;
    f.MakeSegment(Fixture::Stereo(2 * rate, body, 0), true);
    f.samples.front() = head;
    constexpr auto pitch = HK_PACK_PROPERTY_PITCH - 1;
    f.properties.front().payload.presentMask |= UINT64_C(1) << pitch;
    f.properties.front().payload.values[pitch].bits = std::bit_cast<std::uint32_t>(4800.f);
    ASSERT_TRUE(f.Build());
    PackBytes init{f.init}, content{f.content};
    ASSERT_NO_FATAL_FAILURE(content.Locate(f.samples));
    constexpr unsigned quantum = 512;
    auto config = HostConfig();
    config.blockFrames = quantum;
    // The public configuration rounds to 8192 frames, exactly one quantum.
    config.streamRingFrames = 4097;
    config.prebufferMs = 1;
    harkentest::EngineSession session(config);
    ASSERT_EQ(VN_OK, session.InitResult());
    ASSERT_NO_FATAL_FAILURE(ActivateFromBytes(host, init, content, &content, true));
    auto render = [&] {
        std::array<float, 2 * quantum> buffer{};
        ASSERT_EQ(VN_OK, Vn_RenderHostOutput(buffer.data(), quantum, 2));
        ASSERT_EQ(VN_OK, Vn_Update());
        for (unsigned i = 0; i < quantum; ++i) host.pcm.push_back(buffer[2 * i]);
        harkentest::ElapseHostFrames(quantum);
    };
    for (unsigned i = 0; i < 24; ++i) ASSERT_NO_FATAL_FAILURE(render());
    EXPECT_TRUE(content.enteredSeek.load());
    EXPECT_EQ(host.pcm.size(), host.Onset()) << "a partial quantum escaped the prebuffer gate";
    const auto released = host.pcm.size();
    content.holdSeek.store(false);
    for (unsigned i = 0; i < 32; ++i) ASSERT_NO_FATAL_FAILURE(render());
    const auto start = host.Onset(released);
    ASSERT_LE(start + quantum, host.pcm.size());
    EXPECT_NEAR(head, host.pcm[start], .00001f);
    for (unsigned i = 1; i < quantum; ++i) ASSERT_NEAR(body, host.pcm[start + i], .00001f) << i;
}


void CheckLastWritableLivePage(Layout layout) {
    Boundary scene;
    ASSERT_NO_FATAL_FAILURE(scene.Start(layout, true));
    ASSERT_NO_FATAL_FAILURE(scene.WaitForPayload());
    const bool aligned = layout == Layout::AlignedExit || layout == Layout::AlignedImmediate;
    ASSERT_NO_FATAL_FAILURE(scene.Until(scene.seam - (aligned ? 4 : 5) * block));
    scene.target->hold.store(false);
    if (layout != Layout::AlignedExit) {
        for (unsigned i = 0; i < 500 && !scene.target->heads.load(); ++i)
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        ASSERT_EQ(1u, scene.target->heads.load());
    }
    ASSERT_EQ(VN_OK, scene.session->Engine()->streams.SyncServe());
    ASSERT_NO_FATAL_FAILURE(scene.Render(16, true));
    const auto expected = layout == Layout::AlignedExit ? .1875f : head;
    const auto first = std::find(scene.right.begin(), scene.right.end(), expected);
    ASSERT_NE(first, scene.right.end());
    const auto at = static_cast<Frame>(first - scene.right.begin());
    EXPECT_LE(at, scene.seam);
    if (aligned || layout == Layout::FiniteExit) EXPECT_EQ(scene.seam, at);
    ASSERT_NO_FATAL_FAILURE(scene.SourceOnly(at));
    Sample(scene, at, 0, expected);
    Sample(scene, at + 1, 0, body);
    EXPECT_EQ(1u, scene.opens.load());
    scene.Stop();
}

TEST(MusicBufferBoundaryHost, ImmediateEntryUsesLastWritablePageAtExactExitPoint) {
    CheckLastWritableLivePage(Layout::AlignedImmediate);
}

TEST(MusicBufferBoundaryHost, SamePositionUsesLastWritablePageAtExactExitPoint) {
    CheckLastWritableLivePage(Layout::AlignedExit);
}

TEST(MusicBufferBoundaryHost, CoveredLiveExitUsesLastWritablePageOfFiniteQueue) {
    CheckLastWritableLivePage(Layout::FiniteExit);
}

TEST(MusicBufferBoundaryHost, LateImmediateTargetUsesLastWritablePageBeforeSourceEnds) {
    CheckLastWritableLivePage(Layout::Live);
}

TEST(MusicBufferBoundaryHost, LoopingQueueContinuesUntilItsLateReplacementCanPlayFromTheHead) {
    Boundary scene;
    ASSERT_NO_FATAL_FAILURE(scene.Start(Layout::LoopingLive, true));
    ASSERT_NO_FATAL_FAILURE(scene.WaitForPayload());
    ASSERT_NO_FATAL_FAILURE(scene.Until(scene.seam + extent + 4 * block));
    ASSERT_NO_FATAL_FAILURE(scene.SourceOnly(scene.pcm.size()));
    scene.target->hold.store(false);
    ASSERT_NO_FATAL_FAILURE(scene.Render(32, true));
    const auto first = std::find_if(scene.right.begin(), scene.right.end(), [](float v) { return v != 0; });
    ASSERT_NE(first, scene.right.end());
    const auto at = static_cast<Frame>(first - scene.right.begin());
    ASSERT_NO_FATAL_FAILURE(scene.SourceOnly(at));
    Sample(scene, at, 0, head);
    Sample(scene, at + 1, 0, body);
    EXPECT_EQ(1u, scene.opens.load());
    scene.Stop();
}

TEST(MusicBufferBoundaryHost, AWindowLargerThanTheRingRejectsOnlyTheLiveTarget) {
    Boundary scene;
    ASSERT_NO_FATAL_FAILURE(scene.Start(Layout::Live, false, Supply::First, block / 2));
    ASSERT_NO_FATAL_FAILURE(scene.Until(scene.seam + 3 * block));
    ASSERT_NO_FATAL_FAILURE(scene.SourceOnly(scene.seam));
    scene.ExpectFailure(false, scene.seam);
    scene.NoTarget();
    scene.Stop();
}

TEST(MusicBufferBoundaryHost, RevertingALiveChoiceCancelsTheExternalHeaderBeforePayload) {
    Boundary scene;
    ASSERT_NO_FATAL_FAILURE(scene.Start(Layout::LoopingLive, true, Supply::Header));
    ASSERT_NO_FATAL_FAILURE(scene.WaitForHeader());
    // Different due frames prevent the host from folding the two writes.
    ASSERT_NO_FATAL_FAILURE(scene.Render(4, true));
    ASSERT_EQ(VN_OK, Vn_SetValue(scene.pack.variableId, 0.f));
    ASSERT_NO_FATAL_FAILURE(scene.Render(32, true));
    EXPECT_TRUE(scene.target->cancelled.load());
    scene.target->holdHeader.store(false);
    ASSERT_NO_FATAL_FAILURE(scene.Until(scene.seam + 8 * block));
    ASSERT_NO_FATAL_FAILURE(scene.SourceOnly(scene.pcm.size()));
    EXPECT_EQ(1u, scene.opens.load());
    EXPECT_EQ(0u, scene.target->heads.load());
    scene.NoTarget();
    scene.Stop();
}

TEST(MusicBufferBoundaryHost, FailedExternalHeaderRejectsOnlyTheTargetAndCanBeReopened) {
    Boundary scene;
    ASSERT_NO_FATAL_FAILURE(scene.Start(Layout::LoopingLive, true, Supply::Header));
    ASSERT_NO_FATAL_FAILURE(scene.WaitForHeader());
    scene.target->failHeader.store(true);
    scene.target->holdHeader.store(false);
    ASSERT_NO_FATAL_FAILURE(scene.Until(scene.seam + 8 * block));
    ASSERT_TRUE(scene.target->rejected.load());
    ASSERT_NO_FATAL_FAILURE(scene.SourceOnly(scene.pcm.size()));
    EXPECT_EQ(1u, scene.opens.load());
    EXPECT_EQ(0u, scene.target->heads.load());
    scene.ExpectFailure(false);
    ASSERT_EQ(VN_OK, Vn_SetValue(scene.pack.variableId, 0.f));
    ASSERT_NO_FATAL_FAILURE(scene.Render(8, true));
    ASSERT_EQ(VN_OK, Vn_SetValue(scene.pack.variableId, 1.f));
    ASSERT_NO_FATAL_FAILURE(scene.Render(32, true));
    const auto first = std::find_if(scene.right.begin(), scene.right.end(), [](float v) { return v != 0; });
    ASSERT_NE(first, scene.right.end());
    const auto at = static_cast<Frame>(first - scene.right.begin());
    ASSERT_NO_FATAL_FAILURE(scene.SourceOnly(at));
    Sample(scene, at, 0, head);
    Sample(scene, at + 1, 0, body);
    EXPECT_EQ(2u, scene.opens.load());
    EXPECT_EQ(1u, scene.target->heads.load());
    scene.Stop();
}

TEST(MusicBufferBoundaryHost, ARevisedPendingTargetUsesItsNewExternalReaderAndKeepsTheActiveSource) {
    Boundary revision, scene;
    auto config = HostConfig();
    config.prebufferMs = 1;
    scene.session = std::make_unique<harkentest::EngineSession>(config);
    ASSERT_EQ(VN_OK, scene.session->InitResult());
    VnCanonicalPackSetActivationReportV1 report{};
    VnPackHandle content{};
    const auto activate = [&](Boundary& data, unsigned version, float marker, float sustain) {
        auto& f = data.pack;
        ScoreBuilder score(f);
        const auto active = score.Sound(2, source, 0);
        auto target = Fixture::Stereo(rate, 0, sustain);
        target[rate] = marker;
        const auto replacement = f.AddSound(f.secondSoundId, std::move(target), true);
        f.rootId = score.Group({active, replacement}, f.variableId, {{.exitAt = m::ExitAt::Immediate}}).stableId;
        f.externalMediaId = f.secondSoundId;
        f.revision = version;
        ASSERT_TRUE(f.Build());
        data.target = &data.external;
        ASSERT_NO_FATAL_FAILURE(data.target->Locate(f.additionalMedia.front().planar));
        const VnMediaSourceResolverV1 resolver{sizeof(VnMediaSourceResolverV1), 0, &data, &Boundary::Resolve,
            +[](void* context) { ++static_cast<Boundary*>(context)->releases; }};
        ASSERT_EQ(VN_OK, Vn_SetMediaSourceResolverV1(&resolver));
        data.resolverInstalled = true;
        ASSERT_EQ(VN_OK, Activate(f, report, nullptr, &content));
        data.target->readOnCaller.store(false);
    };
    ASSERT_NO_FATAL_FAILURE(activate(scene, 1, .75f, .5f));
    VnPostActionDesc post{};
    post.structSize = sizeof(post);
    post.actionId = scene.pack.actionId;
    ASSERT_EQ(VN_OK, Vn_PostAction(&post, &scene.firing));
    ASSERT_NO_FATAL_FAILURE(scene.Render(20, true));
    scene.start = scene.Onset();
    ASSERT_LT(scene.start, scene.pcm.size());
    scene.target->hold.store(true);
    ASSERT_EQ(VN_OK, Vn_SetValue(scene.pack.variableId, 1.f));
    ASSERT_NO_FATAL_FAILURE(scene.WaitForPayload());
    ASSERT_NO_FATAL_FAILURE(scene.Render(12, true));
    ASSERT_NO_FATAL_FAILURE(scene.SourceOnly(scene.pcm.size()));
    ASSERT_NO_FATAL_FAILURE(activate(revision, 2, head, body));
    ASSERT_NO_FATAL_FAILURE(scene.Render(48, true));
    EXPECT_TRUE(scene.target->cancelled.load());
    scene.target->hold.store(false);
    const auto first = std::find_if(scene.right.begin(), scene.right.end(), [](float v) { return v != 0; });
    ASSERT_NE(first, scene.right.end());
    const auto at = static_cast<Frame>(first - scene.right.begin());
    ASSERT_NO_FATAL_FAILURE(scene.SourceOnly(at));
    Sample(scene, at, 0, head);
    Sample(scene, at + 1, 0, body);
    EXPECT_EQ(0u, scene.target->heads.load());
    EXPECT_EQ(1u, revision.target->heads.load());
    EXPECT_EQ(1u, scene.opens.load());
    EXPECT_EQ(1u, revision.opens.load());
    EXPECT_FALSE(revision.external.readOnCaller.load());
    scene.Stop();
}

TEST(MusicBufferBoundaryHost, AnUnresolvedHeaderDoesNotOutliveAFiniteSource) {
    Boundary scene;
    ASSERT_NO_FATAL_FAILURE(scene.Start(Layout::Live, true, Supply::Header));
    ASSERT_NO_FATAL_FAILURE(scene.WaitForHeader());
    ASSERT_NO_FATAL_FAILURE(scene.Until(scene.seam + 4 * block));
    ASSERT_NO_FATAL_FAILURE(scene.SourceOnly(scene.seam));
    scene.ExpectFailure(false, scene.seam);
    EXPECT_TRUE(scene.target->cancelled.load());
    scene.target->holdHeader.store(false);
    ASSERT_NO_FATAL_FAILURE(scene.Render(36, true));
    EXPECT_TRUE(std::all_of(scene.pcm.begin() + scene.seam, scene.pcm.end(), [](float v) { return v == 0; }));
    EXPECT_EQ(0u, scene.target->heads.load());
    scene.NoTarget();
    scene.Stop();
}

TEST(MusicBufferBoundaryHost, RevertingAPausedSeekCancelsItsSupersededExternalHeader) {
    Boundary scene;
    Frame paused{}, generation{}, resumed{};
    ASSERT_NO_FATAL_FAILURE(scene.BeginPausedSeek(paused, generation));
    ASSERT_EQ(VN_OK, Vn_SetValue(scene.pack.variableId, 0.f));
    ASSERT_NO_FATAL_FAILURE(scene.ResumeAfterSeek(paused, generation, resumed));
    EXPECT_TRUE(scene.target->cancelled.load());
    scene.target->holdHeader.store(false);
    ASSERT_NO_FATAL_FAILURE(scene.Until(resumed + extent + 4 * block));
    for (Frame i = resumed; i < scene.pcm.size(); ++i)
        ASSERT_NEAR(source, scene.pcm[i], .00001f) << i;
    EXPECT_EQ(1u, scene.opens.load());
    EXPECT_EQ(0u, scene.target->heads.load());
    scene.NoTarget();
    scene.Stop();
}

TEST(MusicBufferBoundaryHost, ADelayedWriteAcceptedDuringTheHeaderReadSurvivesSeek) {
    Boundary scene;
    Frame paused{}, generation{}, resumed{};
    // The second action writes only a value. No other play can mask a lost wakeup.
    const auto step = Fixture::Set(scene.pack.variableId, 0.f, 400000000);
    ActionProgramViewV1 restore{};
    restore.actionStableId = ObjectId(harkentest::packfoundation::kActionBase + 1);
    restore.steps = &step;
    restore.stepCount = restore.expandedStepOccurrenceCount = restore.expandedFiringCount = 1;
    restore.directFeatureMask = restore.transitiveFeatureMask = 1u;
    restore.programSemanticFingerprint = ComputeActionProgramFingerprintV1(restore);
    ASSERT_NO_FATAL_FAILURE(scene.BeginPausedSeek(paused, generation, &restore));
    VnPostActionDesc post{};
    post.structSize = sizeof(post);
    post.actionId = restore.actionStableId;
    VnActionFiringHandle writer{};
    const Frame sent = scene.pcm.size();
    ASSERT_EQ(VN_OK, Vn_PostAction(&post, &writer));
    ASSERT_NE(0u, writer);
    scene.target->holdHeader.store(false);
    ASSERT_NO_FATAL_FAILURE(scene.ResumeAfterSeek(paused, generation, resumed));
    ASSERT_LT(resumed + block, sent + frame(.4));
    ASSERT_NO_FATAL_FAILURE(scene.Until(sent + frame(.5)));
    VnActionFiringInfo info{};
    info.structSize = sizeof(info);
    ASSERT_EQ(VN_OK, Vn_QueryActionFiring(writer, &info));
    ASSERT_EQ(VN_ACTION_OUTCOME_SUCCEEDED, info.outcome);
    EXPECT_EQ(VN_OK, Vn_ReleaseActionFiring(writer));
    Sample(scene, resumed, 0.f, head);
    const auto first = std::find_if(scene.pcm.begin() + resumed, scene.pcm.end(), [](float v) { return v != 0; });
    ASSERT_NE(first, scene.pcm.end());
    const auto restored = static_cast<Frame>(first - scene.pcm.begin());
    EXPECT_GE(restored, sent + frame(.4));
    EXPECT_LT(restored, sent + frame(.45));
    for (Frame i = resumed + 1; i < restored; ++i)
        ASSERT_NEAR(body, scene.right[i], .00001f) << i;
    for (Frame i = restored; i < scene.pcm.size(); ++i) {
        ASSERT_NEAR(source, scene.pcm[i], .00001f) << i;
        ASSERT_EQ(0.f, scene.right[i]) << i;
    }
    scene.Stop();
}
} // namespace
