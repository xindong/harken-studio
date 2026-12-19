#include "Common/MusicGainProbe.h"
#include "harken/core/MusicProgram.h"
#include "harken/core/detail/MusicGain.h"

#include <gtest/gtest.h>

namespace {
using namespace harken;
using namespace harken::music;

TEST(MusicProgram, RulePriorityAndOmittedTablesUseTheActualLayer) {
    Container c{.mode = Mode::Match, .response = Response::Live};
    Node n{.self = {.kind = PlayableKindV1::Container}, .children = {0, 2}, .detail = 0};
    Child children[]{{.ordinal = 8}, {.ordinal = 23}};
    MusicProgramView v{.children = children, .containers = {&c, 1}};
    ResolvedNode owner{.handle = {.programView = &n}, .program = &v};
    const Endpoint a{EndpointKind::Child, 8}, b{EndpointKind::Child, 23}, none{EndpointKind::None};
    RuleHandle result;
    ASSERT_EQ(VN_OK, ResolveMusicRule(owner, a, b, result));
    EXPECT_EQ(ExitAt::ExitPoint, result.rule->exitAt);
    EXPECT_EQ(EnterAt::EntryPoint, result.rule->enterAt);
    owner.role = Role::Stem;
    ASSERT_EQ(VN_OK, ResolveMusicRule(owner, none, b, result));
    EXPECT_EQ(ExitAt::NextBeat, result.rule->exitAt);
    EXPECT_EQ(EnterAt::SamePosition, result.rule->enterAt);
    EXPECT_NE(VN_OK, ResolveMusicRule(owner, none, none, result));

    Rule rules[]{{.stableRuleOrdinal = 1}, {.stableRuleOrdinal = 2, .to = b},
                 {.stableRuleOrdinal = 3, .from = a}, {.stableRuleOrdinal = 4, .from = a, .to = b}};
    owner.role = Role::Paragraph;
    v.rules = rules;
    c.rules = {0, 3};
    ASSERT_EQ(VN_OK, ResolveMusicRule(owner, a, b, result));
    EXPECT_EQ(3u, result.ordinal);
    ASSERT_EQ(VN_OK, ResolveMusicRule(owner, b, b, result));
    EXPECT_EQ(2u, result.ordinal);
    c.rules.count = 4;
    ASSERT_EQ(VN_OK, ResolveMusicRule(owner, a, b, result));
    EXPECT_EQ(4u, result.ordinal);
}

TEST(MusicProgram, EditingNinthCurvePointKeepsSelectionIdentity) {
    Container container{.mode = Mode::Queue, .order = Order::Random, .rules = {0, 1}};
    Node node{.self = {.kind = PlayableKindV1::Container}, .detail = 0};
    Rule rule{.stableRuleOrdinal = 1, .fadeIn = {1, 0, -500, 1000}};
    CurvePoint points[10]{};
    for (U32 i = 0; i < 10; ++i) points[i] = {float(i) / 9, float(i) / 9};
    CurveHandlePair handles[9]{};
    for (U32 i = 0; i < 9; ++i)
        handles[i] = {points[i].x, points[i].y, points[i + 1].x, points[i + 1].y};
    GainCurve curve{7, {0, 10}, {0, 9}};
    MusicProgramView view{.containers = {&container, 1}, .rules = {&rule, 1},
                          .curves = {&curve, 1}, .points = points, .handles = handles};
    const auto before = ComputeMusicProgramFingerprint(view, node);
    const auto selection = ComputeSelectionFingerprint(view, node);
    ASSERT_NE(0u, before);
    ASSERT_NE(0u, selection);
    points[8].y = .86f;
    EXPECT_NE(before, ComputeMusicProgramFingerprint(view, node));
    EXPECT_EQ(selection, ComputeSelectionFingerprint(view, node));
    curve.handles = {UINT32_MAX, 9};
    EXPECT_EQ(0u, ComputeMusicProgramFingerprint(view, node));
}

TEST(MusicProgram, LargeBlendKeepsTheFirstAuthoredRowAndOriginalMemberOrder) {
    constexpr U32 members = 257, count = 8 * members + 11;
    std::vector<ContinuousGridRowViewV1> rows;
    for (U32 i = 0; i < count; ++i)
        rows.push_back({90000 - i, i, 10000 - (i * 37) % members, 0, nullptr});
    ContainerProgramViewV3 grid{};
    grid.continuousRows = rows.data();
    grid.continuousRowCount = count;
    std::vector<ContinuousGridWeight> weights(count);
    for (auto normalize : {0u, 1u}) {
        grid.continuousNormalization = normalize;
        for (auto capacity : {count, members}) {
            U32 written = 0;
            ASSERT_EQ(GridEvaluationStatus::Ok,
                EvaluateMusicGrid({}, grid, nullptr, 0, weights.data(), capacity, &written));
            ASSERT_EQ(members, written);
            for (U32 i = 0; i < written; ++i) {
                EXPECT_EQ(rows[i].stableRowOrdinal, weights[i].stableRowOrdinal);
                EXPECT_EQ(rows[i].childStableOrdinal, weights[i].childStableOrdinal);
                const float sum = i < 11 ? 9.f : 8.f;
                EXPECT_FLOAT_EQ(normalize ? sum / count : sum, weights[i].weight);
            }
        }
    }
    U32 written = 0;
    EXPECT_EQ(GridEvaluationStatus::Capacity,
        EvaluateMusicGrid({}, grid, nullptr, 0, weights.data(), members - 1, &written));
}

TEST(MusicProgram, LongCurvesUseTheirOwnHandleSliceAndGridLocalIndices) {
    using namespace harkentest::musicgain;
    MusicProgramStorage storage;
    AddCurves(storage);
    const auto view = storage.View();
    float level;
    ASSERT_TRUE(EvaluateMusicCurve(view, 0, -10, level));
    EXPECT_FLOAT_EQ(0, level);
    ASSERT_TRUE(EvaluateMusicCurve(view, 1, 10, level));
    EXPECT_FLOAT_EQ(0, level);
    for (U32 i = 0; i <= 16; ++i) {
        const auto x = static_cast<float>(i) / 16;
        ASSERT_TRUE(EvaluateMusicCurve(view, 0, x, level));
        EXPECT_FLOAT_EQ(x * x, level);
        ASSERT_TRUE(EvaluateMusicCurve(view, 1, x, level));
        EXPECT_FLOAT_EQ(1 - x * x, level);
    }
    ASSERT_TRUE(EvaluateMusicCurve(view, 0, middleX, level));
    EXPECT_FLOAT_EQ(middleY, level);
    ASSERT_TRUE(EvaluateMusicCurve(view, 1, quarterX, level));
    EXPECT_FLOAT_EQ(1 - quarterY, level);
    EXPECT_FALSE(EvaluateMusicCurve(view, 7, quarterX, level));

    ContinuousGridCellV1 cell{ContinuousCellKindV1::Interval, 0, 1, 1, 1, 0, 0, 1};
    ContinuousGridRowViewV1 row{3, 4, 5, 1, &cell};
    ContainerProgramViewV3 grid{};
    grid.continuousAxisCount = grid.continuousRowCount = 1;
    grid.continuousRows = &row;
    ContinuousGridWeight weight;
    U32 count = 0;
    ASSERT_EQ(GridEvaluationStatus::Ok, EvaluateMusicGrid(view, grid, &quarterX, 1, &weight, 1, &count));
    EXPECT_EQ(1u, count);
    EXPECT_FLOAT_EQ(quarterY * (1 - quarterY), weight.weight);
    EXPECT_EQ(GridEvaluationStatus::Invalid, EvaluateContinuousGrid(grid, &quarterX, 1, &weight, 1, &count));
    storage.curves[1].handles.first = absent;
    EXPECT_FALSE(EvaluateMusicCurve(view, 1, quarterX, level));
    EXPECT_EQ(GridEvaluationStatus::Invalid, EvaluateMusicGrid(view, grid, &quarterX, 1, &weight, 1, &count));
}

} // namespace
