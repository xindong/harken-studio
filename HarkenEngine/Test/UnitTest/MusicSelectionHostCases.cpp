#include "Common/MusicScore.h"
#include "container/MusicRuntime.h"
#include "TimelineControl.h"

namespace {
using namespace harkentest::musichost;

struct Choices : Host {
    ScoreBuilder score{pack};
    Ref Pick() {
        const auto a = score.Sound(.05, .125f, 0);
        const auto b = score.Sound(.05, 0, .125f);
        const auto root = score.Group({a, b}, {}, {});
        auto& c = pack.music.containers.back();
        c.mode = m::Mode::Single;
        c.memoryScope = MemoryScopeV1::Global;
        pack.rootId = root.stableId;
        return root;
    }
    static auto Reset(const Ref& ref, std::uint64_t delayNs = 0) {
        auto step = Fixture::Play(ref, delayNs);
        step.opcode = ActionOpcodeV1::Reset;
        step.scope = ActionScopeV1::Global;
        return step;
    }
    void Again() {
        VnPostActionDesc post{};
        post.structSize = sizeof(post);
        post.actionId = pack.actionId;
        ASSERT_EQ(VN_OK, Vn_PostAction(&post, &firing));
        ASSERT_NE(0u, firing);
    }
};

void ExpectHistorySize(std::size_t count) {
    harken::detail::TimelineControlScope scope;
    const auto& state = *harken::detail::ActiveEngine()->musicSession;
    EXPECT_EQ(count, state.history.committed.size());
    EXPECT_EQ(count, state.history.revisions.size());
    EXPECT_TRUE(state.history.pending.empty());
    EXPECT_TRUE(state.history.pendingResets.empty());
}

TEST(MusicSelectionHost, DetachedSequenceSurvivesUntilRetirementWithoutLeakingIntoReusedEmitters) {
    Choices host;
    host.Pick();
    host.pack.music.containers.back().memoryScope = MemoryScopeV1::Emitter;
    harkentest::EngineSession session(HostConfig());
    ASSERT_EQ(VN_OK, session.InitResult());
    ASSERT_TRUE(host.pack.Build());
    VnCanonicalPackSetActivationReportV1 report{};
    ASSERT_EQ(VN_OK, Activate(host.pack, report));
    VnPostActionDesc post{sizeof(post)};
    post.actionId = host.pack.actionId;
    VnEmitterHandle survivor{};
    ASSERT_EQ(VN_OK, Vn_CreateEmitter(&survivor));
    post.emitter = survivor;
    ASSERT_EQ(VN_OK, Vn_PostAction(&post, &host.firing));
    ASSERT_NO_FATAL_FAILURE(host.Render(32));
    ASSERT_NO_FATAL_FAILURE(host.CheckEnd(VN_ACTION_OUTCOME_SUCCEEDED));
    for (unsigned i = 0; i < 32; ++i) {
        ASSERT_EQ(VN_OK, Vn_CreateEmitter(&post.emitter));
        const auto first = host.pcm.size();
        ASSERT_EQ(VN_OK, Vn_PostAction(&post, &host.firing));
        ASSERT_NO_FATAL_FAILURE(host.Render(8));
        ASSERT_EQ(VN_OK, Vn_DestroyEmitter(post.emitter));
        ASSERT_NO_FATAL_FAILURE(host.Render(1));
        ExpectHistorySize(2);
        ASSERT_NO_FATAL_FAILURE(host.Render(24));
        ASSERT_NO_FATAL_FAILURE(host.CheckEnd(VN_ACTION_OUTCOME_SUCCEEDED));
        Sample(host, host.Onset(first), .125f, 0);
        ExpectHistorySize(1);
    }
    post.emitter = survivor;
    const auto next = host.pcm.size();
    ASSERT_EQ(VN_OK, Vn_PostAction(&post, &host.firing));
    ASSERT_NO_FATAL_FAILURE(host.Render(32));
    ASSERT_NO_FATAL_FAILURE(host.CheckEnd(VN_ACTION_OUTCOME_SUCCEEDED));
    EXPECT_EQ(host.pcm.size(), host.Onset(next));
    EXPECT_NE(host.right.end(), std::find_if(host.right.begin() + next, host.right.end(),
        [](float value) { return value > .1f; }));
    ASSERT_EQ(VN_OK, Vn_DestroyEmitter(survivor));
    ASSERT_NO_FATAL_FAILURE(host.Render(2));
    ExpectHistorySize(0);
}

TEST(MusicSelectionHost, ReplacingTheWorldRetainsHistoryForAnUnmaterializedSuccessorOnlyUntilRelease) {
    Choices host;
    const auto root = host.Pick();
    host.pack.steps = {host.pack.Play(root), host.pack.Play(root, 1000000000ull)};
    harkentest::EngineSession session(HostConfig());
    ASSERT_EQ(VN_OK, session.InitResult());
    ASSERT_TRUE(host.pack.Build());
    VnCanonicalPackSetActivationReportV1 report{};
    VnPackHandle content{};
    ASSERT_EQ(VN_OK, Activate(host.pack, report, nullptr, &content));
    ASSERT_NO_FATAL_FAILURE(host.Again());
    ASSERT_NO_FATAL_FAILURE(host.Render(32));
    const auto first = host.Onset();
    ASSERT_LT(first, host.pcm.size());
    Sample(host, first, .125f, 0);
    ++host.pack.revision;
    host.pack.steps.resize(1);
    ASSERT_TRUE(host.pack.Build());
    ASSERT_EQ(VN_OK, Activate(host.pack, report, nullptr, &content));
    ASSERT_NO_FATAL_FAILURE(host.Render(8));
    ExpectHistorySize(1);
    ASSERT_NO_FATAL_FAILURE(host.RenderTo(first + rate + 32 * block));
    Sample(host, first + rate, 0, .125f);
    ASSERT_NO_FATAL_FAILURE(host.CheckEnd(VN_ACTION_OUTCOME_SUCCEEDED));
    ASSERT_NO_FATAL_FAILURE(host.Render(8));
    ExpectHistorySize(0);
    const auto restart = host.pcm.size();
    ASSERT_NO_FATAL_FAILURE(host.Again());
    ASSERT_NO_FATAL_FAILURE(host.Render(32));
    Sample(host, host.Onset(restart), .125f, 0);
    ASSERT_NO_FATAL_FAILURE(host.CheckEnd(VN_ACTION_OUTCOME_SUCCEEDED));
    ExpectHistorySize(1);
}

TEST(MusicSelectionHost, SameFrameStartsAdvanceSequenceInExecutionOrder) {
    Choices host;
    const auto play = host.pack.Play(host.Pick());
    host.pack.steps = {play, play};
    harkentest::EngineSession session(HostConfig());
    ASSERT_EQ(VN_OK, session.InitResult());
    ASSERT_NO_FATAL_FAILURE(host.ActivateAndPlay());
    ASSERT_NO_FATAL_FAILURE(host.Render(28));
    ASSERT_LT(host.Onset(), host.pcm.size());
    Sample(host, host.Onset(), .125f, .125f);
    Sample(host, host.Onset() + 1024, .125f, .125f);
}

TEST(MusicSelectionHost, ResetBetweenTwoSameFramePlaysAffectsOnlyTheLaterPlay) {
    Choices host;
    const auto root = host.Pick();
    const auto play = host.pack.Play(root);
    host.pack.steps = {play, host.Reset(root), play};
    harkentest::EngineSession session(HostConfig());
    ASSERT_EQ(VN_OK, session.InitResult());
    ASSERT_NO_FATAL_FAILURE(host.ActivateAndPlay());
    ASSERT_NO_FATAL_FAILURE(host.Render(32));
    ASSERT_LT(host.Onset(), host.pcm.size());
    Sample(host, host.Onset(), .25f, 0);
    const auto after = host.pcm.size();
    ASSERT_NO_FATAL_FAILURE(host.Again());
    ASSERT_NO_FATAL_FAILURE(host.Render(32));
    ASSERT_LT(host.Onset(after), host.pcm.size());
    Sample(host, host.Onset(after), .125f, .125f);
}

TEST(MusicSelectionHost, DelayedResetKeepsEarlierChoicesAndClearsTheFollowingOne) {
    for (const auto delay : {100000000ull, 2000000000ull}) {
        SCOPED_TRACE(delay);
        Choices host;
        const auto root = host.Pick();
        const auto play = host.pack.Play(root);
        host.pack.steps = {play, host.Reset(root, delay), host.pack.Play(root, delay + 75000000ull)};
        harkentest::EngineSession session(HostConfig());
        ASSERT_EQ(VN_OK, session.InitResult());
        ASSERT_NO_FATAL_FAILURE(host.ActivateAndPlay());
        ASSERT_NO_FATAL_FAILURE(host.RenderTo(frame(delay / 1e9 + .25)));
        const auto start = host.Onset();
        ASSERT_LT(start, host.pcm.size());
        Sample(host, start + 512, .125f, 0);
        Sample(host, start + frame(.075) + 512, 0, 0);
        Sample(host, start + frame(delay / 1e9 + .075) + 512, .125f, 0);
    }
}

TEST(MusicSelectionHost, EarlierStartDisplacesAChoicePreparedForLaterInAnotherAction) {
    Choices host;
    const auto root = host.Pick();
    host.pack.steps = {host.pack.Play(root), host.pack.Play(root, 300000000)};
    harkentest::EngineSession session(HostConfig());
    ASSERT_EQ(VN_OK, session.InitResult());
    ASSERT_NO_FATAL_FAILURE(host.ActivateAndPlay());
    ASSERT_NO_FATAL_FAILURE(host.Render(24));
    const auto a = host.Onset();
    ASSERT_LT(a, host.pcm.size());
    Sample(host, a + 512, .125f, 0);
    const auto after = host.pcm.size();
    ASSERT_NO_FATAL_FAILURE(host.Again());
    ASSERT_NO_FATAL_FAILURE(host.RenderTo(frame(.6)));
    const auto second = std::find_if(host.right.begin() + after, host.right.end(), [](float v) { return v > 0; });
    ASSERT_NE(second, host.right.end());
    const auto b = static_cast<std::uint64_t>(second - host.right.begin());
    ASSERT_LT(b, frame(.2));
    Sample(host, b + 512, 0, .125f);
    Sample(host, a + frame(.3) + 512, .125f, 0);
    Sample(host, b + frame(.3) + 512, 0, .125f);
}


TEST(MusicSelectionHost, SeekRetainsTheDrawWhichActuallyStartsBeforeItsReplacement) {
    Choices host;
    const auto root = host.Pick();
    host.pack.steps = {host.pack.Play(root)};
    harkentest::EngineSession session(HostConfig());
    ASSERT_EQ(VN_OK, session.InitResult());
    ASSERT_NE(nullptr, harken::detail::ActiveEngine());
    ASSERT_NO_FATAL_FAILURE(host.ActivateAndPlay());
    ASSERT_NO_FATAL_FAILURE(host.Render(2));
    ASSERT_EQ(host.pcm.size(), host.Onset());

    VnMusicActionControlV1 request{};
    request.structSize = sizeof(request);
    request.firing = host.firing;
    request.command = VN_MUSIC_ACTION_SEEK;
    VnMusicActionStatusV1 status{};
    status.structSize = sizeof(status);
    ASSERT_EQ(VN_OK, Vn_ControlMusicAction(&request, &status));
    const auto swap = status.effectiveMixFrame;
    ASSERT_LT(swap, rate);
    ASSERT_NO_FATAL_FAILURE(host.Render(28));
    ASSERT_LT(host.Onset(), swap);
    Sample(host, swap - 1, .125f, 0);
    Sample(host, swap, 0, .125f);
    Sample(host, swap + 128, 0, .125f);
    const auto next = host.pcm.size();
    ASSERT_NO_FATAL_FAILURE(host.Again());
    ASSERT_NO_FATAL_FAILURE(host.Render(28));
    ASSERT_LT(host.Onset(next), host.pcm.size());
    Sample(host, host.Onset(next), .125f, 0);
}

TEST(MusicSelectionHost, ReselectingAPendingMatchCannotSpendASingleDrawTwice) {
    for (const auto lead : {9600u, 1536u, 1280u}) {
        SCOPED_TRACE(lead);
        Choices host;
        auto& score = host.score;
        auto& f = host.pack;
        const auto a = score.Part(.125f, 0, 3);
        const auto b = score.Part(0, .25f, 3);
        const auto c = score.Part(0, .375f, 3);
        const auto x = score.Part(0, .5f, 3);
        const auto match = score.Group({b, c}, score.inner, {});
        f.music.containers.back().response = m::Response::Fixed;
        const auto single = score.Group({match, x}, {}, {});
        auto& choice = f.music.containers.back();
        choice.mode = m::Mode::Single;
        choice.memoryScope = MemoryScopeV1::Global;
        f.rootId = score.Group({a, single}, f.variableId, {{.exitAt = m::ExitAt::NextBeat}}).stableId;
        harkentest::EngineSession session(HostConfig());
        ASSERT_EQ(VN_OK, session.InitResult());
        ASSERT_NO_FATAL_FAILURE(host.ActivateAndPlay());
        ASSERT_NO_FATAL_FAILURE(host.Render(24));
        const auto onset = host.Onset();
        ASSERT_LT(onset, host.pcm.size());
        ASSERT_EQ(VN_OK, Vn_SetValue(f.variableId, 1));
        const auto beat = onset + rate / 2;
        ASSERT_NO_FATAL_FAILURE(host.RenderTo(beat - lead));
        ASSERT_EQ(VN_OK, Vn_SetValue(score.inner, 1));
        const auto due = lead == 1280 ? beat + rate / 2 : beat;
        ASSERT_NO_FATAL_FAILURE(host.RenderTo(due + 4096));
        Sample(host, beat - 1, .125f, 0);
        if (due > beat) Sample(host, beat, .125f, 0);
        Sample(host, due, 0, .375f);
        Sample(host, due + 4095, 0, .375f);
        ASSERT_NO_FATAL_FAILURE(host.Stop());
        ASSERT_NO_FATAL_FAILURE(host.Again());
        ASSERT_NO_FATAL_FAILURE(host.Render(24));
        Sample(host, host.pcm.size() - 1, 0, .5f);
        host.Stop();
    }
}
} // namespace
