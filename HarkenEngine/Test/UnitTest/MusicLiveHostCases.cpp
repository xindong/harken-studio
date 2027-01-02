#include "container/MusicRuntime.h"
#include "Common/MusicScore.h"
#if HARKEN_ENGINE_DEV
#include <harken/HarkenDevelopment.h>
#include "TimelineControl.h"
#endif

namespace {
using namespace harkentest::musichost;
using Exit = m::ExitAt;
using Enter = m::EnterAt;
using Late = m::Late;
constexpr m::Fade beatOut{.enabled = 1, .offsetNs = -500000000, .durationNs = 500000000};
constexpr m::Fade halfSecond{.enabled = 1, .durationNs = 500000000};
constexpr m::Endpoint thirdChild{m::EndpointKind::Child, 2};

struct Scene : Host {
    ScoreBuilder score{pack};
    std::uint64_t start = 0;
    std::unique_ptr<harkentest::EngineSession> session;

    void Start(Ref music, VnConfig config = HostConfig()) {
        pack.rootId = music.stableId;
        session = std::make_unique<harkentest::EngineSession>(config);
        ASSERT_EQ(VN_OK, session->InitResult());
        ASSERT_NE(nullptr, harken::detail::ActiveEngine());
        ASSERT_NO_FATAL_FAILURE(ActivateAndPlay());
        ASSERT_NO_FATAL_FAILURE(Render(20));
        start = Onset();
        ASSERT_LT(start, pcm.size());
    }
    void Change(double when, float value) {
        ASSERT_NO_FATAL_FAILURE(WriteAt(*this, start + frame(when), pack.variableId, value));
    }
    void Through(double when) {
        ASSERT_NO_FATAL_FAILURE(RenderTo(start + frame(when) + 1));
    }
    void Check(double when, float l, float r, int offset = 0) const {
        SCOPED_TRACE(when);
        Sample(*this, start + frame(when) + offset, l, r);
    }
    std::uint64_t FirstRight(double from = 0) const {
        const auto first = right.begin() + std::min<std::uint64_t>(right.size(), start + frame(from));
        return std::find_if(first, right.end(), [](float s) { return s != 0.f; }) - right.begin();
    }
#if HARKEN_ENGINE_DEV
    std::vector<VnMusicTransitionV1> Journal(VnObjectId owner = {}) const {
        std::vector<VnMusicTransitionV1> result;
        std::uint64_t cursor = 0;
        for (;;) {
            VnMusicTransitionV1 row{};
            row.structSize = sizeof(row);
            const auto read = Vn_MonitorReadMusicTransition(cursor, &row);
            EXPECT_EQ(VN_OK, read);
            if (read != VN_OK || !row.sequence || row.sequence <= cursor) break;
            EXPECT_EQ(0u, row.droppedBefore);
            cursor = row.sequence;
            if (row.firing == firing && row.ownerId == (owner == VnObjectId{} ? pack.rootId : owner))
                result.push_back(row);
        }
        return result;
    }
#endif

    void World(m::Rule enter = {.exitAt = Exit::NextBar, .fadeOut = beatOut},
               Exit leave = Exit::ExitPoint, bool pickup = true) {
        const auto explore = score.Loop(score.Part(.25f, 0, 16, false, 2));
        const auto battle = score.Loop(score.Part(0, .25f, 16, pickup, 1));
        enter.from = firstChild;
        enter.to = secondChild;
        const auto world = score.Group({explore, battle}, pack.variableId,
            {enter, {.from = secondChild, .to = firstChild, .exitAt = leave}, {}});
        Start(world);
    }
};

struct PitchScene : Scene {
    void Begin(unsigned loops, float cents, bool queue, m::Rule rule = {}, unsigned ramp = 0,
               VnConfig config = HostConfig()) {
        const auto a = score.Sound(1, .125f, 0);
        auto& sound = pack.properties.front().payload;
        sound.presentMask |= 1ull << 3;
        sound.values[3].bits = loops;
        auto marker = Fixture::Stereo(rate * 2, 0, .125f);
        for (unsigned i = 0; i < 2 * rate; ++i) marker[2 * rate + i] += i / 262144.f;
        const auto b = pack.AddSound(ObjectId(score.serial++), std::move(marker));
        BindVoice(pack, pack.soundId, VN_TARGET_VOICE_PITCH, 0, cents, 0, ramp, score.inner);
        Start(score.Group({a, b}, queue ? VnVariableId{} : pack.variableId, {rule}), config);
    }

