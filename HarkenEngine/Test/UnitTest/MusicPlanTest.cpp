#include "harken/core/MusicTime.h"
#include "harken/core/ClockKernel.h"
#include "../../Source/Core/core/src/MusicSelection.h"
#include "harken/core/detail/MusicSelectionRecovery.h"
#include <algorithm>

#include <gtest/gtest.h>
#include <cmath>
#include <set>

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

TEST(MusicTime, ForwardClockRetainsSubframeTicksAndChecksTheFinalProduct) {
    Clock clock{10'000, 4, 4};
    Instant tick, pickup, beat, sum;
    ASSERT_TRUE(ToInstant(1, 48000, &clock, tick));
    EXPECT_EQ((Instant{0, Instant::denominator / 2}), tick);
    ASSERT_TRUE(ToInstant(-1, 48000, &clock, pickup));
    EXPECT_EQ((Instant{-1, Instant::denominator / 2}), pickup);
    ASSERT_TRUE(Add(tick, pickup, sum));
    EXPECT_EQ(Instant{}, sum);
    ASSERT_TRUE(NextGrid(clock, 3840, {}, 48000, 480, false, beat));
    EXPECT_EQ((Instant{960}), beat);
    ASSERT_TRUE(ToInstant(960, 44100, &clock, beat));
    EXPECT_EQ((Instant{441}), beat);

    // micros * rate alone overflows 64 bits. A quarter still fits exactly.
    clock.microsPerQuarter = INT64_MAX;
    ASSERT_TRUE(ToInstant(960, 48000, &clock, beat));
    EXPECT_EQ((Instant{442721857769029238, 17664000000}), beat);
    ASSERT_TRUE(ToInstant(-960, 48000, &clock, pickup));
    ASSERT_TRUE(Add(beat, pickup, sum));
    EXPECT_EQ(Instant{}, sum);
    EXPECT_FALSE(ToInstant(960 * 64, 48000, &clock, sum));
    EXPECT_FALSE(ToInstant(INT64_MIN, 48000, &clock, sum));
    EXPECT_FALSE(ToInstant(0, 0, &clock, sum));
}

TEST(MusicTime, ForwardGridMatchesTheReversibleClockOnItsDomain) {
    for (const U32 rate : {44100u, 48000u, 96000u, 192000u}) {
        for (const I64 tempo : {30000LL, 500003LL, 60'000'000'000LL}) {
            const harken::TempoSegment segment{{0}, tempo};
            harken::ClockKernel reversible;
            ASSERT_TRUE(reversible.Reset(rate, &segment, 1));
            const Clock clock{tempo, 4, 4};
            for (const I64 value : {-978654321LL, -961LL, -1LL, 0LL, 1LL, 961LL, 978654321LL}) {
                Instant musical, absolute;
                ASSERT_TRUE(ToInstant(value, rate, &clock, musical));
                ASSERT_TRUE(ToInstant(value, rate, nullptr, absolute));
                EXPECT_EQ(reversible.TickToFrame({value}).value, musical.frame);
                EXPECT_EQ(reversible.TimeToFrame({value}).value, absolute.frame);
            }
        }
    }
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
    p.origin.service.through = 101;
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

void Follow(TreePlan& next, const TreePlan& prior) {
    next.selections[0].expectedTrail = prior.selections[0].proposed.trail;
}

TEST(MusicSelection, CommitsOnlyExactStartedInstanceInSharedOrder) {
    SelectionHistory h;
    auto a = DrawPlan(7, 0, 22), b = DrawPlan(9, 1, 31);
    Follow(b, a);
    ASSERT_EQ(VN_OK, ReserveSelections(a, h));
    ASSERT_EQ(VN_OK, ReserveSelections(a, h));
    ASSERT_EQ(VN_OK, ReserveSelections(b, h));
    ASSERT_EQ(2u, h.pending.size());
    EXPECT_TRUE(h.committed.empty());
    EXPECT_EQ(VN_STALE_HANDLE, ApplyReceipt(b, {b.events[0], 100}, h));
    // An identical choice at the same frame still belongs to its original instance.
    auto sibling = a;
    ++sibling.instances.front().id;
    ++sibling.events.front().instance;
    ++sibling.selections.front().instance;
    EXPECT_EQ(VN_STALE_HANDLE, ApplyReceipt(sibling, {sibling.events.front(), 100}, h));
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

TEST(MusicSelection, SameInstanceCannotReuseAMismatchedReservation) {
    const auto check = [](const char* field, void (*change)(SelectionTicket&)) {
        SCOPED_TRACE(field);
        auto plan = DrawPlan(7, 0, 22);
        SelectionHistory history;
        ASSERT_EQ(VN_OK, ReserveSelections(plan, history));
        // Explicit and implicit mix frames are equivalent until one clock moves.
        history.pending.at(0).mixFrame = plan.selections.front().start;
        ASSERT_FALSE(SelectionNeedsRefresh(plan, history));
        ASSERT_EQ(VN_OK, ReserveSelections(plan, history));
        change(history.pending.at(0));
        EXPECT_TRUE(SelectionNeedsRefresh(plan, history));
        EXPECT_EQ(VN_STALE_HANDLE, ReserveSelections(plan, history));
        EXPECT_EQ(VN_STALE_HANDLE, ApplyReceipt(plan, {plan.events.front(), 100}, history));
        EXPECT_EQ(forever, plan.instances.front().actualStart);
        EXPECT_TRUE(history.committed.empty());
        EXPECT_EQ(1u, history.pending.size());
    };
    check("logical frame", [](auto& t) { ++t.start; });
    check("mix frame", [](auto& t) { ++t.mixFrame; });
    check("commit sequence", [](auto& t) { ++t.sequence; });
    check("execution ordinal", [](auto& t) { ++t.ordinal; });
    check("row", [](auto& t) { ++t.row; });
    check("expected version", [](auto& t) { ++t.expectedVersion; });
    check("revision", [](auto& t) { ++t.revision; });
    check("project", [](auto& t) { ++t.proposed.key.project.low; });
    check("world", [](auto& t) { ++t.proposed.key.world; });
    check("container", [](auto& t) { ++t.proposed.key.container.low; });
    check("fingerprint", [](auto& t) { ++t.proposed.key.fingerprint; });
    check("scope", [](auto& t) { t.proposed.key.memoryScope = harken::MemoryScopeV1::Global; });
    check("emitter", [](auto& t) { ++t.proposed.key.scope; });
}

TEST(MusicSelection, ReplacingOneClipKeepsTheOtherDrawOnTheSameOperation) {
    auto p = DrawPlan(7, 0, 22);
    auto sibling = p.selections.front();
    ++sibling.instance;
    ++sibling.proposed.key.scope;
    p.selections.push_back(sibling);
    p.instances.push_back(p.instances.front());
    p.instances.back().id = sibling.instance;
    SelectionHistory h;
    ASSERT_EQ(VN_OK, ReserveSelections(p, h));
    ASSERT_EQ(2u, h.pending.size());

    auto partial = h;
    auto leaf = p.events.front();
    leaf.leaf = 1;
    AbandonSelection(leaf, partial);
    EXPECT_EQ(2u, partial.pending.size());
    AbandonSelection(p.events.front(), partial);
    AbandonSelection(p.events.front(), partial);
    ASSERT_EQ(1u, partial.pending.size());
    EXPECT_EQ(sibling.instance, partial.pending.front().instance);
    EXPECT_EQ(1u, detail::RevisionFor(partial, p.selections.front().proposed.key));
    EXPECT_EQ(0u, detail::RevisionFor(partial, sibling.proposed.key));

    p.selections.erase(p.selections.begin());
    p.instances.erase(p.instances.begin());
    auto invalid = p;
    ++invalid.selections.front().row;
    EXPECT_EQ(VN_STALE_HANDLE, ReserveSelections(invalid, h));
    ASSERT_EQ(2u, h.pending.size());
    EXPECT_EQ(0u, detail::RevisionFor(h, h.pending.front().proposed.key));

    ASSERT_EQ(VN_OK, ReserveSelections(p, h));
    ASSERT_EQ(1u, h.pending.size());
    EXPECT_EQ(sibling.instance, h.pending.front().instance);
    EXPECT_EQ(0u, detail::RevisionFor(h, sibling.proposed.key));
    p.selections.clear();
    EXPECT_EQ(VN_OK, ReserveSelections(p, h));
    EXPECT_TRUE(h.pending.empty());
}

TEST(MusicSelection, WithdrawalInvalidatesDependentForecastOnly) {
    SelectionHistory h;
    auto a = DrawPlan(7, 0, 22), b = DrawPlan(9, 1, 31), c = DrawPlan(8, 0, 41);
    Follow(b, a);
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

using harken::PlayableRefV1;
using Kind = harken::PlayableKindV1;
constexpr U64 hz = 48000;
constexpr U64 At(double seconds) { return static_cast<U64>(seconds * hz + 0.5); }
constexpr I64 Ns(double seconds) { return static_cast<I64>(seconds * 1000000000); }
constexpr I64 Tick(double seconds) { return static_cast<I64>(seconds * 1920); }

struct Score {
    MusicProgramView view;
    std::vector<Node> nodes;
    std::vector<Child> children;
    std::vector<Track> tracks;
    std::vector<Bounds> bounds;
    std::vector<Clip> clips;
    std::vector<Container> containers;
    std::vector<SelectionRow> rows;
    std::vector<Segment> segments;
    std::vector<MatchCell> cells;
    std::vector<BlendCell> regions;
    std::vector<Axis> axes;
    std::vector<Rule> rules;
    std::vector<U64> lengths;
    std::vector<float> values;
    std::vector<Count> loops;
    SegmentContext isolated;
    Id standalone{};
    U64 revision = 1;
    mutable U64 soundReads = 0, nodeReads = 0;

    PlayableRefV1 Sound(double seconds) {
        lengths.push_back(At(seconds));
        loops.push_back({1, 0});
        return {Kind::Sound, 0, {2, lengths.size()}};
    }
    PlayableRefV1 NodeRef(Kind kind, U32 detail, std::initializer_list<PlayableRefV1> inputs) {
        auto& n = nodes.emplace_back();
        n.self = {kind, 0, {1, nodes.size()}};
        n.detail = detail;
        n.children = {static_cast<U32>(children.size()), static_cast<U32>(inputs.size())};
        U32 ordinal = 0;
        for (const auto& ref : inputs) children.push_back({ordinal++, ref});
        return n.self;
    }
    PlayableRefV1 Lane(PlayableRefV1 ref, double start, double length, double end, bool stem) {
        const U32 index = static_cast<U32>(clips.size());
        const auto units = stem ? Tick : Ns;
        clips.push_back({{4, index + 1u}, 0, 0, 0, 0, 0, units(start), units(length)});
        auto& track = tracks.emplace_back();
        track.clips = {index, 1};
        if (!stem) {
            track.ownBounds = static_cast<U32>(bounds.size());
            bounds.push_back({Ns(std::min(0.0, start)), Ns(end), Ns(end)});
        }
        return NodeRef(Kind::Track, static_cast<U32>(tracks.size() - 1), {ref});
    }
    PlayableRefV1 Section(double length, std::initializer_list<PlayableRefV1> voices,
                          double pickup = 0, double tail = 0) {
        const auto index = static_cast<U32>(segments.size());
        segments.push_back({{-Tick(pickup), Tick(length + tail), Tick(length)}});
        return NodeRef(Kind::Segment, index, voices);
    }
    PlayableRefV1 Part(double length, double pickup = 0, double tail = 0) {
        auto sound = Sound(length + pickup + tail);
        auto track = Lane(sound, -pickup, length + pickup + tail, 0, true);
        return Section(length, {track}, pickup, tail);
    }
    PlayableRefV1 Group(Mode mode, std::initializer_list<PlayableRefV1> inputs,
                        std::initializer_list<Rule> table = {}, Response response = Response::Live) {
        auto& c = containers.emplace_back();
        c.mode = mode;
        c.response = response;
        c.rules = {static_cast<U32>(rules.size()), static_cast<U32>(table.size())};
        rules.insert(rules.end(), table);
        c.rows = {static_cast<U32>(rows.size()), static_cast<U32>(inputs.size())};
        if (mode == Mode::Match || mode == Mode::Blend) {
            c.axes = {static_cast<U32>(axes.size()), 1};
            axes.push_back({0, 0, {7, values.size()}});
            values.push_back(0.0f);
        }
        for (U32 ordinal = 0; ordinal < inputs.size(); ++ordinal) {
            auto& row = rows.emplace_back();
            row.authoredOrder = row.stableRowOrdinal = row.childOrdinal = row.occurrenceOrdinal = ordinal;
            if (mode == Mode::Match) {
                row.conditions = {static_cast<U32>(cells.size()), 1};
                cells.push_back({harken::DiscreteCellKindV1::Exact, static_cast<std::int32_t>(ordinal)});
            } else if (mode == Mode::Blend) {
                row.conditions = {static_cast<U32>(regions.size()), 1};
                regions.push_back({harken::ContinuousCellKindV1::Interval,
                                   static_cast<float>(ordinal), static_cast<float>(ordinal + 1), 1, 0});
            }
        }
        return NodeRef(Kind::Container, static_cast<U32>(containers.size() - 1), inputs);
    }
    PlayableRefV1 SingleWithEmptyEnd(PlayableRefV1 first) {
        // Leave the next activation silent even when a wrapping sequence
        // would skip the terminal empty row and play the first row again.
        const auto ref = Group(Mode::Single, {first, Section(0, {})});
        containers.back().sequenceEnd = harken::SequenceEndPolicyV1::StopAtEnd;
        return ref;
    }
    ReadContext Read() {
        view = {nodes, children, segments, tracks, bounds, clips, containers, rows, axes, cells, regions, rules};
        ReadContext read{this, hz, 55, revision, revision};
        read.resolve = [](const void* ptr, const PlayableRefV1& ref, ResolvedNode& out) noexcept -> VnResult {
            const auto& score = *static_cast<const Score*>(ptr);
            ++score.nodeReads;
            const auto* node = FindNode(score.view, ref.stableId);
            if (!node) return VN_BAD_PACK;
            out.handle.programView = node;
            out.handle.kind = static_cast<harken::ProgramKindV1>(ref.kind);
            out.handle.stableId = ref.stableId;
            out.program = &score.view;
            out.selectionFingerprint = ComputeSelectionFingerprint(score.view, *node);
            if (ref.stableId == score.standalone) {
                out.segmentContext = &score.isolated;
                out.role = Role::Stem;
            }
            return VN_OK;
        };
        read.sound = [](const void* ptr, const PlayableRefV1& ref, RowsView<MusicPathStep> path,
                        SoundFacts& facts) noexcept -> VnResult {
            const auto& score = *static_cast<const Score*>(ptr);
            if (ref.kind != Kind::Sound || ref.stableId.low > score.lengths.size()) return VN_BAD_PACK;
            if (!path.empty() && path.back().childOrdinal == absent) return VN_INVALID_ARG;
            ++score.soundReads;
            auto& s = facts.source;
            s.pcmFrameCount = s.loopEndFrame = score.lengths[ref.stableId.low - 1];
            s.sourceRate = s.mixRate = hz;
            const auto count = score.loops[ref.stableId.low - 1];
            s.loopCount = count.infinite ? 0 : count.total;
            s.pitchFixed = true;
            return VN_OK;
        };
        read.variable = [](const void* ptr, Id variable, float& v) noexcept -> VnResult {
            const auto& score = *static_cast<const Score*>(ptr);
            if (variable.low >= score.values.size()) return VN_INVALID_ARG;
            v = score.values[variable.low];
            return VN_OK;
        };
        return read;
    }
    Locate Start(PlayableRefV1 ref, double through = 1) const {
        Locate request;
        request.root = ref;
        request.identity = {{9, 9}, 1, 55, 42, 7, 11};
        request.service = {0, At(through)};
        return request;
    }
};

TEST(MusicLocate, UnrelatedOutgoingFadeDoesNotExpandNestedRepeats) {
    Score s;
    const auto nested = s.Group(Mode::Queue, {s.Sound(.1)});
    s.rows.back().repeat.total = 1000;
    const auto root = s.Group(Mode::Queue, {nested, s.Sound(1)}, {
        {.from = {EndpointKind::Child, 1}, .fadeOut = {.enabled = 1, .offsetNs = -Ns(10), .durationNs = 100000000}},
        {.stableRuleOrdinal = 1}});
    auto request = s.Start(root, .15);
    request.service.leaves = 4;
    TreePlan p;
    ASSERT_EQ(VN_OK, LocateAt(s.Read(), request, {}, p));
    EXPECT_LE(s.soundReads, 4u);
}

TEST(MusicLocate, AnInfiniteRowNeverNeedsItsParentsExitForecast) {
    Score s;
    const auto nested = s.Group(Mode::Queue, {s.Sound(.1)});
    s.rows.back().repeat.infinite = 1;
    const auto root = s.Group(Mode::Queue, {nested, s.Sound(1)}, {
        {.fadeOut = {.enabled = 1, .offsetNs = -Ns(10), .durationNs = 100000000}}});
    auto request = s.Start(root, .15);
    request.service.leaves = 4;
    TreePlan p;
    ASSERT_EQ(VN_OK, LocateAt(s.Read(), request, {}, p));
    EXPECT_LE(s.soundReads, 4u);
}

TEST(MusicLocate, NestedInfiniteQueuesDoNotPassOuterLeadToTheirChildren) {
    for (bool row : {false, true}) {
        SCOPED_TRACE(row);
        Score s;
        const auto inner = s.Group(Mode::Queue, {s.Sound(.1)});
        s.rows.back().repeat.total = 1000;
        const auto middle = s.Group(Mode::Queue, {inner});
        if (row) s.rows.back().repeat.infinite = 1;
        else s.containers.back().queueLoop.infinite = 1;
        const auto root = s.Group(Mode::Queue, {middle, s.Sound(1)}, {
            {.fadeOut = {.enabled = 1, .offsetNs = -Ns(10), .durationNs = 100000000}}});
        auto request = s.Start(root, .15);
        request.service.leaves = 4;
        TreePlan p;
        ASSERT_EQ(VN_OK, LocateAt(s.Read(), request, {}, p));
        EXPECT_LE(s.soundReads, 4u);
    }
}

TEST(MusicLocate, InfiniteQueueStillPreparesItsOwnEarlyFade) {
    Score s;
    const auto inner = s.Group(Mode::Queue, {s.Sound(.1)});
    s.rows.back().repeat.total = 10;
    const auto middle = s.Group(Mode::Queue, {inner, s.Sound(1)}, {
        {.fadeOut = {.enabled = 1, .offsetNs = -Ns(.9), .durationNs = 900000000}}});
    s.containers.back().queueLoop.infinite = 1;
    const auto root = s.Group(Mode::Queue, {middle, s.Sound(1)}, {
        {.fadeOut = {.enabled = 1, .offsetNs = -Ns(10), .durationNs = 100000000}}});
    TreePlan p;
    ASSERT_EQ(VN_OK, LocateAt(s.Read(), s.Start(root, .15), {}, p));
    const auto playing = std::find_if(p.leaves.begin(), p.leaves.end(), [](const auto& leaf) {
        return leaf.need.required.first <= At(.125) && leaf.need.required.last > At(.125);
    });
    ASSERT_NE(p.leaves.end(), playing);
    EXPECT_NEAR(1.f - .025f / .9f, EvaluateGain(*playing, At(.125)), .00001f);
}

TEST(MusicLocate, SkippedZeroExitDoesNotHideTheNextFade) {
    for (auto kind : {Kind::Segment, Kind::Track, Kind::Container}) {
        SCOPED_TRACE(static_cast<int>(kind));
        Score s;
        const auto inner = s.Group(Mode::Queue, {s.Sound(.1)});
        s.rows.back().repeat.total = 10;
        auto next = kind == Kind::Track ? s.Lane(s.Sound(.1), 0, .1, 0, false) : s.Section(0, {}, 0, .1);
        if (kind == Kind::Container) {
            next = s.Group(Mode::Queue, {s.Sound(1), next});
            s.containers.back().resumeFromLast = 1;
        }
        Rule fade;
        fade.from = {EndpointKind::Child, 0};
        fade.to = {EndpointKind::Child, kind == Kind::Container ? 1u : 2u};
        fade.fadeOut = {1, absent, -Ns(.9), 900000000};
        const auto root = s.Group(Mode::Queue, {inner, next, s.Sound(1)}, {fade, {.stableRuleOrdinal = 1}});
        TreePlan p;
        ASSERT_EQ(VN_OK, LocateAt(s.Read(), s.Start(root, .15), {}, p));
        const auto playing = std::find_if(p.leaves.begin(), p.leaves.end(), [](const auto& leaf) {
            return leaf.need.required.first <= At(.125) && leaf.need.required.last > At(.125);
        });
        ASSERT_NE(p.leaves.end(), playing);
        EXPECT_NEAR(1.f - .025f / .9f, EvaluateGain(*playing, At(.125)), .00001f);
    }
}

TEST(MusicLocate, ContinuousLiveContainersStopInheritedExitLead) {
    for (auto mode : {Mode::Match, Mode::Blend}) {
        SCOPED_TRACE(static_cast<int>(mode));
        Score s;
        const auto inner = s.Group(Mode::Queue, {s.Sound(.1)});
        s.rows.back().repeat.total = 1000;
        const auto live = s.Group(mode, {inner});
        if (mode == Mode::Blend) s.containers.back().blendPlay = BlendPlay::ByRegion;
        const auto root = s.Group(Mode::Queue, {live, s.Sound(1)}, {
            {.fadeOut = {.enabled = 1, .offsetNs = -Ns(10), .durationNs = 100000000}}});
        auto request = s.Start(root, .15);
        request.service.leaves = 4;
        TreePlan p;
        ASSERT_EQ(VN_OK, LocateAt(s.Read(), request, {}, p));
        EXPECT_FALSE(p.leaves.empty());
        EXPECT_LE(s.soundReads, 4u);
    }
}

TEST(MusicLocate, MandatorySuccessorStopsOutgoingRuleScan) {
    for (auto mode : {Mode::Queue, Mode::Single}) {
        SCOPED_TRACE(static_cast<int>(mode));
        Score s;
        const auto inner = s.Group(Mode::Queue, {s.Sound(.1)});
        s.rows.back().repeat.total = 1000;
        const auto next = s.Group(mode, {s.Sound(1)});
        const auto empty = s.Section(0, {});
        Rule fade;
        fade.from = {EndpointKind::Child, 0};
        fade.to = {EndpointKind::Child, 3};
        fade.fadeOut = {1, absent, -Ns(10), 100000000};
        auto skipped = fade;
        skipped.stableRuleOrdinal = 1;
        skipped.to = {EndpointKind::Child, 1};
        const auto root = s.Group(Mode::Queue, {inner, empty, next, s.Sound(1)},
                                  {fade, skipped, {.stableRuleOrdinal = 2}});
        auto request = s.Start(root, .15);
        request.service.leaves = 4;
        TreePlan p;
        ASSERT_EQ(VN_OK, LocateAt(s.Read(), request, {}, p));
        EXPECT_FALSE(p.leaves.empty());
        EXPECT_LE(s.soundReads, 4u);
    }
}

TEST(MusicLocate, RandomQueueIgnoresEarlyFadeToEmptySegment) {
    for (auto discipline : {harken::RandomDisciplineV1::Draw, harken::RandomDisciplineV1::Rotation})
    for (U64 seed = 1; seed <= 8; ++seed) {
        Score s;
        const auto first = s.Group(Mode::Queue, {s.Sound(.1)});
        s.rows.back().repeat.total = 1000;
        Rule fade;
        fade.from = {EndpointKind::Child, 0};
        fade.to = {EndpointKind::Child, 1};
        fade.fadeOut = {1, absent, -Ns(10), 100000000};
        const auto root = s.Group(Mode::Queue, {first, s.Section(0, {})}, {fade, {.stableRuleOrdinal = 1}});
        s.containers.back().order = Order::Random;
        s.containers.back().discipline = discipline;
        auto request = s.Start(root, .15);
        request.service.leaves = 4;
        request.service.work = 1;
        request.identity.callerSeed = seed;
        TreePlan p;
        ASSERT_EQ(VN_OK, LocateAt(s.Read(), request, {}, p));
        for (int i = 0; i < 40 && p.moreWork; ++i)
            ASSERT_EQ(VN_OK, Advance(s.Read(), p, request.service, {}, p));
        ASSERT_FALSE(p.moreWork);
        ASSERT_EQ(1u, p.selections.size());
        // Independent draws can take the empty row every time.
        if (p.leaves.empty()) {
            EXPECT_EQ(harken::RandomDisciplineV1::Draw, discipline);
            continue;
        }
        EXPECT_LE(s.soundReads, 4u);
        EXPECT_EQ(0u, p.selections.front().row);
        EXPECT_FLOAT_EQ(1.f, EvaluateGain(p.leaves.front(), At(.05)));
    }
}

TEST(MusicLocate, SuccessorForecastResumesInsideNestedSelectors) {
    Score s;
    const auto first = s.Group(Mode::Queue, {s.Sound(.1)});
    s.rows.back().repeat.total = 10;
    auto next = s.Sound(1);
    for (int i = 0; i < 32; ++i) next = s.Group(Mode::Single, {next});
    const auto root = s.Group(Mode::Queue, {first, next}, {
        {.fadeOut = {.enabled = 1, .offsetNs = -Ns(.9), .durationNs = 900000000}}});
    auto request = s.Start(root, .15);
    request.service.work = 1;
    TreePlan p;
    ASSERT_EQ(VN_OK, LocateAt(s.Read(), request, {}, p));
    EXPECT_LE(s.nodeReads, 1u);
    for (int i = 0; i < 256 && p.moreWork; ++i) {
        EXPECT_TRUE(p.selections.empty());
        const auto before = s.nodeReads;
        ASSERT_EQ(VN_OK, Advance(s.Read(), p, request.service, {}, p));
        EXPECT_LE(s.nodeReads - before, 1u);
    }
    ASSERT_FALSE(p.moreWork);
    ASSERT_EQ(32u, p.selections.size());
    const auto playing = std::find_if(p.leaves.begin(), p.leaves.end(), [](const auto& leaf) {
        return leaf.need.required.first <= At(.125) && leaf.need.required.last > At(.125);
    });
    ASSERT_NE(p.leaves.end(), playing);
    EXPECT_NEAR(1.f - .025f / .9f, EvaluateGain(*playing, At(.125)), .00001f);
}

TEST(MusicLocate, EmptyQueueSuffixNeedsOnlyLinearForecastWork) {
    for (bool early : {false, true}) {
        SCOPED_TRACE(early);
        Score s;
        const auto empty = [&] { return s.Group(Mode::Queue, {}); };
        Rule rule;
        if (early) rule.fadeOut = {1, absent, -Ns(.1), 100000000};
        const auto root = s.Group(Mode::Queue, {
            empty(), empty(), empty(), empty(), empty(), empty(), empty(), empty(),
            empty(), empty(), empty(), empty(), empty(), empty(), empty(), empty(), s.Sound(1)}, {rule});
        auto request = s.Start(root, .15);
        request.service.work = 96;
        TreePlan p;
        ASSERT_EQ(VN_OK, LocateAt(s.Read(), request, {}, p));
        ASSERT_FALSE(p.moreWork);
        ASSERT_EQ(1u, p.leaves.size());
        EXPECT_LE(s.nodeReads, early ? 33u : 17u);
    }
}

TEST(MusicLocate, LookingForABodyAfterAnEmptyDrawYieldsWithinTheWorkBudget) {
    for (const bool repeat : {false, true}) {
        SCOPED_TRACE(repeat);
        Score s;
        auto deep = s.Sound(1);
        for (int i = 0; i < 64; ++i) deep = s.Group(Mode::Queue, {deep});
        const auto single = s.Group(Mode::Single, {s.Section(0, {}), deep});
        const auto root = s.Group(Mode::Queue, {single});
        if (repeat) s.rows.back().repeat.total = 2;
        else s.containers.back().queueLoop.total = 2;
        auto request = s.Start(root);
        TreePlan whole, sliced;
        ASSERT_EQ(VN_OK, LocateAt(s.Read(), request, {}, whole));
        ASSERT_EQ(1u, whole.leaves.size());

        request.service.work = 1;
        auto before = s.nodeReads;
        ASSERT_EQ(VN_OK, LocateAt(s.Read(), request, {}, sliced));
        for (int i = 0; i < 1000 && sliced.moreWork; ++i) {
            // Mounting the finished tree reads all of it.
            if (sliced.instances.empty()) EXPECT_LE(s.nodeReads - before, 2u);
            before = s.nodeReads;
            ASSERT_EQ(VN_OK, Advance(s.Read(), sliced, request.service, {}, sliced));
        }
        ASSERT_FALSE(sliced.moreWork);
        ASSERT_EQ(1u, sliced.leaves.size());
        EXPECT_EQ(whole.leaves.front().need.leaf.sound, sliced.leaves.front().need.leaf.sound);
        EXPECT_EQ(whole.leaves.front().need.required.first, sliced.leaves.front().need.required.first);
        ASSERT_EQ(whole.selections.size(), sliced.selections.size());
        for (std::size_t i = 0; i < whole.selections.size(); ++i)
            EXPECT_EQ(whole.selections[i].row, sliced.selections[i].row);
    }
}

TEST(MusicLocate, RandomExitRespectsResetsBetweenTheDrawAndTheHandoff) {
    for (auto discipline : {harken::RandomDisciplineV1::Draw, harken::RandomDisciplineV1::Rotation}) {
        Score s;
        const auto first = s.Group(Mode::Queue, {s.Sound(.1)});
        s.rows.back().repeat.total = 1000;
        Rule fade;
        fade.from = {EndpointKind::Child, 0};
        fade.to = {EndpointKind::Child, 1};
        fade.fadeOut = {1, absent, -Ns(10), 100000000};
        const auto root = s.Group(Mode::Queue, {first, s.Sound(1)}, {fade, {.stableRuleOrdinal = 1}});
        auto& c = s.containers.back();
        c.order = Order::Random;
        c.avoidLastN = 1;
        c.discipline = discipline;
        ResolvedNode node;
        ASSERT_EQ(VN_OK, s.Read().resolve(&s, root, node));
        bool startedFirst = false;
        for (U64 seed = 1; seed <= 8; ++seed) {
            SCOPED_TRACE(seed);
            auto request = s.Start(root, .15);
            request.identity.callerSeed = seed;
            request.service.leaves = 4;
            SelectionHistory history;
            ASSERT_EQ(VN_OK, ReserveSelectionReset({SelectionKeyFor(request.identity, node), At(.5), 2, 0}, history));
            TreePlan p;
            ASSERT_EQ(VN_OK, LocateAt(s.Read(), request, history, p));
            ASSERT_FALSE(p.selections.empty());
            if (p.selections.front().row != 0) continue;
            startedFirst = true;
            ASSERT_EQ(1u, p.selections.size());
            EXPECT_EQ(3u, p.leaves.size());
        }
        EXPECT_TRUE(startedFirst);
    }
}

TEST(MusicLocate, RandomExitUsesTheSameDrawsAsPlayback) {
    for (bool empty : {false, true}) {
        Score s;
        const auto first = s.Group(Mode::Queue, {s.Sound(.1)});
        s.rows.back().repeat.total = empty ? 10 : 1000;
        Rule fade;
        fade.from = fade.to = {EndpointKind::Child, 0};
        fade.fadeOut = {1, absent, empty ? -Ns(.9) : -Ns(10), 900000000};
        const auto root = s.Group(Mode::Queue, {first, empty ? s.Section(0, {}) : s.Sound(1)},
                                  {fade, {.stableRuleOrdinal = 1}});
        auto& c = s.containers.back();
        c.order = Order::Random;
        c.avoidLastN = 1;
        c.queueLoop.total = empty ? 2 : 1;
        bool startedFirst = false;
        for (U64 seed = 1; seed <= 8; ++seed) {
            auto request = s.Start(root, .15);
            request.identity.callerSeed = seed;
            if (!empty) request.service.leaves = 4;
            TreePlan p;
            ASSERT_EQ(VN_OK, LocateAt(s.Read(), request, {}, p));
            ASSERT_FALSE(p.leaves.empty());
            ASSERT_FALSE(p.selections.empty());
            startedFirst |= p.selections.front().row == 0;
            if (empty) {
                // The empty row is drawn between two others, and takes no time.
                ASSERT_GE(p.leaves.size(), 2u);
                ASSERT_EQ(2u, p.selections.size());
                EXPECT_EQ(0u, p.selections.back().row);
                EXPECT_EQ(2u, p.selections.back().proposed.version - p.selections.back().expectedVersion);
                EXPECT_NEAR(1.f - .025f / .9f, EvaluateGain(p.leaves[1], At(.125)), .00001f);
            } else if (p.selections.front().row == 0) {
                EXPECT_EQ(1u, p.selections.size());
                EXPECT_LE(p.leaves.size(), 4u);
            }
        }
        EXPECT_TRUE(startedFirst);
    }
}

TEST(MusicLocate, RollingQueueResumesTheNextSeamWithOneWorkUnit) {
    Score s;
    const auto inner = s.Group(Mode::Queue, {s.Sound(.1)});
    s.rows.back().repeat.total = 10;
    auto next = s.Sound(1);
    for (int i = 0; i < 8; ++i) next = s.Group(Mode::Single, {next});
    Rule fade;
    fade.from = {EndpointKind::Child, 2};
    fade.to = {EndpointKind::Child, 3};
    fade.fadeOut = {1, absent, -Ns(.9), 900000000};
    const auto root = s.Group(Mode::Queue, {s.Sound(1), s.Sound(1), inner, next},
                              {fade, {.stableRuleOrdinal = 1}});
    TreePlan p;
    ASSERT_EQ(VN_OK, LocateAt(s.Read(), s.Start(root, .15), {}, p));
    ASSERT_EQ(2u, p.leaves.size());
    const auto firstId = p.leaves.front().need.instance;
    Service slice{0, At(2.15)};
    slice.work = 1;
    ASSERT_EQ(VN_OK, Advance(s.Read(), p, slice, {}, p));
    ASSERT_TRUE(p.moreWork);
    TreePlan other = p, paused;
    ASSERT_EQ(VN_OK, Pause(p, 0, paused));
    ASSERT_EQ(VN_OK, Resume(paused, At(1), paused));
    for (auto* plan : {&p, &other, &paused}) {
        const auto delay = plan == &paused ? At(1) : 0;
        auto step = slice;
        step.now += delay;
        step.through += delay;
        for (int i = 0; i < 160 && plan->moreWork; ++i) {
            ASSERT_EQ(2u, plan->leaves.size());
            EXPECT_EQ(firstId, plan->leaves.front().need.instance);
            ASSERT_EQ(VN_OK, Advance(s.Read(), *plan, step, {}, *plan));
        }
        ASSERT_FALSE(plan->moreWork);
        ASSERT_EQ(8u, plan->selections.size());
        ASSERT_EQ(13u, plan->leaves.size());
        EXPECT_EQ(At(2) + delay, plan->leaves[2].need.required.first);
        EXPECT_NEAR(1.f - .025f / .9f, EvaluateGain(plan->leaves[3], At(2.125) + delay), .00001f);
    }
}

TEST(MusicLocate, OneBudgetCoversBothQueuesAsTheWindowGrows) {
    Score s;
    const auto a = s.Group(Mode::Queue, {s.Sound(.1)});
    s.rows.back().repeat.total = 10;
    const auto b = s.Group(Mode::Queue, {s.Sound(.1)});
    s.rows.back().repeat.total = 10;
    const auto root = s.Group(Mode::Blend, {a, b}, {}, Response::Fixed);
    TreePlan p;
    ASSERT_EQ(VN_OK, LocateAt(s.Read(), s.Start(root, .15), {}, p));
    ASSERT_EQ(6u, p.leaves.size());
    Service step{0, At(.25), 1};
    for (int i = 0; i < 100; ++i) {
        const auto before = s.soundReads;
        ASSERT_EQ(VN_OK, Advance(s.Read(), p, step, {}, p));
        EXPECT_LE(s.soundReads - before, 1u);
        if (!p.moreWork) break;
        step.through = At(.75);
    }
    ASSERT_FALSE(p.moreWork);
    for (const auto id : {1u, 2u}) {
        EXPECT_EQ(1, std::count_if(p.leaves.begin(), p.leaves.end(), [&](const auto& leaf) {
            return leaf.need.leaf.sound.low == id && leaf.need.required.first == At(.7);
        }));
    }
}

TEST(MusicLocate, WiderWindowCoversEveryNestedQueueAfterAWorkSlice) {
    Score s;
    const auto inner = s.Group(Mode::Queue, {s.Sound(.1)});
    s.rows.back().repeat.total = 10;
    const auto root = s.Group(Mode::Queue, {s.Sound(.1), inner});
    s.rows[1].repeat.total = 3;
    TreePlan origin, reference;
    ASSERT_EQ(VN_OK, LocateAt(s.Read(), s.Start(root, .15), {}, origin));
    ASSERT_EQ(VN_OK, LocateAt(s.Read(), s.Start(root, .95), {}, reference));
    for (bool rolling : {false, true}) {
        SCOPED_TRACE(rolling);
        for (U64 work = 1; work <= 32; ++work) {
            SCOPED_TRACE(work);
            auto request = s.Start(root, .45);
            request.service.work = work;
            TreePlan cut;
            ASSERT_EQ(VN_OK, rolling ? Advance(s.Read(), origin, request.service, {}, cut)
                                     : LocateAt(s.Read(), request, {}, cut));
            if (!cut.moreWork) break;
            for (U64 budget : {U64{1}, forever}) {
                TreePlan p = cut;
                for (int i = 0; i < 100 && p.moreWork; ++i)
                    ASSERT_EQ(VN_OK, Advance(s.Read(), p, {0, At(.95), budget}, {}, p));
                ASSERT_FALSE(p.moreWork);
                ASSERT_EQ(reference.leaves.size(), p.leaves.size());
                for (std::size_t i = 0; i < p.leaves.size(); ++i) {
                    EXPECT_EQ(reference.leaves[i].need.leaf.sound, p.leaves[i].need.leaf.sound);
                    EXPECT_EQ(reference.leaves[i].need.required, p.leaves[i].need.required);
                }
            }
        }
    }
}

TEST(MusicLocate, OnlyWinningOutgoingRulesExpandNestedRepeats) {
    for (bool shadowed : {false, true}) {
        SCOPED_TRACE(shadowed);
        Score s;
        const auto inner = s.Group(Mode::Queue, {s.Sound(.1)});
        s.rows.back().repeat.total = 1000;
        Rule fade;
        fade.from = {EndpointKind::Child, 0};
        if (!shadowed) fade.to = {EndpointKind::Child, 0};
        fade.fadeOut = {1, absent, -Ns(10), 100000000};
        Rule next;
        next.stableRuleOrdinal = 1;
        next.from = {EndpointKind::Child, 0};
        next.to = {EndpointKind::Child, 1};
        const auto root = s.Group(Mode::Queue, {inner, s.Sound(1)}, {fade, next, {.stableRuleOrdinal = 2}});
        auto request = s.Start(root, .15);
        request.service.leaves = 4;
        TreePlan p;
        ASSERT_EQ(VN_OK, LocateAt(s.Read(), request, {}, p));
        EXPECT_LE(s.soundReads, 4u);
    }
}

TEST(MusicLocate, ExtendedQueueDropsParentLeadAtInfiniteRow) {
    Score s;
    const auto inner = s.Group(Mode::Queue, {s.Sound(.1), s.Sound(.1)});
    s.rows.front().repeat.total = 8;
    s.rows.back().repeat.infinite = 1;
    const auto root = s.Group(Mode::Queue, {inner, s.Sound(1)}, {
        {.fadeOut = {.enabled = 1, .offsetNs = -Ns(.5), .durationNs = 500000000}}});
    TreePlan p;
    ASSERT_EQ(VN_OK, LocateAt(s.Read(), s.Start(root, .15), {}, p));
    ASSERT_EQ(VN_OK, Advance(s.Read(), p, {At(.2), At(.7)}, {}, p));
    EXPECT_GE(p.nextBoundary, At(.7));
    EXPECT_LT(p.nextBoundary, forever);
}

TEST(MusicLocate, UnknownQueueExitWaitsForTheNestedCursor) {
    Score s;
    const auto inner = s.Group(Mode::Queue, {s.Sound(1)});
    s.rows.back().repeat.total = 12;
    const auto middle = s.Group(Mode::Queue, {s.Sound(1), inner});
    const auto root = s.Group(Mode::Queue, {middle, s.Sound(1)}, {
        {.fadeOut = {.enabled = 1, .offsetNs = -Ns(.5), .durationNs = 500000000}}});
    const auto request = s.Start(root, .25);
    TreePlan p;
    ASSERT_EQ(VN_OK, LocateAt(s.Read(), request, {}, p));
    auto service = request.service;
    service.now = At(.75);
    service.through = At(.875);
    ASSERT_EQ(VN_OK, Advance(s.Read(), p, service, {}, p));
    EXPECT_GE(p.nextBoundary, service.through);
    EXPECT_LT(p.nextBoundary, forever);
}

TEST(MusicLocate, Case16NestedClipKeepsOriginAndHardEnd) {
    for (const bool stem : {false, true}) {
        Score s;
        auto queue = s.Group(Mode::Queue, {s.Part(16)});
        s.rows.back().repeat.infinite = 1;
        auto track = s.Lane(queue, stem ? 6 : 5, stem ? 39 : 40, 60, stem);
        auto root = stem ? s.Section(60, {track}) : track;
        auto seek = s.Start(root, 20);
        seek.mode = StartMode::Position;
        seek.position = At(30);
        TreePlan p;
        ASSERT_EQ(VN_OK, LocateAt(s.Read(), seek, {}, p));
        ASSERT_EQ(2u, p.leaves.size());
        const auto& first = p.leaves[0];
        EXPECT_EQ(At(stem ? 8 : 9), first.need.source.sourceStartFrame);
        EXPECT_EQ((MixWindow{0, At(stem ? 8 : 7)}), first.need.required);
        EXPECT_EQ((MixWindow{At(stem ? 8 : 7), At(15)}), p.leaves[1].need.required);
        EXPECT_EQ(At(15), p.leaves[1].originalLast);
        EXPECT_EQ(stem ? 5u : 4u, first.path.size());
        EXPECT_EQ(At(30), p.instances.front().window.last);
        EXPECT_TRUE(p.selections.empty());
    }
}

TEST(MusicLocate, Case15StemAndIsolatedVoiceLandInsideSecondPhrase) {
    Score s;
    auto phrases = s.Group(Mode::Queue, {s.Sound(8), s.Sound(8)});
    auto track = s.Lane(phrases, 0, 16, 0, true);
    auto song = s.Section(16, {track});
    for (const auto root : {song, track}) {
        if (root.kind == Kind::Track) {
            s.standalone = track.stableId;
            s.isolated = {song.stableId, s.segments[0].ticks, s.segments[0].clock, 7};
        }
        auto seek = s.Start(root);
        seek.mode = StartMode::Position;
        seek.position = At(10);
        TreePlan p;
        ASSERT_EQ(VN_OK, LocateAt(s.Read(), seek, {}, p));
        ASSERT_EQ(1u, p.leaves.size());
        EXPECT_EQ(At(2), p.leaves[0].need.source.sourceStartFrame);
        EXPECT_EQ(At(6), p.leaves[0].need.required.last);
        EXPECT_EQ(2u, p.leaves[0].need.leaf.sound.low);
        ASSERT_GE(p.instances.size(), 3u);
        EXPECT_EQ(Role::Paragraph, p.instances[p.instances.size() - 2].role);
    }
}

TEST(MusicLocate, DepthIsLimitedByExplicitWorkAndStorageOnly) {
    Score score;
    auto root = score.Sound(1);
    for (U32 index = 0; index < 128; ++index) root = score.Group(Mode::Single, {root});
    auto request = score.Start(root);
    TreePlan p;
    ASSERT_EQ(VN_OK, LocateAt(score.Read(), request, {}, p));
    ASSERT_EQ(1u, p.leaves.size());
    EXPECT_EQ(128u, p.leaves[0].path.size());
    EXPECT_EQ(129u, p.instances.size());
    request.service.instances = 128;
    EXPECT_EQ(VN_BACKPRESSURE, LocateAt(score.Read(), request, {}, p));
    EXPECT_EQ(129u, p.instances.size());
    request.service.instances = 129;
    request.service.leaves = 1;
    ASSERT_EQ(VN_OK, LocateAt(score.Read(), request, {}, p));
    EXPECT_EQ(128u, p.leaves[0].path.size());
}

// Four placements per track share a child definition. At depth four these
// sixteen placements describe 256 leaves, either simultaneous or sequential.
PlayableRefV1 RepeatedTracks(Score& s, bool simultaneous) {
    auto child = s.Sound(1);
    double duration = 1;
    for (U32 depth = 0; depth < 4; ++depth) {
        if (depth) child = s.Group(Mode::Single, {child});
        child = s.Lane(child, 0, duration, simultaneous ? duration : 4 * duration, false);
        for (U32 i = 1; i < 4; ++i) {
            auto clip = s.clips.back();
            clip.occurrenceOrdinal = clip.placementOrdinal = i;
            clip.clipId.low = s.clips.size() + 1;
            clip.start = simultaneous ? 0 : Ns(i * duration);
            s.clips.push_back(clip);
        }
        s.tracks.back().clips.count = 4;
        if (!simultaneous) duration *= 4;
    }
    return child;
}

TEST(MusicLocate, TrackBudgetRejectsFanoutDuringLayoutAndPreservesTheOldTree) {
    Score s;
    const auto request = s.Start(RepeatedTracks(s, true), .125);
    TreePlan p;
    ASSERT_EQ(VN_OK, LocateAt(s.Read(), s.Start(s.Sound(1)), {}, p));
    const auto before = p.continuation;
    for (bool byLeaf : {false, true}) {
        auto bounded = request;
        if (byLeaf) bounded.service.leaves = 4;
        else bounded.service.instances = 20;
        s.soundReads = 0;
        EXPECT_EQ(VN_BACKPRESSURE, LocateAt(s.Read(), bounded, {}, p));
        EXPECT_LE(s.soundReads, byLeaf ? 4u : 20u);
        EXPECT_EQ(before, p.continuation);
        ASSERT_EQ(1u, p.leaves.size());
    }
    ASSERT_EQ(VN_OK, LocateAt(s.Read(), request, {}, p));
    EXPECT_EQ(256u, p.leaves.size());
    auto adequate = request;
    adequate.service = {0, At(.125), forever, 425, 256, VN_PACK_RESIDENT_CAPACITY};
    ASSERT_EQ(VN_OK, LocateAt(s.Read(), adequate, {}, p));
    EXPECT_EQ(425u, p.instances.size());
    EXPECT_EQ(256u, p.leaves.size());
}

TEST(MusicLocate, TrackBudgetDistinguishesAnUnfitLayoutFromResumableWork) {
    Score s;
    auto request = s.Start(RepeatedTracks(s, true), .125);
    request.service = {0, At(.125), 3, 128, 4, VN_PACK_RESIDENT_CAPACITY};
    TreePlan p;
    ASSERT_EQ(VN_OK, LocateAt(s.Read(), request, {}, p));
    ASSERT_TRUE(p.moreWork);
    VnResult result = VN_OK;
    for (int step = 0; step < 64 && result == VN_OK && p.moreWork; ++step)
        result = Advance(s.Read(), p, request.service, {}, p);
    EXPECT_EQ(VN_PACK_RESIDENT_CAPACITY, result);
    EXPECT_EQ(4u, s.soundReads);
    EXPECT_TRUE(p.leaves.empty());
    request.service.work = forever;
    request.service.leaves = forever;
    EXPECT_EQ(VN_PACK_RESIDENT_CAPACITY, LocateAt(s.Read(), request, {}, p));
}

TEST(MusicLocate, TrackBudgetRollsNestedOccurrencesAndSeeksWithoutTruncation) {
    Score s;
    auto request = s.Start(RepeatedTracks(s, false), .125);
    request.service.instances = 16;
    request.service.leaves = 2;
    TreePlan p;
    ASSERT_EQ(VN_OK, LocateAt(s.Read(), request, {}, p));
    EXPECT_EQ(1u, s.soundReads);
    ASSERT_EQ(1u, p.leaves.size());
    EXPECT_EQ(At(1), p.nextBoundary);
    const auto first = p.leaves.front().need.leaf;
    for (U32 at : {1u, 4u, 16u, 64u, 255u}) {
        auto service = request.service;
        service.now = At(at - .125);
        service.through = At(at + .125);
        ASSERT_EQ(VN_OK, Advance(s.Read(), p, service, {}, p)) << at;
        ASSERT_EQ(2u, p.leaves.size()) << at;
        if (at == 1) EXPECT_EQ(first, p.leaves.front().need.leaf);
        EXPECT_EQ(At(at), p.leaves.front().need.required.last);
        EXPECT_EQ((MixWindow{At(at), At(at + 1)}), p.leaves.back().need.required);
        ASSERT_EQ(7u, p.leaves.back().path.size());
        EXPECT_EQ(at / 64, p.leaves.back().path.front().occurrenceOrdinal);
        EXPECT_EQ(at % 4, p.leaves.back().path.back().occurrenceOrdinal);
    }
    auto service = request.service;
    service.now = At(256);
    service.through = At(256.5);
    s.soundReads = 0;
    ASSERT_EQ(VN_OK, Seek(s.Read(), p, At(222.75), service, {}, p));
    EXPECT_EQ(2u, s.soundReads);
    ASSERT_EQ(2u, p.leaves.size());
    EXPECT_EQ(At(.75), p.leaves.front().need.source.sourceStartFrame);
    EXPECT_EQ((MixWindow{At(256.25), At(257.25)}), p.leaves.back().need.required);
}

TEST(MusicLocate, TrackBudgetVisitsEveryOccurrenceExactlyOnce) {
    Score s;
    auto request = s.Start(RepeatedTracks(s, false), .125);
    request.service = {0, At(.125), forever, 16, 2, VN_PACK_RESIDENT_CAPACITY};
    TreePlan p;
    ASSERT_EQ(VN_OK, LocateAt(s.Read(), request, {}, p));
    for (U32 at = 1; at < 256; ++at) {
        auto service = request.service;
        service.now = At(at - .125);
        service.through = At(at + .125);
        ASSERT_EQ(VN_OK, Advance(s.Read(), p, service, {}, p)) << at;
        ASSERT_EQ(2u, p.leaves.size()) << at;
        EXPECT_EQ(at + 1, s.soundReads);
        EXPECT_EQ(At(at), p.leaves.back().need.required.first);
    }
}

TEST(MusicLocate, WiderTrackWindowKeepsTheMountedClipAcrossSingleSteps) {
    Score s;
    const auto track = s.Lane(s.Sound(1), 0, .5, 2, false);
    auto clip = s.clips.front();
    clip.start = Ns(.5);
    clip.occurrenceOrdinal = clip.placementOrdinal = 1;
    clip.clipId.low = 2;
    s.clips.push_back(clip);
    s.tracks.front().clips.count = 2;
    auto request = s.Start(track, .25);
    request.service.leaves = 4;
    request.service.work = 2;
    TreePlan p;
    ASSERT_EQ(VN_OK, LocateAt(s.Read(), request, {}, p));
    ASSERT_TRUE(p.moreWork);
    auto step = request.service;
    step.work = 1;
    step.through = At(.75);
    InstanceId first = 0;
    for (int i = 0; i < 32 && p.moreWork; ++i) {
        const auto before = s.soundReads;
        ASSERT_EQ(VN_OK, Advance(s.Read(), p, step, {}, p));
        EXPECT_LE(s.soundReads - before, 1u);
        if (!first && p.moreWork && p.leaves.size() == 1) first = p.leaves.front().need.instance;
        if (first) {
            ASSERT_FALSE(p.leaves.empty());
            EXPECT_EQ(first, p.leaves.front().need.instance);
        }
    }
    ASSERT_FALSE(p.moreWork);
    EXPECT_NE(0u, first);
    EXPECT_EQ(2u, s.soundReads);
    ASSERT_EQ(2u, p.leaves.size());
    EXPECT_EQ((MixWindow{0, At(.5)}), p.leaves[0].need.required);
    EXPECT_EQ((MixWindow{At(.5), At(1)}), p.leaves[1].need.required);
}

TEST(MusicLocate, TwoRollingTracksShareOneBudgetAndRecheckUnpublishedChoices) {
    Score s;
    const auto match = s.Group(Mode::Match, {s.Sound(1), s.Sound(1)}, {}, Response::Fixed);
    const auto track = s.Lane(match, .5, 1, 2, true);
    const auto root = s.Section(2, {track, track});
    auto request = s.Start(root, .25);
    request.service.leaves = 4;
    TreePlan partial;
    ASSERT_EQ(VN_OK, LocateAt(s.Read(), request, {}, partial));
    ASSERT_TRUE(partial.leaves.empty());
    auto step = request.service;
    step.work = 1;
    step.through = At(.75);
    for (int i = 0; i < 24 && !s.soundReads; ++i) {
        ASSERT_EQ(VN_OK, Advance(s.Read(), partial, step, {}, partial));
        ASSERT_TRUE(partial.moreWork);
    }
    ASSERT_EQ(1u, s.soundReads);
    ASSERT_TRUE(partial.leaves.empty());
    for (const bool pause : {false, true}) {
        SCOPED_TRACE(pause);
        auto p = partial;
        auto service = step;
        if (pause) {
            ASSERT_EQ(VN_OK, Pause(p, 0, p));
            ASSERT_EQ(VN_OK, Resume(p, At(1), p));
            service.now += At(1);
            service.through += At(1);
        }
        s.values[0] = 1;
        for (int i = 0; i < 64 && p.moreWork; ++i) {
            const auto before = s.soundReads;
            ASSERT_EQ(VN_OK, Advance(s.Read(), p, service, {}, p));
            EXPECT_LE(s.soundReads - before, 1u);
        }
        ASSERT_FALSE(p.moreWork);
        ASSERT_EQ(2u, p.leaves.size());
        for (const auto& leaf : p.leaves) {
            EXPECT_EQ(2u, leaf.need.leaf.sound.low);
            EXPECT_EQ(service.now + At(.5), leaf.need.required.first);
            EXPECT_EQ(service.now + At(1.5), leaf.need.required.last);
        }
    }
}

TEST(MusicLocate, TrackBudgetResumesUnsortedSimultaneousClipsOnTheirOriginalClock) {
    for (int form : {0, 1, 2}) {
        Score s;
        const auto units = form ? Tick : Ns;
        const auto fixed = s.Group(Mode::Match, {s.Sound(2), s.Sound(2)}, {}, Response::Fixed);
        auto lane = s.Lane(fixed, 4, 1, 6, form != 0);
        s.clips.front().fadeIn = units(.25);
        for (U32 i : {1u, 2u}) {
            auto clip = s.clips.front();
            clip.start = units(2);
            clip.occurrenceOrdinal = clip.placementOrdinal = i;
            clip.clipId.low = i + 1;
            s.clips.push_back(clip);
        }
        s.tracks.front().clips.count = 3;
        if (form == 2) {
            s.standalone = lane.stableId;
            s.isolated.ticks = {0, Tick(6), Tick(6)};
        }
        auto request = s.Start(form == 1 ? s.Section(6, {lane}) : lane);
        request.service.instances = 12;
        request.service.leaves = 2;
        TreePlan p;
        ASSERT_EQ(VN_OK, LocateAt(s.Read(), request, {}, p));
        EXPECT_TRUE(p.leaves.empty());
        EXPECT_EQ(At(2), p.nextBoundary);
        ASSERT_EQ(VN_OK, Pause(p, At(.25), p));
        ASSERT_EQ(VN_OK, Resume(p, At(1.25), p));
        EXPECT_EQ(At(3), p.nextBoundary);
        auto service = request.service;
        service.now = At(2.75);
        service.through = At(3);
        ASSERT_EQ(VN_OK, Advance(s.Read(), p, service, {}, p));
        EXPECT_TRUE(p.leaves.empty());
        s.values[0] = 1;
        service.through = At(3.125);
        ASSERT_EQ(VN_OK, Advance(s.Read(), p, service, {}, p));
        ASSERT_EQ(2u, p.leaves.size());
        for (U32 i : {0u, 1u}) {
            const auto& leaf = p.leaves[i];
            EXPECT_EQ(i + 2, leaf.need.leaf.clipId.low);
            EXPECT_EQ(2u, leaf.need.leaf.sound.low);
            EXPECT_EQ((MixWindow{At(3), At(4)}), leaf.need.required);
            EXPECT_FLOAT_EQ(.5f, EvaluateGain(leaf, At(3.125)));
        }
        service.now = At(4.75);
        service.through = At(5.125);
        ASSERT_EQ(VN_OK, Advance(s.Read(), p, service, {}, p));
        ASSERT_EQ(1u, p.leaves.size());
        EXPECT_EQ(1u, p.leaves.front().need.leaf.clipId.low);
        EXPECT_EQ((MixWindow{At(5), At(6)}), p.leaves.front().need.required);
    }
}

TEST(MusicLocate, TrackBudgetPreservesAnUpcomingNestedPickupOutsideTheWindow) {
    Score s;
    const auto inner = s.Lane(s.Sound(3), 0, 2.5, 2.5, false);
    const auto lane = s.Lane(s.Group(Mode::Single, {inner}), -.5, 2.5, 2, false);
    auto request = s.Start(s.Group(Mode::Queue, {s.Part(2), lane}), .25);
    request.service.instances = 16;
    request.service.leaves = 2;
    TreePlan p;
    ASSERT_EQ(VN_OK, LocateAt(s.Read(), request, {}, p));
    ASSERT_EQ(2u, p.leaves.size());
    ASSERT_GE(p.changes.size(), 2u);
    EXPECT_EQ(At(1.5), p.changes[1].lock);
    EXPECT_EQ(At(2), p.changes[1].sync);
    EXPECT_EQ((MixWindow{At(1.5), At(4)}), p.leaves.back().need.required);
}

TEST(MusicLocate, AdvanceExtendsQueueWithoutReplacingPublishedLeaf) {
    Score s;
    auto ref = s.Group(Mode::Queue, {s.Part(16, 0.5, 2)});
    s.rows[0].repeat = {4, 0};
    TreePlan p;
    ASSERT_EQ(VN_OK, LocateAt(s.Read(), s.Start(ref), {}, p));
    ASSERT_EQ(2u, p.leaves.size());
    EXPECT_EQ(0u, p.leaves[0].need.required.first);
    EXPECT_EQ(At(16), p.leaves[1].need.required.first);
    const auto a = p.leaves[0].need;
    const auto b = p.leaves[1].need;
    ASSERT_EQ(VN_OK, Advance(s.Read(), p, {At(15), At(16.5)}, {}, p));
    ASSERT_EQ(3u, p.leaves.size());
    EXPECT_EQ(a.attempt, p.leaves[0].need.attempt);
    EXPECT_EQ(b.leaf, p.leaves[1].need.leaf);
    EXPECT_EQ(b.instance, p.leaves[1].need.instance);
    EXPECT_EQ(At(32), p.leaves[2].need.required.first);
    ASSERT_EQ(VN_OK, Advance(s.Read(), p, {At(30), At(33)}, {}, p));
    ASSERT_EQ(3u, p.leaves.size());
    EXPECT_EQ(b.leaf, p.leaves[0].need.leaf);
    EXPECT_EQ(At(48), p.leaves.back().need.required.first);
    EXPECT_EQ(At(66.5), p.instances[0].window.last);
}

TEST(MusicLocate, PauseResumeSeekAndStopPreservePhaseRejectOldGeneration) {
    Score s;
    auto track = s.Lane(s.Sound(18), 0, 18, 20, false);
    s.clips[0].fadeIn = Ns(4);
    TreePlan p;
    ASSERT_EQ(VN_OK, LocateAt(s.Read(), s.Start(track), {}, p));
    const auto start = p.events.front();
    ASSERT_EQ(1u, p.leaves.size());
    EXPECT_FLOAT_EQ(0.5f, EvaluateGain(p.leaves[0], At(2)));
    EXPECT_FALSE(p.leaves[0].gains[0].transition);
    ASSERT_EQ(VN_OK, Pause(p, At(2), p));
    ASSERT_EQ(VN_OK, Resume(p, At(7), p));
    EXPECT_FLOAT_EQ(0.5f, EvaluateGain(p.leaves[0], At(7)));
    EXPECT_EQ(At(23), p.leaves[0].need.required.last);
    ASSERT_EQ(VN_OK, Seek(s.Read(), p, At(3), {At(10), At(11)}, {}, p));
    ASSERT_EQ(1u, p.leaves.size());
    EXPECT_EQ(At(3), p.leaves[0].need.source.sourceStartFrame);
    EXPECT_FLOAT_EQ(0.75f, EvaluateGain(p.leaves[0], At(10)));
    SelectionHistory h;
    EXPECT_EQ(VN_STALE_HANDLE, ApplyReceipt(p, {start, 0}, h));
    const auto active = p.events.front();
    ASSERT_EQ(VN_OK, Stop(p, At(11), p));
    EXPECT_TRUE(p.leaves.empty());
    EXPECT_TRUE(p.changes.empty());
    EXPECT_EQ(VN_STALE_HANDLE, ApplyReceipt(p, {active, At(10)}, h));
}

TEST(MusicLocate, WorkCursorContinuesAndForecastDoesNotReserveHistory) {
    Score s;
    auto queue = s.Group(Mode::Queue, {s.Sound(2), s.Sound(3)});
    s.containers[0].resumeFromLast = 1;
    auto request = s.Start(queue);
    request.service.work = 1;
    TreePlan p;
    ASSERT_EQ(VN_OK, LocateAt(s.Read(), request, {}, p));
    ASSERT_TRUE(p.moreWork);
    for (int step = 0; step < 10 && p.moreWork; ++step)
        ASSERT_EQ(VN_OK, Advance(s.Read(), p, request.service, {}, p));
    ASSERT_FALSE(p.moreWork);
    ASSERT_EQ(2u, p.selections.size());
    SelectionHistory history;
    ASSERT_EQ(VN_OK, ReserveSelections(p, history));
    ASSERT_EQ(1u, history.pending.size());
    EXPECT_EQ(0u, history.pending[0].row);
    EXPECT_TRUE(history.committed.empty());
}

Rule Switch(ExitAt exit, EnterAt enter = EnterAt::EntryPoint, U32 from = absent, U32 to = absent) {
    Rule r;
    r.exitAt = exit;
    r.enterAt = enter;
    if (from != absent) r.from = {EndpointKind::Child, from};
    if (to != absent) r.to = {EndpointKind::Child, to};
    return r;
}

void Played(TreePlan& p, double seconds) {
    SelectionHistory history;
    for (const auto& event : p.events) {
        if (event.frame > At(seconds)) continue;
        if (event.kind == EventKind::Start || event.kind == EventKind::Sync)
            ASSERT_EQ(VN_OK, ApplyReceipt(p, {event, event.frame}, history));
    }
}

VnResult Set(Score& score, TreePlan& p, U32 axis, float value, double seconds) {
    Played(p, seconds);
    score.values[axis] = value;
    Motive m;
    m.service = {At(seconds), At(seconds + 0.1)};
    m.due = m.received = At(seconds);
    return Reconcile(score.Read(), p, m, {}, p);
}

TEST(MusicPlan, TrackBudgetSamePositionAvoidsMaterializingPastClipsAndRestoresEntryOnFallback) {
    for (bool queued : {false, true}) for (double now : {222.75, 260.75}) {
        Score s;
        auto day = s.Part(300);
        auto night = RepeatedTracks(s, false);
        if (queued) {
            night = s.Group(Mode::Queue, {night});
            s.rows.back().repeat.infinite = 1;
        }
        const auto root = s.Group(Mode::Match, {day, night}, {Switch(ExitAt::Immediate, EnterAt::SamePosition)});
        auto request = s.Start(root, .125);
        request.service = {0, At(.125), forever, 32, 4, VN_PACK_RESIDENT_CAPACITY};
        TreePlan p;
        ASSERT_EQ(VN_OK, LocateAt(s.Read(), request, {}, p));
        Played(p, now);
        s.values[0] = 1;
        Motive m;
        m.service = request.service;
        m.service.now = m.due = m.received = At(now);
        m.service.through = At(now + .125);
        s.soundReads = 0;
        ASSERT_EQ(VN_OK, Reconcile(s.Read(), p, m, {}, p)) << queued << ' ' << now;
        ASSERT_FALSE(p.changes.empty());
        const auto& c = p.changes.back();
        EXPECT_EQ(now < 256 ? Reason::None : Reason::TargetTooShort, c.enterReason);
        EXPECT_EQ(At(now < 256 ? now : 0), c.targetPosition);
        EXPECT_LE(s.soundReads, 2u);
        const auto target = std::find_if(p.leaves.begin(), p.leaves.end(), [](const auto& leaf) {
            return leaf.need.leaf.sound.low == 2;
        });
        ASSERT_NE(p.leaves.end(), target);
        EXPECT_EQ(At(now), target->need.required.first);
        EXPECT_EQ(now < 256 ? At(.75) : 0u, target->need.source.sourceStartFrame);
    }
}

TEST(MusicPlan, TrackBudgetKeepsBothSidesOfAnEarlyFadeAndRebuildsAfterAPostponedFallback) {
    for (bool fallback : {false, true}) {
        Score s;
        const auto day = s.Part(300);
        const auto night = RepeatedTracks(s, false);
        auto rule = Switch(fallback ? ExitAt::Immediate : ExitAt::NextBeat, EnterAt::SamePosition, 0, 1);
        rule.fadeIn = {1, absent, Ns(-.25), 250000000};
        const auto root = s.Group(Mode::Match, {day, night}, {rule, Rule{}});
        auto request = s.Start(root, .125);
        request.service = {0, At(.125), forever, 32, 4, VN_PACK_RESIDENT_CAPACITY};
        TreePlan p;
        ASSERT_EQ(VN_OK, LocateAt(s.Read(), request, {}, p));
        const double now = fallback ? 255.9 : 222.6;
        Played(p, now);
        s.values[0] = 1;
        Motive m;
        m.service = request.service;
        m.service.now = m.due = m.received = At(now);
        m.service.through = At(now + .125);
        ASSERT_EQ(VN_OK, Reconcile(s.Read(), p, m, {}, p));
        ASSERT_FALSE(p.changes.empty());
        const auto& change = p.changes.back();
        EXPECT_EQ(fallback ? Reason::TargetTooShort : Reason::None, change.enterReason);
        EXPECT_EQ(fallback ? At(now) : At(222.75), change.lock);
        EXPECT_EQ(fallback ? At(now) : At(223), change.sync);
        std::vector<const PlannedLeaf*> sounded;
        for (const auto& leaf : p.leaves) if (leaf.need.leaf.sound.low == 2) sounded.push_back(&leaf);
        ASSERT_EQ(fallback ? 1u : 2u, sounded.size());
        EXPECT_EQ(fallback ? 0u : At(.75), sounded.front()->need.source.sourceStartFrame);
        EXPECT_EQ(change.lock, sounded.front()->need.required.first);
        EXPECT_EQ(fallback ? 0u : 3u, sounded.back()->path.back().occurrenceOrdinal);
        if (!fallback) {
            EXPECT_EQ(change.sync, sounded.front()->need.required.last);
            EXPECT_EQ(change.sync, sounded.back()->need.required.first);
            EXPECT_FLOAT_EQ(.5f, EvaluateGain(*sounded.front(), At(222.875)));
        }
    }
}

TEST(MusicPlan, Case6WithdrawBeforePickupAndReverseAfterItWithoutResurrection) {
    for (auto back : {ExitAt::ExitPoint, ExitAt::NextBar, ExitAt::Immediate}) {
        Score s;
        auto explore = s.Part(32);
        auto battle = s.Part(16, 0.5);
        auto forward = Switch(ExitAt::NextBar, EnterAt::EntryPoint, 0, 1);
        forward.fadeOut = {1, absent, Ns(-0.5), 500000000};
        auto reverse = Switch(back, EnterAt::EntryPoint, 1, 0);
        auto music = s.Group(Mode::Match, {explore, battle}, {forward, reverse, Rule{}});
        TreePlan p;
        ASSERT_EQ(VN_OK, LocateAt(s.Read(), s.Start(music), {}, p));
        ASSERT_EQ(1u, p.leaves.size());
        const auto original = p.leaves[0].need.leaf;
        ASSERT_EQ(VN_OK, Set(s, p, 0, 1, 4.25));
        ASSERT_EQ(2u, p.leaves.size());
        ASSERT_FALSE(p.changes.empty());
        EXPECT_EQ(At(5.5), p.changes.back().lock);
        EXPECT_EQ(At(6), p.changes.back().sync);
        EXPECT_EQ(At(6), p.leaves[0].need.required.last);
        EXPECT_EQ(At(32), p.leaves[0].originalLast);
        EXPECT_TRUE(p.leaves[0].gains.back().transition);
        const auto oldTarget = p.changes.back().target;
        ASSERT_EQ(VN_OK, Set(s, p, 0, 0, 4.5));
        ASSERT_EQ(1u, p.leaves.size());
        EXPECT_EQ(original, p.leaves[0].need.leaf);
        EXPECT_EQ(At(32), p.leaves[0].need.required.last);
        EXPECT_TRUE(p.leaves[0].gains.empty());
        ASSERT_EQ(VN_OK, Set(s, p, 0, 1, 5));
        const auto battleInstance = p.changes.back().target;
        EXPECT_NE(oldTarget, battleInstance);
        EXPECT_EQ(At(5.5), p.leaves.back().need.required.first);
        auto first = p.changes.back().attempt;
        ASSERT_EQ(VN_OK, Set(s, p, 0, 0, 5.75));
        const auto& result = p.changes.back();
        EXPECT_EQ(battleInstance, result.source);
        EXPECT_NE(result.target, result.source);
        const auto expected = back == ExitAt::ExitPoint ? 22.0 : back == ExitAt::NextBar ? 6.0 : 5.75;
        EXPECT_EQ(At(expected), result.sync);
        EXPECT_EQ(At(expected), p.leaves.back().need.required.first);
        if (back == ExitAt::Immediate) {
            for (const auto& e : p.events) if (e.kind == EventKind::Sync) EXPECT_NE(first, e.attempt);
            EXPECT_EQ(At(5.75), p.leaves[1].need.required.last);
        }
    }
}

TEST(MusicPlan, Case14OuterClockLockReleasesToLatestInnerSelection) {
    Score s;
    auto day = s.Group(Mode::Queue, {s.Part(32)});
    s.rows.back().repeat.infinite = 1;
    auto night = s.Group(Mode::Queue, {s.Part(32)});
    s.rows.back().repeat.infinite = 1;
    auto inner = Switch(ExitAt::NextBeat, EnterAt::SamePosition);
    inner.fadeOut = inner.fadeIn = {1, absent, 0, 1000000000};
    auto forest = s.Group(Mode::Match, {day, night}, {inner});
    auto cave = s.Group(Mode::Queue, {s.Part(32)});
    s.rows.back().repeat.infinite = 1;
    auto root = s.Group(Mode::Match, {forest, cave}, {Switch(ExitAt::NextBar)});
    TreePlan p;
    ASSERT_EQ(VN_OK, LocateAt(s.Read(), s.Start(root), {}, p));
    ASSERT_FALSE(p.leaves.empty());
    EXPECT_TRUE(p.leaves[0].gains.empty());
    ASSERT_EQ(VN_OK, Set(s, p, 1, 1, 22.5));
    ASSERT_EQ(At(24), p.changes.back().sync);
    ASSERT_EQ(1u, p.changes.back().locked.size());
    const auto source = p.changes.back().locked[0];
    const auto count = p.changes.size();
    ASSERT_EQ(VN_OK, Set(s, p, 0, 1, 23));
    EXPECT_EQ(count, p.changes.size());
    ASSERT_EQ(VN_OK, Set(s, p, 1, 0, 23.25));
    const auto& change = p.changes.back();
    EXPECT_EQ(source, change.attempt.op.owner);
    EXPECT_EQ(At(23.5), change.sync);
    EXPECT_EQ(At(23.5), change.targetPosition);
    EXPECT_EQ(At(24.5), change.sourceEnd);
    auto leaf = std::find_if(p.leaves.begin(), p.leaves.end(), [](const auto& l) {
        return l.need.leaf.sound.low == 2;
    });
    ASSERT_NE(leaf, p.leaves.end());
    EXPECT_EQ(At(23.5), leaf->need.source.sourceStartFrame);
}

TEST(MusicPlan, Case15SilenceKeepsParentClockAndExitDoesNotRestartStem) {
    Score s;
    auto low = s.Lane(s.Sound(18), 0, 18, 0, true);
    auto high = s.Lane(s.Sound(18), 0, 18, 0, true);
    auto solo = s.Group(Mode::Match, {low, high});
    auto root = s.Section(16, {solo}, 0, 2);
    TreePlan p;
    ASSERT_EQ(VN_OK, LocateAt(s.Read(), s.Start(root), {}, p));
    ASSERT_EQ(VN_OK, Set(s, p, 0, 1, 4.75));
    EXPECT_EQ(At(5), p.changes.back().sync);
    EXPECT_EQ(At(5), p.leaves.back().need.source.sourceStartFrame);
    ASSERT_EQ(VN_OK, Set(s, p, 0, 9, 9.75));
    EXPECT_EQ(At(10), p.changes.back().sync);
    EXPECT_EQ(EndpointKind::None, p.changes.back().to.kind);
    ASSERT_EQ(VN_OK, Set(s, p, 0, 0, 13.75));
    EXPECT_EQ(At(14), p.changes.back().sync);
    EXPECT_EQ(EndpointKind::None, p.changes.back().from.kind);
    EXPECT_EQ(At(14), p.leaves.back().need.source.sourceStartFrame);
    const auto count = p.leaves.size();
    ASSERT_EQ(VN_OK, Set(s, p, 0, 1, 15.8));
    EXPECT_EQ(At(16), p.changes.back().sync);
    EXPECT_EQ(Reason::SegmentEnded, p.changes.back().enterReason);
    EXPECT_EQ(0u, p.changes.back().target);
    EXPECT_EQ(count, p.leaves.size());
    EXPECT_EQ(At(18), p.leaves.back().need.required.last);
}

TEST(MusicPlan, Case5LateMediaKeepsTheOriginalSyncOnlyForAnElasticPickup) {
    for (auto policy : {Late::Postpone, Late::StayOnTime}) {
        Score s;
        auto explore = s.Part(32);
        auto battle = s.Part(16, 0.5);
        auto rule = Switch(ExitAt::NextBar, EnterAt::EntryPoint, 0, 1);
        rule.fadeOut = {1, absent, Ns(-0.5), 500000000};
        rule.whenLate = policy;
        auto root = s.Group(Mode::Match, {explore, battle}, {rule, Rule{}});
        TreePlan p;
        ASSERT_EQ(VN_OK, LocateAt(s.Read(), s.Start(root), {}, p));
        ASSERT_EQ(VN_OK, Set(s, p, 0, 1, 4.5));
        const auto attempt = p.leaves.back().need.attempt;
        MediaDeadline deadline;
        ASSERT_EQ(VN_OK, CheckMediaDeadline(p, attempt, deadline, p.leaves.back().need.leaf.id));
        EXPECT_EQ(At(5.5), deadline.firstRequired);
        EXPECT_EQ(At(5.5), deadline.decisionBy);
        EXPECT_EQ(At(32), deadline.sourceLimit);
        EXPECT_TRUE(deadline.canDefer);
        ASSERT_EQ(VN_OK, DeferUntil(s.Read(), p, attempt, At(5.75), {At(5.25), At(6)}, {}, p));
        ASSERT_EQ(2u, p.leaves.size());
        const auto& change = p.changes.back();
        const bool elastic = policy == Late::StayOnTime;
        EXPECT_EQ(elastic ? Reason::Elastic : Reason::LateMedia, change.timingReason);
        EXPECT_EQ(attempt.op, change.attempt.op);
        EXPECT_NE(attempt.attempt, change.attempt.attempt);
        EXPECT_EQ(At(elastic ? 6 : 8), change.sync);
        EXPECT_EQ(At(elastic ? 5.75 : 7.5), p.leaves[1].need.required.first);
        // The source fade retains its full half second even when it starts late.
        EXPECT_EQ(At(elastic ? 6.25 : 8), p.leaves[0].need.required.last);
        EXPECT_EQ(At(elastic ? .25 : 0), p.leaves[1].need.source.sourceStartFrame);
    }
}

TEST(MusicPlan, LongRunningQueueKeepsOnlyAudibleTailAndSuccessors) {
    Score s;
    auto queue = s.Group(Mode::Queue, {s.Part(1, 0.125, 0.25)});
    s.rows[0].repeat.infinite = 1;
    TreePlan p;
    auto request = s.Start(queue, 0.25);
    request.service.instances = 20;
    request.service.leaves = 5;
    ASSERT_EQ(VN_OK, LocateAt(s.Read(), request, {}, p));
    for (U64 second = 1; second <= 4096; ++second) {
        Service service{second * hz, second * hz + hz / 4, forever, 20, 5};
        ASSERT_EQ(VN_OK, Advance(s.Read(), p, service, {}, p)) << second;
        ASSERT_LE(p.instances.size(), 13u);
        ASSERT_LE(p.leaves.size(), 4u);
        ASSERT_LE(p.changes.size(), 5u);
        ASSERT_LE(p.events.size(), 32u);
        ASSERT_FALSE(p.leaves.empty());
        ASSERT_EQ((second + 1) * hz, p.leaves.back().need.required.first);
    }
    EXPECT_EQ(At(4096.375), p.nextBoundary);
}

TEST(MusicPlan, HalfOpenPreparationIncludesBoundaryOnlyInNextService) {
    auto plan = DrawPlan(11, 0, 31);
    SelectionHistory history;
    plan.origin.service.through = 100;
    ASSERT_EQ(VN_OK, ReserveSelections(plan, history));
    EXPECT_TRUE(history.pending.empty());
    plan.origin.service.through++;
    ASSERT_EQ(VN_OK, ReserveSelections(plan, history));
    EXPECT_EQ(1u, history.pending.size());
}

TEST(MusicPlan, Case1MainPickupAndTailsOccupyIndependentWindows) {
    Score s;
    auto queue = s.Group(Mode::Queue, {s.Part(8, 0, 1.5), s.Part(32, 0.5, 2)});
    s.rows[1].repeat.infinite = 1;
    TreePlan p;
    ASSERT_EQ(VN_OK, LocateAt(s.Read(), s.Start(queue, 41), {}, p));
    ASSERT_GE(p.leaves.size(), 3u);
    EXPECT_EQ((MixWindow{0, At(9.5)}), p.leaves[0].need.required);
    EXPECT_EQ((MixWindow{At(7.5), At(42)}), p.leaves[1].need.required);
    EXPECT_EQ((MixWindow{At(39.5), At(74)}), p.leaves[2].need.required);
    EXPECT_NE(p.leaves[1].need.instance, p.leaves[2].need.instance);
    ASSERT_GE(p.changes.size(), 3u);
    EXPECT_EQ(At(8), p.changes[1].sync);
    EXPECT_EQ(At(40), p.changes[2].sync);
    auto seek = s.Start(queue);
    seek.mode = StartMode::Position;
    seek.position = At(39.75);
    ASSERT_EQ(VN_OK, LocateAt(s.Read(), seek, {}, p));
    ASSERT_GE(p.leaves.size(), 2u);
    EXPECT_EQ(At(32.25), p.leaves[0].need.source.sourceStartFrame);
    EXPECT_EQ(At(0.25), p.leaves[1].need.source.sourceStartFrame);
}

TEST(MusicPlan, Case2QueueLoopsAndDrawHistoryCountRowsNotRepeats) {
    Score s;
    auto root = s.Group(Mode::Queue, {s.Part(16, 0.5), s.Part(16, 0.5)});
    auto& config = s.containers[0];
    config.queueLoop = {2, 0};
    TreePlan p;
    ASSERT_EQ(VN_OK, LocateAt(s.Read(), s.Start(root, 55), {}, p));
    ASSERT_EQ(4u, p.leaves.size());
    for (U64 n = 0; n < 4; ++n) {
        EXPECT_EQ(n * At(16), p.leaves[n].need.required.first);
        EXPECT_EQ(n % 2 + 1, p.leaves[n].need.leaf.sound.low);
    }
    EXPECT_EQ(At(64.5), p.instances.front().window.last);
    config.order = Order::Random;
    config.discipline = harken::RandomDisciplineV1::Rotation;
    config.avoidLastN = 1;
    s.rows[0].repeat = s.rows[1].repeat = {2, 0};
    ASSERT_EQ(VN_OK, LocateAt(s.Read(), s.Start(root, 130), {}, p));
    ASSERT_EQ(8u, p.leaves.size());
    ASSERT_EQ(4u, p.selections.size());
    SelectionHistory h;
    ASSERT_EQ(VN_OK, ReserveSelections(p, h));
    EXPECT_TRUE(h.committed.empty());
    for (std::size_t k = 0; k < 4; ++k) {
        EXPECT_EQ(p.leaves[2 * k].need.leaf.sound, p.leaves[2 * k + 1].need.leaf.sound);
        if (k) EXPECT_NE(p.selections[k].row, p.selections[k - 1].row);
    }
    for (const auto& e : p.events) if (e.kind == EventKind::Start)
        ASSERT_EQ(VN_OK, ApplyReceipt(p, {e, e.frame}, h));
    ASSERT_EQ(1u, h.committed.size());
    EXPECT_EQ(4u, h.committed[0].draws);
}

TEST(MusicPlan, SingleRepeatsConsumeOneSelectionPerActivation) {
    for (const bool random : {false, true}) {
        Score s;
        const auto root = s.Group(Mode::Single, {s.Part(1, .25, .5), s.Part(1, .25, .5)});
        auto& config = s.containers.front();
        if (random) {
            config.order = Order::Random;
            config.discipline = harken::RandomDisciplineV1::Rotation;
            config.avoidLastN = 1;
        }
        s.rows[0].repeat = s.rows[1].repeat = {3, 0};
        SelectionHistory history;
        U32 first = absent;
        for (U32 play = 0; play < 2; ++play) {
            TreePlan p;
            ASSERT_EQ(VN_OK, LocateAt(s.Read(), s.Start(root, 5), history, p));
            ASSERT_EQ(1u, p.selections.size());
            const auto row = p.selections.front().row;
            if (play) EXPECT_NE(first, row);
            else first = row;
            ASSERT_EQ(3u, p.leaves.size());
            for (U32 n = 0; n < 3; ++n) {
                EXPECT_EQ(row + 1, p.leaves[n].need.leaf.sound.low);
                EXPECT_EQ((MixWindow{At(n), At(n + 1.75)}), p.leaves[n].need.required);
                if (n) EXPECT_NE(p.leaves[n - 1].need.instance, p.leaves[n].need.instance);
            }
            EXPECT_EQ(At(3.25), p.instances.front().exit);
            EXPECT_EQ(At(3.75), p.instances.front().window.last);
            ASSERT_EQ(VN_OK, ReserveSelections(p, history));
            for (const auto& event : p.events) if (event.kind == EventKind::Start)
                ASSERT_EQ(VN_OK, ApplyReceipt(p, {event, event.frame}, history));
            ASSERT_EQ(1u, history.committed.size());
            EXPECT_EQ(play + 1, history.committed.front().draws);
        }
    }
}

TEST(MusicPlan, SingleSeekSkipsWholeRepeatsWithoutConsumingAnotherRow) {
    Score s;
    const auto root = s.Group(Mode::Single, {s.Part(1), s.Part(2)});
    s.rows.front().repeat = {1000000, 0};
    auto request = s.Start(root, 5);
    request.mode = StartMode::Position;
    request.position = At(999998.25);
    request.service.work = 100;
    TreePlan p;
    ASSERT_EQ(VN_OK, LocateAt(s.Read(), request, {}, p));
    ASSERT_EQ(2u, p.leaves.size());
    EXPECT_EQ(At(.25), p.leaves[0].need.source.sourceStartFrame);
    EXPECT_EQ(At(.75), p.leaves[1].need.required.first);
    EXPECT_EQ(At(1.75), p.instances.front().exit);
    ASSERT_EQ(1u, p.selections.size());
    EXPECT_EQ(1u, p.selections.front().proposed.cursor);
}

TEST(MusicPlan, SingleSeekKeepsTheNextPickupAfterSkippingManyBodies) {
    Score s;
    const auto root = s.Group(Mode::Single, {s.Part(1, .5, .5)});
    s.rows.front().repeat = {0, 1};
    auto request = s.Start(root, .125);
    request.mode = StartMode::Position;
    request.position = At(1000000.75);
    request.service.work = 100;
    TreePlan p;
    ASSERT_EQ(VN_OK, LocateAt(s.Read(), request, {}, p));
    ASSERT_FALSE(p.moreWork);
    ASSERT_EQ(2u, p.leaves.size());
    EXPECT_EQ(At(1.25), p.leaves[0].need.source.sourceStartFrame);
    EXPECT_EQ(At(.25), p.leaves[1].need.source.sourceStartFrame);
    EXPECT_EQ(1u, p.selections.size());
}

TEST(MusicPlan, InfiniteSingleInAClipStopsAtTheClipBoundary) {
    Score s;
    const auto single = s.Group(Mode::Single, {s.Sound(1), s.Sound(2)});
    s.rows.front().repeat = {0, 1};
    const auto track = s.Lane(single, .5, 2.25, 4, false);
    TreePlan p;
    ASSERT_EQ(VN_OK, LocateAt(s.Read(), s.Start(track, 5), {}, p));
    ASSERT_EQ(3u, p.leaves.size());
    EXPECT_EQ((MixWindow{At(2.5), At(2.75)}), p.leaves.back().need.required);
    EXPECT_EQ(At(4), p.instances.front().exit);
    EXPECT_EQ(1u, p.selections.size());
}

TEST(MusicPlan, RepeatingSingleRestartsItsChildAndLetsTheOuterQueueAdvance) {
    Score s;
    const auto inner = s.Group(Mode::Single, {s.Sound(1), s.Sound(2)});
    const auto single = s.Group(Mode::Single, {inner, s.Sound(8)});
    s.rows[2].repeat = {2, 0};
    const auto queue = s.Group(Mode::Queue, {single, s.Sound(1)});
    TreePlan p;
    ASSERT_EQ(VN_OK, LocateAt(s.Read(), s.Start(queue, 5), {}, p));
    ASSERT_EQ(3u, p.leaves.size());
    EXPECT_EQ(1u, p.leaves[0].need.leaf.sound.low);
    EXPECT_EQ(2u, p.leaves[1].need.leaf.sound.low);
    EXPECT_EQ(4u, p.leaves[2].need.leaf.sound.low);
    EXPECT_EQ(At(3), p.leaves[2].need.required.first);
    EXPECT_EQ(At(4), p.instances.front().exit);
    EXPECT_EQ(3u, p.selections.size());
}

TEST(MusicPlan, Case3TrackPickupAndReleaseAfterUnmarkedSounds) {
    Score s;
    auto reveal = s.Lane(s.Sound(2.8), -0.3, 2.8, 2.5, false);
    s.bounds[0].exit = Ns(1);
    auto queue = s.Group(Mode::Queue, {s.Sound(0.4), s.Sound(1.8), reveal});
    TreePlan p;
    ASSERT_EQ(VN_OK, LocateAt(s.Read(), s.Start(queue, 5), {}, p));
    ASSERT_EQ(3u, p.leaves.size());
    EXPECT_EQ(At(0.4), p.leaves[1].need.required.first);
    EXPECT_EQ(At(1.9), p.leaves[2].need.required.first);
    EXPECT_EQ(At(2.2), p.changes[2].sync);
    EXPECT_EQ(At(3.2), p.instances.front().exit);
    EXPECT_EQ(At(4.7), p.instances.front().window.last);
}

TEST(MusicPlan, Case4EmptyRowsSkipInfiniteRepeatButLiveSilenceRemains) {
    for (auto response : {Response::Fixed, Response::Live}) {
        Score s;
        auto region = s.Group(Mode::Match, {s.Sound(5)}, {}, response);
        s.values[0] = 7;
        auto queue = s.Group(Mode::Queue, {s.Sound(2), region, s.Sound(3)});
        s.rows[2].repeat.infinite = 1;
        TreePlan p;
        ASSERT_EQ(VN_OK, LocateAt(s.Read(), s.Start(queue, 8), {}, p));
        const bool fixed = response == Response::Fixed;
        EXPECT_EQ(fixed ? At(5) : forever, p.instances.front().window.last);
        ASSERT_EQ(fixed ? 2u : 1u, p.leaves.size());
        if (fixed) {
            EXPECT_EQ(At(2), p.leaves[1].need.required.first);
            EXPECT_EQ(2u, p.changes[1].to.childOrdinal);
            auto empty = s.Group(Mode::Queue, {region});
            s.containers.back().queueLoop.infinite = 1;
            ASSERT_EQ(VN_OK, LocateAt(s.Read(), s.Start(empty, 8), {}, p));
            EXPECT_TRUE(p.leaves.empty());
            EXPECT_EQ(0u, p.instances.front().window.last);
        }
    }
}

TEST(MusicPlan, BlendDistinguishesRunningSilentMemberFromNewRegion) {
    for (U32 kind : {0u, 1u, 2u}) {
        Score s;
        auto root = s.Group(Mode::Blend, {s.Sound(10), s.Sound(10)}, {},
                            kind == 1 ? Response::Fixed : Response::Live);
        if (kind) s.containers[0].blendPlay = BlendPlay::ByRegion;
        TreePlan p;
        ASSERT_EQ(VN_OK, LocateAt(s.Read(), s.Start(root), {}, p));
        ASSERT_EQ(kind ? 1u : 2u, p.leaves.size());
        ASSERT_EQ(VN_OK, Set(s, p, 0, 1, 3));
        EXPECT_FLOAT_EQ(kind == 1 ? 1.f : 0.f, EvaluateGain(p.leaves[0], At(3)));
        if (kind == 1) {
            ASSERT_EQ(1u, p.leaves.size());
        } else {
            ASSERT_EQ(2u, p.leaves.size());
            EXPECT_FLOAT_EQ(1.0f, EvaluateGain(p.leaves[1], At(3)));
            EXPECT_EQ(kind ? At(3) : 0u, p.leaves[1].need.required.first);
        }
        ASSERT_EQ(VN_OK, Set(s, p, 0, 0, 5));
        const auto first = std::find_if(p.leaves.begin(), p.leaves.end(), [](const auto& leaf) {
            return leaf.need.leaf.sound.low == 1;
        });
        ASSERT_NE(first, p.leaves.end());
        EXPECT_EQ(kind == 2 ? At(5) : 0u, first->need.required.first);
        EXPECT_FLOAT_EQ(1.0f, EvaluateGain(*first, At(5)));
    }
}

TEST(MusicPlan, Case12WholeQueueAndOnlyCurrentSectionHaveDifferentExits) {
    for (U32 variant : {0u, 1u, 2u, 3u, 4u}) {
        Score s;
        auto song = s.Group(Mode::Queue, {s.Part(8, 0, 2), s.Part(8, 0, 2), s.Part(8, 0, 2)});
        auto show = Switch(variant > 1 ? ExitAt::NextBeat : ExitAt::ExitPoint);
        if (variant == 3) show.postExit = 0;
        if (variant == 4) show.fadeOut = {1, absent, 0, 400000000};
        auto root = s.Group(variant ? Mode::Match : Mode::Queue, {song, s.Part(8)}, {show});
        TreePlan p;
        ASSERT_EQ(VN_OK, LocateAt(s.Read(), s.Start(root, 25), {}, p));
        if (variant) ASSERT_EQ(VN_OK, Set(s, p, 0, 1, variant == 1 ? 11.3 : 9.2));
        EXPECT_EQ(At(variant == 0 ? 24 : variant == 1 ? 16 : 9.5), p.leaves.back().need.required.first);
        if (!variant) {
            ASSERT_EQ(4u, p.leaves.size());
            EXPECT_EQ(At(26), p.leaves[2].need.required.last);
        } else if (variant == 1) {
            ASSERT_EQ(2u, p.leaves.size());
            EXPECT_EQ(At(18), p.leaves[0].need.required.last);
            EXPECT_EQ(2u, p.leaves[0].need.leaf.sound.low);
        } else {
            ASSERT_EQ(3u, p.leaves.size());
            EXPECT_EQ(At(variant == 2 ? 10 : variant == 3 ? 9.5 : 9.9), p.leaves[0].need.required.last);
            EXPECT_EQ(At(variant == 4 ? 9.9 : 9.5), p.leaves[1].need.required.last);
        }
    }
}

TEST(MusicPlan, Case4FutureFixedCanAcquireOrLoseAnEntireRow) {
    for (bool initiallyEmpty : {true, false}) {
        Score s;
        auto match = s.Group(Mode::Match, {s.Part(3)}, {}, Response::Fixed);
        s.values[0] = initiallyEmpty ? 1 : 0;
        auto root = s.Group(Mode::Queue, {s.Part(2), match, s.Part(8, .5)});
        auto start = s.Start(root);
        TreePlan p;
        ASSERT_EQ(VN_OK, LocateAt(s.Read(), start, {}, p));
        const auto id = p.leaves[0].need.leaf.id;
        ASSERT_EQ(VN_OK, Set(s, p, 0, initiallyEmpty ? 0 : 1, .75));
        ASSERT_GE(p.leaves.size(), 2u);
        EXPECT_EQ(id, p.leaves[0].need.leaf.id);
        EXPECT_EQ(initiallyEmpty ? 1u : 3u, p.leaves[1].need.leaf.sound.low);
        EXPECT_EQ(At(initiallyEmpty ? 2 : 1.5), p.leaves[1].need.required.first);
    }
}

TEST(MusicPlan, NestOuterQueueOwnsInnerLeaveThroughTransparentContainers) {
    for (const auto wrapper : {Mode::Queue, Mode::Single, Mode::Match}) {
        Score s;
        Rule stop{};
        stop.to = {EndpointKind::None};
        stop.postExit = 0;
        auto inner = s.Group(Mode::Queue, {s.Part(2, 0, 1)}, {stop, Rule{}});
        auto song = wrapper == Mode::Queue ? inner :
            s.Group(wrapper, {inner}, {}, Response::Fixed);
        auto root = s.Group(Mode::Queue, {song, s.Part(2)});
        TreePlan p;
        ASSERT_EQ(VN_OK, LocateAt(s.Read(), s.Start(song, 5), {}, p));
        ASSERT_EQ(1u, p.leaves.size());
        EXPECT_EQ(At(2), p.leaves[0].need.required.last);
        ASSERT_EQ(VN_OK, LocateAt(s.Read(), s.Start(root, 5), {}, p));
        ASSERT_EQ(2u, p.leaves.size());
        EXPECT_EQ(At(3), p.leaves[0].need.required.last);
        EXPECT_EQ(At(2), p.leaves[1].need.required.first);
    }
}

TEST(MusicPlan, NestEarlierTailCanOutlastLastRow) {
    Score s;
    const auto root = s.Group(Mode::Queue, {s.Part(1, 0, 3), s.Part(1)});
    TreePlan p;
    ASSERT_EQ(VN_OK, LocateAt(s.Read(), s.Start(root, 5), {}, p));
    ASSERT_EQ(2u, p.leaves.size());
    EXPECT_EQ(At(4), p.leaves[0].need.required.last);
    EXPECT_EQ(At(2), p.leaves[1].need.required.last);
    EXPECT_EQ(At(4), p.instances[0].window.last);
    EXPECT_EQ(At(2), p.instances[0].exit);
}

TEST(MusicPlan, NestQueueInsideFixedBlendResumesToLastChildTail) {
    for (const auto horizon : {1., 10.}) {
        Score s;
        auto q = s.Group(Mode::Queue, {s.Sound(2), s.Sound(2), s.Part(2, 0, 1)}, {}, Response::Fixed);
        auto blend = s.Group(Mode::Blend, {q}, {}, Response::Fixed);
        auto root = s.Group(Mode::Queue, {blend, s.Sound(1)}, {}, Response::Fixed);
        TreePlan p;
        ASSERT_EQ(VN_OK, LocateAt(s.Read(), s.Start(root, horizon), {}, p));
        if (horizon < 7) ASSERT_EQ(VN_OK, Advance(s.Read(), p, {At(1), At(8.1)}, {}, p));
        ASSERT_FALSE(p.leaves.empty());
        EXPECT_EQ(At(7), p.leaves.back().need.required.first);
        EXPECT_EQ(At(8), p.instances[0].exit);
        EXPECT_EQ(At(8), p.instances[0].window.last);
    }
}

TEST(MusicPlan, BlendExitWaitsForAllMembersAcrossPreparationWindows) {
    for (const auto horizon : {.1, 10.}) for (double parallel : {1., 8., 0., -1.}) {
        SCOPED_TRACE(::testing::Message() << horizon << "/" << parallel);
        Score s;
        const auto list = s.Group(Mode::Queue, {s.Sound(2), s.Sound(2), s.Part(2, 0, 1)}, {}, Response::Fixed);
        auto sibling = s.Sound(parallel > 0 ? parallel : 1.);
        if (!parallel) s.loops.back() = {0, 1};
        if (parallel < 0) {
            sibling = s.Group(Mode::Queue, {sibling}, {}, Response::Fixed);
            s.rows.back().repeat = {0, 1};
            sibling = s.Group(Mode::Queue, {sibling}, {}, Response::Fixed);
        }
        const auto blend = s.Group(Mode::Blend, {list, sibling}, {}, Response::Fixed);
        const auto target = s.Part(4, .5);
        const auto root = s.Group(Mode::Match, {blend, target});
        TreePlan p;
        ASSERT_EQ(VN_OK, LocateAt(s.Read(), s.Start(root, horizon), {}, p));
        ASSERT_EQ(VN_OK, Set(s, p, 1, 1, .25));
        const auto handoff = std::find_if(p.changes.begin(), p.changes.end(), [&](const auto& c) {
            return c.attempt.op.owner == p.instances.front().id && c.source && c.stage != ChangeStage::Cancelled;
        });
        ASSERT_NE(p.changes.end(), handoff);
        const auto sync = parallel > 0 ? At(std::max(7., parallel)) : At(.75);
        EXPECT_EQ(parallel > 0 ? ExitAt::ExitPoint : ExitAt::Immediate, handoff->actualExit);
        EXPECT_EQ(parallel > 0 ? Reason::None : Reason::NoExit, handoff->exitReason);
        EXPECT_EQ(sync, handoff->sync);
        EXPECT_EQ(sync - At(.5), handoff->lock);
        const auto incoming = std::find_if(p.leaves.begin(), p.leaves.end(), [](const auto& leaf) {
            return leaf.need.leaf.sound.low == 5;
        });
        ASSERT_NE(p.leaves.end(), incoming);
        EXPECT_EQ(sync - At(.5), incoming->need.required.first);
        EXPECT_EQ(0u, incoming->need.source.sourceStartFrame);
    }
}

TEST(MusicPlan, BlendExitSeesOnlyReachableInfiniteRepeatsWithABody) {
    for (const auto horizon : {.1, 10.}) for (const bool empty : {false, true}) {
        SCOPED_TRACE(::testing::Message() << horizon << "/" << empty);
        Score s;
        const auto fixed = s.Group(Mode::Match, {s.Sound(1)}, {}, Response::Fixed);
        const auto list = s.Group(Mode::Queue, {s.Sound(1), s.Sound(1), fixed, s.Sound(1)}, {}, Response::Fixed);
        s.rows[1].repeat.total = 3;
        s.rows[3].repeat = {0, 1};
        const auto blend = s.Group(Mode::Blend, {list}, {}, Response::Fixed);
        const auto root = s.Group(Mode::Match, {blend, s.Part(4, .5)});
        s.values[0] = empty ? 1 : 0;
        TreePlan p;
        ASSERT_EQ(VN_OK, LocateAt(s.Read(), s.Start(root, horizon), {}, p));
        ASSERT_EQ(VN_OK, Set(s, p, 2, 1, .25));
        if (empty) ASSERT_EQ(VN_OK, Advance(s.Read(), p, {At(.5), At(6)}, {}, p));
        const auto change = std::find_if(p.changes.begin(), p.changes.end(), [&](const auto& c) {
            return c.attempt.op.owner == p.instances.front().id && c.source;
        });
        ASSERT_NE(p.changes.end(), change);
        EXPECT_EQ(empty ? Reason::None : Reason::NoExit, change->exitReason);
        EXPECT_EQ(empty ? At(5) : At(.75), change->sync);
        EXPECT_EQ(empty ? At(4.5) : At(.25), change->lock);
    }
}

TEST(MusicPlan, BlendChecksInfiniteRowsAcrossQueuePassesWithoutExpandingRepeats) {
    for (const bool wraps : {false, true}) {
        Score s;
        const auto list = s.Group(Mode::Queue, {s.Sound(1), s.Sound(1)}, {}, Response::Fixed);
        s.containers.front().initialCursor = 1;
        s.containers.front().queueLoop.total = wraps ? 2 : 1;
        s.rows.front().repeat = {0, 1};
        s.rows.back().repeat.total = 1'000'000;
        const auto blend = s.Group(Mode::Blend, {list}, {}, Response::Fixed);
        const auto root = s.Group(Mode::Match, {blend, s.Part(4, .5)});
        TreePlan p;
        ASSERT_EQ(VN_OK, LocateAt(s.Read(), s.Start(root, .1), {}, p));
        Played(p, .25);
        s.values[1] = 1;
        Service service{At(.25), At(.35), 64, 16, 8};
        ASSERT_EQ(VN_OK, Reconcile(s.Read(), p, {service, service.now, service.now}, {}, p));
        ASSERT_FALSE(p.changes.empty());
        EXPECT_EQ(wraps ? Reason::NoExit : Reason::None, p.changes.back().exitReason);
        if (wraps) EXPECT_EQ(At(.75), p.changes.back().sync);
        else EXPECT_GE(p.changes.back().sync, At(1'000'000));
        EXPECT_LT(s.soundReads, 16u);
    }
}

TEST(MusicPlan, DiscoveredInfiniteMemberEndsTheWaitDespiteAnUnfinishedParallelQueue) {
    Score s;
    const auto first = s.Group(Mode::Queue, {s.Sound(1), s.Sound(1)}, {}, Response::Fixed);
    s.rows.front().repeat.total = 3;
    s.loops.back() = {0, 1};
    const auto second = s.Group(Mode::Queue, {s.Sound(1)}, {}, Response::Fixed);
    s.rows.back().repeat.total = 100;
    const auto blend = s.Group(Mode::Blend, {first, second}, {}, Response::Fixed);
    const auto root = s.Group(Mode::Match, {blend, s.Part(4, .5)});
    TreePlan p;
    ASSERT_EQ(VN_OK, LocateAt(s.Read(), s.Start(root, .1), {}, p));
    ASSERT_EQ(VN_OK, Set(s, p, 1, 1, .25));
    ASSERT_EQ(VN_OK, Advance(s.Read(), p, {At(.5), At(4)}, {}, p));
    const auto change = std::find_if(p.changes.begin(), p.changes.end(), [&](const auto& c) {
        return c.attempt.op.owner == p.instances.front().id && c.source;
    });
    ASSERT_NE(p.changes.end(), change);
    EXPECT_EQ(Reason::NoExit, change->exitReason);
    EXPECT_EQ(At(.5), change->lock);
    EXPECT_EQ(At(1), change->sync);
}

TEST(MusicPlan, DeferredBlendKeepsTheOriginalHandoffAcrossLongListsAndWithdrawal) {
    for (const bool cancel : {false, true}) {
        Score s;
        const auto queue = s.Group(Mode::Queue, {s.Sound(1)}, {}, Response::Fixed);
        s.rows.back().repeat.total = cancel ? 1'000'000 : 12;
        const auto blend = s.Group(Mode::Blend, {queue}, {}, Response::Fixed);
        const auto inner = s.Group(Mode::Match, {blend, s.Sound(4)}, {Switch(ExitAt::Immediate)});
        auto rule = Switch(ExitAt::ExitPoint, EnterAt::EntryPoint, 0, 1);
        rule.fadeOut = {1, absent, Ns(-3.), 3'000'000'000};
        if (cancel) rule.fadeIn = {1, absent, Ns(-30.), 2'000'000'000};
        const auto root = s.Group(Mode::Match, {inner, s.Part(8, 4)}, {rule, Rule{}});
        auto request = s.Start(root, .1);
        request.service.instances = 24;
        request.service.leaves = 12;
        TreePlan p;
        ASSERT_EQ(VN_OK, LocateAt(s.Read(), request, {}, p));
        auto write = [&](unsigned axis, float value, double now) {
            Played(p, now);
            s.values[axis] = value;
            auto service = request.service;
            service.now = At(now);
            service.through = At(now + .1);
            return Reconcile(s.Read(), p, {service, service.now, service.now}, {}, p);
        };
        ASSERT_EQ(VN_OK, write(2, 1, .25));
        if (cancel) {
            for (unsigned step = 0; step < 20; ++step)
                ASSERT_EQ(VN_OK, write(2, step % 2, .26 + step * .01));
        }
        ASSERT_EQ(VN_OK, write(1, 1, .5));
        EXPECT_TRUE(std::all_of(p.leaves.begin(), p.leaves.end(), [](const auto& l) {
            return l.need.leaf.sound.low == 1;
        }));
        if (cancel) {
            ASSERT_EQ(VN_OK, write(2, 0, .75));
            ASSERT_FALSE(p.leaves.empty());
            EXPECT_EQ(2u, p.leaves.back().need.leaf.sound.low);
            EXPECT_EQ(At(.75), p.leaves.back().need.required.first);
            continue;
        }
        Score revised = s;
        revised.revision = 2;
        revised.rules[1].exitAt = ExitAt::Immediate;
        revised.rules[1].fadeOut = {};
        auto service = request.service;
        for (unsigned step = 5; step <= 65; ++step) {
            service.now = At(step / 8.);
            service.through = service.now + At(.25);
            if (service.through <= p.nextBoundary) continue;
            Played(p, step / 8.);
            ASSERT_EQ(VN_OK, Advance(revised.Read(), p, service, {}, p));
        }
        const auto handoff = std::find_if(p.changes.begin(), p.changes.end(), [&](const auto& c) {
            return c.attempt.op.owner == p.instances.front().id && c.source && c.stage != ChangeStage::Cancelled;
        });
        ASSERT_NE(p.changes.end(), handoff);
        EXPECT_EQ(At(.25), handoff->due);
        EXPECT_EQ(1u, handoff->attempt.ruleRevision);
        EXPECT_EQ(2u, handoff->attempt.contentRevision);
        EXPECT_EQ(At(12), handoff->sync);
        EXPECT_EQ(At(8), handoff->lock);
        ASSERT_FALSE(p.leaves.empty());
        EXPECT_EQ(3u, p.leaves.back().need.leaf.sound.low);
        EXPECT_EQ(At(8), p.leaves.back().need.required.first);
        EXPECT_EQ(0u, p.leaves.back().need.source.sourceStartFrame);
        const auto old = std::find_if(p.leaves.begin(), p.leaves.end(), [](const auto& leaf) {
            return leaf.need.leaf.sound.low == 1 && leaf.need.required.Contains(At(10.5));
        });
        ASSERT_NE(p.leaves.end(), old);
        EXPECT_NEAR(.5, EvaluateGain(*old, At(10.5)), .00001);
    }
}

TEST(MusicPlan, NestStemStartRuleIsIdenticalInSectionAndInIsolation) {
    for (const bool blended : {false, true}) {
        Score s;
        Rule enter{};
        enter.from = {EndpointKind::None};
        enter.fadeIn = {1, absent, 0, 1000000000};
        auto voice = s.Lane(s.Sound(2), 0, 2, 0, true);
        auto lead = s.Group(Mode::Match, {voice}, {enter, Rule{}});
        auto stem = blended ? s.Group(Mode::Blend, {lead}) : lead;
        auto song = s.Section(2, {stem});
        for (auto item : {song, stem}) {
            if (item.kind == Kind::Container) {
                s.standalone = stem.stableId;
                s.isolated = {song.stableId, s.segments[0].ticks, s.segments[0].clock, 1};
            }
            TreePlan p;
            ASSERT_EQ(VN_OK, LocateAt(s.Read(), s.Start(item), {}, p));
            ASSERT_EQ(1u, p.leaves.size());
            EXPECT_TRUE(p.changes.empty());
            EXPECT_FLOAT_EQ(1.f, EvaluateGain(p.leaves.front(), At(.5)));
        }
    }
}

TEST(MusicPlan, NestSeekKeepsRunningInitialFadeWithoutReplayingStart) {
    for (auto kind : {Mode::Queue, Mode::Match}) {
        Score s;
        Rule enter{};
        enter.from = {EndpointKind::None};
        enter.fadeIn = {1, absent, 0, 1000000000};
        auto root = s.Group(kind, {s.Part(2)}, {enter, Rule{}});
        auto start = s.Start(root);
        TreePlan p;
        ASSERT_EQ(VN_OK, LocateAt(s.Read(), start, {}, p));
        ASSERT_EQ(1u, p.leaves.size());
        EXPECT_FLOAT_EQ(.5f, EvaluateGain(p.leaves.front(), At(.5)));
        start.mode = StartMode::Position;
        start.position = At(.5);
        ASSERT_EQ(VN_OK, LocateAt(s.Read(), start, {}, p));
        ASSERT_EQ(1u, p.leaves.size());
        EXPECT_FLOAT_EQ(.5f, EvaluateGain(p.leaves.front(), 0));
        for (const auto& change : p.changes) EXPECT_GT(change.sync, 0u);
    }
}

TEST(MusicPlan, NestRepeatFadeIsIndependentFromDepartingPostExitTail) {
    for (const auto post : {0u, 1u}) {
        Score s;
        auto day = s.Group(Mode::Queue, {s.Part(2, 0, .125)});
        s.rows.back().repeat = {0, 1};
        auto rule = Switch(ExitAt::NextBeat, EnterAt::EntryPoint, 0, 1);
        rule.postExit = post;
        rule.fadeOut = {1, absent, 0, 500000000};
        auto root = s.Group(Mode::Match, {day, s.Part(4)}, {rule, Rule{}});
        TreePlan p;
        ASSERT_EQ(VN_OK, LocateAt(s.Read(), s.Start(root), {}, p));
        ASSERT_EQ(VN_OK, Set(s, p, 0, 1, 1.9));
        const auto& transition = p.changes.back();
        EXPECT_EQ(At(2.5), transition.sourceEnd);
        const auto next = std::find_if(p.leaves.begin(), p.leaves.end(), [](const auto& leaf) {
            return leaf.need.leaf.sound.low == 1 && leaf.need.required.first == At(2);
        });
        ASSERT_NE(next, p.leaves.end());
        EXPECT_FLOAT_EQ(.5f, EvaluateGain(*next, At(2.25)));
        EXPECT_EQ(At(post ? 2.125 : 2), p.leaves.front().need.required.last);
    }
}

TEST(MusicPlan, NestOuterExitTracksInnerSwitchPastItsPickup) {
    for (const auto exit : {ExitAt::ExitPoint, ExitAt::NextBar}) {
        Score s;
        auto inner = s.Group(Mode::Match, {s.Part(10), s.Part(2, .5)}, {Switch(ExitAt::Immediate)});
        auto root = s.Group(Mode::Match, {inner, s.Part(4)}, {Switch(exit)});
        TreePlan p;
        ASSERT_EQ(VN_OK, LocateAt(s.Read(), s.Start(root), {}, p));
        ASSERT_EQ(VN_OK, Set(s, p, 0, 1, 1));
        ASSERT_EQ(At(1.5), p.changes.back().sync);
        ASSERT_EQ(VN_OK, Set(s, p, 1, 1, 1.25));
        EXPECT_EQ(At(3.5), p.changes.back().sync);
        EXPECT_EQ(At(3.5), p.leaves.back().need.required.first);
    }
}

TEST(MusicPlan, QueueSkippedRowsRecheckEveryAuthoredCandidateBeforeCommit) {
    for (const bool nested : {false, true}) for (const bool reordered : {false, true}) {
        SCOPED_TRACE(::testing::Message() << nested << "/" << reordered);
        Score s;
        const auto b = s.Group(Mode::Match, {s.Part(3)}, {}, Response::Fixed);
        auto c = s.Group(Mode::Match, {s.Part(4)}, {}, Response::Fixed);
        if (nested) c = s.Group(Mode::Single, {c});
        s.values = {1, 1};
        const auto root = s.Group(Mode::Queue, {s.Part(2), b, c, s.Part(8)});
        const auto rows = s.containers.back().rows.first;
        s.rows[rows + 1].repeat = {0, 1};
        if (reordered) std::swap(s.rows[rows + 1], s.rows[rows + 3]);
        TreePlan p;
        ASSERT_EQ(VN_OK, LocateAt(s.Read(), s.Start(root), {}, p));
        ASSERT_EQ(2u, p.leaves.size());
        const auto first = p.leaves.front().need.leaf.id;
        const auto old = p.leaves.back().need.leaf.id;
        ASSERT_EQ(VN_OK, Set(s, p, 1, 2, .5));
        ASSERT_EQ(old, p.leaves.back().need.leaf.id);
        ASSERT_EQ(VN_OK, Set(s, p, 1, 0, .75));
        ASSERT_GE(p.leaves.size(), 2u);
        EXPECT_EQ(first, p.leaves.front().need.leaf.id);
        EXPECT_EQ(2u, p.leaves[1].need.leaf.sound.low);
        EXPECT_EQ(At(2), p.leaves[1].need.required.first);
        ASSERT_EQ(VN_OK, Set(s, p, 0, 0, 1));
        ASSERT_GE(p.leaves.size(), 2u);
        EXPECT_EQ(1u, p.leaves[1].need.leaf.sound.low);
        EXPECT_EQ(At(2), p.leaves[1].need.required.first);
    }
}

TEST(MusicPlan, QueueSkippedFixedRegionObservesMembershipAtStart) {
    Score s;
    const auto blend = s.Group(Mode::Blend, {s.Sound(1), s.Sound(1)}, {}, Response::Fixed);
    s.containers.back().blendPlay = BlendPlay::ByRegion;
    const auto root = s.Group(Mode::Queue, {s.Part(2), blend});
    TreePlan p;
    ASSERT_EQ(VN_OK, LocateAt(s.Read(), s.Start(root), {}, p));
    ASSERT_EQ(VN_OK, Set(s, p, 0, 1, .75));
    ASSERT_EQ(2u, p.leaves.size());
    EXPECT_EQ(2u, p.leaves[1].need.leaf.sound.low);
    EXPECT_EQ(At(2), p.leaves[1].need.required.first);
    EXPECT_FLOAT_EQ(1, EvaluateGain(p.leaves[1], At(2)));
}

TEST(MusicPlan, QueueSkippedInnerReselectionMovesTheParentSuccessor) {
    for (const bool shorter : {false, true}) {
        SCOPED_TRACE(shorter);
        Score s;
        const auto b = s.Group(Mode::Match, {s.Part(2), s.Part(4)}, {}, Response::Fixed);
        const auto inner = s.Group(Mode::Queue, {s.Part(2), b});
        const auto root = s.Group(Mode::Queue, {inner, s.Part(1)});
        s.values[0] = shorter ? 1 : 0;
        TreePlan p;
        ASSERT_EQ(VN_OK, LocateAt(s.Read(), s.Start(root, 8), {}, p));
        ASSERT_EQ(3u, p.leaves.size());
        const auto first = p.leaves.front().need.leaf.id;
        ASSERT_EQ(VN_OK, Set(s, p, 0, shorter ? 0 : 1, .75));
        const double end = shorter ? 4 : 6;
        ASSERT_EQ(3u, p.leaves.size());
        EXPECT_EQ(first, p.leaves.front().need.leaf.id);
        EXPECT_EQ(shorter ? 1u : 2u, p.leaves[1].need.leaf.sound.low);
        EXPECT_EQ((MixWindow{At(2), At(end)}), p.leaves[1].need.required);
        EXPECT_EQ((MixWindow{At(end), At(end + 1)}), p.leaves[2].need.required);
        EXPECT_EQ(At(end + 1), p.instances.front().exit);
        EXPECT_EQ(At(end + 1), p.instances.front().window.last);
        ASSERT_EQ(VN_OK, Set(s, p, 0, shorter ? 1 : 0, 2.5));
        EXPECT_EQ(At(end + 1), p.instances.front().exit);
    }
}

TEST(MusicPlan, QueueDurationReopensAndClosesTheSamePlayingRow) {
    for (const bool initiallyOpen : {false, true}) for (int wrapper : {0, 1, 2, 3}) {
        SCOPED_TRACE(::testing::Message() << initiallyOpen << "/" << wrapper);
        Score s;
        const auto loop = s.Sound(1);
        s.loops.back() = {0, 1};
        const auto choice = s.Group(Mode::Match, {s.Part(2), loop}, {}, Response::Fixed);
        auto inner = s.Group(Mode::Queue, {s.Part(2), choice});
        if (wrapper == 1) inner = s.Group(Mode::Match, {inner}, {}, Response::Fixed);
        if (wrapper == 2) inner = s.Group(Mode::Blend, {inner, s.Sound(5)}, {}, Response::Fixed);
        if (wrapper == 3) inner = s.Group(Mode::Single, {inner});
        const auto tail = s.Sound(1);
        const auto root = s.Group(Mode::Queue, {inner, tail});
        s.values[0] = initiallyOpen ? 1 : 0;
        TreePlan p;
        ASSERT_EQ(VN_OK, LocateAt(s.Read(), s.Start(root, 8), {}, p));
        const auto lead = p.leaves.front().need.leaf;
        SelectionHistory history;
        ASSERT_EQ(VN_OK, ReserveSelections(p, history));
        for (const auto& event : p.events)
            if (!event.frame && (event.kind == EventKind::Start || event.kind == EventKind::Sync))
                ASSERT_EQ(VN_OK, ApplyReceipt(p, {event, event.frame}, history));
        const auto parent = p.instances.front().id;
        const double seam = wrapper == 2 ? 5 : 4;
        for (int step = 0; step < 4; ++step) {
            SCOPED_TRACE(step);
            const bool open = initiallyOpen != ((step & 1) != 0);
            if (step) {
                s.values[0] = open ? 1 : 0;
                Motive motive;
                motive.due = motive.received = At(.4 * step);
                motive.service = {motive.due, motive.due + At(.1)};
                ASSERT_EQ(VN_OK, Reconcile(s.Read(), p, motive, history, p));
            }
            ASSERT_FALSE(p.leaves.empty());
            EXPECT_EQ(lead, p.leaves.front().need.leaf);
            EXPECT_EQ(open ? forever : At(seam + 1), p.instances.front().exit);
            EXPECT_EQ(open ? forever : At(seam + 1), p.instances.front().window.last);
            const auto after = std::find_if(p.leaves.begin(), p.leaves.end(), [&](const auto& leaf) {
                return leaf.need.leaf.sound == tail.stableId;
            });
            if (open) {
                EXPECT_EQ(after, p.leaves.end());
                EXPECT_TRUE(std::none_of(p.events.begin(), p.events.end(), [&](const auto& e) {
                    return e.instance == parent && (e.kind == EventKind::End || e.kind == EventKind::HardStop);
                }));
            } else {
                ASSERT_NE(after, p.leaves.end());
                EXPECT_EQ((MixWindow{At(seam), At(seam + 1)}), after->need.required);
            }
        }
    }
}

TEST(MusicPlan, QueueDurationWaitsForDeferredDescendantsBeforeReleasingTheOuterSuccessor) {
    for (const bool fromInfinite : {true, false}) for (const bool blend : {true, false}) {
        SCOPED_TRACE(::testing::Message() << fromInfinite << "/" << blend);
        Score s;
        const auto live = s.Group(Mode::Match, {s.Sound(1)});
        const auto several = s.Group(Mode::Queue, {s.Sound(1), s.Sound(1), s.Sound(1)});
        const auto choice = s.Group(Mode::Match, {s.Part(2), live, several}, {}, Response::Fixed);
        auto inner = s.Group(Mode::Queue, {s.Part(2), choice});
        if (blend) inner = s.Group(Mode::Blend, {inner, s.Sound(3)}, {}, Response::Fixed);
        const auto tail = s.Sound(1);
        const auto root = s.Group(Mode::Queue, {inner, tail});
        s.values[1] = fromInfinite ? 1 : 0;
        TreePlan p;
        ASSERT_EQ(VN_OK, LocateAt(s.Read(), s.Start(root, 8), {}, p));
        ASSERT_EQ(VN_OK, Set(s, p, 1, 2, .75));
        EXPECT_EQ(forever, p.instances.front().exit);
        EXPECT_TRUE(std::none_of(p.leaves.begin(), p.leaves.end(), [&](const auto& leaf) {
            return leaf.need.leaf.sound == tail.stableId;
        }));
        ASSERT_EQ(VN_OK, Advance(s.Read(), p, {At(1), At(8)}, {}, p));
        EXPECT_EQ(At(6), p.instances.front().exit);
        EXPECT_EQ(At(6), p.instances.front().window.last);
        ASSERT_FALSE(p.leaves.empty());
        EXPECT_EQ(tail.stableId, p.leaves.back().need.leaf.sound);
        EXPECT_EQ((MixWindow{At(5), At(6)}), p.leaves.back().need.required);
    }
}

TEST(MusicPlan, CutoffHoldsQueueCursorWithoutSchedulingAPastWake) {
    Score s;
    const auto inner = s.Group(Mode::Queue, {s.Part(1), s.Sound(.25)});
    s.rows.back().repeat.total = 10;
    const auto list = s.Group(Mode::Queue, {inner, s.Sound(1)}, {
        {.fadeOut = {.enabled = 1, .offsetNs = -Ns(.5), .durationNs = 500000000}}});
    const auto root = s.Group(Mode::Match, {list, s.Part(4)}, {Switch(ExitAt::NextBeat)});
    TreePlan p;
    ASSERT_EQ(VN_OK, LocateAt(s.Read(), s.Start(root, .625), {}, p));
    ASSERT_EQ(VN_OK, Set(s, p, 0, 1, .625));
    ASSERT_FALSE(p.changes.empty());
    ASSERT_EQ(At(1), p.changes.back().sync);
    ASSERT_EQ(VN_OK, Advance(s.Read(), p, {At(.75), At(.875)}, {}, p));
    EXPECT_GE(p.nextBoundary, At(.875));
    ASSERT_EQ(VN_OK, Set(s, p, 0, 0, .875));
    ASSERT_EQ(VN_OK, Advance(s.Read(), p, {At(1), At(2)}, {}, p));
    EXPECT_TRUE(std::any_of(p.leaves.begin(), p.leaves.end(), [](const auto& leaf) {
        return leaf.need.required.first == At(1.75);
    }));
}

TEST(MusicPlan, QueueDurationReselectionPreservesTheOuterCutUntilWithdrawal) {
    for (const bool wrapped : {false, true})
    for (const bool fade : {false, true}) for (const bool open : {false, true}) {
        SCOPED_TRACE(::testing::Message() << wrapped << "/" << fade << "/" << open);
        Score s;
        const auto alternate = s.Sound(4);
        if (open) s.loops.back() = {0, 1};
        const auto choice = s.Group(Mode::Match, {s.Part(2), alternate}, {}, Response::Fixed);
        const auto inner = s.Group(Mode::Queue, {s.Part(2), choice});
        auto exit = Switch(ExitAt::NextBar, EnterAt::EntryPoint, 0, 1);
        if (fade) exit.fadeOut = {1, absent, 0, 500000000};
        const auto source = wrapped ? s.Group(Mode::Match, {inner}, {}, Response::Fixed) : inner;
        const U32 axis = wrapped ? 2 : 1;
        const auto root = s.Group(Mode::Match, {source, s.Part(8)}, {exit, Rule{}});
        TreePlan p;
        ASSERT_EQ(VN_OK, LocateAt(s.Read(), s.Start(root, 8), {}, p));
        ASSERT_EQ(VN_OK, Set(s, p, axis, 1, .25));
        ASSERT_EQ(At(2), p.changes.back().sync);
        ASSERT_EQ(VN_OK, Set(s, p, 0, 1, .5));
        const auto cut = std::find_if(p.leaves.begin(), p.leaves.end(), [&](const auto& leaf) {
            return leaf.need.leaf.sound == alternate.stableId;
        });
        if (fade) {
            ASSERT_NE(p.leaves.end(), cut);
            EXPECT_EQ((MixWindow{At(2), At(2.5)}), cut->need.required);
            EXPECT_FLOAT_EQ(.5f, EvaluateGain(*cut, At(2.25)));
        } else EXPECT_EQ(p.leaves.end(), cut);
        const auto outer = std::find_if(p.instances.begin(), p.instances.end(),
            [&](const auto& i) { return i.ref.stableId == source.stableId; });
        ASSERT_NE(p.instances.end(), outer);
        EXPECT_EQ(At(fade ? 2.5 : 2), outer->window.last);
        EXPECT_FALSE(std::any_of(p.events.begin(), p.events.end(), [&](const auto& e) {
            return e.instance == outer->id && e.attempt == outer->attempt && e.kind == EventKind::End;
        }));
        ASSERT_EQ(VN_OK, Set(s, p, axis, 0, .75));
        ASSERT_EQ(VN_OK, Advance(s.Read(), p, {At(1), At(3)}, {}, p));
        const auto restored = std::find_if(p.leaves.begin(), p.leaves.end(), [&](const auto& leaf) {
            return leaf.need.leaf.sound == alternate.stableId;
        });
        ASSERT_NE(p.leaves.end(), restored);
        EXPECT_EQ(At(2), restored->need.required.first);
        EXPECT_GT(restored->need.required.last, At(3));
        EXPECT_FLOAT_EQ(1.f, EvaluateGain(*restored, At(2.25)));
        const auto owner = std::find_if(p.instances.begin(), p.instances.end(),
            [&](const auto& i) { return i.ref.stableId == source.stableId; });
        ASSERT_NE(p.instances.end(), owner);
        EXPECT_EQ(open ? forever : At(6), owner->window.last);
        EXPECT_EQ(open ? 0 : 1, std::count_if(p.events.begin(), p.events.end(), [&](const auto& e) {
            if (e.instance != owner->id || e.attempt != owner->attempt || e.kind != EventKind::End) return false;
            EXPECT_EQ(At(6), e.frame);
            return true;
        }));
    }
}

TEST(MusicPlan, QueueDurationCannotStartAPickupWhenTheOuterExitForbidsItsBody) {
    Score s;
    const auto choice = s.Group(Mode::Match, {s.Part(2), s.Part(4, .5)}, {}, Response::Fixed);
    const auto inner = s.Group(Mode::Queue, {s.Part(2, 0, .75), choice});
    const auto root = s.Group(Mode::Match, {inner, s.Part(8)}, {Switch(ExitAt::ExitPoint)});
    TreePlan p;
    ASSERT_EQ(VN_OK, LocateAt(s.Read(), s.Start(root, 8), {}, p));
    ASSERT_EQ(VN_OK, Set(s, p, 1, 1, .25));
    ASSERT_EQ(VN_OK, Set(s, p, 0, 1, .5));
    ASSERT_EQ(VN_OK, Set(s, p, 0, 0, .55));
    ASSERT_EQ(VN_OK, Set(s, p, 0, 1, .6));
    EXPECT_TRUE(std::none_of(p.leaves.begin(), p.leaves.end(), [](const auto& leaf) {
        return leaf.need.leaf.sound.low == 2;
    }));
    ASSERT_FALSE(p.leaves.empty());
    EXPECT_EQ(At(2.75), p.leaves.front().need.required.last);
    ASSERT_EQ(VN_OK, Set(s, p, 1, 0, .75));
    const auto restored = std::find_if(p.leaves.begin(), p.leaves.end(), [](const auto& leaf) {
        return leaf.need.leaf.sound.low == 2;
    });
    ASSERT_NE(p.leaves.end(), restored);
    EXPECT_EQ((MixWindow{At(1.5), At(6)}), restored->need.required);
    for (const auto& event : p.events) {
        if (event.kind != EventKind::Sync) continue;
        EXPECT_TRUE(std::any_of(p.changes.begin(), p.changes.end(), [&](const auto& link) {
            return link.attempt == event.attempt;
        }));
    }
}

TEST(MusicPlan, WithdrawDuringSuppressedPickupRejoinsItsPhaseAndCommitsTheChoiceOnce) {
    for (bool external : {false, true}) for (U64 at : {At(1.5), At(1.75) + 1}) {
        SCOPED_TRACE(::testing::Message() << external << '/' << at);
        Score s;
        const auto a = s.Part(2);
        const auto b = s.Group(Mode::Single, {s.Part(2, .5), s.Part(2, .5)});
        auto join = Switch(ExitAt::ExitPoint, EnterAt::EntryPoint, 0, 1);
        join.fadeIn = {1, absent, Ns(-.5), 500000000};
        const auto list = s.Group(Mode::Queue, {a, b}, {join, Rule{}});
        const auto root = s.Group(Mode::Match, {list, s.Part(8)});
        auto read = s.Read();
        static const auto original = read.sound;
        if (external) {
            read.sound = [](const void* ptr, const PlayableRefV1& ref, RowsView<MusicPathStep> path,
                            SoundFacts& facts) noexcept -> VnResult {
                const auto result = original(ptr, ref, path, facts);
                if (ref.stableId.low == 2) {
                    facts.source.residentExactMedia = false;
                    facts.source.resolvedSourceRatio = .5;
                    facts.decodePrerollFrames = 64;
                    facts.sourceGeneration = 42;
                }
                return result;
            };
        }
        TreePlan p;
        auto start = s.Start(root, .125);
        start.service.instances = 32;
        ASSERT_EQ(VN_OK, LocateAt(read, start, {}, p));
        Played(p, .25);
        s.values[0] = 1;
        ASSERT_EQ(VN_OK, Reconcile(read, p, {{At(.25), At(.375), forever, 32}, At(.25), At(.25)}, {}, p));
        ASSERT_TRUE(p.selections.empty());
        ASSERT_TRUE(std::none_of(p.leaves.begin(), p.leaves.end(), [](const auto& leaf) {
            return leaf.need.leaf.sound.low == 2;
        }));
        const auto held = p;
        s.values[0] = 0;
        const auto before = at - 32;
        ASSERT_EQ(VN_OK, Reconcile(read, p, {{before, at + 1024, forever, 32}, before, before, at}, {}, p));
        const auto lead = std::find_if(p.leaves.begin(), p.leaves.end(), [](const auto& leaf) {
            return leaf.need.leaf.sound.low == 2;
        });
        ASSERT_NE(p.leaves.end(), lead);
        const auto& need = lead->need;
        const auto elapsed = at - At(1.5);
        EXPECT_EQ((MixWindow{at, At(4)}), need.required);
        EXPECT_EQ(at, need.source.absoluteLogicalStartFrame);
        EXPECT_EQ(external ? elapsed / 2 : elapsed, need.source.sourceStartFrame);
        if (external) {
            EXPECT_EQ(elapsed ? U64{1} << 63 : 0, need.source.sourcePhase.high);
            EXPECT_EQ(elapsed ? elapsed / 2 - 64 : 0, need.prerollStartFrame);
            EXPECT_EQ(42u, need.sourceGeneration);
        }
        EXPECT_NEAR(static_cast<float>(elapsed) / At(.5), EvaluateGain(*lead, at), .00001f);
        MediaDeadline deadline;
        ASSERT_EQ(VN_OK, CheckMediaDeadline(p, need.attempt, deadline, need.leaf.id));
        EXPECT_FALSE(deadline.liveTarget);
        EXPECT_EQ(at, deadline.firstRequired);
        EXPECT_EQ(at, deadline.sourceLimit);
        EXPECT_FALSE(deadline.canDefer);
        EXPECT_TRUE(deadline.reapplyWrite);
        EXPECT_EQ(At(2), deadline.rejoinThrough);
        const auto seam = std::find_if(p.changes.begin(), p.changes.end(), [&](const auto& change) {
            return change.attempt == need.attempt;
        });
        ASSERT_NE(p.changes.end(), seam);
        EXPECT_EQ(at, seam->lock);
        EXPECT_EQ(At(2), seam->sync);
        ASSERT_EQ(1u, p.selections.size());
        EXPECT_EQ(at, p.selections.front().start);
        SelectionHistory history;
        ASSERT_EQ(VN_OK, ReserveSelections(p, history));
        for (const auto& e : p.events) {
            if (e.kind != EventKind::Start || e.attempt != seam->attempt) continue;
            EXPECT_EQ(at, e.frame);
            ASSERT_EQ(VN_OK, ApplyReceipt(p, {e, e.frame}, history));
        }
        EXPECT_TRUE(history.pending.empty());
        ASSERT_EQ(1u, history.committed.size());
        EXPECT_EQ(1u, history.committed.front().version);
        TreePlan rejected;
        ASSERT_EQ(VN_OK, WithdrawUnstarted(read, held, held.changes.back().attempt, at, {}, rejected));
        ASSERT_EQ(1u, rejected.selections.size());
        EXPECT_EQ(at, rejected.selections.front().start);
    }
}

TEST(MusicPlan, WithdrawAfterPauseRestoresThePickupOnTheMovedTimeline) {
    Score s;
    const auto source = s.Part(2);
    const auto next = s.Group(Mode::Single, {s.Part(2, .5), s.Part(2, .5)});
    auto join = Switch(ExitAt::ExitPoint, EnterAt::EntryPoint, 0, 1);
    join.fadeIn = {1, absent, -Ns(.5), 500000000};
    const auto queue = s.Group(Mode::Queue, {source, next}, {join, Rule{}});
    const auto root = s.Group(Mode::Match, {queue, s.Part(8)});
    TreePlan p;
    auto request = s.Start(root, .125);
    request.service.instances = 32;
    ASSERT_EQ(VN_OK, LocateAt(s.Read(), request, {}, p));
    Played(p, .25);
    s.values[0] = 1;
    ASSERT_EQ(VN_OK, Reconcile(s.Read(), p, {{At(.25), At(.375), forever, 32}, At(.25), At(.25)}, {}, p));
    ASSERT_TRUE(p.selections.empty());
    ASSERT_FALSE(p.changes.empty());
    const auto old = p.changes.back().attempt;
    ASSERT_EQ(VN_OK, Pause(p, At(.25), p));
    ASSERT_EQ(VN_OK, Resume(p, At(1.25), p));
    ASSERT_EQ(VN_OK, WithdrawUnstarted(s.Read(), p, old, At(1.3), {}, p));
    ASSERT_EQ(1u, p.selections.size());
    EXPECT_EQ(At(2.5), p.selections.front().start);
    EXPECT_EQ(At(2.5), p.selections.front().mixFrame);
    const auto leaf = std::find_if(p.leaves.begin(), p.leaves.end(), [](const auto& item) {
        return item.need.leaf.sound.low == 2;
    });
    ASSERT_NE(p.leaves.end(), leaf);
    EXPECT_EQ((MixWindow{At(2.5), At(5)}), leaf->need.required);
    EXPECT_EQ(At(2.5), leaf->need.source.absoluteLogicalStartFrame);
    EXPECT_FLOAT_EQ(.5f, EvaluateGain(*leaf, At(2.75)));
    EXPECT_TRUE(std::any_of(p.events.begin(), p.events.end(), [&](const auto& event) {
        return event.kind == EventKind::Start && event.instance == leaf->need.instance && event.frame == At(2.5);
    }));
}

TEST(MusicPlan, WithdrawAfterTheSuppressedPickupClipEndsWaitsForTheBody) {
    for (bool rolling : {false, true}) {
        Score s;
        const auto a = s.Part(2);
        const auto b = s.Lane(s.Sound(2), -.5, .125, 2, false);
        auto body = s.clips.back();
        body.start = 0;
        body.duration = Ns(2);
        body.occurrenceOrdinal = body.placementOrdinal = 1;
        ++body.clipId.low;
        s.clips.push_back(body);
        s.tracks.back().clips.count = 2;
        const auto list = s.Group(Mode::Queue, {a, s.Group(Mode::Single, {b})});
        const auto root = s.Group(Mode::Match, {list, s.Part(8)});
        auto request = s.Start(root, .125);
        const U64 capacity = rolling ? 32 : forever;
        request.service.instances = capacity;
        TreePlan p;
        ASSERT_EQ(VN_OK, LocateAt(s.Read(), request, {}, p));
        Played(p, .25);
        s.values[0] = 1;
        ASSERT_EQ(VN_OK, Reconcile(s.Read(), p, {{At(.25), At(.375), forever, capacity}, At(.25), At(.25)}, {}, p));
        s.values[0] = 0;
        ASSERT_EQ(VN_OK, Reconcile(s.Read(), p, {{At(1.75), At(1.9), forever, capacity}, At(1.75), At(1.75)}, {}, p));
        ASSERT_EQ(1u, p.selections.size());
        EXPECT_EQ(At(2), p.selections.front().start);
        ASSERT_EQ(VN_OK, Advance(s.Read(), p, {At(1.95), At(2.1), forever, capacity}, {}, p));
        ASSERT_EQ(2u, p.leaves.size());
        EXPECT_EQ(body.clipId, p.leaves.back().need.leaf.clipId);
        EXPECT_EQ((MixWindow{At(2), At(4)}), p.leaves.back().need.required);
        EXPECT_EQ(0u, p.leaves.back().need.source.sourceStartFrame);
    }
}

TEST(MusicPlan, FutureClipReadsLatestSelectionBeforeHardEntry) {
    for (const auto response : {Response::Fixed, Response::Live}) for (const bool stem : {false, true}) {
        SCOPED_TRACE(::testing::Message() << static_cast<int>(response) << "/" << stem);
        Score s;
        const auto match = s.Group(Mode::Match, {s.Sound(2), s.Sound(2)}, {}, response);
        const auto lane = s.Lane(match, 2, 2, 4, stem);
        const auto root = stem ? s.Section(4, {lane}) : lane;
        TreePlan p;
        ASSERT_EQ(VN_OK, LocateAt(s.Read(), s.Start(root), {}, p));
        ASSERT_EQ(VN_OK, Set(s, p, 0, 1, 1));
        ASSERT_EQ(1u, p.leaves.size());
        EXPECT_EQ(2u, p.leaves[0].need.leaf.sound.low);
        EXPECT_EQ((MixWindow{At(2), At(4)}), p.leaves[0].need.required);
        if (response == Response::Fixed) {
            const auto id = p.leaves[0].need.leaf.id;
            ASSERT_EQ(VN_OK, Set(s, p, 0, 0, 2.5));
            ASSERT_EQ(1u, p.leaves.size());
            EXPECT_EQ(id, p.leaves[0].need.leaf.id);
            EXPECT_EQ(2u, p.leaves[0].need.leaf.sound.low);
        }
    }
}

TEST(MusicPlan, FutureClipKeepsItsEnvelopeAndCanReturnFromAnEmptySelection) {
    Score s;
    const auto match = s.Group(Mode::Match, {s.Sound(4)}, {}, Response::Fixed);
    const auto root = s.Lane(s.Group(Mode::Single, {match}), 2, 2, 5, false);
    s.clips.back().fadeIn = s.clips.back().fadeOut = Ns(.5);
    s.values[0] = 1;
    TreePlan p;
    ASSERT_EQ(VN_OK, LocateAt(s.Read(), s.Start(root), {}, p));
    ASSERT_TRUE(p.leaves.empty());
    for (double at : {.5, 1.5}) {
        ASSERT_EQ(VN_OK, Set(s, p, 0, 0, at));
        ASSERT_EQ(1u, p.leaves.size());
        EXPECT_EQ((MixWindow{At(2), At(4)}), p.leaves[0].need.required);
        EXPECT_FLOAT_EQ(.5f, EvaluateGain(p.leaves[0], At(2.25)));
        EXPECT_FLOAT_EQ(.5f, EvaluateGain(p.leaves[0], At(3.75)));
        EXPECT_EQ(s.clips.front().clipId, p.leaves.front().path.front().clipId);
        ASSERT_EQ(VN_OK, Set(s, p, 0, 1, at + .25));
        EXPECT_TRUE(p.leaves.empty());
        ASSERT_EQ(1u, p.selections.size());
        EXPECT_EQ(At(2), p.selections.front().start);
    }
    Motive late;
    late.service = {At(2.25), At(2.5)};
    late.due = late.received = At(2.25);
    s.values[0] = 0;
    ASSERT_EQ(VN_OK, Reconcile(s.Read(), p, late, {}, p));
    EXPECT_TRUE(p.leaves.empty());
}

TEST(MusicPlan, FutureClipChangesInsidePendingSourceKeepOuterTimingAndFade) {
    Score s;
    const auto match = s.Group(Mode::Match, {s.Sound(2), s.Sound(3)}, {}, Response::Fixed);
    const auto lane = s.Lane(match, 2, 2, 4, false);
    auto rule = Switch(ExitAt::ExitPoint, EnterAt::EntryPoint, 0, 1);
    rule.fadeOut = {1, absent, -Ns(1), static_cast<U64>(Ns(1))};
    const auto root = s.Group(Mode::Match, {lane, s.Part(2, .5)}, {rule, Rule{}});
    TreePlan p;
    ASSERT_EQ(VN_OK, LocateAt(s.Read(), s.Start(root), {}, p));
    ASSERT_EQ(VN_OK, Set(s, p, 1, 1, .5));
    ASSERT_FALSE(p.changes.empty());
    const auto pending = p.changes.back();
    ASSERT_EQ(At(4), pending.sync);
    ASSERT_EQ(At(3.5), pending.lock);
    ASSERT_EQ(VN_OK, Set(s, p, 0, 1, 1));
    ASSERT_EQ(2u, p.leaves.size());
    const auto clip = std::find_if(p.leaves.begin(), p.leaves.end(), [](const auto& leaf) {
        return leaf.need.leaf.sound.low == 2;
    });
    ASSERT_NE(p.leaves.end(), clip);
    EXPECT_EQ((MixWindow{At(2), At(4)}), clip->need.required);
    EXPECT_FLOAT_EQ(.5f, EvaluateGain(*clip, At(3.5)));
    EXPECT_EQ(pending.attempt, p.changes.back().attempt);
    EXPECT_EQ(pending.sync, p.changes.back().sync);
    EXPECT_EQ(pending.lock, p.changes.back().lock);
}

TEST(MusicPlan, FutureClipUsesOccurrenceIdentityAndDoesNotRerollTheAlreadyStartedClip) {
    Score s;
    const auto match = s.Group(Mode::Match, {s.Sound(3), s.Sound(3)}, {}, Response::Fixed);
    const auto root = s.Lane(match, 2, 2, 6, false);
    auto later = s.clips.front();
    later.start = Ns(4);
    later.occurrenceOrdinal = later.placementOrdinal = 1;
    later.clipId.low = 2;
    s.clips.push_back(later);
    s.tracks.back().clips.count = 2;
    TreePlan p;
    ASSERT_EQ(VN_OK, LocateAt(s.Read(), s.Start(root), {}, p));
    ASSERT_EQ(2u, p.leaves.size());
    const auto first = p.leaves.front().need.leaf;
    ASSERT_EQ(VN_OK, Set(s, p, 0, 1, 2.5));
    ASSERT_EQ(2u, p.leaves.size());
    EXPECT_EQ(first, p.leaves.front().need.leaf);
    EXPECT_EQ(2u, p.leaves.back().need.leaf.sound.low);
    EXPECT_EQ((MixWindow{At(4), At(6)}), p.leaves.back().need.required);
    EXPECT_EQ(later.clipId, p.leaves.back().path.front().clipId);
}

TEST(MusicPlan, FutureClipInQueueTargetKeepsTheOriginalPickupAndLocksWhenTheClipStarts) {
    Score s;
    const auto match = s.Group(Mode::Match, {s.Sound(3), s.Sound(3)}, {}, Response::Fixed);
    const auto lane = s.Lane(match, -.5, 2.5, 2, false);
    const auto root = s.Group(Mode::Queue, {s.Part(2), lane});
    TreePlan p;
    ASSERT_EQ(VN_OK, LocateAt(s.Read(), s.Start(root), {}, p));
    ASSERT_GE(p.changes.size(), 2u);
    const auto pending = p.changes[1];
    ASSERT_EQ(VN_OK, Set(s, p, 0, 1, .75));
    ASSERT_EQ(2u, p.leaves.size());
    const auto selected = p.leaves.back().need.leaf;
    EXPECT_EQ(2u, selected.sound.low);
    EXPECT_EQ((MixWindow{At(1.5), At(4)}), p.leaves.back().need.required);
    ASSERT_GE(p.changes.size(), 2u);
    EXPECT_EQ(pending.attempt.op, p.changes[1].attempt.op);
    EXPECT_EQ(At(1.5), p.changes[1].lock);
    EXPECT_EQ(At(2), p.changes[1].sync);
    ASSERT_EQ(VN_OK, Set(s, p, 0, 0, 1.75));
    ASSERT_EQ(2u, p.leaves.size());
    EXPECT_EQ(selected, p.leaves.back().need.leaf);
}

TEST(MusicPlan, FutureClipInsideReversibleCutRecoversItsNewUncutDurationOnCancellation) {
    Score s;
    const auto match = s.Group(Mode::Match, {s.Sound(2), s.Sound(4)}, {}, Response::Fixed);
    const auto section = s.Section(6, {s.Lane(match, 1, 4, 0, true)});
    const auto root = s.Group(Mode::Match, {section, s.Part(6)}, {Switch(ExitAt::NextBar)});
    TreePlan p;
    ASSERT_EQ(VN_OK, LocateAt(s.Read(), s.Start(root), {}, p));
    ASSERT_EQ(VN_OK, Set(s, p, 1, 1, .25));
    ASSERT_EQ(VN_OK, Set(s, p, 0, 1, .5));
    ASSERT_EQ(2u, p.leaves.size());
    const auto clip = std::find_if(p.leaves.begin(), p.leaves.end(), [](const auto& leaf) {
        return leaf.need.leaf.sound.low == 2;
    });
    ASSERT_NE(p.leaves.end(), clip);
    EXPECT_EQ((MixWindow{At(1), At(2)}), clip->need.required);
    const auto id = clip->need.leaf.id;
    ASSERT_EQ(VN_OK, Set(s, p, 1, 0, 1.25));
    ASSERT_EQ(1u, p.leaves.size());
    EXPECT_EQ(id, p.leaves.front().need.leaf.id);
    EXPECT_EQ((MixWindow{At(1), At(5)}), p.leaves.front().need.required);
}

TEST(MusicPlan, Case12ShortPreparationExtendsNestedQueueBeforeItsParent) {
    Score s;
    auto song = s.Group(Mode::Queue, {s.Part(8, 0, 2), s.Part(8, 0, 2), s.Part(8, 0, 2)});
    auto root = s.Group(Mode::Queue, {song, s.Part(8, .5)});
    TreePlan p;
    ASSERT_EQ(VN_OK, LocateAt(s.Read(), s.Start(root), {}, p));
    ASSERT_EQ(2u, p.leaves.size());
    ASSERT_EQ(VN_OK, Advance(s.Read(), p, {At(7), At(8.1)}, {}, p));
    ASSERT_GE(p.leaves.size(), 3u);
    ASSERT_EQ(VN_OK, Advance(s.Read(), p, {At(15), At(23.75)}, {}, p));
    ASSERT_FALSE(p.leaves.empty());
    EXPECT_EQ(At(23.5), p.leaves.back().need.required.first);
    EXPECT_EQ(At(32), p.instances.front().exit);
    EXPECT_EQ(At(32), p.instances.front().window.last);
}

TEST(MusicPlan, Case7ExactRuleOutranksWildcardAndTailRetainsOriginalEnd) {
    for (U32 variant : {0u, 1u, 2u}) {
        Score s;
        auto beat = Switch(ExitAt::NextBeat, EnterAt::EntryPoint, absent, 2);
        beat.stableRuleOrdinal = 21;
        auto bar = Switch(ExitAt::NextBar, EnterAt::EntryPoint, 0, 2);
        bar.stableRuleOrdinal = 22;
        auto root = s.Group(Mode::Match, {s.Part(32), s.Part(32), s.Part(8, 0, 3)},
                            {beat, bar, Rule{}});
        if (variant == 1) s.values[0] = 1;
        TreePlan p;
        ASSERT_EQ(VN_OK, LocateAt(s.Read(), s.Start(root), {}, p));
        ASSERT_EQ(VN_OK, Set(s, p, 0, 2, 1.25));
        EXPECT_EQ(variant == 1 ? 21u : 22u, p.changes.back().rule.ordinal);
        EXPECT_EQ(At(variant == 1 ? 1.5 : 2), p.changes.back().sync);
        if (variant == 2) {
            ASSERT_EQ(VN_OK, Set(s, p, 0, 2, 14));
            EXPECT_TRUE(p.leaves.empty());
            ASSERT_EQ(VN_OK, Set(s, p, 0, 0, 15));
            EXPECT_EQ(EndpointKind::None, p.changes.back().from.kind);
            EXPECT_EQ(At(15), p.changes.back().sync);
        } else {
            ASSERT_EQ(VN_OK, Set(s, p, 0, 0, 11));
            EXPECT_EQ(Reason::PastExit, p.changes.back().exitReason);
            EXPECT_EQ(At(11), p.changes.back().sync);
            EXPECT_EQ(At(variant == 1 ? 12.5 : 13), p.changes.back().sourceEnd);
        }
    }
}

TEST(MusicPlan, Case8SamePositionTestsFirstSectionAndCarriesFadeAcrossQueueSeam) {
    for (const auto now : {18.75, 39.25, 63.25, 63.75}) {
        Score s;
        const bool shortTarget = now == 39.25;
        auto day = s.Group(Mode::Queue, {s.Part(64)});
        s.rows.back().repeat = {0, 1};
        auto night = s.Group(Mode::Queue, {s.Part(shortTarget ? 32 : 64)});
        s.rows.back().repeat = {0, 1};
        auto rule = Switch(ExitAt::NextBeat, EnterAt::SamePosition, 0, 1);
        rule.fadeIn = rule.fadeOut = {1, absent, 0, 1000000000};
        auto root = s.Group(Mode::Match, {day, night}, {rule, Rule{}});
        TreePlan p;
        ASSERT_EQ(VN_OK, LocateAt(s.Read(), s.Start(root), {}, p));
        ASSERT_EQ(VN_OK, Set(s, p, 0, 1, now));
        const auto& change = p.changes.back();
        const auto sync = now + .25;
        const bool fallback = shortTarget || sync == 64;
        EXPECT_EQ(At(sync), change.sync);
        EXPECT_EQ(At(sync + 1), change.sourceEnd);
        EXPECT_EQ(At(fallback ? 0 : sync), change.targetPosition);
        EXPECT_EQ(fallback ? Reason::TargetTooShort : Reason::None, change.enterReason);
        auto target = std::find_if(p.leaves.begin(), p.leaves.end(), [](const auto& l) {
            return l.need.leaf.sound.low == 2;
        });
        ASSERT_NE(target, p.leaves.end());
        EXPECT_EQ(At(fallback ? 0 : sync), target->need.source.sourceStartFrame);
        if (now > 63) {
            float sum = 0;
            for (const auto& l : p.leaves) sum += EvaluateGain(l, At(64.25));
            EXPECT_FLOAT_EQ(1.0f, sum);
            const auto old = std::find_if(p.leaves.begin(), p.leaves.end(), [](const auto& l) {
                return l.need.leaf.sound.low == 1 && l.need.required.first == At(64);
            });
            ASSERT_NE(old, p.leaves.end());
            EXPECT_GT(EvaluateGain(*old, At(64.25)), 0.0f);
        }
    }
}

TEST(MusicPlan, Case9IndividualLoopHasAnExitButContinuousBlendHasNoClockOrExit) {
    for (const auto exit : {ExitAt::Immediate, ExitAt::ExitPoint, ExitAt::NextBeat}) {
        Score s;
        auto birds = s.Sound(40);
        auto rain = s.Sound(60);
        auto storm = s.Group(Mode::Blend, {s.Sound(30), s.Sound(60)});
        for (auto& count : s.loops) count = {0, 1};
        auto rule = Switch(exit);
        if (exit == ExitAt::Immediate) rule.fadeIn = rule.fadeOut = {1, absent, 0, 3000000000};
        auto root = s.Group(Mode::Match, {birds, rain, storm}, {rule});
        TreePlan p;
        ASSERT_EQ(VN_OK, LocateAt(s.Read(), s.Start(root), {}, p));
        ASSERT_EQ(VN_OK, Set(s, p, 1, 1, 39));
        const auto& change = p.changes.back();
        EXPECT_EQ(At(exit == ExitAt::ExitPoint ? 40 : 39), change.sync);
        EXPECT_EQ(At(exit == ExitAt::Immediate ? 42 : exit == ExitAt::ExitPoint ? 40 : 39), change.sourceEnd);
        if (exit == ExitAt::NextBeat) EXPECT_EQ(Reason::NoClock, change.exitReason);
        s.values[1] = 2;
        ASSERT_EQ(VN_OK, LocateAt(s.Read(), s.Start(root), {}, p));
        ASSERT_EQ(VN_OK, Set(s, p, 1, 0, 1.25));
        EXPECT_EQ(At(1.25), p.changes.back().sync);
        EXPECT_EQ(exit == ExitAt::ExitPoint ? Reason::NoExit :
            exit == ExitAt::NextBeat ? Reason::NoClock : Reason::None, p.changes.back().exitReason);
    }
}

TEST(MusicPlan, Cases10And11LatestLineWinsAndDuplicateRowsKeepOneInstance) {
    Score s;
    auto root = s.Group(Mode::Match, {s.Sound(4.2), s.Sound(3.6), s.Sound(5)});
    s.cells.push_back({harken::DiscreteCellKindV1::Exact, 3});
    s.rows.push_back({3, 3, 0, 0});
    s.rows.back().conditions = {3, 1};
    ++s.containers[0].rows.count;
    TreePlan p;
    ASSERT_EQ(VN_OK, LocateAt(s.Read(), s.Start(root), {}, p));
    auto old = p.leaves[0].need;
    ASSERT_EQ(VN_OK, Set(s, p, 0, 3, 1));
    ASSERT_EQ(1u, p.leaves.size());
    EXPECT_EQ(old.leaf.id, p.leaves[0].need.leaf.id);
    EXPECT_EQ(old.instance, p.leaves[0].need.instance);
    ASSERT_EQ(VN_OK, Set(s, p, 0, 1, 1.5));
    const auto abandoned = p.leaves.back().need;
    ASSERT_EQ(VN_OK, Set(s, p, 0, 2, 2.5));
    ASSERT_EQ(2u, p.leaves.size());
    EXPECT_NE(abandoned.instance, p.leaves[1].need.instance);
    EXPECT_EQ(3u, p.leaves[1].need.leaf.sound.low);
    EXPECT_EQ((MixWindow{At(4.2), At(9.2)}), p.leaves[1].need.required);
    ASSERT_EQ(VN_OK, Set(s, p, 0, 1, 30));
    ASSERT_EQ(1u, p.leaves.size());
    EXPECT_EQ(At(30), p.leaves[0].need.required.first);
    EXPECT_NE(abandoned.leaf.id, p.leaves[0].need.leaf.id);
}

TEST(MusicPlan, Case13BossExitLocksOnlyItsActualClockPath) {
    Score s;
    auto intro = s.Part(8, 0, 3);
    auto p1 = s.Group(Mode::Queue, {s.Part(16)});
    s.rows.back().repeat = {0, 1};
    auto p2 = s.Group(Mode::Queue, {s.Part(16, .5)});
    s.rows.back().repeat = {0, 1};
    auto phase = s.Group(Mode::Match, {p1, p2}, {Switch(ExitAt::NextBar)});
    auto noTail = Switch(ExitAt::ExitPoint, EnterAt::EntryPoint, 0, 1);
    noTail.postExit = 0;
    auto fight = s.Group(Mode::Queue, {intro, phase}, {noTail, Rule{}});
    auto victory = Switch(ExitAt::NextBeat, EnterAt::EntryPoint, 0, 1);
    victory.fadeOut = {1, absent, 0, 1000000000};
    auto root = s.Group(Mode::Match, {fight, s.Part(4)}, {victory, Rule{}});
    TreePlan p;
    ASSERT_EQ(VN_OK, LocateAt(s.Read(), s.Start(root), {}, p));
    EXPECT_EQ(At(8), p.leaves[0].need.required.last);
    ASSERT_EQ(VN_OK, Set(s, p, 0, 1, 10.25));
    EXPECT_EQ(At(12), p.changes.back().sync);
    s.values[0] = 0;
    ASSERT_EQ(VN_OK, Set(s, p, 1, 1, 13.25));
    EXPECT_EQ(At(13.5), p.changes.back().sync);
    EXPECT_EQ(At(14.5), p.changes.back().sourceEnd);
    EXPECT_EQ(4u, p.leaves.back().need.leaf.sound.low);
    for (const auto& l : p.leaves) if (l.need.leaf.sound.low == 2)
        EXPECT_LE(l.need.required.last, At(12));
}

TEST(MusicPlan, Case14UnstartedTargetReselectsWithoutNestedEntryFade) {
    for (auto late : {Late::Postpone, Late::StayOnTime}) {
        Score s;
        auto inner = Switch(ExitAt::NextBeat, EnterAt::SamePosition);
        inner.fadeIn = {1, absent, 0, 1000000000};
        auto forest = s.Group(Mode::Match, {s.Part(32), s.Part(32, .5)}, {inner});
        auto outer = Switch(ExitAt::NextBar);
        outer.whenLate = late;
        auto root = s.Group(Mode::Match, {forest, s.Part(32)}, {outer});
        s.values[1] = 1;
        TreePlan p;
        ASSERT_EQ(VN_OK, LocateAt(s.Read(), s.Start(root), {}, p));
        ASSERT_EQ(VN_OK, Set(s, p, 1, 0, 22.5));
        ASSERT_EQ(At(24), p.changes.back().sync);
        const auto initial = p.changes.back().attempt;
        Played(p, 23.75);
        s.values[0] = 1;
        Motive retarget{{At(23.75), At(23.85)}, At(23.75), At(23.75)};
        retarget.physical = {At(27.75) - 1, At(27.75), At(27.75), At(27.75) + 16};
        ASSERT_EQ(VN_OK, Reconcile(s.Read(), p, retarget, {}, p));
        ASSERT_EQ(2u, p.leaves.size());
        const auto& last = p.changes.back();
        EXPECT_EQ(initial.op, last.attempt.op);
        EXPECT_NE(initial.attempt, last.attempt.attempt);
        EXPECT_EQ(At(late == Late::Postpone ? 26 : 24), last.sync);
        EXPECT_EQ(At(late == Late::Postpone ? 25.5 : 23.75), last.lock);
        EXPECT_EQ(retarget.physical.received, last.physical.received);
        EXPECT_EQ(retarget.physical.due, last.physical.due);
        EXPECT_EQ(retarget.physical.decided, last.physical.decided);
        EXPECT_EQ(retarget.physical.immutable, last.physical.immutable);
        EXPECT_EQ(2u, p.leaves[1].need.leaf.sound.low);
        EXPECT_TRUE(p.leaves[1].gains.empty());
    }
}

TEST(MusicPlan, Case16ClipUsesInnerGridUntilItsOwnHardEnd) {
    Score s;
    auto first = s.Group(Mode::Queue, {s.Part(16)});
    s.rows.back().repeat = {0, 1};
    auto second = s.Group(Mode::Queue, {s.Part(16)});
    s.rows.back().repeat = {0, 1};
    auto leave = Switch(ExitAt::NextBar, EnterAt::EntryPoint, 1);
    leave.fadeOut = {1, absent, 0, 2000000000};
    auto score = s.Group(Mode::Match, {first, second}, {leave, Switch(ExitAt::NextBar)});
    auto root = s.Lane(score, 5, 40, 60, false);
    TreePlan p;
    ASSERT_EQ(VN_OK, LocateAt(s.Read(), s.Start(root), {}, p));
    ASSERT_EQ(VN_OK, Set(s, p, 0, 1, 20));
    EXPECT_EQ(At(21), p.changes.back().sync);
    EXPECT_EQ(At(45), p.changes.back().hardEnd);
    ASSERT_EQ(VN_OK, Set(s, p, 0, 2, 40));
    EXPECT_EQ(At(41), p.changes.back().sync);
    EXPECT_EQ(At(43), p.changes.back().sourceEnd);
    for (const auto& leaf : p.leaves) EXPECT_LE(leaf.need.required.last, At(45));
    const auto beforeCut = std::find_if(p.events.begin(), p.events.end(), [](const auto& event) {
        return event.kind == EventKind::Sync && event.frame == At(41);
    });
    ASSERT_NE(beforeCut, p.events.end());
    const auto stale = *beforeCut;
    ASSERT_EQ(VN_OK, Advance(s.Read(), p, {At(46), At(47)}, {}, p));
    EXPECT_TRUE(p.leaves.empty());
    EXPECT_EQ(1u, p.instances.size());
    EXPECT_TRUE(p.changes.empty());
    SelectionHistory history;
    EXPECT_EQ(VN_STALE_HANDLE, ApplyReceipt(p, {stale, At(46)}, history));
    ASSERT_EQ(VN_OK, Stop(p, At(47), p));
    EXPECT_EQ(At(47), p.instances[0].window.last);
    EXPECT_TRUE(p.changes.empty());
}

TEST(MusicPlan, Case17ModeSnapshotsAndRuleRevisionsKeepPriorLease) {
    Score s;
    auto a = s.Sound(4.2);
    auto b = s.Sound(3.6);
    auto exact = Switch(ExitAt::Immediate, EnterAt::EntryPoint, 0, 1);
    exact.fadeOut = {1, absent, 0, 100000000};
    auto root = s.Group(Mode::Match, {a, b}, {exact, Rule{}});
    auto queued = s;
    queued.containers[0].mode = Mode::Queue;
    queued.containers[0].response = Response::Fixed;
    queued.containers[0].axes = {};
    queued.rules.front().exitAt = ExitAt::ExitPoint;
    for (auto& row : queued.rows) row.conditions = {};
    TreePlan p;
    ASSERT_EQ(VN_OK, LocateAt(queued.Read(), queued.Start(root, 5), {}, p));
    ASSERT_EQ(2u, p.leaves.size());
    EXPECT_EQ(At(4.2), p.leaves[1].need.required.first);
    ASSERT_EQ(VN_OK, LocateAt(s.Read(), s.Start(root), {}, p));
    auto changed = s;
    changed.revision = 2;
    changed.rules.front().exitAt = ExitAt::ExitPoint;
    const auto fingerprint = ComputeSelectionFingerprint(s.view, s.nodes[0]);
    changed.Read();
    EXPECT_EQ(fingerprint, ComputeSelectionFingerprint(changed.view, changed.nodes[0]));
    ASSERT_EQ(VN_OK, Set(changed, p, 0, 1, 1));
    EXPECT_EQ(At(4.2), p.changes.back().sync);
    EXPECT_EQ(&changed.view, p.changes.back().rule.program);
    EXPECT_EQ(&s.view, p.instances.front().node.program);
    auto prior = p.changes.back().attempt;
    ASSERT_EQ(VN_OK, Set(s, p, 0, 1, 1.2));
    EXPECT_EQ(prior, p.changes.back().attempt);
    EXPECT_EQ(At(4.2), p.changes.back().sync);
    s.values[0] = 0;
    ASSERT_EQ(VN_OK, LocateAt(s.Read(), s.Start(root), {}, p));
    ASSERT_EQ(VN_OK, Set(s, p, 0, 1, 1));
    EXPECT_EQ(At(1), p.changes.back().sync);
    EXPECT_EQ(At(1.1), p.changes.back().sourceEnd);
    auto fixed = s;
    fixed.values[0] = 0;
    fixed.containers[0].response = Response::Fixed;
    fixed.containers[0].rules = {};
    ASSERT_EQ(VN_OK, LocateAt(fixed.Read(), fixed.Start(root), {}, p));
    ASSERT_EQ(VN_OK, Set(fixed, p, 0, 1, 1));
    EXPECT_TRUE(p.changes.empty());
    EXPECT_EQ(At(4.2), p.instances[0].window.last);
}

TEST(MusicPlan, Case18TrackRoleSelectsClockAndFallbackWithoutChangingRule) {
    for (const auto defaults : {false, true}) {
        Score s;
        const auto table = defaults ? std::initializer_list<Rule>{}
            : std::initializer_list<Rule>{Switch(ExitAt::NextBar, EnterAt::SamePosition)};
        auto root = s.Group(Mode::Match, {s.Sound(16), s.Sound(16)}, table);
        TreePlan p;
        ASSERT_EQ(VN_OK, LocateAt(s.Read(), s.Start(root), {}, p));
        ASSERT_EQ(VN_OK, Set(s, p, 0, 1, 3.1));
        EXPECT_EQ(defaults ? ExitAt::ExitPoint : ExitAt::Immediate, p.changes.back().actualExit);
        EXPECT_EQ(defaults ? Reason::None : Reason::NoClock, p.changes.back().exitReason);
        Score lifted;
        auto a = lifted.Lane(lifted.Sound(16), 0, 16, 0, true);
        auto b = lifted.Lane(lifted.Sound(16), 0, 16, 0, true);
        auto lead = lifted.Group(Mode::Match, {a, b}, table);
        auto song = lifted.Section(16, {lead});
        for (auto item : {song, lead}) {
            lifted.values[0] = 0;
            if (item.kind == Kind::Container) {
                lifted.standalone = lead.stableId;
                lifted.isolated = {song.stableId, lifted.segments[0].ticks, lifted.segments[0].clock, 1};
            }
            ASSERT_EQ(VN_OK, LocateAt(lifted.Read(), lifted.Start(item), {}, p));
            ASSERT_EQ(VN_OK, Set(lifted, p, 0, 1, 3.1));
            const auto& change = p.changes.back();
            EXPECT_EQ(At(defaults ? 3.5 : 4), change.sync);
            EXPECT_EQ(EnterAt::SamePosition, change.actualEnter);
            EXPECT_EQ(change.sync, p.leaves.back().need.source.sourceStartFrame);
        }
    }
}

TEST(MusicPlan, Case15VariableAffectsCurrentAndNextRepetition) {
    Score score;
    auto low = score.Lane(score.Sound(16), 0, 16, 0, true);
    auto high = score.Lane(score.Sound(16), 0, 16, 0, true);
    auto lead = score.Group(Mode::Match, {low, high});
    auto section = score.Section(16, {lead});
    auto queue = score.Group(Mode::Queue, {section});
    score.rows.back().repeat = {0, 1};
    auto request = score.Start(queue);
    request.service.now = 1024;
    TreePlan p;
    ASSERT_EQ(VN_OK, LocateAt(score.Read(), request, {}, p));
    ASSERT_EQ(VN_OK, Set(score, p, 0, 1, 4.75));
    const auto next = std::find_if(p.leaves.begin(), p.leaves.end(), [](const auto& leaf) {
        return leaf.need.required.first == At(16) + 1024;
    });
    ASSERT_NE(p.leaves.end(), next);
    EXPECT_EQ(2u, next->need.leaf.sound.low);
}

ReadContext Revised(Score& score) {
    auto next = score.Read();
    next.resourceClosureToken = 99;
    next.latest = [](const void* ptr, const PlayableRefV1& old, PlayableRefV1& updated,
                     ResolvedNode& node) noexcept -> VnResult {
        const auto& s = *static_cast<const Score*>(ptr);
        if (old.kind == Kind::Sound) {
            for (const auto& edge : s.children)
                if (edge.target.stableId == old.stableId) { updated = edge.target; return VN_OK; }
            return VN_STALE_HANDLE;
        }
        auto* definition = FindNode(s.view, old.stableId);
        if (!definition) return VN_STALE_HANDLE;
        node.program = &s.view;
        node.handle.programView = definition;
        node.handle.stableId = old.stableId;
        node.selectionFingerprint = ComputeSelectionFingerprint(s.view, *definition);
        updated = definition->self;
        return VN_OK;
    };
    return next;
}

TEST(MusicRevision, NewEarlyFadePreparesSeamClipWhenOriginalTableWasEmpty) {
    Score s;
    const auto track = s.Lane(s.Sound(1), 0, 1, 1, false);
    const auto root = s.Group(Mode::Queue, {s.Sound(1), s.Sound(1), track});
    TreePlan p;
    auto request = s.Start(root, .15);
    request.service.leaves = 4;
    ASSERT_EQ(VN_OK, LocateAt(s.Read(), request, {}, p));
    ASSERT_EQ(2u, p.leaves.size());
    Score next = s;
    next.revision = 2;
    next.rules.push_back({.fadeOut = {.enabled = 1, .offsetNs = -Ns(.9), .durationNs = 900000000}});
    next.containers.back().rules = {0, 1};
    auto service = request.service;
    service.through = At(1.15);
    TreePlan pending;
    auto slice = service;
    slice.work = 1;
    ASSERT_EQ(VN_OK, Advance(s.Read(), p, slice, {}, pending));
    ASSERT_TRUE(pending.moreWork);
    ASSERT_EQ(VN_OK, Advance(Revised(next), pending, service, {}, pending));
    ASSERT_FALSE(pending.moreWork);
    ASSERT_EQ(3u, pending.leaves.size());
    EXPECT_EQ(At(2), pending.leaves.back().need.required.first);
    ASSERT_EQ(VN_OK, Advance(Revised(next), p, service, {}, p));
    ASSERT_EQ(3u, p.leaves.size());
    EXPECT_EQ(At(2), p.leaves.back().need.required.first);
    EXPECT_NEAR(1.f - .025f / .9f, EvaluateGain(p.leaves[1], At(1.125)), .00001f);
}

TEST(MusicRevision, ActiveMatchKeepsOriginalRowsAndMapsNewRuleByChildIdentity) {
    Score s;
    const auto a = s.Sound(6), b = s.Sound(6);
    const auto root = s.Group(Mode::Match, {a, b}, {Rule{}, Rule{}});
    TreePlan p;
    ASSERT_EQ(VN_OK, LocateAt(s.Read(), s.Start(root), {}, p));
    Played(p, .1);
    Score next = s;
    next.revision = 2;
    std::swap(next.children[0].target, next.children[1].target);
    next.children[0].target.contentRevision = 2;
    next.rules[0] = Switch(ExitAt::Immediate, EnterAt::EntryPoint, 1, 0);
    next.rules[0].fadeIn = {1, absent, 0, 100000000};
    auto read = Revised(next);
    ASSERT_EQ(VN_OK, ReconcileRevision(read, p, {At(.1), At(.2)}, {}, p));
    next.values[0] = 1;
    ASSERT_EQ(VN_OK, Reconcile(read, p, {{At(.3), At(.4)}, At(.3), At(.3)}, {}, p));
    ASSERT_FALSE(p.changes.empty());
    const auto& change = p.changes.back();
    EXPECT_EQ(0u, change.from.childOrdinal);
    EXPECT_EQ(1u, change.to.childOrdinal);
    EXPECT_EQ(At(.3), change.sync);
    EXPECT_EQ(&next.rules.front(), change.rule.rule);
    EXPECT_EQ(99u, change.rule.resourceClosureToken);
    ASSERT_FALSE(p.leaves.empty());
    const auto& target = p.leaves.back();
    EXPECT_EQ(b.stableId, target.need.leaf.sound);
    EXPECT_EQ(99u, target.need.resourceClosureToken);
    ASSERT_EQ(1u, target.path.size());
    EXPECT_EQ(55u, target.path.front().ownerClosureToken);
    ASSERT_FALSE(target.gains.empty());
    EXPECT_EQ(99u, target.gains.back().resourceClosureToken);
}

struct RevisedScore : Score {
    ReadContext retained;
    explicit RevisedScore(const Score& source, ReadContext previous) : Score(source), retained(previous) {
        ++revision;
    }
    ReadContext Reader() {
        auto read = Revised(*this);
        read.forClosure = [](const void* ptr, U64 token, ReadContext& out) noexcept -> VnResult {
            if (token != 55) return VN_UNKNOWN_ID;
            out = static_cast<const RevisedScore*>(static_cast<const Score*>(ptr))->retained;
            return VN_OK;
        };
        return read;
    }
};

TEST(MusicRevision, RemovedTargetRequiresItsExactRetainedReader) {
    Score s;
    const auto a = s.Sound(6), b = s.Sound(6);
    const auto root = s.Group(Mode::Match, {a, b}, {Switch(ExitAt::Immediate)});
    const auto initial = s.Read();
    TreePlan p;
    ASSERT_EQ(VN_OK, LocateAt(initial, s.Start(root), {}, p));
    Played(p, .1);
    RevisedScore next(s, initial);
    next.children[1].target = next.Sound(1);
    next.rules[0] = Rule{};
    auto read = next.Reader();
    ASSERT_EQ(VN_OK, ReconcileRevision(read, p, {At(.1), At(.2)}, {}, p));
    const Motive change{{At(.3), At(.4)}, At(.3), At(.3)};
    next.values[0] = 1;
    next.retained = read;
    EXPECT_EQ(VN_STALE_HANDLE, Reconcile(read, p, change, {}, p));
    ASSERT_EQ(1u, p.leaves.size());
    EXPECT_EQ(a.stableId, p.leaves.front().need.leaf.sound);
    next.retained = initial;
    ASSERT_EQ(VN_OK, Reconcile(read, p, change, {}, p));
    ASSERT_FALSE(p.leaves.empty());
    EXPECT_EQ(b.stableId, p.leaves.back().need.leaf.sound);
    EXPECT_EQ(55u, p.leaves.back().need.resourceClosureToken);
    EXPECT_EQ(At(.3) + At(6), p.leaves.back().need.required.last);
    ASSERT_FALSE(p.changes.empty());
    EXPECT_EQ(&s.rules.front(), p.changes.back().rule.rule);
    EXPECT_EQ(55u, p.changes.back().rule.resourceClosureToken);
    EXPECT_EQ(initial.contentRevision, p.changes.back().attempt.contentRevision);
    EXPECT_EQ(initial.ruleRevision, p.changes.back().attempt.ruleRevision);
    EXPECT_EQ(p.changes.back().attempt, p.leaves.back().need.attempt);
}

TEST(MusicRevision, LaterQueueJoinReportsRevisionsOfTheRetainedTargetAndRule) {
    Score s;
    const auto a = s.Sound(2), b = s.Sound(2), c = s.Sound(2);
    const auto root = s.Group(Mode::Queue, {a, b, c}, {Rule{}});
    const auto initial = s.Read();
    TreePlan p;
    ASSERT_EQ(VN_OK, LocateAt(initial, s.Start(root), {}, p));
    ASSERT_EQ(2u, p.leaves.size());
    Played(p, .1);
    RevisedScore next(s, initial);
    next.children[2].target = next.Sound(1);
    const auto read = next.Reader();
    ASSERT_EQ(VN_OK, ReconcileRevision(read, p, {At(.1), At(.2)}, {}, p));
    ASSERT_EQ(VN_OK, Advance(read, p, {At(1.9), At(2.1)}, {}, p));
    ASSERT_FALSE(p.leaves.empty());
    EXPECT_EQ(c.stableId, p.leaves.back().need.leaf.sound);
    EXPECT_EQ(55u, p.leaves.back().need.resourceClosureToken);
    const auto& pending = p.leaves.back().need.attempt;
    EXPECT_EQ(initial.contentRevision, pending.contentRevision);
    EXPECT_EQ(initial.ruleRevision, pending.ruleRevision);
    const auto found = std::find_if(p.changes.begin(), p.changes.end(),
        [&](const Change& item) { return item.attempt == pending; });
    ASSERT_NE(p.changes.end(), found);
    EXPECT_EQ(55u, found->rule.resourceClosureToken);
}

TEST(MusicRevision, MovingAContainerInTheSamePackRetainsTheOldOccurrenceAndSubtree) {
    for (const bool pending : {false, true}) {
        SCOPED_TRACE(pending);
        Score s;
        const auto a = s.Sound(6), child = s.Sound(2);
        const auto b = s.Group(Mode::Single, {child});
        const auto root = s.Group(Mode::Match, {a, b},
            {Switch(pending ? ExitAt::ExitPoint : ExitAt::Immediate)});
        s.nodes.front().parent = root.stableId;
        const auto initial = s.Read();
        TreePlan p;
        ASSERT_EQ(VN_OK, LocateAt(initial, s.Start(root), {}, p));
        if (pending) ASSERT_EQ(VN_OK, Set(s, p, 0, 1, .1));
        else Played(p, .1);
        RevisedScore next(s, initial);
        const auto wrapper = next.Group(Mode::Single, {b});
        next.nodes.front().parent = wrapper.stableId;
        next.nodes.back().parent = root.stableId;
        next.children[2].target = wrapper;
        next.children[0].target.contentRevision = 2;
        next.lengths[1] = At(.75);
        const auto read = next.Reader();
        ASSERT_EQ(VN_OK, ReconcileRevision(read, p, {At(.2), At(.3)}, {}, p));
        if (!pending) {
            next.values[0] = 1;
            ASSERT_EQ(VN_OK, Reconcile(read, p, {{At(.3), At(.4)}, At(.3), At(.3)}, {}, p));
        }
        const auto original = std::find_if(p.instances.begin(), p.instances.end(),
            [&](const Instance& i) { return i.ref.stableId == b.stableId; });
        ASSERT_NE(p.instances.end(), original);
        EXPECT_EQ(root.stableId, original->node.handle->parent);
        EXPECT_EQ(55u, original->resourceClosureToken);
        ASSERT_FALSE(p.leaves.empty());
        const auto& target = p.leaves.back().need;
        const auto at = pending ? At(6) : At(.3);
        EXPECT_EQ(child.stableId, target.leaf.sound);
        EXPECT_EQ(55u, target.resourceClosureToken);
        EXPECT_EQ((MixWindow{at, at + At(2)}), target.required);
    }
}

TEST(MusicRevision, RemovedQueueKeepsAllDescendantsEvenWhenTheirIdsSurviveElsewhere) {
    for (const bool alreadyPlaying : {false, true}) {
        SCOPED_TRACE(alreadyPlaying);
        Score s;
        const auto a = s.Sound(6), x = s.Sound(2), y = s.Sound(2), z = s.Sound(2);
        const auto queue = s.Group(Mode::Queue, {x, y, z}, {Rule{}});
        const auto root = s.Group(Mode::Match, {a, queue}, {Switch(ExitAt::Immediate)});
        s.values[0] = alreadyPlaying ? 1.f : 0.f;
        const auto initial = s.Read();
        TreePlan p;
        ASSERT_EQ(VN_OK, LocateAt(initial, s.Start(root), {}, p));
        Played(p, .1);
        RevisedScore next(s, initial);
        // The new Match owns X/Y/Z directly. Their new media must not
        // replace the old queue's descendants, even on a later extension.
        next.nodes.erase(next.nodes.begin());
        next.nodes[0].children = {0, 4};
        next.children = {{0, a}, {1, x}, {2, y}, {3, z}};
        for (unsigned i = 1; i <= 3; ++i) {
            next.children[i].target.contentRevision = 2;
            next.lengths[i] = At(.75);
        }
        const auto read = next.Reader();
        ASSERT_EQ(VN_OK, ReconcileRevision(read, p, {At(.1), At(.2)}, {}, p));
        if (!alreadyPlaying) {
            next.values[0] = 1;
            ASSERT_EQ(VN_OK, Reconcile(read, p, {{At(.3), At(.4)}, At(.3), At(.3)}, {}, p));
            Played(p, .4);
        }
        const auto start = alreadyPlaying ? 0 : At(.3);
        const auto check = [&](VnObjectId id, U64 first) {
            const auto item = std::find_if(p.leaves.begin(), p.leaves.end(),
                [&](const PlannedLeaf& l) { return l.need.leaf.sound == id; });
            ASSERT_NE(p.leaves.end(), item);
            EXPECT_EQ(55u, item->need.resourceClosureToken);
            EXPECT_EQ((MixWindow{first, first + At(2)}), item->need.required);
            EXPECT_EQ(initial.contentRevision, item->need.attempt.contentRevision);
        };
        ASSERT_NO_FATAL_FAILURE(check(x.stableId, start));
        ASSERT_NO_FATAL_FAILURE(check(y.stableId, start + At(2)));
        ASSERT_EQ(VN_OK, Advance(read, p, {start + At(1.9), start + At(2.1)}, {}, p));
        ASSERT_NO_FATAL_FAILURE(check(z.stableId, start + At(4)));
    }
}

TEST(MusicRevision, ActiveOwnerKeepsItsLayoutAndFutureTargetRefreshesAsAWhole) {
    for (auto mode : {Mode::Match, Mode::Queue}) {
        SCOPED_TRACE(static_cast<U32>(mode));
        Score s;
        const auto a = s.Sound(2), b = s.Sound(2);
        const auto inner = s.Group(Mode::Single, {b});
        const auto root = s.Group(mode, {a, inner}, {Rule{}});
        TreePlan p;
        ASSERT_EQ(VN_OK, LocateAt(s.Read(), s.Start(root), {}, p));
        if (mode == Mode::Match) ASSERT_EQ(VN_OK, Set(s, p, 0, 1, .3));
        Played(p, .5);
        const auto original = p.changes[1];
        Score next = s;
        next.revision = 2;
        const auto fresh = next.Sound(1);
        next.children.insert(next.children.begin() + 1, Child{1, fresh});
        ++next.nodes[0].children.count;
        ++next.nodes[1].children.first;
        next.rows[0].authoredOrder = 1;
        next.rows.insert(next.rows.begin(), SelectionRow{1, 0, 1, 1});
        ++next.containers[0].rows.count;
        ++next.containers[1].rows.first;
        next.containers[0].mode = Mode::Queue;
        next.rules[0].postExit = 0;
        ASSERT_EQ(VN_OK, ReconcileRevision(Revised(next), p, {At(.6), At(.8)}, {}, p));
        ASSERT_GE(p.leaves.size(), 2u);
        EXPECT_EQ(&s.view, p.instances.front().node.program);
        EXPECT_EQ(55u, p.leaves[0].need.resourceClosureToken);
        const auto& target = p.leaves[1];
        EXPECT_EQ(99u, target.need.resourceClosureToken);
        EXPECT_EQ(fresh.stableId, target.need.leaf.sound);
        EXPECT_EQ((MixWindow{At(2), At(3)}), target.need.required);
        ASSERT_EQ(2u, target.path.size());
        EXPECT_EQ(55u, target.path[0].ownerClosureToken);
        EXPECT_EQ(99u, target.path[1].ownerClosureToken);
        auto transition = std::find_if(p.changes.begin(), p.changes.end(), [&](const Change& change) {
            return change.attempt.op == original.attempt.op && change.stage != ChangeStage::Cancelled;
        });
        ASSERT_NE(p.changes.end(), transition);
        EXPECT_EQ(original.sync, transition->sync);
        EXPECT_EQ(original.rule.rule, transition->rule.rule);
        EXPECT_EQ(55u, transition->rule.resourceClosureToken);
    }
}

TEST(MusicRevision, CurrentSourceAndScheduledRuleRemainPinnedWhileNextInstanceUsesNewMedia) {
    Score score;
    auto root = score.Group(Mode::Match, {score.Sound(1), score.Sound(2)}, {Rule{}});
    TreePlan p;
    ASSERT_EQ(VN_OK, LocateAt(score.Read(), score.Start(root), {}, p));
    ASSERT_EQ(VN_OK, Set(score, p, 0, 1, .2));
    const auto scheduled = p.changes.back();
    Score revised = score;
    revised.revision = 2;
    revised.children[0].target.contentRevision = 2;
    revised.lengths[0] = At(1.25);
    revised.rules[0].exitAt = ExitAt::Immediate;
    ASSERT_EQ(VN_OK, ReconcileRevision(Revised(revised), p, {At(.4), At(.6)}, {}, p));
    ASSERT_EQ(2u, p.leaves.size());
    EXPECT_EQ(55u, p.leaves.front().need.resourceClosureToken);
    EXPECT_EQ(At(1), p.leaves.front().need.required.last);
    EXPECT_EQ(At(1), p.leaves.back().need.required.first);
    EXPECT_EQ(scheduled.attempt, p.changes.back().attempt);
    EXPECT_EQ(scheduled.rule.rule, p.changes.back().rule.rule);
    Played(p, 1.25);
    revised.values[0] = 0;
    const auto reader = Revised(revised);
    Motive motive{{At(1.25), At(1.5)}, At(1.25), At(1.25)};
    ASSERT_EQ(VN_OK, Reconcile(reader, p, motive, {}, p));
    EXPECT_EQ(At(1.25), p.changes.back().sync);
    EXPECT_EQ(&revised.view, p.changes.back().rule.program);
    EXPECT_EQ(99u, p.leaves.back().need.resourceClosureToken);
    EXPECT_EQ(At(2.5), p.leaves.back().need.required.last);
}

TEST(MusicRevision, UnstartedTargetRebindsWithOldRuleAndRejectsIncompatibleOwnership) {
    for (auto mode : {Mode::Match, Mode::Queue}) {
        Score s;
        auto root = s.Group(mode, {s.Sound(2), s.Sound(2)}, {Rule{}});
        TreePlan p;
        ASSERT_EQ(VN_OK, LocateAt(s.Read(), s.Start(root), {}, p));
        if (mode == Mode::Match) ASSERT_EQ(VN_OK, Set(s, p, 0, 1, .3));
        Played(p, .5);
        const auto oldStart = p.leaves.back().need;
        const auto oldRule = p.changes[1].rule.rule;
        Score changed = s;
        changed.revision = 2;
        changed.children[1].target.contentRevision = 3;
        changed.lengths[1] = At(.75);
        changed.rules[0].postExit = 0;
        ASSERT_EQ(VN_OK, ReconcileRevision(Revised(changed), p, {At(.6), At(.75)}, {}, p));
        ASSERT_EQ(2u, p.leaves.size());
        const auto& last = p.leaves[1].need;
        EXPECT_EQ(55u, p.leaves[0].need.resourceClosureToken);
        EXPECT_EQ(99u, last.resourceClosureToken);
        EXPECT_EQ((MixWindow{At(2), At(2.75)}), last.required);
        EXPECT_EQ(oldStart.attempt.op, last.attempt.op);
        EXPECT_NE(oldStart.instance, last.instance);
        EXPECT_NE(oldStart.attempt.attempt, last.attempt.attempt);
        const auto found = std::find_if(p.changes.begin(), p.changes.end(), [&](const auto& change) {
            return change.attempt == last.attempt;
        });
        ASSERT_NE(p.changes.end(), found);
        EXPECT_EQ(oldRule, found->rule.rule);
        Score bad = changed;
        bad.revision = 3;
        bad.children[1].target.stableId = {6, 6};
        EXPECT_EQ(VN_STALE_HANDLE, ReconcileRevision(Revised(bad), p, {At(.8), At(1)}, {}, p));
        EXPECT_EQ(At(2.75), p.leaves.back().need.required.last);
    }
}

void StartedThrough(TreePlan& plan, U64 through, SelectionHistory& history) {
    for (const auto& e : plan.events) {
        if (e.kind != EventKind::Start || e.frame >= through) continue;
        ASSERT_EQ(VN_OK, ApplyReceipt(plan, {e, e.frame}, history));
    }
}

Locate Firing(const Score& score, PlayableRefV1 ref, U64 serial, U64 emitter = 55) {
    auto request = score.Start(ref);
    request.identity.commitSequence = serial;
    request.identity.root = 10 + serial;
    request.identity.firing = 100 + serial;
    request.identity.emitter = emitter;
    return request;
}

TEST(MusicSelection, PickupUsesTheHistoryAtItsFirstAudibleFrame) {
    enum Path { Queue, Sliced, Live };
    for (auto path : {Queue, Sliced, Live})
    for (bool shortSecond : {false, true})
    for (const auto reset : {At(1.5), At(1.5) + 1, At(1.75), At(2) + 1}) {
        SCOPED_TRACE(path);
        SCOPED_TRACE(shortSecond);
        SCOPED_TRACE(reset);
        Score s;
        const auto single = s.Group(Mode::Single, {s.Part(1, .5), s.Part(1, shortSecond ? 0 : .5)});
        const auto root = path == Live
            ? s.Group(Mode::Match, {s.Part(8), single}, {Switch(ExitAt::NextBar)})
            : s.Group(Mode::Queue, {s.Sound(2), single});
        SelectionHistory history;
        TreePlan prior, p;
        ASSERT_EQ(VN_OK, LocateAt(s.Read(), Firing(s, single, 1), history, prior));
        ASSERT_EQ(VN_OK, ReserveSelections(prior, history));
        StartedThrough(prior, 1, history);
        ASSERT_EQ(1u, history.committed.size());
        ASSERT_EQ(VN_OK, ReserveSelectionReset({history.committed[0].key, reset, 2, 0}, history));
        auto request = Firing(s, root, 3);
        request.service.through = At(3);
        if (path == Sliced) request.service.work = 1;
        ASSERT_EQ(VN_OK, LocateAt(s.Read(), request, history, p));
        for (int step = 0; step < 100 && p.moreWork; ++step)
            ASSERT_EQ(VN_OK, Advance(s.Read(), p, request.service, history, p));
        ASSERT_FALSE(p.moreWork);
        if (path == Live) {
            StartedThrough(p, 1, history);
            s.values[0] = 1;
            Motive motive;
            motive.service = {At(.5), At(3)};
            motive.received = motive.due = At(.5);
            ASSERT_EQ(VN_OK, Reconcile(s.Read(), p, motive, history, p));
        }
        ASSERT_EQ(1u, p.selections.size());
        // If the pre-reset row has no pickup, it cannot start before the
        // reset. The new row can play only the remaining part of its pickup.
        const auto secondStart = shortSecond ? At(2) : At(1.5);
        const auto row = reset > secondStart ? 1u : 0u;
        const auto first = row ? secondStart : std::max(At(1.5), reset);
        EXPECT_EQ(first, p.selections[0].start);
        EXPECT_EQ(row, p.selections[0].row);
        EXPECT_EQ(row, p.selections[0].expectedVersion);
        ASSERT_EQ(2u, p.leaves.size());
        const auto& sound = p.leaves.back().need;
        EXPECT_EQ(first, sound.required.first);
        EXPECT_EQ(row + 1, sound.leaf.sound.low);
        EXPECT_EQ(first - (row ? secondStart : At(1.5)), sound.source.sourceStartFrame);
        EXPECT_EQ(VN_OK, ReserveSelections(p, history));
    }
}

TEST(MusicSelection, LiveTargetsSharingASingleDrawAtTheHandoff) {
    Score s;
    const auto single = s.Group(Mode::Single, {s.Sound(1), s.Sound(1)});
    const auto live = s.Group(Mode::Match, {s.Part(8), single}, {Switch(ExitAt::NextBar)});
    const auto root = s.Lane(live, 0, 8, 8, false);
    for (U32 i = 1; i < 3; ++i) {
        auto clip = s.clips.back();
        clip.clipId.low = s.clips.size() + 1;
        clip.occurrenceOrdinal = clip.placementOrdinal = i;
        s.clips.push_back(clip);
    }
    s.tracks.back().clips.count = 3;
    SelectionHistory h;
    TreePlan p;
    ASSERT_EQ(VN_OK, LocateAt(s.Read(), s.Start(root, 3), h, p));
    StartedThrough(p, 1, h);
    s.values[0] = 1;
    Motive motive;
    motive.service = {At(.5), At(3)};
    motive.received = motive.due = At(.5);
    ASSERT_EQ(VN_OK, Reconcile(s.Read(), p, motive, h, p));
    ASSERT_EQ(3u, p.selections.size());
    ASSERT_EQ(VN_OK, ReserveSelections(p, h));
    const auto first = p.selections.front().attempt.op.owner;
    motive.listeners = {&first, 1};
    s.values[0] = 0;
    ASSERT_EQ(VN_OK, Reconcile(s.Read(), p, motive, h, p));
    ASSERT_EQ(2u, p.selections.size());
    EXPECT_EQ(At(2), p.selections[0].start);
    EXPECT_EQ(At(2), p.selections[1].start);
    EXPECT_EQ(0u, p.selections[0].row);
    EXPECT_EQ(1u, p.selections[1].row);
    EXPECT_EQ(VN_OK, ReserveSelections(p, h));
}

TEST(MusicSelection, PendingBlendRegionFollowsTheSurvivingDraw) {
    Score s;
    const auto single = s.Group(Mode::Single, {s.Sound(4), s.Sound(4)});
    const auto live = s.Group(Mode::Blend, {s.Sound(8), single});
    s.containers.back().blendPlay = BlendPlay::ByRegion;
    const auto root = s.Lane(live, 0, 2.75, 3, false);
    auto clip = s.clips.back();
    clip.clipId.low = s.clips.size() + 1;
    clip.occurrenceOrdinal = clip.placementOrdinal = 1;
    s.clips.push_back(clip);
    s.tracks.back().clips.count = 2;
    SelectionHistory h;
    TreePlan p;
    ASSERT_EQ(VN_OK, LocateAt(s.Read(), s.Start(root, 3), h, p));
    StartedThrough(p, 1, h);
    Motive m;
    m.service = {At(.5), At(3)};
    m.received = m.due = At(.75);
    s.values[0] = 1;
    ASSERT_EQ(VN_OK, Reconcile(s.Read(), p, m, h, p));
    ASSERT_EQ(2u, p.selections.size());
    ASSERT_EQ(VN_OK, ReserveSelections(p, h));
    const auto listener = p.selections.front().attempt.op.owner;
    m.listeners = {&listener, 1};
    s.values[0] = 0;
    ASSERT_EQ(VN_OK, Reconcile(s.Read(), p, m, h, p));
    ASSERT_EQ(1u, p.selections.size());
    const auto& draw = p.selections.front();
    EXPECT_EQ(0u, draw.row);
    EXPECT_EQ(At(.75), draw.start);
    const auto leaf = std::find_if(p.leaves.begin(), p.leaves.end(), [&](const auto& l) {
        return l.need.instance == draw.instance;
    });
    ASSERT_NE(p.leaves.end(), leaf);
    EXPECT_EQ(1u, leaf->need.leaf.sound.low);
    EXPECT_EQ((MixWindow{At(.75), At(2.75)}), leaf->need.required);
    EXPECT_FLOAT_EQ(1.f, EvaluateGain(*leaf, At(1)));
    EXPECT_EQ(VN_OK, ReserveSelections(p, h));
}

TEST(MusicSelection, EmptyLiveRegionFollowsWithdrawalWithoutRevivingAnExitedRegion) {
    for (bool exit : {false, true}) {
        SCOPED_TRACE(exit);
        Score s;
        const auto single = s.SingleWithEmptyEnd(s.Sound(4));
        const auto live = s.Group(Mode::Blend, {s.Sound(8), single});
        s.containers.back().blendPlay = BlendPlay::ByRegion;
        const auto root = s.Lane(live, 0, 2.75, 3, false);
        auto clip = s.clips.back();
        clip.clipId.low = 2;
        clip.occurrenceOrdinal = clip.placementOrdinal = 1;
        s.clips.push_back(clip);
        s.tracks.back().clips.count = 2;
        SelectionHistory h;
        TreePlan p;
        ASSERT_EQ(VN_OK, LocateAt(s.Read(), s.Start(root, 3), h, p));
        StartedThrough(p, 1, h);
        std::vector<InstanceId> owners;
        for (const auto& i : p.instances)
            if (i.ref.stableId == live.stableId) owners.push_back(i.id);
        ASSERT_EQ(2u, owners.size());
        const auto set = [&](int index, double at, float value) {
            Motive m;
            m.service = {At(.5), At(3)};
            m.received = m.due = At(at);
            m.listeners = {&owners[index], 1};
            s.values[0] = value;
            ASSERT_EQ(VN_OK, Reconcile(s.Read(), p, m, h, p));
            ASSERT_EQ(VN_OK, ReserveSelections(p, h));
        };
        set(1, 1, 1);
        ASSERT_EQ(1u, h.pending.size());
        EXPECT_EQ(At(1), h.pending.front().start);
        set(0, .75, 1);
        ASSERT_EQ(2u, h.pending.size());
        EXPECT_EQ(At(.75), h.pending[0].start);
        EXPECT_EQ(0u, h.pending[0].row);
        EXPECT_EQ(1u, h.pending[1].row);
        if (exit) set(1, 1, 0);
        set(0, .75, 0);
        EXPECT_FALSE(SelectionNeedsRefresh(p, h));
        if (exit) {
            EXPECT_TRUE(h.pending.empty());
            EXPECT_TRUE(p.selections.empty());
            continue;
        }
        ASSERT_EQ(1u, h.pending.size());
        EXPECT_EQ(At(1), h.pending.front().start);
        EXPECT_EQ(0u, h.pending.front().row);
        const auto leaf = std::find_if(p.leaves.begin(), p.leaves.end(), [&](const auto& l) {
            return l.need.instance == h.pending.front().instance;
        });
        ASSERT_NE(p.leaves.end(), leaf);
        EXPECT_EQ((MixWindow{At(1), At(2.75)}), leaf->need.required);
        EXPECT_FLOAT_EQ(1.f, EvaluateGain(*leaf, At(1.125)));
    }
}

TEST(MusicSelection, EmptyClipTracksAnotherRootsWithdrawalAcrossPause) {
    Score s;
    const auto single = s.SingleWithEmptyEnd(s.Sound(4));
    const auto root = s.Lane(single, 1, 1.75, 3, false);
    s.clips.front().fadeIn = Ns(.25);
    SelectionHistory h;
    TreePlan prior, p;
    auto first = Firing(s, single, 2);
    first.service = {At(.75), At(3)};
    ASSERT_EQ(VN_OK, LocateAt(s.Read(), first, h, prior));
    ASSERT_EQ(VN_OK, ReserveSelections(prior, h));
    auto request = Firing(s, root, 1);
    request.service.through = At(3);
    ASSERT_EQ(VN_OK, LocateAt(s.Read(), request, h, p));
    ASSERT_EQ(VN_OK, ReserveSelections(p, h));
    StartedThrough(p, 1, h);
    ASSERT_TRUE(p.leaves.empty());
    ASSERT_EQ(1u, p.selections.size());
    EXPECT_EQ(1u, p.selections.front().row);
    EXPECT_FALSE(SelectionNeedsRefresh(p, h));
    ASSERT_EQ(VN_OK, Pause(p, At(.5), p));
    ASSERT_EQ(VN_OK, Resume(p, At(1), p));
    AbandonSelections(prior.selections.front().attempt, h);
    ASSERT_TRUE(SelectionNeedsRefresh(p, h));
    Service service{At(1), At(3.5)};
    ASSERT_EQ(VN_OK, RefreshSelections(s.Read(), p, service, h, p));
    ASSERT_EQ(VN_OK, ReserveSelections(p, h));
    ASSERT_EQ(1u, h.pending.size());
    ASSERT_EQ(1u, p.leaves.size());
    EXPECT_EQ(At(1.5), h.pending.front().start);
    EXPECT_EQ((MixWindow{At(1.5), At(3.25)}), p.leaves.front().need.required);
    EXPECT_FLOAT_EQ(.5f, EvaluateGain(p.leaves.front(), At(1.625)));
    EXPECT_FALSE(SelectionNeedsRefresh(p, h));
}

TEST(MusicSelection, AppliedResetKeepsAnEmptyNonzeroInitialRowStable) {
    Score s;
    const auto single = s.SingleWithEmptyEnd(s.Sound(1));
    s.containers.back().initialCursor = 1;
    const auto root = s.Lane(single, 1, 1, 2, false);
    auto request = s.Start(root, 2);
    request.service.work = 1;
    const auto read = s.Read();
    ResolvedNode node;
    ASSERT_EQ(VN_OK, read.resolve(read.context, single, node));
    const SelectionReset reset{SelectionKeyFor(request.identity, node), 0, 1, 0};
    SelectionHistory h;
    ASSERT_EQ(VN_OK, ReserveSelectionReset(reset, h));
    ASSERT_EQ(VN_OK, ApplySelectionReset(reset, h));
    TreePlan p;
    ASSERT_EQ(VN_OK, LocateAt(read, request, h, p));
    for (int i = 0; i < 32 && p.moreWork; ++i)
        ASSERT_EQ(VN_OK, Advance(read, p, request.service, h, p));
    ASSERT_FALSE(p.moreWork);
    EXPECT_FALSE(SelectionNeedsRefresh(p, h));
    ASSERT_EQ(1u, p.selections.size());
    EXPECT_EQ(1u, p.selections.front().row);
    EXPECT_TRUE(p.leaves.empty());
}

TEST(MusicSelection, SilentChildRestoresInsidePendingMatchAndAudibleFixedBlend) {
    enum Path { Match, Blend, Both };
    for (auto path : {Match, Blend, Both}) {
        SCOPED_TRACE(path);
        Score s;
        const auto single = s.SingleWithEmptyEnd(s.Sound(4));
        auto target = single;
        if (path != Match) {
            target = s.Group(Mode::Blend, {s.Sound(4), single}, {}, Response::Fixed);
            s.regions[0].upper = 1.5f;
            s.containers.back().normalization = 1;
            s.values[0] = 1.25f;
        }
        if (path != Blend)
            target = s.Group(Mode::Match, {s.Part(8), target}, {Switch(ExitAt::NextBeat)});
        const auto root = s.Lane(target, path == Blend ? 1 : 0, path == Blend ? 1.75 : 2.75, 3, false);
        SelectionHistory h;
        TreePlan prior, p;
        auto request = Firing(s, root, 2);
        request.service.through = At(3);
        ASSERT_EQ(VN_OK, LocateAt(s.Read(), request, h, p));
        StartedThrough(p, 1, h);
        Service service{At(.5), At(3)};
        if (path != Blend) {
            Motive m;
            m.service = service;
            m.received = m.due = At(.65);
            s.values.back() = 1;
            ASSERT_EQ(VN_OK, Reconcile(s.Read(), p, m, h, p));
        }
        ASSERT_EQ(VN_OK, ReserveSelections(p, h));
        ASSERT_EQ(1u, p.selections.size());
        auto earlier = Firing(s, single, 1);
        earlier.service = {At(.75), At(3)};
        ASSERT_EQ(VN_OK, LocateAt(s.Read(), earlier, h, prior));
        ASSERT_EQ(VN_OK, ReserveSelections(prior, h));
        service.work = 1;
        for (bool restore : {false, true}) {
            if (restore) AbandonSelections(prior.selections.front().attempt, h);
            ASSERT_TRUE(SelectionNeedsRefresh(p, h));
            ASSERT_EQ(VN_OK, RefreshSelections(s.Read(), p, service, h, p));
            for (int i = 0; i < 64 && p.moreWork; ++i)
                ASSERT_EQ(VN_OK, Advance(s.Read(), p, service, h, p));
            ASSERT_FALSE(p.moreWork);
            ASSERT_EQ(VN_OK, ReserveSelections(p, h));
            ASSERT_EQ(1u, p.selections.size());
            EXPECT_EQ(restore ? 0u : 1u, p.selections.front().row);
            EXPECT_FALSE(SelectionNeedsRefresh(p, h));
        }
        ASSERT_EQ(1u, h.pending.size());
        const auto leaf = std::find_if(p.leaves.begin(), p.leaves.end(), [&](const auto& l) {
            return l.need.instance == h.pending.front().instance;
        });
        ASSERT_NE(p.leaves.end(), leaf);
        EXPECT_EQ(At(1), leaf->need.required.first);
        EXPECT_FLOAT_EQ(path == Match ? 1.f : .5f, EvaluateGain(*leaf, At(1.125)));
    }
}

TEST(MusicSelection, WithdrawalReopensSkippedQueueRowsAtTheOriginalSeam) {
    enum Position { First, Middle, Last };
    for (auto at : {First, Middle, Last}) {
        SCOPED_TRACE(at);
        Score s;
        const auto single = s.SingleWithEmptyEnd(s.Sound(1));
        const auto root = at == First ? s.Lane(s.Group(Mode::Queue, {single, s.Sound(1)}), 1, 2.5, 4, false)
                        : at == Middle ? s.Group(Mode::Queue, {s.Sound(1), single, s.Sound(1)})
                                       : s.Group(Mode::Queue, {s.Sound(1), single});
        SelectionHistory h;
        TreePlan prior, p;
        auto earlier = Firing(s, single, 1);
        earlier.service = {At(.75), At(4)};
        ASSERT_EQ(VN_OK, LocateAt(s.Read(), earlier, h, prior));
        ASSERT_EQ(VN_OK, ReserveSelections(prior, h));
        auto request = Firing(s, root, 2);
        request.service.through = At(4);
        ASSERT_EQ(VN_OK, LocateAt(s.Read(), request, h, p));
        ASSERT_EQ(VN_OK, ReserveSelections(p, h));
        StartedThrough(p, 1, h);
        ASSERT_EQ(1u, p.selections.size());
        EXPECT_EQ(1u, p.selections.front().row);
        AbandonSelections(prior.selections.front().attempt, h);
        ASSERT_TRUE(SelectionNeedsRefresh(p, h));
        Service step{At(.5), At(4), 1};
        ASSERT_EQ(VN_OK, RefreshSelections(s.Read(), p, step, h, p));
        for (int i = 0; i < 64 && p.moreWork; ++i)
            ASSERT_EQ(VN_OK, Advance(s.Read(), p, step, h, p));
        ASSERT_FALSE(p.moreWork);
        ASSERT_EQ(VN_OK, ReserveSelections(p, h));
        ASSERT_EQ(1u, h.pending.size());
        EXPECT_EQ(At(1), h.pending.front().start);
        ASSERT_EQ(at == Middle ? 3u : 2u, p.leaves.size());
        const auto& restored = p.leaves[at == First ? 0 : 1];
        EXPECT_EQ(1u, restored.need.leaf.sound.low);
        EXPECT_EQ((MixWindow{At(1), At(2)}), restored.need.required);
        if (at != Last) EXPECT_EQ(At(2), p.leaves.back().need.required.first);
        EXPECT_FALSE(SelectionNeedsRefresh(p, h));
    }
}

void CheckRemountedClip(bool repeated) {
    SCOPED_TRACE(repeated);
    Score s;
    const auto single = s.Group(Mode::Single, {s.Sound(4), s.Sound(repeated ? 1 : 4)});
    if (repeated) s.rows.back().repeat.total = 3;
    const auto target = s.Lane(single, .5, 3.5, 4, false);
    const auto late = s.Group(Mode::Match, {s.Part(8), target}, {Switch(ExitAt::NextBar, EnterAt::SamePosition)});
    const auto early = s.Group(Mode::Match, {s.Part(8), single}, {Switch(ExitAt::NextBeat)});
    const auto root = s.Lane(late, 0, 4, 4, false);
    s.children.push_back({1, early});
    s.nodes.back().children.count = 2;
    auto clip = s.clips.back();
    clip.childOrdinal = clip.occurrenceOrdinal = clip.placementOrdinal = 1;
    clip.clipId.low = s.clips.size() + 1;
    s.clips.push_back(clip);
    s.tracks.back().clips.count = 2;
    TreePlan p;
    SelectionHistory history;
    ASSERT_EQ(VN_OK, LocateAt(s.Read(), s.Start(root, 3), history, p));
    StartedThrough(p, 1, history);
    Motive m;
    m.service = {At(.75), At(3), 128, 32, 16};
    m.received = m.due = m.service.now;
    s.values[0] = 1;
    ASSERT_EQ(VN_OK, Reconcile(s.Read(), p, m, history, p));
    ASSERT_EQ(1u, p.selections.size());
    EXPECT_EQ(At(2), p.selections.front().start);
    ASSERT_EQ(VN_OK, ReserveSelections(p, history));
    ASSERT_EQ(1u, history.pending.size());
    const auto previous = history.pending.front().instance;
    s.values[1] = 1;
    ASSERT_EQ(VN_OK, Reconcile(s.Read(), p, m, history, p));
    ASSERT_EQ(2u, p.selections.size());
    EXPECT_EQ(At(1), p.selections[0].start);
    EXPECT_EQ(0u, p.selections[0].row);
    EXPECT_EQ(At(2), p.selections[1].start);
    EXPECT_EQ(1u, p.selections[1].row);
    const auto leaf = std::find_if(p.leaves.begin(), p.leaves.end(), [&](const auto& l) {
        return l.need.instance == p.selections[1].instance;
    });
    ASSERT_NE(p.leaves.end(), leaf);
    EXPECT_EQ(At(repeated ? .5 : 1.5), leaf->need.source.sourceStartFrame);
    EXPECT_EQ((MixWindow{At(2), At(repeated ? 2.5 : 4)}), leaf->need.required);
    ASSERT_EQ(VN_OK, ReserveSelections(p, history));
    ASSERT_EQ(2u, history.pending.size());
    EXPECT_NE(previous, history.pending.back().instance);
    EXPECT_EQ(p.selections.back().instance, history.pending.back().instance);
    for (const auto& e : p.events)
        if (e.kind == EventKind::Start && e.frame >= m.service.now && e.frame < At(3))
            ASSERT_EQ(VN_OK, ApplyReceipt(p, {e, e.frame}, history));
    EXPECT_TRUE(history.pending.empty());
    ASSERT_EQ(1u, history.committed.size());
    EXPECT_EQ(2u, history.committed.front().draws);
}

TEST(MusicSelection, RemountedClipDrawsAtItsAudibleStartAndKeepsItsSourceOffset) {
    CheckRemountedClip(false);
    CheckRemountedClip(true);
}

TEST(MusicSelection, LiveHandoffsUseAudibleOrderAndKeepTheirCutsAndFades) {
    for (int batch : {0, 1, 2}) {
        SCOPED_TRACE(batch);
        Score s;
        const auto single = s.Group(Mode::Single, {s.Sound(2), s.Sound(2)});
        const auto listener = [&](ExitAt exit) {
            auto rule = Switch(exit);
            rule.fadeIn = {1, absent, 0, 250000000};
            rule.fadeOut = {1, absent, -Ns(.25), 250000000};
            return s.Group(Mode::Match, {s.Part(8), single}, {rule});
        };
        const auto late = listener(ExitAt::NextBar);
        const auto early = listener(ExitAt::NextBeat);
        const auto root = s.Lane(late, 0, 2.75, 3, false);
        s.children.push_back({1, early});
        s.nodes.back().children.count = 2;
        auto clip = s.clips.back();
        clip.childOrdinal = clip.occurrenceOrdinal = clip.placementOrdinal = 1;
        clip.clipId.low = s.clips.size() + 1;
        s.clips.push_back(clip);
        s.tracks.back().clips.count = 2;
        SelectionHistory h;
        TreePlan p;
        ASSERT_EQ(VN_OK, LocateAt(s.Read(), s.Start(root, 3), h, p));
        StartedThrough(p, 1, h);
        Motive m;
        m.service = {At(.75), At(3)};
        m.received = m.due = At(.75);
        s.values[0] = 1;
        if (batch) {
            ASSERT_EQ(VN_OK, Reconcile(s.Read(), p, m, h, p));
            ASSERT_EQ(1u, p.selections.size());
            ASSERT_EQ(VN_OK, ReserveSelections(p, h));
            // A future reset changes the revision but neither audible interval.
            if (batch == 2)
                ASSERT_EQ(VN_OK, ReserveSelectionReset({p.selections.front().proposed.key, At(3), 2, 0}, h));
        }
        s.values[1] = 1;
        ASSERT_EQ(VN_OK, Reconcile(s.Read(), p, m, h, p));
        ASSERT_EQ(2u, p.selections.size());
        ASSERT_EQ(4u, p.leaves.size());
        for (U32 i = 0; i < 2; ++i) {
            const auto at = At(i + 1);
            const auto& draw = p.selections[i];
            EXPECT_EQ(at, draw.start);
            EXPECT_EQ(i, draw.row);
            EXPECT_EQ(i, draw.expectedVersion);
            const auto target = std::find_if(p.leaves.begin(), p.leaves.end(), [&](const auto& leaf) {
                return leaf.need.instance == draw.instance;
            });
            ASSERT_NE(p.leaves.end(), target);
            EXPECT_EQ(i + 1, target->need.leaf.sound.low);
            EXPECT_EQ((MixWindow{at, At(2.75)}), target->need.required);
            EXPECT_FLOAT_EQ(.5f, EvaluateGain(*target, at + At(.125)));
            EXPECT_EQ(1, std::count_if(p.leaves.begin(), p.leaves.end(), [&](const auto& leaf) {
                return leaf.need.required.last == at && EvaluateGain(leaf, at - At(.125)) == .5f;
            }));
        }
        for (const auto& e : p.events)
            if (e.kind == EventKind::Withdraw) AbandonSelections(e.attempt, h);
        ASSERT_EQ(VN_OK, ReserveSelections(p, h));

        // A completed rolling slice must not limit a later synchronous withdrawal.
        if (batch) {
            ASSERT_EQ(VN_OK, Advance(s.Read(), p, {At(.75), At(3), 1}, h, p));
            ASSERT_FALSE(p.moreWork);
            ASSERT_EQ(2u, p.selections.size());
        }
        // A media refusal and a superseding write must release the same draw.
        const auto earlyAttempt = p.selections.front().attempt;
        for (auto scope : {Withdrawal::EntireChange, Withdrawal::UnheardTarget}) {
            auto pending = h;
            TreePlan restored;
            ASSERT_EQ(VN_OK, WithdrawUnstarted(s.Read(), p, earlyAttempt, At(.75), h, restored, scope));
            ASSERT_FALSE(restored.moreWork);
            ASSERT_EQ(1u, restored.selections.size());
            EXPECT_EQ(0u, restored.selections.front().row);
            EXPECT_EQ(At(2), restored.selections.front().start);
            AbandonSelections(earlyAttempt, pending);
            EXPECT_EQ(VN_OK, ReserveSelections(restored, pending));
        }
        s.values[1] = 0;
        ASSERT_EQ(VN_OK, Reconcile(s.Read(), p, m, h, p));
        ASSERT_EQ(1u, p.selections.size());
        EXPECT_EQ(At(2), p.selections.front().start);
        EXPECT_EQ(0u, p.selections.front().row);
        EXPECT_EQ(0u, p.selections.front().expectedVersion);
        for (const auto& e : p.events)
            if (e.kind == EventKind::Withdraw) AbandonSelections(e.attempt, h);
        EXPECT_EQ(VN_OK, ReserveSelections(p, h));
    }
}

TEST(MusicSelection, LiveTargetYieldsToTheRollingQueueAndResumesWithinBudget) {
    for (const bool pickup : {false, true})
    for (const bool bounded : {false, true})
    for (const bool pause : {false, true}) {
        SCOPED_TRACE(pause);
        SCOPED_TRACE(pickup);
        SCOPED_TRACE(bounded);
        Score s;
        const auto single = pickup ? s.Group(Mode::Single, {s.Part(1), s.Part(1, .25)})
                                   : s.Group(Mode::Single, {s.Sound(1), s.Sound(1)});
        auto rule = Switch(ExitAt::NextBar, bounded ? EnterAt::SamePosition : EnterAt::EntryPoint);
        rule.preEntry = 1;
        const auto live = s.Group(Mode::Match, {s.Part(8), single}, {rule});
        const auto queue = s.Group(Mode::Queue, {s.Sound(.5), s.Sound(.5), single});
        const auto root = s.Lane(live, 0, 4, 4, false);
        s.children.push_back({1, queue});
        s.nodes.back().children.count = 2;
        auto clip = s.clips.back();
        clip.childOrdinal = clip.occurrenceOrdinal = clip.placementOrdinal = 1;
        clip.clipId.low = s.clips.size() + 1;
        s.clips.push_back(clip);
        s.tracks.back().clips.count = 2;
        SelectionHistory h;
        TreePlan p;
        auto request = s.Start(root, .2);
        if (bounded) request.service.leaves = 12;
        ASSERT_EQ(VN_OK, LocateAt(s.Read(), request, h, p));
        StartedThrough(p, 1, h);
        s.values[0] = 1;
        Motive m;
        m.service = request.service;
        m.service.now = m.received = m.due = At(.25);
        m.service.through = At(.4);
        ASSERT_EQ(VN_OK, Reconcile(s.Read(), p, m, h, p));
        ASSERT_EQ(1u, p.selections.size());
        ASSERT_EQ(At(2), p.selections.front().start);
        auto step = m.service;
        step.work = 1;
        step.through = At(3);
        const auto original = p.leaves.front().need.instance;
        U64 offset = 0;
        for (int i = 0; i < 128; ++i) {
            if (pause && !offset && p.selections.size() == 1 && p.selections.front().start == At(1)) {
                offset = At(1);
                ASSERT_EQ(VN_OK, Pause(p, step.now, p));
                step.now += offset;
                step.through += offset;
                ASSERT_EQ(VN_OK, Resume(p, step.now, p));
            }
            const auto reads = s.soundReads;
            ASSERT_EQ(VN_OK, Advance(s.Read(), p, step, h, p));
            EXPECT_LE(s.soundReads - reads, 1u);
            if (!p.moreWork) break;
        }
        ASSERT_FALSE(p.moreWork);
        ASSERT_EQ(2u, p.selections.size());
        EXPECT_EQ(pause, offset != 0);
        EXPECT_EQ(offset + At(1), p.selections[0].start);
        EXPECT_EQ(0u, p.selections[0].row);
        EXPECT_EQ(offset + At(pickup ? 1.75 : 2), p.selections[1].start);
        EXPECT_EQ(1u, p.selections[1].row);
        EXPECT_EQ(original, p.leaves.front().need.instance);
        EXPECT_EQ(VN_OK, ReserveSelections(p, h));
    }
}

TEST(MusicSelection, LiveQueueAppliesAResetInsideTheTargetBeforeReservation) {
    for (const bool random : {false, true}) {
        SCOPED_TRACE(random);
        Score s;
        const auto queue = s.Group(Mode::Queue, {s.Sound(1), s.Sound(1), s.Sound(1)});
        s.containers.back().order = random ? Order::Random : Order::Sequence;
        s.containers.back().resumeFromLast = !random;
        const auto root = s.Group(Mode::Match, {s.Part(8), queue}, {Switch(ExitAt::NextBar)});
        auto request = Firing(s, root, 3);
        request.service.through = At(5);
        TreePlan p;
        SelectionHistory h;
        ResolvedNode node;
        ASSERT_EQ(VN_OK, s.Read().resolve(&s, queue, node));
        ASSERT_EQ(VN_OK, ReserveSelectionReset({SelectionKeyFor(request.identity, node), At(2.75), 2, 0}, h));
        ASSERT_EQ(VN_OK, LocateAt(s.Read(), request, h, p));
        StartedThrough(p, 1, h);
        s.values[0] = 1;
        Motive m;
        m.service = {At(.5), At(5)};
        m.received = m.due = At(.5);
        ASSERT_EQ(VN_OK, Reconcile(s.Read(), p, m, h, p));
        ASSERT_EQ(3u, p.selections.size());
        for (U32 i = 0; i < 3; ++i) {
            EXPECT_EQ(At(i + 2), p.selections[i].start);
            EXPECT_EQ(i == 2 ? 1u : 0u, p.selections[i].expectedVersion);
        }
        EXPECT_EQ(VN_OK, ReserveSelections(p, h));
    }
}

TEST(MusicLocate, ExitProbeStopsAtTheClipOrHardEnd) {
    for (bool clip : {false, true}) {
        SCOPED_TRACE(clip);
        Score s;
        const auto inner = s.Group(Mode::Queue, {s.Sound(.1)});
        s.rows.back().repeat.total = 10;
        Rule fade;
        fade.from = {EndpointKind::Child, 0};
        fade.to = {EndpointKind::Child, 1};
        fade.fadeOut = {1, absent, -Ns(.9), 900000000};
        const auto outer = s.Group(Mode::Queue, {inner, s.Sound(1)}, {fade, {.stableRuleOrdinal = 1}});
        const auto root = clip ? s.Lane(outer, 0, 1, 2, false) : outer;
        auto request = s.Start(root, .15);
        if (!clip) request.hardEnd = At(1);
        request.service.leaves = 4;
        TreePlan p;
        ASSERT_EQ(VN_OK, LocateAt(s.Read(), request, {}, p));
        ASSERT_EQ(3u, p.leaves.size());
        EXPECT_FLOAT_EQ(1.f, EvaluateGain(p.leaves[1], At(.125)));
        ASSERT_EQ(VN_OK, Advance(s.Read(), p, {0, At(.25), forever, 40, 4}, {}, p));
        ASSERT_EQ(4u, p.leaves.size());

        // A single frame after the handoff is enough to require its fade.
        if (clip) s.clips.back().duration = Ns(1) + 21000;
        else request.hardEnd = At(1) + 1;
        request.service.leaves = 11;
        ASSERT_EQ(VN_OK, LocateAt(s.Read(), request, {}, p));
        ASSERT_EQ(11u, p.leaves.size());
        EXPECT_NEAR(1.f - .025f / .9f, EvaluateGain(p.leaves[1], At(.125)), .00001f);
    }
}

TEST(MusicSelection, ResetDuringOneQueueLayout) {
    for (const bool random : {false, true}) {
        SCOPED_TRACE(random);
        Score s;
        const auto root = s.Group(Mode::Queue, {s.Sound(1), s.Sound(1), s.Sound(1)});
        s.containers.back().order = random ? Order::Random : Order::Sequence;
        s.containers.back().resumeFromLast = !random;
        auto request = Firing(s, root, 3);
        request.service.through = At(3);
        TreePlan p;
        SelectionHistory h;
        ResolvedNode node;
        ASSERT_EQ(VN_OK, s.Read().resolve(&s, root, node));
        ASSERT_EQ(VN_OK, ReserveSelectionReset({SelectionKeyFor(request.identity, node), At(.75), 2, 0}, h));
        ASSERT_EQ(VN_OK, LocateAt(s.Read(), request, h, p));
        ASSERT_EQ(3u, p.selections.size());
        EXPECT_EQ(0u, p.selections[0].expectedVersion);
        EXPECT_EQ(0u, p.selections[1].expectedVersion);
        EXPECT_EQ(1u, p.selections[2].expectedVersion);
        EXPECT_EQ(VN_OK, ReserveSelections(p, h));
    }
}

TEST(MusicSelection, EarlyFadeUsesTheSelectionIntervalAtTheQueueHandoff) {
    struct Case {
        U64 resetAt;
        bool split = false;
        bool longQueue = false;
    };
    for (const auto scenario : {Case{At(.5)}, Case{At(1)}, Case{At(1) + 1}, Case{At(100)},
                                Case{At(.5), true}, Case{At(100), true}, Case{At(10000), false, true}}) {
        SCOPED_TRACE(scenario.resetAt);
        SCOPED_TRACE(scenario.split);
        Score s;
        const auto sound = s.Sound(.1);
        const auto inner = scenario.split ? s.Group(Mode::Queue, {sound, sound}) : s.Group(Mode::Queue, {sound});
        s.rows.front().repeat.total = scenario.longQueue ? 20000 : scenario.split ? 9 : 10;
        const auto single = s.SingleWithEmptyEnd(s.Sound(1));
        Rule fade;
        fade.from = {EndpointKind::Child, 0};
        fade.to = {EndpointKind::Child, 1};
        fade.fadeOut = {1, absent, -Ns(scenario.longQueue ? 3600 : .9), 900000000};
        const auto root = s.Group(Mode::Queue, {inner, single, s.Sound(1)}, {fade, {.stableRuleOrdinal = 1}});
        SelectionHistory history;
        TreePlan prior;
        ASSERT_EQ(VN_OK, LocateAt(s.Read(), Firing(s, single, 1), history, prior));
        ASSERT_EQ(VN_OK, ReserveSelections(prior, history));
        StartedThrough(prior, 1, history);
        ASSERT_EQ(1u, history.committed.size());
        ASSERT_EQ(VN_OK, ReserveSelectionReset({history.committed[0].key, scenario.resetAt, 2, 0}, history));
        auto request = Firing(s, root, 3);
        request.service.through = At(.15);
        const bool reachesSingle = scenario.resetAt <= At(1);
        if (!reachesSingle) request.service.leaves = 4;
        TreePlan p;
        ASSERT_EQ(VN_OK, LocateAt(s.Read(), request, history, p));
        ASSERT_GE(p.leaves.size(), 2u);
        if (reachesSingle) {
            EXPECT_NEAR(1.f - .025f / .9f, EvaluateGain(p.leaves[1], At(.125)), .00001f);
            ASSERT_EQ(1u, p.selections.size());
            EXPECT_EQ(At(1), p.selections.front().start);
            EXPECT_EQ(0u, p.selections.front().row);
        } else {
            EXPECT_EQ(3u, p.leaves.size());
            EXPECT_FLOAT_EQ(1.f, EvaluateGain(p.leaves[1], At(.125)));
        }
    }
}

TEST(MusicSelection, WithdrawingAnEarlierRegionRecomputesTheOtherQueuesEarlyFade) {
    for (const auto fadeTo : {1u, 2u}) {
        SCOPED_TRACE(fadeTo);
        Score s;
        const auto inner = s.Group(Mode::Queue, {s.Sound(.1)});
        s.rows.front().repeat.total = 10;
        const auto single = s.SingleWithEmptyEnd(s.Sound(1));
        Rule fade;
        fade.from = {EndpointKind::Child, 0};
        fade.to = {EndpointKind::Child, fadeTo};
        fade.fadeOut = {1, absent, -Ns(.9), 900000000};
        const auto queue = s.Group(Mode::Queue, {inner, single, s.Sound(1)}, {fade, {.stableRuleOrdinal = 1}});
        const auto live = s.Group(Mode::Blend, {queue});
        s.containers.back().blendPlay = BlendPlay::ByRegion;
        const auto root = s.Lane(live, 0, 3, 4, false);
        auto clip = s.clips.back();
        clip.start = Ns(.5);
        clip.occurrenceOrdinal = clip.placementOrdinal = 1;
        clip.clipId.low = 2;
        s.clips.push_back(clip);
        s.tracks.back().clips.count = 2;
        TreePlan p;
        SelectionHistory h;
        auto request = s.Start(root, 1.15);
        request.service.leaves = 64;
        ASSERT_EQ(VN_OK, LocateAt(s.Read(), request, h, p));
        ASSERT_EQ(VN_OK, ReserveSelections(p, h));
        StartedThrough(p, At(.55), h);
        ASSERT_EQ(1u, h.pending.size());
        EXPECT_EQ(At(1), h.pending.front().start);
        const auto level = [&] {
            for (const auto& leaf : p.leaves)
                if (leaf.need.leaf.clipId == clip.clipId && leaf.need.required.Contains(At(.625)))
                    return EvaluateGain(leaf, At(.625));
            return -1.f;
        };
        const float fading = 1.f - .025f / .9f;
        ASSERT_NEAR(fadeTo == 1 ? 1.f : fading, level(), .00001f);
        const auto owner = std::find_if(p.instances.begin(), p.instances.end(), [&](const auto& i) {
            return i.ref.stableId == live.stableId && i.entry == 0;
        });
        ASSERT_NE(p.instances.end(), owner);
        const auto listener = owner->id;
        Motive m;
        m.service = {At(.55), At(1.15), forever, 256, 64};
        m.received = m.due = m.service.now;
        m.listeners = {&listener, 1};
        s.values[0] = 2;
        ASSERT_EQ(VN_OK, Reconcile(s.Read(), p, m, h, p));
        EXPECT_NEAR(fadeTo == 1 ? fading : 1.f, level(), .00001f);
        ASSERT_EQ(1u, p.selections.size());
        EXPECT_EQ(At(1.5), p.selections.front().start);
        ASSERT_EQ(VN_OK, ReserveSelections(p, h));
        EXPECT_TRUE(h.pending.empty());
        m.service.through = At(1.6);
        ASSERT_EQ(VN_OK, Advance(s.Read(), p, m.service, h, p));
        ASSERT_EQ(VN_OK, ReserveSelections(p, h));
        ASSERT_EQ(1u, h.pending.size());
        EXPECT_EQ(At(1.5), h.pending.front().start);
        EXPECT_EQ(0u, h.pending.front().row);
    }
}

TEST(MusicSelection, PendingDrawFollowsTheResumedClock) {
    Score s;
    const auto single = s.Group(Mode::Single, {s.Sound(1), s.Sound(1)});
    const auto root = s.Group(Mode::Queue, {s.Sound(1), s.Sound(1), single});
    TreePlan prior;
    SelectionHistory history;
    ASSERT_EQ(VN_OK, LocateAt(s.Read(), Firing(s, single, 1), history, prior));
    ASSERT_EQ(VN_OK, ReserveSelections(prior, history));
    StartedThrough(prior, 1, history);
    ASSERT_EQ(1u, history.committed.size());
    ASSERT_EQ(VN_OK, ReserveSelectionReset({history.committed[0].key, At(3), 2, 0}, history));
    enum Shift { ResumeLater, Rebase, DelayedStart };
    for (bool initial : {false, true}) for (auto change : {ResumeLater, Rebase, DelayedStart}) {
        if (!initial && change == DelayedStart) continue;
        SCOPED_TRACE(initial);
        SCOPED_TRACE(change);
        auto request = Firing(s, root, 3);
        const Service step{0, At(2.15), 1};
        request.service = initial ? step : Service{0, At(.15)};
        TreePlan p;
        ASSERT_EQ(VN_OK, LocateAt(s.Read(), request, history, p));
        const auto before = s.nodeReads;
        for (int i = 0; i < 20 && s.nodeReads == before; ++i)
            ASSERT_EQ(VN_OK, Advance(s.Read(), p, step, history, p));
        ASSERT_GT(s.nodeReads, before);
        ASSERT_TRUE(p.moreWork);
        const auto shift = change == Rebase ? 0 : At(2);
        if (change != DelayedStart) {
            ASSERT_EQ(VN_OK, Pause(p, 0, p));
            ASSERT_EQ(VN_OK, Resume(p, shift, p));
            if (change == Rebase) ASSERT_EQ(VN_OK, RebaseSelectionClock(p, At(2)));
        }
        ASSERT_EQ(VN_OK, Advance(s.Read(), p, {shift, step.through + shift}, history, p));
        ASSERT_FALSE(p.moreWork);
        ASSERT_EQ(1u, p.selections.size());
        EXPECT_EQ(At(4), p.selections.front().mixFrame);
        EXPECT_EQ(0u, p.selections.front().row);
        EXPECT_EQ(1u, p.leaves.back().need.leaf.sound.low);
    }
}

TEST(MusicSelection, PublishedQueueReprojectsUnscheduledHandoff) {
    Score s;
    const auto inner = s.Group(Mode::Queue, {s.Sound(.1)});
    s.rows.back().repeat.total = 10;
    const auto single = s.SingleWithEmptyEnd(s.Sound(1));
    Rule fade;
    fade.from = {EndpointKind::Child, 0};
    fade.to = {EndpointKind::Child, 1};
    fade.fadeOut = {1, absent, -Ns(.9), 900000000};
    const auto root = s.Group(Mode::Queue, {inner, single, s.Sound(1)}, {fade, {.stableRuleOrdinal = 1}});
    for (bool rebase : {false, true}) for (const auto reset : {At(.5), At(1), At(1) + 1}) {
        SCOPED_TRACE(rebase);
        SCOPED_TRACE(reset);
        TreePlan prior, p;
        SelectionHistory history;
        ASSERT_EQ(VN_OK, LocateAt(s.Read(), Firing(s, single, 1), history, prior));
        ASSERT_EQ(VN_OK, ReserveSelections(prior, history));
        StartedThrough(prior, 1, history);
        ASSERT_EQ(1u, history.committed.size());
        const auto key = history.committed.front().key;
        if (rebase) ASSERT_EQ(VN_OK, ReserveSelectionReset({key, At(1) + reset, 2, 0}, history));
        auto request = Firing(s, root, 3);
        request.service.through = At(.08);
        ASSERT_EQ(VN_OK, LocateAt(s.Read(), request, history, p));
        StartedThrough(p, 1, history);
        ASSERT_EQ(2u, p.leaves.size());
        const auto first = p.leaves.front().need.instance;
        ASSERT_TRUE(p.selections.empty());
        if (rebase) {
            ASSERT_EQ(VN_OK, Pause(p, At(.05), p));
            ASSERT_EQ(VN_OK, Resume(p, At(.05), p));
            ASSERT_EQ(VN_OK, RebaseSelectionClock(p, At(1)));
        } else {
            ASSERT_EQ(VN_OK, ReserveSelectionReset({key, reset, 2, 0}, history));
        }
        EXPECT_TRUE(SelectionNeedsRefresh(p, history));
        const Service window{At(.05), At(.15)};
        TreePlan refreshed, reference;
        request.identity.mixOffset = p.origin.identity.mixOffset;
        request.service.through = window.through;
        ASSERT_EQ(VN_OK, LocateAt(s.Read(), request, history, reference));
        ASSERT_EQ(VN_OK, RefreshSelections(s.Read(), p, window, history, refreshed));
        ASSERT_EQ(VN_OK, Advance(s.Read(), p, {window.now, window.through, 1}, history, p));
        for (int i = 0; i < 100 && p.moreWork; ++i)
            ASSERT_EQ(VN_OK, Advance(s.Read(), p, {window.now, window.through, 1}, history, p));
        for (const auto* plan : {&refreshed, &p}) {
            ASSERT_FALSE(plan->moreWork);
            ASSERT_GE(plan->leaves.size(), 2u);
            EXPECT_EQ(first, plan->leaves.front().need.instance);
            EXPECT_FALSE(SelectionNeedsRefresh(*plan, history));
            EXPECT_EQ(reference.nextBoundary, plan->nextBoundary);
            EXPECT_EQ(reference.leaves.size(), plan->leaves.size());
            const bool fades = reset <= At(1);
            EXPECT_NEAR(fades ? 1.f - .025f / .9f : 1.f, EvaluateGain(plan->leaves[1], At(.125)), .00001f);
            ASSERT_EQ(fades ? 1u : 0u, plan->selections.size());
            if (fades) {
                EXPECT_EQ(0u, plan->selections.front().row);
                EXPECT_EQ(At(1), plan->selections.front().start);
            }
        }
    }
}

TEST(MusicLocate, RunningQueueRechecksTheNextFixedMatch) {
    Score s;
    const auto inner = s.Group(Mode::Queue, {s.Sound(.1)});
    s.rows.back().repeat.total = 10;
    const auto match = s.Group(Mode::Match, {s.Section(0, {}), s.Sound(1)}, {}, Response::Fixed);
    Rule fade;
    fade.from = {EndpointKind::Child, 0};
    fade.to = {EndpointKind::Child, 1};
    fade.fadeOut = {1, absent, -Ns(.9), 900000000};
    const auto root = s.Group(Mode::Queue, {inner, match, s.Sound(1)}, {fade, {.stableRuleOrdinal = 1}});
    TreePlan p;
    ASSERT_EQ(VN_OK, LocateAt(s.Read(), s.Start(root, .08), {}, p));
    Played(p, .05);
    ASSERT_EQ(2u, p.leaves.size());
    const auto first = p.leaves.front().need.instance;
    s.values.front() = 1;
    TreePlan interrupted;
    ASSERT_EQ(VN_OK, Advance(s.Read(), p, {At(.05), At(.08), 1}, {}, interrupted));
    ASSERT_TRUE(interrupted.moreWork);
    s.values.front() = 0;
    ASSERT_EQ(VN_OK, Advance(s.Read(), interrupted, {At(.05), At(.15)}, {}, interrupted));
    ASSERT_FALSE(interrupted.moreWork);
    ASSERT_EQ(3u, interrupted.leaves.size());
    EXPECT_FLOAT_EQ(1.f, EvaluateGain(interrupted.leaves[1], At(.125)));
    s.values.front() = 1;
    Motive write;
    write.service = {At(.05), At(.15)};
    write.due = write.received = At(.05);
    ASSERT_EQ(VN_OK, Reconcile(s.Read(), p, write, {}, p));
    EXPECT_EQ(first, p.leaves.front().need.instance);
    ASSERT_GE(p.leaves.size(), 2u);
    EXPECT_NEAR(1.f - .025f / .9f, EvaluateGain(p.leaves[1], At(.125)), .00001f);
}

TEST(MusicRevision, RunningNestedQueuePicksUpNewParentFade) {
    Score s;
    const auto inner = s.Group(Mode::Queue, {s.Sound(.1)});
    s.rows.back().repeat.total = 10;
    const auto root = s.Group(Mode::Queue, {inner, s.Sound(1)});
    TreePlan p;
    ASSERT_EQ(VN_OK, LocateAt(s.Read(), s.Start(root, .08), {}, p));
    Played(p, .05);
    ASSERT_EQ(2u, p.leaves.size());
    const auto first = p.leaves.front().need.instance;
    Score next = s;
    next.revision = 2;
    next.rules.push_back({.from = {EndpointKind::Child, 0}, .to = {EndpointKind::Child, 1},
                          .fadeOut = {.enabled = 1, .offsetNs = -Ns(.9), .durationNs = 900000000}});
    next.rules.push_back({.stableRuleOrdinal = 1});
    next.containers.back().rules = {0, 2};
    ASSERT_EQ(VN_OK, ReconcileRevision(Revised(next), p, {At(.05), At(.15)}, {}, p));
    EXPECT_EQ(first, p.leaves.front().need.instance);
    ASSERT_GE(p.leaves.size(), 2u);
    EXPECT_NEAR(1.f - .025f / .9f, EvaluateGain(p.leaves[1], At(.125)), .00001f);
}

TEST(MusicSelection, NestedHandoffDoesNotCarryAnEarlierDrawAcrossAReset) {
    Score s;
    const auto single = s.SingleWithEmptyEnd(s.Sound(1));
    const auto inner = s.Group(Mode::Queue, {s.Sound(.1)});
    s.rows.back().repeat.total = 10;
    Rule fade;
    fade.from = {EndpointKind::Child, 1};
    fade.to = {EndpointKind::Child, 2};
    fade.fadeOut = {1, absent, -Ns(.9), 900000000};
    const auto root = s.Group(Mode::Queue, {single, inner, single}, {fade, {.stableRuleOrdinal = 1}});
    auto request = Firing(s, root, 1);
    request.service.through = At(1.15);
    const auto read = s.Read();
    ResolvedNode node;
    ASSERT_EQ(VN_OK, read.resolve(read.context, single, node));
    SelectionHistory history;
    const auto key = SelectionKeyFor(request.identity, node);
    ASSERT_EQ(VN_OK, ReserveSelectionReset({key, At(1.5), 2, 0}, history));
    TreePlan p;
    ASSERT_EQ(VN_OK, LocateAt(read, request, history, p));
    ASSERT_EQ(2u, p.selections.size());
    EXPECT_EQ(At(2), p.selections.back().start);
    EXPECT_EQ(0u, p.selections.back().row);
    EXPECT_NEAR(1.f - .025f / .9f, EvaluateGain(p.leaves.at(2), At(1.125)), .00001f);
}

TEST(MusicSelection, AResetDuringRollingWorkOnlyInvalidatesDependentChoices) {
    Score s;
    const auto single = s.Group(Mode::Single, {s.Sound(1), s.Sound(1)});
    const auto root = s.Group(Mode::Queue, {s.Sound(1), s.Sound(1), single});
    TreePlan prior, origin;
    SelectionHistory initial;
    ASSERT_EQ(VN_OK, LocateAt(s.Read(), Firing(s, single, 1), initial, prior));
    ASSERT_EQ(VN_OK, ReserveSelections(prior, initial));
    StartedThrough(prior, 1, initial);
    ASSERT_EQ(1u, initial.committed.size());
    const auto key = initial.committed.front().key;
    auto request = Firing(s, root, 2);
    request.service.through = At(.15);
    ASSERT_EQ(VN_OK, LocateAt(s.Read(), request, initial, origin));
    const auto first = origin.leaves.front().need.instance;
    Service step{0, At(2.15), 1};
    const auto before = s.nodeReads;
    for (int i = 0; i < 10 && s.nodeReads == before; ++i)
        ASSERT_EQ(VN_OK, Advance(s.Read(), origin, step, initial, origin));
    ASSERT_GT(s.nodeReads, before);
    ASSERT_TRUE(origin.moreWork);
    for (bool reset : {false, true}) {
        auto history = initial;
        auto other = key;
        ++other.scope;
        auto p = origin;
        if (reset) ASSERT_EQ(VN_OK, ResetSelection(key, history));
        for (int i = 0; i < 20 && p.moreWork; ++i) {
            ASSERT_EQ(VN_OK, ResetSelection(other, history));
            ASSERT_EQ(VN_OK, Advance(s.Read(), p, step, history, p));
        }
        ASSERT_FALSE(p.moreWork);
        ASSERT_EQ(3u, p.leaves.size());
        EXPECT_EQ(first, p.leaves.front().need.instance);
        EXPECT_EQ(reset ? 1u : 2u, p.leaves.back().need.leaf.sound.low);
        ASSERT_EQ(1u, p.selections.size());
        EXPECT_EQ(reset ? 0u : 1u, p.selections.front().row);
        EXPECT_FALSE(SelectionNeedsRefresh(p, history));
    }
}

TEST(MusicSelection, FiredSingleSharesOnlyItsProjectWorldScopeAndOrdinalHistory) {
    for (const auto scope : {harken::MemoryScopeV1::Emitter, harken::MemoryScopeV1::Global}) {
        Score s;
        const auto single = s.Group(Mode::Single, {s.Sound(1), s.Sound(1), s.Sound(1)});
        s.containers[0].memoryScope = scope;
        SelectionHistory h;
        TreePlan first, second, other;
        ASSERT_EQ(VN_OK, LocateAt(s.Read(), Firing(s, single, 1), h, first));
        ASSERT_EQ(VN_OK, ReserveSelections(first, h));
        ASSERT_EQ(VN_OK, LocateAt(s.Read(), Firing(s, single, 2), h, second));
        ASSERT_EQ(VN_OK, ReserveSelections(second, h));
        ASSERT_EQ(2u, h.pending.size());
        EXPECT_EQ(0u, h.pending[0].row);
        EXPECT_EQ(1u, h.pending[1].row);
        EXPECT_TRUE(h.committed.empty());
        StartedThrough(first, 1, h);
        StartedThrough(first, 1, h);
        StartedThrough(second, 1, h);
        ASSERT_EQ(1u, h.committed.size());
        EXPECT_EQ(2u, h.committed[0].draws);
        auto replay = Firing(s, single, 3, 88);
        ASSERT_EQ(VN_OK, LocateAt(s.Read(), replay, h, other));
        EXPECT_EQ(scope == harken::MemoryScopeV1::Global ? 2u : 0u, other.selections.at(0).row);
        replay.identity.emitter = 55;
        replay.identity.world++;
        ASSERT_EQ(VN_OK, LocateAt(s.Read(), replay, h, other));
        EXPECT_EQ(0u, other.selections.at(0).row);
        replay.identity.world--;
        replay.identity.project.low++;
        ASSERT_EQ(VN_OK, LocateAt(s.Read(), replay, h, other));
        EXPECT_EQ(0u, other.selections.at(0).row);
        ResetSelection(h.committed[0].key, h);
        ASSERT_EQ(VN_OK, LocateAt(s.Read(), Firing(s, single, 4), h, other));
        EXPECT_EQ(0u, other.selections.at(0).row);
        EXPECT_EQ(0u, h.committed[0].draws);
    }
}

TEST(MusicSelection, ResetBeforeFirstStartInvalidatesTheOldReservation) {
    Score s;
    const auto single = s.Group(Mode::Single, {s.Sound(1), s.Sound(1)});
    SelectionHistory h;
    TreePlan before, after;
    ASSERT_EQ(VN_OK, LocateAt(s.Read(), Firing(s, single, 1), h, before));
    ASSERT_EQ(VN_OK, ReserveSelections(before, h));
    ASSERT_EQ(1u, h.pending.size());
    ResetSelection(h.pending[0].proposed.key, h);
    EXPECT_TRUE(h.pending.empty());
    EXPECT_EQ(VN_STALE_HANDLE, ReserveSelections(before, h));
    ASSERT_EQ(VN_OK, LocateAt(s.Read(), Firing(s, single, 2), h, after));
    ASSERT_EQ(VN_OK, ReserveSelections(after, h));
    EXPECT_EQ(0u, after.selections.at(0).row);
    StartedThrough(after, 1, h);
    ASSERT_EQ(1u, h.committed.size());
    EXPECT_EQ(1u, h.committed[0].draws);
}

TEST(MusicLocate, CallerInputRecordingKeepsTheLayoutsOwnChoiceSnapshot) {
    Score s;
    const auto fixed = s.Group(Mode::Match, {s.Sound(1), s.Sound(1)}, {}, Response::Fixed);
    auto request = s.Start(fixed, 1);
    request.service.work = 1;
    auto read = s.Read();
    std::vector<ChoiceInput> inputs;
    read.choiceInputs = &inputs;
    TreePlan p;
    ASSERT_EQ(VN_OK, LocateAt(read, request, {}, p));
    ASSERT_TRUE(p.moreWork);
    ASSERT_EQ(1u, inputs.size());
    EXPECT_EQ(0.f, inputs.front().value);
    s.values[0] = 1;
    for (int i = 0; i < 32 && p.moreWork; ++i)
        ASSERT_EQ(VN_OK, Advance(read, p, request.service, {}, p));
    ASSERT_FALSE(p.moreWork);
    ASSERT_EQ(1u, p.leaves.size());
    EXPECT_EQ(2u, p.leaves.front().need.leaf.sound.low);
    ASSERT_EQ(1u, inputs.size());
    EXPECT_EQ(0.f, inputs.front().value);
}

TEST(MusicRevision, SlicedQueueReselectionUpdatesEveryParentBeforeStartingTheTail) {
    for (const bool infinite : {false, true}) {
        SCOPED_TRACE(infinite);
        Score s;
        const auto original = s.Sound(1);
        const auto longer = s.Sound(3);
        if (infinite) s.loops.back() = {0, 1};
        const auto pick = s.Group(Mode::Match, {original}, {}, Response::Fixed);
        const auto inner = s.Group(Mode::Queue, {s.Sound(1), pick});
        const auto fixed = s.Group(Mode::Match, {inner}, {}, Response::Fixed);
        const auto tail = s.Sound(.5);
        const auto root = s.Group(Mode::Queue, {fixed, tail});
        SelectionHistory h;
        TreePlan p;
        ASSERT_EQ(VN_OK, LocateAt(s.Read(), s.Start(root, 8), h, p));
        StartedThrough(p, 1, h);
        ASSERT_EQ(At(2.5), p.instances.front().exit);
        Score next = s;
        next.revision = 2;
        next.children.front().target = longer;
        const Service step{At(.25), At(8), 1};
        ASSERT_EQ(VN_OK, ReconcileRevision(Revised(next), p, step, h, p));
        for (int i = 0; i < 64 && p.moreWork; ++i)
            ASSERT_EQ(VN_OK, Advance(Revised(next), p, step, h, p));
        ASSERT_FALSE(p.moreWork);
        EXPECT_EQ(infinite ? forever : At(4.5), p.instances.front().exit);
        EXPECT_EQ(infinite ? forever : At(4.5), p.instances.front().window.last);
        const auto wrapper = std::find_if(p.instances.begin(), p.instances.end(),
            [&](const auto& i) { return i.ref.stableId == fixed.stableId; });
        ASSERT_NE(p.instances.end(), wrapper);
        EXPECT_EQ(infinite ? forever : At(4), wrapper->exit);
        EXPECT_EQ(infinite ? 2u : 3u, p.leaves.size());
        if (!infinite) {
            EXPECT_EQ(tail.stableId, p.leaves.back().need.leaf.sound);
            EXPECT_EQ((MixWindow{At(4), At(4.5)}), p.leaves.back().need.required);
        }
    }
}

TEST(MusicRevision, RechecksReplacedLiveTargetsWhileASiblingQueueExpands) {
    Score s;
    const auto fixed = s.Group(Mode::Match, {s.Sound(2), s.Sound(2)}, {}, Response::Fixed);
    const auto live = s.Group(Mode::Match, {s.Part(8), fixed}, {Switch(ExitAt::NextBeat)});
    const auto queue = s.Group(Mode::Queue, {s.Sound(.05)});
    s.rows.back().repeat.total = 80;
    const auto root = s.Lane(live, 0, 3, 3, false);
    s.children.push_back({1, queue});
    s.nodes.back().children.count = 2;
    auto clip = s.clips.back();
    clip.childOrdinal = clip.occurrenceOrdinal = clip.placementOrdinal = 1;
    clip.clipId.low = s.clips.size() + 1;
    s.clips.push_back(clip);
    s.tracks.back().clips.count = 2;
    TreePlan p;
    SelectionHistory h;
    auto request = s.Start(root, .09);
    request.service.leaves = 64;
    ASSERT_EQ(VN_OK, LocateAt(s.Read(), request, h, p));
    StartedThrough(p, 1, h);
    Motive m;
    m.service = {At(.01), At(.09), forever, 256, 64};
    m.received = m.due = At(.02);
    s.values[1] = 1;
    ASSERT_EQ(VN_OK, Reconcile(s.Read(), p, m, h, p));
    Score next = s;
    next.revision = 2;
    std::swap(next.children[0].target, next.children[1].target);
    for (const U64 work : {1u, 5u}) {
        SCOPED_TRACE(work);
        next.values[0] = 0;
        const Service step{At(.02), At(.95), work, 256, 64};
        TreePlan q;
        ASSERT_EQ(VN_OK, ReconcileRevision(Revised(next), p, step, h, q));
        ASSERT_TRUE(q.moreWork);
        next.values[0] = 1;
        for (int i = 0; i < 128 && q.moreWork; ++i)
            ASSERT_EQ(VN_OK, Advance(Revised(next), q, step, h, q));
        ASSERT_FALSE(q.moreWork);
        const auto target = std::find_if(q.leaves.begin(), q.leaves.end(),
            [](const auto& leaf) { return leaf.need.leaf.sound.low <= 2; });
        ASSERT_NE(q.leaves.end(), target);
        EXPECT_EQ(1u, target->need.leaf.sound.low);
        EXPECT_EQ(99u, target->need.resourceClosureToken);
        EXPECT_EQ(At(.5), target->need.required.first);
    }
}

TEST(MusicLocate, RechecksMountedClipsUntilTheirBatchIsPublished) {
    for (const bool rolling : {false, true}) {
        SCOPED_TRACE(rolling);
        Score s;
        const auto pick = s.Group(Mode::Match, {s.Sound(1), s.Sound(1)}, {}, Response::Fixed);
        const auto root = s.Lane(pick, 0, 1, 3, false);
        for (U32 i : {1u, 2u}) {
            auto clip = s.clips.front();
            clip.start = Ns(i);
            clip.occurrenceOrdinal = clip.placementOrdinal = i;
            clip.clipId.low = i + 1;
            s.clips.push_back(clip);
            ++s.tracks.front().clips.count;
        }
        SelectionHistory h;
        TreePlan p;
        auto request = s.Start(root, .5);
        request.service.leaves = 4;
        if (!rolling) request.service.work = 1;
        ASSERT_EQ(VN_OK, LocateAt(s.Read(), request, h, p));
        ASSERT_EQ(!rolling, p.moreWork);
        Service step{0, At(1.25), 1, 256, 4};
        for (int i = 0; i < 32 && p.leaves.empty() && p.moreWork; ++i)
            ASSERT_EQ(VN_OK, Advance(s.Read(), p, step, h, p));
        ASSERT_EQ(1u, p.leaves.size());
        ASSERT_EQ(VN_OK, Advance(s.Read(), p, step, h, p));
        step.through = At(2.25);
        for (int i = 0; i < 64 && p.moreWork && p.leaves.size() < 2; ++i)
            ASSERT_EQ(VN_OK, Advance(s.Read(), p, step, h, p));
        ASSERT_TRUE(p.moreWork);
        ASSERT_EQ(2u, p.leaves.size());
        const auto first = p.leaves.front().need.instance;
        if (rolling) StartedThrough(p, 1, h);
        s.values[0] = 1;
        for (int i = 0; i < 64 && p.moreWork; ++i)
            ASSERT_EQ(VN_OK, Advance(s.Read(), p, step, h, p));
        ASSERT_FALSE(p.moreWork);
        ASSERT_EQ(3u, p.leaves.size());
        if (rolling) {
            EXPECT_EQ(first, p.leaves.front().need.instance);
            const auto started = std::find_if(p.instances.begin(), p.instances.end(),
                [&](const auto& i) { return i.id == first; });
            ASSERT_NE(p.instances.end(), started);
            EXPECT_EQ(0u, started->actualStart);
        }
        EXPECT_EQ(rolling ? 1u : 2u, p.leaves[0].need.leaf.sound.low);
        EXPECT_EQ(2u, p.leaves[1].need.leaf.sound.low);
        EXPECT_EQ(2u, p.leaves[2].need.leaf.sound.low);
    }
}

TEST(MusicSelection, FirstDrawInAWiderWindowUsesTheDelayedStart) {
    Score s;
    const auto pick = s.Group(Mode::Single, {s.Sound(1), s.Sound(1)});
    const auto root = s.Lane(s.Sound(.5), 0, .5, 2, false);
    s.children.push_back({1, pick});
    s.nodes.back().children.count = 2;
    auto clip = s.clips.front();
    clip.start = Ns(.5);
    clip.childOrdinal = clip.occurrenceOrdinal = clip.placementOrdinal = 1;
    clip.clipId.low = 2;
    s.clips.push_back(clip);
    s.tracks.front().clips.count = 2;
    SelectionHistory h;
    TreePlan prior, p;
    auto early = Firing(s, pick, 1);
    early.service = {At(.625), At(.9)};
    ASSERT_EQ(VN_OK, LocateAt(s.Read(), early, h, prior));
    ASSERT_EQ(VN_OK, ReserveSelections(prior, h));
    auto r = Firing(s, root, 3);
    r.service = {0, At(.25), 1, 256, 4};
    ASSERT_EQ(VN_OK, LocateAt(s.Read(), r, h, p));
    r.service.through = At(1.25);
    for (int i = 0; i < 32 && p.moreWork && p.leaves.empty(); ++i)
        ASSERT_EQ(VN_OK, Advance(s.Read(), p, r.service, h, p));
    ASSERT_TRUE(p.moreWork);
    ASSERT_EQ(1u, p.leaves.size());
    r.service.now = At(.25);
    r.service.through += r.service.now;
    for (int i = 0; i < 64 && p.moreWork; ++i)
        ASSERT_EQ(VN_OK, Advance(s.Read(), p, r.service, h, p));
    ASSERT_FALSE(p.moreWork);
    ASSERT_EQ(1u, p.selections.size());
    EXPECT_EQ(At(.75), p.selections.front().start);
    EXPECT_EQ(1u, p.selections.front().row);
    EXPECT_EQ(VN_OK, ReserveSelections(p, h));
}

TEST(MusicSelection, SlicedSeekDoesNotReadThePreviousTransportsUnstartedDraw) {
    Score s;
    const auto single = s.Group(Mode::Single, {s.Sound(2), s.Sound(2)});
    SelectionHistory h;
    TreePlan p;
    ASSERT_EQ(VN_OK, LocateAt(s.Read(), Firing(s, single, 1), h, p));
    ASSERT_EQ(VN_OK, ReserveSelections(p, h));
    ASSERT_EQ(1u, h.pending.size());
    const auto old = h.pending.front().attempt;
    Service step{At(.25), At(2.25), 1};
    ASSERT_EQ(VN_OK, Seek(s.Read(), p, 0, step, h, p));
    ASSERT_TRUE(p.moreWork);
    for (int i = 0; i < 32 && p.moreWork; ++i)
        ASSERT_EQ(VN_OK, Advance(s.Read(), p, step, h, p));
    ASSERT_FALSE(p.moreWork);
    ASSERT_EQ(1u, p.selections.size());
    EXPECT_EQ(0u, p.selections.front().row);
    AbandonSelections(old, h);
    EXPECT_EQ(VN_OK, ReserveSelections(p, h));
}

TEST(MusicSelection, UnstartedRootRebuildUsesTheNewBudgetAndKeepsItsStart) {
    Score s;
    const auto single = s.Group(Mode::Single, {s.Sound(1), s.Sound(1)});
    SelectionHistory h;
    TreePlan p;
    auto request = Firing(s, single, 1);
    request.service = {At(1), At(2)};
    ASSERT_EQ(VN_OK, LocateAt(s.Read(), request, h, p));
    ASSERT_EQ(VN_OK, ReserveSelections(p, h));
    ASSERT_EQ(1u, h.pending.size());
    ResetSelection(h.pending.front().proposed.key, h);
    auto service = request.service;
    service.instances = 1;
    service.capacityResult = VN_PACK_RESIDENT_CAPACITY;
    const auto original = p.continuation;
    EXPECT_EQ(VN_PACK_RESIDENT_CAPACITY, RefreshSelections(s.Read(), p, service, h, p));
    ASSERT_EQ(original, p.continuation);
    service = request.service;
    service.now = At(.5);
    service.work = 1;
    ASSERT_EQ(VN_OK, RefreshSelections(s.Read(), p, service, h, p));
    ASSERT_TRUE(p.moreWork);
    EXPECT_EQ(At(1), p.origin.service.now);
    EXPECT_EQ(VN_BACKPRESSURE, ReserveSelections(p, h));
    ASSERT_EQ(VN_OK, Advance(s.Read(), p, request.service, h, p));
    ASSERT_FALSE(p.moreWork);
    ASSERT_EQ(VN_OK, ReserveSelections(p, h));
    ASSERT_EQ(1u, h.pending.size());
    EXPECT_EQ(At(1), h.pending.front().start);
}

TEST(MusicRevision, SlicedRootReplacementIgnoresItsOwnPublishedReservation) {
    Score s;
    const auto single = s.Group(Mode::Single, {s.Sound(4), s.Sound(4)});
    const auto root = s.Lane(single, 1, 2, 4, false);
    auto request = Firing(s, root, 2);
    request.service = {0, At(4)};
    SelectionHistory h;
    TreePlan p;
    ASSERT_EQ(VN_OK, LocateAt(s.Read(), request, h, p));
    ASSERT_EQ(VN_OK, ReserveSelections(p, h));
    ASSERT_EQ(1u, h.pending.size());
    Score revised = s;
    revised.revision = 2;
    revised.clips.back().start = Ns(1.25);
    const auto read = Revised(revised);
    Service slice{0, At(4), 1};
    ASSERT_EQ(VN_OK, ReconcileRevision(read, p, slice, h, p));
    ASSERT_TRUE(p.moreWork);
    slice.now = At(.25);
    slice.through += slice.now;
    for (int i = 0; i < 32 && p.moreWork; ++i)
        ASSERT_EQ(VN_OK, Advance(read, p, slice, h, p));
    ASSERT_FALSE(p.moreWork);
    ASSERT_EQ(1u, p.leaves.size());
    EXPECT_EQ(1u, p.leaves.front().need.leaf.sound.low);
    EXPECT_EQ(At(1.5), p.leaves.front().need.required.first);
    ASSERT_EQ(1u, h.pending.size());
    EXPECT_EQ(At(1), h.pending.front().start);
    ASSERT_EQ(VN_OK, ReserveSelections(p, h));
    ASSERT_EQ(1u, h.pending.size());
    EXPECT_EQ(At(1.5), h.pending.front().start);
    EXPECT_EQ(0u, h.pending.front().row);
}

TEST(MusicSelection, UnknownExitSeesTheDrawOnTheDelayedActivePath) {
    Score s;
    const auto inner = s.Group(Mode::Queue, {s.Sound(.1), s.Sound(.1)});
    s.rows.front().repeat.total = 9;
    const auto single = s.SingleWithEmptyEnd(inner);
    Rule fade;
    fade.from = {EndpointKind::Child, 0};
    fade.to = {EndpointKind::Child, 1};
    fade.fadeOut = {1, absent, -Ns(.9), 900000000};
    const auto queue = s.Group(Mode::Queue, {single, s.Sound(1)}, {fade, {.stableRuleOrdinal = 1}});
    s.rows[s.containers.back().rows.first].repeat.total = 2;
    const auto root = s.Lane(queue, 1, 4, 5, false);
    TreePlan p;
    ASSERT_EQ(VN_OK, LocateAt(s.Read(), s.Start(root, 1.15), {}, p));
    ASSERT_GE(p.leaves.size(), 2u);
    EXPECT_NEAR(1.f - .025f / .9f, EvaluateGain(p.leaves[1], At(1.125)), .00001f);
    EXPECT_EQ(11u, p.leaves.size());
    ASSERT_EQ(2u, p.selections.size());
    EXPECT_EQ(At(1), p.selections[0].start);
    EXPECT_EQ(At(2), p.selections[1].start);
    EXPECT_EQ(1u, p.selections[1].row);
}

TEST(MusicSelection, EmptyRepeatUsesTheFollowingRowsFade) {
    enum Repeat { Occupied, Empty, Reset };
    for (const auto repeat : {Occupied, Empty, Reset}) {
        SCOPED_TRACE(repeat);
        Score s;
        const auto inner = s.Group(Mode::Queue, {s.Sound(.1)});
        s.rows.back().repeat.total = 10;
        const auto single = repeat == Occupied ? s.Group(Mode::Single, {inner, s.Sound(1)})
                                               : s.SingleWithEmptyEnd(inner);
        Rule fade;
        fade.from = {EndpointKind::Child, 0};
        fade.to = {EndpointKind::Child, 1};
        fade.fadeOut = {1, absent, -Ns(.9), 900000000};
        const auto root = s.Group(Mode::Queue, {single, s.Sound(1)}, {fade, {.stableRuleOrdinal = 1}});
        s.rows[s.containers.back().rows.first].repeat.total = 2;
        TreePlan p;
        auto request = s.Start(root, .15);
        SelectionHistory history;
        if (repeat == Reset) {
            ResolvedNode selector;
            ASSERT_EQ(VN_OK, s.Read().resolve(&s, single, selector));
            ASSERT_EQ(VN_OK, ReserveSelectionReset({SelectionKeyFor(request.identity, selector), At(.5), 2, 0}, history));
        }
        if (repeat != Empty) request.service.leaves = 4;
        ASSERT_EQ(VN_OK, LocateAt(s.Read(), request, history, p));
        ASSERT_GE(p.leaves.size(), 2u);
        EXPECT_NEAR(repeat == Empty ? 1.f - .025f / .9f : 1.f, EvaluateGain(p.leaves[1], At(.125)), .00001f);
        EXPECT_EQ(repeat == Empty ? 11u : 3u, p.leaves.size());
        ASSERT_EQ(repeat == Empty ? 2u : 1u, p.selections.size());
        EXPECT_EQ(0u, p.selections[0].row);
    }
}

PlayableRefV1 OverlappingQueues(Score& s, U32 count) {
    const auto single = s.Group(Mode::Single, {s.Sound(1), s.Sound(1)});
    const auto first = s.Group(Mode::Single, {s.Sound(.1), s.Sound(.3)});
    const auto second = s.Group(Mode::Single, {s.Sound(.4), s.Sound(.1)});
    const auto queue = s.Group(Mode::Queue, {first, second, single});
    const auto root = s.Lane(queue, 0, 2, 2, false);
    for (U32 i = 1; i < count; ++i) {
        auto clip = s.clips.back();
        clip.occurrenceOrdinal = clip.placementOrdinal = i;
        clip.clipId.low = i + 1;
        s.clips.push_back(clip);
    }
    s.tracks.back().clips.count = count;
    return root;
}

TEST(MusicSelection, PausingDuringReorderMovesThePendingDrawWithItsQueue) {
    Score s;
    const auto root = OverlappingQueues(s, 2);
    s.rules.push_back(Switch(ExitAt::ExitPoint, EnterAt::EntryPoint, 1, 2));
    s.rules.front().fadeOut = {1, absent, -Ns(.1), 100000000};
    s.rules.push_back({.stableRuleOrdinal = 1});
    s.containers.back().rules = {0, 2};
    TreePlan p;
    ASSERT_EQ(VN_OK, LocateAt(s.Read(), s.Start(root, .05), {}, p));
    ASSERT_EQ(VN_OK, Advance(s.Read(), p, {0, At(.15)}, {}, p));
    ASSERT_EQ(5u, p.selections.size());
    ASSERT_EQ(At(.5), p.selections.back().start);
    const auto original = std::find_if(p.changes.begin(), p.changes.end(), [&](const auto& c) {
        return c.attempt == p.selections.back().attempt;
    });
    ASSERT_NE(p.changes.end(), original);
    const auto attempt = original->attempt;
    const auto* rule = original->rule.rule;
    for (int i = 0; i < 64 && p.selections.back().start != At(.4); ++i)
        ASSERT_EQ(VN_OK, Advance(s.Read(), p, {0, At(.55), 1}, {}, p));
    ASSERT_TRUE(p.moreWork);
    ASSERT_EQ(5u, p.selections.size());
    ASSERT_EQ(At(.4), p.selections.back().start);
    ASSERT_EQ(VN_OK, Pause(p, 0, p));
    ASSERT_EQ(VN_OK, Resume(p, At(1), p));
    auto updated = s;
    updated.revision = 2;
    updated.rules.front().fadeOut = {};
    for (int i = 0; i < 64 && p.moreWork; ++i)
        ASSERT_EQ(VN_OK, Advance(Revised(updated), p, {At(1), At(1.55), 1}, {}, p));
    ASSERT_FALSE(p.moreWork);
    ASSERT_EQ(6u, p.selections.size());
    EXPECT_EQ(At(1.4), p.selections[4].start);
    EXPECT_EQ(0u, p.selections[4].row);
    EXPECT_EQ(At(1.5), p.selections[5].start);
    EXPECT_EQ(1u, p.selections[5].row);
    const auto current = std::find_if(p.changes.begin(), p.changes.end(), [&](const auto& c) {
        return c.attempt == p.selections.back().attempt;
    });
    ASSERT_NE(p.changes.end(), current);
    EXPECT_EQ(attempt.op, current->attempt.op);
    EXPECT_EQ(attempt.attempt + 1, current->attempt.attempt);
    EXPECT_EQ(rule, current->rule.rule);
    EXPECT_EQ(At(1.5), current->sync);
    EXPECT_EQ(At(1.4), current->firstExecution);
    SelectionHistory history;
    EXPECT_EQ(VN_OK, ReserveSelections(p, history));
}

TEST(MusicSelection, ReverseClipOrderPreservesTheFixedWindowAndFades) {
    for (const bool sliced : {false, true}) {
        SCOPED_TRACE(sliced);
        Score s;
        const auto single = s.Group(Mode::Single, {s.Sound(1), s.Sound(1)});
        const auto root = s.Lane(single, .5, .25, 1, false);
        s.clips.front().fadeIn = Ns(.1);
        auto earlier = s.clips.front();
        earlier.start = Ns(.4);
        earlier.occurrenceOrdinal = earlier.placementOrdinal = 1;
        earlier.clipId.low = 2;
        s.clips.push_back(earlier);
        s.tracks.back().clips.count = 2;
        TreePlan p;
        auto request = s.Start(root, 1);
        if (sliced) request.service.work = 1;
        ASSERT_EQ(VN_OK, LocateAt(s.Read(), request, {}, p));
        for (int i = 0; i < 64 && p.moreWork; ++i)
            ASSERT_EQ(VN_OK, Advance(s.Read(), p, request.service, {}, p));
        ASSERT_FALSE(p.moreWork);
        ASSERT_EQ(2u, p.selections.size());
        EXPECT_EQ(0u, p.selections[0].row);
        EXPECT_EQ(1u, p.selections[1].row);
        ASSERT_EQ(2u, p.leaves.size());
        for (const auto& leaf : p.leaves) {
            const bool first = leaf.need.required.first == At(.4);
            EXPECT_EQ(first ? 1u : 2u, leaf.need.leaf.sound.low);
            EXPECT_EQ(first ? At(.4) : At(.5), leaf.need.required.first);
            EXPECT_EQ(first ? At(.65) : At(.75), leaf.need.required.last);
            EXPECT_NEAR(.5f, EvaluateGain(leaf, first ? At(.45) : At(.55)), .00001f);
        }
        SelectionHistory history;
        EXPECT_EQ(VN_OK, ReserveSelections(p, history));
    }
}

TEST(MusicSelection, InterleavedNestedClipsShareOneSequenceAndKeepAllFourFades) {
    enum Pass { Whole, Sliced, Paused, Delayed };
    for (const auto pass : {Whole, Sliced, Paused, Delayed}) {
        SCOPED_TRACE(pass);
        Score s;
        const auto single = s.Group(Mode::Single, {s.Sound(1), s.Sound(1)});
        const auto placeTwice = [&](auto ref, double start, double step, double duration) {
            const auto track = s.Lane(ref, start, duration, 2, false);
            s.clips.back().fadeIn = Ns(.1);
            auto clip = s.clips.back();
            clip.start += Ns(step);
            clip.occurrenceOrdinal = clip.placementOrdinal = 1;
            clip.clipId.low = s.clips.size() + 1;
            s.clips.push_back(clip);
            s.tracks.back().clips.count = 2;
            return track;
        };
        const auto inner = placeTwice(single, .4, .1, .25);
        const auto wrapper = s.Group(Mode::Match, {inner}, {}, Response::Fixed);
        const auto root = placeTwice(wrapper, 0, .05, 1);
        TreePlan p;
        auto request = s.Start(root, 1);
        U64 offset = 0;
        if (pass != Whole) request.service.work = 1;
        ASSERT_EQ(VN_OK, LocateAt(s.Read(), request, {}, p));
        for (int i = 0; i < 128 && p.moreWork; ++i) {
            if ((pass == Paused || pass == Delayed) && !offset && !p.instances.empty() && p.selections.size() == 3) {
                offset = At(1);
                if (pass == Paused) {
                    ASSERT_EQ(VN_OK, Pause(p, 0, p));
                    ASSERT_EQ(VN_OK, Resume(p, offset, p));
                }
                request.service.now += offset;
                request.service.through += offset;
            }
            const auto before = s.soundReads;
            ASSERT_EQ(VN_OK, Advance(s.Read(), p, request.service, {}, p));
            EXPECT_LE(s.soundReads - before, request.service.work);
        }
        ASSERT_FALSE(p.moreWork);
        EXPECT_EQ(pass == Paused || pass == Delayed, offset != 0);
        ASSERT_EQ(4u, p.selections.size());
        ASSERT_EQ(4u, p.leaves.size());
        for (U32 i = 0; i < 4; ++i) {
            const auto at = offset + At(.4) + i * At(.05);
            const auto& ticket = p.selections[i];
            EXPECT_EQ(at, ticket.start);
            EXPECT_EQ(i % 2, ticket.row);
            const auto found = std::find_if(p.leaves.begin(), p.leaves.end(), [&](const auto& leaf) {
                return leaf.need.instance == ticket.instance;
            });
            ASSERT_NE(p.leaves.end(), found);
            EXPECT_EQ(at, found->need.required.first);
            EXPECT_EQ(at + At(.25), found->need.required.last);
            EXPECT_EQ(i % 2 + 1, found->need.leaf.sound.low);
            EXPECT_NEAR(.5f, EvaluateGain(*found, at + At(.05)), .00001f);
        }
        SelectionHistory history;
        EXPECT_EQ(VN_OK, ReserveSelections(p, history));
    }
}

TEST(MusicSelection, SiblingDrawChangesTheFadeBeforeTheFirstWindowIsPublished) {
    for (const bool shared : {true, false}) {
        SCOPED_TRACE(shared);
        Score s;
        const auto inner = s.Group(Mode::Queue, {s.Sound(.1), s.Sound(.1)});
        s.rows.front().repeat.total = 9;
        const auto single = s.SingleWithEmptyEnd(s.Sound(.5));
        Rule fade;
        fade.from = {EndpointKind::Child, 0};
        fade.to = {EndpointKind::Child, shared ? 2u : 1u};
        fade.fadeOut = {1, absent, -Ns(.9), 900000000};
        const auto queue = s.Group(Mode::Queue, {inner, single, s.Sound(1)}, {fade, {.stableRuleOrdinal = 1}});
        const auto sibling = shared ? s.Group(Mode::Match, {single}, {}, Response::Fixed) : s.Sound(.5);
        const auto unrelated = s.Sound(.1);
        const auto root = s.Lane(queue, 0, 3, 5, false);
        s.children.push_back({1, sibling});
        s.children.push_back({2, unrelated});
        s.nodes.back().children.count = 3;
        auto clip = s.clips.back();
        clip.start = Ns(.25);
        clip.childOrdinal = clip.occurrenceOrdinal = clip.placementOrdinal = 1;
        clip.clipId.low = s.clips.size() + 1;
        s.clips.push_back(clip);
        clip.start = Ns(.2);
        clip.duration = Ns(.1);
        clip.childOrdinal = clip.occurrenceOrdinal = clip.placementOrdinal = 2;
        clip.clipId.low = s.clips.size() + 1;
        s.clips.push_back(clip);
        s.tracks.back().clips.count = 3;
        TreePlan p;
        SelectionHistory history;
        auto request = s.Start(root, .15);
        request.service.leaves = 32;
        ASSERT_EQ(VN_OK, LocateAt(s.Read(), request, history, p));
        ASSERT_EQ(VN_OK, ReserveSelections(p, history));
        const auto body = std::find_if(p.leaves.begin(), p.leaves.end(), [](const auto& leaf) {
            return leaf.need.leaf.sound.low == 1 && leaf.need.required.Contains(At(.125));
        });
        ASSERT_NE(p.leaves.end(), body);
        EXPECT_NEAR(1.f - .025f / .9f, EvaluateGain(*body, At(.125)), .00001f);
    }
}

TEST(MusicSelection, RepeatedClipInAnotherProgramUsesTheSameFadeAsTheWholeWindow) {
    struct SplitScore : Score {
        MusicProgramView track;
        decltype(ReadContext::resolve) resolve;
    } s;
    const auto inner = s.Group(Mode::Queue, {s.Sound(.1), s.Sound(.1)});
    s.rows.front().repeat.total = 9;
    const auto single = s.SingleWithEmptyEnd(s.Sound(.5));
    Rule fade;
    fade.from = {EndpointKind::Child, 0};
    fade.to = {EndpointKind::Child, 2};
    fade.fadeOut = {1, absent, -Ns(.9), 900000000};
    const auto queue = s.Group(Mode::Queue, {inner, single, s.Sound(1)}, {fade, {.stableRuleOrdinal = 1}});
    auto& config = s.containers.back();
    config.order = Order::Random;
    config.discipline = harken::RandomDisciplineV1::Draw;
    config.avoidLastN = 1;
    const auto root = s.Lane(queue, 0, 2, 2, false);
    auto clip = s.clips.back();
    clip.start = Ns(.25);
    clip.duration = Ns(1.75);
    clip.occurrenceOrdinal = clip.placementOrdinal = 1;
    clip.clipId.low = 2;
    s.clips.push_back(clip);
    s.tracks.back().clips.count = 2;

    auto read = s.Read();
    s.track = s.view;
    s.track.nodes = s.track.nodes.last(1);
    s.resolve = read.resolve;
    read.resolve = [](const void* ptr, const PlayableRefV1& ref, ResolvedNode& out) noexcept -> VnResult {
        const auto& score = *static_cast<const SplitScore*>(static_cast<const Score*>(ptr));
        const auto rc = score.resolve(ptr, ref, out);
        if (rc == VN_OK && ref.kind == Kind::Track) out.program = &score.track;
        return rc;
    };
    for (bool sliced : {false, true}) {
        auto request = s.Start(root, sliced ? .15 : 1.5);
        request.identity.callerSeed = 5;
        request.service.leaves = 64;
        if (sliced) request.service.work = 1;
        TreePlan p;
        SelectionHistory history;
        ASSERT_EQ(VN_OK, LocateAt(read, request, history, p));
        for (int i = 0; i < 300 && p.moreWork; ++i)
            ASSERT_EQ(VN_OK, Advance(read, p, request.service, history, p));
        ASSERT_FALSE(p.moreWork);
        ASSERT_EQ(VN_OK, ReserveSelections(p, history));
        ASSERT_GE(p.selections.size(), 2u);
        EXPECT_EQ(At(.25), p.selections[1].start);
        EXPECT_EQ(2u, p.selections[1].row);
        const auto body = std::find_if(p.leaves.begin(), p.leaves.end(), [](const auto& leaf) {
            return leaf.need.leaf.sound.low == 1 && leaf.need.required.Contains(At(.125));
        });
        ASSERT_NE(p.leaves.end(), body);
        EXPECT_FLOAT_EQ(1.f, EvaluateGain(*body, At(.125)));
    }
}

TEST(MusicSelection, SiblingScanChargesEachCandidateAndSharesItsDescendantWalk) {
    const auto steps = [](int depth, int copies) {
        Score s;
        const auto inner = s.Group(Mode::Queue, {s.Sound(.1), s.Sound(.1)});
        s.rows.front().repeat.total = 9;
        const auto single = s.SingleWithEmptyEnd(s.Sound(.5));
        Rule fade;
        fade.from = {EndpointKind::Child, 0};
        fade.to = {EndpointKind::Child, 1};
        fade.fadeOut = {1, absent, -Ns(.9), 900000000};
        const auto queue = s.Group(Mode::Queue, {inner, single, s.Sound(1)}, {fade, {.stableRuleOrdinal = 1}});
        auto other = s.Group(Mode::Queue, {s.Sound(.25)});
        for (int i = 0; i < depth; ++i) other = s.Group(Mode::Match, {other}, {}, Response::Fixed);
        const auto root = s.Lane(queue, 0, 3, 5, false);
        s.children.push_back({1, other});
        ++s.nodes.back().children.count;
        for (int i = 0; i < copies; ++i) {
            auto clip = s.clips.back();
            clip.childOrdinal = 1;
            clip.start = Ns(.25);
            clip.occurrenceOrdinal = clip.placementOrdinal = static_cast<U32>(s.clips.size());
            clip.clipId.low = s.clips.size() + 1;
            s.clips.push_back(clip);
            ++s.tracks.back().clips.count;
        }
        TreePlan p;
        SelectionHistory history;
        auto request = s.Start(root, .15);
        request.service.leaves = 32;
        request.service.work = 1;
        int count = 1;
        EXPECT_EQ(VN_OK, LocateAt(s.Read(), request, history, p));
        while (p.moreWork && count < 1000) {
            EXPECT_EQ(VN_OK, Advance(s.Read(), p, request.service, history, p));
            ++count;
        }
        EXPECT_FALSE(p.moreWork);
        EXPECT_EQ(1u, p.selections.size());
        EXPECT_TRUE(std::all_of(p.leaves.begin(), p.leaves.end(), [&](const auto& leaf) {
            return leaf.need.leaf.clipId == s.clips.front().clipId;
        }));
        return count;
    };
    const auto shallow = steps(1, 1);
    const auto deep = steps(12, 1);
    const auto extraClips = steps(1, 32) - shallow;
    EXPECT_GE(deep - shallow, 11);
    EXPECT_GE(extraClips, 31);
    EXPECT_EQ(extraClips, steps(12, 32) - deep);
}

TEST(MusicSelection, EarlierSiblingDrawUpdatesARollingSelection) {
    Score s;
    // Two placements of the same queue reach the last selector at .5 and .4.
    const auto root = OverlappingQueues(s, 2);
    enum Pass { Together, Rolling, Sliced, SingleStep };
    for (const auto pass : {Together, Rolling, Sliced, SingleStep}) {
        SCOPED_TRACE(pass);
        TreePlan p;
        ASSERT_EQ(VN_OK, LocateAt(s.Read(), s.Start(root, pass == Together ? .55 : .05), {}, p));
        if (pass != Together) {
            ASSERT_EQ(4u, p.leaves.size());
            ASSERT_EQ(4u, p.selections.size());
            const auto reads = s.nodeReads;
            const auto work = pass == Sliced ? U64{1} : forever;
            for (int i = 0; i < 20 && s.nodeReads == reads; ++i)
                ASSERT_EQ(VN_OK, Advance(s.Read(), p, {0, At(.15), work}, {}, p));
            ASSERT_GT(s.nodeReads, reads);
            EXPECT_EQ(pass == Sliced, p.moreWork);
            const auto budget = pass == SingleStep ? U64{1} : forever;
            for (int i = 0; i < 50; ++i) {
                const auto before = s.soundReads;
                ASSERT_EQ(VN_OK, Advance(s.Read(), p, {0, At(.55), budget}, {}, p));
                EXPECT_LE(s.soundReads - before, budget);
                if (!p.moreWork) break;
            }
        }
        ASSERT_FALSE(p.moreWork);
        ASSERT_EQ(6u, p.selections.size());
        EXPECT_EQ(At(.4), p.selections[4].start);
        EXPECT_EQ(0u, p.selections[4].row);
        EXPECT_EQ(At(.5), p.selections[5].start);
        EXPECT_EQ(1u, p.selections[5].row);
        const auto last = std::find_if(p.leaves.begin(), p.leaves.end(), [&](const auto& leaf) {
            return leaf.need.instance == p.selections[5].instance;
        });
        ASSERT_NE(p.leaves.end(), last);
        EXPECT_EQ(2u, last->need.leaf.sound.low);
        EXPECT_FALSE(SelectionNeedsRefresh(p, {}));
        SelectionHistory history;
        EXPECT_EQ(VN_OK, ReserveSelections(p, history));
    }
}

TEST(MusicSelection, OverlappingClipsKeepTheDrawThatActuallyChoseEachRow) {
    for (U32 count : {3u, 4u, 6u}) for (bool seek : {false, true}) {
        SCOPED_TRACE(count);
        SCOPED_TRACE(seek);
        Score s;
        const auto root = OverlappingQueues(s, count);
        TreePlan p;
        SelectionHistory history;
        auto request = s.Start(root, seek ? .8 : .05);
        if (seek) {
            request.mode = StartMode::Position;
            request.position = At(.05);
        }
        ASSERT_EQ(VN_OK, LocateAt(s.Read(), request, history, p));
        if (!seek) {
            ASSERT_EQ(VN_OK, ReserveSelections(p, history));
            ASSERT_EQ(VN_OK, Advance(s.Read(), p, {0, At(.8)}, history, p));
        }
        ASSERT_FALSE(p.moreWork);
        ASSERT_EQ(count * 3, p.selections.size());
        // Every selector is a two-row sequence. Same-frame draws also
        // consume a turn, including those reserved on the previous pass.
        for (const auto& draw : p.selections) EXPECT_EQ(draw.expectedVersion % 2, draw.row);
        EXPECT_FALSE(SelectionNeedsRefresh(p, history));
        EXPECT_EQ(VN_OK, ReserveSelections(p, history));
    }
}

TEST(MusicSelection, RepeatedNestedSinglesDrawInOrderAndKeepTheirIndependentTickets) {
    Score s;
    const auto leaf = s.Group(Mode::Single, {s.Sound(1), s.Sound(1)});
    const auto item = s.Group(Mode::Single, {leaf});
    const auto root = s.Group(Mode::Queue, {item});
    s.rows.back().repeat.total = 3;
    TreePlan p;
    SelectionHistory h;
    ASSERT_EQ(VN_OK, LocateAt(s.Read(), s.Start(root, 4), h, p));
    ASSERT_EQ(3u, p.leaves.size());
    EXPECT_EQ(1u, p.leaves[0].need.leaf.sound.low);
    EXPECT_EQ(2u, p.leaves[1].need.leaf.sound.low);
    EXPECT_EQ(1u, p.leaves[2].need.leaf.sound.low);
    EXPECT_EQ(6u, p.selections.size());
    ASSERT_EQ(VN_OK, ReserveSelections(p, h));
    StartedThrough(p, At(4), h);
    ASSERT_EQ(2u, h.committed.size());
    for (const auto& state : h.committed) EXPECT_EQ(3u, state.draws);
}

TEST(MusicSelection, SeekToARepeatOnlyRecordsTheRowThatActuallyStarts) {
    for (const auto order : {Order::Sequence, Order::Random}) {
        Score s;
        const auto root = s.Group(Mode::Queue, {s.Sound(1), s.Sound(1), s.Sound(1)});
        auto& config = s.containers[0];
        config.order = order;
        config.discipline = harken::RandomDisciplineV1::Rotation;
        config.resumeFromLast = 1;
        config.avoidLastN = 1;
        for (auto& row : s.rows) row.repeat.total = 3;
        auto request = Firing(s, root, 1);
        request.mode = StartMode::Position;
        request.position = At(4.25);
        SelectionHistory h;
        TreePlan plan;
        ASSERT_EQ(VN_OK, LocateAt(s.Read(), request, h, plan));
        ASSERT_FALSE(plan.leaves.empty());
        EXPECT_EQ(At(0.25), plan.leaves.front().need.source.sourceStartFrame);
        ASSERT_EQ(VN_OK, ReserveSelections(plan, h));
        StartedThrough(plan, At(0.5), h);
        ASSERT_EQ(1u, h.committed.size());
        EXPECT_EQ(1u, h.committed.front().draws);
        EXPECT_EQ(plan.leaves.front().need.leaf.sound.low - 1, h.committed.front().lastRow);
        EXPECT_EQ(1u, h.committed.front().recent.size());
        if (order == Order::Random) EXPECT_EQ(2u, h.committed.front().remaining.size());
        TreePlan restart;
        ASSERT_EQ(VN_OK, LocateAt(s.Read(), Firing(s, root, 2), h, restart));
        ASSERT_GE(restart.instances.size(), 2u);
        EXPECT_EQ(0u, restart.instances[1].repeat);
        EXPECT_EQ(h.committed.front().lastRow, restart.instances[1].row);
        EXPECT_EQ(0u, restart.leaves.at(0).need.source.sourceStartFrame);
    }
}

TEST(MusicSelection, InterleavedRootsDropDisplacedReservationsBeforeChoosingTheNextRow) {
    Score s;
    const auto single = s.Group(Mode::Single, {s.Sound(.25), s.Sound(.25), s.Sound(.25)});
    const auto pair = [&](double first, double second) {
        const auto track = s.Lane(single, first, .25, 4, false);
        auto clip = s.clips.back();
        clip.clipId.low = s.clips.size() + 1;
        clip.occurrenceOrdinal = clip.placementOrdinal = 1;
        clip.start = Ns(second);
        s.clips.push_back(clip);
        s.tracks.back().clips.count = 2;
        return track;
    };
    const auto middle = pair(2, 2.5);
    const auto outer = pair(1, 3);
    SelectionHistory history;
    TreePlan a, b;
    auto request = Firing(s, middle, 1);
    request.service.through = At(4);
    ASSERT_EQ(VN_OK, LocateAt(s.Read(), request, history, a));
    ASSERT_EQ(VN_OK, ReserveSelections(a, history));
    ASSERT_EQ(2u, history.pending.size());
    request = Firing(s, outer, 2);
    request.service.through = At(4);
    ASSERT_EQ(VN_OK, LocateAt(s.Read(), request, history, b));
    ASSERT_EQ(2u, b.selections.size());
    EXPECT_EQ(1u, b.selections.back().row);
    ASSERT_EQ(VN_OK, ReserveSelections(b, history));
    EXPECT_TRUE(SelectionNeedsRefresh(a, history));
    EXPECT_FALSE(SelectionNeedsRefresh(b, history));
}

TEST(MusicSelection, ReplacingThePreviousDrawPreservesRandomAvoidanceAcrossRoots) {
    Score s;
    const auto single = s.Group(Mode::Single, {s.Sound(.25), s.Sound(.25)});
    s.containers.back().order = Order::Random;
    s.containers.back().avoidLastN = 1;
    const auto middle = s.Lane(single, 2, .25, 4, false);
    const auto live = s.Group(Mode::Match, {s.Part(8), single}, {Switch(ExitAt::NextBeat)});
    const auto root = s.Lane(live, 0, 4, 4, false);
    s.children.push_back({1, single});
    s.nodes.back().children.count = 2;
    auto clip = s.clips.back();
    clip.start = Ns(3);
    clip.duration = Ns(.25);
    clip.childOrdinal = clip.occurrenceOrdinal = clip.placementOrdinal = 1;
    clip.clipId.low = s.clips.size() + 1;
    s.clips.push_back(clip);
    s.tracks.back().clips.count = 2;
    SelectionHistory history;
    TreePlan a, b;
    auto request = Firing(s, middle, 1);
    request.service.through = At(4);
    ASSERT_EQ(VN_OK, LocateAt(s.Read(), request, history, a));
    ASSERT_EQ(VN_OK, ReserveSelections(a, history));
    request = Firing(s, root, 2);
    request.identity.callerSeed = 1;
    request.service.through = At(4);
    ASSERT_EQ(VN_OK, LocateAt(s.Read(), request, history, b));
    ASSERT_EQ(VN_OK, ReserveSelections(b, history));
    StartedThrough(b, 1, history);
    Motive m;
    m.service = {At(.75), At(4)};
    m.received = m.due = At(.75);
    s.values[0] = 1;
    ASSERT_EQ(VN_OK, Reconcile(s.Read(), b, m, history, b));
    ASSERT_EQ(2u, b.selections.size());
    ASSERT_EQ(VN_OK, ReserveSelections(b, history));
    EXPECT_NE(b.selections[0].row, b.selections[1].row);
}

TEST(MusicSelection, EarlierReservationPreemptsOnlyLaterUnstartedDrawsAndCanBeWithdrawn) {
    Score s;
    const auto single = s.Group(Mode::Single, {s.Sound(1), s.Sound(1), s.Sound(1)});
    for (const bool cancel : {false, true}) {
        SelectionHistory h;
        TreePlan active, later, earlier;
        ASSERT_EQ(VN_OK, LocateAt(s.Read(), Firing(s, single, 1), h, active));
        ASSERT_EQ(VN_OK, ReserveSelections(active, h));
        StartedThrough(active, 1, h);
        auto deferred = Firing(s, single, 2);
        deferred.service = {At(10), At(11)};
        ASSERT_EQ(VN_OK, LocateAt(s.Read(), deferred, h, later));
        ASSERT_EQ(VN_OK, ReserveSelections(later, h));
        EXPECT_EQ(1u, later.selections.at(0).row);
        auto fast = Firing(s, single, 3);
        fast.service = {At(1), At(2)};
        ASSERT_EQ(VN_OK, LocateAt(s.Read(), fast, h, earlier));
        ASSERT_EQ(VN_OK, ReserveSelections(earlier, h));
        EXPECT_FALSE(SelectionNeedsRefresh(earlier, h));
        EXPECT_FALSE(SelectionNeedsRefresh(active, h));
        EXPECT_TRUE(SelectionNeedsRefresh(later, h));
        EXPECT_EQ(VN_STALE_HANDLE, ReserveSelections(later, h));
        ASSERT_EQ(1u, h.committed.at(0).draws);
        if (cancel) {
            AbandonSelections(earlier.selections[0].attempt, h);
            EXPECT_EQ(VN_STALE_HANDLE, ReserveSelections(earlier, h));
        } else StartedThrough(earlier, At(2), h);
        EXPECT_TRUE(SelectionNeedsRefresh(later, h));
        EXPECT_EQ(cancel ? 1u : 2u, h.committed.at(0).draws);
        ASSERT_TRUE(h.pending.empty());
        const auto stale = later;
        ASSERT_EQ(VN_OK, RefreshSelections(s.Read(), later, deferred.service, h, later));
        ASSERT_EQ(VN_OK, ReserveSelections(later, h));
        EXPECT_FALSE(SelectionNeedsRefresh(later, h));
        EXPECT_EQ(cancel ? 1u : 2u, later.selections.at(0).row);
        EXPECT_NE(stale.selections[0].attempt, later.selections[0].attempt);
        for (const auto& event : stale.events)
            if (event.kind == EventKind::Start) EXPECT_EQ(VN_STALE_HANDLE, ApplyReceipt(later, {event, event.frame}, h));
        StartedThrough(later, At(11), h);
        EXPECT_EQ(cancel ? 2u : 3u, h.committed.at(0).draws);
        EXPECT_TRUE(h.pending.empty());
    }
}

TEST(MusicPlan, Case5ShortLookaheadKeepsTheNextGridAcrossARepeatAndClipsAPostponedExit) {
    for (auto exit : {ExitAt::NextBar, ExitAt::NextBeat, ExitAt::ExitPoint}) {
        for (const bool post : {false, true}) {
            Score s;
            auto explore = s.Group(Mode::Queue, {s.Part(16, 0, 2)});
            s.rows.back().repeat.infinite = 1;
            auto battle = s.Group(Mode::Queue, {s.Part(16, .5, 1)});
            s.rows.back().repeat.infinite = 1;
            auto enter = Switch(exit, EnterAt::EntryPoint, 0, 1);
            enter.postExit = post;
            enter.fadeOut = {1, absent, Ns(-.5), 500000000};
            auto world = s.Group(Mode::Match, {explore, battle}, {enter, Rule{}});
            TreePlan p;
            ASSERT_EQ(VN_OK, LocateAt(s.Read(), s.Start(world, .032), {}, p));
            const auto when = exit == ExitAt::ExitPoint ? 15.7 : 15.75;
            Played(p, when);
            s.values[0] = 1;
            Motive m;
            m.service = {At(when), At(when) + 1536};
            m.received = m.due = At(when);
            ASSERT_EQ(VN_OK, Reconcile(s.Read(), p, m, {}, p));
            const auto& transition = p.changes.back();
            const double sync = exit == ExitAt::NextBar ? 18 : exit == ExitAt::NextBeat ? 16.5 : 16.2;
            EXPECT_EQ(At(sync), transition.sync);
            EXPECT_EQ(At(sync - .5), transition.lock);
            EXPECT_EQ(Reason::Postponed, transition.timingReason);
            EXPECT_EQ(At(post || exit != ExitAt::ExitPoint ? sync : 16), transition.sourceEnd);
            ASSERT_FALSE(p.leaves.empty());
            EXPECT_EQ(At(post ? sync : 16), p.leaves[0].need.required.last);
            if (exit != ExitAt::ExitPoint) {
                const auto next = std::find_if(p.leaves.begin(), p.leaves.end(), [](const auto& leaf) {
                    return leaf.need.leaf.sound.low == 1 && leaf.need.required.first == At(16);
                });
                ASSERT_NE(next, p.leaves.end());
                EXPECT_EQ(At(sync), next->need.required.last);
            }
        }
    }
}

TEST(MusicPlan, Case5ThirdPickupAlreadyStartedStopsOnItsBodyWhilePreviousTailFinishes) {
    Score s;
    auto explore = s.Group(Mode::Queue, {s.Part(16, 0, 2)});
    s.rows.back().repeat.infinite = 1;
    auto battle = s.Group(Mode::Queue, {s.Part(16, .5, 1)});
    s.rows.back().repeat.infinite = 1;
    auto enter = Switch(ExitAt::NextBar, EnterAt::EntryPoint, 0, 1);
    enter.fadeOut = {1, absent, Ns(-.5), 500000000};
    auto world = s.Group(Mode::Match, {explore, battle}, {enter, Rule{}});
    TreePlan p;
    ASSERT_EQ(VN_OK, LocateAt(s.Read(), s.Start(world, .032), {}, p));
    ASSERT_EQ(VN_OK, Set(s, p, 0, 1, 4.5));
    for (const double time : {5.5, 6., 21.5, 22., 37.5}) {
        Played(p, time);
        ASSERT_EQ(VN_OK, Advance(s.Read(), p, {At(time), At(time) + 1536}, {}, p));
    }
    ASSERT_EQ(VN_OK, Set(s, p, 0, 0, 37.75));
    EXPECT_EQ(At(38), p.changes.back().sync);
    EXPECT_EQ(At(39), p.changes.back().sourceEnd);
    for (const auto& leaf : p.leaves) {
        if (leaf.need.leaf.sound.low != 2) continue;
        EXPECT_EQ(leaf.need.required.first == At(37.5) ? At(38) : At(39), leaf.need.required.last);
    }
    Played(p, 39);
    ASSERT_EQ(VN_OK, Advance(s.Read(), p, {At(40), At(57)}, {}, p));
    for (const auto& leaf : p.leaves) EXPECT_NE(2u, leaf.need.leaf.sound.low);
}

struct Shape {
    std::vector<harken::CurvePoint> points;
    std::vector<harken::CurveHandlePair> handles;
    std::vector<GainCurve> curves;
    Shape() {
        for (unsigned k = 0; k <= 16; ++k) {
            const float x = static_cast<float>(k) / 16;
            points.push_back({x, 1.0f - x * x});
            if (k) {
                const auto& prev = points[k - 1];
                handles.push_back({prev.x, prev.y, x, points.back().y});
            }
        }
        curves.push_back({77, {0, 17}, {0, 16}});
    }
    void Attach(Score& s) {
        s.view.curves = curves;
        s.view.points = points;
        s.view.handles = handles;
    }
};

TEST(MusicPlan, LongCurveUsesTheSameKnotsForBlendAndTransition) {
    Score s;
    const auto root = s.Group(Mode::Blend, {s.Sound(10)});
    s.regions[0].leftCurve = 0;
    s.values[0] = .5f;
    auto read = s.Read();
    Shape shape;
    shape.Attach(s);
    GainWindow fade;
    fade.first = 0;
    fade.last = At(1);
    fade.kind = GainKind::FadeOut;
    fade.to = 0;
    fade.program = &s.view;
    fade.curve = 0;
    EXPECT_NEAR(.75f, EvaluateGain(fade, At(.5)), .00001f);
    TreePlan plan;
    ASSERT_EQ(VN_OK, LocateAt(read, s.Start(root), {}, plan));
    ASSERT_EQ(1u, plan.leaves.size());
    EXPECT_NEAR(.75f, EvaluateGain(plan.leaves.front(), At(.5)), .00001f);
}

TEST(MusicSelection, FutureClipReplacesTheProvisionalDrawWithoutCommittingIt) {
    Score s;
    const auto match = s.Group(Mode::Match, {s.Sound(2), s.Sound(2)}, {}, Response::Fixed);
    const auto single = s.Group(Mode::Single, {match});
    s.containers.back().order = Order::Random;
    const auto track = s.Lane(single, 2, 2, 4, false);
    TreePlan p;
    SelectionHistory history;
    ASSERT_EQ(VN_OK, LocateAt(s.Read(), s.Start(track, 5), history, p));
    ASSERT_EQ(VN_OK, ReserveSelections(p, history));
    StartedThrough(p, 1, history);
    ASSERT_EQ(1u, history.pending.size());
    const auto pending = history.pending.front();
    Motive motive;
    motive.service = {At(1), At(5)};
    motive.received = motive.due = At(1);
    s.values[0] = 1;
    ASSERT_EQ(VN_OK, Reconcile(s.Read(), p, motive, history, p));
    ASSERT_EQ(1u, p.selections.size());
    EXPECT_TRUE(history.committed.empty());
    EXPECT_NE(pending.attempt, p.selections.front().attempt);
    EXPECT_EQ(0u, p.selections.front().expectedVersion);
    ASSERT_EQ(1u, p.leaves.size());
    EXPECT_EQ(2u, p.leaves.front().need.leaf.sound.low);
    AbandonSelections(pending.attempt, history);
    ASSERT_EQ(VN_OK, ReserveSelections(p, history));
    StartedThrough(p, At(2.1), history);
    ASSERT_EQ(1u, history.committed.size());
    EXPECT_EQ(1u, history.committed.front().draws);
}

TEST(MusicLocate, SeekingPastEntrySkipsExpiredConditionalPickupMedia) {
    Score s;
    const auto zone = s.Group(Mode::Match, {s.Sound(.25)}, {}, Response::Fixed);
    const auto pickup = s.Lane(zone, -.25, .25, 0, true);
    const auto body = s.Lane(s.Sound(2), 0, 2, 0, true);
    const auto root = s.Group(Mode::Queue, {s.Section(2, {pickup, body}, .25)});
    for (bool matched : {false, true}) {
        s.values[0] = matched ? 0.f : 1.f;
        auto request = s.Start(root, 1);
        TreePlan direct, seek;
        ASSERT_EQ(VN_OK, LocateAt(s.Read(), request, {}, direct));
        ASSERT_FALSE(direct.instances.empty());
        EXPECT_EQ(matched ? static_cast<I64>(At(.25)) : 0, direct.instances.front().entry);
        request.mode = StartMode::Position;
        request.position = At(.5);
        s.soundReads = 0;
        ASSERT_EQ(VN_OK, LocateAt(s.Read(), request, {}, seek));
        EXPECT_EQ(request.position, seek.origin.position);
        EXPECT_EQ(1u, s.soundReads);
        ASSERT_EQ(1u, seek.leaves.size());
        EXPECT_EQ(At(.5), seek.leaves.front().need.source.sourceStartFrame);
    }
}

TEST(MusicLocate, ContainerSeekClampsToTheAudiblePickupAtTheFadeBoundary) {
    for (int frames : {5999, 6000, 6001, 12000}) {
        SCOPED_TRACE(frames);
        Score s;
        const auto pickup = s.Lane(s.Sound(frames / 48000.), -.25, .25, 0, true);
        const auto body = s.Lane(s.Sound(2), 0, 2, 0, true);
        Rule enter{};
        enter.preEntry = 1;
        enter.fadeIn = {1, absent, Ns(-.125), 125000000};
        const auto root = s.Group(Mode::Queue, {s.Section(2, {pickup, body}, .25)}, {enter});
        auto request = s.Start(root, 1);
        TreePlan plan;
        ASSERT_EQ(VN_OK, LocateAt(s.Read(), request, {}, plan));
        ASSERT_FALSE(plan.instances.empty());
        const I64 first = frames <= 6000 ? 0 : -6000;
        EXPECT_EQ(-first, plan.instances.front().entry);
        request.mode = StartMode::Position;
        for (I64 position : std::array<I64, 4>{INT64_MIN, -6000, -3000, 24000}) {
            SCOPED_TRACE(position);
            request.position = position;
            s.soundReads = 0;
            ASSERT_EQ(VN_OK, LocateAt(s.Read(), request, {}, plan));
            ASSERT_FALSE(plan.instances.empty());
            EXPECT_EQ(std::max(position, first), plan.origin.position);
            EXPECT_EQ(-plan.origin.position, plan.instances.front().entry);
            if (position >= 0) {
                EXPECT_EQ(1u, s.soundReads);
                ASSERT_EQ(1u, plan.leaves.size());
                EXPECT_EQ(position, plan.leaves.front().need.source.sourceStartFrame);
            }
        }
    }
}

TEST(MusicSelection, AnEmptyChildOfASingleIsDrawnLikeAnyOther) {
    enum Policy { Sequence, Shuffle, Draw };
    for (auto policy : {Sequence, Shuffle, Draw}) {
        SCOPED_TRACE(policy);
        Score s;
        const auto zone = s.Group(Mode::Match, {s.Sound(1)}, {}, Response::Fixed);
        s.values[0] = 1;
        const auto root = s.Group(Mode::Single, {s.Sound(1), zone, s.Sound(1)});
        auto& c = s.containers.back();
        if (policy != Sequence) {
            c.order = Order::Random;
            c.discipline = policy == Draw ? harken::RandomDisciplineV1::Draw : harken::RandomDisciplineV1::Rotation;
            c.avoidLastN = 2;
        }
        SelectionHistory history;
        std::set<U32> rows;
        for (U64 play = 1; play <= 9; ++play) {
            TreePlan p;
            ASSERT_EQ(VN_OK, LocateAt(s.Read(), Firing(s, root, play), history, p));
            ASSERT_EQ(1u, p.selections.size());
            const auto row = p.selections.front().row;
            EXPECT_EQ(row == 1 ? 0u : 1u, p.leaves.size());
            rows.insert(row);
            ASSERT_EQ(VN_OK, ReserveSelections(p, history));
            StartedThrough(p, 1, history);
            ASSERT_EQ(1u, history.committed.size());
            EXPECT_EQ(play, history.committed.front().draws);
            if (play % 3) continue;
            EXPECT_EQ(3u, rows.size());
            rows.clear();
        }
    }
}

TEST(MusicSelection, SingleTakesEmptyRowsInTurnAndHonorsTheAuthoredEnd) {
    for (bool wrap : {false, true}) {
        SCOPED_TRACE(wrap);
        Score s;
        const auto root = s.Group(Mode::Single, {s.Section(0, {}), s.Sound(1), s.Section(0, {}), s.Sound(1)});
        if (!wrap) s.containers.back().sequenceEnd = harken::SequenceEndPolicyV1::StopAtEnd;
        s.rows[0].repeat = {0, 1};
        s.rows[1].repeat.total = 2;
        s.rows[2].repeat.total = 3;
        SelectionHistory history;
        for (U64 serial = 1; serial <= 6; ++serial) {
            auto request = Firing(s, root, serial);
            request.service = {At(3) * (serial - 1), At(3) * serial, 1};
            TreePlan p;
            ASSERT_EQ(VN_OK, LocateAt(s.Read(), request, history, p));
            for (int step = 0; p.moreWork && step < 32; ++step)
                ASSERT_EQ(VN_OK, Advance(s.Read(), p, request.service, history, p));
            ASSERT_FALSE(p.moreWork);
            if (!wrap && serial > 4) {
                EXPECT_TRUE(p.leaves.empty());
                EXPECT_TRUE(p.selections.empty());
                EXPECT_EQ(4u, history.committed.front().draws);
                continue;
            }
            const auto row = static_cast<U32>((serial - 1) % 4);
            ASSERT_EQ(1u, p.selections.size());
            EXPECT_EQ(row, p.selections.front().row);
            EXPECT_EQ(row % 2 ? s.rows[row].repeat.total : 0u, p.leaves.size());
            ASSERT_EQ(VN_OK, ReserveSelections(p, history));
            StartedThrough(p, request.service.through, history);
            ASSERT_EQ(1u, history.committed.size());
            EXPECT_EQ(serial, history.committed.front().draws);
        }
    }
}

TEST(MusicSelection, SingleGoesOnThroughItsRowsWhileNoneHasABody) {
    for (auto order : {Order::Sequence, Order::Random}) {
        Score s;
        const auto zone = s.Group(Mode::Match, {s.Sound(1)}, {}, Response::Fixed);
        const auto root = s.Group(Mode::Single, {zone, s.Section(0, {}), s.Section(0, {})});
        s.containers.back().order = order;
        s.containers.back().discipline = harken::RandomDisciplineV1::Rotation;
        SelectionHistory history;
        for (U64 play = 1; play <= 6; ++play) {
            s.values[0] = play <= 3 ? 1.f : 0.f;
            TreePlan p;
            ASSERT_EQ(VN_OK, LocateAt(s.Read(), Firing(s, root, play), history, p));
            ASSERT_EQ(1u, p.selections.size());
            EXPECT_EQ(play > 3 && p.selections.front().row == 0 ? 1u : 0u, p.leaves.size());
            ASSERT_EQ(VN_OK, ReserveSelections(p, history));
            StartedThrough(p, 1, history);
            EXPECT_EQ(play, history.committed.front().draws);
        }
        // The zone was drawn once in each round, and could be heard in the second.
        EXPECT_EQ(0u, history.committed.front().lastRow);
    }
}

TEST(MusicSelection, ShuffleTakesEveryRowOncePerPassWhetherItHasABodyOrNot) {
    Score s;
    const auto root = s.Group(Mode::Queue, {s.Sound(1), s.Section(0, {}), s.Sound(1)});
    auto& c = s.containers.back();
    c.order = Order::Random;
    c.discipline = harken::RandomDisciplineV1::Rotation;
    c.queueLoop = {2, 0};
    s.rows[0].repeat = s.rows[2].repeat = {2, 0};
    for (U64 seed = 1; seed <= 8; ++seed) {
        auto request = s.Start(root, 13);
        request.identity.callerSeed = seed;
        TreePlan p;
        ASSERT_EQ(VN_OK, LocateAt(s.Read(), request, {}, p));
        ASSERT_EQ(8u, p.leaves.size());
        EXPECT_EQ(At(8), p.instances.front().window.last);
        for (unsigned n = 0; n < 8; n += 4)
            EXPECT_NE(p.leaves[n].need.leaf.sound, p.leaves[n + 2].need.leaf.sound);
        EXPECT_EQ(6u, p.selections.back().proposed.draws);
        request.mode = StartMode::Position;
        request.position = At(7.5);
        ASSERT_EQ(VN_OK, LocateAt(s.Read(), request, {}, p));
        ASSERT_EQ(1u, p.leaves.size());
        EXPECT_EQ(At(.5), p.leaves.front().need.required.last);
    }
}

TEST(MusicSelection, AvoidanceCountsAnEmptyRow) {
    Score s;
    const auto root = s.Group(Mode::Queue, {s.Sound(1), s.Section(0, {}), s.Sound(1)});
    auto& c = s.containers.back();
    c.order = Order::Random;
    c.discipline = harken::RandomDisciplineV1::Rotation;
    c.avoidLastN = 1;
    SelectionHistory history;
    bool first = false, afterEmpty = false;
    for (U64 serial = 1; serial <= 32; ++serial) {
        auto request = Firing(s, root, serial);
        request.service.now = At(4) * (serial - 1);
        request.service.through = request.service.now + At(4);
        TreePlan p;
        ASSERT_EQ(VN_OK, LocateAt(s.Read(), request, history, p));
        ASSERT_EQ(2u, p.leaves.size());
        EXPECT_NE(p.leaves[0].need.leaf.sound, p.leaves[1].need.leaf.sound);
        const auto& next = p.selections.front();
        if (next.proposed.version == next.expectedVersion + 1 && serial > 1) {
            // It was drawn right after the last draw of the previous pass.
            const auto last = history.committed.front().recent.back();
            EXPECT_NE(last, next.row);
            first = true;
            afterEmpty |= last == 1 && history.committed.front().lastRow == next.row;
        }
        ASSERT_EQ(VN_OK, ReserveSelections(p, history));
        StartedThrough(p, request.service.through, history);
        EXPECT_EQ(3 * serial, history.committed.front().draws);
    }
    EXPECT_TRUE(first);
    EXPECT_TRUE(afterEmpty); // The same sound can follow itself with the empty row between.
}

TEST(MusicSelection, RepeatsWithoutABodyLeaveTheirTimeToTheNextRow) {
    for (auto discipline : {harken::RandomDisciplineV1::Rotation, harken::RandomDisciplineV1::Draw}) {
        Score s;
        const auto zone = s.Group(Mode::Match, {s.Sound(1)}, {}, Response::Fixed);
        const auto root = s.Group(Mode::Queue, {zone, s.Sound(1), s.Sound(1)});
        auto& c = s.containers.back();
        c.order = Order::Random;
        c.discipline = discipline;
        c.avoidLastN = c.resumeFromLast = 1;
        for (U32 n = 0; n < 3; ++n) s.rows[c.rows.first + n].repeat = {2, 0};
        auto request = s.Start(root, 8);
        TreePlan p;
        SelectionHistory history;
        for (U64 seed = 1; seed <= 64; ++seed) {
            request.identity.callerSeed = seed;
            ASSERT_EQ(VN_OK, LocateAt(s.Read(), request, history, p));
            ASSERT_FALSE(p.selections.empty());
            if (p.selections.front().row == 0) break;
        }
        ASSERT_EQ(0u, p.selections.front().row);
        ASSERT_EQ(VN_OK, ReserveSelections(p, history));
        StartedThrough(p, 1, history);
        s.values[0] = 1;
        Motive m;
        m.service = {At(.25), At(8)};
        m.received = m.due = At(.25);
        ASSERT_EQ(VN_OK, Reconcile(s.Read(), p, m, history, p));
        // An independent draw can take the empty row once more.
        const bool all = discipline == harken::RandomDisciplineV1::Rotation || p.leaves.size() > 3;
        ASSERT_EQ(all ? 5u : 3u, p.leaves.size());
        EXPECT_EQ(p.leaves[1].need.leaf.sound, p.leaves[2].need.leaf.sound);
        if (all) {
            EXPECT_NE(p.leaves[1].need.leaf.sound, p.leaves[3].need.leaf.sound);
            EXPECT_EQ(p.leaves[3].need.leaf.sound, p.leaves[4].need.leaf.sound);
        }
        ASSERT_EQ(VN_OK, ReserveSelections(p, history));
        StartedThrough(p, At(1.25), history);
        ASSERT_EQ(1u, history.committed.size());
        EXPECT_EQ(2u, history.committed.front().draws);
        EXPECT_NE(0u, history.committed.front().lastRow);
        for (const auto& ticket : p.selections) AbandonSelections(ticket.attempt, history);
        s.values[0] = 0;
        auto again = Firing(s, root, 2);
        again.service = {At(2), At(8)};
        TreePlan restart;
        ASSERT_EQ(VN_OK, LocateAt(s.Read(), again, history, restart));
        ASSERT_FALSE(restart.leaves.empty());
        EXPECT_EQ(p.leaves[1].need.leaf.sound, restart.leaves.front().need.leaf.sound);
        EXPECT_EQ(0u, restart.leaves.front().need.source.sourceStartFrame);
    }
}

TEST(MusicLocate, ZeroBodyTailCannotHideAnAudibleBlendMember) {
    for (bool reverse : {false, true}) {
        for (double tail : {1., 2.}) {
            Score s;
            const auto body = s.Sound(1);
            const auto empty = s.Section(0, {}, 0, tail);
            const auto blend = s.Group(Mode::Blend, {reverse ? empty : body, reverse ? body : empty}, {},
                                       Response::Fixed);
            s.regions[1] = s.regions[0];
            const auto root = s.Group(Mode::Queue, {blend, s.Sound(1)});
            TreePlan p;
            ASSERT_EQ(VN_OK, LocateAt(s.Read(), s.Start(root, 5), {}, p));
            ASSERT_EQ(2u, p.leaves.size());
            EXPECT_EQ(body.stableId, p.leaves[0].need.leaf.sound);
            EXPECT_EQ(0u, p.leaves[0].need.required.first);
            EXPECT_EQ(At(tail), p.leaves[1].need.required.first);
        }
    }
}

TEST(MusicSelection, QueueSkippedRandomReplaysTheUncommittedDraw) {
    for (const auto discipline : {harken::RandomDisciplineV1::Rotation, harken::RandomDisciplineV1::Draw}) {
        Score s;
        const auto b = s.Group(Mode::Match, {s.Sound(2)}, {}, Response::Fixed);
        const auto c = s.Group(Mode::Match, {s.Sound(2)}, {}, Response::Fixed);
        const auto root = s.Group(Mode::Queue, {s.Sound(2), b, c, s.Sound(2)});
        auto& group = s.containers.back();
        group.order = Order::Random;
        group.discipline = discipline;
        group.avoidLastN = 1;
        auto request = s.Start(root, 5);
        bool checked = false;
        for (U64 seed = 1; seed <= 128 && !checked; ++seed) {
            request.identity.callerSeed = seed;
            SelectionHistory history;
            TreePlan expected, p;
            s.values = {0, 0};
            ASSERT_EQ(VN_OK, LocateAt(s.Read(), request, {}, expected));
            ASSERT_GE(expected.selections.size(), 2u);
            if (expected.selections[0].row != 0 || expected.selections[1].row != 2) continue;
            s.values = {1, 1};
            ASSERT_EQ(VN_OK, LocateAt(s.Read(), request, history, p));
            ASSERT_GE(p.selections.size(), 2u);
            ASSERT_EQ(0u, p.selections[0].row);
            ASSERT_NE(2u, p.selections[1].row);
            ASSERT_EQ(VN_OK, ReserveSelections(p, history));
            StartedThrough(p, 1, history);
            const auto previous = p.selections[1].attempt;
            const auto first = p.leaves.front().need.leaf.id;
            Motive motive;
            motive.service = {At(.75), At(5)};
            motive.received = motive.due = At(.75);
            s.values[1] = 0;
            ASSERT_EQ(VN_OK, Reconcile(s.Read(), p, motive, history, p));
            ASSERT_GE(p.selections.size(), 2u);
            EXPECT_EQ(first, p.leaves.front().need.leaf.id);
            EXPECT_EQ(2u, p.selections[1].row);
            EXPECT_EQ(1u, p.selections[1].expectedVersion);
            EXPECT_EQ(2u, p.selections[1].proposed.draws);
            AbandonSelections(previous, history);
            ASSERT_EQ(VN_OK, ReserveSelections(p, history));
            StartedThrough(p, At(2.1), history);
            ASSERT_EQ(1u, history.committed.size());
            EXPECT_EQ(2u, history.committed.front().draws);
            EXPECT_EQ(2u, history.committed.front().lastRow);
            checked = true;
        }
        EXPECT_TRUE(checked);
    }
}

TEST(MusicSelection, SharedShuffleDropsOldExclusionsEvenWhenAnotherRootDrawsAfterReset) {
    enum Reset { Immediate, Scheduled, Applied };
    for (auto reset : {Immediate, Scheduled, Applied})
    for (U32 repeats : {1u, 4u}) {
        SCOPED_TRACE(reset);
        SCOPED_TRACE(repeats);
        Score s;
        const auto root = s.Group(Mode::Queue, {s.Sound(1), s.Sound(1), s.Sound(1)});
        auto& config = s.containers.front();
        config.order = Order::Random;
        config.discipline = harken::RandomDisciplineV1::Rotation;
        config.memoryScope = harken::MemoryScopeV1::Global;
        for (auto& row : s.rows) row.repeat.total = repeats;
        SelectionHistory history;
        TreePlan running;
        auto request = Firing(s, root, 1);
        // Cover both a planned handoff and a cursor suspended inside a repeat.
        request.service.through = repeats == 1 ? At(3) : At(.25);
        ASSERT_EQ(VN_OK, LocateAt(s.Read(), request, history, running));
        ASSERT_EQ(VN_OK, ReserveSelections(running, history));
        StartedThrough(running, 1, history);
        ASSERT_EQ(1u, history.committed.size());
        const auto key = history.committed.front().key;
        const auto first = history.committed.front().lastRow;
        const SelectionReset command{key, At(.25), 2, 0};
        if (reset == Immediate) ASSERT_EQ(VN_OK, ResetSelection(key, history));
        else ASSERT_EQ(VN_OK, ReserveSelectionReset(command, history));

        // Find a new permutation in which the old row is due again.
        TreePlan other;
        for (U64 serial = 3; serial < 35; ++serial) {
            auto next = Firing(s, root, serial, 77);
            next.service = {At(.5), At(.75)};
            next.hardEnd = At(.75);
            ASSERT_EQ(VN_OK, LocateAt(s.Read(), next, history, other));
            ASSERT_EQ(1u, other.selections.size());
            const auto& order = other.selections.front().proposed.remaining;
            ASSERT_EQ(2u, order.size());
            if (order.front() == first) break;
        }
        const auto& order = other.selections.front().proposed.remaining;
        ASSERT_EQ(first, order.front());
        ASSERT_EQ(VN_OK, ReserveSelections(other, history));
        if (reset == Applied) ASSERT_EQ(VN_OK, ApplySelectionReset(command, history));
        if (reset != Scheduled) StartedThrough(other, At(.75), history);

        const Service service{At(.75), At(3 * repeats)};
        if (SelectionNeedsRefresh(running, history, service.through))
            ASSERT_EQ(VN_OK, RefreshSelections(s.Read(), running, service, history, running));
        ASSERT_EQ(VN_OK, Advance(s.Read(), running, service, history, running));
        ASSERT_EQ(3u, running.selections.size());
        EXPECT_EQ(first, running.selections[0].row);
        EXPECT_EQ(order[0], running.selections[1].row);
        EXPECT_EQ(order[1], running.selections[2].row);
        EXPECT_EQ(VN_OK, ReserveSelections(running, history));
    }
}

TEST(MusicSelection, ResetWhilePlayingRetainsTheSoundButRebuildsFutureRandomChoices) {
    for (const auto discipline : {harken::RandomDisciplineV1::Draw, harken::RandomDisciplineV1::Rotation}) {
        Score s;
        const auto root = s.Group(Mode::Queue, {s.Sound(1), s.Sound(1), s.Sound(1)});
        auto& config = s.containers.front();
        config.order = Order::Random;
        config.discipline = discipline;
        config.avoidLastN = 1;
        SelectionHistory h;
        TreePlan p;
        ASSERT_EQ(VN_OK, LocateAt(s.Read(), s.Start(root, 3), h, p));
        ASSERT_EQ(VN_OK, ReserveSelections(p, h));
        StartedThrough(p, 1, h);
        ASSERT_EQ(2u, h.pending.size());
        const auto first = p.leaves[0].need.leaf;
        const auto old = p.selections[1];
        ASSERT_EQ(VN_OK, ResetSelection(h.committed.at(0).key, h));
        ASSERT_TRUE(SelectionNeedsRefresh(p, h));
        ASSERT_EQ(VN_OK, RefreshSelections(s.Read(), p, {At(.25), At(3)}, h, p));
        EXPECT_FALSE(SelectionNeedsRefresh(p, h));
        ASSERT_EQ(3u, p.leaves.size());
        EXPECT_EQ(first, p.leaves[0].need.leaf);
        EXPECT_EQ(first.sound, p.leaves[1].need.leaf.sound);
        EXPECT_NE(first.sound, p.leaves[2].need.leaf.sound);
        ASSERT_EQ(VN_OK, ReserveSelections(p, h));
        ASSERT_EQ(2u, h.pending.size());
        EXPECT_NE(old.attempt, h.pending[0].attempt);
        StartedThrough(p, At(3), h);
        EXPECT_EQ(2u, h.committed[0].draws);
        EXPECT_TRUE(h.pending.empty());
    }
}

TEST(MusicSelection, WithdrawnMatchTargetDoesNotSpendASequenceChoice) {
    Score s;
    auto single = s.Group(Mode::Single, {s.Sound(1), s.Sound(1)});
    auto root = s.Group(Mode::Match, {s.Part(8), single}, {Switch(ExitAt::NextBar)});
    TreePlan p;
    SelectionHistory h;
    ASSERT_EQ(VN_OK, LocateAt(s.Read(), s.Start(root, 3), h, p));
    StartedThrough(p, 1, h);
    auto change = [&](float value, double when) {
        s.values[0] = value;
        Motive motive;
        motive.service = {At(when), At(3)};
        motive.received = motive.due = At(when);
        ASSERT_EQ(VN_OK, Reconcile(s.Read(), p, motive, h, p));
    };
    change(1, .5);
    ASSERT_EQ(VN_OK, ReserveSelections(p, h));
    ASSERT_EQ(1u, h.pending.size());
    const auto first = h.pending[0];
    change(0, 1);
    AbandonSelections(first.attempt, h);
    EXPECT_TRUE(h.pending.empty());
    EXPECT_TRUE(h.committed.empty());
    change(1, 1.5);
    ASSERT_EQ(VN_OK, ReserveSelections(p, h));
    ASSERT_EQ(1u, h.pending.size());
    EXPECT_EQ(first.row, h.pending[0].row);
    EXPECT_NE(first.attempt, h.pending[0].attempt);
    StartedThrough(p, At(2.5), h);
    StartedThrough(p, At(2.5), h);
    ASSERT_EQ(1u, h.committed.size());
    EXPECT_EQ(1u, h.committed[0].draws);
}

const PlannedLeaf* Audible(const TreePlan& p, U64 id, double at) {
    const auto i = std::find_if(p.leaves.begin(), p.leaves.end(), [&](const auto& leaf) {
        return leaf.need.leaf.sound.low == id && leaf.need.required.Contains(At(at));
    });
    return i == p.leaves.end() ? nullptr : &*i;
}

TEST(MusicSelection, UnheardSingleRereadsItsInnerMatchWithoutSpendingTheFirstChoice) {
    Score s;
    const auto first = s.Sound(3), second = s.Sound(3), next = s.Sound(3);
    const auto match = s.Group(Mode::Match, {first, second}, {}, Response::Fixed);
    const auto single = s.Group(Mode::Single, {match, next});
    const auto root = s.Group(Mode::Match, {s.Part(8), single}, {Switch(ExitAt::NextBar)});
    TreePlan p;
    SelectionHistory h;
    ASSERT_EQ(VN_OK, LocateAt(s.Read(), s.Start(root, 3), h, p));
    StartedThrough(p, 1, h);
    s.values[1] = 1;
    ASSERT_EQ(VN_OK, Reconcile(s.Read(), p, {{At(.5), At(3)}, At(.5), At(.5)}, h, p));
    ASSERT_TRUE(Audible(p, first.stableId.low, 2));
    ASSERT_EQ(VN_OK, ReserveSelections(p, h));
    ASSERT_EQ(1u, h.pending.size());
    const auto withdrawn = h.pending.front().attempt;
    s.values[0] = 1;
    ASSERT_EQ(VN_OK, Reconcile(s.Read(), p, {{At(1), At(3)}, At(1), At(1)}, h, p));
    AbandonSelections(withdrawn, h);
    ASSERT_EQ(VN_OK, ReserveSelections(p, h));
    EXPECT_TRUE(h.committed.empty());
    EXPECT_TRUE(Audible(p, second.stableId.low, 2));
    EXPECT_FALSE(Audible(p, first.stableId.low, 2));
    StartedThrough(p, At(2.5), h);
    ASSERT_EQ(1u, h.committed.size());
    EXPECT_EQ(1u, h.committed.front().draws);
    auto replay = Firing(s, single, 2, p.origin.identity.emitter);
    replay.service = {At(3), At(4)};
    ASSERT_EQ(VN_OK, LocateAt(s.Read(), replay, h, p));
    EXPECT_TRUE(Audible(p, next.stableId.low, 3));
}

TEST(MusicPlan, Case8RollingQueueCarriesOuterFadeAndEachInnerClipCurve) {
    Score s;
    const auto day = s.Group(Mode::Queue, {s.Part(.5)});
    s.rows.back().repeat.infinite = 1;
    s.clips[0].fadeIn = Tick(.25);
    auto rule = Switch(ExitAt::Immediate, EnterAt::EntryPoint, 0, 1);
    rule.fadeOut = {1, absent, 0, 2250000000};
    const auto world = s.Group(Mode::Match, {day, s.Part(12)}, {rule, Rule{}});
    TreePlan p;
    ASSERT_EQ(VN_OK, LocateAt(s.Read(), s.Start(world, .032), {}, p));
    ASSERT_EQ(VN_OK, Set(s, p, 0, 1, .25));
    EXPECT_EQ(At(2.5), p.changes.back().sourceEnd);
    for (const double at : {.5, 1., 1.5, 2.}) {
        Played(p, at);
        ASSERT_EQ(VN_OK, Advance(s.Read(), p, {At(at), At(at) + 1536}, {}, p));
        const auto* dayLeaf = Audible(p, 1, at + .125);
        ASSERT_NE(nullptr, dayLeaf);
        EXPECT_EQ(At(at + .5), dayLeaf->need.required.last);
        const auto out = static_cast<float>(1 - (at + .125 - .25) / 2.25);
        EXPECT_NEAR(.5f * out, EvaluateGain(*dayLeaf, At(at + .125)), .00001f);
        EXPECT_EQ(1, std::count_if(dayLeaf->gains.begin(), dayLeaf->gains.end(), [](const auto& g) {
            return g.transition && g.kind == GainKind::FadeOut;
        }));
        ASSERT_NE(nullptr, Audible(p, 2, at));
        EXPECT_FLOAT_EQ(1, EvaluateGain(*Audible(p, 2, at), At(at)));
    }
    Played(p, 2.5);
    ASSERT_EQ(VN_OK, Advance(s.Read(), p, {At(2.5), At(3)}, {}, p));
    EXPECT_EQ(nullptr, Audible(p, 1, 2.5));
}

TEST(MusicPlan, CancellingAcrossNestedRepeatsReversesOnlyTheOldFadeAndRestoresTheCursor) {
    Score s;
    const auto pulse = s.Group(Mode::Queue, {s.Sound(.25)});
    s.rows.back().repeat.infinite = 1;
    const auto day = s.Section(4, {s.Lane(pulse, 0, 4, 0, true)});
    auto rule = Switch(ExitAt::NextBar, EnterAt::EntryPoint, 0, 1);
    rule.fadeOut = {1, 0, Ns(-1), 1000000000};
    const auto world = s.Group(Mode::Match, {day, s.Part(4)}, {rule, Rule{}});
    Shape shape;
    TreePlan p;
    auto read = s.Read();
    shape.Attach(s);
    ASSERT_EQ(VN_OK, LocateAt(read, s.Start(world, .032), {}, p));
    auto change = [&](float value, double seconds) {
        Played(p, seconds);
        s.values[0] = value;
        Motive m;
        m.service = {At(seconds), At(seconds) + 1536};
        m.due = m.received = At(seconds);
        ASSERT_EQ(VN_OK, Reconcile(read, p, m, {}, p));
    };
    change(1, .125);
    for (const double at : {.25, .5, .75, 1., 1.25, 1.5, 1.75}) {
        Played(p, at);
        ASSERT_EQ(VN_OK, Advance(read, p, {At(at), At(at) + 1536}, {}, p));
    }
    change(0, 1.75);
    for (const double at : {1.75, 2., 2.25, 2.5, 2.75, 3.}) {
        Played(p, at);
        ASSERT_EQ(VN_OK, Advance(read, p, {At(at), At(at) + 1536}, {}, p));
        const auto* leaf = Audible(p, 1, at);
        ASSERT_NE(nullptr, leaf) << at;
        const auto phase = static_cast<float>(std::max(0., 2.5 - at));
        EXPECT_NEAR(1.f - phase * phase, EvaluateGain(*leaf, At(at)), .00001f) << at;
        EXPECT_EQ(nullptr, Audible(p, 2, at));
    }
}

TEST(MusicPlan, ImmediateReplacementStartsAtThePreviousGainOnTheNewCurve) {
    Score s;
    auto early = Switch(ExitAt::NextBar, EnterAt::EntryPoint, 0, 1);
    early.fadeOut = {1, 0, Ns(-1), 1000000000};
    auto replacement = Switch(ExitAt::Immediate, EnterAt::EntryPoint, 0, 2);
    replacement.fadeOut = {1, absent, 0, 1000000000};
    auto root = s.Group(Mode::Match, {s.Part(10), s.Part(10), s.Part(10)}, {early, replacement, Rule{}});
    auto read = s.Read();
    Shape shape;
    shape.Attach(s);
    TreePlan p;
    ASSERT_EQ(VN_OK, LocateAt(read, s.Start(root), {}, p));
    for (const auto value : {1, 2}) {
        const auto now = value == 1 ? At(4.25) : At(5.5);
        Played(p, static_cast<double>(now) / hz);
        s.values[0] = static_cast<float>(value);
        Motive m;
        m.due = m.received = now;
        m.service = {now, now + 1536};
        ASSERT_EQ(VN_OK, Reconcile(read, p, m, {}, p));
        ASSERT_NE(nullptr, Audible(p, 1, 5.5));
        EXPECT_NEAR(.75f, EvaluateGain(*Audible(p, 1, 5.5), At(5.5)), .00001f);
    }
    const auto* leaf = Audible(p, 1, 5.5);
    ASSERT_NE(nullptr, leaf);
    ASSERT_EQ(1u, leaf->gains.size());
    EXPECT_NEAR(.25f, GainPhase(leaf->gains[0], At(5.5)), .00001f);
    EXPECT_NEAR(.5f, EvaluateGain(*leaf, At(5.75)), .00001f);
    EXPECT_EQ(At(6.25), leaf->need.required.last);
    EXPECT_EQ(At(6.25), p.changes.back().sourceEnd);
}

TEST(MusicPlan, CancellingOuterFadeNeverRestoresAnAlreadyCutInnerSource) {
    Score s;
    auto innerRule = Switch(ExitAt::Immediate, EnterAt::EntryPoint, 0, 1);
    innerRule.fadeOut = {1, absent, 0, 1500000000};
    innerRule.fadeIn = {1, absent, 0, 2000000000};
    auto inner = s.Group(Mode::Match, {s.Part(10), s.Part(10)}, {innerRule, Rule{}});
    auto outerRule = Switch(ExitAt::NextBar, EnterAt::EntryPoint, 0, 1);
    outerRule.fadeOut = {1, absent, Ns(-1), 1000000000};
    const auto root = s.Group(Mode::Match, {inner, s.Part(10)}, {outerRule, Rule{}});
    TreePlan p;
    ASSERT_EQ(VN_OK, LocateAt(s.Read(), s.Start(root), {}, p));
    ASSERT_EQ(VN_OK, Set(s, p, 0, 1, 1));
    ASSERT_NE(nullptr, Audible(p, 1, 1.5));
    EXPECT_EQ(At(2.5), Audible(p, 1, 1.5)->need.required.last);
    ASSERT_EQ(VN_OK, Set(s, p, 1, 1, 1.5));
    ASSERT_EQ(VN_OK, Set(s, p, 1, 0, 1.75));
    ASSERT_NE(nullptr, Audible(p, 1, 1.75));
    EXPECT_EQ(At(2.5), Audible(p, 1, 1.75)->need.required.last);
    EXPECT_EQ(nullptr, Audible(p, 1, 2.5));
    ASSERT_NE(nullptr, Audible(p, 2, 2));
    EXPECT_FLOAT_EQ(.5f, EvaluateGain(*Audible(p, 2, 2), At(2)));
}

TEST(MusicSelection, WithdrawalRepairsEverySelectorSettledByASilentStart) {
    Score s;
    const auto empty = s.Section(0, {});
    const auto inner = s.Group(Mode::Single, {empty, empty});
    const auto root = s.Group(Mode::Single, {inner, inner});
    SelectionHistory history;
    TreePlan a, b;
    ASSERT_EQ(VN_OK, LocateAt(s.Read(), Firing(s, root, 1), history, a));
    ASSERT_EQ(VN_OK, ReserveSelections(a, history));
    ASSERT_EQ(VN_OK, LocateAt(s.Read(), Firing(s, root, 2), history, b));
    ASSERT_EQ(VN_OK, ReserveSelections(b, history));
    ASSERT_EQ(2u, a.selections.size());
    ASSERT_EQ(2u, b.selections.size());
    ASSERT_EQ(a.selections.front().instance, a.selections.back().instance);
    ASSERT_EQ(b.selections.front().instance, b.selections.back().instance);
    const auto start = [](const TreePlan& plan) -> const Event* {
        for (const auto& e : plan.events)
            if (e.kind == EventKind::Start && !e.leaf && e.instance == plan.selections.front().instance) return &e;
        return nullptr;
    };
    const auto* first = start(a);
    const auto* second = start(b);
    ASSERT_NE(nullptr, first);
    ASSERT_NE(nullptr, second);
    const detail::PublishedStart published{&b, second, true};
    ASSERT_EQ(VN_OK, detail::WithdrawSelection(*first, history, {&published, 1}));
    ASSERT_EQ(2u, history.pending.size());
    ASSERT_EQ(VN_OK, ApplyReceipt(b, {*second, second->frame}, history));
    EXPECT_TRUE(history.pending.empty());
    ASSERT_EQ(2u, history.committed.size());
    for (const auto& state : history.committed) {
        EXPECT_EQ(1u, state.draws);
        EXPECT_EQ(absent, state.lastRow);
    }
}

TEST(MusicSelection, WithdrawnPrefixSeparatesPublishedStartsFromForecastsAcrossReset) {
    Score s;
    const auto single = s.Group(Mode::Single, {s.Sound(.25), s.Sound(.25), s.Sound(.25), s.Sound(.25)});
    const auto root = s.Lane(single, 1, .25, 4, false);
    for (bool reset : {false, true}) {
        SCOPED_TRACE(reset);
        SelectionHistory history;
        TreePlan a, b, c, forecast;
        const auto reserve = [&](TreePlan& plan, U32 ordinal) {
            auto request = Firing(s, root, 3);
            request.identity.root += ordinal;
            request.identity.executionOrdinal = ordinal;
            request.service.through = At(3);
            ASSERT_EQ(VN_OK, LocateAt(s.Read(), request, history, plan));
            ASSERT_EQ(1u, plan.selections.size());
            ASSERT_EQ(VN_OK, ReserveSelections(plan, history));
        };
        ASSERT_NO_FATAL_FAILURE(reserve(a, 0));
        ASSERT_NO_FATAL_FAILURE(reserve(b, 1));
        const SelectionReset boundary{a.selections.front().proposed.key, At(1), 3, 2};
        if (reset) ASSERT_EQ(VN_OK, ReserveSelectionReset(boundary, history));
        ASSERT_NO_FATAL_FAILURE(reserve(c, 3));
        ASSERT_NO_FATAL_FAILURE(reserve(forecast, 4));
        ASSERT_EQ(4u, history.pending.size());
        const auto entry = [](const TreePlan& plan) -> const Event* {
            const auto& t = plan.selections.front();
            for (const auto& e : plan.events)
                if (e.kind == EventKind::Start && !e.leaf && e.instance == t.instance &&
                    e.attempt == t.attempt && e.frame == t.start) return &e;
            return nullptr;
        };
        const auto* withdrawn = entry(a);
        ASSERT_NE(nullptr, withdrawn);
        const detail::PublishedStart starts[] = {{&b, entry(b), true}, {&c, entry(c), false}};
        ASSERT_NE(nullptr, starts[0].event);
        ASSERT_NE(nullptr, starts[1].event);
        const auto original = history.pending[1].row;
        ++history.pending[1].row;
        EXPECT_EQ(VN_STALE_HANDLE, detail::WithdrawSelection(*withdrawn, history, starts));
        ASSERT_EQ(4u, history.pending.size());
        history.pending[1].row = original;
        ASSERT_EQ(VN_OK, detail::WithdrawSelection(*withdrawn, history, starts));
        ASSERT_EQ(reset ? 3u : 2u, history.pending.size());
        ASSERT_EQ(1u, history.pending[0].row);
        ASSERT_EQ(0u, history.pending[0].expectedVersion);
        EXPECT_EQ(reset ? 0u : 2u, history.pending[1].row);
        EXPECT_EQ(reset ? 0u : 1u, history.pending[1].expectedVersion);
        EXPECT_EQ(!reset, SelectionNeedsRefresh(c, history));
        EXPECT_EQ(!reset, SelectionNeedsRefresh(forecast, history));
        ASSERT_NO_FATAL_FAILURE(StartedThrough(b, At(2), history));
        ASSERT_EQ(1u, history.committed.size());
        EXPECT_EQ(1u, history.committed.front().lastRow);
        EXPECT_EQ(1u, history.committed.front().version);
        if (reset) {
            ASSERT_EQ(VN_OK, ApplySelectionReset(boundary, history));
            ASSERT_FALSE(SelectionNeedsRefresh(c, history));
        } else {
            // An open gate still has a settleable ticket, but its forecast
            // must be rebuilt in a private plan against the actual B.
            TreePlan next;
            ASSERT_EQ(VN_OK, RefreshSelections(s.Read(), c, {At(.25), At(3)}, history, next));
            auto trial = history;
            ASSERT_EQ(VN_OK, ReserveSelections(next, trial));
            ASSERT_FALSE(SelectionNeedsRefresh(next, trial));
            ASSERT_EQ(1u, trial.pending.size());
            EXPECT_EQ(2u, trial.pending.front().row);
            EXPECT_EQ(1u, trial.pending.front().expectedVersion);
            EXPECT_NE(forever, trial.pending.front().revision);
            // If C is instead withdrawn, the unpublished successor is next.
            AbandonSelection(*starts[1].event, history);
            ASSERT_TRUE(history.pending.empty());
            ASSERT_EQ(VN_OK, RefreshSelections(s.Read(), forecast, {At(.25), At(3)}, history, forecast));
            ASSERT_EQ(VN_OK, ReserveSelections(forecast, history));
            ASSERT_EQ(1u, history.pending.size());
            EXPECT_EQ(2u, history.pending.front().row);
            EXPECT_EQ(1u, history.pending.front().expectedVersion);
        }
        if (reset) ASSERT_NO_FATAL_FAILURE(StartedThrough(c, At(2), history));
        ASSERT_NO_FATAL_FAILURE(StartedThrough(forecast, At(2), history));
        EXPECT_TRUE(history.pending.empty());
        EXPECT_TRUE(history.pendingResets.empty());
        EXPECT_EQ(reset ? 1u : 2u, history.committed.front().lastRow);
        EXPECT_EQ(2u, history.committed.front().version);
        EXPECT_EQ(2u, history.committed.front().draws);
    }
}

TEST(MusicSelection, PhysicalResetBetweenTwoStartsInOneActionWaitsForTheEarlierReceipt) {
    Score s;
    const auto single = s.Group(Mode::Single, {s.Sound(1), s.Sound(1), s.Sound(1)});
    auto play = [&](U32 ordinal) {
        auto request = Firing(s, single, 3);
        request.identity.root += ordinal;
        request.identity.executionOrdinal = ordinal;
        request.identity.mixOffset = At(1);
        return request;
    };
    TreePlan a, b, c;
    SelectionHistory h;
    ASSERT_EQ(VN_OK, LocateAt(s.Read(), play(0), h, a));
    const auto key = SelectionKeyFor(a.origin.identity, a.instances.front().node);
    const auto reset = SelectionReset{key, At(1), 3, 1};
    ASSERT_EQ(VN_OK, ReserveSelectionReset(reset, h));
    ASSERT_EQ(VN_OK, ReserveSelectionReset(reset, h));
    ASSERT_EQ(1u, h.pendingResets.size());
    ASSERT_EQ(VN_OK, LocateAt(s.Read(), play(2), h, b));
    ASSERT_EQ(VN_OK, ReserveSelections(b, h));
    ASSERT_EQ(VN_OK, LocateAt(s.Read(), play(0), h, a));
    ASSERT_EQ(VN_OK, ReserveSelections(a, h));
    ASSERT_FALSE(SelectionNeedsRefresh(b, h));
    ASSERT_EQ(VN_OK, LocateAt(s.Read(), play(3), h, c));
    ASSERT_EQ(VN_OK, ReserveSelections(c, h));
    ASSERT_EQ(3u, h.pending.size());
    EXPECT_EQ(0u, h.pending[0].row);
    EXPECT_EQ(0u, h.pending[1].row);
    EXPECT_EQ(1u, h.pending[2].row);
    EXPECT_EQ(VN_BACKPRESSURE, ApplySelectionReset(reset, h));
    StartedThrough(a, 1, h);
    for (const auto& e : b.events) if (e.kind == EventKind::Start && !e.leaf &&
        e.instance == b.selections.at(0).instance)
        EXPECT_EQ(VN_BACKPRESSURE, ApplyReceipt(b, {e, e.frame}, h));
    EXPECT_EQ(1u, h.committed.at(0).draws);
    ASSERT_EQ(VN_OK, ApplySelectionReset(h.pendingResets.front(), h));
    EXPECT_TRUE(h.pendingResets.empty());
    EXPECT_EQ(0u, h.committed.at(0).draws);
    StartedThrough(b, 1, h);
    StartedThrough(c, 1, h);
    EXPECT_EQ(2u, h.committed.at(0).draws);
    EXPECT_EQ(1u, h.committed.at(0).lastRow);
    EXPECT_EQ(VN_STALE_HANDLE, ReserveSelectionReset(reset, h));
}

TEST(MusicSelection, AbandonedOutOfOrderResetRebuildsOnlyTheAffectedQueueSingle) {
    Score s;
    const auto single = s.Group(Mode::Single, {s.Sound(1), s.Sound(1), s.Sound(1)});
    const auto root = s.Group(Mode::Queue, {single, single});
    TreePlan p;
    SelectionHistory h;
    ASSERT_EQ(VN_OK, LocateAt(s.Read(), s.Start(root, 2), h, p));
    ASSERT_EQ(VN_OK, ReserveSelections(p, h));
    StartedThrough(p, 1, h);
    ASSERT_EQ(1u, h.pending.size());
    const auto source = p.leaves.front().need.leaf;
    const auto key = h.committed.at(0).key;
    const auto later = SelectionReset{key, At(4), 10, 2};
    const auto between = SelectionReset{key, At(.5), 11, 1};
    ASSERT_EQ(VN_OK, ReserveSelectionReset(later, h));
    EXPECT_FALSE(SelectionNeedsRefresh(p, h));
    ASSERT_EQ(VN_OK, ReserveSelectionReset(between, h));
    ASSERT_EQ(2u, h.pendingResets.size());
    EXPECT_EQ(between, h.pendingResets.front());
    ASSERT_TRUE(SelectionNeedsRefresh(p, h));
    ASSERT_EQ(VN_OK, RefreshSelections(s.Read(), p, {At(.25), At(2)}, h, p));
    ASSERT_EQ(VN_OK, ReserveSelections(p, h));
    EXPECT_EQ(source, p.leaves.front().need.leaf);
    EXPECT_EQ(0u, h.pending.at(0).row);
    EXPECT_EQ(VN_BACKPRESSURE, ApplySelectionReset(later, h));
    AbandonSelectionReset(between, h);
    ASSERT_TRUE(SelectionNeedsRefresh(p, h));
    ASSERT_EQ(VN_OK, RefreshSelections(s.Read(), p, {At(.3), At(2)}, h, p));
    ASSERT_EQ(VN_OK, ReserveSelections(p, h));
    EXPECT_EQ(source, p.leaves.front().need.leaf);
    EXPECT_EQ(1u, h.pending.at(0).row);
    StartedThrough(p, At(2), h);
    EXPECT_EQ(2u, h.committed[0].draws);
    ASSERT_EQ(VN_OK, ApplySelectionReset(later, h));
    EXPECT_EQ(0u, h.committed[0].draws);
}

TEST(MusicSelection, PausedQueueDoesNotHoldAnotherRootsChoiceAndUsesPhysicalTimeOnResume) {
    Score s;
    const auto single = s.Group(Mode::Single, {s.Sound(1), s.Sound(1), s.Sound(1)});
    const auto root = s.Group(Mode::Queue, {single, single});
    TreePlan p, other;
    SelectionHistory h;
    ASSERT_EQ(VN_OK, LocateAt(s.Read(), s.Start(root, 2), h, p));
    ASSERT_EQ(VN_OK, ReserveSelections(p, h));
    StartedThrough(p, 1, h);
    const auto original = p.leaves.front().need.leaf;
    ASSERT_EQ(VN_OK, Pause(p, At(.5), p));
    for (const auto& t : p.selections) AbandonSelections(t.attempt, h);
    EXPECT_TRUE(h.pending.empty());
    auto request = Firing(s, single, 2);
    request.service = {At(1.25), At(2)};
    ASSERT_EQ(VN_OK, LocateAt(s.Read(), request, h, other));
    ASSERT_EQ(VN_OK, ReserveSelections(other, h));
    EXPECT_EQ(1u, h.pending.at(0).row);
    ASSERT_EQ(VN_OK, Resume(p, At(.5), p));
    ASSERT_EQ(VN_OK, RebaseSelectionClock(p, At(.75)));
    ASSERT_TRUE(SelectionNeedsRefresh(p, h));
    ASSERT_EQ(VN_OK, RefreshSelections(s.Read(), p, {At(.5), At(2)}, h, p));
    ASSERT_EQ(VN_OK, ReserveSelections(p, h));
    ASSERT_EQ(2u, h.pending.size());
    EXPECT_EQ(At(1.25), h.pending[0].mixFrame);
    EXPECT_EQ(At(1.75), h.pending[1].mixFrame);
    EXPECT_EQ(At(1), h.pending[1].start);
    EXPECT_EQ(2u, h.pending[1].row);
    EXPECT_EQ(original, p.leaves.front().need.leaf);
    StartedThrough(other, At(2), h);
    StartedThrough(p, At(2), h);
    EXPECT_EQ(3u, h.committed[0].draws);
    EXPECT_TRUE(h.pending.empty());
}

TEST(MusicPlan, LateFixedClipAndQueueNeverDropTheBeginning) {
    for (const bool queue : {false, true}) {
        Score s;
        const auto root = queue ? s.Group(Mode::Queue, {s.Sound(1), s.Sound(1)}) :
                                  s.Lane(s.Sound(1), 1, 1, 2, false);
        TreePlan p;
        ASSERT_EQ(VN_OK, LocateAt(s.Read(), s.Start(root, 2), {}, p));
        Played(p, .375);
        const auto before = p.leaves.back().need;
        ASSERT_EQ(At(1), before.required.first);
        MediaDeadline deadline;
        ASSERT_EQ(VN_OK, CheckMediaDeadline(p, before.attempt, deadline, before.leaf.id));
        EXPECT_EQ(At(1), deadline.decisionBy);
        EXPECT_EQ(At(1), deadline.sourceLimit);
        EXPECT_FALSE(deadline.canDefer);
        EXPECT_FALSE(deadline.liveTarget);
        EXPECT_EQ(VN_CAPABILITY_UNAVAILABLE, DeferUntil(s.Read(), p, before.attempt, At(1.25),
            {At(.5), At(2)}, {}, p));
        EXPECT_EQ(before.attempt, p.leaves.back().need.attempt);
        EXPECT_EQ(before.required, p.leaves.back().need.required);
        EXPECT_EQ(0u, p.leaves.back().need.source.sourceStartFrame);
    }
}

TEST(MusicPlan, LateLiveTargetCannotReplaceAStoppedSourceWithAGap) {
    Score s;
    auto rule = Switch(ExitAt::ExitPoint, EnterAt::EntryPoint, 0, 1);
    rule.postExit = 0;
    const auto root = s.Group(Mode::Match, {s.Part(2), s.Part(3, .5)}, {rule, Rule{}});
    TreePlan p;
    ASSERT_EQ(VN_OK, LocateAt(s.Read(), s.Start(root, 2), {}, p));
    ASSERT_EQ(VN_OK, Set(s, p, 0, 1, 1));
    const auto before = p.leaves.back().need;
    ASSERT_EQ(At(1.5), before.required.first);
    MediaDeadline deadline;
    ASSERT_EQ(VN_OK, CheckMediaDeadline(p, before.attempt, deadline));
    EXPECT_EQ(At(1.5), deadline.decisionBy);
    EXPECT_TRUE(deadline.liveTarget);
    EXPECT_EQ(At(2), deadline.sourceLimit);
    EXPECT_EQ(VN_CAPABILITY_UNAVAILABLE, DeferUntil(s.Read(), p, before.attempt, At(2.25),
        {At(1.25), At(3)}, {}, p));
    EXPECT_EQ(before.attempt, p.leaves.back().need.attempt);
    EXPECT_EQ(before.required, p.leaves.back().need.required);
}

TEST(MusicPlan, ReadinessDeadlineIncludesSourceFadeAndDirectDeferralMovesTheWholeTree) {
    Score s;
    auto rule = Switch(ExitAt::NextBar, EnterAt::EntryPoint, 0, 1);
    rule.fadeOut = {1, absent, Ns(-1), 1000000000};
    const auto root = s.Group(Mode::Match, {s.Part(16), s.Part(8, .5)}, {rule, Rule{}});
    TreePlan p;
    ASSERT_EQ(VN_OK, LocateAt(s.Read(), s.Start(root), {}, p));
    const auto opening = p.leaves.front().need;
    MediaDeadline deadline;
    ASSERT_EQ(VN_OK, CheckMediaDeadline(p, opening.attempt, deadline, opening.leaf.id));
    EXPECT_TRUE(deadline.canDefer);
    EXPECT_FALSE(deadline.liveTarget);
    EXPECT_EQ(forever, deadline.sourceLimit);
    ASSERT_EQ(VN_OK, DeferUntil(s.Read(), p, opening.attempt, At(1), {0, At(2)}, {}, p));
    EXPECT_EQ(At(1), p.leaves[0].need.required.first);
    EXPECT_EQ(At(17), p.leaves[0].need.required.last);
    EXPECT_EQ(0u, p.leaves[0].need.source.sourceStartFrame);
    EXPECT_EQ(VN_STALE_HANDLE, CheckMediaDeadline(p, opening.attempt, deadline));
    ASSERT_EQ(VN_OK, Set(s, p, 0, 1, 5.25));
    const auto target = p.leaves.back().need;
    ASSERT_EQ(VN_OK, CheckMediaDeadline(p, target.attempt, deadline, target.leaf.id));
    EXPECT_EQ(At(6), deadline.decisionBy);
    EXPECT_EQ(At(6.5), deadline.firstRequired);
    EXPECT_EQ(At(17), deadline.sourceLimit);
}

TEST(MusicLocate, SeekSkipsCompleteSequencePassesWithinAConstantWorkBudget) {
    for (const bool multiple : {false, true}) {
        Score s;
        auto root = multiple ? s.Group(Mode::Queue, {s.Sound(.001), s.Sound(.002), s.Sound(.003)}) :
                               s.Group(Mode::Queue, {s.Sound(.001)});
        auto& config = s.containers.front();
        config.queueLoop.infinite = 1;
        config.initialCursor = multiple ? 1 : 0;
        config.resumeFromLast = 1;
        auto request = s.Start(root, .001);
        request.mode = StartMode::Position;
        request.position = At(600) + 17;
        request.service.work = 24;
        TreePlan p;
        SelectionHistory h;
        ASSERT_EQ(VN_OK, LocateAt(s.Read(), request, h, p));
        ASSERT_FALSE(p.moreWork);
        ASSERT_GE(p.instances.size(), 2u);
        const auto& first = p.instances[1];
        EXPECT_EQ(multiple ? 100000u : 600000u, first.iteration);
        EXPECT_EQ(multiple ? 1u : 0u, first.row);
        ASSERT_FALSE(p.leaves.empty());
        EXPECT_EQ(17u, p.leaves.front().need.source.sourceStartFrame);
        ASSERT_EQ(VN_OK, ReserveSelections(p, h));
        StartedThrough(p, 1, h);
        EXPECT_EQ(1u, h.committed.at(0).draws);
    }
}

TEST(MusicLocate, SequenceQueueInitialCursorAppliesOnceAndResumeTakesPriority) {
    Score s;
    const auto root = s.Group(Mode::Queue, {s.Sound(1), s.Sound(1), s.Sound(1)});
    auto& config = s.containers.front();
    config.queueLoop.total = 2;
    config.initialCursor = 1;
    config.resumeFromLast = 1;
    SelectionHistory h;
    TreePlan p;
    ASSERT_EQ(VN_OK, LocateAt(s.Read(), s.Start(root, 5), h, p));
    ASSERT_EQ(5u, p.leaves.size());
    for (U64 i = 0; i < 5; ++i) EXPECT_EQ(1 + (i + 1) % 3, p.leaves[i].need.leaf.sound.low);
    ASSERT_EQ(VN_OK, ReserveSelections(p, h));
    StartedThrough(p, At(1.5), h);
    for (const auto& t : p.selections) AbandonSelections(t.attempt, h);
    ASSERT_EQ(VN_OK, LocateAt(s.Read(), Firing(s, root, 2), h, p));
    ASSERT_GE(p.leaves.size(), 2u);
    EXPECT_EQ(3u, p.leaves[0].need.leaf.sound.low);
    EXPECT_EQ(1u, p.leaves[1].need.leaf.sound.low);
}

TEST(MusicLocate, RandomSeekUsesOnlyAudibleDrawsToPrepareTheNextFade) {
    for (auto discipline : {harken::RandomDisciplineV1::Draw, harken::RandomDisciplineV1::Rotation})
    for (double position : {1.025, 4.025})
    for (bool reset : {false, true})
    for (U32 target : {0u, 1u, 2u}) {
        SCOPED_TRACE(static_cast<int>(discipline));
        SCOPED_TRACE(position);
        SCOPED_TRACE(reset);
        SCOPED_TRACE(target);
        Score s;
        const auto body = s.Group(Mode::Queue, {s.Sound(.1)});
        s.rows.front().repeat.total = 10;
        Rule fade;
        fade.from = {EndpointKind::Any};
        fade.to = {EndpointKind::Child, target};
        fade.fadeOut = {1, absent, -Ns(.9), 900000000};
        const auto root = s.Group(Mode::Queue, {body, body, body}, {fade, {.stableRuleOrdinal = 1}});
        auto& config = s.containers.back();
        config.order = Order::Random;
        config.discipline = discipline;
        config.queueLoop.total = 3;
        auto request = s.Start(root, .15);
        request.identity.commitSequence = 3;
        request.identity.callerSeed = position < 2 ? 1 : 6;
        SelectionHistory history;
        TreePlan fresh;
        ASSERT_EQ(VN_OK, LocateAt(s.Read(), request, {}, fresh));
        ASSERT_FALSE(fresh.selections.empty());
        if (reset) ASSERT_EQ(VN_OK, ReserveSelectionReset({fresh.selections.front().proposed.key, At(.5), 2, 0}, history));

        request.mode = StartMode::Position;
        request.position = At(position);
        auto wide = request;
        wide.service.through = At(1.05);
        TreePlan reference;
        ASSERT_EQ(VN_OK, LocateAt(s.Read(), wide, history, reference));
        ASSERT_GE(reference.selections.size(), 2u);
        if (reset) EXPECT_EQ(fresh.selections.front().row, reference.selections[1].row);
        const bool fading = reference.selections[1].row == target;

        // An unreachable rule must fit the ordinary four-leaf window even
        // when a skipped row would have used it before the requested position.
        if (!fading) request.service.leaves = 4;
        request.service.work = 3;
        TreePlan p;
        ASSERT_EQ(VN_OK, LocateAt(s.Read(), request, history, p));
        for (int n = 0; p.moreWork && n < 200; ++n)
            ASSERT_EQ(VN_OK, Advance(s.Read(), p, request.service, history, p));
        ASSERT_FALSE(p.moreWork);
        ASSERT_FALSE(p.selections.empty());
        EXPECT_EQ(reference.selections.front().row, p.selections.front().row);
        EXPECT_EQ(1u, p.selections.front().proposed.draws);
        ASSERT_GE(p.leaves.size(), 2u);
        EXPECT_TRUE(p.leaves[1].need.required.Contains(At(.1)));
        EXPECT_NEAR(fading ? 1.f - .025f / .9f : 1.f, EvaluateGain(p.leaves[1], At(.1)), .00001f);
        EXPECT_EQ(VN_OK, ReserveSelections(p, history));
    }
}

TEST(MusicLocate, VariableLengthRandomSeekYieldsWorkWithoutCommittingSkippedDraws) {
    Score s;
    const auto root = s.Group(Mode::Queue, {s.Sound(.001), s.Sound(.002)});
    auto& config = s.containers.front();
    config.queueLoop.infinite = 1;
    config.order = Order::Random;
    config.avoidLastN = 1;
    auto request = s.Start(root, .001);
    request.mode = StartMode::Position;
    request.position = At(.6) + 17;
    request.service.work = 13;
    TreePlan p;
    SelectionHistory h;
    ASSERT_EQ(VN_OK, LocateAt(s.Read(), request, h, p));
    ASSERT_TRUE(p.moreWork);
    for (int round = 0; p.moreWork && round < 100; ++round) {
        EXPECT_TRUE(p.leaves.empty());
        EXPECT_TRUE(p.selections.empty());
        ASSERT_EQ(VN_OK, Advance(s.Read(), p, request.service, h, p));
    }
    ASSERT_FALSE(p.moreWork);
    ASSERT_FALSE(p.leaves.empty());
    EXPECT_EQ(17u, p.leaves[0].need.source.sourceStartFrame);
    ASSERT_EQ(VN_OK, ReserveSelections(p, h));
    StartedThrough(p, 1, h);
    ASSERT_EQ(1u, h.committed.size());
    EXPECT_EQ(1u, h.committed.front().draws);
}

TEST(MusicLocate, ReaderBackpressureIsNotAResumableWorkSlice) {
    Score s;
    const auto ref = s.Sound(.001);
    auto request = s.Start(ref);
    request.service.work = 4;
    auto read = s.Read();
    read.sound = [](const void*, const PlayableRefV1&, RowsView<MusicPathStep>, SoundFacts&) noexcept -> VnResult {
        return VN_BACKPRESSURE;
    };
    TreePlan p;
    EXPECT_EQ(VN_BACKPRESSURE, LocateAt(read, request, {}, p));
    EXPECT_FALSE(p.moreWork);
    EXPECT_FALSE(p.continuation);
}

TEST(MusicPlan, SoundCyclesFollowTheResamplerAcrossSeekAndPartialFinalPass) {
    for (const auto seek : {0u, 5000u}) for (const auto exit : {ExitAt::ExitPoint, ExitAt::Immediate}) {
        for (const auto finite : {false, true}) {
            if (finite && seek) continue;
            Score s;
            const auto root = s.Group(Mode::Match, {s.Sound(1), s.Sound(1)},
                                      {Switch(exit, EnterAt::SamePosition)});
            s.loops[0] = {3, static_cast<U32>(!finite)};
            auto read = s.Read();
            read.sound = [](const void* ptr, const PlayableRefV1& ref, RowsView<MusicPathStep>,
                            SoundFacts& f) noexcept -> VnResult {
                const auto& loops = static_cast<const Score*>(ptr)->loops[ref.stableId.low - 1];
                auto& source = f.source;
                source.mixRate = hz;
                source.sourceRate = ref.stableId.low == 1 ? 44100 : hz;
                source.loopCount = loops.infinite ? 0 : loops.total;
                source.pitchFixed = true;
                source.pcmFrameCount = ref.stableId.low == 1 ? 147 : hz;
                source.loopStartFrame = 50;
                source.loopEndFrame = 100;
                return VN_OK;
            };
            auto request = s.Start(root);
            request.mode = StartMode::Position;
            request.position = seek;
            TreePlan p;
            ASSERT_EQ(VN_OK, LocateAt(read, request, {}, p));
            const U64 now = (finite ? 180 : 10000) - seek;
            Played(p, static_cast<double>(now) / hz);
            s.values[0] = 1;
            ASSERT_EQ(VN_OK, Reconcile(read, p, {{now, now + 256}, now, now}, {}, p));
            ASSERT_FALSE(p.changes.empty());
            const U64 ending = (finite ? 269 : 10014) - seek;
            const U64 sync = exit == ExitAt::Immediate ? now : ending;
            EXPECT_EQ(sync, p.changes.back().sync);
            EXPECT_EQ(sync - ((finite ? 164 : 9960) - seek), p.changes.back().targetPosition);
        }
    }
}

TEST(MusicPlan, NextBeatIsStrictForMotiveButInclusiveAtTheFirstWritableFrame) {
    for (const auto due : {At(4.49), At(4.5)}) {
        Score s;
        const auto root = s.Group(Mode::Match, {s.Part(12), s.Part(12)}, {Switch(ExitAt::NextBeat)});
        TreePlan p;
        ASSERT_EQ(VN_OK, LocateAt(s.Read(), s.Start(root), {}, p));
        Played(p, 4.49);
        s.values[0] = 1;
        ASSERT_EQ(VN_OK, Reconcile(s.Read(), p, {{At(4.49), At(4.55)}, At(4.49), due, At(4.5)}, {}, p));
        ASSERT_FALSE(p.changes.empty());
        EXPECT_EQ(due == At(4.5) ? At(5) : At(4.5), p.changes.back().sync);
    }
}

TEST(MusicPlan, PostponingPastLastGridDoesNotAdvanceIntoAnUnclockedSound) {
    Score s;
    const auto sequence = s.Group(Mode::Queue, {s.Part(16), s.Sound(2)});
    const auto root = s.Group(Mode::Match, {sequence, s.Part(8, .5)}, {Switch(ExitAt::NextBar)});
    TreePlan p;
    ASSERT_EQ(VN_OK, LocateAt(s.Read(), s.Start(root), {}, p));
    ASSERT_EQ(VN_OK, Set(s, p, 0, 1, 15.75));
    const auto& c = p.changes.back();
    EXPECT_EQ(At(16.25), c.sync);
    EXPECT_EQ(At(16), c.sourceEnd);
    EXPECT_EQ(Reason::Postponed, c.timingReason);
    EXPECT_FALSE(Audible(p, 2, 16.1));
}

TEST(MusicPlan, SilentBezierPrefixDoesNotRequireEarlierPlayback) {
    Score s;
    auto enter = Switch(ExitAt::NextBar, EnterAt::EntryPoint, 0, 1);
    enter.fadeIn = {1, 0, Ns(-.5), 500000000};
    const auto root = s.Group(Mode::Match, {s.Part(16), s.Part(8, .5)}, {enter, Rule{}});
    Shape shape;
    shape.points = {{0, 0}, {.5f, 0}, {1, 1}};
    shape.handles = {{0, 0, .5f, 0}, {.5f, 0, 1, 1}};
    shape.curves = {{77, {0, 3}, {0, 2}}};
    auto read = s.Read();
    shape.Attach(s);
    TreePlan p;
    ASSERT_EQ(VN_OK, LocateAt(read, s.Start(root), {}, p));
    Played(p, 5.70);
    s.values[0] = 1;
    ASSERT_EQ(VN_OK, Reconcile(read, p, {{At(5.7), At(6.1)}, At(5.7), At(5.7)}, {}, p));
    ASSERT_FALSE(p.changes.empty());
    EXPECT_EQ(At(6), p.changes.back().sync);
    EXPECT_EQ(At(5.75), p.changes.back().lock);
    ASSERT_NE(nullptr, Audible(p, 2, 5.875));
    EXPECT_NEAR(.5f, EvaluateGain(*Audible(p, 2, 5.875), At(5.875)), .0001f);
}

TEST(MusicLocate, SeekKeepsAPostponedQueuesPickupBodyAndFollowingSeamAtTheirOriginalPhase) {
    for (bool split : {false, true}) for (bool stem : {false, true}) {
        Score s;
        const auto a = s.Sound(.2);
        const auto units = stem ? Tick : Ns;
        auto b = s.Lane(s.Sound(2.5), -.5, split ? .5 : 2.5, 2, stem);
        if (split) {
            auto body = s.clips.back();
            body.start = 0;
            body.duration = units(2);
            body.occurrenceOrdinal = body.placementOrdinal = 1;
            ++body.clipId.low;
            s.clips.push_back(body);
            s.tracks.back().clips.count = 2;
        }
        if (stem) b = s.Section(2, {b}, .5);
        const auto root = s.Group(Mode::Queue, {a, b, s.Sound(.5)});
        for (double position : {.1, .3, .5, .9, 2.3, 2.5, 2.75}) {
            SCOPED_TRACE(::testing::Message() << split << '/' << stem << '/' << position);
            auto request = s.Start(root, 3);
            request.mode = StartMode::Position;
            request.position = At(position);
            request.service = {At(8), At(11), forever, 32, 4, VN_PACK_RESIDENT_CAPACITY};
            TreePlan p;
            ASSERT_EQ(VN_OK, LocateAt(s.Read(), request, {}, p));
            const U64 sync = At(10.5) - At(position);
            EXPECT_EQ(sync + At(.5), p.instances.front().window.last);
            const auto body = std::find_if(p.leaves.begin(), p.leaves.end(), [&](const auto& leaf) {
                return leaf.need.leaf.sound.low == 2 && leaf.need.required.Contains(At(8));
            });
            if (position < 2.5) {
                ASSERT_NE(p.leaves.end(), body);
                EXPECT_EQ(At(position) - (split && position >= .5 ? At(.5) : 0), body->need.source.sourceStartFrame);
                EXPECT_EQ(split && position < .5 ? sync - At(2) : sync, body->need.required.last);
            } else EXPECT_EQ(p.leaves.end(), body);
            ASSERT_FALSE(p.leaves.empty());
            const auto& c = p.leaves.back().need;
            EXPECT_EQ(3u, c.leaf.sound.low);
            EXPECT_EQ(std::max(At(8), sync), c.required.first);
            EXPECT_EQ(position > 2.5 ? At(position) - At(2.5) : 0u, c.source.sourceStartFrame);
        }
    }
}

TEST(MusicLocate, SeekMeasuresAudiblePickupOnlyAndResumesWithoutSpendingAnotherDraw) {
    for (unsigned mode : {0u, 1u, 2u, 3u, 4u}) {
        SCOPED_TRACE(mode);
        Score s;
        const auto a = s.Sound(.2);
        const bool silent = mode == 4;
        const auto track = s.Lane(s.Sound(2.5), silent ? 0 : -.5, silent ? 2 : 2.5, 2, false);
        s.bounds.back().contentStart = Ns(-.5);
        const auto b = s.Group(Mode::Single, {track, s.Part(1)});
        auto join = Switch(ExitAt::ExitPoint, EnterAt::EntryPoint, 0, 1);
        if (mode == 1) join.preEntry = 0;
        if (mode == 2) join.whenLate = Late::StayOnTime;
        if (mode == 3) join.fadeIn = {1, absent, 0, 500000000};
        const auto root = s.Group(Mode::Queue, {a, b, s.Sound(1)}, {join, Rule{}});
        auto request = s.Start(root, .125);
        request.mode = StartMode::Position;
        request.position = At(.3);
        request.service = {0, At(.125), 1, 24, 3, VN_PACK_RESIDENT_CAPACITY};
        SelectionHistory history;
        TreePlan p;
        ASSERT_EQ(VN_OK, LocateAt(s.Read(), request, history, p));
        ASSERT_TRUE(p.moreWork);
        for (int step = 0; step < 80 && p.moreWork; ++step)
            ASSERT_EQ(VN_OK, Advance(s.Read(), p, request.service, history, p));
        ASSERT_FALSE(p.moreWork);
        ASSERT_FALSE(p.leaves.empty());
        const auto& first = p.leaves.front();
        EXPECT_EQ(2u, first.need.leaf.sound.low);
        EXPECT_EQ(At(silent ? .1 : mode == 0 ? .3 : .6), first.need.source.sourceStartFrame);
        EXPECT_EQ(At(mode == 0 ? 2.2 : 1.9), first.need.required.last);
        EXPECT_NEAR(mode == 3 ? .2f : 1.f, EvaluateGain(first, 0), .00001f);
        ASSERT_EQ(1u, p.selections.size());
        EXPECT_EQ(0u, p.selections[0].expectedVersion);
        ASSERT_EQ(VN_OK, ReserveSelections(p, history));
        for (const auto& event : p.events) if (event.kind == EventKind::Start && !event.frame)
            ASSERT_EQ(VN_OK, ApplyReceipt(p, {event, 0}, history));
        ASSERT_EQ(1u, history.committed.size());
        EXPECT_EQ(1u, history.committed[0].version);
    }
}

TEST(MusicPlan, QueueShortRowHonorsPostponementAndElasticTimingAcrossTheWholeTarget) {
    for (const auto late : {Late::Postpone, Late::StayOnTime}) {
        Score s;
        auto enter = Switch(ExitAt::ExitPoint, EnterAt::EntryPoint, 0, 1);
        enter.whenLate = late;
        const auto root = s.Group(Mode::Queue, {s.Sound(.25), s.Part(1, .5), s.Sound(.5)}, {enter, Rule{}});
        TreePlan p;
        ASSERT_EQ(VN_OK, LocateAt(s.Read(), s.Start(root, 3), {}, p));
        ASSERT_EQ(3u, p.leaves.size());
        ASSERT_GE(p.changes.size(), 3u);
        const auto& change = p.changes[1];
        const auto sync = At(late == Late::Postpone ? .5 : .25);
        EXPECT_EQ(sync, change.sync);
        EXPECT_EQ(late == Late::Postpone ? Reason::Postponed : Reason::Elastic, change.timingReason);
        EXPECT_EQ(At(.25), p.leaves[0].need.required.last);
        EXPECT_EQ(0u, p.leaves[1].need.required.first);
        EXPECT_EQ(late == Late::Postpone ? 0 : At(.25), p.leaves[1].need.source.sourceStartFrame);
        EXPECT_EQ(sync + At(1), p.leaves[2].need.required.first);
        EXPECT_EQ(sync + At(1.5), p.instances.front().window.last);
    }
}

TEST(MusicPlan, QueueRetargetDoesNotKeepTheOldRulesPostExitCut) {
    for (const bool close : {false, true}) {
        Score s;
        const auto source = s.Part(1, 0, .5);
        const auto optional = s.Group(Mode::Match, {s.Sound(2)}, {}, Response::Fixed);
        auto toOptional = Switch(ExitAt::ExitPoint, EnterAt::EntryPoint, 0, 1);
        auto toFinal = Switch(ExitAt::ExitPoint, EnterAt::EntryPoint, 0, 2);
        toOptional.postExit = !close;
        toFinal.postExit = close;
        const auto root = s.Group(Mode::Queue, {source, optional, s.Sound(1)}, {toOptional, toFinal, Rule{}});
        s.values[0] = 1;
        TreePlan p;
        ASSERT_EQ(VN_OK, LocateAt(s.Read(), s.Start(root, 4), {}, p));
        ASSERT_EQ(2u, p.leaves.size());
        EXPECT_EQ(At(close ? 1.5 : 1), p.leaves.front().need.required.last);
        ASSERT_EQ(VN_OK, Set(s, p, 0, 0, .8));
        ASSERT_GE(p.leaves.size(), 2u);
        EXPECT_EQ(At(close ? 1 : 1.5), p.leaves.front().need.required.last);
        EXPECT_EQ(2u, p.leaves[1].need.leaf.sound.low);
        ASSERT_GE(p.changes.size(), 2u);
        EXPECT_EQ(At(.8), p.changes[1].due);
        EXPECT_EQ(At(1), p.changes[1].sync);
    }
}

TEST(MusicPlan, ReselectionKeepsTheOriginalMotiveOnlyWhenItsHandoffStillFits) {
    for (const bool late : {false, true}) {
        Score s;
        auto inside = s.Group(Mode::Match, {s.Part(8), s.Part(8, late ? 1 : 0)}, {}, Response::Fixed);
        auto rule = Switch(ExitAt::NextBar, EnterAt::EntryPoint, 0, 1);
        rule.fadeOut = {1, absent, Ns(-1), 1000000000};
        const auto root = s.Group(Mode::Match, {s.Part(16), inside}, {rule, Rule{}});
        TreePlan p;
        ASSERT_EQ(VN_OK, LocateAt(s.Read(), s.Start(root), {}, p));
        ASSERT_EQ(VN_OK, Set(s, p, 1, 1, 4.5));
        const auto before = p.changes.back();
        ASSERT_EQ(VN_OK, Set(s, p, 0, 1, 5.25));
        const auto& after = p.changes.back();
        EXPECT_EQ(before.attempt.op, after.attempt.op);
        EXPECT_EQ(At(late ? 5.25 : 4.5), after.due);
        EXPECT_EQ(At(5.25), after.decided);
        EXPECT_EQ(At(late ? 8 : 6), after.sync);
        ASSERT_NE(nullptr, Audible(p, 3, 5.375));
        EXPECT_NEAR(late ? .875 : .625, EvaluateGain(*Audible(p, 3, 5.375), At(5.375)), .00001);
    }
}

TEST(MusicPlan, SamePositionRecomputesEntryLeadAfterReachingTheTargetExit) {
    for (auto exit : {ExitAt::Immediate, ExitAt::ExitPoint}) {
        Score s;
        auto rule = Switch(exit, EnterAt::SamePosition, 0, 1);
        rule.fadeIn = {1, absent, Ns(-.5), 500000000};
        const auto root = s.Group(Mode::Match, {s.Part(2), s.Part(2.125)}, {rule, Rule{}});
        TreePlan p;
        ASSERT_EQ(VN_OK, LocateAt(s.Read(), s.Start(root), {}, p));
        ASSERT_EQ(VN_OK, Set(s, p, 0, 1, 1.9));
        const auto& c = p.changes.back();
        EXPECT_EQ(Reason::TargetTooShort, c.enterReason);
        EXPECT_EQ(EnterAt::EntryPoint, c.actualEnter);
        EXPECT_EQ(At(exit == ExitAt::Immediate ? 1.9 : 2), c.sync);
        EXPECT_EQ(c.sync, c.lock);
    }
}

TEST(MusicPlan, QueueReselectionMeasuresLeadFromTheVariableAndKeepsTheIncomingClipIntact) {
    for (const auto late : {Late::Postpone, Late::StayOnTime}) {
        Score s;
        auto a = s.Part(1);
        auto b = s.Group(Mode::Match, {s.Part(1, .5)}, {}, Response::Fixed);
        auto rule = Switch(ExitAt::ExitPoint, EnterAt::EntryPoint, 0, 1);
        rule.whenLate = late;
        const auto root = s.Group(Mode::Queue, {a, b, s.Sound(1)}, {rule, Rule{}});
        s.values[0] = 1;
        TreePlan p;
        ASSERT_EQ(VN_OK, LocateAt(s.Read(), s.Start(root, 4), {}, p));
        ASSERT_EQ(VN_OK, Set(s, p, 0, 0, .8));
        ASSERT_GE(p.changes.size(), 2u);
        ASSERT_GE(p.leaves.size(), 2u);
        const auto& c = p.changes[1];
        EXPECT_EQ(At(.8), c.lock);
        EXPECT_EQ(At(late == Late::Postpone ? 1.3 : 1), c.sync);
        EXPECT_EQ(late == Late::Postpone ? 0 : At(.3), p.leaves[1].need.source.sourceStartFrame);
    }
}

TEST(MusicPlan, SyncReleasesTheLiveTargetPathAndReevaluatesItsLatestSelection) {
    Score s;
    auto inside = s.Group(Mode::Match, {s.Part(8, .5), s.Part(8)}, {Switch(ExitAt::Immediate)});
    const auto root = s.Group(Mode::Match, {s.Part(16), inside}, {Switch(ExitAt::NextBar)});
    TreePlan p;
    ASSERT_EQ(VN_OK, LocateAt(s.Read(), s.Start(root), {}, p));
    ASSERT_EQ(VN_OK, Set(s, p, 1, 1, 4.5));
    const auto attempt = p.changes.back().attempt;
    ASSERT_EQ(VN_OK, Set(s, p, 0, 1, 5.75));
    ASSERT_EQ(attempt, p.changes.back().attempt);
    const auto scheduled = std::find_if(p.events.begin(), p.events.end(), [&](const Event& e) {
        return e.attempt == attempt && e.kind == EventKind::Sync;
    });
    ASSERT_NE(p.events.end(), scheduled);
    const auto sync = *scheduled;
    EXPECT_FALSE(NeedsUnlockRefresh(p, sync));
    auto unrelated = sync;
    unrelated.attempt.attempt++;
    SelectionHistory history;
    ASSERT_EQ(VN_OK, ApplyReceipt(p, {sync, sync.frame}, history));
    EXPECT_TRUE(NeedsUnlockRefresh(p, sync));
    EXPECT_FALSE(NeedsUnlockRefresh(p, unrelated));
    ASSERT_EQ(VN_OK, Reconcile(s.Read(), p, {{sync.frame, At(6.1)}, sync.frame, sync.frame}, history, p));
    EXPECT_EQ(nullptr, Audible(p, 1, 6.05));
    EXPECT_NE(nullptr, Audible(p, 2, 6.05));
}

TEST(MusicPlan, LocatedLiveRegionWaitsForReentryAfterFiniteContent) {
    Score s;
    auto root = s.Group(Mode::Blend, {s.Sound(1), s.Sound(10)});
    s.containers[0].blendPlay = BlendPlay::ByRegion;
    auto request = s.Start(root, 5);
    request.mode = StartMode::Position;
    request.position = At(2);
    TreePlan p;
    ASSERT_EQ(VN_OK, LocateAt(s.Read(), request, {}, p));
    EXPECT_TRUE(p.leaves.empty());
    ASSERT_EQ(VN_OK, Set(s, p, 0, .25f, .25));
    EXPECT_TRUE(p.leaves.empty());
    ASSERT_EQ(VN_OK, Set(s, p, 0, 2, .5));
    ASSERT_EQ(VN_OK, Set(s, p, 0, 0, .75));
    ASSERT_EQ(1u, p.leaves.size());
    EXPECT_EQ(At(.75), p.leaves.front().need.required.first);
}

TEST(MusicSelection, QueueExpansionProjectsPendingNestedDraws) {
    Score s;
    const auto leaf = s.Group(Mode::Single, {s.Sound(1), s.Sound(1)});
    const auto item = s.Group(Mode::Single, {leaf});
    const auto root = s.Group(Mode::Queue, {item});
    s.rows.back().repeat.total = 3;
    TreePlan p;
    SelectionHistory h;
    ASSERT_EQ(VN_OK, LocateAt(s.Read(), s.Start(root, .125), h, p));
    ASSERT_EQ(2u, p.leaves.size());
    ASSERT_EQ(VN_OK, ReserveSelections(p, h));
    StartedThrough(p, 1, h);
    ASSERT_EQ(VN_OK, Advance(s.Read(), p, {At(.95), At(1.05)}, h, p));
    ASSERT_EQ(3u, p.leaves.size());
    EXPECT_EQ(1u, p.leaves[0].need.leaf.sound.low);
    EXPECT_EQ(2u, p.leaves[1].need.leaf.sound.low);
    EXPECT_EQ(1u, p.leaves[2].need.leaf.sound.low);
}

TEST(MusicPlan, QueueLocksTargetMatchOnlyUntilItsSync) {
    Score s;
    auto inside = s.Group(Mode::Match, {s.Part(8, .5), s.Part(8)}, {Switch(ExitAt::Immediate)});
    const auto root = s.Group(Mode::Queue, {s.Part(2), inside});
    TreePlan p;
    ASSERT_EQ(VN_OK, LocateAt(s.Read(), s.Start(root, 5), {}, p));
    ASSERT_EQ(VN_OK, Set(s, p, 0, 1, 1.75));
    EXPECT_NE(nullptr, Audible(p, 1, 1.95));
    EXPECT_EQ(nullptr, Audible(p, 2, 1.95));
    const auto syncAt = std::find_if(p.events.begin(), p.events.end(), [](const Event& e) {
        return e.kind == EventKind::Sync && e.frame == At(2);
    });
    ASSERT_NE(p.events.end(), syncAt);
    const auto sync = *syncAt;
    SelectionHistory history;
    ASSERT_EQ(VN_OK, ApplyReceipt(p, {sync, sync.frame}, history));
    EXPECT_TRUE(NeedsUnlockRefresh(p, sync));
    ASSERT_EQ(VN_OK, Reconcile(s.Read(), p, {{sync.frame, At(2.1)}, sync.frame, sync.frame}, history, p));
    EXPECT_EQ(nullptr, Audible(p, 1, 2.05));
    EXPECT_NE(nullptr, Audible(p, 2, 2.05));
}

TEST(MusicPlan, NestedQueueSeamKeepsTheLastBodyUnderAnOlderTail) {
    for (int delta : {-1, 0, 1}) {
        SCOPED_TRACE(delta);
        Score s;
        auto inner = s.Group(Mode::Queue, {s.Part(2, 0, 4), s.Part(1)});
        auto queue = s.Group(Mode::Queue, {inner, s.Part(2)});
        auto root = s.Group(Mode::Match, {queue, s.Part(5)},
                            {Switch(ExitAt::Immediate, EnterAt::SamePosition)});
        TreePlan p;
        ASSERT_EQ(VN_OK, LocateAt(s.Read(), s.Start(root, 5), {}, p));
        ASSERT_EQ(VN_OK, Set(s, p, 0, 1, 3.0 + delta / double(hz)));
        ASSERT_FALSE(p.changes.empty());
        EXPECT_EQ(delta > 0 ? 1 : At(1) + delta, p.changes.back().targetPosition);
    }
}

TEST(MusicPlan, ImmediateParentSwitchAtQueueSeamUsesOutgoingSection) {
    for (int delta : {-1, 0, 1}) {
        SCOPED_TRACE(delta);
        Score s;
        auto queue = s.Group(Mode::Queue, {s.Part(2), s.Part(2)});
        auto root = s.Group(Mode::Match, {queue, s.Part(5)},
                            {Switch(ExitAt::Immediate, EnterAt::SamePosition)});
        TreePlan p;
        ASSERT_EQ(VN_OK, LocateAt(s.Read(), s.Start(root, 5), {}, p));
        ASSERT_EQ(VN_OK, Set(s, p, 0, 1, 2.0 + delta / double(hz)));
        ASSERT_FALSE(p.changes.empty());
        EXPECT_EQ(delta > 0 ? 1 : At(2) + delta, p.changes.back().targetPosition);
    }
}

TEST(MusicPlan, EmptyListAcquiresItsFirstPlayableRowAfterRevision) {
    enum Placement { MatchTarget, FutureClip, LastRow };
    for (const auto placement : {MatchTarget, FutureClip, LastRow}) {
        SCOPED_TRACE(placement);
        Score s;
        const auto child = placement == MatchTarget ? s.Part(8, .5) : s.Sound(3);
        const auto list = s.Group(Mode::Queue, {child});
        s.containers.front().rows.count = 0;
        const auto root = placement == MatchTarget
            ? s.Group(Mode::Match, {s.Part(8), list}, {Switch(ExitAt::NextBar)})
            : placement == FutureClip ? s.Lane(list, 2, 2, 5, false) : s.Group(Mode::Queue, {s.Sound(2), list});
        TreePlan p;
        ASSERT_EQ(VN_OK, LocateAt(s.Read(), s.Start(root, 5), {}, p));
        if (placement == MatchTarget) {
            ASSERT_EQ(VN_OK, Set(s, p, 0, 1, .25));
            ASSERT_FALSE(p.changes.empty());
        }
        const auto count = placement == FutureClip ? 0u : 1u;
        ASSERT_EQ(count, p.leaves.size());
        Played(p, .5);
        Score next = s;
        next.revision = 2;
        next.containers.front().rows.count = 1;
        ASSERT_EQ(VN_OK, ReconcileRevision(Revised(next), p, {At(.6), At(3)}, {}, p));
        ASSERT_EQ(count + 1, p.leaves.size());
        EXPECT_EQ(99u, p.leaves.back().need.resourceClosureToken);
        EXPECT_EQ(At(placement == MatchTarget ? 1.5 : 2), p.leaves.back().need.required.first);
    }
}

TEST(MusicPlan, EmptyClipAndSkippedLastRowUseNewPackBeforeEntry) {
    for (bool queue : {false, true}) {
        SCOPED_TRACE(queue);
        Score s;
        auto fixed = s.Group(Mode::Match, {s.Sound(3)}, {}, Response::Fixed);
        auto root = queue ? s.Group(Mode::Queue, {s.Sound(2), fixed}) : s.Lane(fixed, 2, 2, 5, false);
        s.values[0] = 1;
        TreePlan p;
        ASSERT_EQ(VN_OK, LocateAt(s.Read(), s.Start(root, 5), {}, p));
        EXPECT_EQ(queue ? 1u : 0u, p.leaves.size());
        Played(p, .5);
        Score next = s;
        next.revision = 2;
        next.cells.front() = {harken::DiscreteCellKindV1::Exact, 1};
        ASSERT_EQ(VN_OK, ReconcileRevision(Revised(next), p, {At(.6), At(3)}, {}, p));
        EXPECT_EQ(queue ? 2u : 1u, p.leaves.size());
        if (p.leaves.size() == (queue ? 2u : 1u)) {
            EXPECT_EQ(99u, p.leaves.back().need.resourceClosureToken);
            EXPECT_EQ(At(2), p.leaves.back().need.required.first);
        }
    }
}

TEST(MusicPlan, PendingEmptyFixedTargetFollowsNewPackBeforeItsPickup) {
    for (const bool nested : {false, true}) {
        SCOPED_TRACE(nested);
        Score s;
        auto fixed = s.Group(Mode::Match, {s.Part(8, .5)}, {}, Response::Fixed);
        auto target = nested ? s.Group(Mode::Match, {fixed}) : fixed;
        auto root = s.Group(Mode::Match, {s.Part(8), target}, {Switch(ExitAt::NextBar)});
        s.values[0] = 1;
        TreePlan p;
        ASSERT_EQ(VN_OK, LocateAt(s.Read(), s.Start(root, 5), {}, p));
        ASSERT_EQ(VN_OK, Set(s, p, nested ? 2 : 1, 1, .25));
        ASSERT_FALSE(p.changes.empty());
        const auto op = p.changes.back().attempt.op;
        ASSERT_EQ(1u, p.leaves.size());
        Played(p, .5);
        Score next = s;
        next.revision = 2;
        next.cells.front() = {harken::DiscreteCellKindV1::Exact, 1};
        ASSERT_EQ(VN_OK, ReconcileRevision(Revised(next), p, {At(.6), At(.8)}, {}, p));
        ASSERT_EQ(2u, p.leaves.size());
        EXPECT_EQ(op, p.changes.back().attempt.op);
        EXPECT_EQ(At(2), p.changes.back().sync);
        EXPECT_EQ(99u, p.leaves.back().need.resourceClosureToken);
        EXPECT_EQ(At(1.5), p.leaves.back().need.required.first);
    }
}

TEST(MusicPlan, PendingEmptyFixedTargetSurvivesAnEarlySourceEndReceipt) {
    Score s;
    auto fixed = s.Group(Mode::Match, {s.Part(8, .5)}, {}, Response::Fixed);
    auto rule = Switch(ExitAt::NextBar);
    rule.fadeOut = {1, absent, Ns(-1.), 250'000'000};
    auto root = s.Group(Mode::Match, {s.Part(8), fixed}, {rule});
    s.values[0] = 1;
    TreePlan p;
    ASSERT_EQ(VN_OK, LocateAt(s.Read(), s.Start(root, 5), {}, p));
    ASSERT_EQ(VN_OK, Set(s, p, 1, 1, .25));
    ASSERT_FALSE(p.changes.empty());
    const auto op = p.changes.back().attempt.op;
    const auto end = std::find_if(p.events.begin(), p.events.end(), [&](const auto& event) {
        return event.attempt.op == op && event.kind == EventKind::End && event.frame == At(1.25);
    });
    ASSERT_NE(p.events.end(), end);
    SelectionHistory history;
    ASSERT_EQ(VN_OK, ApplyReceipt(p, {*end, end->frame}, history));
    ASSERT_EQ(VN_OK, Set(s, p, 0, 0, 1.3));
    ASSERT_FALSE(p.leaves.empty());
    EXPECT_EQ(op, p.changes.back().attempt.op);
    EXPECT_EQ(At(2), p.changes.back().sync);
    EXPECT_EQ(At(1.5), p.leaves.back().need.required.first);
}

TEST(MusicPlan, PendingEmptyFixedTargetReevaluatesBeforeItsPickup) {
    Score s;
    auto fixed = s.Group(Mode::Match, {s.Part(8, .5)}, {}, Response::Fixed);
    auto root = s.Group(Mode::Match, {s.Part(8), fixed}, {Switch(ExitAt::NextBar)});
    s.values[0] = 1;
    TreePlan p;
    ASSERT_EQ(VN_OK, LocateAt(s.Read(), s.Start(root, 5), {}, p));
    ASSERT_EQ(VN_OK, Set(s, p, 1, 1, .25));
    ASSERT_FALSE(p.changes.empty());
    const auto op = p.changes.back().attempt.op;
    ASSERT_EQ(VN_OK, Set(s, p, 0, 0, 1));
    ASSERT_EQ(2u, p.leaves.size());
    EXPECT_EQ(op, p.changes.back().attempt.op);
    EXPECT_EQ(At(2), p.changes.back().sync);
    EXPECT_EQ(At(1.5), p.leaves.back().need.required.first);
}

TEST(MusicPlan, RefreshAfterSourceAdvancedNeverUsesElasticToExcuseALateDecoder) {
    for (const bool media : {false, true}) {
        Score s;
        const auto loop = s.Group(Mode::Queue, {s.Part(2)});
        s.rows[0].repeat = {0, 1};
        auto rule = Switch(ExitAt::NextBeat, EnterAt::EntryPoint, 0, 1);
        rule.whenLate = Late::StayOnTime;
        const auto root = s.Group(Mode::Match, {loop, s.Part(4, .5)}, {rule, Rule{}});
        TreePlan current;
        ASSERT_EQ(VN_OK, LocateAt(s.Read(), s.Start(root, .032), {}, current));
        Played(current, 1.25);
        s.values[0] = 1;
        TreePlan waiting;
        Motive m{{At(1.25), At(1.5)}, At(1.25), At(1.25)};
        ASSERT_EQ(VN_OK, Reconcile(s.Read(), current, m, {}, waiting));
        ASSERT_EQ(At(1.5), waiting.changes.back().sync);
        ASSERT_EQ(Reason::Elastic, waiting.changes.back().timingReason);
        Played(current, 2.25);
        ASSERT_EQ(VN_OK, Advance(s.Read(), current, {At(2.25), At(2.5)}, {}, current));
        m.service = {At(2.25), At(2.5)};
        m.immutableThroughExclusive = At(2.25);
        if (media) m.mediaReadyAt = At(2.25);
        ASSERT_EQ(VN_OK, Reconcile(s.Read(), current, m, {}, waiting));
        const auto& final = waiting.changes.back();
        EXPECT_EQ(m.received, final.received);
        EXPECT_EQ(At(2.25), final.decided);
        EXPECT_EQ(media ? Reason::LateMedia : Reason::Elastic, final.timingReason);
        EXPECT_EQ(At(media ? 3 : 2.5), final.sync);
        EXPECT_EQ(At(media ? 2.5 : 2.25), final.lock);
        ASSERT_FALSE(waiting.leaves.empty());
        EXPECT_EQ(media ? 0 : At(.25), waiting.leaves.back().need.source.sourceStartFrame);
    }
}

TEST(MusicPlan, EarlierReturnRetiresTheFirstHandoffAfterItsTargetHasAlreadyGone) {
    Score s;
    const auto explore = s.Part(32);
    const auto battle = s.Group(Mode::Match, {s.Part(16, .5), s.Part(16)}, {Switch(ExitAt::Immediate)});
    auto leave = Switch(ExitAt::NextBar, EnterAt::EntryPoint, 0, 1);
    leave.fadeOut = {1, absent, Ns(-.5), 500000000};
    const auto root = s.Group(Mode::Match, {explore, battle},
        {leave, Switch(ExitAt::Immediate, EnterAt::EntryPoint, 1, 0), Rule{}});
    TreePlan p;
    ASSERT_EQ(VN_OK, LocateAt(s.Read(), s.Start(root), {}, p));
    ASSERT_EQ(VN_OK, Set(s, p, 1, 1, 4.25));
    const auto forward = p.changes.back();
    ASSERT_FALSE(forward.locked.empty());
    ASSERT_EQ(VN_OK, Set(s, p, 0, 1, 5.625));
    EXPECT_EQ(forward.attempt, p.changes.back().attempt);
    EXPECT_EQ(At(5.5), p.changes.back().actualStart);
    ASSERT_EQ(VN_OK, Set(s, p, 1, 0, 5.75));
    Played(p, 5.875);
    const auto reverse = p.changes.back();
    EXPECT_EQ(forward.target, reverse.source);
    EXPECT_EQ(At(5.75), reverse.actualSync);
    EXPECT_EQ(At(5.75), reverse.actualStart);
    float sum = 0;
    for (const auto& l : p.leaves) if (l.need.leaf.sound.low == 1) sum += EvaluateGain(l, At(5.875));
    EXPECT_FLOAT_EQ(1.25f, sum);
    EXPECT_EQ(nullptr, Audible(p, 2, 5.875));
    EXPECT_EQ(nullptr, Audible(p, 3, 5.875));
    ASSERT_EQ(VN_OK, Advance(s.Read(), p, {At(5.9), At(6.2)}, {}, p));
    SelectionHistory history;
    for (const auto& e : p.events) {
        EXPECT_FALSE(e.kind == EventKind::Sync && e.attempt == forward.attempt);
        if (e.kind == EventKind::End && e.frame == At(6))
            ASSERT_EQ(VN_OK, ApplyReceipt(p, {e, e.frame}, history));
    }
    ASSERT_EQ(VN_OK, Advance(s.Read(), p, {At(6.25), At(6.5)}, {}, p));
    for (const auto& c : p.changes) EXPECT_NE(forward.attempt, c.attempt);
    ASSERT_NE(nullptr, Audible(p, 1, 6.25));
    EXPECT_EQ(reverse.target, p.changes.back().target);
}

TEST(MusicPlan, ChangesTakenBackInAnyOrderLeaveTheMusicAsItWas) {
    // Three changes wait for the same beat or a later one. Each of them ends parts that the others end as well.
    std::vector<int> order{0, 0, 1, 1, 2, 2};
    do {
        Score s;
        const auto part = [&] { return s.Lane(s.Sound(2), 0, 2, 0, true); };
        const auto stem = s.Group(Mode::Match, {part(), part()}, {Switch(ExitAt::NextBeat)});
        const auto drums = s.Group(Mode::Match, {part(), part()}, {Switch(ExitAt::ExitPoint)});
        const auto list = s.Group(Mode::Queue, {s.Section(2, {stem, drums}), s.Part(2)});
        s.containers.back().queueLoop.infinite = 1;
        auto fade = Switch(ExitAt::NextBar);
        fade.fadeOut = {1, absent, Ns(-1), 1000000000};
        const auto root = s.Group(Mode::Match, {list, s.Part(4)}, {fade});
        TreePlan p;
        ASSERT_EQ(VN_OK, LocateAt(s.Read(), s.Start(root), {}, p));
        const auto heard = [&] {
            std::vector<std::tuple<U64, U64, U64, U64, float, float>> out;
            for (const auto& leaf : p.leaves)
                out.push_back({leaf.need.leaf.sound.low, leaf.need.required.first, leaf.need.required.last,
                               leaf.need.source.sourceStartFrame, EvaluateGain(leaf, At(1.25)), EvaluateGain(leaf, At(1.75))});
            std::sort(out.begin(), out.end());
            return out;
        };
        const auto before = heard();
        std::string text;
        double at = .05;
        for (const auto axis : order) {
            text += std::to_string(axis);
            ASSERT_EQ(VN_OK, Set(s, p, static_cast<U32>(axis), 1 - s.values[axis], at += .05)) << text;
        }
        ASSERT_EQ(before, heard()) << text;
        ASSERT_EQ(VN_OK, Advance(s.Read(), p, {At(1.9), At(2.5)}, {}, p));
        for (U64 sound : {1, 3}) EXPECT_NE(nullptr, Audible(p, sound, 1.95)) << text;
        EXPECT_NE(nullptr, Audible(p, 5, 2.25)) << text;
    } while (std::next_permutation(order.begin(), order.end()));
}

TEST(MusicPlan, RepeatedWithdrawalsRetireControlEventsButKeepTheAudibleRecovery) {
    Score s;
    auto rule = Switch(ExitAt::NextBar, EnterAt::EntryPoint, 0, 1);
    rule.fadeOut = {1, absent, Ns(-1), 1000000000};
    const auto root = s.Group(Mode::Match, {s.Part(200), s.Part(4)}, {rule, Rule{}});
    TreePlan p;
    ASSERT_EQ(VN_OK, LocateAt(s.Read(), s.Start(root), {}, p));
    const auto baseline = p.events.size();
    for (unsigned n = 0; n < 64; ++n) {
        const auto at = 2. * n;
        ASSERT_EQ(VN_OK, Set(s, p, 0, 1, at + .25));
        ASSERT_EQ(VN_OK, Set(s, p, 0, 0, at + 1.25));
        ASSERT_EQ(VN_OK, Advance(s.Read(), p, {At(at + 1.25), At(at + 1.5)}, {}, p));
        EXPECT_TRUE(std::any_of(p.events.begin(), p.events.end(), [](const Event& e) {
            return e.kind == EventKind::Withdraw;
        }));
        ASSERT_EQ(VN_OK, Advance(s.Read(), p, {At(at + 1.375), At(at + 1.5)}, {}, p));
        ASSERT_EQ(1u, p.leaves.size());
        EXPECT_FLOAT_EQ(.875f, EvaluateGain(p.leaves[0], At(at + 1.375)));
        ASSERT_EQ(VN_OK, Advance(s.Read(), p, {At(at + 1.75), At(at + 1.875)}, {}, p));
        EXPECT_TRUE(p.leaves[0].gains.empty());
    }
    EXPECT_EQ(baseline, p.events.size());
    EXPECT_EQ(1u, p.changes.size());
}

} // namespace
