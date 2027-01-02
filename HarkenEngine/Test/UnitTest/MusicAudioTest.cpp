#include "harken/core/MusicAudio.h"
#include "harken/core/LogicAllocCheckpoint.h"
#include "AllocationProbe.h"

#include <gtest/gtest.h>
#include <array>
#include <barrier>
#include <latch>
#include <thread>

namespace harken::music {
namespace {

using Frame = std::uint64_t;
constexpr Frame never = kNoMusicFrame;
constexpr VnVoiceHandle source = 0x100000003ULL;
constexpr VnVoiceHandle target = 0x200000003ULL;

MusicPlaybackKey Key(Frame sequence) {
    MusicPlaybackKey key{};
    key.sequence = sequence;
    key.attempt = 1;
    return key;
}

TEST(MusicAudio, SilentClaimAndDeferredReceiptHoldSnapshotUntilWorkerJoin) {
    MusicAudioOperation op;
    MusicAudioQueue queue;
    ASSERT_EQ(VN_OK, op.Prepare({Key(1), 3, 5, 7, 9}));
    ASSERT_EQ(VN_OK, queue.Publish(op));
    queue.BeginQuantum(0, 8);
    EXPECT_TRUE(op.Receipt().locked);
    EXPECT_EQ(never, op.Receipt().targetStarted);
    EXPECT_EQ(VN_IN_USE, op.Cancel(Key(1), 4));
    EXPECT_EQ(VN_IN_USE, op.DisarmTarget(Key(1)));
    EXPECT_EQ(VN_STALE_HANDLE, op.Stop(Key(2), 5));
    ASSERT_EQ(VN_OK, queue.Retire(op));
    queue.Collect();
    EXPECT_FALSE(op.Reusable());
    queue.EndQuantum();
    const auto r = op.Receipt();
    EXPECT_EQ(3u, r.sourceApplied);
    EXPECT_EQ(5u, r.targetStarted);
    EXPECT_EQ(7u, r.synced);
    EXPECT_EQ(never, r.stopped);
    queue.Collect();
    EXPECT_TRUE(op.Reusable());
    queue.BeginQuantum(8, 8);
    queue.EndQuantum();
    EXPECT_EQ(never, op.Receipt().stopped);
}

TEST(MusicAudio, StopOrAncestorEndWinsClaimEvenWithReversePublicationOrder) {
    MusicAudioBinding b{target, MusicVoiceRole::Target, 6, 30};
    MusicAudioBinding parent{target, MusicVoiceRole::Gain};
    MusicAudioOperation a, z;
    MusicAudioQueue queue;
    ASSERT_EQ(VN_OK, a.Prepare({Key(1), 0, 6, 8, never, {&b, 1}}));
    ASSERT_EQ(VN_OK, z.Prepare({Key(2), never, never, never, 6, {&parent, 1}}));
    MusicAudioOperation* pair[]{&a, &z};
    ASSERT_EQ(VN_OK, queue.Publish(pair));
    queue.BeginQuantum(0, 16);
    Frame first = 0, last = 16;
    bool terminal = false;
    queue.View(target).Window(first, last, terminal);
    EXPECT_EQ(first, last);
    EXPECT_TRUE(terminal);
    EXPECT_EQ(6u, last);
    EXPECT_FALSE(queue.View(source).Valid());
    queue.EndQuantum();
    EXPECT_FALSE(a.Receipt().locked);
    EXPECT_EQ(never, a.Receipt().targetStarted);
    EXPECT_EQ(never, a.Receipt().synced);
    EXPECT_EQ(6u, z.Receipt().stopped);
    ASSERT_EQ(VN_OK, queue.Retire(z));
    ASSERT_EQ(VN_OK, queue.Retire(a));
    ASSERT_EQ(VN_OK, a.Prepare({Key(3), 4, 8, 12, never, {&b, 1}}));
    ASSERT_EQ(VN_OK, queue.Publish(a));
    ASSERT_EQ(VN_OK, a.Stop(Key(3), 8));
    queue.BeginQuantum(0, 16);
    queue.EndQuantum();
    EXPECT_EQ(8u, a.Receipt().stopped);
    EXPECT_EQ(never, a.Receipt().targetStarted);
}

TEST(MusicAudio, MissingTargetPreventsWholeGroupAndRestoresTheSource) {
    MusicGainSegment fade{0, 10, 1, 0, 0, 1, {}, true};
    MusicAudioBinding bindings[]{{source, MusicVoiceRole::Source, 0, 10, {&fade, 1}},
        {target, MusicVoiceRole::Target, 6}, {target + 1, MusicVoiceRole::Target, 6}};
    MusicAudioOperation op;
    MusicAudioQueue queue;
    ASSERT_EQ(VN_OK, op.Prepare({Key(1), 0, 6, 9, never, bindings}));
    ASSERT_EQ(VN_OK, queue.Publish(op));
    queue.BeginQuantum(0, 16, [](void*, VnVoiceHandle h, Frame) noexcept { return h == target ? MusicAudioFault::None : MusicAudioFault::Unavailable; });
    Frame begin = 0, end = 16;
    bool terminal = false;
    queue.View(target).Window(begin, end, terminal);
    EXPECT_TRUE(terminal);
    EXPECT_EQ(begin, end);
    const auto src = queue.View(source);
    EXPECT_FLOAT_EQ(0.5f, src.Gain(5));
    EXPECT_FLOAT_EQ(0.4f, src.Gain(6));
    EXPECT_FLOAT_EQ(0.5f, src.Gain(7));
    EXPECT_FLOAT_EQ(1.0f, src.Gain(12));
    begin = 0;
    end = 16;
    src.Window(begin, end, terminal);
    EXPECT_FALSE(terminal);
    EXPECT_EQ(16u, end);
    queue.EndQuantum();
    EXPECT_FALSE(op.Receipt().locked);
    EXPECT_EQ(6u, op.Receipt().faultFrame);
    EXPECT_EQ(VN_DEVICE_ERROR, op.Receipt().Result());
    EXPECT_EQ(never, op.Receipt().targetStarted);
    EXPECT_EQ(never, op.Receipt().synced);
}

TEST(MusicAudio, HoldingAnUnheardVoiceSurvivesAnOldSnapshotDuringReplacement) {
    MusicAudioBinding oldBindings[]{{source, MusicVoiceRole::Source, 0, 6}, {target, MusicVoiceRole::Target, 6, 7}};
    MusicAudioBinding newBindings[]{{source, MusicVoiceRole::Source, 0, 9}, {target, MusicVoiceRole::Target, 9, 20}};
    MusicAudioOperation old, next;
    MusicAudioQueue queue;
    ASSERT_EQ(VN_OK, old.Prepare({Key(1), 6, 6, 6, never, oldBindings}));
    ASSERT_EQ(VN_OK, next.Prepare({Key(2), 9, 9, 9, never, newBindings}));
    ASSERT_EQ(VN_OK, queue.Publish(old));
    ASSERT_EQ(VN_OK, old.HoldTarget(Key(1)));
    EXPECT_EQ(VN_IN_USE, old.HoldTarget(Key(1)));
    old.ReleaseTargetHold();
    ASSERT_EQ(VN_OK, old.HoldTarget(Key(1)));
    MusicAudioPublication ticket;
    MusicAudioOperation* add[]{&next};
    MusicAudioOperation* remove[]{&old};
    ASSERT_EQ(VN_OK, queue.PreparePublish(add, ticket, {}, remove));
    queue.BeginQuantum(0, 8);
    queue.Commit(std::move(ticket));
    Frame first = 0, last = 8;
    bool terminal = false;
    queue.View(source).Window(first, last, terminal);
    EXPECT_EQ(8u, last);
    EXPECT_FALSE(terminal);
    queue.View(target).Window(first, last, terminal);
    EXPECT_EQ(first, last);
    EXPECT_FALSE(terminal);
    EXPECT_FALSE(old.Reusable());
    queue.EndQuantum();
    EXPECT_EQ(never, old.Receipt().targetStarted);
    EXPECT_EQ(never, old.Receipt().synced);
    queue.Collect();
    EXPECT_TRUE(old.Reusable());
    queue.BeginQuantum(8, 8);
    EXPECT_EQ(VN_IN_USE, next.HoldTarget(Key(2)));
    first = 8;
    last = 16;
    queue.View(target).Window(first, last, terminal);
    EXPECT_EQ(9u, first);
    EXPECT_FALSE(terminal);
    queue.EndQuantum();
    EXPECT_EQ(9u, next.Receipt().targetStarted);
}

TEST(MusicAudio, HoldingAnUnheardVoiceStillHonorsStopAndRollback) {
    for (const bool rollback : {false, true}) {
        MusicAudioBinding b{target, MusicVoiceRole::Target, 12};
        MusicAudioOperation op;
        MusicAudioQueue queue;
        ASSERT_EQ(VN_OK, op.Prepare({Key(1), 12, 12, 12, never, {&b, 1}}));
        ASSERT_EQ(VN_OK, queue.Publish(op));
        ASSERT_EQ(VN_OK, op.HoldTarget(Key(1)));
        if (rollback) {
            op.ReleaseTargetHold();
            ASSERT_EQ(VN_OK, op.Cancel(Key(1), 5));
        } else {
            ASSERT_EQ(VN_OK, op.Stop(Key(1), 5));
        }
        queue.BeginQuantum(0, 8);
        Frame first = 0, last = 8;
        bool terminal = false;
        queue.View(target).Window(first, last, terminal);
        EXPECT_TRUE(terminal);
        EXPECT_EQ(first, last);
        queue.EndQuantum();
        EXPECT_EQ(5u, rollback ? op.Receipt().invalidated : op.Receipt().stopped);
        EXPECT_EQ(never, op.Receipt().targetStarted);
        ASSERT_EQ(VN_OK, queue.Retire(op));
        queue.Collect();
        EXPECT_TRUE(op.Reusable());
    }
}

TEST(MusicAudio, ReleasingTheOldTargetDoesNotReverseItsSourceUntilTheDeadline) {
    for (const bool ready : {false, true}) {
        SCOPED_TRACE(ready);
        MusicGainSegment fade{0, 20, 1, 0, 0, 1, {}, true};
        MusicAudioBinding bindings[]{{source, MusicVoiceRole::Source, 0, 20, {&fade, 1}},
                                     {target, MusicVoiceRole::Target, 12}};
        MusicAudioOperation op;
        MusicAudioQueue queue;
        ASSERT_EQ(VN_OK, op.Prepare({Key(1), 0, 12, 12, never, bindings}));
        ASSERT_EQ(VN_OK, queue.Publish(op));
        queue.BeginQuantum(0, 4);
        EXPECT_FLOAT_EQ(.85f, queue.View(source).Gain(3));
        queue.EndQuantum();
        EXPECT_EQ(VN_STALE_HANDLE, op.DisarmTarget(Key(2)));
        ASSERT_EQ(VN_OK, op.DisarmTarget(Key(1)));
        ASSERT_EQ(VN_OK, op.DisarmTarget(Key(1)));
        queue.BeginQuantum(4, 4);
        Frame begin = 4, end = 8;
        bool terminal = false;
        queue.View(target).Window(begin, end, terminal);
        EXPECT_TRUE(terminal);
        EXPECT_EQ(begin, end);
        EXPECT_FLOAT_EQ(.65f, queue.View(source).Gain(7));
        queue.EndQuantum();
        EXPECT_EQ(never, op.Receipt().targetStarted);
        if (ready) ASSERT_EQ(VN_OK, op.CancelAndReplace(Key(1), 8));
        queue.BeginQuantum(8, 24);
        EXPECT_FLOAT_EQ(ready ? 1.f : .5f, queue.View(source).Gain(10));
        EXPECT_FLOAT_EQ(ready ? 1.f : .4f, queue.View(source).Gain(12));
        EXPECT_FLOAT_EQ(ready ? 1.f : .5f, queue.View(source).Gain(14));
        EXPECT_FLOAT_EQ(1.f, queue.View(source).Gain(25));
        queue.EndQuantum();
        EXPECT_EQ(ready ? 8u : 12u, op.Receipt().invalidated);
        EXPECT_EQ(never, op.Receipt().faultFrame);
        EXPECT_EQ(never, op.Receipt().targetStarted);
        EXPECT_EQ(never, op.Receipt().synced);
        EXPECT_TRUE(op.RecoveryComplete());
        EXPECT_EQ(VN_IN_USE, op.DisarmTarget(Key(1)));
    }
}

TEST(MusicAudio, ReversalAndSameLevelHandoffLeaveOtherAncestorsIntact) {
    for (const bool replace : {true, false}) {
        SCOPED_TRACE(replace);
        MusicGainSegment out{0, 20, 1, 0, 0, 1, {}, true};
        MusicGainSegment in{5, 20, 1, 0, 0.25, 1, {}, true};
        MusicGainSegment ancestor{0, 20, 0.8f, 0.8f};
        MusicAudioBinding old{source, MusicVoiceRole::Source, 0, 20, {&out, 1}};
        MusicAudioBinding gain{source, MusicVoiceRole::Gain, 0, never, {&ancestor, 1}};
        MusicAudioBinding next{source, MusicVoiceRole::Source, 5, 20, {&in, 1}};
        MusicAudioOperation a, g, b;
        MusicAudioQueue queue;
        ASSERT_EQ(VN_OK, a.Prepare({Key(1), 0, 16, 18, never, {&old, 1}}));
        ASSERT_EQ(VN_OK, g.Prepare({Key(2), 0, never, never, never, {&gain, 1}}));
        ASSERT_EQ(VN_OK, queue.Publish(a));
        ASSERT_EQ(VN_OK, queue.Publish(g));
        queue.BeginQuantum(0, 5);
        EXPECT_FLOAT_EQ(0.64f, queue.View(source).Gain(4));
        queue.EndQuantum();
        if (replace) {
            ASSERT_EQ(VN_OK, a.CancelAndReplace(Key(1), 5));
            ASSERT_EQ(VN_OK, b.Prepare({Key(3), 5, 18, 20, never, {&next, 1}}));
            ASSERT_EQ(VN_OK, queue.Publish(b));
        } else ASSERT_EQ(VN_OK, a.Cancel(Key(1), 5));
        queue.BeginQuantum(5, 20);
        EXPECT_FLOAT_EQ(0.60f, queue.View(source).Gain(5));
        EXPECT_FLOAT_EQ(replace ? 0.4f : 0.8f, queue.View(source).Gain(10));
        queue.EndQuantum();
        EXPECT_EQ(5u, a.Receipt().invalidated);
        EXPECT_EQ(never, a.Receipt().targetStarted);
    }
}

void CheckRecoveryHandoff(Frame firstWritable, bool prepareFirst, unsigned pause) {
    SCOPED_TRACE(::testing::Message() << firstWritable << " prepareFirst=" << prepareFirst << " pause=" << pause);
    MusicTransport clock;
    MusicGainSegment fade{0, 20, 1, 0, 0, 1, {}, true};
    MusicGainSegment next{8, 20, .9f, 0, 0, 1, {}, true};
    MusicAudioBinding old{source, MusicVoiceRole::Source, 0, 20, {&fade, 1}};
    MusicAudioBinding incoming{source, MusicVoiceRole::Source, 8, 20, {&next, 1}};
    MusicAudioBinding trigger{target, MusicVoiceRole::Target, 5};
    MusicAudioOperation a, b, c, sibling;
    MusicAudioQueue queue;
    ASSERT_EQ(VN_OK, a.Prepare({Key(1), 0, 16, 18, never, {&old, 1}, &clock}));
    ASSERT_EQ(VN_OK, b.Prepare({Key(2), 0, 5, 6, never, {&trigger, 1}, &clock}));
    ASSERT_EQ(VN_OK, c.Prepare({Key(3), 8, 17, 18, never, {&incoming, 1}, &clock}));
    ASSERT_EQ(VN_OK, queue.Publish(a));
    ASSERT_EQ(VN_OK, queue.Publish(b));
    if (pause) ASSERT_EQ(VN_OK, clock.FreezeAt(4));
    queue.BeginQuantum(0, 5);
    queue.EndQuantum();

    if (pause) {
        ASSERT_EQ(VN_OK, clock.ResumeAt(4 + pause));
        queue.BeginQuantum(5, pause);
        queue.EndQuantum();
    }
    MusicAudioPublication ticket;
    MusicAudioOperation* add[] = {&c};
    const MusicAudioTakeover cuts[] = {{&a, Key(1), &c, Key(3), 8}};
    if (prepareFirst) ASSERT_EQ(VN_OK, queue.PreparePublish(add, ticket, {}, {}, cuts));
    std::latch reading{1}, resume{1};
    struct Race { std::latch& reading; std::latch& resume; } race{reading, resume};
    std::thread render([&] {
        queue.BeginQuantum(5 + pause, static_cast<unsigned>(firstWritable - 5), [](void* ctx, VnVoiceHandle, Frame) noexcept {
            auto& race = *static_cast<Race*>(ctx);
            race.reading.count_down();
            race.resume.wait();
            return MusicAudioFault::None;
        }, &race);
    });
    reading.wait();
    const auto cancel = a.Cancel(Key(1), 5);
    const auto publish = prepareFirst ? VN_OK : queue.PreparePublish(add, ticket, {}, {}, cuts);
    if (publish == VN_OK) queue.Commit(std::move(ticket));
    resume.count_down();
    render.join();
    EXPECT_EQ(VN_OK, cancel);
    EXPECT_EQ(VN_OK, publish);
    for (Frame f = 5; f < firstWritable; ++f)
        EXPECT_NEAR(.75f + .05f * (f - 5), queue.View(source).Gain(f + pause), 1e-6f) << f;
    queue.EndQuantum();
    EXPECT_EQ(5u + pause, a.Receipt().invalidated);
    EXPECT_EQ(firstWritable == 10, a.RecoveryComplete());
    // Rebuilding the snapshot on either side of the first new render
    // cannot reset the phase or retain the old binding after retirement.
    ASSERT_EQ(VN_OK, sibling.Prepare({Key(4), 0, never, never, never, {}, &clock}));
    ASSERT_EQ(VN_OK, queue.Publish(sibling));
    const float restored = .75f + .05f * (firstWritable - 5);
    for (Frame f = firstWritable; f < 20; ++f) {
        queue.BeginQuantum(f + pause, 1);
        EXPECT_NEAR(restored * (20 - f) / (20 - firstWritable),
            queue.View(source).Gain(f + pause), 1e-6f) << f;
        queue.EndQuantum();
        EXPECT_EQ(firstWritable + pause, c.Receipt().sourceApplied);
        if (f == firstWritable) ASSERT_EQ(VN_OK, queue.Retire(a));
        EXPECT_TRUE(a.RecoveryComplete());
        EXPECT_EQ(5u + pause, a.Receipt().invalidated);
    }
    EXPECT_EQ(17u + pause, c.Receipt().targetStarted);
}

TEST(MusicAudio, OldSnapshotReversesUntilThePublishedSourceActuallyTakesOver) {
    for (const bool prepareFirst : {false, true})
        for (const auto pause : {0u, 4u})
            for (Frame writable : {8u, 9u, 10u}) CheckRecoveryHandoff(writable, prepareFirst, pause);
}

TEST(MusicAudio, ReversingARetimedSourceRewindsThroughItsInheritedPhase) {
    for (const unsigned pause : {0u, 4u}) for (const bool again : {false, true}) {
        SCOPED_TRACE(::testing::Message() << "pause=" << pause << " again=" << again);
        MusicTransport clock;
        MusicGainSegment fade{0, 20, 1, 0, 0, 1, {}, true};
        MusicGainSegment next{8, 26, 1, 0, .1, 1, {}, true};
        next.elapsedBefore = 2;
        MusicGainSegment last{13, 32, 1, 0, .05, 1, {}, true};
        last.elapsedBefore = 1;
        MusicGainSegment ancestor{0, 30, .8f, .8f};
        MusicAudioBinding old{source, MusicVoiceRole::Source, 0, 20, {&fade, 1}};
        MusicAudioBinding incoming{source, MusicVoiceRole::Source, 8, 26, {&next, 1}};
        MusicAudioBinding outer{source, MusicVoiceRole::Gain, 0, never, {&ancestor, 1}};
        MusicAudioBinding finalExit{source, MusicVoiceRole::Source, 13, 32, {&last, 1}};
        MusicAudioOperation a, c, d, parent;
        MusicAudioQueue queue;
        ASSERT_EQ(VN_OK, a.Prepare({Key(1), 0, 16, 18, never, {&old, 1}, &clock}));
        ASSERT_EQ(VN_OK, c.Prepare({Key(2), 8, 17, 26, never, {&incoming, 1}, &clock}));
        ASSERT_EQ(VN_OK, parent.Prepare({Key(3), 0, never, never, never, {&outer, 1}, &clock}));
        ASSERT_EQ(VN_OK, queue.Publish(a));
        ASSERT_EQ(VN_OK, queue.Publish(parent));
        queue.BeginQuantum(0, 5);
        queue.EndQuantum();
        ASSERT_EQ(VN_OK, a.Cancel(Key(1), 5));
        queue.BeginQuantum(5, 4);
        MusicAudioPublication ticket;
        MusicAudioOperation* add[] = {&c};
        const MusicAudioTakeover cuts[] = {{&a, Key(1), &c, Key(2), 8}};
        ASSERT_EQ(VN_OK, queue.PreparePublish(add, ticket, {}, {}, cuts));
        queue.Commit(std::move(ticket));
        for (Frame f = 5; f < 9; ++f)
            EXPECT_NEAR(.8f * (.75f + .05f * (f - 5)), queue.View(source).Gain(f), 1e-6f);
        queue.EndQuantum();
        const Frame complete = again ? 20 : 16;
        for (Frame f = 9; f <= complete + 1; ++f) {
            if (again && f == 16) ASSERT_EQ(VN_OK, d.Cancel(Key(4), f));
            if (f == 11) ASSERT_EQ(VN_OK, c.Cancel(Key(2), f));
            if (pause && f == 12) {
                ASSERT_EQ(VN_OK, clock.FreezeAt(f));
                queue.BeginQuantum(f, pause);
                queue.EndQuantum();
                ASSERT_FALSE(c.RecoveryComplete());
                ASSERT_EQ(VN_OK, clock.ResumeAt(f + pause));
            }
            const auto mix = f >= 12 ? f + pause : f;
            queue.BeginQuantum(mix, 1);
            if (again && f == 13) {
                ASSERT_EQ(VN_OK, d.Prepare({Key(4), 13, 22, 32, never, {&finalExit, 1}, &clock}));
                MusicAudioOperation* extra[] = {&d};
                const MusicAudioTakeover replace[] = {{&c, Key(2), &d, Key(4), 13}};
                ASSERT_EQ(VN_OK, queue.PreparePublish(extra, ticket, {}, {}, replace));
                queue.Commit(std::move(ticket));
            }
            // Retrace two audible frames, then the inherited prefix and
            // the frame covered by the previous snapshot. The second handoff
            // starts inside that prefix, with its own remaining duration.
            const bool second = again && f >= 14;
            const Frame first = second ? 14 : 9;
            const Frame end = second ? 32 : 26;
            const Frame finish = second ? 20 : 16;
            const float level = second ? 1.f - .05f * 2 / 3 : .95f;
            const auto position = f < first + 2 ? f : 2 * (first + 2) - f;
            const float gain = f >= finish ? 1.f : position >= first
                ? level * (end - position) / (end - first)
                : 1.f - (1.f - level) * (finish - f) / (finish - first - 4);
            EXPECT_NEAR(.8f * gain, queue.View(source).Gain(mix), 1e-6f) << f;
            queue.EndQuantum();
            if (f == 9) ASSERT_EQ(VN_OK, queue.Retire(a));
            if (f <= (again ? 14u : 16u))
                EXPECT_EQ(f >= (again ? 14u : 15u), c.RecoveryComplete()) << f;
            if (f == (again ? 14u : 16u)) {
                EXPECT_EQ(9u, c.Receipt().sourceApplied);
                EXPECT_EQ(11u, c.Receipt().invalidated);
                EXPECT_EQ(never, c.Receipt().targetStarted);
                ASSERT_EQ(VN_OK, queue.Retire(c));
            }
            if (second && f <= complete) EXPECT_EQ(f + 1 >= complete, d.RecoveryComplete()) << f;
            if (second && f == complete) {
                EXPECT_EQ(14u + pause, d.Receipt().sourceApplied);
                EXPECT_EQ(16u + pause, d.Receipt().invalidated);
                EXPECT_EQ(never, d.Receipt().targetStarted);
                ASSERT_EQ(VN_OK, queue.Retire(d));
            }
        }
    }
}

TEST(MusicAudio, RecoveryCutRequiresTheMatchingPublishedBindingAndSurvivesLaterSnapshots) {
    for (bool separate : {false, true}) {
        SCOPED_TRACE(separate);
        MusicGainSegment fade{0, 32, 1, 0, 0, 1, {}, true};
        MusicGainSegment restore{8, 16, .75f, 1};
        MusicGainSegment next{12, 20, .875f, 0};
        MusicAudioBinding old{source, MusicVoiceRole::Source, 0, 32, {&fade, 1}};
        if (separate) old = {source, MusicVoiceRole::Gain, 8, 16, {&restore, 1}};
        MusicAudioBinding incoming{source, MusicVoiceRole::Source, 12, 20, {&next, 1}};
        MusicAudioBinding wrong{target, MusicVoiceRole::Source, 12, 20, {&next, 1}};
        MusicAudioOperation a, b, c, other;
        MusicTransport transport;
        MusicAudioQueue queue;
        ASSERT_EQ(VN_OK, a.Prepare({Key(1), separate ? never : 0, separate ? never : 28,
                                    never, never, {&old, 1}, &transport}));
        ASSERT_EQ(VN_OK, b.Prepare({Key(2), 12, 18, never, never, {&wrong, 1}, &transport}));
        ASSERT_EQ(VN_OK, c.Prepare({Key(3), 12, 18, never, never, {&incoming, 1}, &transport}));
        ASSERT_EQ(VN_OK, other.Prepare({Key(4), 0, never, never, never, {}, &transport}));
        ASSERT_EQ(VN_OK, queue.Publish(a));
        if (!separate) ASSERT_EQ(VN_OK, a.Cancel(Key(1), 8));
        queue.BeginQuantum(0, 10);
        EXPECT_FLOAT_EQ(.75f, queue.View(source).Gain(8));
        queue.EndQuantum();
        MusicAudioPublication ticket;
        MusicAudioOperation* add[] = {&c};
        MusicAudioOperation* invalid[] = {&b};
        MusicAudioTakeover cut{&a, Key(1), &c, Key(3), 12};
        MusicAudioTakeover bad{&a, Key(1), &b, Key(2), 12};
        EXPECT_EQ(VN_INVALID_ARG, queue.PreparePublish(invalid, ticket, {}, {}, {&bad, 1}));
        ++cut.incomingKey.attempt;
        EXPECT_EQ(VN_STALE_HANDLE, queue.PreparePublish(add, ticket, {}, {}, {&cut, 1}));
        --cut.incomingKey.attempt;
        detail::ArmLogicAllocFaultForTests(1, detail::LogicAllocSite::EngineStorage);
        const auto refused = queue.PreparePublish(add, ticket, {}, {}, {&cut, 1});
        detail::DisarmLogicAllocFaultForTests();
        EXPECT_EQ(VN_OUT_OF_MEMORY, refused);
        ASSERT_EQ(VN_OK, queue.PreparePublish(add, ticket, {}, {}, {&cut, 1}));
        queue.Cancel(ticket);
        EXPECT_TRUE(c.Reusable());
        ASSERT_EQ(VN_OK, queue.Publish(other));
        ASSERT_EQ(VN_OK, transport.FreezeAt(11));
        queue.BeginQuantum(10, 4);
        EXPECT_FLOAT_EQ(.8125f, queue.View(source).Gain(10));
        queue.EndQuantum();
        ASSERT_FALSE(a.RecoveryComplete());
        ASSERT_EQ(VN_OK, queue.PreparePublish(add, ticket, {}, {}, {&cut, 1}));
        queue.Commit(std::move(ticket));
        ASSERT_EQ(VN_OK, queue.Retire(other));
        ASSERT_EQ(VN_OK, transport.ResumeAt(15));
        queue.BeginQuantum(14, 4);
        EXPECT_FLOAT_EQ(.84375f, queue.View(source).Gain(15));
        EXPECT_FLOAT_EQ(.875f, queue.View(source).Gain(16));
        EXPECT_FLOAT_EQ(.765625f, queue.View(source).Gain(17));
        queue.EndQuantum();
        EXPECT_TRUE(a.RecoveryComplete());
        EXPECT_EQ(separate ? 16u : 8u, a.Receipt().invalidated);
        ASSERT_EQ(VN_OK, queue.Retire(c));
        queue.BeginQuantum(18, 1);
        EXPECT_FLOAT_EQ(1.f, queue.View(source).Gain(18));
        queue.EndQuantum();
    }
}

TEST(MusicAudio, PartialTakeoverKeepsTheOtherBindingRecoveringUntilItsOwnEnd) {
    for (const bool separate : {false, true}) {
        SCOPED_TRACE(separate);
        MusicTransport clock;
        MusicGainSegment fade{0, 32, 1, 0, 0, 1, {}, true};
        MusicGainSegment restore{8, 16, .75f, 1};
        MusicGainSegment next{12, 20, .875f, 0};
        const auto oldBinding = [&](VnVoiceHandle render) {
            return separate ? MusicAudioBinding{render, MusicVoiceRole::Gain, 8, 16, {&restore, 1}}
                            : MusicAudioBinding{render, MusicVoiceRole::Source, 0, 32, {&fade, 1}};
        };
        MusicAudioBinding old[] = {oldBinding(source), oldBinding(target)};
        MusicAudioBinding incoming{source, MusicVoiceRole::Source, 12, 20, {&next, 1}};
        MusicAudioOperation a, b;
        MusicAudioQueue queue;
        ASSERT_EQ(VN_OK, a.Prepare({Key(1), separate ? never : 0, separate ? never : 28, never, never, old, &clock}));
        ASSERT_EQ(VN_OK, b.Prepare({Key(2), 12, 18, never, never, {&incoming, 1}, &clock}));
        ASSERT_EQ(VN_OK, queue.Publish(a));
        if (!separate) ASSERT_EQ(VN_OK, a.Cancel(Key(1), 8));
        queue.BeginQuantum(0, 12);
        queue.EndQuantum();
        MusicAudioPublication ticket;
        MusicAudioOperation* add[] = {&b};
        MusicAudioTakeover cut{&a, Key(1), &b, Key(2), 12};
        ASSERT_EQ(VN_OK, queue.PreparePublish(add, ticket, {}, {}, {&cut, 1}));
        queue.Commit(std::move(ticket));
        queue.BeginQuantum(12, 2);
        EXPECT_FLOAT_EQ(.765625f, queue.View(source).Gain(13));
        EXPECT_FLOAT_EQ(.90625f, queue.View(target).Gain(13));
        queue.EndQuantum();
        EXPECT_FALSE(a.RecoveryComplete());
        ASSERT_EQ(VN_OK, queue.Retire(b));
        queue.BeginQuantum(14, 2);
        EXPECT_FLOAT_EQ(1.f, queue.View(source).Gain(14));
        EXPECT_FLOAT_EQ(.96875f, queue.View(target).Gain(15));
        queue.EndQuantum();
        EXPECT_TRUE(a.RecoveryComplete());
        EXPECT_EQ(separate ? 12u : 8u, a.Receipt().invalidated);
    }
}

TEST(MusicAudio, PausingAReversalKeepsItsInheritedProgressAndTheEnclosingGain) {
    MusicTransport transport;
    MusicGainSegment segment{5, 20, 1, 0, .25, 1, {}, true};
    segment.elapsedBefore = 5;
    MusicGainSegment ancestor{0, 20, .8f, .8f};
    MusicAudioBinding exit{source, MusicVoiceRole::Source, 5, 20, {&segment, 1}};
    MusicAudioBinding outer{source, MusicVoiceRole::Gain, 0, never, {&ancestor, 1}};
    MusicAudioOperation a, b;
    MusicAudioQueue queue;
    ASSERT_EQ(VN_OK, a.Prepare({Key(1), 5, 18, 20, never, {&exit, 1}, &transport}));
    ASSERT_EQ(VN_OK, b.Prepare({Key(2), 0, never, never, never, {&outer, 1}, &transport}));
    ASSERT_EQ(VN_OK, queue.Publish(a));
    ASSERT_EQ(VN_OK, queue.Publish(b));
    ASSERT_EQ(VN_OK, a.Cancel(Key(1), 10));
    ASSERT_EQ(VN_OK, transport.FreezeAt(12));
    queue.BeginQuantum(0, 16);
    EXPECT_FLOAT_EQ(.4f, queue.View(source).Gain(10));
    EXPECT_FLOAT_EQ(.44f, queue.View(source).Gain(11));
    queue.EndQuantum();
    EXPECT_FALSE(a.RecoveryComplete());
    ASSERT_EQ(VN_OK, transport.ResumeAt(20));
    queue.BeginQuantum(16, 10);
    EXPECT_FLOAT_EQ(.48f, queue.View(source).Gain(20));
    EXPECT_FLOAT_EQ(.6f, queue.View(source).Gain(23));
    queue.EndQuantum();
    EXPECT_FALSE(a.RecoveryComplete());
    queue.BeginQuantum(26, 8);
    EXPECT_FLOAT_EQ(.76f, queue.View(source).Gain(27));
    EXPECT_FLOAT_EQ(.8f, queue.View(source).Gain(28));
    queue.EndQuantum();
    EXPECT_TRUE(a.RecoveryComplete());
    EXPECT_EQ(never, a.Receipt().targetStarted);
    EXPECT_EQ(never, a.Receipt().synced);
}

TEST(MusicAudio, FreezeHoldsFutureClaimsAndExactGainPositionUntilResume) {
    MusicTransport transport;
    MusicGainSegment fade{0, 16, 0, 1};
    MusicAudioBinding bindings[]{{source, MusicVoiceRole::Source, 0, 16, {&fade, 1}},
                                 {target, MusicVoiceRole::Target, 6}};
    MusicAudioOperation op;
    MusicAudioQueue queue;
    ASSERT_EQ(VN_OK, op.Prepare({Key(1), 1, 6, 8, 24, bindings, &transport}));
    ASSERT_EQ(VN_OK, queue.Publish(op));
    ASSERT_EQ(VN_OK, transport.FreezeAt(4));
    ASSERT_EQ(VN_IN_USE, transport.FreezeAt(3));
    queue.BeginQuantum(0, 8);
    Frame a = 0, b = 8;
    bool terminal{};
    queue.View(source).Window(a, b, terminal);
    EXPECT_EQ(0u, a);
    EXPECT_EQ(4u, b);
    EXPECT_FALSE(terminal);
    EXPECT_FLOAT_EQ(0.1875f, queue.View(source).Gain(3));
    queue.EndQuantum();
    EXPECT_TRUE(transport.Frozen());
    EXPECT_EQ(4u, transport.ToLogicalFrame(1000));
    EXPECT_EQ(never, transport.ToMixFrame(6));
    queue.BeginQuantum(8, 64);
    a = 8;
    b = 72;
    queue.View(source).Window(a, b, terminal);
    EXPECT_EQ(a, b);
    EXPECT_FALSE(terminal);
    queue.EndQuantum();
    EXPECT_FALSE(op.Receipt().locked);
    ASSERT_EQ(VN_OK, transport.ResumeAt(74));
    queue.BeginQuantum(72, 16);
    a = 72;
    b = 88;
    queue.View(source).Window(a, b, terminal);
    EXPECT_EQ(74u, a);
    EXPECT_EQ(86u, b);
    EXPECT_TRUE(terminal);
    EXPECT_FLOAT_EQ(0.25f, queue.View(source).Gain(74));
    EXPECT_EQ(76u, transport.ToMixFrame(6));
    EXPECT_EQ(6u, transport.ToLogicalFrame(76));
    queue.EndQuantum();
    EXPECT_EQ(76u, op.Receipt().targetStarted);
    EXPECT_EQ(78u, op.Receipt().synced);
}

TEST(MusicAudio, ConcurrentClockReadsNeverMixTheFrozenFrameWithTheResumedOffset) {
    MusicTransport transport;
    MusicAudioOperation op;
    MusicAudioQueue queue;
    ASSERT_EQ(VN_OK, op.Prepare({Key(1), never, never, never, never, {}, &transport}));
    ASSERT_EQ(VN_OK, queue.Publish(op));

    // Every pause is longer than the entire running time. Reading the new
    // offset with the old freeze point would underflow, or hide frame zero.
    constexpr Frame start = 4096, pause = Frame{1} << 26, future = Frame{1} << 50;
    std::latch ready{1};
    std::atomic<bool> done{};
    bool torn = false;
    std::thread reader([&] {
        ready.count_down();
        do {
            if (transport.ToLogicalFrame(future) < start || transport.ToMixFrame(0) == never) {
                torn = true;
                break;
            }
        } while (!done.load());
    });
    ready.wait();
    VnResult result = VN_OK;
    for (Frame i = 0; i < 16384; ++i) {
        const auto first = start + i * (pause + 64);
        result = transport.FreezeAt(first);
        if (result != VN_OK) break;
        queue.BeginQuantum(first, 64);
        queue.EndQuantum();
        result = transport.ResumeAt(first + pause);
        if (result != VN_OK) break;
        queue.BeginQuantum(first + pause, 64);
        queue.EndQuantum();
    }
    done.store(true);
    reader.join();
    EXPECT_EQ(VN_OK, result);
    EXPECT_FALSE(torn);
    EXPECT_EQ(16384 * pause, transport.ToMixFrame(0));
}

TEST(MusicAudio, MultiRootTransportCannotApplyOnlyAValidatedPrefixOrMissItsDueQuantum) {
    MusicTransport a, b;
    MusicAudioOperation left, right;
    MusicAudioQueue queue;
    ASSERT_EQ(VN_OK, left.Prepare({Key(1), never, 10, never, never, {}, &a}));
    ASSERT_EQ(VN_OK, right.Prepare({Key(2), never, 10, never, never, {}, &b}));
    MusicAudioOperation* operations[]{&left, &right};
    MusicTransport* clocks[]{&a, &b};
    ASSERT_EQ(VN_OK, queue.Publish(operations));

    ASSERT_EQ(VN_OK, b.FreezeAt(4));
    EXPECT_EQ(VN_IN_USE, queue.ScheduleTransport(clocks, true, 5));
    queue.BeginQuantum(0, 8);
    EXPECT_FALSE(a.Frozen());
    EXPECT_EQ(never, a.LastChangeFrame());
    EXPECT_TRUE(b.Frozen());
    EXPECT_EQ(4u, b.LastChangeFrame());
    EXPECT_EQ(VN_BACKPRESSURE, queue.ScheduleTransport({clocks + 1, 1}, false, 6));
    queue.EndQuantum();
    EXPECT_EQ(VN_OK, queue.ScheduleTransport({clocks + 1, 1}, false, 8));
    queue.BeginQuantum(8, 8);
    queue.EndQuantum();
    EXPECT_EQ(10u, left.Receipt().targetStarted);
    EXPECT_EQ(14u, right.Receipt().targetStarted);
    EXPECT_EQ(8u, b.LastChangeFrame());
}

TEST(MusicAudio, TransportBatchSurvivesIndependentTreeReplacementAndCutsAtExactFrames) {
    MusicTransport a, b, missing;
    MusicAudioOperation left, right, old, next;
    MusicAudioQueue queue;
    MusicAudioBinding l{source, MusicVoiceRole::Target, 6};
    MusicAudioBinding r{target, MusicVoiceRole::Target, 6};
    ASSERT_EQ(VN_OK, left.Prepare({Key(1), never, 6, 9, never, {&l, 1}, &a}));
    ASSERT_EQ(VN_OK, right.Prepare({Key(2), never, 6, 9, never, {&r, 1}, &b}));
    ASSERT_EQ(VN_OK, old.Prepare({Key(3), never, 0, never, never}));
    ASSERT_EQ(VN_OK, next.Prepare({Key(4), never, 7, never, never}));
    MusicAudioOperation* operations[]{&left, &old, &right};
    ASSERT_EQ(VN_OK, queue.Publish(operations));
    MusicTransport* duplicates[]{&a, &a};
    MusicTransport* unregistered[]{&a, &missing};
    MusicTransport* clocks[]{&b, &a};
    EXPECT_EQ(VN_INVALID_ARG, queue.ScheduleTransport(duplicates, true, 4));
    EXPECT_EQ(VN_STALE_HANDLE, queue.ScheduleTransport(unregistered, true, 4));
    ASSERT_EQ(VN_OK, queue.ScheduleTransport(clocks, true, 4));
    EXPECT_EQ(VN_IN_USE, a.FreezeAt(6));
    MusicAudioOperation* add[]{&next};
    const MusicAudioStop stops[]{{&old, Key(3), 7}};
    MusicAudioPublication ticket;
    ASSERT_EQ(VN_OK, queue.PreparePublish(add, ticket, stops));
    queue.Commit(std::move(ticket));

    queue.BeginQuantum(0, 8);
    queue.EndQuantum();
    EXPECT_EQ(7u, old.Receipt().stopped);
    EXPECT_EQ(7u, next.Receipt().targetStarted);
    EXPECT_EQ(never, left.Receipt().targetStarted);
    EXPECT_EQ(never, right.Receipt().targetStarted);
    for (const auto* t : clocks) EXPECT_EQ(4u, t->LastChangeFrame());
    MusicAudioOperation* remove[]{&old};
    ASSERT_EQ(VN_OK, queue.PreparePublish({}, ticket, {}, remove));
    EXPECT_EQ(VN_IN_USE, queue.ScheduleTransport(clocks, false, 14));
    queue.Cancel(ticket);
    ASSERT_EQ(VN_OK, queue.ScheduleTransport(clocks, false, 14));
    allocation_probe::count = 0;
    allocation_probe::enabled = true;
    queue.BeginQuantum(8, 16);
    queue.EndQuantum();
    allocation_probe::enabled = false;
    EXPECT_EQ(0u, allocation_probe::count);
    for (const auto* t : clocks) {
        EXPECT_EQ(14u, t->LastChangeFrame());
        EXPECT_EQ(14u, t->ToLogicalFrame(24));
    }
    for (auto* op : {&left, &right}) {
        EXPECT_EQ(16u, op->Receipt().targetStarted);
        EXPECT_EQ(19u, op->Receipt().synced);
    }
}

TEST(MusicAudio, ConcurrentTransportPublicationCannotSplitOneFiringAcrossBlocks) {
    std::array<MusicTransport, 16> roots;
    std::array<MusicAudioOperation, 16> operations;
    std::array<MusicTransport*, 16> clocks;
    std::array<MusicAudioOperation*, 16> batch;
    MusicAudioQueue queue;
    for (std::size_t i = 0; i < roots.size(); ++i) {
        clocks[i] = &roots[i];
        batch[i] = &operations[i];
        ASSERT_EQ(VN_OK, operations[i].Prepare({Key(i + 1), never, never, never, never, {}, clocks[i]}));
    }
    ASSERT_EQ(VN_OK, queue.Publish(batch));
    constexpr Frame count = 1536;
    std::barrier phase{2};
    std::thread mixer([&] {
        for (Frame i = 0; i < count; ++i) {
            phase.arrive_and_wait();
            queue.BeginQuantum(64 * i, 64);
            queue.EndQuantum();
            phase.arrive_and_wait();
        }
    });
    bool paused = false;
    Frame applied = never, inconsistent = never;
    for (Frame i = 0; i < count; ++i) {
        const Frame when = 64 * i + 21;
        const auto submit = [&] { return queue.ScheduleTransport(clocks, !paused, when); };
        // Commit before, race with, then miss a quantum. A rejected command
        // must neither move a prefix nor reappear in a subsequent callback.
        VnResult result = VN_OK;
        if (i % 3 == 0) result = submit();
        phase.arrive_and_wait();
        if (i % 3 == 1) result = submit();
        phase.arrive_and_wait();
        if (i % 3 == 2) result = submit();
        if (result == VN_OK) {
            if (i % 3 == 2) inconsistent = i;
            paused = !paused;
            applied = when;
        } else if (result != VN_BACKPRESSURE || i % 3 == 0) inconsistent = i;
        for (const auto& t : roots) {
            if (t.Frozen() != paused || t.LastChangeFrame() != applied ||
                t.ToLogicalFrame(when + 43) != roots.front().ToLogicalFrame(when + 43))
                inconsistent = i;
        }
    }
    mixer.join();
    EXPECT_EQ(never, inconsistent);
}

TEST(MusicAudio, MultiSegmentCurveAndLeafReceiptUseNoMixerAllocations) {
    std::array<MusicGainPoint, 17> points{};
    for (std::size_t i = 0; i < points.size(); ++i) {
        const auto t = static_cast<double>(i) / 16.0;
        points[i] = {t, t, t, t, t, t};
    }
    MusicGainSegment segments[]{{0, 4, 0, 1, 0.0, 0.5, points},
                                 {4, 20, 0, 1, 0.5, 1.0, points},
                                 {0, 20, 0.5f, 0.5f, 0, 1, {}, false, 1}};
    MusicLeafReceipt receipt;
    MusicAudioBinding binding{target, MusicVoiceRole::Target, 0, 64, segments, &receipt};
    MusicAudioOperation op;
    MusicAudioQueue queue;
    ASSERT_EQ(VN_OK, op.Prepare({Key(1), never, 0, 4, never, {&binding, 1}}));
    ASSERT_EQ(VN_OK, queue.Publish(op));
    allocation_probe::count = 0;
    allocation_probe::enabled = true;
    queue.BeginQuantum(0, 64);
    const auto v = queue.View(target);
    const float a = v.Gain(2), b = v.Gain(4), c = v.Gain(15), d = v.Gain(20);
    v.Observe(0, 2, false);
    const auto beforeJoin = receipt.firstRendered.load();
    v.Observe(21, never, true);
    queue.EndQuantum();
    allocation_probe::enabled = false;
    EXPECT_EQ(0u, allocation_probe::count);
    EXPECT_FLOAT_EQ(0.125f, a);
    EXPECT_FLOAT_EQ(0.25f, b);
    EXPECT_NEAR(0.421875f, c, 1e-6f);
    EXPECT_FLOAT_EQ(0.5f, d);
    EXPECT_EQ(never, beforeJoin);
    EXPECT_EQ(0u, receipt.firstRendered.load());
    EXPECT_EQ(2u, receipt.firstNonzero.load());
    EXPECT_EQ(21u, op.Receipt().faultFrame);
    EXPECT_EQ(VN_DEVICE_ERROR, op.Receipt().Result());
}

TEST(MusicAudio, FailedPublicationDoesNotReplaceOrPinOtherBindings) {
    MusicAudioOperation a, b;
    MusicAudioQueue queue;
    ASSERT_EQ(VN_OK, a.Prepare({Key(1), 0, 4, 6}));
    ASSERT_EQ(VN_OK, b.Prepare({Key(2), 1, 5, 7}));
    ASSERT_EQ(VN_OK, queue.Publish(a));
    detail::ArmLogicAllocFaultForTests(1, detail::LogicAllocSite::EngineStorage);
    const auto result = queue.Publish(b);
    detail::DisarmLogicAllocFaultForTests();
    EXPECT_EQ(VN_OUT_OF_MEMORY, result);
    EXPECT_TRUE(b.Reusable());
    queue.BeginQuantum(0, 8);
    queue.EndQuantum();
    EXPECT_EQ(4u, a.Receipt().targetStarted);
    EXPECT_EQ(never, b.Receipt().targetStarted);
}

TEST(MusicAudio, PreparedBatchAtomicallyReplacesRegionAndStopsOldTree) {
    MusicAudioOperation old, next, region, newRegion;
    MusicAudioQueue queue;
    MusicAudioBinding a{source, MusicVoiceRole::Target};
    MusicAudioBinding b{target, MusicVoiceRole::Target, 12};
    MusicGainSegment gain{1, 30, 0.5f, 0.5f};
    MusicAudioBinding c{source, MusicVoiceRole::Gain, 1, 32, {&gain, 1}};
    MusicAudioBinding d{target, MusicVoiceRole::Gain, 1, 32, {&gain, 1}};
    ASSERT_EQ(VN_OK, old.Prepare({Key(1), never, 0, 14, never, {&a, 1}}));
    ASSERT_EQ(VN_OK, next.Prepare({Key(2), never, 12, 14, never, {&b, 1}}));
    ASSERT_EQ(VN_OK, region.Prepare({Key(3), never, never, never, never, {&c, 1}}));
    ASSERT_EQ(VN_OK, newRegion.Prepare({Key(4), never, never, never, never, {&d, 1}}));
    MusicAudioOperation* initial[]{&old, &region};
    ASSERT_EQ(VN_OK, queue.Publish(initial));
    MusicAudioOperation* add[]{&next, &newRegion};
    MusicAudioOperation* remove[]{&region};
    const MusicAudioStop stop[]{ {&old, Key(1), 12} };
    {
        MusicAudioPublication dropped;
        ASSERT_EQ(VN_OK, queue.PreparePublish(add, dropped, stop, remove));
        EXPECT_TRUE(queue.IsCurrent(dropped));
        EXPECT_EQ(VN_IN_USE, queue.Retire(old));
        EXPECT_FALSE(next.Reusable());
    }
    EXPECT_TRUE(next.Reusable());
    queue.BeginQuantum(0, 8);
    MusicAudioPublication batch;
    ASSERT_EQ(VN_OK, queue.PreparePublish(add, batch, stop, remove));
    allocation_probe::count = 0;
    allocation_probe::enabled = true;
    queue.Commit(std::move(batch));
    allocation_probe::enabled = false;
    EXPECT_EQ(0u, allocation_probe::count);
    EXPECT_FALSE(queue.IsCurrent(batch));
    EXPECT_FALSE(queue.View(target).Valid());
    EXPECT_FLOAT_EQ(0.5f, queue.View(source).Gain(5));
    EXPECT_FALSE(region.Reusable());
    queue.EndQuantum();
    queue.Collect();
    EXPECT_TRUE(region.Reusable());
    queue.BeginQuantum(8, 8);
    Frame first = 8, end = 16;
    bool terminal{};
    queue.View(source).Window(first, end, terminal);
    EXPECT_EQ(12u, end);
    EXPECT_TRUE(terminal);
    EXPECT_FLOAT_EQ(0.5f, queue.View(target).Gain(12));
    queue.EndQuantum();
    EXPECT_EQ(12u, old.Receipt().stopped);
    EXPECT_EQ(never, old.Receipt().synced);
    EXPECT_EQ(12u, next.Receipt().targetStarted);
    EXPECT_EQ(14u, next.Receipt().synced);
}

TEST(MusicAudio, CrossingBezierHandlesInSameSegmentAreValid) {
    MusicGainPoint points[]{{0, 0, 0, 0, 0.9, 0.1}, {1, 1, 0.1, 0.9, 1, 1}};
    MusicGainSegment gain{0, 10, 0, 1, 0, 1, points};
    MusicAudioBinding a{source, MusicVoiceRole::Gain, 0, never, {&gain, 1}};
    MusicAudioOperation op;
    MusicAudioQueue queue;
    ASSERT_EQ(VN_OK, op.Prepare({Key(1), never, never, never, never, {&a, 1}}));
    ASSERT_EQ(VN_OK, queue.Publish(op));
    queue.BeginQuantum(0, 16);
    EXPECT_NEAR(0.5f, queue.View(source).Gain(5), 1e-6f);
    queue.EndQuantum();
    ASSERT_EQ(VN_OK, queue.Retire(op));
    points[0].outX = 1.1;
    EXPECT_EQ(VN_INVALID_ARG, op.Prepare({Key(2), never, never, never, never, {&a, 1}}));
}

TEST(MusicAudio, DeferredQuantumPinsOnlyTheSnapshotInUseDuringRapidPublication) {
    MusicAudioOperation initial, replacement;
    MusicAudioQueue queue;
    ASSERT_EQ(VN_OK, initial.Prepare({Key(1), 0, 1, 2}));
    ASSERT_EQ(VN_OK, queue.Publish(initial));
    queue.BeginQuantum(0, 64);
    ASSERT_EQ(VN_OK, queue.Retire(initial));
    for (unsigned i = 0; i < 2048; ++i) {
        ASSERT_EQ(VN_OK, replacement.Prepare({Key(i + 2), 70, 71, 72}));
        ASSERT_EQ(VN_OK, queue.Publish(replacement));
        ASSERT_EQ(VN_OK, queue.Retire(replacement));
        ASSERT_TRUE(replacement.Reusable()) << i;
        ASSERT_FALSE(initial.Reusable());
    }
    queue.EndQuantum();
    queue.Collect();
    EXPECT_TRUE(initial.Reusable());
    EXPECT_EQ(1u, initial.Receipt().targetStarted);
    EXPECT_EQ(never, replacement.Receipt().targetStarted);
}

TEST(MusicAudio, CancellationOnTheSeamCanRestoreAndReleaseAnInfiniteSource) {
    const MusicGainSegment out{0, 32, 1, 0, 0, 1, {}, true};
    const MusicAudioBinding bindings[]{
        {source, MusicVoiceRole::Source, 0, 32, {&out, 1}}, {target, MusicVoiceRole::Target, 32}};
    MusicAudioOperation op;
    MusicAudioQueue queue;
    ASSERT_EQ(VN_OK, op.Prepare({Key(1), 0, 32, 32, never, bindings}));
    ASSERT_EQ(VN_OK, queue.Publish(op));
    queue.BeginQuantum(0, 32);
    Frame begin = 0, end = 32;
    bool terminal = false;
    queue.View(source).Window(begin, end, terminal);
    EXPECT_FALSE(terminal);
    queue.EndQuantum();
    ASSERT_EQ(VN_OK, op.Cancel(Key(1), 32));
    queue.BeginQuantum(32, 16);
    begin = 32;
    end = 48;
    queue.View(source).Window(begin, end, terminal);
    EXPECT_FALSE(terminal);
    EXPECT_FLOAT_EQ(0.0f, queue.View(source).Gain(32));
    EXPECT_FLOAT_EQ(0.25f, queue.View(source).Gain(40));
    queue.EndQuantum();
    EXPECT_FALSE(op.RecoveryComplete());
    queue.BeginQuantum(48, 16);
    EXPECT_FALSE(op.RecoveryComplete());
    EXPECT_FLOAT_EQ(0.96875f, queue.View(source).Gain(63));
    queue.EndQuantum();
    EXPECT_TRUE(op.RecoveryComplete());
    ASSERT_EQ(VN_OK, queue.Retire(op));
    EXPECT_TRUE(op.Reusable());
}

TEST(MusicAudio, RejectedStartPublishesItsFaultBeforeInvalidation) {
    MusicAudioOperation op;
    MusicAudioQueue queue;
    std::barrier rendezvous(2);
    constexpr unsigned rounds = 2048;
    std::thread render([&] {
        for (unsigned i = 0; i < rounds; ++i) {
            rendezvous.arrive_and_wait();
            queue.BeginQuantum(i * 16, 16, [](void*, VnVoiceHandle, Frame) noexcept {
                return MusicAudioFault::Deadline;
            });
            queue.EndQuantum();
            rendezvous.arrive_and_wait();
        }
    });
    unsigned missing = 0;
    for (unsigned i = 0; i < rounds; ++i) {
        const Frame at = i * 16 + 5;
        const MusicAudioBinding b{target, MusicVoiceRole::Target, at};
        EXPECT_EQ(VN_OK, op.Prepare({Key(i + 1), never, at, at, never, {&b, 1}}));
        EXPECT_EQ(VN_OK, queue.Publish(op));
        EXPECT_EQ(VN_OK, op.Receipt().Result());
        rendezvous.arrive_and_wait();
        for (unsigned j = 0; j < 32; ++j) {
            const auto r = op.Receipt();
            if (r.invalidated != never && (r.faultFrame != at || r.Result() != VN_BACKPRESSURE)) ++missing;
        }
        rendezvous.arrive_and_wait();
        EXPECT_EQ(VN_BACKPRESSURE, op.Receipt().Result());
        EXPECT_EQ(VN_OK, queue.Retire(op));
    }
    render.join();
    EXPECT_EQ(0u, missing);
}

TEST(MusicAudio, CancellationOrStopWinsWhileReadinessIsStillBeingChecked) {
    struct Race {
        std::latch entered{1};
        std::latch release{1};
    };
    enum class Command { Cancel, Stop, Disarm };
    for (const auto command : {Command::Cancel, Command::Stop, Command::Disarm}) {
        SCOPED_TRACE(static_cast<int>(command));
        const MusicAudioBinding b{target, MusicVoiceRole::Target, 17};
        MusicAudioOperation op;
        MusicAudioQueue queue;
        ASSERT_EQ(VN_OK, op.Prepare({Key(1), 4, 17, 19, never, {&b, 1}}));
        ASSERT_EQ(VN_OK, queue.Publish(op));
        Race race;
        std::thread render([&] {
            queue.BeginQuantum(0, 64, [](void* ctx, VnVoiceHandle, Frame) noexcept {
                auto& signals = *static_cast<Race*>(ctx);
                signals.entered.count_down();
                signals.release.wait();
                return MusicAudioFault::Deadline;
            }, &race);
            queue.EndQuantum();
        });
        race.entered.wait();
        const auto status = command == Command::Stop ? op.Stop(Key(1), 17) :
            command == Command::Cancel ? op.Cancel(Key(1), 17) : op.DisarmTarget(Key(1));
        race.release.count_down();
        render.join();
        ASSERT_EQ(VN_OK, status);
        const auto receipt = op.Receipt();
        EXPECT_FALSE(receipt.locked);
        EXPECT_EQ(VN_OK, receipt.Result());
        EXPECT_EQ(never, receipt.targetStarted);
        EXPECT_EQ(never, receipt.synced);
        EXPECT_EQ(17u, command == Command::Stop ? receipt.stopped : receipt.invalidated);
        EXPECT_TRUE(op.RecoveryComplete());
    }
}

TEST(MusicAudio, ReplacementGainDoesNotLeakIntoThePreviousSourceSegment) {
    const MusicGainSegment exit{0, 8, 1, 0, 0, 1, {}, true};
    const MusicGainSegment join{4, 8, 1, 0, 0.5, 1, {}, true};
    const MusicAudioBinding before{source, MusicVoiceRole::Source, 0, 8, {&exit, 1}};
    const MusicAudioBinding after{source, MusicVoiceRole::Source, 0, 8, {&join, 1}};
    MusicAudioOperation a, b;
    MusicAudioQueue queue;
    ASSERT_EQ(VN_OK, a.Prepare({Key(1), 0, 8, 8, never, {&before, 1}}));
    ASSERT_EQ(VN_OK, b.Prepare({Key(2), 4, 8, 8, never, {&after, 1}}));
    MusicAudioOperation* operations[]{&a, &b};
    ASSERT_EQ(VN_OK, queue.Publish(operations));
    ASSERT_EQ(VN_OK, a.CancelAndReplace(Key(1), 4));
    queue.BeginQuantum(0, 8);
    for (unsigned i = 0; i < 8; ++i) EXPECT_FLOAT_EQ(1.0f - i / 8.0f, queue.View(source).Gain(i));
    queue.EndQuantum();
    EXPECT_TRUE(a.RecoveryComplete());
}

} // namespace
} // namespace harken::music
