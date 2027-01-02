#include "Common/ObjectIdTestSupport.h"
#include "Common/TestUtil.h"
#include "Engine.h"
#include "action/EntryOwnership.h"
#include "playback/FrontierOwnership.h"

#include <gtest/gtest.h>

namespace {

TEST(ActionBacking, ADeferredReservationCanOnlyBeInstalledOnce) {
    harkentest::EngineSession session(harkentest::MakeNullConfig(8, 256, 48000));
    ASSERT_EQ(VN_OK, session.InitResult());
    auto& engine = *session.Engine();
    {
        harken::Engine::DeferredTreeBacking held;
        ASSERT_TRUE(held.AddRenderScratch(2));
        ASSERT_TRUE(engine.PrepareDeferredTrees(held));
        EXPECT_EQ(2u, engine.ReservedRenderScratch());
        EXPECT_FALSE(engine.PrepareDeferredTrees(held));
        EXPECT_FALSE(held.AddRenderScratch(1));
        EXPECT_EQ(2u, engine.ReservedRenderScratch());
    }
    EXPECT_EQ(0u, engine.ReservedRenderScratch());
}

TEST(ActionBacking, LateScheduleFailureDoesNotChargeScratchOrInstallWidth) {
    harkentest::EngineSession session(harkentest::MakeNullConfig(8, 256, 48000));
    ASSERT_EQ(VN_OK, session.InitResult());
    auto& engine = *session.Engine();
    {
        harken::Engine::DeferredTreeBacking tree;
        ASSERT_TRUE(tree.Include(1, 1, 0, 0, 0, 0, 0));
        ASSERT_TRUE(tree.AddQueueBanks(1, 0, {1, 1}));
        ASSERT_TRUE(tree.AddRenderScratch(2));
        const auto before = engine.nativeBackingAllocationCountForTest;
        engine.forcePreparedScheduleAllocationFailureForTest = true;
        const bool prepared = engine.PrepareDeferredTrees(tree);
        engine.forcePreparedScheduleAllocationFailureForTest = false;
        EXPECT_GT(engine.nativeBackingAllocationCountForTest, before);
        EXPECT_FALSE(prepared);
        EXPECT_EQ(0u, engine.ReservedRenderScratch());
        EXPECT_EQ(0u, engine.RequiredDeferredTreeWidth());
    }
    harken::Engine::DeferredTreeBacking retry;
    ASSERT_TRUE(retry.Include(1, 1, 0, 0, 0, 0, 0));
    ASSERT_TRUE(retry.AddQueueBanks(1, 0, {1, 1}));
    ASSERT_TRUE(retry.AddRenderScratch(2));
    ASSERT_TRUE(engine.PrepareDeferredTrees(retry));
    EXPECT_EQ(2u, engine.ReservedRenderScratch());
    EXPECT_EQ(1u, engine.RequiredDeferredTreeWidth());
}

TEST(ActionBacking, ResetReceiptCannotRetireTheNextGenerationAtTheSameAddress) {
    harkentest::EngineSession session(harkentest::MakeNullConfig(2, 256, 48000));
    ASSERT_EQ(VN_OK, session.InitResult());
    auto& engine = *session.Engine();
    harken::EngineFrontierAttemptToken original{}, next{}, neighbor{};
    auto* first = harken_api::AcquireFrontierAttempt(engine, &original);
    auto* other = harken_api::AcquireFrontierAttempt(engine, &neighbor);
    ASSERT_NE(nullptr, first);
    ASSERT_NE(nullptr, other);
    harken::Engine::NativeBackingReturnPlan old;
    ASSERT_TRUE(harken_api::PrepareImmediateActionPlayScratchReset(engine, first, &old));
    EXPECT_FALSE(harken_api::CommitImmediateActionPlayScratchReset(engine, other, old));
    EXPECT_EQ(other, harken_api::FindFrontierAttempt(engine, neighbor));
    ASSERT_TRUE(harken_api::ResetImmediateActionPlayScratch(engine, first));
    ASSERT_EQ(first, harken_api::AcquireFrontierAttempt(engine, &next));
    ASSERT_EQ(original.slot, next.slot);
    ASSERT_NE(original.generation, next.generation);
    EXPECT_FALSE(harken_api::CommitImmediateActionPlayScratchReset(engine, first, old));
    EXPECT_EQ(first, harken_api::FindFrontierAttempt(engine, next));
    EXPECT_EQ(other, harken_api::FindFrontierAttempt(engine, neighbor));
    EXPECT_EQ(harken::EngineFrontierAttemptPhase::Preparing, first->storage.phase);
    EXPECT_TRUE(harken_api::ResetImmediateActionPlayScratch(engine, first));
    EXPECT_TRUE(harken_api::ResetImmediateActionPlayScratch(engine, other));
}

TEST(ActionBacking, PublicationInvalidatesAnEarlierPrivateReset) {
    harkentest::EngineSession session(harkentest::MakeNullConfig(2, 256, 48000));
    ASSERT_EQ(VN_OK, session.InitResult());
    auto& engine = *session.Engine();
    auto* scratch = harken_api::AcquireFrontierAttempt(engine);
    ASSERT_NE(nullptr, scratch);
    harken::Engine::NativeBackingReturnPlan plan;
    ASSERT_TRUE(harken_api::PrepareImmediateActionPlayScratchReset(engine, scratch, &plan));
    EXPECT_FALSE(engine.CommitNativeBackingTransferEnd(*scratch, plan));
    const auto before = scratch->storage.phase;
    scratch->storage.phase = harken::EngineFrontierAttemptPhase::Published;
    EXPECT_FALSE(harken_api::CommitImmediateActionPlayScratchReset(engine, scratch, plan));
    EXPECT_EQ(harken::EngineFrontierAttemptPhase::Published, scratch->storage.phase);
    scratch->storage.phase = before;
    EXPECT_TRUE(harken_api::ResetImmediateActionPlayScratch(engine, scratch));
}

TEST(ActionBacking, TerminalRootDropsAccessButKeepsStorageUntilTheLastBorrow) {
    harkentest::EngineSession session(harkentest::MakeNullConfig(8, 256, 48000));
    ASSERT_EQ(VN_OK, session.InitResult());
    auto& engine = *session.Engine();
    harken::PreparedActionFiring root{};
    ASSERT_TRUE(engine.actionFirings.PrepareRoot(harkentest::ObjectId(93), 1, 1, &root));
    auto tree = std::make_unique<harken::Engine::DeferredTreeBacking>();
    ASSERT_TRUE(tree->Include(1, 1, 0, 0, 0, 0, 0));
    ASSERT_TRUE(tree->AddRenderScratch(2));
    ASSERT_TRUE(engine.PrepareDeferredTrees(*tree));
    harken::StableStoragePreparation instances;
    ASSERT_TRUE(engine.playableInstances.PrepareFutureAcquisitions(1, &instances));
    const auto* original = tree.get();
    ASSERT_TRUE(engine.actionFirings.AdoptPreparedPlayableBacking(root, std::move(instances), std::move(tree)));
    harken::ActionFiringStepResult step{};
    ASSERT_TRUE(engine.actionFirings.SetPreparedStep(root, 0, step));
    const auto handle = root.Handle();
    ASSERT_TRUE(engine.actionFirings.Commit(&root, 1));
    ASSERT_EQ(1u, engine.RequiredDeferredTreeWidth());
    {
        auto outer = engine.UseDeferredTrees(handle, handle);
        ASSERT_TRUE(engine.actionPlayScratch.PreparedUseActive());
        ASSERT_EQ(original, engine.actionFirings.TreeBackingFor(handle));
        {
            auto inner = engine.UseDeferredTrees(handle, handle);
            ASSERT_EQ(original, engine.actionFirings.TreeBackingFor(handle));
            ASSERT_TRUE(engine.actionFirings.MarkTerminal(handle));
            EXPECT_EQ(nullptr, engine.actionFirings.TreeBackingFor(handle));
            EXPECT_EQ(2u, engine.ReservedRenderScratch());
            EXPECT_EQ(1u, engine.RequiredDeferredTreeWidth());
        }
        ASSERT_TRUE(engine.actionFirings.ReleaseRoot(handle));
        EXPECT_TRUE(engine.actionPlayScratch.PreparedUseActive());
        EXPECT_EQ(2u, engine.ReservedRenderScratch());
        EXPECT_EQ(1u, engine.RequiredDeferredTreeWidth());
    }
    EXPECT_FALSE(engine.actionPlayScratch.PreparedUseActive());
    EXPECT_EQ(0u, engine.RequiredDeferredTreeWidth());
    EXPECT_EQ(0u, engine.ReservedRenderScratch());
}

} // namespace