    void SetAt(unsigned blocks, VnVariableId variable, float value = 1) {
        ASSERT_NO_FATAL_FAILURE(RenderTo(blocks * block));
        ASSERT_EQ(VN_OK, Vn_SetValue(variable, value));
    }
};

TEST(MusicLiveHost, PitchExitFollowsOnePassEvenWhenAlreadyWaitingButQueuePlaysAllPasses) {
    for (float cents : {1200.f, -1200.f}) for (unsigned ramp : {0u, 100u}) {
        SCOPED_TRACE(ramp);
        // The single-pass Queue is the rendered reference, independent
        // of the parameter page on which this host applies the change.
        std::size_t first = 0;
        for (unsigned loops : {1u, 3u}) {
            PitchScene host;
            ASSERT_NO_FATAL_FAILURE(host.Begin(loops, cents, true, {}, ramp));
            ASSERT_NO_FATAL_FAILURE(host.SetAt(48, host.score.inner));
            ASSERT_NO_FATAL_FAILURE(host.Through(8));
            if (loops == 1) first = host.FirstRight();
            ASSERT_LT(first, host.right.size());
            EXPECT_EQ(first + (loops - 1) * (cents > 0 ? rate / 2 : rate * 2), host.FirstRight());
            EXPECT_EQ(host.FirstRight(), host.start + host.Audible());
            ASSERT_NO_FATAL_FAILURE(host.CheckEnd(VN_ACTION_OUTCOME_SUCCEEDED));
        }
        for (unsigned loops : {0u, 1u, 2u, 3u}) for (unsigned when : {24u, 48u, 64u}) {
            SCOPED_TRACE(::testing::Message() << cents << "/" << loops << "/" << when);
            PitchScene host;
            ASSERT_NO_FATAL_FAILURE(host.Begin(loops, cents, false, {.exitAt = Exit::ExitPoint}, ramp));
            if (when < 48) ASSERT_NO_FATAL_FAILURE(host.SetAt(when, host.pack.variableId));
            ASSERT_NO_FATAL_FAILURE(host.SetAt(48, host.score.inner));
            if (when >= 48) ASSERT_NO_FATAL_FAILURE(host.SetAt(when, host.pack.variableId));
            ASSERT_NO_FATAL_FAILURE(host.Through(2));
            EXPECT_EQ(first, host.FirstRight());
            EXPECT_EQ(first, host.start + host.Audible());
            ASSERT_NO_FATAL_FAILURE(host.Stop());
        }
    }
}

TEST(MusicLiveHost, RepeatedRateChangesDuringFadeKeepTheSameSeamAtCapacity) {
    for (bool queue : {false, true}) {
        std::size_t reference = 0;
        for (auto capacity : {8u, 2u}) {
            PitchScene host;
            auto config = HostConfig();
            config.maxVoices = capacity;
            ASSERT_NO_FATAL_FAILURE(host.Begin(1, -1200, queue,
                {.exitAt = Exit::ExitPoint, .fadeOut = beatOut}, 0, config));
            if (!queue) ASSERT_NO_FATAL_FAILURE(host.SetAt(24, host.pack.variableId));
            for (unsigned i = 0; i < 4; ++i)
                ASSERT_NO_FATAL_FAILURE(host.SetAt(116 + 4 * i, host.score.inner, i % 2 ? 0.f : 1.f));
            ASSERT_NO_FATAL_FAILURE(host.Through(1.7));
            ASSERT_LT(host.FirstRight(), host.right.size());
            if (!reference) reference = host.FirstRight();
            EXPECT_EQ(reference, host.FirstRight());
            ASSERT_NO_FATAL_FAILURE(host.Stop());
        }
    }
}

TEST(MusicLiveHost, MovingAnUnheardTargetPreservesTheRunningSourceFade) {
    const m::Rule rule{.exitAt = Exit::ExitPoint, .fadeOut = beatOut};
    for (auto when : {116u, 165u}) for (float cents : {-1200.f, 1200.f}) {
        SCOPED_TRACE(::testing::Message() << when << "/" << cents);
        std::size_t sync = 0;
        std::vector<float> reference;
        for (auto loops : {0u, 1u, 3u}) {
            SCOPED_TRACE(loops);
            PitchScene host;
            auto config = HostConfig();
            config.maxVoices = loops ? 2 : 8;
            ASSERT_NO_FATAL_FAILURE(host.Begin(loops, cents, false, rule, 0, config));
            ASSERT_NO_FATAL_FAILURE(host.SetAt(24, host.pack.variableId));
            ASSERT_NO_FATAL_FAILURE(host.SetAt(when, host.score.inner));
            ASSERT_NO_FATAL_FAILURE(host.Through(1.6));
            ASSERT_LT(host.FirstRight(), host.right.size());
            const auto end = host.pcm.begin() + host.FirstRight();
            const auto jump = std::adjacent_find(host.pcm.begin() + host.start, end,
                [](float a, float b) { return std::abs(a - b) > .0001f; });
            EXPECT_EQ(end - host.pcm.begin(), jump - host.pcm.begin());
            if (!loops) {
                sync = host.FirstRight();
                reference = host.pcm;
            } else {
                EXPECT_EQ(sync, host.FirstRight());
                ASSERT_EQ(reference.size(), host.pcm.size());
                const auto mismatch = std::mismatch(reference.begin(), reference.begin() + sync,
                    host.pcm.begin(), [](float a, float b) { return std::abs(a - b) < .00001f; });
                EXPECT_EQ(sync, mismatch.first - reference.begin());
            }
            ASSERT_NO_FATAL_FAILURE(host.Stop());
        }
    }
}


TEST(MusicLiveHost, WithdrawingRetimedExitKeepsTheNextLoopAudible) {
    PitchScene host;
    ASSERT_NO_FATAL_FAILURE(host.Begin(3, 1200, false, {.exitAt = Exit::ExitPoint}, 100));
    ASSERT_NO_FATAL_FAILURE(host.SetAt(24, host.pack.variableId));
    ASSERT_NO_FATAL_FAILURE(host.SetAt(48, host.score.inner));
    ASSERT_NO_FATAL_FAILURE(host.SetAt(64, host.pack.variableId, 0));
    ASSERT_NO_FATAL_FAILURE(host.Through(.85));
    EXPECT_EQ(host.right.size(), host.FirstRight());
    EXPECT_EQ(host.pcm.size(), host.start + host.Audible());
    ASSERT_NO_FATAL_FAILURE(host.SetAt(170, host.pack.variableId));
    ASSERT_NO_FATAL_FAILURE(host.Through(1.3));
    const auto second = host.FirstRight();
    ASSERT_LT(second, host.right.size());
    EXPECT_EQ(second, host.start + host.Audible());
    ASSERT_NO_FATAL_FAILURE(host.Stop());
}

TEST(MusicLiveHost, PitchSamePositionUsesOutputTimeSinceTheActualWrap) {
    for (float cents : {1200.f, -1200.f}) for (unsigned ramp : {0u, 100u}) {
        std::size_t first = 0;
        {
            PitchScene host;
            ASSERT_NO_FATAL_FAILURE(host.Begin(1, cents, true, {}, ramp));
            ASSERT_NO_FATAL_FAILURE(host.SetAt(48, host.score.inner));
            ASSERT_NO_FATAL_FAILURE(host.Through(2));
            first = host.FirstRight();
            ASSERT_LT(first, host.right.size());
            ASSERT_NO_FATAL_FAILURE(host.Stop());
        }
        for (unsigned loops : {0u, 2u, 3u}) {
            SCOPED_TRACE(::testing::Message() << cents << "/" << loops << "/" << ramp);
            PitchScene host;
            const m::Rule rule{.exitAt = Exit::Immediate, .enterAt = Enter::SamePosition};
            ASSERT_NO_FATAL_FAILURE(host.Begin(loops, cents, false, rule, ramp));
            ASSERT_NO_FATAL_FAILURE(host.SetAt(48, host.score.inner));
            ASSERT_NO_FATAL_FAILURE(host.SetAt(cents > 0 ? 150 : 210, host.pack.variableId));
            ASSERT_NO_FATAL_FAILURE(host.Through(1.5));
            const auto sync = host.FirstRight();
            ASSERT_LT(sync, host.right.size());
            const auto entry = sync > first ? first : host.start;
            EXPECT_EQ(sync - entry, static_cast<unsigned>((host.right[sync] - .125f) * 262144));
            ASSERT_NO_FATAL_FAILURE(host.Stop());
        }
    }
}

#if HARKEN_ENGINE_DEV
TEST(MusicLiveHost, StopAndSeekCancelOnlyUnsyncedTransitions) {
    enum class At { Pending, BeforeSync, AfterSync, Tail };
    for (const bool seek : {false, true}) for (const auto at : {At::Pending, At::BeforeSync, At::AfterSync, At::Tail}) {
        SCOPED_TRACE(::testing::Message() << seek << "/" << int(at));
        Scene host;
        auto& score = host.score;
        const auto a = score.Part(.25f, 0, 4);
        const auto b = score.Part(0, .25f, 4);
        const m::Rule rule{.from = firstChild, .to = secondChild, .exitAt = Exit::NextBeat,
                           .fadeOut = halfSecond};
        ASSERT_NO_FATAL_FAILURE(host.Start(score.Group({a, b}, host.pack.variableId, {rule, {}})));
        ASSERT_NO_FATAL_FAILURE(host.Change(.15, 1));
        const auto sync = host.start + frame(.5);
        harken::detail::TimelineControlScope gate;
        if (at == At::BeforeSync || at == At::AfterSync) {
            // Deliver the command without an intervening service pass.
            ASSERT_NO_FATAL_FAILURE(host.RenderTo(sync / block * block - block));
            ASSERT_EQ(VN_OK, Vn_RenderHostOutput(host.output.data(), block, 2));
            if (at == At::AfterSync) ASSERT_EQ(VN_OK, Vn_RenderHostOutput(host.output.data(), block, 2));
        } else {
            ASSERT_NO_FATAL_FAILURE(host.Through(at == At::Pending ? .3 : .65));
        }
        if (seek) {
            VnMusicActionControlV1 request{};
            request.structSize = sizeof(request);
            request.firing = host.firing;
            request.command = VN_MUSIC_ACTION_SEEK;
            VnMusicActionStatusV1 status{};
            status.structSize = sizeof(status);
            ASSERT_EQ(VN_OK, Vn_ControlMusicAction(&request, &status));
            if (at == At::BeforeSync) ASSERT_GT(status.effectiveMixFrame, sync);
            ASSERT_NO_FATAL_FAILURE(host.Render(16));
        } else {
            ASSERT_NO_FATAL_FAILURE(host.Stop());
        }
        const auto log = host.Journal();
        ASSERT_FALSE(log.empty());
        unsigned synced = 0, cancelled = 0;
        for (const auto& row : log) {
            if (row.transportGeneration != log.front().transportGeneration) continue;
            EXPECT_NE(VN_MUSIC_TRANSITION_FAILED, row.stage);
            if (row.stage == VN_MUSIC_TRANSITION_SYNCED) ++synced;
            if (row.stage != VN_MUSIC_TRANSITION_CANCELLED) continue;
            ++cancelled;
            EXPECT_EQ(1u, row.targetOrdinal);
            EXPECT_EQ(UINT64_MAX, row.actualSyncFrame);
            EXPECT_EQ(seek ? VN_MUSIC_REASON_SOUGHT : VN_MUSIC_REASON_STOPPED, row.timingReason);
        }
        const bool pending = at == At::Pending || (!seek && at == At::BeforeSync);
        EXPECT_EQ(pending ? 1u : 2u, synced);
        EXPECT_EQ(pending ? 1u : 0u, cancelled);
        if (seek) host.Stop();
    }
}

TEST(MusicLiveHost, ResidentSwitchUsesTheLastWritableBeatAndBar) {
    enum class Write { InTime, AtExit, PastCutoff, TargetPitch };
    for (const auto exit : {Exit::NextBeat, Exit::NextBar}) for (const auto write :
            {Write::InTime, Write::AtExit, Write::PastCutoff, Write::TargetPitch}) {
        SCOPED_TRACE(static_cast<unsigned>(write));
        SCOPED_TRACE(static_cast<unsigned>(exit));
        Scene host;
        const auto a = host.score.Part(.25f, 0, 6);
        const auto b = host.score.Part(0, .25f, 4);
        // Put the bar line inside the last writable page, away from a block boundary.
        host.score.music.segments.front().clock.microsPerQuarter = 500625;
        if (write == Write::AtExit) {
            auto& bounds = host.score.music.segments.front().ticks;
            bounds.contentEnd = bounds.exit = host.score.music.clips.front().duration = 3840;
        }
        if (write == Write::TargetPitch)
            BindVoice(host.pack, host.pack.additionalMedia.back().id, VN_TARGET_VOICE_PITCH, 0, 100, 0);
        const auto root = host.score.Group({a, b}, host.pack.variableId,
            {{.from = firstChild, .to = secondChild, .exitAt = exit}, {}});
        ASSERT_NO_FATAL_FAILURE(host.Start(root));
        ASSERT_NO_FATAL_FAILURE(host.Change(write == Write::PastCutoff ? 1.99 : 1.976, 1));
        ASSERT_NO_FATAL_FAILURE(host.Through(4.25));
        const auto bar = host.start + frame(2.0025);
        const auto next = frame(exit == Exit::NextBeat ? .500625 : 2.0025);
        const auto cut = write == Write::InTime || write == Write::AtExit ? bar : bar + next;
        EXPECT_EQ(cut, host.FirstRight());
        Sample(host, cut - 1, .25f, 0);
        Sample(host, cut, 0, .25f);
        unsigned synced = 0;
        for (const auto& row : host.Journal()) {
            if (row.sourceId != a.stableId || row.stage != VN_MUSIC_TRANSITION_SYNCED) continue;
            EXPECT_EQ(write == Write::PastCutoff, row.dueFrame > bar);
            EXPECT_LE(row.immutableThroughExclusive, cut);
            EXPECT_EQ(cut, row.actualSyncFrame);
            ++synced;
        }
        EXPECT_EQ(1u, synced);
        host.Stop();
    }
}

TEST(MusicLiveHost, LastWritableGridSurvivesReselectionAndAClipEndingInsideTheLead) {
    for (const auto exit : {Exit::NextBeat, Exit::NextBar}) for (bool clipped : {false, true}) {
        SCOPED_TRACE(static_cast<unsigned>(exit));
        SCOPED_TRACE(clipped);
        Scene host;
        auto& s = host.score;
        s.Range(2);
        const auto a = s.Part(.25f, 0, 6);
        const auto b = s.Part(0, -.25f, 4);
        const auto c = s.Part(0, .25f, 4);
        s.music.segments.front().clock.microsPerQuarter = 500625;
        const auto match = s.Group({a, b, c}, host.pack.variableId,
            {{.from = firstChild, .to = thirdChild, .exitAt = exit}, {}});
        auto root = match;
        if (clipped) {
            // Allow only 72 frames after the bar before the parent cuts the music.
            constexpr m::I64 duration = 2004000000;
            s.music.trackBounds.push_back({0, duration, duration});
            s.music.tracks.push_back({0, {3, 1}});
            s.music.clips.push_back({ObjectId(s.serial++), 7, 100, 0, 0, 0, 0, duration});
            root = s.Add(Kind::Track, 3, {match});
        }
        ASSERT_NO_FATAL_FAILURE(host.Start(root));
        if (!clipped) {
            ASSERT_NO_FATAL_FAILURE(host.Change(1, 1));
        }
        ASSERT_NO_FATAL_FAILURE(host.Change(1.976, 2));
        ASSERT_NO_FATAL_FAILURE(host.Through(2.1));
        const auto bar = host.start + frame(2.0025);
        EXPECT_EQ(bar, host.FirstRight());
        Sample(host, bar - 1, .25f, 0);
        Sample(host, bar, 0, .25f);
        unsigned cancelled = 0, synced = 0;
        for (const auto& row : host.Journal(match.stableId)) {
            if (row.targetId == b.stableId && row.stage == VN_MUSIC_TRANSITION_CANCELLED) ++cancelled;
            if (row.targetId != c.stableId || row.stage != VN_MUSIC_TRANSITION_SYNCED) continue;
            EXPECT_EQ(bar, row.actualSyncFrame);
            ++synced;
        }
        EXPECT_EQ(clipped ? 0u : 1u, cancelled);
        EXPECT_EQ(1u, synced);
        if (clipped) {
            Sample(host, bar + 71, 0, .25f);
            Sample(host, bar + 72, 0, 0);
            host.CheckEnd(VN_ACTION_OUTCOME_SUCCEEDED);
        } else host.Stop();
    }
}

TEST(MusicLiveHost, ImmediatePickupReportsOnlyThePerformedSourceWhenPostExitIsOff) {
    for (bool wrapped : {false, true}) {
        SCOPED_TRACE(wrapped);
        Scene host;
        const auto segment = host.score.Part(.25f, 0, 2, false, 1);
        const auto a = wrapped ? host.score.Group({segment}, {}, {}) : segment;
        const auto b = host.score.Part(0, .25f, 3, true);
        const auto root = host.score.Group({a, b}, host.pack.variableId,
            {{.from = firstChild, .to = secondChild, .exitAt = Exit::Immediate, .postExit = 0}, {}});
        ASSERT_NO_FATAL_FAILURE(host.Start(root));
        ASSERT_NO_FATAL_FAILURE(host.Change(1.75, 1));
        ASSERT_NO_FATAL_FAILURE(host.Through(3.25));
        const auto end = host.start + frame(2);
        Sample(host, end - 1, .25f, .125f);
        Sample(host, end, 0, .125f);
        unsigned completed = 0;
        for (const auto& row : host.Journal()) {
            if (row.sourceId != a.stableId) continue;
            EXPECT_LT(row.lockFrame, end);
            EXPECT_GT(row.syncFrame, end);
            EXPECT_EQ(end, row.sourceEndFrame);
            if (row.stage == VN_MUSIC_TRANSITION_COMPLETE) ++completed;
        }
        EXPECT_EQ(1u, completed);
        host.Stop();
    }
}
#endif

TEST(MusicLiveHost, Case5PickupMeetsTheBarAndReturnUsesTheSecondBattleExit) {
    for (const bool late : {false, true}) {
        SCOPED_TRACE(late);
        Scene host;
        ASSERT_NO_FATAL_FAILURE(host.World());
        ASSERT_NO_FATAL_FAILURE(host.Change(4.5, 1));
        ASSERT_NO_FATAL_FAILURE(host.Change(late ? 37.75 : 24.25, 0));
        ASSERT_NO_FATAL_FAILURE(host.Through(40));
        EXPECT_EQ(host.start + frame(5.5), host.FirstRight());
        host.Check(5.5, .25f, .125f);
        host.Check(5.75, .125f, .125f);
        host.Check(6, 0, .25f);
        host.Check(21.5, 0, .375f);
        host.Check(22, 0, .5f);
        host.Check(23, 0, .25f);
        host.Check(37.875, 0, late ? .375f : .25f);
        host.Check(38, .25f, .25f);
        host.Check(39, .25f, 0);
        host.Stop();
    }
}

TEST(MusicLiveHost, Case5OnlyAudiblePickupRequiresLeadTimeAndLoopGridContinues) {
    for (unsigned i = 0; i < 6; ++i) {
        SCOPED_TRACE(i);
        Scene host;
        const bool beat = i == 3 || i == 4;
        const m::Rule rule{.exitAt = beat ? Exit::NextBeat : Exit::NextBar,
            .whenLate = i == 1 ? Late::StayOnTime : Late::Postpone,
            .fadeOut = beat ? oneSecond : beatOut, .fadeIn = i == 3 ? oneSecond : m::Fade{}};
        ASSERT_NO_FATAL_FAILURE(host.World(rule, Exit::ExitPoint, i != 2));
        ASSERT_NO_FATAL_FAILURE(host.Change(beat ? 4.1 : i == 5 ? 15.75 : 5.75, 1));
        ASSERT_NO_FATAL_FAILURE(host.Through(i == 5 ? 19 : 9));
        if (i == 0 || i == 5) {
            const double sync = i == 5 ? 18 : 8;
            EXPECT_EQ(host.start + frame(sync - .5), host.FirstRight());
            host.Check(sync - .25, i == 5 ? .25f : .125f, .125f);
            host.Check(sync, 0, .25f);
        } else if (beat) {
            host.Check(4.5, .25f, i == 3 ? 0 : .125f);
            if (i == 3) host.Check(5, .125f, .125f);
            else host.Check(5, .25f, .25f);
        } else {
            EXPECT_NEAR(i == 1 ? .125f : 0, host.right[host.start + frame(5.95)], .00001f);
            EXPECT_GT(host.pcm[host.start + frame(5.95)], .125f);
            EXPECT_GT(host.pcm[host.start + frame(6)], .10f);
            EXPECT_LT(host.pcm[host.start + frame(6)], .16f);
            host.Check(6.4, 0, .25f);
        }
        host.Stop();
    }
}

TEST(MusicLiveHost, Case5ExitPointPermitsThePickupToExtendPastTheLastBeat) {
    for (unsigned i = 0; i < 3; ++i) {
        SCOPED_TRACE(i);
        Scene host;
        const m::Rule rule{.exitAt = Exit::ExitPoint, .whenLate = i == 2 ? Late::StayOnTime : Late::Postpone,
            .postExit = i == 1 ? 0u : 1u, .fadeOut = beatOut};
        ASSERT_NO_FATAL_FAILURE(host.World(rule));
        ASSERT_NO_FATAL_FAILURE(host.Change(15.7, 1));
        ASSERT_NO_FATAL_FAILURE(host.Through(17));
        const auto first = host.FirstRight();
        ASSERT_GT(first, host.start + frame(15.69));
        ASSERT_LT(first, host.start + frame(15.78));
        const auto sync = i == 2 ? host.start + frame(16) : first + frame(.5);
        EXPECT_NEAR(.125f, host.right[sync - 1], .00001f);
        EXPECT_NEAR(.25f, host.right[sync], .00001f);
        const auto exit = host.start + frame(16);
        if (i == 1) EXPECT_EQ(0, host.pcm[exit]);
        else EXPECT_GT(host.pcm[exit], .06f);
        host.Check(16.5, 0, .25f);
        host.Stop();
    }
}

TEST(MusicLiveHost, Case6CancelBeforePickupButReverseAfterAudibleLock) {
    for (const auto reverse : {Exit::ExitPoint, Exit::NextBar}) {
        SCOPED_TRACE(static_cast<unsigned>(reverse));
        Scene host;
        ASSERT_NO_FATAL_FAILURE(host.World({.exitAt = Exit::NextBar, .fadeOut = beatOut}, reverse));
        ASSERT_NO_FATAL_FAILURE(host.Change(4.25, 1));
        ASSERT_NO_FATAL_FAILURE(host.Change(4.5, 0));
        ASSERT_NO_FATAL_FAILURE(host.Change(5, 1));
        ASSERT_NO_FATAL_FAILURE(host.Change(5.75, 0));
        ASSERT_NO_FATAL_FAILURE(host.Through(24));
        host.Check(5.5, .25f, .125f);
        host.Check(5.75, .125f, .125f);
        if (reverse == Exit::NextBar) {
            host.Check(6, .25f, 0);
            host.Check(7, .25f, 0);
        } else {
            host.Check(6, 0, .25f);
            host.Check(21.9, 0, .25f);
            host.Check(22, .25f, .25f);
        }
        // An early return has already looped at 22 s. Its own two-second
        // exploration tail overlaps the next pass.
        host.Check(23, reverse == Exit::NextBar ? .5f : .25f, 0);
#if HARKEN_ENGINE_DEV
        const auto log = host.Journal();
        EXPECT_TRUE(std::any_of(log.begin(), log.end(), [](const auto& r) {
            return r.stage == VN_MUSIC_TRANSITION_CANCELLED;
        }));
        EXPECT_TRUE(std::any_of(log.begin(), log.end(), [&](const auto& r) {
            return r.stage == VN_MUSIC_TRANSITION_STARTED && r.actualStartFrame == host.start + frame(5.5);
        }));
#endif
        host.Stop();
    }
}

TEST(MusicLiveHost, Case7VictoryResolvesSpecificRuleAndDoesNotRetriggerFromAnAlias) {
    for (unsigned scenario = 0; scenario < 4; ++scenario) {
        SCOPED_TRACE(scenario);
        Scene host;
        auto& s = host.score;
        s.Range(3, scenario == 1 ? 1 : 0);
        const auto explore = s.Loop(s.Part(.125f, 0, 16, false, 2));
        const auto battle = s.Loop(s.Part(.25f, 0, 16));
        const auto victory = s.Part(0, .25f, 8, false, 3);
        const auto world = s.Group({explore, battle, victory}, host.pack.variableId, {
            {.to = thirdChild, .exitAt = Exit::NextBeat, .fadeOut = halfSecond},
            {.from = firstChild, .to = thirdChild, .exitAt = Exit::NextBar, .fadeOut = halfSecond}, {}});
        s.ExtraCondition(3, 2);
        ASSERT_NO_FATAL_FAILURE(host.Start(world));
        ASSERT_NO_FATAL_FAILURE(host.Change(2.25, 2));
        const double sync = scenario == 1 ? 2.5 : 4;
        const float before = scenario == 1 ? .25f : .125f;
        ASSERT_NO_FATAL_FAILURE(host.Change(sync + 1, 3));
        EXPECT_EQ(host.start + frame(sync), host.FirstRight());
        host.Check(sync, before, .25f);
        host.Check(sync + .25, before * .5f, .25f);
        host.Check(sync + .5, 0, .25f);
        if (scenario == 2) {
            ASSERT_NO_FATAL_FAILURE(host.Change(sync + 4.25, 0));
            ASSERT_NO_FATAL_FAILURE(host.Through(sync + 12));
            host.Check(sync + 8, .125f, .25f);
        } else if (scenario == 3) {
            ASSERT_NO_FATAL_FAILURE(host.Change(sync + 9, 0));
            ASSERT_NO_FATAL_FAILURE(host.Through(sync + 12));
            host.Check(sync + 9.25, .125f, .25f);
        } else {
            ASSERT_NO_FATAL_FAILURE(host.Change(sync + 11.5, 2));
            ASSERT_NO_FATAL_FAILURE(host.Change(sync + 13, 0));
            EXPECT_EQ(host.right.size(), host.FirstRight(sync + 11));
            ASSERT_NO_FATAL_FAILURE(host.Through(sync + 14));
            host.Check(sync + 13.25, .125f, 0);
        }
        host.Check(sync + 11, scenario >= 2 ? .125f : 0.f, 0);
        EXPECT_EQ(host.right.size(), host.FirstRight(sync + 11));
#if HARKEN_ENGINE_DEV
        const auto log = host.Journal();
        const auto arrival = std::find_if(log.begin(), log.end(), [&](const auto& row) {
            return row.targetId == victory.stableId && row.stage == VN_MUSIC_TRANSITION_SYNCED;
        });
        ASSERT_NE(log.end(), arrival);
        EXPECT_EQ(scenario == 1 ? 0u : 1u, arrival->ruleOrdinal);
        EXPECT_EQ(host.start + frame(sync), arrival->actualSyncFrame);
        EXPECT_EQ(1, std::count_if(log.begin(), log.end(), [&](const auto& row) {
            return row.targetId == victory.stableId && row.stage == VN_MUSIC_TRANSITION_STARTED;
        }));
#endif
        host.Stop();
    }
}

TEST(MusicLiveHost, Case8SamePositionAndTheTwoSidesOfTheLoopSeam) {
    const auto marker = [](int second) { return .0625f * (1 + second * .0625f); };
    for (unsigned scenario = 0; scenario < 4; ++scenario) {
        SCOPED_TRACE(scenario);
        Scene host;
        auto& s = host.score;
        const auto day = s.Loop(s.Part(.0625f, 0, 64, false, 0, true));
        const auto night = s.Loop(s.Part(0, .0625f, scenario == 3 ? 32 : 64, false, 0, true));
        ASSERT_NO_FATAL_FAILURE(host.Start(s.Group({day, night}, host.pack.variableId,
            {{.exitAt = Exit::NextBeat, .enterAt = Enter::SamePosition, .fadeOut = oneSecond, .fadeIn = oneSecond}})));
        // The wildcard also fades in the first visit from silence. Its
        // first sample is zero, followed by exactly one slope increment.
        const auto first = std::find_if(host.pcm.begin(), host.pcm.end(), [](float s) { return s != 0.f; });
        ASSERT_NE(host.pcm.end(), first);
        ASSERT_NE(host.pcm.begin(), first);
        host.start = first - host.pcm.begin() - 1;
        ASSERT_NEAR(marker(0) / rate, *first, 1e-9f);
        const double sync = scenario == 0 ? 19 : scenario == 1 ? 64 : scenario == 2 ? 63.5 : 38.5;
        ASSERT_NO_FATAL_FAILURE(host.Change(sync - .25, 1));
        ASSERT_NO_FATAL_FAILURE(host.Through(sync + 1.5));
        EXPECT_EQ(host.start + frame(sync) + 1, host.FirstRight());
        if (scenario == 0) {
            host.Check(19, marker(19), 0);
            host.Check(19.5, marker(19) / 2, marker(19) / 2);
            host.Check(20, 0, marker(20));
            ASSERT_NO_FATAL_FAILURE(host.Change(72.25, 0));
            ASSERT_NO_FATAL_FAILURE(host.Through(74));
            host.Check(64, 0, marker(0));
            host.Check(73, marker(9) * .5f, marker(9) * .5f);
            host.Check(74, marker(10), 0);
        } else if (scenario == 1) {
            host.Check(64, marker(0), 0);
            host.Check(64.5, marker(0) / 2, marker(0) / 2);
            host.Check(65, 0, marker(1));
        } else if (scenario == 2) {
            host.Check(63.75, marker(63) * .75f, marker(63) * .25f);
            host.Check(64, marker(0) / 2, marker(0) / 2);
            host.Check(64.5, 0, marker(0));
        } else {
            host.Check(39, marker(39) / 2, marker(0) / 2);
            host.Check(39.5, 0, marker(1));
        }
#if HARKEN_ENGINE_DEV
        const auto records = host.Journal();
        const auto arrival = std::find_if(records.begin(), records.end(), [&](const auto& r) {
            return r.targetId == night.stableId && r.stage == VN_MUSIC_TRANSITION_SYNCED;
        });
        ASSERT_NE(records.end(), arrival);
        EXPECT_EQ(VN_MUSIC_ENTER_SAME_POSITION, arrival->requestedEnter);
        const bool reset = scenario == 1 || scenario == 3;
        EXPECT_EQ(reset ? VN_MUSIC_ENTER_ENTRY_POINT : VN_MUSIC_ENTER_SAME_POSITION, arrival->actualEnter);
        EXPECT_EQ(reset ? 0 : frame(sync), arrival->targetPositionFrame);
        EXPECT_EQ(host.start + frame(sync), arrival->actualSyncFrame);
#endif
        host.Stop();
    }
}

TEST(MusicLiveHost, Case10LatestLineReplacesAnUnheardLineAndSilenceCanWakeAtThirtySeconds) {
    Scene host;
    auto& s = host.score;
    s.Range(2);
    auto a = s.Sound(4.2, .125f, 0);
    auto b = s.Sound(3.6, 0, .25f);
    auto c = s.Sound(5, .25f, 0);
    ASSERT_NO_FATAL_FAILURE(host.Start(s.Group({a, b, c}, host.pack.variableId, {})));
    ASSERT_NO_FATAL_FAILURE(host.Change(1.5, 1));
    ASSERT_NO_FATAL_FAILURE(host.Change(2.5, 2));
    ASSERT_NO_FATAL_FAILURE(host.Change(30, 1));
    host.Check(4.2, .125f, 0, -1);
    host.Check(4.2, .25f, 0);
    host.Check(9.2, .25f, 0, -1);
    host.Check(9.2, 0, 0);
    EXPECT_EQ(host.pcm.size(), host.Onset(host.start + frame(9.2)));
    EXPECT_EQ(host.right.size(), host.FirstRight());
    ASSERT_NO_FATAL_FAILURE(host.Through(34));
    const auto play = host.FirstRight();
    ASSERT_GE(play, host.start + frame(30));
    ASSERT_LT(play, host.start + frame(30.1));
    Sample(host, play + frame(3.6) - 1, 0, .25f);
    Sample(host, play + frame(3.6), 0, 0);
    host.Stop();
}

TEST(MusicLiveHost, Case11TwoRowsForTheSameTownDoNotReenterButItsStemStillListens) {
    enum class Town { Default, Bar, Stem };
    for (const auto style : {Town::Default, Town::Bar, Town::Stem}) {
        SCOPED_TRACE(static_cast<int>(style));
        Scene host;
        auto& s = host.score;
        s.Range(2);
        const auto segment = s.Part(.125f, 0, 8, false, 0, true);
        if (style == Town::Stem) {
            auto& m = s.music;
            const auto original = m.nodes.front().self;
            auto sound = s.Sound(8, .25f, 0);
            m.clips.push_back({ObjectId(s.serial++), 19, 23, 0, 0, 0, 0, 15360});
            m.tracks.push_back({m::absent, {1, 1}});
            const auto shop = s.Add(Kind::Track, 1, {sound});
            const auto stem = s.Group({original, shop}, host.pack.variableId, {});
            m.nodes.back().parent = segment.stableId;
            m.children[m.nodes[1].children.first].target = stem;
        }
        const auto town = s.Loop(segment);
        const auto field = s.Loop(s.Part(0, .25f, 8));
        const auto exit = style == Town::Bar ? Exit::NextBar : Exit::ExitPoint;
        const auto root = s.Group({town, field}, host.pack.variableId, {{.exitAt = exit}});
        auto& shop = s.music.rows.back();
        shop.childOrdinal = shop.occurrenceOrdinal = 0;
        s.ExtraCondition(2, 1);
        ASSERT_NO_FATAL_FAILURE(host.Start(root));
        ASSERT_NO_FATAL_FAILURE(host.Change(2.2, 1));
        ASSERT_NO_FATAL_FAILURE(host.Change(5.1, 2));
        ASSERT_NO_FATAL_FAILURE(host.Through(9));
        host.Check(2.5, .125f * 1.125f, 0, -1);
        host.Check(2.5, style == Town::Stem ? .25f : .125f * 1.125f, 0);
        host.Check(4.5, style == Town::Stem ? .25f : .125f * 1.25f, 0);
        const double sync = style == Town::Bar ? 6 : 8;
        EXPECT_EQ(host.start + frame(sync), host.FirstRight());
        host.Check(sync, 0, .25f);
#if HARKEN_ENGINE_DEV
        const auto log = host.Journal();
        EXPECT_FALSE(std::any_of(log.begin(), log.end(), [&](const auto& r) {
            return r.sourceId == town.stableId && r.targetId == town.stableId;
        }));
#endif
        host.Stop();
    }
}

TEST(MusicLiveHost, Case12OuterQueueFinishesTheSongButLiveLeavesTheCurrentSection) {
    for (unsigned scenario = 0; scenario < 9; ++scenario) {
        SCOPED_TRACE(scenario);
        Scene host;
        auto& s = host.score;
        const auto intro = s.Part(.0625f, 0, 8, false, 2);
        const auto verse = s.Part(.125f, 0, 8, false, 2);
        const auto chorus = s.Part(.25f, 0, 8, false, 2);
        const bool jukebox = scenario >= 7;
        const bool show = scenario == 0 || scenario == 5 || scenario == 7;
        const auto song = s.Group({intro, verse, chorus}, jukebox ? s.inner : VnObjectId{}, {});
        if (scenario == 5 || scenario == 6) s.music.containers.back().queueLoop = {0, 1};
        const auto outro = s.Part(0, .25f, 4);
        const auto exit = scenario == 2 ? Exit::NextBar : scenario == 3 ? Exit::NextBeat :
            scenario == 4 ? Exit::Immediate : Exit::ExitPoint;
        const auto root = s.Group({song, outro}, show ? VnVariableId{} : host.pack.variableId, {{.exitAt = exit}});
        ASSERT_NO_FATAL_FAILURE(host.Start(root));
        if (jukebox) ASSERT_NO_FATAL_FAILURE(WriteAt(host, host.start + frame(3), s.inner, 1));
        if (!show) ASSERT_NO_FATAL_FAILURE(host.Change(11.3, 1));
        ASSERT_NO_FATAL_FAILURE(host.Through(30));
        if (scenario == 5 || scenario == 7) {
            EXPECT_EQ(host.right.size(), host.FirstRight());
            if (scenario == 5) host.Check(25, .3125f, 0);
            else host.Check(25, 0, 0);
            host.Stop();
            continue;
        }
        const double cue = show ? 24 : scenario == 2 ? 12 : scenario == 3 ? 11.5 : 16;
        if (scenario == 4) {
            const auto at = host.FirstRight();
            ASSERT_GE(at, host.start + frame(11.3));
            ASSERT_LT(at, host.start + frame(11.4));
            Sample(host, at - 1, .125f, 0);
            Sample(host, at, 0, .25f);
        } else {
            EXPECT_EQ(host.start + frame(cue), host.FirstRight());
            host.Check(cue, show ? .25f : cue == 16 ? .125f : 0.f, .25f);
            host.Check(cue + 2, 0, .25f);
        }
        if (show) host.CheckEnd(VN_ACTION_OUTCOME_SUCCEEDED);
        else host.Stop();
    }
}

TEST(MusicLiveHost, Case12OnlyTheEarlierTailMaySurviveAnInterruptedVerse) {
    for (unsigned scenario = 0; scenario < 3; ++scenario) {
        SCOPED_TRACE(scenario);
        Scene host;
        auto& s = host.score;
        const auto intro = s.Part(.0625f, 0, 8, false, 2);
        const auto verse = s.Part(.125f, 0, 8, false, 2);
        const auto chorus = s.Part(.25f, 0, 8, false, 2);
        const auto song = s.Group({intro, verse, chorus}, {}, {});
        const auto outro = s.Part(0, .25f, 4);
        const m::Rule rule{.exitAt = Exit::NextBeat, .postExit = scenario == 1 ? 0u : 1u,
            .fadeOut = scenario == 2 ? m::Fade{.enabled = 1, .durationNs = 400000000} : m::Fade{}};
        ASSERT_NO_FATAL_FAILURE(host.Start(s.Group({song, outro}, host.pack.variableId, {rule})));
        ASSERT_NO_FATAL_FAILURE(host.Change(9.2, 1));
        ASSERT_NO_FATAL_FAILURE(host.Through(12));
        host.Check(9.5, .1875f, 0, -1);
        host.Check(9.5, scenario == 2 ? .1875f : scenario == 1 ? 0 : .0625f, .25f);
        host.Check(9.7, scenario == 2 ? .09375f : scenario == 1 ? 0 : .0625f, .25f);
        host.Check(9.9, scenario == 0 ? .0625f : 0, .25f);
        host.Check(10, 0, .25f);
        host.Stop();
    }
}

TEST(MusicLiveHost, Case17EffectivePackModesUseTheSameLineIdentities) {
    enum class Mode { Queue, Live, Fixed, Deleted };
    for (const auto mode : {Mode::Queue, Mode::Live, Mode::Fixed, Mode::Deleted}) {
        SCOPED_TRACE(static_cast<int>(mode));
        Scene host;
        auto& s = host.score;
        s.Range(2);
        const auto a = s.Sound(4.2, .125f, 0);
        const auto b = s.Sound(3.6, 0, .25f);
        const m::Rule interrupt{.from = firstChild, .to = secondChild,
            .exitAt = mode == Mode::Queue ? Exit::ExitPoint : Exit::Immediate,
            .fadeOut = {.enabled = 1, .durationNs = 100000000}};
        Ref root;
        if (mode == Mode::Deleted) {
            root = s.Group({a, b}, host.pack.variableId, {interrupt, {}});
            s.ExtraCondition(2, m::absent);
        } else {
            const auto c = s.Sound(5, .25f, 0);
            if (mode == Mode::Fixed) {
                root = s.Group({a, b, c}, host.pack.variableId, {});
                s.music.containers.back().response = m::Response::Fixed;
            } else root = s.Group({a, b, c}, mode == Mode::Queue ? VnVariableId{} : host.pack.variableId,
                                   {interrupt, {}});
        }
        ASSERT_NO_FATAL_FAILURE(host.Start(root));
        ASSERT_NO_FATAL_FAILURE(host.Change(1, mode == Mode::Deleted ? 2 : 1));
        ASSERT_NO_FATAL_FAILURE(host.Through(14));
        if (mode == Mode::Queue) {
            host.Check(4.2, .125f, 0, -1);
            host.Check(4.2, 0, .25f);
            host.Check(7.8, .25f, 0);
            host.CheckEnd(VN_ACTION_OUTCOME_SUCCEEDED);
        } else if (mode == Mode::Live) {
            const auto at = host.FirstRight();
            ASSERT_LT(at, host.start + frame(1.1));
            Sample(host, at, .125f, .25f);
            Sample(host, at + frame(.05), .0625f, .25f);
            Sample(host, at + frame(.1), 0, .25f);
            host.Stop();
        } else {
            EXPECT_EQ(frame(4.2), host.Audible());
            EXPECT_EQ(host.right.size(), host.FirstRight());
            if (mode == Mode::Fixed) host.CheckEnd(VN_ACTION_OUTCOME_SUCCEEDED);
            else host.Stop();
        }
    }
}

TEST(MusicLiveHost, EffectiveTempoMovesOnlyTheOuterPlacementOfASecondsTrack) {
    for (const auto micros : {500000, 750000}) {
        SCOPED_TRACE(micros);
        Scene host;
        auto& s = host.score;
        auto& m = s.music;
        const auto bed = s.Sound(4, .125f, 0);
        const auto note = s.Sound(.2, 0, .25f);
        const auto track = [&](Ref child, m::I64 start, m::I64 duration, bool absolute = false) {
            const auto index = static_cast<m::U32>(m.tracks.size());
            auto bound = m::absent;
            if (absolute) {
                bound = static_cast<m::U32>(m.trackBounds.size());
                m.trackBounds.push_back({0, start + duration, start + duration});
            }
            m.tracks.push_back({bound, {index, 1}});
            m.clips.push_back({ObjectId(s.serial++), 7, 100 + index, 0, 0, 0, start, duration});
            return s.Add(Kind::Track, index, {child});
        };
        const auto pulse = track(note, 300000000, 200000000, true);
        const auto group = s.Group({pulse}, {}, {});
        const auto stem = track(group, 960, 1920);
        const auto base = track(bed, 0, 3840);
        m.segments.push_back({{0, 3840, 3840}, {micros, 3, 4}});
        ASSERT_NO_FATAL_FAILURE(host.Start(s.Add(Kind::Segment, 0, {base, stem})));
        ASSERT_NO_FATAL_FAILURE(host.Through(3.1));
        const double quarter = micros / 1e6;
        EXPECT_EQ(host.start + frame(quarter + .3), host.FirstRight());
        host.Check(quarter + .3, .125f, 0, -1);
        host.Check(quarter + .3, .125f, .25f);
        host.Check(quarter + .5, .125f, .25f, -1);
        host.Check(quarter + .5, .125f, 0);
        EXPECT_EQ(frame(4 * quarter), host.Audible());
        host.CheckEnd(VN_ACTION_OUTCOME_SUCCEEDED);
    }
}

TEST(MusicLiveHost, SourceWildcardOutranksTargetWildcardAndPreEntryCanSuppressTheEntirePickup) {
    for (const bool pre : {false, true}) {
        SCOPED_TRACE(pre);
        Scene host;
        auto& s = host.score;
        const auto a = s.Part(.125f, 0, 8);
        const auto b = s.Part(0, .25f, 4, true);
        const auto match = s.Group({a, b}, host.pack.variableId, {
            {.to = secondChild, .exitAt = Exit::NextBeat},
            {.from = firstChild, .exitAt = Exit::NextBar, .preEntry = pre ? 1u : 0u}, {}});
        ASSERT_NO_FATAL_FAILURE(host.Start(match));
        ASSERT_NO_FATAL_FAILURE(host.Change(2.25, 1));
        ASSERT_NO_FATAL_FAILURE(host.Through(4.5));
        EXPECT_EQ(host.start + frame(pre ? 3.5 : 4), host.FirstRight());
        host.Check(3.5, .125f, pre ? .125f : 0.f);
        host.Check(4, .125f, pre ? .125f : 0.f, -1);
        host.Check(4, 0, .25f);
#if HARKEN_ENGINE_DEV
        const auto rows = host.Journal();
        const auto synced = std::find_if(rows.begin(), rows.end(), [&](const auto& r) {
            return r.stage == VN_MUSIC_TRANSITION_SYNCED && r.targetId == b.stableId;
        });
        ASSERT_NE(rows.end(), synced);
        EXPECT_EQ(1u, synced->ruleOrdinal);
        EXPECT_EQ(host.start + frame(4), synced->actualSyncFrame);
#endif
        host.Stop();
    }
}

TEST(MusicLiveHost, ElasticFadeCompressesOnlyItsEarlyHalfAndLeavesThePickupAtItsOriginalRate) {
    for (const auto late : {Late::Postpone, Late::StayOnTime}) {
        SCOPED_TRACE(static_cast<int>(late));
        Scene host;
        const m::Rule rule{.exitAt = Exit::NextBeat, .whenLate = late,
            .fadeIn = {.enabled = 1, .offsetNs = -500000000, .durationNs = 1000000000}};
        ASSERT_NO_FATAL_FAILURE(host.World(rule));
        ASSERT_NO_FATAL_FAILURE(host.Change(4.25, 1));
        ASSERT_NO_FATAL_FAILURE(host.Through(6));
        const auto sync = host.start + frame(late == Late::Postpone ? 5 : 4.5);
        const auto first = host.FirstRight() - 1;
        if (late == Late::Postpone) EXPECT_EQ(host.start + frame(4.5), first);
        else {
            EXPECT_GT(first, host.start + frame(4.25));
            EXPECT_LT(first, host.start + frame(4.35));
        }
        ASSERT_LT(first, sync);
        const auto middle = first + (sync - first) / 2;
        const float fraction = float(middle - first) / float(sync - first);
        Sample(host, first, .25f, 0);
        Sample(host, middle, .25f, .125f * .5f * fraction);
        Sample(host, sync - 1, .25f, .125f * .5f * (1.f - 1.f / (sync - first)));
        Sample(host, sync, 0, .125f);
        Sample(host, sync + frame(.25), 0, .1875f);
        Sample(host, sync + frame(.5), 0, .25f);
        host.Stop();
    }
}

TEST(MusicLiveHost, SamePositionFadesBeforeTheBeatWithoutReplayingTheHead) {
    for (const auto late : {Late::Postpone, Late::StayOnTime}) {
        SCOPED_TRACE(static_cast<int>(late));
        Scene host;
        auto& s = host.score;
        const auto day = s.Part(.125f, 0, 8);
        const auto night = s.Part(0, .125f, 8, false, 0, true);
        const m::Rule rule{.from = firstChild, .to = secondChild, .exitAt = Exit::NextBeat,
            .enterAt = Enter::SamePosition, .whenLate = late, .preEntry = 0,
            .fadeIn = {.enabled = 1, .offsetNs = -800000000, .durationNs = 800000000}};
        ASSERT_NO_FATAL_FAILURE(host.Start(s.Group({day, night}, host.pack.variableId, {rule, {}})));
        ASSERT_NO_FATAL_FAILURE(host.Change(3.55, 1));
        ASSERT_NO_FATAL_FAILURE(host.Through(5));
        const bool full = late == Late::Postpone;
        const auto sync = host.start + frame(full ? 4.5 : 4);
        const auto first = host.FirstRight() - 1;
        if (full) EXPECT_EQ(host.start + frame(3.7), first);
        else EXPECT_LT(first, host.start + frame(3.65));
        ASSERT_LT(first, sync);
        const auto at = first + (sync - first) / 2;
        const auto marker = .125f * (1 + ((at - host.start) / rate) * .0625f);
        Sample(host, at, .125f, marker * float(at - first) / float(sync - first));
        Sample(host, sync, 0, .15625f);
        host.Stop();
    }
}

TEST(MusicLiveHost, AnUnheardTargetCanBeWithdrawnDuringFadeOrReplacedAtTheSameLevel) {
    for (const bool replace : {false, true}) {
        SCOPED_TRACE(replace);
        Scene host;
        auto& s = host.score;
        s.Range(2);
        const auto a = s.Part(.25f, 0, 8);
        const auto b = s.Part(0, .25f, 8);
        const auto c = s.Part(0, .125f, 8);
        const auto root = s.Group({a, b, c}, host.pack.variableId, {
            {.from = firstChild, .to = secondChild, .exitAt = Exit::NextBar,
             .fadeOut = {.enabled = 1, .offsetNs = -1000000000, .durationNs = 1000000000}},
            {.from = firstChild, .to = thirdChild, .exitAt = Exit::Immediate, .fadeOut = oneSecond}, {}});
        ASSERT_NO_FATAL_FAILURE(host.Start(root));
        ASSERT_NO_FATAL_FAILURE(host.Change(2.25, 1));
        ASSERT_NO_FATAL_FAILURE(host.Change(3.25, replace ? 2.f : 0.f));
        ASSERT_NO_FATAL_FAILURE(host.Through(5));
        const auto begin = host.start + frame(3);
        const auto end = begin + rate;
        const auto minimum = std::min_element(host.pcm.begin() + begin, host.pcm.begin() + end + 1);
        host.Check(3.125, .21875f, 0);
        if (replace) {
            const auto at = host.FirstRight();
            ASSERT_GT(at, begin + frame(.24));
            ASSERT_LT(at, begin + frame(.35));
            const float level = .25f * (1.f - float(at - begin) / rate);
            Sample(host, at - 1, level + .25f / rate, 0);
            Sample(host, at, level, .125f);
            host.Check(3.75, .0625f, .125f);
            host.Check(4, 0, .125f);
            host.Check(4.5, 0, .125f);
        } else {
            const auto turn = static_cast<std::uint64_t>(minimum - host.pcm.begin());
            ASSERT_GT(turn, begin + frame(.24));
            ASSERT_LT(turn, begin + frame(.35));
            const auto elapsed = turn - begin;
            for (std::size_t i = 0; i <= elapsed; i += 37)
                ASSERT_NEAR(host.pcm[turn - i], host.pcm[turn + i], .00001f) << i;
            Sample(host, turn + elapsed, .25f, 0);
            EXPECT_EQ(host.right.size(), host.FirstRight());
            host.Check(4.5, .25f, 0);
        }
        for (auto i = begin + 1; i <= end; ++i)
            ASSERT_LT(std::abs(host.pcm[i] - host.pcm[i - 1]), .000006f) << i;
        host.Stop();
    }
}

TEST(MusicLiveHost, ALongOutgoingCurveSurvivesSeveralLaterQueuePasses) {
    Scene host;
    auto& s = host.score;
    const auto day = s.Loop(s.Part(.25f, 0, 1));
    const auto night = s.Part(0, .125f, 8);
    const auto root = s.Group({day, night}, host.pack.variableId, {
        {.from = firstChild, .to = secondChild, .exitAt = Exit::NextBeat,
         .fadeOut = {.enabled = 1, .durationNs = 4250000000}}, {}});
    ASSERT_NO_FATAL_FAILURE(host.Start(root));
    ASSERT_NO_FATAL_FAILURE(host.Change(.25, 1));
    ASSERT_NO_FATAL_FAILURE(host.Through(5.25));
    for (unsigned seam = 1; seam <= 4; ++seam) {
        SCOPED_TRACE(seam);
        const float value = .25f * (1.f - (seam - .5f) / 4.25f);
        host.Check(seam, value + .25f / (rate * 4.25f), .125f, -1);
        host.Check(seam, value, .125f);
    }
    host.Check(4.75, 0, .125f);
    host.Check(5, 0, .125f);
    host.Stop();
}

TEST(MusicLiveHost, RetriggerKeepsBothEarlierInstancesFadingOnTheirOwnClocks) {
    Scene host;
    auto& s = host.score;
    const auto a = s.Part(.125f, 0, 4);
    const auto b = s.Part(0, .125f, 4);
    const auto root = s.Group({a, b}, host.pack.variableId,
        {{.exitAt = Exit::Immediate, .fadeOut = oneSecond}});
    ASSERT_NO_FATAL_FAILURE(host.Start(root));
    ASSERT_NO_FATAL_FAILURE(host.Change(.25, 1));
    ASSERT_NO_FATAL_FAILURE(host.Change(.5, 0));
    ASSERT_NO_FATAL_FAILURE(host.Change(.75, 1));
    ASSERT_NO_FATAL_FAILURE(host.Through(2.1));
    const auto first = host.FirstRight();
    const auto second = std::find_if(host.pcm.begin() + host.start + frame(.5), host.pcm.end(),
        [](float l) { return l > .125f; }) - host.pcm.begin();
    const auto third = std::find_if(host.right.begin() + host.start + frame(.75), host.right.end(),
        [](float r) { return r > .125f; }) - host.right.begin();
    ASSERT_LT(first, second);
    ASSERT_LT(second, third);
    ASSERT_LT(third, host.start + frame(.85));
    const auto level = [](std::uint64_t elapsed) { return .125f * std::max(0.f, 1 - float(elapsed) / rate); };
    Sample(host, third, level(third - first) + .125f, level(third - second) + .125f);
    Sample(host, first + rate, level(first + rate - third), .125f + level(first + rate - second));
    Sample(host, third + rate, 0, .125f);
    host.Stop();
}

TEST(MusicLiveHost, ChangingTheUnheardInnerSelectionDoesNotApplyTwoSourceFades) {
    Scene host;
    auto& s = host.score;
    const auto exploring = s.Part(.25f, 0, 8);
    const auto low = s.Part(0, .125f, 4);
    const auto high = s.Part(0, .25f, 4);
    const auto battle = s.Group({low, high}, s.inner, {});
    s.music.containers.back().response = m::Response::Fixed;
    const auto world = s.Group({exploring, battle}, host.pack.variableId, {
        {.from = firstChild, .to = secondChild, .exitAt = Exit::NextBar,
         .fadeOut = {.enabled = 1, .offsetNs = -1000000000, .durationNs = 1000000000}}, {}});
    ASSERT_NO_FATAL_FAILURE(host.Start(world));
    ASSERT_NO_FATAL_FAILURE(host.Change(4.25, 1));
    ASSERT_NO_FATAL_FAILURE(WriteAt(host, host.start + frame(5.25), s.inner, 1));
    ASSERT_NO_FATAL_FAILURE(host.Through(6.5));
    const auto begin = host.start + frame(5);
    EXPECT_EQ(begin + rate, host.FirstRight());
    for (unsigned i = 0; i < rate; i += 11)
        ASSERT_NEAR(.25f * (1.f - float(i) / rate), host.pcm[begin + i], .00001f) << i;
    host.Check(6, 0, .25f);
    host.Stop();
}

TEST(MusicLiveHost, ALastMomentElasticPickupRampsWithinTheRemainingSamples) {
    for (const bool authored : {false, true}) {
        SCOPED_TRACE(authored);
        Scene host;
        auto& s = host.score;
        const auto a = s.Part(.25f, 0, 4);
        const auto b = s.Part(0, .25f, 4, true);
        host.pack.music.segments.front().clock.microsPerQuarter = 496250;
        m::Rule rule{.from = firstChild, .to = secondChild, .exitAt = Exit::NextBeat, .whenLate = Late::StayOnTime};
        if (authored) rule.fadeIn = {.enabled = 1, .offsetNs = -500000000, .durationNs = 1000000000};
        ASSERT_NO_FATAL_FAILURE(host.Start(s.Group({a, b}, host.pack.variableId, {rule, {}})));
        const auto sync = host.start + frame(.49625);
        const auto lock = sync - 12;
        const auto lead = harken::detail::ActiveEngine()->timelinePool.PublishLeadQuanta();
        ASSERT_EQ(0u, lock % block);
        ASSERT_NO_FATAL_FAILURE(WriteAt(host, lock - (lead + 1) * block, host.pack.variableId, 1));
        ASSERT_NO_FATAL_FAILURE(host.RenderTo(sync + frame(.6)));
        Sample(host, lock - 1, .25f, 0);
        for (unsigned n = 0; n < 12; ++n) {
            const auto phase = n / 12.f;
            Sample(host, lock + n, .25f * (1.f - phase), (authored ? .0625f : .125f) * phase);
        }
        Sample(host, sync, 0, authored ? .125f : .25f);
        Sample(host, sync + frame(.25), 0, authored ? .1875f : .25f);
        Sample(host, sync + frame(.5), 0, .25f);
#if HARKEN_ENGINE_DEV
        const auto records = host.Journal();
        const auto applied = std::find_if(records.begin(), records.end(), [](const auto& r) {
            return r.stage == VN_MUSIC_TRANSITION_SYNCED && r.timingReason == VN_MUSIC_REASON_ELASTIC;
        });
        ASSERT_NE(records.end(), applied);
        EXPECT_EQ(lock, applied->actualStartFrame);
        EXPECT_EQ(sync, applied->actualSyncFrame);
#endif
        host.Stop();
    }
}

TEST(MusicLiveHost, NestedQueuesShareOneLeaveAndPreserveEveryPermittedTail) {
    for (const bool nested : {true, false}) {
        Scene host;
        auto& s = host.score;
        const auto a = s.Part(.125f, 0, 1, false, 3);
        const auto b = s.Part(0, .25f, 1);
        const auto row = nested ? s.Group({a}, {}, {{.to = {m::EndpointKind::None}, .postExit = 0}, {}}) : a;
        ASSERT_NO_FATAL_FAILURE(host.Start(s.Group({row, b}, {}, {})));
        ASSERT_NO_FATAL_FAILURE(host.Through(4.2));
        host.Check(1, .125f, .25f);
        host.Check(2, .125f, 0);
        host.Check(4, .125f, 0, -1);
        host.Check(4, 0, 0);
        host.CheckEnd(VN_ACTION_OUTCOME_SUCCEEDED);
    }
}

TEST(MusicLiveHost, RepetitionBodyContinuesThroughFadeEvenWhenTailIsForbidden) {
    for (const bool post : {false, true}) {
        Scene host;
        auto& s = host.score;
        const auto day = s.Loop(s.Part(.125f, 0, 2, false, 1));
        const auto night = s.Part(0, .25f, 4);
        const m::Rule rule{.from = firstChild, .to = secondChild, .exitAt = Exit::NextBeat,
                           .postExit = post ? 1u : 0u, .fadeOut = halfSecond};
        ASSERT_NO_FATAL_FAILURE(host.Start(s.Group({day, night}, host.pack.variableId, {rule, {}})));
        ASSERT_NO_FATAL_FAILURE(host.Change(1.9, 1));
        ASSERT_NO_FATAL_FAILURE(host.Through(2.6));
        host.Check(2, post ? .25f : .125f, .25f);
        host.Check(2.25, post ? .125f : .0625f, .25f);
        host.Check(2.5, 0, .25f);
        host.Stop();
    }
}

TEST(MusicLiveHost, OuterChangeDuringPickupFollowsTheAlreadyCommittedInnerClock) {
    for (const auto exit : {Exit::ExitPoint, Exit::NextBar}) {
        Scene host;
        auto& s = host.score;
        const auto a = s.Part(.125f, 0, 10);
        const auto b = s.Part(0, .25f, 2, true);
        const auto inner = s.Group({a, b}, s.inner, {{.exitAt = Exit::Immediate}});
        const auto c = s.Part(.25f, 0, 4);
        ASSERT_NO_FATAL_FAILURE(host.Start(s.Group({inner, c}, host.pack.variableId, {{.exitAt = exit}})));
        ASSERT_NO_FATAL_FAILURE(WriteAt(host, host.start + frame(1), s.inner, 1));
        ASSERT_NO_FATAL_FAILURE(host.Change(1.25, 1));
        ASSERT_NO_FATAL_FAILURE(host.Through(4));
        const auto pickup = host.FirstRight();
        ASSERT_LT(pickup, host.start + frame(1.2));
        Sample(host, pickup, .125f, .125f);
        Sample(host, pickup + frame(.5), 0, .25f);
        Sample(host, pickup + frame(2.5) - 1, 0, .25f);
        Sample(host, pickup + frame(2.5), .25f, 0);
        host.Stop();
    }
}

TEST(MusicLiveHost, SeekingIntoAnEntranceUsesItsCurrentGain) {
    for (const bool live : {false, true}) {
        Scene host;
        auto& s = host.score;
        const auto a = s.Part(.25f, 0, 2);
        const m::Rule enter{.from = {m::EndpointKind::None}, .exitAt = Exit::Immediate, .fadeIn = oneSecond};
        ASSERT_NO_FATAL_FAILURE(host.Start(s.Group({a}, live ? host.pack.variableId : VnVariableId{}, {enter, {}})));
        VnMusicActionControlV1 request{};
        request.structSize = sizeof(request);
        request.command = VN_MUSIC_ACTION_SEEK;
        request.firing = host.firing;
        request.positionFrame = frame(.5);
        VnMusicActionStatusV1 status{};
        status.structSize = sizeof(status);
        ASSERT_EQ(VN_OK, Vn_ControlMusicAction(&request, &status));
        const auto first = status.effectiveMixFrame;
        ASSERT_NO_FATAL_FAILURE(host.RenderTo(first + frame(.6)));
        Sample(host, first, .125f, 0);
        Sample(host, first + frame(.25), .1875f, 0);
        Sample(host, first + frame(.5), .25f, 0);
        host.Stop();
    }
}

TEST(MusicLiveHost, LatestVariableCanRestoreTheSecondSkippedFixedItemBeforeTheSeam) {
    Scene host;
    auto& s = host.score;
    auto skipped = [&](VnVariableId axis, float right) {
        auto member = s.Group({s.Part(0, right, 1)}, axis, {});
        s.music.containers.back().response = m::Response::Fixed;
        s.music.matchCells.back().exact = 1;
        return member;
    };
    const auto first = s.Part(.125f, 0, 2);
    const auto b = skipped(s.inner, .125f);
    const auto c = skipped(host.pack.variableId, .25f);
    const auto end = s.Part(.25f, 0, 1);
    const auto root = s.Group({first, b, c, end}, {}, {});
    s.music.rows[s.music.containers.back().rows.first + 1].repeat = {0, 1};
    ASSERT_NO_FATAL_FAILURE(host.Start(root));
    ASSERT_NO_FATAL_FAILURE(host.Change(.75, 1));
    ASSERT_NO_FATAL_FAILURE(host.Change(2.5, 0));
    ASSERT_NO_FATAL_FAILURE(host.Through(4.2));
    host.Check(2, .125f, 0, -1);
    host.Check(2, 0, .25f);
    host.Check(3, 0, .25f, -1);
    host.Check(3, .25f, 0);
    host.Check(4, 0, 0);
    host.CheckEnd(VN_ACTION_OUTCOME_SUCCEEDED);
}

TEST(MusicLiveHost, FixedClipUsesTheLastSelectionBeforeStartThenKeepsIt) {
    for (const bool live : {false, true}) {
        Scene host;
        auto& s = host.score;
        auto& music = s.music;
        const auto start = s.Sound(2, .125f, 0);
        const auto a = s.Sound(2, .25f, 0);
        const auto b = s.Sound(2, 0, .25f);
        const auto target = s.Group({a, b}, host.pack.variableId,
            live ? std::initializer_list<m::Rule>{{.exitAt = Exit::Immediate}} : std::initializer_list<m::Rule>{});
        if (!live) music.containers.back().response = m::Response::Fixed;
        music.trackBounds.push_back({0, 4000000000, 4000000000});
        music.tracks.push_back({0, {0, 2}});
        music.clips.push_back({ObjectId(s.serial++), 1, 2, 0, 0, 0, 0, 2000000000});
        music.clips.push_back({ObjectId(s.serial++), 1, 3, 1, 1, 1, 2000000000, 2000000000});
        ASSERT_NO_FATAL_FAILURE(host.Start(s.Add(Kind::Track, 0, {start, target})));
        ASSERT_NO_FATAL_FAILURE(host.Change(1, 1));
        ASSERT_NO_FATAL_FAILURE(host.Change(2.5, 0));
        ASSERT_NO_FATAL_FAILURE(host.Through(4.2));
        host.Check(2, .125f, 0, -1);
        host.Check(2, 0, .25f);
        host.Check(2.5, 0, .25f, -1);
        host.Check(3, live ? .25f : 0, live ? 0 : .25f);
        host.CheckEnd(VN_ACTION_OUTCOME_SUCCEEDED);
    }
}

TEST(MusicLiveHost, WithdrawingAnOuterExitRejoinsTheUnheardQueuePickupInProgress) {
    Scene host;
    auto& s = host.score;
    const auto current = s.Part(.125f, 0, 2);
    const auto next = s.Part(0, .25f, 2, true);
    auto& incoming = host.pack.additionalMedia.front().planar;
    std::fill_n(incoming.begin() + incoming.size() / 2, frame(.25), .0625f);
    const auto queue = s.Group({current, next}, {}, {});
    const auto cave = s.Part(.5f, 0, 8);
    ASSERT_NO_FATAL_FAILURE(host.Start(s.Group({queue, cave}, host.pack.variableId,
                                              {{.exitAt = Exit::ExitPoint}})));
    ASSERT_NO_FATAL_FAILURE(host.Change(.25, 1));
    ASSERT_NO_FATAL_FAILURE(host.Change(1.75, 0));
    ASSERT_NO_FATAL_FAILURE(host.Through(4.2));
    host.Check(1.5, .125f, 0);
    host.Check(1.75, .125f, 0, -1);
    const auto resumed = host.FirstRight();
    EXPECT_GE(resumed, host.start + frame(1.75));
    EXPECT_LT(resumed, host.start + frame(1.8));
    if (resumed < host.pcm.size()) Sample(host, resumed, .125f, .125f);
    host.Check(2, .125f, .125f, -1);
    host.Check(2, 0, .25f);
    host.Check(4, 0, .25f, -1);
    host.Check(4, 0, 0);
    // The outer Live listener stays armed even after the Queue ends.
    ASSERT_NO_FATAL_FAILURE(host.Change(4.25, 1));
    ASSERT_NO_FATAL_FAILURE(host.Through(4.5));
    host.Check(4.45, .5f, 0);
    host.Stop();
}

TEST(MusicLiveHost, SeekingIntoAPostponedRowPreservesItsPickupAndFollowingSeam) {
    for (const bool split : {false, true}) {
        SCOPED_TRACE(split);
        for (double position : {0., .3, .9, 2.3}) {
            SCOPED_TRACE(position);
            Scene host;
            auto& s = host.score;
            auto& p = host.pack.music;
            const auto a = s.Sound(.2, .125f, 0);
            const auto b = s.Sound(split ? .5 : 2.5, 0, .25f);
            auto& pcm = host.pack.additionalMedia.back().planar;
            std::fill_n(pcm.begin() + pcm.size() / 2, frame(.25), .0625f);
            std::fill_n(pcm.begin() + pcm.size() / 2 + frame(.25), frame(.25), .1875f);
            p.trackBounds.push_back({-500000000, 2000000000, 2000000000});
            p.tracks.push_back({0, {0, split ? 2u : 1u}});
            p.clips.push_back({ObjectId(87001), 2, 3, 0, 0, 0, -500000000, split ? 500000000LL : 2500000000LL});
            Ref track;
            if (split) {
                const auto body = s.Sound(2, 0, .25f);
                p.clips.push_back({ObjectId(87002), 2, 4, 1, 1, 1, 0, 2000000000});
                track = s.Add(Kind::Track, 0, {b, body});
            } else track = s.Add(Kind::Track, 0, {b});
            const auto c = s.Sound(.5, .375f, 0);
            ASSERT_NO_FATAL_FAILURE(host.Start(s.Group({a, track, c}, {}, {{.whenLate = Late::Postpone}})));
            auto start = host.start;
            if (position) {
                VnMusicActionControlV1 request{sizeof(request)};
                request.command = VN_MUSIC_ACTION_SEEK;
                request.firing = host.firing;
                request.positionFrame = frame(position);
                VnMusicActionStatusV1 status{sizeof(status)};
                ASSERT_EQ(VN_OK, Vn_ControlMusicAction(&request, &status));
                start = status.effectiveMixFrame;
            }
            const auto at = [&](double t) { return start + (frame(t) - frame(position)); };
            ASSERT_NO_FATAL_FAILURE(host.RenderTo(at(3.2)));
            if (!position) {
                Sample(host, start, .125f, .0625f);
                Sample(host, at(.2), 0, .0625f);
            } else Sample(host, start, 0, position < .5 ? .1875f : .25f);
            if (position < .5) {
                Sample(host, at(.5) - 1, 0, .1875f);
                Sample(host, at(.5), 0, .25f);
            }
            Sample(host, at(2.5) - 1, 0, .25f);
            Sample(host, at(2.5), .375f, 0);
            Sample(host, at(3) - 1, .375f, 0);
            Sample(host, at(3), 0, 0);
            host.CheckEnd(VN_ACTION_OUTCOME_SUCCEEDED);
        }
    }
}

void CheckExitDuringRecovery([[maybe_unused]] bool competingClaim) {
    Scene host;
    auto& s = host.score;
    s.Range(2);
    const auto a = s.Part(.25f, 0, 8);
    const auto b = s.Part(0, .25f, 8);
    const auto c = s.Part(0, .125f, 8);
    const auto root = s.Group({a, b, c}, host.pack.variableId, {
        {.from = firstChild, .to = secondChild, .exitAt = Exit::NextBar,
         .fadeOut = {.enabled = 1, .offsetNs = -1000000000, .durationNs = 1000000000}},
        {.from = firstChild, .to = thirdChild, .exitAt = Exit::Immediate, .fadeOut = oneSecond}, {}});
    ASSERT_NO_FATAL_FAILURE(host.Start(root));
    ASSERT_NO_FATAL_FAILURE(host.Change(2.25, 1));
    ASSERT_NO_FATAL_FAILURE(host.Change(3.25, 0));
#if HARKEN_ENGINE_DEV && defined(HARKEN_TEST_CORE_INJECTION)
    if (competingClaim) {
        auto& engine = *host.session->Engine();
        auto& tree = *engine.musicSession->trees.front();
        auto& queue = engine.voices.MusicAudio();
        const auto prior = std::find_if(tree.operations.begin(), tree.operations.end(), [&](const auto& op) {
            return op->published && !op->cancelled && !op->retired &&
                op->purpose == harken::EngineMusicPurpose::Transition &&
                op->desc.sourceFrame < host.pcm.size() && op->desc.targetFrame > host.pcm.size();
        });
        ASSERT_NE(tree.operations.end(), prior);
        auto& fade = **prior;
        // A silent clock competes immediately after the real source fade
        // is withdrawn. A later retry must not move that first reversal.
        auto clock = std::make_unique<harken::EngineMusicOperation>();
        clock->attempt = fade.attempt;
        clock->attempt.op.sequence = tree.nextOperation + 1024;
        clock->anchor = host.pcm.size() + block;
        clock->desc.key = fade.desc.key;
        clock->desc.key.sequence = tree.nextOperation++;
        clock->desc.targetFrame = clock->anchor;
        clock->desc.transport = &tree.transport;
        ASSERT_EQ(VN_OK, clock->audio.Prepare(clock->desc));
        ASSERT_EQ(VN_OK, queue.Publish(clock->audio));
        clock->published = true;
        auto& joined = *clock;
        tree.operations.push_back(std::move(clock));
        tree.afterWithdrawalForTest = [](auto& owner, auto&) {
            owner.afterWithdrawalForTest = nullptr;
            auto& engine = *harken::detail::ActiveEngine();
            engine.voices.MusicAudio().BeginQuantum(engine.mixer.BlocksRendered() * block, block);
        };
        ASSERT_NO_FATAL_FAILURE(host.Render(1));
        ASSERT_FALSE(tree.afterWithdrawalForTest);
        EXPECT_TRUE(fade.cancelled);
        EXPECT_TRUE(joined.audio.Receipt().locked);
        EXPECT_TRUE(tree.claim && tree.claim->key == joined.desc.key);
        EXPECT_EQ(VN_OK, Vn_Update());
        EXPECT_TRUE(tree.claim);
        queue.EndQuantum();
        EXPECT_EQ(joined.anchor, joined.audio.Receipt().targetStarted);
    }
#endif
    ASSERT_NO_FATAL_FAILURE(host.Change(3.375, 2));
    ASSERT_NO_FATAL_FAILURE(host.Through(4.5));
    const auto at = host.FirstRight();
    ASSERT_GT(at, host.start + frame(3.375));
    ASSERT_LT(at, host.start + frame(3.45));
    const auto peak = host.pcm[at - 1] + .25f / rate;
    ASSERT_LT(peak, .25f);
    ASSERT_GT(peak, .19f);
    for (std::uint64_t i = at; i < host.pcm.size(); ++i) {
        const float level = std::max(0.f, peak - .25f * float(i - at) / rate);
        ASSERT_NEAR(level, host.pcm[i], .00001f) << i;
        ASSERT_FLOAT_EQ(.125f, host.right[i]) << i;
    }
    host.Stop();
}

TEST(MusicLiveHost, ANewExitDuringRecoveryStartsAtTheCurrentSourceLevel) {
    CheckExitDuringRecovery(false);
}

#if HARKEN_ENGINE_DEV
TEST(MusicLiveHost, ClaimingASiblingDoesNotMoveAnAlreadyReversingFade) {
    CheckExitDuringRecovery(true);
}
#endif

constexpr m::Fade beforeBar{.enabled = 1, .offsetNs = -1000000000, .durationNs = 1000000000};

void CheckReversedExit(const Scene& host, double withdrawn, std::uint64_t end) {
    const auto begin = host.start + frame(3);
    ASSERT_GT(end, begin);
    ASSERT_LE(end, host.pcm.size());
    const auto minimum = std::min_element(host.pcm.begin() + begin, host.pcm.begin() + end);
    const auto turn = static_cast<std::uint64_t>(minimum - host.pcm.begin());
    ASSERT_GE(turn, host.start + frame(withdrawn));
    ASSERT_LT(turn, host.start + frame(withdrawn + .075));
    for (auto i = begin; i < end; ++i) {
        const auto phase = i <= turn ? i - begin : turn - begin - std::min(turn - begin, i - turn);
        ASSERT_NEAR(.25f * (1.f - float(phase) / rate), host.pcm[i], .00001f) << i;
        ASSERT_FLOAT_EQ(0.f, host.right[i]) << i;
    }
}

void StartInnerExit(Scene& host, m::Fade fade) {
    auto& s = host.score;
    const auto a = s.Part(.25f, 0, 8);
    const auto b = s.Group({s.Part(0, .125f, 4), s.Part(0, .25f, 4)}, s.inner, {});
    s.music.containers.back().response = m::Response::Fixed;
    ASSERT_NO_FATAL_FAILURE(host.Start(s.Group({a, b}, host.pack.variableId,
        {{.from = firstChild, .to = secondChild, .exitAt = Exit::NextBar, .fadeOut = fade}, {}})));
    ASSERT_NO_FATAL_FAILURE(host.Change(2.25, 1));
}

TEST(MusicLiveHost, InnerReselectionKeepsThePhaseWithinAFlatPartOfTheExitCurve) {
    Scene host;
    auto& p = host.score.music;
    p.points = {{0, 1}, {.25f, .5f}, {.75f, .5f}, {1, 0}};
    p.handles = {{.0625f, .875f, .1875f, .625f}, {.375f, .5f, .625f, .5f},
                 {.8125f, .375f, .9375f, .125f}};
    p.curves.push_back({7, {0, 4}, {0, 3}});
    auto fade = beforeBar;
    fade.curve = 0;
    ASSERT_NO_FATAL_FAILURE(StartInnerExit(host, fade));
    ASSERT_NO_FATAL_FAILURE(WriteAt(host, host.start + frame(3.5), host.score.inner, 1));
    ASSERT_NO_FATAL_FAILURE(host.Through(4.25));
    const auto begin = host.start + frame(3);
    for (auto i = begin; i < host.pcm.size(); ++i) {
        const float x = float(i - begin) / rate;
        const float gain = x < .25f ? 1.f - 2.f * x : x < .75f ? .5f : std::max(0.f, 2.f - 2.f * x);
        ASSERT_NEAR(.25f * gain, host.pcm[i], .00001f) << i;
        ASSERT_FLOAT_EQ(i < begin + rate ? 0.f : .25f, host.right[i]) << i;
    }
    host.Stop();
}

TEST(MusicLiveHost, WithdrawingAnInnerReselectionRecoversTheEntireOriginalExit) {
    Scene host;
    ASSERT_NO_FATAL_FAILURE(StartInnerExit(host, beforeBar));
    ASSERT_NO_FATAL_FAILURE(WriteAt(host, host.start + frame(3.25), host.score.inner, 1));
    ASSERT_NO_FATAL_FAILURE(host.Change(3.5, 0));
    ASSERT_NO_FATAL_FAILURE(host.Through(4.25));
    ASSERT_NO_FATAL_FAILURE(CheckReversedExit(host, 3.5, host.pcm.size()));
    host.Stop();
}

TEST(MusicLiveHost, WithdrawingAFutureExitLeavesThePreviousRecoveryIntact) {
    Scene host;
    auto& s = host.score;
    s.Range(2);
    const auto a = s.Part(.25f, 0, 8);
    const auto b = s.Part(0, .25f, 4);
    const auto c = s.Part(0, .125f, 4);
    ASSERT_NO_FATAL_FAILURE(host.Start(s.Group({a, b, c}, host.pack.variableId, {
        {.from = firstChild, .to = secondChild, .exitAt = Exit::NextBar, .fadeOut = beforeBar},
        {.from = firstChild, .to = thirdChild, .exitAt = Exit::NextBar,
         .fadeOut = {.enabled = 1, .offsetNs = -400000000, .durationNs = 400000000}}, {}})));
    ASSERT_NO_FATAL_FAILURE(host.Change(2.25, 1));
    ASSERT_NO_FATAL_FAILURE(host.Change(3.375, 0));
    ASSERT_NO_FATAL_FAILURE(host.Change(3.45, 2));
    ASSERT_NO_FATAL_FAILURE(host.Change(3.52, 0));
    ASSERT_NO_FATAL_FAILURE(host.Through(4.25));
    ASSERT_NO_FATAL_FAILURE(CheckReversedExit(host, 3.375, host.pcm.size()));
    host.Stop();
}

TEST(MusicLiveHost, AnExitTakesOverTheRecoveryOnANewClipWithoutMultiplyingItTwice) {
    Scene host;
    auto& s = host.score;
    s.Range(2);
    auto& p = s.music;
    const auto first = s.Sound(3.5, .25f, 0);
    const auto second = s.Sound(4.5, .25f, 0);
    p.tracks.push_back({m::absent, {0, 2}});
    p.clips.push_back({ObjectId(s.serial++), 7, 9, 0, 0, 0, 0, 6720});
    p.clips.push_back({ObjectId(s.serial++), 7, 10, 1, 1, 1, 6720, 8640});
    const auto track = s.Add(Kind::Track, 0, {first, second});
    p.segments.push_back({{0, 15360, 15360}, {}});
    const auto a = s.Add(Kind::Segment, 0, {track});
    const auto b = s.Part(0, .25f, 4);
    const auto c = s.Part(0, .125f, 4);
    ASSERT_NO_FATAL_FAILURE(host.Start(s.Group({a, b, c}, host.pack.variableId, {
        {.from = firstChild, .to = secondChild, .exitAt = Exit::NextBar, .fadeOut = beforeBar},
        {.from = firstChild, .to = thirdChild, .exitAt = Exit::Immediate, .fadeOut = oneSecond}, {}})));
    ASSERT_NO_FATAL_FAILURE(host.Change(2.25, 1));
    auto& engine = *host.session->Engine();
    const auto& tree = *engine.musicSession->trees.front();
    const auto entered = std::find_if(tree.leaves.begin(), tree.leaves.end(), [&](const auto& leaf) {
        return leaf->binding.render && leaf->planned.need.leaf.sound == first.stableId;
    });
    ASSERT_NE(tree.leaves.end(), entered);
    const auto oldRender = (*entered)->binding.render;
    ASSERT_NO_FATAL_FAILURE(host.Change(3.375, 0));
    ASSERT_NO_FATAL_FAILURE(host.Change(3.625, 2));
    // The previous render is gone. Recovery now belongs to the next
    // clip's binding, and cannot depend on reversing the retired voice.
    EXPECT_EQ(nullptr, engine.voices.Resolve(oldRender));
    ASSERT_TRUE(std::any_of(tree.leaves.begin(), tree.leaves.end(), [&](const auto& leaf) {
        return leaf->planned.need.leaf.sound == second.stableId && leaf->binding.render &&
            leaf->binding.render != oldRender && engine.voices.Resolve(leaf->binding.render);
    }));
    ASSERT_NO_FATAL_FAILURE(host.Through(4.75));
    const auto at = host.FirstRight();
    ASSERT_GE(at, host.start + frame(3.625));
    ASSERT_LT(at, host.start + frame(3.7));
    ASSERT_NO_FATAL_FAILURE(CheckReversedExit(host, 3.375, at));
    const float peak = host.pcm[at - 1] + .25f / rate;
    for (auto i = at; i < host.pcm.size(); ++i) {
        ASSERT_NEAR(std::max(0.f, peak - .25f * float(i - at) / rate), host.pcm[i], .00001f) << i;
        ASSERT_FLOAT_EQ(.125f, host.right[i]) << i;
    }
    host.Stop();
}

TEST(MusicLiveHost, InnerReselectionDuringTwoEnvelopesPreservesBothSourceCurves) {
    std::vector<float> original;
    for (const bool reselect : {false, true}) {
        Scene host;
        auto& s = host.score;
        s.Range(2);
        const auto a = s.Part(.25f, 0, 8);
        const auto b = s.Part(0, .25f, 4);
        const auto c = s.Group({s.Part(0, .125f, 4), s.Part(0, .25f, 4)}, s.inner, {});
        s.music.containers.back().response = m::Response::Fixed;
        ASSERT_NO_FATAL_FAILURE(host.Start(s.Group({a, b, c}, host.pack.variableId, {
            {.from = firstChild, .to = secondChild, .exitAt = Exit::NextBar, .fadeOut = beforeBar},
            {.from = firstChild, .to = thirdChild, .exitAt = Exit::NextBar,
             .fadeOut = {.enabled = 1, .offsetNs = -400000000, .durationNs = 400000000}}, {}})));
        ASSERT_NO_FATAL_FAILURE(host.Change(2.25, 1));
        ASSERT_NO_FATAL_FAILURE(host.Change(3.375, 0));
        ASSERT_NO_FATAL_FAILURE(host.Change(3.45, 2));
        if (reselect) ASSERT_NO_FATAL_FAILURE(WriteAt(host, host.start + frame(3.65), s.inner, 1));
        ASSERT_NO_FATAL_FAILURE(host.Through(4.25));
        if (!reselect) original = host.pcm;
        ASSERT_EQ(original.size(), host.pcm.size());
        for (std::size_t i = 0; i < original.size(); ++i)
            ASSERT_NEAR(original[i], host.pcm[i], .00001f) << i;
        host.Check(4, 0, reselect ? .25f : .125f);
        host.Stop();
    }
}
} // namespace
