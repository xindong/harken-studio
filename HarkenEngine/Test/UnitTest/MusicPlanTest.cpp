#include "harken/core/MusicTime.h"
#include "../../Source/Core/core/src/MusicSelection.h"

#include <gtest/gtest.h>
#include <cmath>

namespace {
using namespace harken::music;

TEST(MusicTime, KeepsSignedPickupAndFractionsAcrossRepeatedBars) {
    Clock clock{500003, 4, 4};
    Instant beat, pickup, sum;
    ASSERT_TRUE(ToInstant(960, 44100, &clock, beat));
    ASSERT_TRUE(ToInstant(-960, 44100, &clock, pickup));
    ASSERT_EQ(22050, beat.frame);
    EXPECT_EQ(-22051, pickup.frame);
    ASSERT_TRUE(Add(beat, pickup, sum));
    EXPECT_EQ(Instant{}, sum);
    ASSERT_TRUE(Scale(beat, 100000, sum));
    EXPECT_EQ(2205013230LL, sum.frame);
    EXPECT_EQ(0u, sum.fraction);
    Instant frame;
    ASSERT_TRUE(ToInstant(-1, 48000, nullptr, frame));
    EXPECT_EQ(-1, frame.frame);
    EXPECT_EQ(Instant::denominator - 48000 * 24, frame.fraction);
    EXPECT_FALSE(Add({INT64_MAX}, {1}, frame));
    EXPECT_FALSE(Subtract({INT64_MIN}, {1}, frame));
    EXPECT_FALSE(Scale(beat, UINT64_MAX, frame));
    clock.microsPerQuarter = 0;
    EXPECT_FALSE(ToInstant(1, 48000, &clock, frame));
}

TEST(MusicTime, NextBeatIsStrictWithEntryAndOffGridExit) {
    Clock clock{500000, 6, 8};
    Instant next;
    ASSERT_TRUE(NextGrid(clock, 3100, {123}, 48000, 122, true, next));
    EXPECT_EQ(123, next.frame);
    ASSERT_TRUE(NextGrid(clock, 3100, {123}, 48000, 123, false, next));
    EXPECT_EQ(12123, next.frame);
    ASSERT_TRUE(NextGrid(clock, 3100, {123}, 48000, 123, true, next));
    EXPECT_EQ(72123, next.frame);
    ASSERT_TRUE(NextGrid(clock, 3100, {123}, 48000, 72123, true, next));
    EXPECT_EQ(77623, next.frame);
    EXPECT_FALSE(NextGrid(clock, 3100, {123}, 48000, 77623, false, next));
    clock.numerator = 3;
    clock.denominator = 4;
    ASSERT_TRUE(NextGrid(clock, 3840, {-100}, 96000, 0, true, next));
    EXPECT_EQ(143900, next.frame);
}

TEST(MusicTime, SeekUsesConsumedPhaseAndPreservesTheLastLoop) {
    SoundFacts facts;
    auto& s = facts.source;
    s.pcmFrameCount = s.loopEndFrame = 44100;
    s.sourceRate = 44100;
    s.mixRate = 48000;
    s.resolvedSourceRatio = 0.5;
    s.loopCount = 3;
    s.residentExactMedia = s.pitchFixed = true;
    facts.decodePrerollFrames = 64;
    U64 duration{};
    ASSERT_EQ(VN_OK, Duration(facts, duration));
    EXPECT_EQ(264600u, duration);
    Need n;
    ASSERT_EQ(VN_OK, MapSource(facts, 176601u, n));
    EXPECT_EQ(100u, n.source.sourceStartFrame);
    EXPECT_EQ(1u, n.source.loopCount);
    EXPECT_EQ(U64{1} << 63, n.source.sourcePhase.high);
    EXPECT_EQ(36u, n.prerollStartFrame);
    EXPECT_NE(VN_OK, MapSource(facts, duration, n));
    s.loopCount = 0;
    ASSERT_EQ(VN_OK, Duration(facts, duration));
    EXPECT_EQ(forever, duration);
    ASSERT_EQ(VN_OK, MapSource(facts, 8820000001ULL, n));
    EXPECT_EQ(0u, n.source.sourceStartFrame);
    EXPECT_EQ(0u, n.source.loopCount);
    EXPECT_EQ(U64{1} << 63, n.source.sourcePhase.high);
}

TEST(MusicTime, ElasticGainPreservesSyncAndPostSyncPhase) {
    GainWindow gain{};
    gain.kind = GainKind::FadeIn;
    gain.first = 75;
    gain.last = gain.originalLast = 150;
    gain.originalFirst = 50;
    gain.sync = 100;
    gain.from = 0;
    gain.to = 1;
    EXPECT_FLOAT_EQ(0.0f, EvaluateGain(gain, 75));
    EXPECT_FLOAT_EQ(0.3f, EvaluateGain(gain, 90));
    EXPECT_FLOAT_EQ(0.5f, EvaluateGain(gain, 100));
    EXPECT_FLOAT_EQ(0.8f, EvaluateGain(gain, 130));
    EXPECT_FLOAT_EQ(1.0f, EvaluateGain(gain, 150));
}
TreePlan DrawPlan(U64 root, U64 base, U32 row) {
    TreePlan p;
    p.origin.identity.root = root;
    Attempt attempt{{root, 1, 1}, 1, 1, 7, 9};
    SelectionState proposed;
    proposed.key = {{1, 2}, {2, 3}, 4, 5, 6};
    proposed.draws = proposed.version = base;
    detail::Record({}, row, proposed);
    p.selections.push_back({attempt, 2, 100, root, base, 0, row, proposed});
    auto& i = p.instances.emplace_back();
    i.id = 2;
    i.attempt = attempt;
    p.events.push_back({EventKind::Start, attempt, 2, 0, 100});
    return p;
}

TEST(MusicSelection, CommitsOnlyExactStartedInstanceInSharedOrder) {
    SelectionHistory h;
    auto a = DrawPlan(7, 0, 22), b = DrawPlan(9, 1, 31);
    ASSERT_EQ(VN_OK, ReserveSelections(a, h));
    ASSERT_EQ(VN_OK, ReserveSelections(a, h));
    ASSERT_EQ(VN_OK, ReserveSelections(b, h));
    ASSERT_EQ(2u, h.pending.size());
    EXPECT_TRUE(h.committed.empty());
    EXPECT_EQ(VN_STALE_HANDLE, ApplyReceipt(b, {b.events[0], 100}, h));
    auto stale = a.events[0];
    stale.attempt.transport++;
    EXPECT_EQ(VN_STALE_HANDLE, ApplyReceipt(a, {stale, 100}, h));
    ASSERT_EQ(VN_OK, ApplyReceipt(a, {a.events[0], 100}, h));
    ASSERT_EQ(VN_OK, ApplyReceipt(a, {a.events[0], 100}, h));
    ASSERT_EQ(1u, h.committed.size());
    EXPECT_EQ(22u, h.committed[0].lastRow);
    ASSERT_EQ(VN_OK, ApplyReceipt(b, {b.events[0], 100}, h));
    EXPECT_EQ(31u, h.committed[0].lastRow);
    EXPECT_EQ(2u, h.committed[0].draws);
    ResetSelection(h.committed[0].key, h);
    EXPECT_EQ(0u, h.committed[0].draws);
    EXPECT_EQ(absent, h.committed[0].lastRow);
}

TEST(MusicSelection, WithdrawalInvalidatesDependentForecastOnly) {
    SelectionHistory h;
    auto a = DrawPlan(7, 0, 22), b = DrawPlan(9, 1, 31), c = DrawPlan(8, 0, 41);
    c.selections[0].proposed.key.scope++;
    ASSERT_EQ(VN_OK, ReserveSelections(a, h));
    ASSERT_EQ(VN_OK, ReserveSelections(c, h));
    ASSERT_EQ(VN_OK, ReserveSelections(b, h));
    AbandonSelections(a.events[0].attempt, h);
    EXPECT_EQ(VN_STALE_HANDLE, ApplyReceipt(b, {b.events[0], 100}, h));
    EXPECT_EQ(VN_STALE_HANDLE, ReserveSelections(b, h));
    ASSERT_EQ(1u, h.pending.size());
    ASSERT_EQ(VN_OK, ApplyReceipt(c, {c.events[0], 100}, h));
    EXPECT_TRUE(h.pending.empty());
    ASSERT_EQ(1u, h.committed.size());
    EXPECT_EQ(41u, h.committed[0].lastRow);
}

} // namespace
