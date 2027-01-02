#include "Common/MusicScore.h"
#include "MusicReceiptProbe.h"
#include "container/MusicRuntime.h"
#include "container/MusicPlanService.h"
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

TEST(MusicSelectionHost, SilentStartRetriesAfterAnEarlierUnheardDrawIsWithdrawn) {
    Choices host;
    const auto audible = host.score.Sound(.1, .125f, 0);
    const auto empty = host.score.Group({}, {}, {});
    const auto root = host.score.Group({audible, empty}, {}, {});
    auto& config = host.pack.music.containers.back();
    config.mode = m::Mode::Single;
    config.memoryScope = MemoryScopeV1::Global;
    host.pack.rootId = root.stableId;
    const auto play = host.pack.Play(root);
    host.pack.steps = {play, play};
    harkentest::EngineSession session(HostConfig());
    ASSERT_EQ(VN_OK, session.InitResult());
    ASSERT_NO_FATAL_FAILURE(host.ActivateAndPlay());
    harken::detail::TimelineControlScope control;
    auto& engine = *session.Engine();
    auto& state = *engine.musicSession;
    auto& history = state.history;
    ASSERT_EQ(2u, history.pending.size());
    const auto at = history.pending.front().start;
    ASSERT_EQ(at, history.pending.back().start);
    ASSERT_EQ(0u, history.pending.front().row);
    ASSERT_EQ(1u, history.pending.back().row);
    for (const auto& tree : state.trees) {
        if (tree->plan.origin.identity.root != history.pending.front().attempt.op.root) continue;
        for (const auto& op : tree->operations)
            if (op->published && op->desc.targetFrame == at)
                ASSERT_EQ(VN_OK, op->audio.Stop(op->desc.key, at));
    }
    auto& queue = engine.voices.MusicAudio();
    queue.BeginQuantum(at, 1);
    queue.EndQuantum();
    harken_api::ObserveMusicAudio(engine);
    EXPECT_TRUE(history.committed.empty());
    ASSERT_EQ(1u, history.pending.size());
    EXPECT_EQ(1u, history.pending.front().row);
    harken_api::ObserveMusicAudio(engine);
    ASSERT_TRUE(history.pending.empty());
    ASSERT_EQ(1u, history.committed.size());
    EXPECT_EQ(1u, history.committed.front().draws);
    EXPECT_EQ(m::absent, history.committed.front().lastRow);
    for (const auto& tree : state.trees) EXPECT_FALSE(tree->failed);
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

#if HARKEN_ENGINE_DEV && defined(HARKEN_TEST_CORE_INJECTION)
enum class ResetPosition { None, Between, Before };

enum class ReceiptService { Observe, Stop, DistinctKeys, UnheardFirst, StopDuringClaim, UnheardDuringClaim };

void CheckReceiptPass(ResetPosition position, ReceiptService service = ReceiptService::Observe) {
    const bool stopping = service != ReceiptService::Observe;
    const bool distinct = service == ReceiptService::DistinctKeys;
    const bool unheard = service == ReceiptService::UnheardFirst || service == ReceiptService::UnheardDuringClaim;
    const bool inFlight = service == ReceiptService::StopDuringClaim || service == ReceiptService::UnheardDuringClaim;
    SCOPED_TRACE(static_cast<int>(position));
    const bool between = position == ResetPosition::Between;
    const auto resets = position == ResetPosition::None ? 0u : 1u;
    std::size_t insertion = 0;
    for (bool fail : {false, true}) {
        SCOPED_TRACE(fail);
        Choices host;
        // The Single starts before its first audible clip, with no voice
        // keeping the entry alive after the stop receipt is published.
        auto& music = host.pack.music;
        const auto single = [&] {
            const auto ref = host.score.Group({host.score.Part(.125f, 0, 1), host.score.Part(0, .125f, 1)}, {}, {});
            music.containers.back().mode = m::Mode::Single;
            music.containers.back().memoryScope = MemoryScopeV1::Global;
            return ref;
        };
        const auto root = single();
        const auto other = distinct ? single() : root;
        host.pack.rootId = root.stableId;
        for (auto& clip : music.clips) {
            clip.start = 192;
            clip.duration -= clip.start;
        }
        const auto play = host.pack.Play(root);
        host.pack.steps = {play, host.pack.Play(other)};
        if (resets) host.pack.steps.insert(host.pack.steps.begin() + (between ? 1 : 0), host.Reset(root));
        harkentest::EngineSession session(HostConfig());
        ASSERT_EQ(VN_OK, session.InitResult());
        ASSERT_NO_FATAL_FAILURE(host.ActivateAndPlay());
        harken::detail::TimelineControlScope control;
        auto& engine = *session.Engine();
        auto& state = *engine.musicSession;
        auto& history = state.history;
        ASSERT_EQ(2u, state.trees.size());
        ASSERT_EQ(2u, history.pending.size());
        ASSERT_EQ(resets, history.pendingResets.size());
        const auto at = history.pending.front().start;
        ASSERT_EQ(at, history.pending.back().start);
        const auto firstKey = history.pending.front().proposed.key;
        const auto secondKey = history.pending.back().proposed.key;
        ASSERT_EQ(!distinct, firstKey == secondKey);
        ASSERT_EQ(0u, history.pending.front().row);
        ASSERT_EQ(between || distinct ? 0u : 1u, history.pending.back().row);

        // Reversed service order must still settle in authoring order.
        auto& trees = state.trees;
        if (trees[0]->plan.origin.identity.executionOrdinal < trees[1]->plan.origin.identity.executionOrdinal)
            std::swap(trees[0], trees[1]);
        ASSERT_GT(trees[0]->plan.origin.identity.executionOrdinal, trees[1]->plan.origin.identity.executionOrdinal);
        for (auto& tree : trees) {
            ASSERT_TRUE(tree->activated);
            for (auto& op : tree->operations)
                if (op->published && op->desc.targetFrame == at)
                    ASSERT_EQ(VN_OK, op->audio.Stop(op->desc.key, unheard && tree == trees[1] ? at : at + 1));
        }
        auto& queue = engine.voices.MusicAudio();
        queue.BeginQuantum(at, 2);
        if (inFlight) {
            // Service Stop twice before the mixer publishes any receipts.
            EXPECT_EQ(VN_OK, Vn_StopActionFiring(host.firing, 0));
            EXPECT_EQ(VN_OK, Vn_Update());
            EXPECT_EQ(VN_OK, Vn_Update());
            for (const auto& tree : trees) {
                EXPECT_TRUE(tree->cancelled);
                if (unheard && tree == trees[1]) continue;
                EXPECT_TRUE(std::any_of(tree->operations.begin(), tree->operations.end(), [](const auto& op) {
                    const auto r = op->audio.Receipt();
                    return r.locked && r.targetStarted == m::forever && !op->retired;
                }));
            }
            queue.EndQuantum();
        } else {
            trees[0]->afterReceiptForTest = [](auto& owner, const auto&, const auto& receipt) {
                if (!receipt.locked) return;
                EXPECT_EQ(m::forever, receipt.targetStarted);
                owner.afterReceiptForTest = nullptr;
                harken::detail::ActiveEngine()->voices.MusicAudio().EndQuantum();
            };
            harken_api::ObserveMusicAudio(engine);
            if (trees[0]->afterReceiptForTest) queue.EndQuantum();
            ASSERT_FALSE(trees[0]->afterReceiptForTest);
        }
        ASSERT_EQ(2u, trees.size());
        EXPECT_TRUE(history.committed.empty());
        if (unheard && inFlight) {
            ASSERT_FALSE(trees[0]->plan.selections.empty());
            const auto& b = trees[0]->plan.selections.front();
            EXPECT_TRUE(std::any_of(history.pending.begin(), history.pending.end(), [&](const auto& draw) {
                return draw.attempt == b.attempt && draw.instance == b.instance;
            })) << history.pending.size();
        } else EXPECT_EQ(2u, history.pending.size());
        EXPECT_EQ(resets, history.pendingResets.size());
        for (auto& tree : trees) {
            ASSERT_FALSE(tree->failed);
            if (unheard && tree == trees[1]) {
                for (const auto& op : tree->operations) EXPECT_EQ(m::forever, op->audio.Receipt().targetStarted);
                continue;
            }
            EXPECT_TRUE(std::any_of(tree->operations.begin(), tree->operations.end(), [&](auto& op) {
                const auto r = op->audio.Receipt();
                return op->members.empty() && !op->retired && !op->claimObserved &&
                    r.targetStarted == at && r.stopped == at + 1;
            }));
        }
        if (stopping && !inFlight) {
            ASSERT_EQ(VN_OK, Vn_StopActionFiring(host.firing, 0));
            for (const auto& tree : trees) {
                auto* row = engine.ResolvePlayableService(tree->service);
                ASSERT_NE(nullptr, row);
                ASSERT_EQ(harken::EnginePlayableStartPhase::Cancelling, row->phase);
            }
        }
        if (unheard && !inFlight) {
            // The first reservation precedes Reset but never reached Start.
            ASSERT_EQ(VN_BACKPRESSURE, m::ApplySelectionReset(history.pendingResets.front(), history));
            ASSERT_EQ(VN_OK, Vn_Update());
            ASSERT_TRUE(history.committed.empty());
            ASSERT_EQ(1u, history.pendingResets.size());
            ASSERT_EQ(1u, history.pending.size());
            EXPECT_EQ(trees[0]->plan.selections.front().attempt, history.pending.front().attempt);
        } else if (!inFlight) {
            VnResult result = VN_OK;
            ASSERT_NO_FATAL_FAILURE(ProbeHistoryInsertion(history, distinct ? 1 : 0, insertion, [&] {
                if (stopping) result = Vn_Update();
                else harken_api::ObserveMusicAudio(engine);
            }));
            ASSERT_EQ(VN_OK, result);
        }
        if (fail) {
            ASSERT_EQ(2u, trees.size());
            ASSERT_EQ(distinct ? 1u : 2u, history.pending.size());
            ASSERT_EQ(resets, history.pendingResets.size());
            if (distinct) {
                ASSERT_EQ(1u, history.committed.size());
                EXPECT_EQ(firstKey, history.committed.front().key);
                EXPECT_EQ(1u, history.committed.front().version);
                EXPECT_EQ(1u, history.committed.front().draws);
                EXPECT_EQ(secondKey, history.pending.front().proposed.key);
            }
            if (position == ResetPosition::Before) {
                // Model an earlier reservation still blocking this Reset.
                ASSERT_GT(at, 0u);
                auto blocker = history.pending.front();
                blocker.mixFrame = at - 1;
                history.pending.insert(history.pending.begin(), blocker);
                ASSERT_EQ(VN_BACKPRESSURE, m::ApplySelectionReset(history.pendingResets.front(), history));
                harken_api::ObserveMusicAudio(engine);
                ASSERT_EQ(3u, history.pending.size());
                ASSERT_EQ(1u, history.pendingResets.size());
                history.pending.erase(history.pending.begin());
            }
            for (const auto& tree : trees) {
                ASSERT_FALSE(tree->failed);
                ASSERT_EQ(1u, tree->plan.selections.size());
                const auto& draw = tree->plan.selections.front();
                const bool committed = distinct && draw.proposed.key == firstKey;
                EXPECT_TRUE(std::any_of(tree->plan.instances.begin(), tree->plan.instances.end(), [&](const auto& i) {
                    return i.id == draw.instance && i.attempt == draw.attempt &&
                        i.actualStart == (committed ? at : m::forever);
                }));
                EXPECT_TRUE(std::any_of(tree->operations.begin(), tree->operations.end(), [&](const auto& op) {
                    if (op->retired || op->audio.Receipt().stopped != at + 1) return false;
                    for (std::size_t j = 0; j < op->events.size(); ++j) {
                        const auto& event = op->events[j];
                        if (event.kind == m::EventKind::Start && !event.leaf && event.instance == draw.instance &&
                            event.attempt == draw.attempt && op->acknowledged[j] == committed) return true;
                    }
                    return false;
                }));
            }
        }
        // Keep the plans readable for actualStart checks after the services detach.
        ASSERT_EQ(2u, trees.size());
        auto observed = trees;
        if (unheard && inFlight) harken_api::ObserveMusicAudio(engine);
        for (int pass = 0; pass < 2; ++pass) {
            harken_api::ObserveMusicAudio(engine);
            EXPECT_TRUE(history.pending.empty());
            EXPECT_TRUE(history.pendingResets.empty());
            ASSERT_EQ(distinct ? 2u : 1u, history.committed.size());
            EXPECT_EQ(firstKey, history.committed.front().key);
            EXPECT_EQ(secondKey, history.committed.back().key);
            for (const auto& state : history.committed) {
                EXPECT_EQ(between || distinct ? 0u : 1u, state.lastRow);
                EXPECT_EQ(between || distinct || unheard ? 1u : 2u, state.version);
                EXPECT_EQ(between || distinct || unheard ? 1u : 2u, state.draws);
            }
            for (const auto& tree : observed) {
                EXPECT_FALSE(tree->failed);
                ASSERT_EQ(1u, tree->plan.selections.size());
                const auto& draw = tree->plan.selections.front();
                EXPECT_TRUE(std::any_of(tree->plan.instances.begin(), tree->plan.instances.end(), [&](const auto& i) {
                    return i.id == draw.instance && i.attempt == draw.attempt &&
                        i.actualStart == (unheard && tree == observed[1] ? m::forever : at);
                }));
            }
        }
        observed.clear();
        if (stopping) {
            ASSERT_NO_FATAL_FAILURE(host.Render(24));
            ASSERT_NO_FATAL_FAILURE(host.CheckEnd(VN_ACTION_OUTCOME_CANCELLED));
        } else ASSERT_NO_FATAL_FAILURE(host.Stop());
        ASSERT_NO_FATAL_FAILURE(host.Render(2));
        EXPECT_TRUE(trees.empty());
        EXPECT_TRUE(history.pending.empty());
        EXPECT_TRUE(history.pendingResets.empty());
        if (unheard || inFlight) break;
    }
}

TEST(MusicSelectionHost, AReceiptPassSpansRootsAndDefersConcurrentStopsAndResets) {
    CheckReceiptPass(ResetPosition::None);
    CheckReceiptPass(ResetPosition::Between);
    CheckReceiptPass(ResetPosition::Before);
}

TEST(MusicSelectionHost, StoppingRootsKeepTheirStartedDrawsThroughAnInsertionFailure) {
    CheckReceiptPass(ResetPosition::None, ReceiptService::Stop);
    CheckReceiptPass(ResetPosition::Before, ReceiptService::Stop);
}

TEST(MusicSelectionHost, SecondKeyRetriesWithoutReplayingTheFirstDraw) {
    CheckReceiptPass(ResetPosition::None, ReceiptService::DistinctKeys);
}

TEST(MusicSelectionHost, AStoppedUnheardRootUnblocksTheNextReset) {
    CheckReceiptPass(ResetPosition::Between, ReceiptService::UnheardFirst);
}

TEST(MusicSelectionHost, StoppingDuringTheClaimKeepsBothStartsUntilEndQuantum) {
    CheckReceiptPass(ResetPosition::None, ReceiptService::StopDuringClaim);
}

TEST(MusicSelectionHost, ClosingAnUnheardRootPreservesTheClaimOnTheNextRoot) {
    CheckReceiptPass(ResetPosition::None, ReceiptService::UnheardDuringClaim);
}
#endif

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
