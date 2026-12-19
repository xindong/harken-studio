#include "harken/core/MusicProgram.h"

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

} // namespace
