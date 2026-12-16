// Pins the capacity contract's declared bounds. Every capacity the engine
// publishes as a configurable quantity owes callers two facts that no other
// test states: the largest value it accepts, and that one past it is refused
// with a defined code rather than attempted. These tests are the reason those
// two numbers cannot drift silently -- a resolver that lost a bound, or a
// bound that moved, fails here and nowhere else.
#include "Common/ObjectIdTestSupport.h"
#include <harken/Harken.h>
#include <harken/HarkenDevelopment.h>

#include "Common/TestUtil.h"
#include "AllocationProbe.h"
#include "Engine.h"
#include "EngineQueueScheduleStorage.h"

#include "harken/core/EngineConfig.h"
#include "harken/core/LogRing.h"
#include "harken/core/NotificationQueue.h"
#include "harken/core/ScheduledTransactionPool.h"
#include "harken/render/FrontierTimelineFinalizer.h"

#include <gtest/gtest.h>

#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <limits>
#include <new>
#include <type_traits>
#include <vector>

namespace harken::detail {
struct EnginePlayablePartitionTestAccess {
    static EnginePlayableServiceToken ChangeOwner(EnginePlayablePartitionPool& pool,
        EnginePlayablePartitionToken token, EnginePlayableServiceToken replacement) {
        auto& slot = pool.slots_[token.slot];
        const auto original = slot.owner;
        slot.owner = replacement;
        return original;
    }
    static void SeedFreeStorageIssuer(EnginePlayablePartitionPool& pool, std::uint64_t marker) {
        EXPECT_EQ(0u, pool.OccupiedCount());
        pool.nextOriginalStorageMarker_ = marker;
    }
    static void SeedFreeGeneration(EnginePlayablePartitionPool& pool, unsigned index,
        std::uint64_t generation) {
        auto& slot = pool.slots_[index];
        EXPECT_FALSE(slot.occupied);
        slot.generation = generation;
    }
};
}

namespace {

using PartitionPool = harken::EnginePlayablePartitionPool;
#if !defined(HARKEN_RT_QUALIFICATION)
TEST(CapacityContract, CaptureRetainsPublicationAtAnUnvisitedSlotInTheSameQuantum) {
    harkentest::EngineSession session(harkentest::MakeNullConfig(4, 64, 48000));
    ASSERT_EQ(VN_OK, session.InitResult());
    auto& engine = *session.Engine();
    const auto run = [&](bool reference, bool duringCapture, unsigned reusedSlot) {
        SCOPED_TRACE(::testing::Message() << "reference=" << reference << " during=" << duringCapture
                     << " reusedSlot=" << reusedSlot);
        harken::ImmediateActionLane lane;
        ASSERT_TRUE(lane.Reset({std::max(2u, reusedSlot + 1u), 4, 4, 64}));
        lane.UseFullCaptureScanForTest(reference);
        harken::ImmediateLaneTimelineFinalizer mix(engine.voices, engine.timelineArms);
        ASSERT_TRUE(mix.Attach(lane, 64));
        harken::TimelineProgramReadFence fences[2];
        harken::TimelineProgramView programs[2]{};
        harken::ImmediateLaneHandle handles[2]{};
        const auto place = [&](unsigned i) {
            programs[i].readFence = &fences[i];
            harken::ImmediateLaneEvent event{};
            event.event.program.program = &programs[i];
            std::uint64_t anchor = 0;
            return lane.Reserve(i + 1u, 1, &handles[i]) && lane.Prepare(handles[i], &event, 1) &&
                lane.TryPlace(handles[i], 64, 1, &anchor) && anchor == 64;
        };
        ASSERT_TRUE(place(0));
        ASSERT_TRUE(lane.Publish(handles[0]));
        std::vector<harken::ImmediateLaneHandle> occupied(reusedSlot == 0 ? 0u : reusedSlot - 1u);
        for (auto& handle : occupied) ASSERT_TRUE(lane.Reserve(7, 1, &handle));
        if (reusedSlot == 0) {
            ASSERT_TRUE(place(1));
        } else {
            harken::ImmediateLaneHandle previous;
            ASSERT_TRUE(lane.Reserve(8, 1, &previous));
            ASSERT_EQ(reusedSlot, previous.slot);
            ASSERT_TRUE(lane.Retire(previous));
        }
        bool called = false;
        auto publish = [&] {
            if (called) return;
            called = true;
            if (reusedSlot != 0) {
                ASSERT_TRUE(place(1));
                ASSERT_EQ(reusedSlot, handles[1].slot);
            }
            ASSERT_TRUE(lane.Publish(handles[1]));
        };
        if (duringCapture) lane.SetCaptureGateHookForTest([](void* ptr) {
            (*static_cast<decltype(publish)*>(ptr))();
        }, &publish);
        ASSERT_TRUE(mix.Capture(1));
        lane.SetCaptureGateHookForTest(nullptr, nullptr);
        if (!duringCapture) publish();
        ASSERT_TRUE(called);
        EXPECT_TRUE(fences[0].WasRead());
        EXPECT_EQ(duringCapture, fences[1].WasRead());
        mix.Discard();
        mix.Finish();
        EXPECT_FALSE(mix.Capture(2));
        mix.Discard();
        mix.Finish();
        for (auto handle : handles) {
            (void)lane.Cancel(handle);
            EXPECT_TRUE(lane.Retire(handle, 3));
        }
        for (auto handle : occupied) EXPECT_TRUE(lane.Retire(handle));
    };
    for (bool reference : {true, false}) {
        for (bool during : {true, false}) {
            for (unsigned reusedSlot : {0u, 1u, 65u})
                ASSERT_NO_FATAL_FAILURE(run(reference, during, reusedSlot));
        }
    }
}
#endif
static_assert(!std::is_aggregate_v<PartitionPool::ReservationInput>);
static_assert(!std::is_constructible_v<PartitionPool::ReservationInput,
    PartitionPool*, harken::EnginePlayablePartitionToken, harken::EnginePlayableServiceToken>);
static_assert(!std::is_copy_constructible_v<PartitionPool>);
static_assert(!std::is_move_constructible_v<PartitionPool>);
static_assert(!std::is_copy_constructible_v<PartitionPool::PreparedCommitProof>);

static_assert(!std::is_copy_constructible_v<PartitionPool::OriginalStoragePin>);
static_assert(!std::is_aggregate_v<PartitionPool::OriginalStoragePin>);

TEST(EngineQueueScheduleStorage, PreparedSupplySurvivesOwnerReleaseAndRetiredBorrower) {
    using Storage = harken::EngineQueueScheduleStorage;
    Storage storage;
    harken::EngineQueueScheduleColumns old;
    Storage::Loan oldLoan;
    ASSERT_TRUE(storage.Acquire(old, {1, 1}, &oldLoan));
    old.events[0].payload = 42;
    const auto* originalEvents = old.events.data();
    Storage::Preparation first, second;
    ASSERT_TRUE(storage.Prepare({2, 3}, 3, &first));
    const auto preparedBytes = storage.StorageBytes();
    unsigned allocations = 0;
    const auto refuseAllocation = [&]() noexcept { ++allocations; return false; };
    ASSERT_TRUE(storage.Prepare({2, 3}, 0, &second, refuseAllocation));
    EXPECT_EQ(0u, allocations);
    EXPECT_EQ(preparedBytes, storage.StorageBytes());
    Storage::Preparation moved(std::move(first));
    first = std::move(second);
    auto use = moved.Use();
    ASSERT_TRUE(use.Valid());
    moved.Release();
    first.Release();
    EXPECT_FALSE(storage.CollectUnused());
    Storage::Preparation refused;
    EXPECT_FALSE(storage.Prepare({4, 6}, 1, &refused, refuseAllocation));
    std::array<harken::EngineQueueScheduleColumns, 3> columns;
    std::array<Storage::Loan, 3> loans;
    ASSERT_TRUE(storage.Acquire(columns[0], {2, 3}, &loans[0], refuseAllocation));
    ASSERT_TRUE(storage.Acquire(columns[1], {2, 3}, &loans[1], refuseAllocation));
    EXPECT_EQ(originalEvents, old.events.data());
    EXPECT_EQ(42u, old.events[0].payload);
    EXPECT_EQ(preparedBytes, storage.StorageBytes());
    const auto allocationsBefore = allocation_probe::count;
    allocation_probe::enabled = true;
    oldLoan.Reset();
    const bool acquired = storage.Acquire(columns[2], {2, 3}, &loans[2], refuseAllocation);
    for (auto& loan : loans) loan.Reset();
    allocation_probe::enabled = false;
    ASSERT_TRUE(acquired);
    EXPECT_EQ(allocationsBefore, allocation_probe::count);
    EXPECT_EQ(0u, allocations);
    EXPECT_EQ(preparedBytes, storage.StorageBytes());
    for (const auto& column : columns) EXPECT_EQ(0u, column.StorageBytes());
    use.Release();
    ASSERT_TRUE(storage.CollectUnused());
    EXPECT_EQ(0u, storage.StorageBytes());
}

TEST(EngineQueueScheduleStorage, EachReservationCanOnlyBorrowItsOwnShare) {
    using Storage = harken::EngineQueueScheduleStorage;
    Storage storage;
    Storage::Preparation first, second;
    ASSERT_TRUE(storage.Prepare({1, 1}, 1, &first));
    ASSERT_TRUE(storage.Prepare({1, 1}, 1, &second));
    harken::EngineQueueScheduleColumns a, b;
    Storage::Loan loanA, loanB;
    const auto noGrowth = [] { return false; };
    auto firstUse = first.Use();
    ASSERT_TRUE(storage.Acquire(a, {1, 1}, &loanA, noGrowth));
    EXPECT_FALSE(storage.Acquire(b, {1, 1}, &loanB, noGrowth));
    if (loanB.Valid()) loanB.Reset();
    {
        auto secondUse = second.Use();
        ASSERT_TRUE(storage.Acquire(b, {1, 1}, &loanB, noGrowth));
        loanA.Reset();
        EXPECT_FALSE(storage.Acquire(a, {1, 1}, &loanA, noGrowth));
    }
    ASSERT_TRUE(storage.Acquire(a, {1, 1}, &loanA, noGrowth));
}

TEST(EngineQueueScheduleStorage, FailingTheReservationRecordLeavesPreparedRowsAvailable) {
    harken::EngineQueueScheduleStorage storage;
    harken::EngineQueueScheduleStorage::Preparation initial, refused;
    ASSERT_TRUE(storage.Prepare({1, 1}, 1, &initial));
    const auto originalBytes = storage.StorageBytes();
    unsigned allocations = 0;
    // First count all allocation sites, then refuse just the final reservation record.
    {
        harken::EngineQueueScheduleStorage copy;
        harken::EngineQueueScheduleStorage::Preparation a, b;
        ASSERT_TRUE(copy.Prepare({1, 1}, 1, &a));
        ASSERT_TRUE(copy.Prepare({1, 1}, 1, &b, [&] { ++allocations; return true; }));
    }
    ASSERT_GT(allocations, 0u);
    EXPECT_FALSE(storage.Prepare({1, 1}, 1, &refused, [&] { return --allocations != 0; }));
    EXPECT_FALSE(refused.Valid());
    EXPECT_EQ(originalBytes, storage.StorageBytes());
    ASSERT_TRUE(storage.Prepare({1, 1}, 1, &refused));
}

TEST(EngineQueueScheduleStorage, FailedShapeRaisePreservesExistingSupplyAndPointers) {
    using Storage = harken::EngineQueueScheduleStorage;
    Storage storage;
    Storage::Preparation baseline;
    ASSERT_TRUE(storage.Prepare({1, 2}, 2, &baseline));
    std::array<harken::EngineQueueScheduleColumns, 3> columns;
    std::array<Storage::Loan, 3> loans;
    ASSERT_TRUE(storage.Acquire(columns[0], {1, 2}, &loans[0]));
    const auto* originalEvents = columns[0].events.data();
    columns[0].events[0].payload = 73;
    const auto originalBytes = storage.StorageBytes();
    for (unsigned failure = 0; failure != 12; ++failure) {
        unsigned remaining = failure;
        const auto allowPrefix = [&]() noexcept {
            if (remaining == 0) return false;
            --remaining;
            return true;
        };
        Storage::Preparation refused;
        EXPECT_FALSE(storage.Prepare({4, 8}, 1, &refused, allowPrefix));
        EXPECT_FALSE(refused.Valid());
        EXPECT_EQ(originalBytes, storage.StorageBytes());
        EXPECT_EQ(originalEvents, columns[0].events.data());
        EXPECT_EQ(73u, columns[0].events[0].payload);
    }
    auto use = baseline.Use();
    const auto refuseAllocation = []() noexcept { return false; };
    ASSERT_TRUE(storage.Acquire(columns[1], {1, 2}, &loans[1], refuseAllocation));
    ASSERT_TRUE(storage.Acquire(columns[2], {1, 2}, &loans[2], refuseAllocation));
    for (auto& loan : loans) loan.Reset();
    EXPECT_EQ(originalBytes, storage.StorageBytes());
    use.Release();
    baseline.Release();
    ASSERT_TRUE(storage.CollectUnused());
    EXPECT_EQ(0u, storage.StorageBytes());
}

TEST(EngineQueueScheduleStorage, OrdinaryGrowthUpgradesOnlyOneGroupAndCleanupKeepsLoans) {
    using Storage = harken::EngineQueueScheduleStorage;
    Storage storage;
    harken::EngineQueueScheduleColumns columns;
    Storage::Loan loan;
    ASSERT_TRUE(storage.Acquire(columns, {1, 2}, &loan));
    const auto smallBytes = columns.StorageBytes();
    const auto metadataBytes = storage.StorageBytes() - smallBytes;
    EXPECT_GT(metadataBytes, 0u);
    EXPECT_LT(metadataBytes, smallBytes);
    loan.Reset();
    const auto retainedBytes = storage.StorageBytes();
    unsigned allowance = 1;
    const auto partialAllocation = [&]() noexcept {
        if (allowance == 0) return false;
        --allowance;
        return true;
    };
    EXPECT_FALSE(storage.Acquire(columns, {8, 17}, &loan, partialAllocation));
    EXPECT_FALSE(loan.Valid());
    EXPECT_EQ(retainedBytes, storage.StorageBytes());
    ASSERT_TRUE(storage.Acquire(columns, {8, 17}, &loan));
    EXPECT_EQ(metadataBytes + columns.StorageBytes(), storage.StorageBytes());
    const auto* originalEvents = columns.events.data();
    columns.events[0].payload = 91;
    harken::EngineQueueScheduleColumns snapshot(columns), assigned;
    assigned = columns;
    EXPECT_NE(originalEvents, snapshot.events.data());
    EXPECT_EQ(91u, snapshot.events[0].payload);
    EXPECT_EQ(91u, assigned.events[0].payload);
    ASSERT_TRUE(storage.CollectUnused());
    EXPECT_EQ(originalEvents, columns.events.data());
    EXPECT_EQ(91u, columns.events[0].payload);
    EXPECT_EQ(metadataBytes + columns.StorageBytes(), storage.StorageBytes());
    loan.Reset();
    ASSERT_TRUE(storage.CollectUnused());
    EXPECT_EQ(0u, storage.StorageBytes());
}

TEST(EngineQueueScheduleStorage, ZeroShapeAndMovedLoansUseOnlyPreparedRows) {
    using Storage = harken::EngineQueueScheduleStorage;
    Storage storage;
    Storage::Preparation preparation;
    ASSERT_TRUE(storage.Prepare({}, 2, &preparation));
    const auto metadataBytes = storage.StorageBytes();
    EXPECT_GT(metadataBytes, 0u);
    std::array<harken::EngineQueueScheduleColumns, 3> columns;
    std::array<Storage::Loan, 3> loans;
    auto use = preparation.Use();
    const auto refuseAllocation = []() noexcept { return false; };
    ASSERT_TRUE(storage.Acquire(columns[0], {}, &loans[0], refuseAllocation));
    EXPECT_FALSE(storage.Acquire(columns[0], {}, &loans[2], refuseAllocation));
    ASSERT_TRUE(storage.Acquire(columns[1], {}, &loans[1], refuseAllocation));
    EXPECT_FALSE(storage.Acquire(columns[2], {}, &loans[2], refuseAllocation));
    loans[2] = std::move(loans[0]);
    EXPECT_FALSE(loans[0].Valid());
    loans[2].Reset();
    EXPECT_FALSE(storage.Acquire(columns[2], {1, 1}, &loans[2], refuseAllocation));
    ASSERT_TRUE(storage.Acquire(columns[2], {}, &loans[2], refuseAllocation));
    EXPECT_EQ(metadataBytes, storage.StorageBytes());
    for (const auto& column : columns) EXPECT_EQ(0u, column.StorageBytes());
}

TEST(StableBackingPreparation, PartialPagePrefixRetainsContentsAndResumesAtTheSameAddress) {
    harken::detail::StablePageReservation storage;
    const auto page = storage.SystemPageBytes();
    ASSERT_GT(page, 0u);
    ASSERT_TRUE(storage.Reserve(8u * page, alignof(std::uint64_t)));
    auto* const address = static_cast<unsigned char*>(storage.Address());
    ASSERT_TRUE(storage.CommitThrough(3u * page - 1u));
    ASSERT_EQ(3u * page, storage.CommittedBytes());
    std::memset(address, 0x5a, 3u * page);

    storage.SetCommitPageLimitForTests(2);
    EXPECT_FALSE(storage.CommitThrough(6u * page - 1u));
    ASSERT_EQ(5u * page, storage.CommittedBytes());
    EXPECT_EQ(address, storage.Address());
    EXPECT_TRUE(std::all_of(address, address + 3u * page,
        [](unsigned char value) { return value == 0x5a; }));
    EXPECT_TRUE(std::all_of(address + 3u * page, address + 5u * page,
        [](unsigned char value) { return value == 0; }));
    EXPECT_TRUE(storage.CommitThrough(5u * page));
    EXPECT_FALSE(storage.CommitThrough(6u * page));
    EXPECT_FALSE(storage.CommitThrough(storage.ReservedBytes() + 1u));
    EXPECT_EQ(5u * page, storage.CommittedBytes());

    storage.SetCommitPageLimitForTests(1);
    ASSERT_TRUE(storage.CommitThrough(6u * page));
    EXPECT_EQ(6u * page, storage.CommittedBytes());
    EXPECT_TRUE(std::all_of(address + 5u * page, address + 6u * page,
        [](unsigned char value) { return value == 0; }));
    {
        harken::memguard::AudioThreadScope audio;
        EXPECT_FALSE(storage.CommitThrough(7u * page));
    }
    EXPECT_EQ(6u * page, storage.CommittedBytes());
}

TEST(StableBackingPreparation, SparsePageRetryPreservesLiveRunsAcrossDirectoryWords) {
    harken::detail::StablePageReservation storage;
    const auto page = storage.SystemPageBytes();
    ASSERT_GT(page, 0u);
    ASSERT_TRUE(storage.Reserve(70u * page, alignof(std::uint64_t), true));
    auto* const address = static_cast<unsigned char*>(storage.Address());
    ASSERT_TRUE(storage.CommitRange(60u * page, 2u * page));
    ASSERT_TRUE(storage.CommitRange(65u * page, 2u * page));
    std::memset(address + 60u * page, 0x5a, 2u * page);
    std::memset(address + 65u * page, 0xa5, 2u * page);
    storage.SetCommitPageLimitForTests(4);
    EXPECT_FALSE(storage.CommitRange(59u * page, 10u * page));
    ASSERT_EQ(8u * page, storage.CommittedBytes());
    EXPECT_EQ(address, storage.Address());
    for (const auto index : {59u, 62u, 63u, 64u})
        EXPECT_TRUE(std::all_of(address + index * page, address + (index + 1u) * page,
            [](unsigned char value) { return value == 0; }));
    EXPECT_TRUE(storage.CommitRange(59u * page, 8u * page));
    EXPECT_FALSE(storage.CommitRange(67u * page, page));
    EXPECT_EQ(8u * page, storage.CommittedBytes());

    storage.SetCommitPageLimitForTests(SIZE_MAX);
    ASSERT_TRUE(storage.CommitRange(59u * page, 10u * page));
    EXPECT_EQ(10u * page, storage.CommittedBytes());
    EXPECT_TRUE(std::all_of(address + 60u * page, address + 62u * page,
        [](unsigned char value) { return value == 0x5a; }));
    EXPECT_TRUE(std::all_of(address + 65u * page, address + 67u * page,
        [](unsigned char value) { return value == 0xa5; }));
    for (const auto index : {67u, 68u})
        EXPECT_TRUE(std::all_of(address + index * page, address + (index + 1u) * page,
            [](unsigned char value) { return value == 0; }));
    storage.SetCommitPageLimitForTests(0);
    EXPECT_TRUE(storage.CommitThrough(0));
    EXPECT_TRUE(storage.CommitRange(59u * page + 1u, 10u * page - 2u));
    EXPECT_FALSE(storage.CommitRange(storage.ReservedBytes(), 1));
    EXPECT_EQ(10u * page, storage.CommittedBytes());
}

TEST(StableBackingPreparation, SparseDirectoryAllocationFailureCanRetryAndSwapLiveBacking) {
    harken::detail::StablePageReservation storage, other;
    const auto page = storage.SystemPageBytes();
    ASSERT_GT(page, 0u);

    const auto savedEnabled = allocation_probe::enabled;
    const auto savedFailAt = allocation_probe::failAt;
    const auto savedCountIf = allocation_probe::countIf;
    allocation_probe::countIf = nullptr;
    allocation_probe::failAt = allocation_probe::count + 1;
    allocation_probe::enabled = true;
    const bool reserved = storage.Reserve(70u * page, alignof(std::uint64_t), true);
    const bool faultReached = allocation_probe::failAt == 0;
    allocation_probe::enabled = savedEnabled;
    allocation_probe::failAt = savedFailAt;
    allocation_probe::countIf = savedCountIf;

    EXPECT_TRUE(faultReached);
    EXPECT_FALSE(reserved);
    EXPECT_EQ(nullptr, storage.Address());
    EXPECT_EQ(0u, storage.ReservedBytes());
    EXPECT_EQ(0u, storage.CommittedBytes());
    EXPECT_EQ(0u, storage.DirectoryBytes());
    ASSERT_TRUE(storage.Reserve(70u * page, alignof(std::uint64_t), true));
    ASSERT_TRUE(storage.CommitRange(65u * page, page));
    auto* const sparseAddress = static_cast<unsigned char*>(storage.Address());
    std::memset(sparseAddress + 65u * page, 0x5a, page);
    const auto directoryBytes = storage.DirectoryBytes();
    EXPECT_GT(directoryBytes, 0u);
    storage.SetCommitPageLimitForTests(0);

    ASSERT_TRUE(other.Reserve(page, alignof(std::uint64_t)));
    ASSERT_TRUE(other.CommitThrough(page));
    auto* const denseAddress = static_cast<unsigned char*>(other.Address());
    std::memset(denseAddress, 0xa5, page);
    storage.Swap(other);

    EXPECT_EQ(sparseAddress, other.Address());
    EXPECT_EQ(denseAddress, storage.Address());
    EXPECT_EQ(directoryBytes, other.DirectoryBytes());
    EXPECT_EQ(0u, storage.DirectoryBytes());
    EXPECT_TRUE(other.CommitRange(65u * page, page));
    EXPECT_FALSE(other.CommitRange(66u * page, page));
    EXPECT_TRUE(storage.CommitThrough(page));
    EXPECT_TRUE(std::all_of(sparseAddress + 65u * page, sparseAddress + 66u * page,
        [](unsigned char value) { return value == 0x5a; }));
    EXPECT_TRUE(std::all_of(denseAddress, denseAddress + page,
        [](unsigned char value) { return value == 0xa5; }));
    other.SetCommitPageLimitForTests(SIZE_MAX);
    ASSERT_TRUE(other.CommitRange(66u * page, page));
    EXPECT_TRUE(std::all_of(sparseAddress + 66u * page, sparseAddress + 67u * page,
        [](unsigned char value) { return value == 0; }));
}

TEST(StableBackingPreparation, DependenciesPrecedePublicationAndPreparedUseCannotGrow) {
    harken::StableRowStorage<std::uint64_t, std::size_t> rows, dependencies;
    ASSERT_TRUE(rows.Reserve(8));
    ASSERT_TRUE(dependencies.Reserve(8));
    EXPECT_FALSE(rows.ConstructThrough(1, [](std::uint32_t) noexcept { return false; }));
    EXPECT_EQ(0u, rows.ConstructedCount());
    std::uint32_t calls = 0;
    const auto prepare = [&](std::size_t count) noexcept {
        ++calls;
        EXPECT_LE(rows.ConstructedCount(), dependencies.ConstructedCount());
        return dependencies.ConstructThrough(count);
    };
    harken::StableStoragePreparation hold;
    ASSERT_TRUE(rows.PrepareBacking(2, 0, &hold, prepare));
    ASSERT_EQ(2u, dependencies.ConstructedCount());
    ASSERT_TRUE(rows.ConstructThrough(1, prepare));
    EXPECT_EQ(3u, rows.ConstructedCount());
    EXPECT_EQ(3u, dependencies.ConstructedCount());
    EXPECT_EQ(2u, calls);
    ASSERT_TRUE(rows.ConstructThrough(1, prepare));
    EXPECT_EQ(3u, calls);
    {
        const auto use = hold.Use();
        EXPECT_TRUE(rows.ConstructThrough(3, prepare));
        EXPECT_FALSE(rows.ConstructThrough(4, prepare));
        EXPECT_EQ(3u, calls);
    }
    {
        harken::memguard::AudioThreadScope audio;
        EXPECT_FALSE(rows.ConstructThrough(4, prepare));
        EXPECT_EQ(3u, calls);
    }
    EXPECT_EQ(3u, rows.ConstructedCount());
    EXPECT_EQ(3u, dependencies.ConstructedCount());
}

TEST(StableBackingPreparation, SplitCheckpointAllowanceSurvivesClearAndRetainsBothPreparedRows) {
    harken::QueueCheckpointTable checkpoints, foreign;
    harken::QueueCheckpointTable::BackingPreparation parent, first, second, other;
    ASSERT_TRUE(checkpoints.PrepareBacking(2, &parent));
    ASSERT_TRUE(foreign.PrepareBacking(1, &other));
    ASSERT_TRUE(parent.Split(1, &first));
    ASSERT_TRUE(parent.Split(1, &second));
    ASSERT_TRUE(parent.Valid());
    EXPECT_FALSE(first.ReturnTo(&other));
    harken::QueueCheckpointKey key{};
    key.world = 1;
    key.containerStableId = harkentest::ObjectId(2);
    key.programSemanticFingerprint = 3;
    key.resetEpoch = 1;
    harken::QueueCheckpointImage image{};
    image.effective.version = 1;
    image.replayCurrent = true;
    {
        const auto use = parent.Use();
        harken::QueueCheckpointTable::BackingPreparation refused;
        EXPECT_FALSE(checkpoints.PrepareBacking(1, &refused));
        ASSERT_TRUE(checkpoints.Store(key, image));
        auto different = key;
        different.containerStableId = harkentest::ObjectId(4);
        EXPECT_TRUE(checkpoints.Store(different, image));
        ASSERT_TRUE(checkpoints.Clear(key));
        ASSERT_TRUE(checkpoints.Store(key, image));
        ASSERT_TRUE(first.ReturnTo(&parent));
        ASSERT_TRUE(second.ReturnTo(&parent));
        EXPECT_EQ(2u, checkpoints.ConstructedRowCount());
        EXPECT_EQ(2u, checkpoints.LiveCount());
    }
    EXPECT_FALSE(first.Valid());
    EXPECT_FALSE(second.Valid());
}

TEST(EnginePlayablePartitionStorage, RealStorageLoansLeaveNativeProgressAndFenceIndependent) {
    PartitionPool pool;
    const harken::EnginePlayableServiceToken owner{2, 7};
    PartitionPool::ReservationInput original;
    PartitionPool::OriginalStoragePin baseline, loan;
    const auto token = pool.Reserve(owner, &original, &baseline);
    ASSERT_TRUE(token.Valid());
    ASSERT_TRUE(baseline.Valid());
    ASSERT_TRUE(pool.BorrowOriginalStorage(baseline, &loan));
    EXPECT_FALSE(pool.OriginalStorageReclaimReady(baseline));
    EXPECT_FALSE(pool.OriginalStorageReclaimReady(loan));
    EXPECT_FALSE(pool.Cancel(token, owner));
    PartitionPool::PreparedCommitProof proof;
    ASSERT_TRUE(pool.ProvePreparedCommit(original, &proof));
    PartitionPool::ConsumePreparedCommit(std::move(proof));
    ASSERT_TRUE(pool.Publish(token, owner));
    ASSERT_TRUE(pool.BeginRetirement(token, owner, 90));
    EXPECT_FALSE(pool.CanRelease(token, owner, 90));
    EXPECT_TRUE(pool.CanRelease(token, owner, 91));
    EXPECT_FALSE(pool.Release(token, owner, 91));
    EXPECT_TRUE(pool.CanRelease(token, owner, 91));
    ASSERT_TRUE(loan.Valid());
    loan.Return();
    ASSERT_TRUE(pool.OriginalStorageReclaimReady(baseline));
    EXPECT_FALSE(pool.Release(token, owner, 91));
    baseline.Return();
    EXPECT_FALSE(baseline.Valid());
    EXPECT_FALSE(pool.Release(token, owner, 90));
    ASSERT_TRUE(pool.Release(token, owner, 91));
    const auto reused = pool.Reserve(owner);
    EXPECT_EQ(token.slot, reused.slot);
    EXPECT_GT(reused.generation, token.generation);
    EXPECT_FALSE(pool.OriginalStorageMatches(baseline, reused, owner));
    ASSERT_TRUE(pool.Cancel(reused, owner));
}

TEST(EnginePlayablePartitionStorage, ActualMoveReturnAndForeignReceiverDoNotMintOrLeak) {
    PartitionPool first, second;
    const harken::EnginePlayableServiceToken owner{0, 1};
    PartitionPool::OriginalStoragePin a, b, loan, otherLoan;
    const auto at = first.Reserve(owner, nullptr, &a);
    const auto bt = second.Reserve(owner, nullptr, &b);
    ASSERT_TRUE(a.Valid());
    ASSERT_TRUE(b.Valid());
    EXPECT_FALSE(first.BorrowOriginalStorage(b, &loan));
    ASSERT_TRUE(first.BorrowOriginalStorage(a, &loan));
    EXPECT_FALSE(second.BorrowOriginalStorage(b, &loan));
    ASSERT_TRUE(second.BorrowOriginalStorage(b, &otherLoan));
    loan = std::move(otherLoan);
    EXPECT_FALSE(otherLoan.Valid());
    EXPECT_TRUE(first.OriginalStorageReclaimReady(a));
    EXPECT_FALSE(second.OriginalStorageReclaimReady(b));
    EXPECT_FALSE(second.OriginalStorageMatches(loan, bt, {0, 2}));
    loan.Return();
    EXPECT_TRUE(second.OriginalStorageReclaimReady(b));
    a.Return();
    b.Return();
    ASSERT_TRUE(first.Cancel(at, owner));
    ASSERT_TRUE(second.Cancel(bt, owner));
    EXPECT_EQ(0u, first.OccupiedCount());
    EXPECT_EQ(0u, second.OccupiedCount());
}

TEST(EnginePlayablePartitionStorage, LastTrueFactoryMarkerEndsWithoutWrapOrRegrant) {
    PartitionPool pool;
    const harken::EnginePlayableServiceToken owner{0, 1};
    harken::detail::EnginePlayablePartitionTestAccess::SeedFreeStorageIssuer(pool, UINT64_MAX - 1u);
    PartitionPool::OriginalStoragePin original, foreign, refused;
    const auto token = pool.Reserve(owner, nullptr, &original);
    ASSERT_TRUE(token.Valid());
    ASSERT_TRUE(original.Valid());
    ASSERT_TRUE(pool.BorrowOriginalStorage(original, &foreign));
    EXPECT_TRUE(pool.OriginalStorageIssuerExhausted());
    foreign.Return();
    original.Return();
    ASSERT_TRUE(pool.Cancel(token, owner));
    EXPECT_FALSE(pool.Reserve(owner, nullptr, &refused).Valid());
    EXPECT_FALSE(refused.Valid());
    EXPECT_EQ(0u, pool.OccupiedCount());
    const auto legacy = pool.Reserve(owner);
    ASSERT_TRUE(legacy.Valid());
    ASSERT_TRUE(pool.Cancel(legacy, owner));
}

TEST(EnginePlayablePartitionProof, ActualHeldSlotBlocksMutatorsAndReceiptReplacement) {
    PartitionPool pool;
    const harken::EnginePlayableServiceToken firstOwner{0, 1}, secondOwner{1, 1};
    PartitionPool::ReservationInput first, second, duplicate;
    const auto firstToken = pool.Reserve(firstOwner, &first);
    ASSERT_TRUE(firstToken.Valid());
    ASSERT_EQ(0u, firstToken.slot);
    EXPECT_FALSE(pool.Reserve(firstOwner, &duplicate).Valid());
    EXPECT_FALSE(duplicate.Valid());
    PartitionPool::PreparedCommitProof proof, aliasProof;
    ASSERT_TRUE(pool.ProvePreparedCommit(first, &proof));
    EXPECT_FALSE(pool.Reserve(secondOwner, &first).Valid());
    EXPECT_EQ(1u, pool.OccupiedCount());
    const auto secondToken = pool.Reserve(secondOwner, &second);
    ASSERT_EQ(1u, secondToken.slot);
    const auto alias = first;
    auto movedInput = std::move(first);
    EXPECT_EQ(firstToken.slot, first.Token().slot);
    EXPECT_TRUE(proof.Associated(movedInput));
    EXPECT_FALSE(pool.ProvePreparedCommit(alias, &aliasProof));
    first = second;
    first = std::move(second);
    EXPECT_EQ(firstToken.slot, first.Token().slot);
    EXPECT_EQ(secondToken.slot, second.Token().slot);
    EXPECT_FALSE(first.Reset());
    EXPECT_TRUE(pool.Owns(firstToken, firstOwner));
    EXPECT_FALSE(pool.Commit(firstToken, firstOwner));
    EXPECT_FALSE(pool.Cancel(firstToken, firstOwner));
    EXPECT_FALSE(pool.RollbackCommit(firstToken, firstOwner));
    EXPECT_FALSE(pool.Publish(firstToken, firstOwner));
    EXPECT_FALSE(pool.BeginRetirement(firstToken, firstOwner, 10));
    EXPECT_FALSE(pool.DeferRetirement(firstToken, firstOwner, 10));
    EXPECT_FALSE(pool.CanRelease(firstToken, firstOwner, 11));
    EXPECT_FALSE(pool.Release(firstToken, firstOwner, 11));
    EXPECT_FALSE(pool.Published(firstToken, firstOwner));
    EXPECT_EQ(2u, pool.OccupiedCount());
    ASSERT_TRUE(pool.ProvePreparedCommit(second, &aliasProof));
    aliasProof = std::move(proof);
    EXPECT_FALSE(proof.Valid());
    EXPECT_TRUE(aliasProof.Associated(first));
    EXPECT_TRUE(pool.CommitProofHeld(firstToken, firstOwner));
    EXPECT_FALSE(pool.CommitProofHeld(secondToken, secondOwner));
    ASSERT_TRUE(pool.Cancel(secondToken, secondOwner));
    aliasProof.Release();
    ASSERT_TRUE(pool.ProvePreparedCommit(alias, &proof));
    PartitionPool::ConsumePreparedCommit(std::move(proof));
    EXPECT_FALSE(proof.Valid());
    EXPECT_FALSE(pool.CommitProofHeld(firstToken, firstOwner));
    ASSERT_TRUE(pool.RollbackCommit(firstToken, firstOwner));
    EXPECT_FALSE(pool.ProvePreparedCommit(first, &proof));
    ASSERT_TRUE(pool.Cancel(firstToken, firstOwner));
    EXPECT_EQ(0u, pool.OccupiedCount());
    ASSERT_TRUE(first.Reset());
}

TEST(EnginePlayablePartitionProof, GenuineForeignAndChangedOriginalOwnerRefuseAndReleasePrefix) {
    PartitionPool pool, foreign;
    const harken::EnginePlayableServiceToken firstOwner{0, 1}, secondOwner{1, 1}, replacement{2, 1};
    PartitionPool::ReservationInput first, second, foreignInput;
    const auto firstToken = pool.Reserve(firstOwner, &first);
    const auto secondToken = pool.Reserve(secondOwner, &second);
    const auto foreignToken = foreign.Reserve(firstOwner, &foreignInput);
    ASSERT_TRUE(firstToken.Valid());
    ASSERT_TRUE(secondToken.Valid());
    ASSERT_TRUE(foreignToken.Valid());
    PartitionPool::PreparedCommitProof prefix, tail;
    EXPECT_FALSE(pool.ProvePreparedCommit(foreignInput, &tail));
    ASSERT_TRUE(pool.ProvePreparedCommit(first, &prefix));
    const auto saved = harken::detail::EnginePlayablePartitionTestAccess::ChangeOwner(pool, secondToken, replacement);
    EXPECT_FALSE(pool.ProvePreparedCommit(second, &tail));
    EXPECT_TRUE(prefix.Associated(first));
    EXPECT_FALSE(tail.Valid());
    prefix.Release();
    EXPECT_FALSE(pool.CommitProofHeld(firstToken, firstOwner));
    harken::detail::EnginePlayablePartitionTestAccess::ChangeOwner(pool, secondToken, saved);
    ASSERT_TRUE(pool.ProvePreparedCommit(first, &prefix));
    ASSERT_TRUE(pool.ProvePreparedCommit(second, &tail));
    PartitionPool::ConsumePreparedCommit(std::move(prefix));
    PartitionPool::ConsumePreparedCommit(std::move(tail));
    ASSERT_TRUE(pool.RollbackCommit(firstToken, firstOwner));
    ASSERT_TRUE(pool.RollbackCommit(secondToken, secondOwner));
    ASSERT_TRUE(pool.Cancel(firstToken, firstOwner));
    ASSERT_TRUE(pool.Cancel(secondToken, secondOwner));
    ASSERT_TRUE(foreign.Cancel(foreignToken, firstOwner));
    EXPECT_EQ(0u, pool.OccupiedCount());
    EXPECT_EQ(0u, foreign.OccupiedCount());
}

TEST(EnginePlayablePartitionProof, ActualCancelReuseAndMaxQuarantineRejectOldFactoryIssuance) {
    PartitionPool pool;
    const harken::EnginePlayableServiceToken owner{0, 1};
    ASSERT_TRUE(pool.PrepareStorage(1));
    harken::detail::EnginePlayablePartitionTestAccess::SeedFreeGeneration(pool, 0, UINT64_MAX);
    PartitionPool::ReservationInput exhausted, prior, fresh;
    const auto exhaustedToken = pool.Reserve(owner, &exhausted);
    ASSERT_EQ(UINT64_MAX, exhaustedToken.generation);
    ASSERT_TRUE(pool.Cancel(exhaustedToken, owner));
    const auto priorToken = pool.Reserve(owner, &prior);
    ASSERT_EQ(1u, priorToken.slot);
    ASSERT_TRUE(pool.Cancel(priorToken, owner));
    const auto freshToken = pool.Reserve(owner, &fresh);
    ASSERT_EQ(priorToken.slot, freshToken.slot);
    ASSERT_EQ(priorToken.generation + 1u, freshToken.generation);
    PartitionPool::PreparedCommitProof proof;
    EXPECT_FALSE(pool.ProvePreparedCommit(exhausted, &proof));
    EXPECT_FALSE(pool.ProvePreparedCommit(prior, &proof));
    EXPECT_FALSE(pool.Cancel(priorToken, owner));
    ASSERT_TRUE(pool.ProvePreparedCommit(fresh, &proof));
    proof.Release();
    ASSERT_TRUE(pool.Cancel(freshToken, owner));
    EXPECT_EQ(0u, pool.OccupiedCount());
}

TEST(EnginePlayablePartitionProof, ConsumedIssuanceNeverRegrantsAndPublishedFenceRemainsStrict) {
    PartitionPool pool;
    const harken::EnginePlayableServiceToken owner{0, 1};
    PartitionPool::ReservationInput original;
    const auto token = pool.Reserve(owner, &original);
    ASSERT_TRUE(token.Valid());
    const auto alias = original;
    PartitionPool::PreparedCommitProof proof;
    ASSERT_TRUE(pool.ProvePreparedCommit(original, &proof));
    PartitionPool::ConsumePreparedCommit(std::move(proof));
    EXPECT_FALSE(pool.ProvePreparedCommit(alias, &proof));
    ASSERT_TRUE(pool.RollbackCommit(token, owner));
    EXPECT_FALSE(pool.ProvePreparedCommit(original, &proof));
    ASSERT_TRUE(pool.Commit(token, owner));
    ASSERT_TRUE(pool.Commit(token, owner));
    ASSERT_TRUE(pool.Publish(token, owner));
    EXPECT_FALSE(pool.RollbackCommit(token, owner));
    EXPECT_FALSE(pool.Cancel(token, owner));
    ASSERT_TRUE(pool.BeginRetirement(token, owner, 10));
    EXPECT_FALSE(pool.Release(token, owner, 10));
    ASSERT_TRUE(pool.DeferRetirement(token, owner, 12));
    EXPECT_FALSE(pool.Release(token, owner, 12));
    ASSERT_TRUE(pool.Release(token, owner, 13));
    EXPECT_FALSE(pool.Owns(token, owner));
    EXPECT_FALSE(pool.ProvePreparedCommit(alias, &proof));
    EXPECT_EQ(0u, pool.OccupiedCount());
}

VnConfig MakeNullConfig() {
    VnConfig config{};
    config.structSize = sizeof(VnConfig);
    config.deviceMode = VN_DEVICE_NULL;
    return config;
}

TEST(StableBackingPreparation, OriginalSourceAllowanceFillsOrdinaryHolesAndRetriesBeforePublication) {
    auto config = MakeNullConfig();
    config.maxVoices = 8;
    config.maxTriggerDepth = 2;
    harkentest::EngineSession session(config);
    ASSERT_EQ(VN_OK, session.InitResult());
    auto& engine = *session.Engine();
    auto& single = engine.originalSinglePreparationHolders;
    auto& queue = engine.originalQueueSourcePreparationHolders;
    single.SetCommitPageLimitForTests(0);
    queue.SetCommitPageLimitForTests(0);
    harken::TimelineArmToken first{};
    ASSERT_TRUE(engine.timelineArms.Prepare(0, 1, 256, 256, 1, {}, &first));
    EXPECT_EQ(0u, single.ConstructedCount());
    EXPECT_EQ(0u, queue.ConstructedCount());
    const auto ordinaryRows = engine.timelineArms.ConstructedRowCount();
    ASSERT_GT(ordinaryRows, 0u);

    // A failed dependent-column preparation cannot issue an allowance or
    // consume the already prepared Arm. Partial backing remains retryable.
    harken::StableStoragePreparation backing;
    EXPECT_FALSE(engine.timelineArms.PrepareBacking(1, &backing));
    EXPECT_FALSE(backing.Valid());
    EXPECT_EQ(ordinaryRows, engine.timelineArms.ConstructedRowCount());
    EXPECT_EQ(1u, engine.timelineArms.LiveCount());
    single.SetCommitPageLimitForTests(SIZE_MAX);
    EXPECT_FALSE(engine.timelineArms.PrepareBacking(1, &backing));
    EXPECT_FALSE(backing.Valid());
    EXPECT_TRUE(single.IsConstructed(first.slot));
    EXPECT_FALSE(queue.IsConstructed(first.slot));
    auto* const retainedSingle = &single[first.slot];
    EXPECT_EQ(ordinaryRows, engine.timelineArms.ConstructedRowCount());
    EXPECT_EQ(1u, engine.timelineArms.LiveCount());

    queue.SetCommitPageLimitForTests(SIZE_MAX);
    ASSERT_TRUE(engine.timelineArms.PrepareBacking(1, &backing));
    ASSERT_TRUE(backing.Valid());
    EXPECT_EQ(retainedSingle, &single[first.slot]);
    const auto preparedRows = engine.timelineArms.ConstructedRowCount();
    for (std::uint32_t slot = 0; slot < preparedRows; ++slot) {
        EXPECT_TRUE(single.IsConstructed(slot));
        EXPECT_TRUE(queue.IsConstructed(slot));
    }
    const auto singleBytes = single.CommittedBytes();
    const auto queueBytes = queue.CommittedBytes();
    single.SetCommitPageLimitForTests(0);
    queue.SetCommitPageLimitForTests(0);
    engine.timelineArms.SetRowCommitPageLimitForTests(0);
    engine.timelineArms.SetScopeCommitPageLimitForTests(0);
    engine.originalSourceSubmissions.SetCommitPageLimitForTests(0);
    {
        const auto use = backing.Use();
        harken::TimelineArmToken second{};
        ASSERT_TRUE(engine.timelineArms.Prepare(1, 1, 256, 256, 1, {}, &second));
        EXPECT_TRUE(single.IsConstructed(second.slot));
        EXPECT_TRUE(queue.IsConstructed(second.slot));
        EXPECT_EQ(preparedRows, engine.timelineArms.ConstructedRowCount());
        EXPECT_EQ(singleBytes, single.CommittedBytes());
        EXPECT_EQ(queueBytes, queue.CommittedBytes());
        EXPECT_TRUE(engine.timelineArms.CancelPrepared(second));
    }
    EXPECT_TRUE(engine.timelineArms.CancelPrepared(first));
    EXPECT_EQ(0u, engine.timelineArms.LiveCount());
}

TEST(StableBackingPreparation, ServiceFeaturePromiseSurvivesResetAndFailedProtectedGrowth) {
    auto config = MakeNullConfig();
    config.maxVoices = 8;
    harkentest::EngineSession session(config);
    ASSERT_EQ(VN_OK, session.InitResult());
    auto& engine = *session.Engine();
    ASSERT_NE(nullptr, engine.PrepareFreePlayableService(false));
    EXPECT_EQ(0u, engine.initialQueueTimingProgramsScratch.ConstructedCount());
    EXPECT_EQ(0u, engine.initialQueueTimingEventsScratch.ConstructedCount());
    EXPECT_EQ(0u, engine.initialQueueTimingGroupsScratch.ConstructedCount());
    EXPECT_EQ(nullptr, engine.variableControlRetargetScratch);
    auto& timeline = engine.timelineStartScratch;
    EXPECT_EQ(0u, timeline.starts.size());
    EXPECT_EQ(0u, timeline.transactions.size());
    EXPECT_EQ(0u, timeline.extraCommands.size());
    EXPECT_EQ(0u, timeline.queueEvents.size());
    harken::StableStoragePreparation backing;
    engine.originalSingleCurrentHolders.SetCommitPageLimitForTests(0);
    ASSERT_TRUE(engine.playableInstances.PrepareStorageForAcquire(2));
    EXPECT_FALSE(engine.PreparePlayableServiceBacking(2, &backing));
    EXPECT_FALSE(backing.Valid());
    EXPECT_EQ(0u, engine.originalSingleCurrentHolders.CommittedBytes());
    EXPECT_EQ(0u, engine.initialFrontierArmPins.capacity());
    EXPECT_EQ(0u, engine.initialRootArmPublicationInputs.capacity());
    EXPECT_FALSE(engine.runtimeRecreateRequired);
    engine.originalSingleCurrentHolders.SetCommitPageLimitForTests(SIZE_MAX);
    timeline.queueEvents.SetCommitPageLimitForTests(0);
    EXPECT_FALSE(engine.PreparePlayableServiceBacking(2, &backing));
    EXPECT_FALSE(backing.Valid());
    EXPECT_EQ(0u, timeline.queueEvents.size());
    EXPECT_FALSE(engine.runtimeRecreateRequired);
    timeline.queueEvents.SetCommitPageLimitForTests(SIZE_MAX);
    harken::detail::ArmLogicAllocFaultForTests(1,
        harken::detail::LogicAllocSite::VariableControlRetargetStorage);
    const auto refused = engine.PreparePlayableServiceBacking(2, &backing);
    const auto remaining = harken::detail::g_logicAllocFault.remaining;
    harken::detail::DisarmLogicAllocFaultForTests();
    EXPECT_FALSE(refused);
    EXPECT_EQ(0u, remaining);
    EXPECT_FALSE(backing.Valid());
    EXPECT_EQ(nullptr, engine.variableControlRetargetScratch);
    ASSERT_TRUE(engine.PreparePlayableServiceBacking(2, &backing));
    EXPECT_EQ(harken::kMaxKnownScheduleLeaves, timeline.starts.size());
    EXPECT_EQ(2u * harken::kMaxKnownScheduleLeaves + 2u, timeline.transactions.size());
    EXPECT_EQ(harken::kMaxKnownScheduleLeaves, timeline.extraCommands.size());
    EXPECT_EQ(harken::EngineQueueProgramBank::kEventCapacity, timeline.queueEvents.size());
    auto* starts = timeline.starts.data();
    auto* transactions = timeline.transactions.data();
    auto* extraCommands = timeline.extraCommands.data();
    auto* queueEvents = timeline.queueEvents.data();
    ASSERT_TRUE(engine.playableInstances.PrepareStorageForAcquire(1));
    ASSERT_TRUE(engine.PrepareOriginalSingleCurrentStorage());
    EXPECT_EQ(engine.playableInstances.ConstructedEntryCount(), engine.originalSingleCurrentHolders.size());
    EXPECT_EQ(engine.timelineArms.Capacity(), engine.initialFrontierArmPins.size());
    EXPECT_EQ(engine.timelineArms.Capacity(), engine.initialRootArmPublicationInputs.size());
    auto* currentHolders = engine.originalSingleCurrentHolders.TryAt(0);
    auto* frontierPins = engine.initialFrontierArmPins.data();
    auto* publicationInputs = engine.initialRootArmPublicationInputs.data();
    auto* retargetTree = engine.variableControlRetargetScratch.get();
    ASSERT_NE(nullptr, retargetTree);
    auto* policies = retargetTree->storage.frontierPolicies.data();
    auto* containers = retargetTree->containerRows.data();
    EXPECT_EQ(engine.config.maxPlayableInstances, retargetTree->storage.frontierPolicies.size());
    EXPECT_EQ(engine.config.maxPlayableInstances, retargetTree->nestedInstances.size());
    EXPECT_EQ(engine.config.maxPlayableInstances, retargetTree->containerRows.size());
    EXPECT_EQ(harken::kSelectionPathNodeCapacity, retargetTree->selectionPlays.size());
    EXPECT_GT(engine.initialQueueTimingProgramsScratch.ConstructedCount(), 0u);
    EXPECT_GT(engine.initialQueueTimingEventsScratch.ConstructedCount(), 0u);
    EXPECT_GT(engine.initialQueueTimingGroupsScratch.ConstructedCount(), 0u);
    ASSERT_GE(engine.playableServices.size(), 2u);
    auto& first = engine.playableServices[0];
    auto* path = first.selectionPath.data();
    ASSERT_NE(nullptr, path);
    first.selectionPath[0].childOrdinal = 7;
    auto* arms = first.QueueFiling().queueTransitionGroupArms.data();
    ASSERT_NE(nullptr, arms);
    auto* decision = &first.QueueFiling().queueDecision;
    *decision = {1u, 2u};
    first.QueueFiling().queueTransitionGroupArms[0] = {1u, 2u, 3u, 4u};
    first.QueueFiling().queueTransitionGroupArmCount = 1;
    first.QueueFiling().queueSuccessorProgramPlane = 2;
    const harken::EngineOwnedQueueFutureFiling initial(first.QueueFiling());
    harken::EngineOwnedQueueFutureFiling old(initial);
    EXPECT_NE(arms, initial.queueTransitionGroupArms.data());
    EXPECT_NE(arms, old.queueTransitionGroupArms.data());
    EXPECT_NE(initial.queueTransitionGroupArms.data(), old.queueTransitionGroupArms.data());
    first.QueueFiling().queueTransitionGroupArms[0].generation = 9;
    auto* sourceCurve = &first.TransitionSourceFadeCurve();
    auto* targetCurve = &first.TransitionTargetFadeCurve();
    sourceCurve->values[harken::kCurveLutEntries] = 0.25f;
    targetCurve->values[0] = 0.75f;
    sourceCurve->xMax = 2.0f;
    targetCurve->xMin = -1.0f;
    auto* parentState = &first.QueueParentInitialState();
    auto* resetState = &first.QueueParentResetInitialState();
    auto* nextState = &first.QueueNextState();
    parentState->version = 13;
    resetState->cursor = 7;
    nextState->currentChildOrdinal = 4;
    parentState->randomInitialRecent.back() = 3;
    resetState->randomInitialRecent.back() = 5;
    nextState->randomInitialRecent.back() = 7;
    auto* frozenWorld = &first.ContainerLoopWorld();
    auto* retargetRuntime = &first.VariableControlDiscreteRetargetRuntimeProgram();
    auto* retargetSchedule = &first.VariableControlDiscreteRetargetSchedule();
    frozenWorld->generation = 9;
    retargetRuntime->generation = 17;
    retargetRuntime->payloadCount = 2;
    retargetSchedule->runtimeProgram = {17, retargetRuntime};
    retargetSchedule->entryAnchorFrame = 1024;
    auto* initialGroup = &first.InitialLaneDiscreteGroup();
    auto* cancellation = &first.VariableControlContinuousGroupCancellation();
    auto* incoming = &first.VariableControlRetargetIncoming();
    auto* deferredSource = &first.QueueDeferredSource();
    initialGroup->pageGeneration = 23;
    cancellation->memberCount = 3;
    incoming->leaves.push_back({9, 4});
    deferredSource->arm.generation = 31;
    auto* retargetStorage = &first.DiscreteRetargetStorage();
    retargetStorage->groupArms.resize(1);
    retargetStorage->payloads.resize(1);
    retargetStorage->enteringPayloads.resize(1);
    retargetStorage->runtimePrograms.resize(1);
    retargetStorage->enteringRuntimePrograms.resize(1);
    retargetStorage->events.resize(1);
    retargetStorage->enteringEvents.resize(1);
    retargetStorage->schedules.resize(1);
    retargetStorage->enteringSchedules.resize(1);
    auto* queueViews = &first.QueueRuntimeViews();
    auto* sourceRuntime = &queueViews->queueSourceRuntimeProgram;
    auto* successorRuntime = &queueViews->queueSuccessorRuntimeProgram;
    harken::TimelineEventPayload sourcePayload{};
    harken::EventTemplate sourceEvent{};
    harken::ProgramView sourceSchedule{};
    queueViews->queueSourcePayloads = {&sourcePayload, 1};
    queueViews->queueSourceEvents = {&sourceEvent, 1};
    queueViews->queueSourceRuntimePrograms = {sourceRuntime, 1};
    queueViews->queueSourceSchedules = {&sourceSchedule, 1};
    sourceRuntime->generation = 41;
    sourceRuntime->payloads = &sourcePayload;
    sourceRuntime->payloadCount = 1;
    *successorRuntime = *sourceRuntime;
    auto* variablePayload = &first.VariablePayload();
    auto* queuePayload = &first.QueuePayload();
    auto* logicalOrdinals = variablePayload->variableControlRetargetLogicalOrdinals.data();
    auto* currentArms = queuePayload->queueInitialCurrentDelayedArms.data();
    ASSERT_NE(nullptr, logicalOrdinals);
    ASSERT_NE(nullptr, currentArms);
    variablePayload->variableControlRetargetDecision = {3, 5};
    variablePayload->variableControlRetargetLogicalOrdinals[variablePayload->variableControlRetargetLogicalOrdinals.size() - 1] = 19;
    variablePayload->variableControlRetargetMembers.resize(1);
    queuePayload->queueCurrentOccurrence = {7, 11};
    queuePayload->queueInitialCurrentDelayedArms[queuePayload->queueInitialCurrentDelayedArms.size() - 1] = {1, 2, 3, 4};
    first.Reset();
    EXPECT_EQ(variablePayload, &first.VariablePayload());
    EXPECT_EQ(queuePayload, &first.QueuePayload());
    EXPECT_EQ(logicalOrdinals, variablePayload->variableControlRetargetLogicalOrdinals.data());
    EXPECT_EQ(currentArms, queuePayload->queueInitialCurrentDelayedArms.data());
    EXPECT_FALSE(variablePayload->variableControlRetargetDecision.Valid());
    EXPECT_EQ(0u, variablePayload->variableControlRetargetLogicalOrdinals[variablePayload->variableControlRetargetLogicalOrdinals.size() - 1]);
    EXPECT_EQ(0u, variablePayload->variableControlRetargetMembers.capacity());
    EXPECT_EQ(0u, queuePayload->queueCurrentOccurrence.generation);
    EXPECT_FALSE(queuePayload->queueInitialCurrentDelayedArms[queuePayload->queueInitialCurrentDelayedArms.size() - 1].Valid());
    EXPECT_EQ(queueViews, &first.QueueRuntimeViews());
    EXPECT_EQ(sourceRuntime, &queueViews->queueSourceRuntimeProgram);
    EXPECT_EQ(successorRuntime, &queueViews->queueSuccessorRuntimeProgram);
    EXPECT_TRUE(queueViews->queueSourcePayloads.empty());
    EXPECT_TRUE(queueViews->queueSourceEvents.empty());
    EXPECT_TRUE(queueViews->queueSourceRuntimePrograms.empty());
    EXPECT_TRUE(queueViews->queueSourceSchedules.empty());
    for (const auto* runtime : {sourceRuntime, successorRuntime}) {
        EXPECT_EQ(0u, runtime->generation);
        EXPECT_EQ(nullptr, runtime->payloads);
        EXPECT_EQ(0u, runtime->payloadCount);
    }
    EXPECT_EQ(path, first.selectionPath.data());
    EXPECT_EQ(0u, first.selectionPath[0].childOrdinal);
    EXPECT_EQ(sourceCurve, &first.TransitionSourceFadeCurve());
    EXPECT_EQ(targetCurve, &first.TransitionTargetFadeCurve());
    EXPECT_EQ(0.0f, sourceCurve->values[harken::kCurveLutEntries]);
    EXPECT_EQ(0.0f, targetCurve->values[0]);
    EXPECT_EQ(0.0f, sourceCurve->xMax);
    EXPECT_EQ(0.0f, targetCurve->xMin);
    EXPECT_EQ(parentState, &first.QueueParentInitialState());
    EXPECT_EQ(resetState, &first.QueueParentResetInitialState());
    EXPECT_EQ(nextState, &first.QueueNextState());
    EXPECT_EQ(0u, parentState->version);
    EXPECT_EQ(0u, resetState->cursor);
    EXPECT_EQ(0u, nextState->currentChildOrdinal);
    EXPECT_EQ(0u, parentState->randomInitialRecent.back());
    EXPECT_EQ(0u, resetState->randomInitialRecent.back());
    EXPECT_EQ(0u, nextState->randomInitialRecent.back());
    EXPECT_EQ(frozenWorld, &first.ContainerLoopWorld());
    EXPECT_EQ(retargetRuntime, &first.VariableControlDiscreteRetargetRuntimeProgram());
    EXPECT_EQ(retargetSchedule, &first.VariableControlDiscreteRetargetSchedule());
    EXPECT_EQ(0u, frozenWorld->generation);
    EXPECT_EQ(0u, retargetRuntime->generation);
    EXPECT_EQ(0u, retargetRuntime->payloadCount);
    EXPECT_EQ(nullptr, retargetSchedule->runtimeProgram.program);
    EXPECT_EQ(0u, retargetSchedule->entryAnchorFrame);
    EXPECT_EQ(initialGroup, &first.InitialLaneDiscreteGroup());
    EXPECT_EQ(cancellation, &first.VariableControlContinuousGroupCancellation());
    EXPECT_EQ(incoming, &first.VariableControlRetargetIncoming());
    EXPECT_EQ(deferredSource, &first.QueueDeferredSource());
    EXPECT_EQ(0u, initialGroup->pageGeneration);
    EXPECT_EQ(0u, cancellation->memberCount);
    EXPECT_TRUE(incoming->leaves.empty());
    EXPECT_EQ(0u, incoming->StorageBytes());
    EXPECT_EQ(0u, deferredSource->arm.generation);
    EXPECT_EQ(retargetStorage, &first.DiscreteRetargetStorage());
    EXPECT_EQ(0u, std::max({
        retargetStorage->groupArms.capacity(),
        retargetStorage->payloads.capacity(),
        retargetStorage->enteringPayloads.capacity(),
        retargetStorage->runtimePrograms.capacity(),
        retargetStorage->enteringRuntimePrograms.capacity(),
        retargetStorage->events.capacity(),
        retargetStorage->enteringEvents.capacity(),
        retargetStorage->schedules.capacity(),
        retargetStorage->enteringSchedules.capacity()}));
    EXPECT_EQ(arms, first.QueueFiling().queueTransitionGroupArms.data());
    EXPECT_FALSE(first.QueueFiling().queueTransitionGroupArms[0].Valid());
    EXPECT_EQ(0u, first.QueueFiling().queueTransitionGroupArmCount);
    EXPECT_EQ(decision, &first.QueueFiling().queueDecision);
    EXPECT_FALSE(decision->Valid());
    EXPECT_EQ(1u, first.QueueFiling().queueSuccessorProgramPlane);
    EXPECT_EQ(2u, initial.queueTransitionGroupArms[0].generation);
    EXPECT_EQ(2u, old.queueTransitionGroupArms[0].generation);
    first.QueueFiling() = initial;
    EXPECT_EQ(arms, first.QueueFiling().queueTransitionGroupArms.data());
    EXPECT_EQ(2u, first.QueueFiling().queueTransitionGroupArms[0].generation);
    EXPECT_EQ(1u, first.QueueFiling().queueTransitionGroupArmCount);
    EXPECT_EQ(2u, first.QueueFiling().queueSuccessorProgramPlane);
    auto* oldArms = old.queueTransitionGroupArms.data();
    old = harken::EngineOwnedQueueFutureFiling{};
    EXPECT_EQ(oldArms, old.queueTransitionGroupArms.data());
    EXPECT_FALSE(old.queueTransitionGroupArms[0].Valid());
    old = initial;
    EXPECT_EQ(oldArms, old.queueTransitionGroupArms.data());
    EXPECT_EQ(2u, old.queueTransitionGroupArms[0].generation);
    first.Reset();

    // Occupy the current prefix so growth must preserve the promised spare rows.
    for (auto& row : engine.playableServices) row.actionPrepared = true;
    const auto prefix = engine.playableServices.size();
    struct FaultGuard {
        ~FaultGuard() { harken::detail::DisarmLogicAllocFaultForTests(); }
    } fault;
    harken::detail::ArmLogicAllocFaultForTests(2,
        harken::detail::LogicAllocSite::PlayableServiceFeatures);
    EXPECT_EQ(nullptr, engine.PrepareFreePlayableService(false));
    ASSERT_GT(engine.playableServices.size(), prefix);
    EXPECT_TRUE(backing.Valid());
    EXPECT_EQ(variablePayload, &first.VariablePayload());
    EXPECT_EQ(queuePayload, &first.QueuePayload());
    harken::detail::DisarmLogicAllocFaultForTests();
    auto* recovered = engine.PrepareFreePlayableService(false);
    ASSERT_NE(nullptr, recovered);
    for (const auto& row : engine.playableServices) EXPECT_TRUE(row.HasFeatureArrays());
    {
        const auto use = backing.Use();
        engine.originalSingleCurrentHolders.SetCommitPageLimitForTests(0);
        EXPECT_TRUE(engine.PrepareOriginalSingleCurrentStorage());
        EXPECT_TRUE(engine.PreparePlayablePublicationStorage());
        EXPECT_EQ(currentHolders, engine.originalSingleCurrentHolders.TryAt(0));
        EXPECT_EQ(frontierPins, engine.initialFrontierArmPins.data());
        EXPECT_EQ(publicationInputs, engine.initialRootArmPublicationInputs.data());
        timeline.starts.SetCommitPageLimitForTests(0);
        timeline.transactions.SetCommitPageLimitForTests(0);
        timeline.extraCommands.SetCommitPageLimitForTests(0);
        timeline.queueEvents.SetCommitPageLimitForTests(0);
        EXPECT_TRUE(engine.PrepareTimelineStartStorage());
        EXPECT_EQ(starts, timeline.starts.data());
        EXPECT_EQ(transactions, timeline.transactions.data());
        EXPECT_EQ(extraCommands, timeline.extraCommands.data());
        EXPECT_EQ(queueEvents, timeline.queueEvents.data());
        harken::detail::ArmLogicAllocFaultForTests(1,
            harken::detail::LogicAllocSite::VariableControlRetargetStorage);
        EXPECT_TRUE(engine.PreparePlayableFeatureBacking());
        EXPECT_EQ(1u, harken::detail::g_logicAllocFault.remaining);
        EXPECT_EQ(retargetTree, engine.variableControlRetargetScratch.get());
        EXPECT_EQ(policies, retargetTree->storage.frontierPolicies.data());
        EXPECT_EQ(containers, retargetTree->containerRows.data());
        harken::detail::ArmLogicAllocFaultForTests(1,
            harken::detail::LogicAllocSite::PlayableServiceFeatures);
        EXPECT_TRUE(engine.PreparePlayableFeatureBacking());
        EXPECT_EQ(recovered, engine.PrepareFreePlayableService(false));
        EXPECT_EQ(variablePayload, &first.VariablePayload());
        EXPECT_EQ(queuePayload, &first.QueuePayload());
        EXPECT_EQ(1u, harken::detail::g_logicAllocFault.remaining);
    }
    for (auto& row : engine.playableServices) row.actionPrepared = false;
}

TEST(CapacityContract, AutomaticVoiceCapacityAndExplicitLimits) {
    VnConfig config = MakeNullConfig();
    harken::EngineConfig resolved;
    ASSERT_EQ(VN_OK, harken::ResolveConfig(&config, &resolved));
    EXPECT_EQ(harken::VoiceCapacityModel::kMaxRenderVoices, resolved.voiceCapacity.Render());
    EXPECT_EQ(0u, resolved.maxActions);

    config.maxVoices = 128;
    config.maxPacks = 8;
    config.maxActions = 32;
    config.maxActionFirings = 64;
    ASSERT_EQ(VN_OK, harken::ResolveConfig(&config, &resolved));
    EXPECT_EQ(128u, resolved.voiceCapacity.Render());
    EXPECT_EQ(32u, resolved.maxActions);
    config.maxActions = UINT32_MAX;
    EXPECT_EQ(VN_OK, harken::ResolveConfig(&config, &resolved));
}

template <typename T>
std::uint64_t StorageBytes(const std::vector<T>& storage) {
    return static_cast<std::uint64_t>(storage.capacity()) * sizeof(T);
}

// The MixQuantum frame count is the existing blockFrames field, not a second
// frame count alongside it, so this is where its bound is pinned. Both sides
// of the boundary are asserted from one config that differs in nothing else:
// accepting at the ceiling is what makes the refusal above it attributable to
// this field, rather than to a derived budget that happened to overflow at a
// large block size.
TEST(CapacityContract, LegacyEmitterCountIsIgnoredAndInitialLocalShapeIsValidated) {
    harken::EngineConfig resolved;
    VnConfig config = MakeNullConfig();
    ASSERT_EQ(VN_OK, harken::ResolveConfig(&config, &resolved));
    EXPECT_EQ(128u, resolved.maxEmitters);
    EXPECT_EQ(8u, resolved.emitterVariableSlots);

    config.maxEmitters = 129;
    config.emitterVariableSlots = 17;
    ASSERT_EQ(VN_OK, harken::ResolveConfig(&config, &resolved));
    EXPECT_EQ(128u, resolved.maxEmitters);
    EXPECT_EQ(17u, resolved.emitterVariableSlots);

    config.maxEmitters = UINT32_MAX;
    config.emitterVariableSlots = 4096;
    EXPECT_EQ(VN_OK, harken::ResolveConfig(&config, &resolved));
    config.emitterVariableSlots = 4097;
    EXPECT_EQ(VN_INVALID_CONFIG, harken::ResolveConfig(&config, &resolved));
}

TEST(CapacityContract, BlockFramesAcceptsItsCeilingAndRefusesOnePastIt) {
    VnConfig config = MakeNullConfig();
    harken::EngineConfig resolved;

    config.blockFrames = 1u << 16;
    ASSERT_EQ(VN_OK, harken::ResolveConfig(&config, &resolved))
        << "the documented ceiling itself must resolve";
    EXPECT_EQ(1u << 16, resolved.blockFrames);

    config.blockFrames = (1u << 16) + 1u;
    EXPECT_EQ(VN_INVALID_CONFIG, harken::ResolveConfig(&config, &resolved))
        << "one frame past the ceiling must be refused, not attempted";
}

// A zero field means "use the documented default" across this whole struct, so
// the frame count has no lower bound of its own to pin -- but the default it
// resolves to is part of the contract, and a caller reading the header's
// "0 = 256" has nothing else asserting it.
TEST(CapacityContract, BlockFramesZeroResolvesToTheDocumentedDefault) {
    VnConfig config = MakeNullConfig();
    harken::EngineConfig resolved;

    config.blockFrames = 0;
    ASSERT_EQ(VN_OK, harken::ResolveConfig(&config, &resolved));
    EXPECT_EQ(256u, resolved.blockFrames);
}

TEST(CapacityContract,
     ScheduleHorizonResolvesToWholeBlockQuantumsAndResetsPool) {
    struct Case {
        std::uint32_t blockFrames;
        std::uint64_t expectedHorizon;
    };
    constexpr std::array<Case, 3> cases = {{
        {960, 17'280},
        {127, 16'510},
        {64, 16'384},
    }};

    for (const Case& c : cases) {
        VnConfig config = MakeNullConfig();
        config.blockFrames = c.blockFrames;
        harken::EngineConfig resolved;
        ASSERT_EQ(VN_OK, harken::ResolveConfig(&config, &resolved))
            << "blockFrames=" << c.blockFrames;
        EXPECT_EQ(resolved.scheduleHorizonFrames, c.expectedHorizon)
            << "blockFrames=" << c.blockFrames;
        EXPECT_EQ(resolved.scheduleHorizonFrames % resolved.blockFrames, 0u)
            << "blockFrames=" << c.blockFrames;

        harken::ScheduledTransactionPool::Config poolConfig;
        poolConfig.quantumFrames = resolved.blockFrames;
        poolConfig.scheduleHorizonFrames = resolved.scheduleHorizonFrames;
        poolConfig.publishLeadQuanta = resolved.publishLeadQuanta;
        poolConfig.maxScheduledTransactions =
            resolved.maxScheduledTransactions;
        poolConfig.maxTransactionSpanFrames =
            resolved.maxTransactionSpanFrames;
        poolConfig.maxIngressTransactionsPerQuantum =
            resolved.maxIngressTransactionsPerQuantum;
        poolConfig.maxFrameBatchesPerQuantum =
            resolved.maxFrameBatchesPerQuantum;
        poolConfig.maxEventsPerQuantum = resolved.maxEventsPerQuantum;
        poolConfig.maxTransactionEvents = resolved.maxTransactionEvents;
        harken::ScheduledTransactionPool pool;
        EXPECT_TRUE(pool.Reset(poolConfig, 0, 1u))
            << "blockFrames=" << c.blockFrames;
    }
}

// The per-block control-command ceiling. Its bound is shared with the queue
// depths because it is counted in the same unit: no block can apply more
// commands than the queue can hold, so the largest admissible queue is also the
// largest allowance that can ever bind.
TEST(CapacityContract, ControlCommandCeilingAcceptsItsBoundAndRefusesOnePastIt) {
    VnConfig config = MakeNullConfig();
    harken::EngineConfig resolved;

    config.maxControlCommandsPerQuantum = 1u << 20;
    ASSERT_EQ(VN_OK, harken::ResolveConfig(&config, &resolved));
    EXPECT_EQ(1u << 20, resolved.maxControlCommandsPerQuantum);

    config.maxControlCommandsPerQuantum = (1u << 20) + 1u;
    EXPECT_EQ(VN_INVALID_CONFIG, harken::ResolveConfig(&config, &resolved));
}

// Without this, the field could be validated and then never read, and every
// other assertion here would still hold: a caller would set a ceiling, get
// VN_OK, and silently run on the default. A value that survives to the resolved
// config is the only proof the plumbing exists.
TEST(CapacityContract, ControlCommandCeilingIsTakenFromTheCallerAndZeroDefaults) {
    VnConfig config = MakeNullConfig();
    harken::EngineConfig resolved;

    config.maxControlCommandsPerQuantum = 64;
    ASSERT_EQ(VN_OK, harken::ResolveConfig(&config, &resolved));
    EXPECT_EQ(64u, resolved.maxControlCommandsPerQuantum)
        << "the caller's ceiling did not reach the resolved config";

    // Zero selects the engine default across this whole struct, so it is not a
    // refusal here either -- a ceiling below what a caller pushes costs latency,
    // not correctness, because over-ceiling commands defer rather than drop.
    config.maxControlCommandsPerQuantum = 0;
    ASSERT_EQ(VN_OK, harken::ResolveConfig(&config, &resolved));
    EXPECT_EQ(256u, resolved.maxControlCommandsPerQuantum);
}

// The field occupies a slot that older callers do not declare, so a shorter
// struct must read the default no matter what bytes happen to sit there. The
// value planted here is past the ceiling: if the vintage gate ever stopped
// guarding this field, the config would be refused instead of quietly
// defaulting, which is the failure this pins.
TEST(CapacityContract, ControlCommandCeilingIsIgnoredForAnOlderVintage) {
    VnConfig config = MakeNullConfig();
    config.maxControlCommandsPerQuantum = (1u << 20) + 1u;
    config.structSize =
        static_cast<std::uint32_t>(offsetof(VnConfig, maxBusTopologyOwners));

    harken::EngineConfig resolved;
    ASSERT_EQ(VN_OK, harken::ResolveConfig(&config, &resolved))
        << "an older vintage was judged on a field it never declared";
    EXPECT_EQ(256u, resolved.maxControlCommandsPerQuantum);
}

TEST(CapacityContract, LegacyActionFiringFieldDoesNotLimitStartup) {
    VnConfig config = MakeNullConfig();
    config.maxActionFirings = UINT32_MAX;
    for (const auto size : {static_cast<std::uint32_t>(sizeof(config)),
            static_cast<std::uint32_t>(offsetof(VnConfig, maxCatalogEntries)),
            static_cast<std::uint32_t>(offsetof(VnConfig, maxActionFirings))}) {
        config.structSize = size;
        harkentest::EngineSession session(config);
        EXPECT_EQ(VN_OK, session.InitResult()) << size;
    }
}

TEST(CapacityContract, SchedulingWindowIsVintageAwareAndKeepsLeadAndSpanInsideTheHorizon) {
    VnConfig config = MakeNullConfig();
    config.blockFrames = 256;
    harken::EngineConfig resolved;

    ASSERT_EQ(VN_OK, harken::ResolveConfig(&config, &resolved));
    EXPECT_EQ(4u, resolved.publishLeadQuanta);
    EXPECT_EQ(16384u, resolved.scheduleHorizonFrames);
    EXPECT_EQ(8192u, resolved.maxTransactionSpanFrames);

    config.scheduleLeadBlocks = 12;
    config.scheduleHorizonFrames = 131000;
    config.maxTransactionSpanFrames = 65536;
    ASSERT_EQ(VN_OK, harken::ResolveConfig(&config, &resolved));
    EXPECT_EQ(12u, resolved.publishLeadQuanta);
    EXPECT_EQ(131072u, resolved.scheduleHorizonFrames);
    EXPECT_EQ(65536u, resolved.maxTransactionSpanFrames);

    config.structSize =
        static_cast<std::uint32_t>(offsetof(VnConfig, scheduleLeadBlocks));
    ASSERT_EQ(VN_OK, harken::ResolveConfig(&config, &resolved));
    EXPECT_EQ(4u, resolved.publishLeadQuanta);
    EXPECT_EQ(16384u, resolved.scheduleHorizonFrames);
    EXPECT_EQ(8192u, resolved.maxTransactionSpanFrames);

    config.structSize = sizeof(VnConfig);
    config.scheduleHorizonFrames = 0;
    config.maxTransactionSpanFrames = 0;
    config.scheduleLeadBlocks = 63;
    EXPECT_EQ(VN_OK, harken::ResolveConfig(&config, &resolved));
    config.scheduleLeadBlocks = 64;
    EXPECT_EQ(VN_INVALID_CONFIG, harken::ResolveConfig(&config, &resolved));

    config.scheduleLeadBlocks = 0;
    config.maxTransactionSpanFrames = 16384;
    EXPECT_EQ(VN_OK, harken::ResolveConfig(&config, &resolved));
    config.maxTransactionSpanFrames = 16385;
    EXPECT_EQ(VN_INVALID_CONFIG, harken::ResolveConfig(&config, &resolved));
}

TEST(CapacityContract, ActionCooldownIgnoresLegacyQuotaAndGrowsBeyond4096) {
    VnConfig config = MakeNullConfig();
    config.maxActionCooldownRows = 4097;
    harkentest::EngineSession session(config);
    ASSERT_EQ(VN_OK, session.InitResult());
    auto& cooldowns = session.Engine()->actionCooldowns;
    EXPECT_EQ(0u, cooldowns.Capacity());
    harken::ActionCooldownKey key{};
    key.owner = {harken::ActionDefinitionOwnerKind::World, 0, 7};
    key.actionStableId = harkentest::ObjectId(1);
    key.programSemanticFingerprint = 42;
    for (std::uint32_t i = 0; i < 4098; ++i) {
        key.authoredEventIndex = i;
        auto result = cooldowns.Prepare(key, 0, 10);
        ASSERT_TRUE(cooldowns.Commit(&result.token)) << i;
    }
    EXPECT_EQ(4098u, cooldowns.LiveCount());
    EXPECT_EQ(harken::ActionCooldownPrepareStatus::Suppressed, cooldowns.Prepare(key, 9, 20).status);
    EXPECT_EQ(4098u, cooldowns.SweepExpired(10));
    EXPECT_EQ(0u, cooldowns.LiveCount());
}

TEST(CapacityContract, CompositeActionInternalDefaultsCoverBothLeafPlanes) {
    VnConfig config = MakeNullConfig();
    harken::EngineConfig resolved;

    ASSERT_EQ(VN_OK, harken::ResolveConfig(&config, &resolved));
    EXPECT_EQ(64u, resolved.maxKnownScheduleLeaves);
    EXPECT_EQ(128u, resolved.maxIngressTransactionsPerQuantum);
    EXPECT_EQ(128u, resolved.maxFrameBatchesPerQuantum);
    EXPECT_EQ(128u, resolved.maxArmsPerGroup);

    const std::uint64_t knownLeaves = resolved.maxKnownScheduleLeaves;
    EXPECT_GE(resolved.maxArmsPerGroup, 2u * knownLeaves);
    EXPECT_GE(resolved.maxIngressTransactionsPerQuantum,
              2u * knownLeaves);
    EXPECT_GE(resolved.maxFrameBatchesPerQuantum, knownLeaves + 2u);
}

TEST(CapacityContract, PlayableStorageUsesSevenCheckedFamilies) {
    VnConfig config = MakeNullConfig();
    harken::EngineConfig resolved;
    ASSERT_EQ(VN_OK, harken::ResolveConfig(&config, &resolved));

    const harken::PlayableStorageLayout layout(resolved);
    EXPECT_EQ(160u, layout.memberStride);
    EXPECT_EQ(128u, layout.pairedStride);
    EXPECT_EQ(128u, layout.currentEventStride);
    EXPECT_EQ(96u, layout.initialProgramStride);
    EXPECT_EQ(64u, layout.endpointStride);
    EXPECT_EQ(32u, layout.continuousStride);

    constexpr std::uint32_t instanceSlot = 512;
    EXPECT_EQ(81'920u, layout.MemberBase(instanceSlot));
    EXPECT_EQ(65'536u, layout.PairedBase(instanceSlot));
    EXPECT_EQ(65'536u, layout.CurrentEventBase(instanceSlot));
    EXPECT_EQ(49'152u, layout.InitialProgramBase(instanceSlot));
    EXPECT_EQ(32'768u, layout.EndpointBase(instanceSlot));
    EXPECT_EQ(16'384u, layout.ContinuousBase(instanceSlot));

    EXPECT_EQ(64u, layout.PackedDiscreteTransitionOffset(96u));
    EXPECT_EQ(127u, layout.PackedDiscreteTransitionOffset(159u));

    harken::EngineConfig overflow = resolved;
    overflow.maxKnownScheduleLeaves =
        std::numeric_limits<std::uint32_t>::max();
    EXPECT_THROW(
        {
            const harken::PlayableStorageLayout rejected(overflow);
            (void)rejected;
        },
        std::bad_alloc);
}

#if HARKEN_ENGINE_DEV
TEST(CapacityContract, PlayableStoragePartitionsAllMemberAndScheduleVectors) {
    harkentest::EngineSession session(harkentest::MakeNullConfig(2, 256, 48000));
    ASSERT_EQ(VN_OK, session.InitResult());
    harken::Engine* engine = session.Engine();
    ASSERT_NE(nullptr, engine);
    EXPECT_EQ(0u, engine->PrivateImmediateEntryResultStorageBytes());
    testing::Test::RecordProperty("queue_timing_event_bytes", std::to_string(sizeof(harken::EngineInitialQueueTimingEvent)));
    testing::Test::RecordProperty("queue_timing_program_bytes", std::to_string(sizeof(harken::EngineInitialQueueTimingProgram)));
    testing::Test::RecordProperty("queue_timing_event_capacity", std::to_string(engine->initialQueueTimingEventsScratch.Capacity()));
    testing::Test::RecordProperty("queue_timing_program_capacity", std::to_string(engine->initialQueueTimingProgramsScratch.Capacity()));
    testing::Test::RecordProperty("queue_timing_storage_bytes", std::to_string(
        engine->initialQueueTimingEventsScratch.RequestedBytes() + engine->initialQueueTimingProgramsScratch.RequestedBytes()));
    testing::Test::RecordProperty("removed_prebuilt_queue_timing_bytes", std::to_string(
        static_cast<std::uint64_t>(engine->initialQueueTimingEventsScratch.Capacity()) * sizeof(harken::EngineInitialQueueTimingEvent) +
        static_cast<std::uint64_t>(engine->initialQueueTimingProgramsScratch.Capacity()) * sizeof(harken::EngineInitialQueueTimingProgram) +
        static_cast<std::uint64_t>(engine->initialQueueTimingGroupsScratch.Capacity()) * sizeof(harken::ScheduleGroupSliceInput)));
    testing::Test::RecordProperty("removed_prebuilt_private_entry_result_bytes", std::to_string(
        static_cast<std::uint64_t>(engine->playableServices.Capacity()) *
        engine->immediateActionLane.EventsPerAttempt() * sizeof(harken::ImmediateLanePrivateEntryResultCell)));
    const harken::PlayableStorageLayout& layout = engine->playableStorage;
    EXPECT_EQ(0u, engine->playableStarts.size());
    EXPECT_EQ(0u, engine->playableServices.Capacity());
    EXPECT_EQ(0u, engine->playablePartitions.Capacity());
    EXPECT_EQ(0u, engine->queueInstances.ConstructedRowCount());
    EXPECT_EQ(0u, engine->variableControlInstances.ConstructedCount());

    EXPECT_EQ(0u, engine->playableMemberRecords.size());
    EXPECT_EQ(0u, engine->playableMemberRecords.ConstructedCount());
    EXPECT_EQ(0u, engine->playableMemberRecords.RequestedBytes());
    EXPECT_EQ(0u, engine->memberRelations.Capacity());
    EXPECT_EQ(0u, engine->memberRelations.ConstructedCount());
    EXPECT_EQ(0u, engine->memberRelations.RequestedBytes());
    EXPECT_EQ(0u, engine->occupiedMemberRelations);
    EXPECT_EQ(0u, engine->sourceTerminals.Capacity());

    EXPECT_EQ(0u, engine->memberProgramRecords.size());
    EXPECT_EQ(0u, engine->memberProgramRecords.ConstructedCount());
    EXPECT_EQ(0u, engine->memberProgramRecords.RequestedBytes());

    EXPECT_EQ(engine->config.maxScheduledTransactions, engine->variableControlRetargetPrograms.Capacity());
    EXPECT_EQ(0u, engine->variableControlRetargetPrograms.ConstructedCount());
    EXPECT_EQ(0u, engine->variableControlRetargetPrograms.RequestedBytes());

    const std::uint64_t removedReferenceBytesPerSlot = sizeof(harken::EnginePlayableMemberReference);
    EXPECT_LE(sizeof(harken::EnginePlayableMemberRelation), 48u);
    const std::uint64_t removedMemberBytesPerSlot =
        sizeof(harken::CapturedTimelineVoiceInstall) + sizeof(harken::PlayableRefV1) +
        sizeof(harken::TimelineArmToken) + sizeof(VnVoiceHandle) + sizeof(harken::VoiceReleaseObserver) +
        sizeof(harken::VariableControlMemberCompletion) + 2u * sizeof(harken::EngineMonitorSelection) +
        sizeof(std::uint64_t) + sizeof(std::uint8_t);
    const std::uint64_t removedPairedBytesPerSlot =
        sizeof(harken::KnownCompletionPredicateV1) + sizeof(std::uint32_t);
    const std::uint64_t currentEventBytesPerSlot =
        sizeof(harken::TimelineEventPayload) + sizeof(harken::EventTemplate);
    const std::uint64_t initialProgramBytesPerSlot =
        sizeof(harken::TimelineProgramView) + sizeof(harken::ProgramView);
    const std::uint64_t removedSuccessorBytesPerSlot =
        sizeof(harken::CapturedTimelineVoiceInstall) + sizeof(harken::PlayableRefV1) +
        sizeof(std::uint32_t) + sizeof(harken::TimelineArmToken) + sizeof(VnVoiceHandle) +
        sizeof(harken::OccurrenceToken) + sizeof(harken::KnownCompletionPredicateV1) + sizeof(std::uint64_t);
    const std::uint64_t weightBytesPerSlot =
        sizeof(harken::WeightSegmentV1);
    const std::uint64_t continuousBytesPerSlot =
        sizeof(harken::TimelineArmToken);

    const auto frontierEventBytes = sizeof(harken::FrontierEventBinding) +
        sizeof(harken::VariableWeightControlIdentity) + sizeof(harken::AuthoredStopOperationIdentity);
    const auto stopFrameBytes = sizeof(harken::AuthoredStopOperationIdentity::stopFrame);
    const auto envelopePhaseBytes = sizeof(harken::TimelineEventPayload::envelopeElapsedFrames);
    const auto immediateEntryBytes = sizeof(harken::ProgramView::immediateEntry);
    const auto programFenceBytes = sizeof(harken::TimelineProgramView::readFence);
    const auto monitorControlBytes = sizeof(harken::MonitorControlCause);
    const auto monitorSelectionBytes = sizeof(harken::EngineMonitorSelection);
    EXPECT_EQ(8u, stopFrameBytes);
    EXPECT_EQ(16u, immediateEntryBytes);
    EXPECT_EQ(48u, monitorControlBytes);
    EXPECT_LE(sizeof(harken::VoiceLedger::MonitorSelection), 24u);
    EXPECT_LE(monitorSelectionBytes, 40u);
    // The frozen stop frame extends each event identity; each schedule owns
    // a full immediate-entry gate reference independently of its runtime view.
    EXPECT_EQ(320u + stopFrameBytes, frontierEventBytes);
    // Cropped fades retain their elapsed phase in each scheduled event.
    EXPECT_EQ(264u + frontierEventBytes + monitorControlBytes + envelopePhaseBytes, currentEventBytesPerSlot);
    const auto cancelledStartBytes = sizeof(harken::TimelineProgramView::cancelledStartGeneration);
    EXPECT_EQ(192u + immediateEntryBytes + programFenceBytes + cancelledStartBytes, initialProgramBytesPerSlot);
    const auto playbackPathBytes = sizeof(harken::PlaybackPath);
    EXPECT_EQ(8u + harken::kPlaybackPathRowCapacity * sizeof(harken::PlaybackPathRow), playbackPathBytes);
    EXPECT_EQ(sizeof(harken::CapturedTimelineVoiceInstall),
              sizeof(engine->ReadPlayableMember(0).voice));
    EXPECT_EQ(48u, weightBytesPerSlot);
    EXPECT_EQ(sizeof(harken::TimelineArmToken), continuousBytesPerSlot);

    EXPECT_EQ(0u, engine->sourceTerminals.OccupiedCount());

    testing::Test::RecordProperty("removed_prebuilt_initial_continuous_arm_bytes",
        std::to_string(layout.ContinuousBase(engine->config.maxPlayableInstances) * continuousBytesPerSlot));
    testing::Test::RecordProperty("initial_arm_owner_bytes", std::to_string(sizeof(harken::EngineVariableInitialArms)));
    testing::Test::RecordProperty("removed_prebuilt_queue_timing_leaf_bytes", std::to_string(
        static_cast<std::uint64_t>(engine->config.maxCompositeCompletionOwners) *
        engine->config.maxKnownScheduleLeaves * sizeof(harken::KnownScheduleLeafV1)));
    testing::Test::RecordProperty("private_reanchor_proof_bytes",
        std::to_string(sizeof(harken::CompositeCompletionOwnerPool::PrivateReanchorProof)));
    testing::Test::RecordProperty("removed_prebuilt_continuous_cut_bytes", std::to_string(
        layout.ContinuousBase(engine->config.maxPlayableInstances) * (sizeof(harken::EnginePlayableMemberReference) +
            2u * sizeof(harken::WeightSegmentV1) + sizeof(harken::TimelineArmToken) + sizeof(std::uint8_t))));
    testing::Test::RecordProperty("removed_prebuilt_member_weight_bytes", std::to_string(
        static_cast<std::uint64_t>(engine->config.maxPlayableInstances) *
        (layout.knownLeaves + layout.liveRows) * weightBytesPerSlot));
    testing::Test::RecordProperty("seven_family_capacity_bytes", "0");
    testing::Test::RecordProperty("removed_successor_fact_capacity_bytes",
        std::to_string(layout.EndpointBase(engine->config.maxPlayableInstances) * removedSuccessorBytesPerSlot));
    testing::Test::RecordProperty("removed_prebuilt_member_bytes",
        std::to_string(layout.MemberBase(engine->config.maxPlayableInstances) * removedMemberBytesPerSlot));
    testing::Test::RecordProperty("removed_prebuilt_source_fact_bytes", std::to_string(
        layout.PairedBase(engine->config.maxPlayableInstances) * removedPairedBytesPerSlot + layout.EndpointBase(engine->config.maxPlayableInstances) * sizeof(harken::OccurrenceToken)));
    testing::Test::RecordProperty("playable_member_record_bytes", std::to_string(sizeof(harken::EnginePlayableMemberRecord)));
    testing::Test::RecordProperty("removed_prebuilt_program_bytes", std::to_string(
        layout.CurrentEventBase(engine->config.maxPlayableInstances) * currentEventBytesPerSlot +
        layout.InitialProgramBase(engine->config.maxPlayableInstances) * initialProgramBytesPerSlot));
    testing::Test::RecordProperty("member_program_record_bytes", std::to_string(sizeof(harken::EngineMemberProgramRecord)));
    testing::Test::RecordProperty("removed_prebuilt_control_program_bytes", std::to_string(
        layout.ContinuousBase(engine->config.maxPlayableInstances) * (currentEventBytesPerSlot + initialProgramBytesPerSlot)));
    testing::Test::RecordProperty("control_program_record_bytes", std::to_string(sizeof(harken::EngineControlProgramRecord)));
    testing::Test::RecordProperty("removed_prebuilt_member_reference_bytes",
        std::to_string(layout.MemberBase(engine->config.maxPlayableInstances) * removedReferenceBytesPerSlot));
    testing::Test::RecordProperty("member_relation_bytes", std::to_string(sizeof(harken::EnginePlayableMemberRelation)));
    testing::Test::RecordProperty("facade_capacity_bytes", std::to_string(engine->playableStarts.RequestedBytes()));
    testing::Test::RecordProperty("service_capacity_bytes", std::to_string(engine->playableServices.RequestedBytes()));
    testing::Test::RecordProperty("partition_capacity_bytes", std::to_string(engine->playablePartitions.StorageBytes()));
    testing::Test::RecordProperty("published_empty_page_stamp_bytes",
        std::to_string(engine->timelinePool.PublishedEmptyStampStorageBytes()));
    testing::Test::RecordProperty("engine_inline_bytes", std::to_string(sizeof(harken::Engine)));
    const auto recordStableRows = [](const char* family, std::uint64_t request,
        std::uint64_t committed, std::uint64_t reserved) {
        testing::Test::RecordProperty(std::string(family) + "_requested_bytes", std::to_string(request));
        testing::Test::RecordProperty(std::string(family) + "_committed_bytes", std::to_string(committed));
        testing::Test::RecordProperty(std::string(family) + "_reserved_bytes", std::to_string(reserved));
    };
    recordStableRows("native_event_rows", engine->timelinePool.NativeEventRowStorageBytes(),
        engine->timelinePool.NativeEventRowCommittedBytes(), engine->timelinePool.NativeEventRowReservedBytes());
    recordStableRows("native_group_rows", engine->timelinePool.NativeGroupRowStorageBytes(),
        engine->timelinePool.NativeGroupRowCommittedBytes(), engine->timelinePool.NativeGroupRowReservedBytes());
    recordStableRows("private_materialization", engine->timelinePool.PrivateMaterializationStorageBytes(),
        engine->timelinePool.PrivateMaterializationCommittedBytes(), engine->timelinePool.PrivateMaterializationReservedBytes());
    testing::Test::RecordProperty("page_group_directory_storage_bytes",
        std::to_string(engine->timelinePool.GroupDirectoryStorageBytes()));
    testing::Test::RecordProperty("page_event_directory_storage_bytes",
        std::to_string(engine->timelinePool.PageEventDirectoryStorageBytes()));
    recordStableRows("decision_rows", engine->decisions.RowStorageBytes(),
        engine->decisions.RowCommittedBytes(), engine->decisions.RowReservedBytes());
    recordStableRows("timeline_group_capture", engine->timelineGroupCaptureScratch.RequestedBytes(),
        engine->timelineGroupCaptureScratch.CommittedBytes(), engine->timelineGroupCaptureScratch.ReservedBytes());
    recordStableRows("initial_queue_lane_capture", engine->initialQueueLaneGroupsScratch.RequestedBytes(),
        engine->initialQueueLaneGroupsScratch.CommittedBytes(), engine->initialQueueLaneGroupsScratch.ReservedBytes());
    recordStableRows("original_queue_group", engine->originalQueueGroupHolders.RequestedBytes(),
        engine->originalQueueGroupHolders.CommittedBytes(), engine->originalQueueGroupHolders.ReservedBytes());
    recordStableRows("accepted_variable_group", engine->acceptedPendingVariableGroups.RequestedBytes(),
        engine->acceptedPendingVariableGroups.CommittedBytes(), engine->acceptedPendingVariableGroups.ReservedBytes());
    recordStableRows("queue_timing_programs", engine->initialQueueTimingProgramsScratch.RequestedBytes(),
        engine->initialQueueTimingProgramsScratch.CommittedBytes(), engine->initialQueueTimingProgramsScratch.ReservedBytes());
    recordStableRows("queue_timing_events", engine->initialQueueTimingEventsScratch.RequestedBytes(),
        engine->initialQueueTimingEventsScratch.CommittedBytes(), engine->initialQueueTimingEventsScratch.ReservedBytes());
    recordStableRows("queue_timing_groups", engine->initialQueueTimingGroupsScratch.RequestedBytes(),
        engine->initialQueueTimingGroupsScratch.CommittedBytes(), engine->initialQueueTimingGroupsScratch.ReservedBytes());
    EXPECT_EQ(0u, engine->acceptedPendingVariableGroups.ConstructedCount());
    testing::Test::RecordProperty("removed_prebuilt_accepted_variable_group_bytes", std::to_string(
        static_cast<std::uint64_t>(engine->acceptedPendingVariableGroups.size()) *
        sizeof(harken::Engine::OriginalPendingVariableGroupHolder)));
    EXPECT_EQ(0u, engine->initialQueueLaneGroupsScratch.size());
    EXPECT_EQ(0u, engine->originalQueueGroupHolders.size());
    testing::Test::RecordProperty("removed_prebuilt_lane_companion_bytes", std::to_string(
        static_cast<std::uint64_t>(engine->originalQueueGroupCapacity) *
        (sizeof(harken::SchedulePageGroupView) + sizeof(harken::ScheduleImmediateLaneGroupDescriptor) +
            sizeof(harken::OriginalQueueFutureGroupRegistration))));
    recordStableRows("immediate_entry_rows", engine->immediateEntryAttempts.RequestedBytes(),
        engine->immediateEntryAttempts.CommittedBytes(), engine->immediateEntryAttempts.ReservedBytes());
    testing::Test::RecordProperty("immediate_entry_payload_bytes",
        std::to_string(engine->ImmediateEntryAttemptStorageBytes() - engine->immediateEntryAttempts.RequestedBytes()));
    recordStableRows("action_play_rows", engine->ActionPlayStorageBytes(),
        engine->ActionPlayCommittedBytes(), engine->ActionPlayReservedBytes());
    recordStableRows("member_program_rows", engine->memberProgramRecords.RequestedBytes(),
        engine->memberProgramRecords.CommittedBytes(), engine->memberProgramRecords.ReservedBytes());
    recordStableRows("playable_member_rows", engine->playableMemberRecords.RequestedBytes(),
        engine->playableMemberRecords.CommittedBytes(), engine->playableMemberRecords.ReservedBytes());
    recordStableRows("member_relation_rows", engine->memberRelations.RequestedBytes(),
        engine->memberRelations.CommittedBytes(), engine->memberRelations.ReservedBytes());
    recordStableRows("control_program_rows", engine->variableControlRetargetPrograms.RequestedBytes(),
        engine->variableControlRetargetPrograms.CommittedBytes(), engine->variableControlRetargetPrograms.ReservedBytes());
    testing::Test::RecordProperty("action_play_directory_bytes", std::to_string(engine->ActionPlayDirectoryBytes()));
    testing::Test::RecordProperty("action_play_dynamic_bytes", std::to_string(engine->ActionPlayDynamicBytes()));
    testing::Test::RecordProperty("pending_selection_owned_bytes", std::to_string(engine->PendingSelectionStorageBytes()));
    testing::Test::RecordProperty("selection_history_storage_bytes", std::to_string(engine->selectionMemory.StorageBytes()));
    testing::Test::RecordProperty("captured_voice_owned_bytes", std::to_string(engine->CapturedVoiceStorageBytes()));
    testing::Test::RecordProperty("preparation_owned_bytes", std::to_string(engine->PreparationStorageBytes()));
    recordStableRows("composite_rows", engine->compositeCompletionOwners.StorageBytes(),
        engine->compositeCompletionOwners.CommittedBytes(), engine->compositeCompletionOwners.ReservedBytes());
    recordStableRows("variable_slice_rows", engine->variableSlices.RowStorageBytes(),
        engine->variableSlices.RowCommittedBytes(), engine->variableSlices.RowReservedBytes());
    recordStableRows("render_voice_rows", engine->voices.SlotStorageBytes(),
        engine->voices.SlotCommittedBytes(), engine->voices.SlotReservedBytes());
    recordStableRows("arm_group_rows", engine->armGroups.RowStorageBytes(),
        engine->armGroups.RowCommittedBytes(), engine->armGroups.RowReservedBytes());
    testing::Test::RecordProperty("arm_group_members_requested_bytes",
        std::to_string(engine->armGroups.MemberStorageBytes()));
    recordStableRows("action_firing_rows", engine->actionFirings.RowStorageBytes(),
        engine->actionFirings.RowCommittedBytes(), engine->actionFirings.RowReservedBytes());
    testing::Test::RecordProperty("action_firing_results_requested_bytes",
        std::to_string(engine->actionFirings.ResultStorageBytes()));
    recordStableRows("timeline_arm_rows", engine->timelineArms.RowStorageBytes(),
        engine->timelineArms.RowCommittedBytes(), engine->timelineArms.RowReservedBytes());
    recordStableRows("timeline_arm_scopes", engine->timelineArms.ScopeStorageBytes(),
        engine->timelineArms.ScopeCommittedBytes(), engine->timelineArms.ScopeReservedBytes());
    recordStableRows("voice_ledger_rows", engine->ledger.EntryStorageBytes(),
        engine->ledger.EntryCommittedBytes(), engine->ledger.EntryReservedBytes());
    recordStableRows("voice_ledger_receipts", engine->ledger.MonitorReceiptStorageBytes(),
        engine->ledger.MonitorReceiptCommittedBytes(), engine->ledger.MonitorReceiptReservedBytes());
    EXPECT_EQ(engine->ledger.Capacity(), engine->pendingStarts.size());
    EXPECT_EQ(engine->ledger.Capacity(), engine->parkRecords.size());
    EXPECT_EQ(0u, engine->pendingStarts.ConstructedCount());
    EXPECT_EQ(0u, engine->parkRecords.ConstructedCount());
    EXPECT_EQ(0u, engine->immediateActionLane.MetadataStorageBytes());
    recordStableRows("immediate_lane_metadata", engine->immediateActionLane.MetadataStorageBytes(),
        engine->immediateActionLane.MetadataCommittedBytes(), engine->immediateActionLane.MetadataReservedBytes());
    testing::Test::RecordProperty("immediate_lane_metadata_directory_bytes",
        std::to_string(engine->immediateActionLane.MetadataDirectoryBytes()));
    testing::Test::RecordProperty("immediate_lane_attempt_bytes", std::to_string(sizeof(harken::ImmediateLaneAttempt)));
    testing::Test::RecordProperty("immediate_lane_placement_scratch_bytes",
        std::to_string(engine->immediateActionLane.PlacementScratchStorageBytes()));
    recordStableRows("pending_voice_rows", engine->pendingStarts.RequestedBytes(),
        engine->pendingStarts.CommittedBytes(), engine->pendingStarts.ReservedBytes());
    recordStableRows("parked_voice_rows", engine->parkRecords.RequestedBytes(),
        engine->parkRecords.CommittedBytes(), engine->parkRecords.ReservedBytes());
    testing::Test::RecordProperty("pending_voice_row_bytes", std::to_string(sizeof(harken::PendingStartRecord)));
    testing::Test::RecordProperty("parked_voice_row_bytes", std::to_string(sizeof(harken::ParkRecord)));
    testing::Test::RecordProperty("direct_voice_directory_bytes",
        std::to_string(engine->pendingStarts.DirectoryBytes() + engine->parkRecords.DirectoryBytes()));
    testing::Test::RecordProperty("variable_slice_retained_legacy_bytes",
        std::to_string(engine->variableSlices.StorageBytes() - engine->variableSlices.RowStorageBytes()));
    EXPECT_EQ(2u * (static_cast<std::size_t>(engine->timelineArms.Capacity()) + engine->ledger.Capacity()),
        engine->ledger.MonitorSelectionCapacity());
    testing::Test::RecordProperty("monitor_selection_handle_bytes",
        std::to_string(sizeof(harken::VoiceLedger::MonitorSelection)));
    testing::Test::RecordProperty("monitor_selection_pool_bytes",
        std::to_string(engine->ledger.MonitorSelectionStorageBytes()));
    testing::Test::RecordProperty("monitor_selection_pool_capacity",
        std::to_string(engine->ledger.MonitorSelectionCapacity()));
    testing::Test::RecordProperty("removed_successor_selection_bytes",
        std::to_string(layout.EndpointBase(engine->config.maxPlayableInstances) * sizeof(harken::EngineMonitorSelection)));
    testing::Test::RecordProperty("source_terminal_row_bytes", std::to_string(sizeof(harken::SourceTerminalRecord)));
    testing::Test::RecordProperty("timeline_arm_row_bytes", std::to_string(sizeof(harken::TimelineArmTable::Row)));
    testing::Test::RecordProperty("authored_control_metadata_row_bytes",
        std::to_string(sizeof(harken::TimelineArmTable::AuthoredControlMetadata)));
    testing::Test::RecordProperty("authored_control_metadata_capacity_bytes",
        std::to_string(static_cast<std::uint64_t>(engine->timelineArms.Capacity()) *
            sizeof(harken::TimelineArmTable::AuthoredControlMetadata)));
    testing::Test::RecordProperty("timeline_arm_capacity_bytes",
        std::to_string(static_cast<std::uint64_t>(engine->timelineArms.Capacity()) *
            sizeof(harken::TimelineArmTable::Row)));

    testing::Test::RecordProperty("member_completion_row_bytes", std::to_string(sizeof(harken::VariableControlMemberCompletion)));
    testing::Test::RecordProperty("member_completion_onset_offset",
        std::to_string(offsetof(harken::VariableControlMemberCompletion, sourceStartedBlockSequence)));
    testing::Test::RecordProperty("member_completion_capacity_bytes",
        std::to_string(engine->playableMemberRecords.ConstructedCount() * sizeof(harken::VariableControlMemberCompletion)));
    testing::Test::RecordProperty("member_completion_onset_capacity_bytes",
        std::to_string(engine->playableMemberRecords.ConstructedCount() * sizeof(std::uint64_t)));
    testing::Test::RecordProperty("invocation_row_bytes", std::to_string(sizeof(harken::EnginePlayableStartRow)));
    testing::Test::RecordProperty("invocation_pending_stop_bytes", std::to_string(sizeof(harken::PlayableRetirementObserver)));
    testing::Test::RecordProperty("invocation_pending_stop_capacity_bytes",
        std::to_string(engine->playableStarts.size() * sizeof(harken::PlayableRetirementObserver)));
    testing::Test::RecordProperty("timeline_start_scratch_bytes", std::to_string(sizeof(harken::EngineTimelineStartScratch)));
    testing::Test::RecordProperty("timeline_start_transaction_count", std::to_string(engine->timelineStartScratch.transactions.Capacity()));
    testing::Test::RecordProperty("timeline_start_constructed_bytes", std::to_string(
        engine->timelineStartScratch.starts.RequestedBytes() + engine->timelineStartScratch.transactions.RequestedBytes() +
        engine->timelineStartScratch.extraCommands.RequestedBytes() + engine->timelineStartScratch.queueEvents.RequestedBytes()));
    testing::Test::RecordProperty("timeline_start_two_coordinators_bytes", std::to_string(2u * sizeof(harken::PreparedTransactionBatch)));
    testing::Test::RecordProperty("frontier_completion_proof_row_bytes", std::to_string(sizeof(harken::TimelineArmTable::BoundAudioProof)));
    testing::Test::RecordProperty("frontier_completion_proof_capacity_bytes",
        std::to_string(engine->config.maxArmsPerGroup * sizeof(harken::TimelineArmTable::BoundAudioProof)));
    harken::FrontierTimelineFinalizer finalizer(engine->voices, engine->timelineArms);
    ASSERT_TRUE(finalizer.Attach(engine->decisions, engine->timelinePool));
    testing::Test::RecordProperty("frontier_finalizer_storage_bytes", std::to_string(finalizer.StorageBytes()));
    testing::Test::RecordProperty("frontier_event_binding_bytes", std::to_string(sizeof(harken::FrontierEventBinding)));
    constexpr auto frozenProofBytesPerVoice = harken::kTimelineMaxEventsPerVoiceQuantum *
        sizeof(harken::FrozenFrontierEventProof);
    testing::Test::RecordProperty("frozen_frontier_event_proof_bytes",
        std::to_string(sizeof(harken::FrozenFrontierEventProof)));
    testing::Test::RecordProperty("frozen_frontier_event_proof_bytes_per_voice",
        std::to_string(frozenProofBytesPerVoice));
    testing::Test::RecordProperty("frozen_frontier_event_proof_capacity_bytes",
        std::to_string(engine->voices.Capacity() * frozenProofBytesPerVoice));
    constexpr auto queueFutureRollbackBytes =
        sizeof(harken::EngineActionPlayScratch::QueueScratchArrays::queueFutureMemberSlots) +
        sizeof(harken::EngineActionPlayScratch::QueueScratchArrays::queueFuturePriorMemberReferences);
    testing::Test::RecordProperty("queue_future_rollback_bytes_per_scratch",
        std::to_string(queueFutureRollbackBytes));
    testing::Test::RecordProperty("queue_future_rollback_capacity_bytes",
        std::to_string(engine->actionPlayScratch.size() * queueFutureRollbackBytes));
    testing::Test::RecordProperty("action_play_scratch_bytes",
        std::to_string(sizeof(harken::EngineActionPlayScratch)));
    testing::Test::RecordProperty("variable_weight_owner_bytes", std::to_string(sizeof(harken::VariableWeightControlIdentity)));
    testing::Test::RecordProperty("authored_stop_identity_bytes", std::to_string(sizeof(harken::AuthoredStopOperationIdentity)));
    testing::Test::RecordProperty("frontier_event_family_capacity_increase_bytes",
        std::to_string((layout.PairedBase(engine->config.maxPlayableInstances) + layout.CurrentEventBase(engine->config.maxPlayableInstances) + layout.ContinuousBase(engine->config.maxPlayableInstances)) * frontierEventBytes));

    const auto emptyFinalizerBytes = finalizer.StorageBytes();
    harken::UnplacedBatchCredit pendingCredit{};
    finalizer.SetPendingEventCommitPageLimitForTest(0);
    EXPECT_FALSE(engine->timelinePool.ReserveUnplacedBatchCredit({1, 1, 1, 1, 0}, &pendingCredit));
    EXPECT_FALSE(pendingCredit.Valid());
    // A failed first commit may retain its segment directory for the next try.
    const auto failedFinalizerBytes = finalizer.StorageBytes();
    EXPECT_FALSE(engine->timelinePool.ReserveUnplacedBatchCredit({1, 1, 1, 1, 0}, &pendingCredit));
    EXPECT_FALSE(pendingCredit.Valid());
    EXPECT_EQ(failedFinalizerBytes, finalizer.StorageBytes());
    finalizer.SetPendingEventCommitPageLimitForTest(SIZE_MAX);
    ASSERT_TRUE(engine->timelinePool.ReserveUnplacedBatchCredit({1, 1, 1, 1, 0}, &pendingCredit));
    EXPECT_GT(finalizer.StorageBytes(), emptyFinalizerBytes);
    const auto preparedFinalizerBytes = finalizer.StorageBytes();
    ASSERT_TRUE(engine->timelinePool.CancelUnplacedBatchCredit(&pendingCredit));

    harken::detail::StablePageReservation::FailNextReservationForTests();
    EXPECT_FALSE(finalizer.Attach(engine->decisions, engine->timelinePool));
    EXPECT_EQ(preparedFinalizerBytes, finalizer.StorageBytes());
    finalizer.SetPendingEventCommitPageLimitForTest(0);
    const auto pendingRowBytes = finalizer.PendingEventStorageBytesForTest();
    ASSERT_NE(0u, pendingRowBytes);
    const auto additionalPageRows = static_cast<std::uint32_t>(
        harken::detail::StablePageReservation::SystemPageBytes() / pendingRowBytes + 1u);
    EXPECT_FALSE(engine->timelinePool.ReserveUnplacedBatchCredit(
        {1, 1, additionalPageRows, 1, 0}, &pendingCredit));
    EXPECT_FALSE(pendingCredit.Valid());
    const auto retainedFinalizerBytes = finalizer.StorageBytes();
    EXPECT_FALSE(engine->timelinePool.ReserveUnplacedBatchCredit(
        {1, 1, additionalPageRows, 1, 0}, &pendingCredit));
    EXPECT_FALSE(pendingCredit.Valid());
    ASSERT_TRUE(engine->timelinePool.ReserveUnplacedBatchCredit({1, 1, 1, 1, 0}, &pendingCredit));
    EXPECT_EQ(retainedFinalizerBytes, finalizer.StorageBytes());
    ASSERT_TRUE(engine->timelinePool.CancelUnplacedBatchCredit(&pendingCredit));
    finalizer.SetPendingEventCommitPageLimitForTest(0);
    EXPECT_FALSE(engine->timelinePool.ReserveUnplacedBatchCredit({0, 0, 0, 0, 1}, &pendingCredit));
    EXPECT_FALSE(pendingCredit.Valid());
    finalizer.SetPendingEventCommitPageLimitForTest(SIZE_MAX);
    ASSERT_TRUE(engine->timelinePool.ReserveUnplacedBatchCredit({0, 0, 0, 0, 1}, &pendingCredit));
    ASSERT_TRUE(engine->timelinePool.CancelUnplacedBatchCredit(&pendingCredit));

    harken::ImmediateActionLane lane;
    ASSERT_TRUE(lane.Reset({2, 2, 2, engine->config.blockFrames}));
    harken::FrontierTimelineFinalizer laneFrontier(engine->voices, engine->timelineArms);
    ASSERT_TRUE(laneFrontier.Attach(engine->decisions, engine->timelinePool, true));
    harken::ImmediateLaneTimelineFinalizer laneConsumer(engine->voices, engine->timelineArms);
    ASSERT_TRUE(laneConsumer.Attach(lane, engine->config.blockFrames));
    ASSERT_TRUE(laneConsumer.AttachFrontier(laneFrontier, engine->timelinePool));
    EXPECT_EQ(0u, laneConsumer.EventStorageBytes());
    harken::ImmediateLaneHandle laneHandle;
    laneFrontier.SetPendingEventCommitPageLimitForTest(0);
    EXPECT_FALSE(lane.Reserve(1, {1, 0, 0, 1}, &laneHandle));
    EXPECT_FALSE(laneHandle.Valid());
    laneFrontier.SetPendingEventCommitPageLimitForTest(SIZE_MAX);
    laneConsumer.SetEventCommitPageLimitForTests(0);
    EXPECT_FALSE(lane.Reserve(1, {1, 0, 0, 1}, &laneHandle));
    EXPECT_FALSE(laneHandle.Valid());
    laneConsumer.SetEventCommitPageLimitForTests(SIZE_MAX);
    ASSERT_TRUE(lane.Reserve(1, {1, 0, 0, 1}, &laneHandle));
    EXPECT_EQ(1u, laneHandle.generation);
    EXPECT_GT(laneConsumer.EventStorageBytes(), 0u);
    harken::ImmediateLaneTimelineFinalizer lateConsumer(engine->voices, engine->timelineArms);
    ASSERT_TRUE(lateConsumer.Attach(lane, engine->config.blockFrames));
    EXPECT_EQ(laneConsumer.EventStorageBytes(), lateConsumer.EventStorageBytes());
    ASSERT_TRUE(lane.Retire(laneHandle));
    harken::StableStoragePreparation laneBacking;
    const auto initialLaneBytes = laneConsumer.EventStorageBytes();
    const auto initialLaneFrontierBytes = laneFrontier.StorageBytes();
    ASSERT_TRUE(lane.PrepareAttemptBacking(&laneBacking));
    const auto preparedLaneBytes = laneConsumer.EventStorageBytes();
    const auto preparedLaneFrontierBytes = laneFrontier.StorageBytes();
    EXPECT_GT(preparedLaneBytes, initialLaneBytes);
    EXPECT_GT(preparedLaneFrontierBytes, initialLaneFrontierBytes);
    laneConsumer.SetEventCommitPageLimitForTests(0);
    {
        const auto use = laneBacking.Use();
        laneHandle = {};
        ASSERT_TRUE(lane.Reserve(2, {2, 2, 2, 2}, &laneHandle));
    }
    EXPECT_EQ(preparedLaneBytes, laneConsumer.EventStorageBytes());
    EXPECT_EQ(preparedLaneFrontierBytes, laneFrontier.StorageBytes());
    ASSERT_TRUE(lane.Retire(laneHandle));
    EXPECT_FALSE(lane.Reset({3, 2, 2, engine->config.blockFrames}));
    harken::TimelineProgramView program{};
    const auto publishLaneWork = [&] {
        laneHandle = {};
        ASSERT_TRUE(lane.Reserve(1, {1, 0, 0, 1}, &laneHandle));
        harken::ImmediateLaneEvent event{};
        event.event.program.program = &program;
        ASSERT_TRUE(lane.Prepare(laneHandle, &event, 1));
        std::uint64_t anchor = 0;
        ASSERT_TRUE(lane.TryPlace(laneHandle, engine->config.blockFrames, 0, &anchor));
        ASSERT_TRUE(lane.Publish(laneHandle));
    };
    const auto finishLaneWork = [&] {
        const auto* bucket = lane.CaptureDue(laneHandle.slot, 1);
        ASSERT_NE(nullptr, bucket);
        ASSERT_TRUE(lane.Claim(laneHandle, bucket));
        ASSERT_TRUE(lane.Finish(laneHandle.slot, bucket, true));
        ASSERT_TRUE(lane.Retire(laneHandle));
    };
    EXPECT_FALSE(laneConsumer.Capture(0));
    EXPECT_FALSE(laneConsumer.Capture(0));
    laneConsumer.Finish();
    publishLaneWork();
    ASSERT_TRUE(laneConsumer.Capture(1));
    laneConsumer.Discard();
    finishLaneWork();
    laneBacking.Release();
    ASSERT_TRUE(lane.Reset({3, 2, 2, engine->config.blockFrames}));
    publishLaneWork();
    EXPECT_FALSE(laneConsumer.Capture(1));
    EXPECT_FALSE(lateConsumer.Capture(1));
    harken::ImmediateLaneTimelineFinalizer newConsumer(engine->voices, engine->timelineArms);
    ASSERT_TRUE(newConsumer.Attach(lane, engine->config.blockFrames));
    ASSERT_TRUE(newConsumer.Capture(1));
    newConsumer.Discard();
    finishLaneWork();
}
#endif

TEST(CapacityContract, CompositeActionCapacityGrowthMatchesBothBlockProfiles) {
    VnConfig config = MakeNullConfig();
    harken::EngineConfig resolved;
    ASSERT_EQ(VN_OK, harken::ResolveConfig(&config, &resolved));
    constexpr std::uint64_t kPreviousKnownLeaves = 16u;
    constexpr std::uint64_t kPreviousArmsPerGroup = 64u;
    constexpr std::uint64_t kPreviousFrameBatches = 64u;
    constexpr std::uint64_t kArmGroupMemberRowBytes = 20u;
    ASSERT_EQ(216u, sizeof(harken::KnownScheduleLeafV1));
    ASSERT_EQ(16u, sizeof(harken::TimelineArmToken));

    const std::uint64_t completionLeafIncrease =
        resolved.maxCompositeCompletionOwners *
        (resolved.maxKnownScheduleLeaves - kPreviousKnownLeaves) *
        sizeof(harken::KnownScheduleLeafV1);
    const std::uint64_t armGroupIncrease =
        resolved.maxArmGroups *
        (resolved.maxArmsPerGroup - kPreviousArmsPerGroup) *
        kArmGroupMemberRowBytes;
    ASSERT_EQ(2'654'208u, completionLeafIncrease);
    ASSERT_EQ(327'680u, armGroupIncrease);

    struct Profile {
        std::uint32_t blockFrames;
        std::uint64_t expectedPageMembers;
        std::uint64_t expectedFrameBatches;
    };
    constexpr std::array<Profile, 2> profiles = {{
        {256u, 4'194'304u, 32'768u},
        {64u, 16'777'216u, 131'072u},
    }};

    for (const Profile& profile : profiles) {
        VnConfig profileConfig = MakeNullConfig();
        profileConfig.blockFrames = profile.blockFrames;
        harken::EngineConfig profileResolved;
        ASSERT_EQ(VN_OK,
                  harken::ResolveConfig(&profileConfig, &profileResolved));
        const std::uint64_t pageCount =
            profileResolved.scheduleHorizonFrames /
            profileResolved.blockFrames;
        const std::uint64_t pageMemberIncrease =
            pageCount * profileResolved.maxScheduleGroupHeadersPerPage *
            (profileResolved.maxArmsPerGroup - kPreviousArmsPerGroup) *
            sizeof(harken::TimelineArmToken);
        const std::uint64_t frameBatchIncrease =
            pageCount *
            (profileResolved.maxFrameBatchesPerQuantum -
             kPreviousFrameBatches) *
            sizeof(std::uint64_t);
        EXPECT_EQ(profile.expectedPageMembers, pageMemberIncrease)
            << "blockFrames=" << profile.blockFrames;
        EXPECT_EQ(profile.expectedFrameBatches, frameBatchIncrease)
            << "blockFrames=" << profile.blockFrames;
    }
}

TEST(CapacityContract, CurrentActionCapacityTombstonesMustBeZero) {
    VnConfig config = MakeNullConfig();
    harken::EngineConfig resolved;

    config.pendingActionCapacity = 1;
    EXPECT_EQ(VN_INVALID_ARG, harken::ResolveConfig(&config, &resolved));

    config.pendingActionCapacity = 0;
    config.reserved10 = 1;
    EXPECT_EQ(VN_INVALID_ARG, harken::ResolveConfig(&config, &resolved));

    config.reserved10 = 0;
    config.reserved11 = 1;
    EXPECT_EQ(VN_INVALID_ARG, harken::ResolveConfig(&config, &resolved));

    config.reserved11 = 0;
    config.reserved12 = 1;
    EXPECT_EQ(VN_INVALID_ARG, harken::ResolveConfig(&config, &resolved));

    config.reserved12 = 0;
    config.reserved13 = 1;
    EXPECT_EQ(VN_INVALID_ARG, harken::ResolveConfig(&config, &resolved));
}

// The high-water half of the diagnostic transports' contract. A drop counter
// says loss already happened, which is the one thing a caller cannot size a
// depth from; the high-water says how much headroom remained while nothing was
// lost. Both are consumer-side, so neither costs the audio thread anything.
//
// Measured through the rings directly rather than through an engine, because
// what is under test is the accounting rule -- saturate at capacity, never
// exceed it, zero until something is actually queued -- and a live engine would
// make the observed occupancy depend on how much it happened to log.
TEST(CapacityContract, LogRingHighWaterTracksOccupancyAndSaturatesAtCapacity) {
    harken::LogRing ring;
    EXPECT_EQ(0u, ring.OccupancyHighWater())
        << "a ring nothing was drained from must report no occupancy";

    harken::LogRecord record{};
    record.level = VN_LOG_INFO;
    record.code = 1;
    for (std::uint32_t i = 0; i < 3; ++i) {
        ring.Push(record);
    }
    harken::LogRecord out{};
    while (ring.TryPop(out)) {
    }
    EXPECT_EQ(3u, ring.OccupancyHighWater());

    // Overflow: the raw producer/consumer lag passes capacity, but occupancy is
    // what the ring can hold, so it saturates instead of reporting a number no
    // ring could ever contain.
    for (std::uint32_t i = 0; i < harken::LogRing::kCapacity * 2u; ++i) {
        ring.Push(record);
    }
    while (ring.TryPop(out)) {
    }
    EXPECT_EQ(harken::LogRing::kCapacity, ring.OccupancyHighWater());
    EXPECT_GT(ring.DroppedCount(), 0u)
        << "the overflow that saturated the high-water must also have dropped";
}

// The queue's capacity is configurable, so its high-water has to saturate at the
// resolved capacity rather than at any fixed number -- and the resolved capacity
// is the requested depth rounded up to a power of two, not the request.
TEST(CapacityContract, NotificationQueueHighWaterSaturatesAtResolvedCapacity) {
    harken::NotificationQueue queue(4);
    ASSERT_EQ(4u, queue.Capacity());
    EXPECT_EQ(0u, queue.OccupancyHighWater());

    VnNotification notification{};
    notification.type = VN_NOTIFY_VOICE_ENDED;
    queue.Push(notification);
    queue.Push(notification);
    VnNotification out{};
    while (queue.TryPop(out)) {
    }
    EXPECT_EQ(2u, queue.OccupancyHighWater());

    for (std::uint32_t i = 0; i < 16; ++i) {
        queue.Push(notification);
    }
    while (queue.TryPop(out)) {
    }
    EXPECT_EQ(queue.Capacity(), queue.OccupancyHighWater());
}

// The published surface, which is what a caller can actually act on. A session
// that logs nothing must publish zero: without this, an implementation that
// reported the ring's capacity from the first block would satisfy every
// monotonicity assertion above and still be useless for sizing.
TEST(CapacityContract, DiagnosticHighWatersArePublishedAndStartAtZero) {
    harkentest::EngineSession session(harkentest::MakeNullConfig(2, 256, 48000));
    ASSERT_EQ(VN_OK, session.InitResult());

    VnSnapshot snapshot{};
    snapshot.structSize = sizeof(VnSnapshot);
    ASSERT_EQ(VN_OK, Vn_CaptureSnapshot(&snapshot));
    EXPECT_EQ(0u, snapshot.logRingHighWater);
    EXPECT_EQ(0u, snapshot.notificationQueueHighWater);
}

// A short real voice drives an audio-to-logic notification through the engine,
// so the high-water survives the drain and proves the published fields are
// sourced from live ring state. The prior snapshot vintage must still leave
// the appended diagnostic pair untouched in its poisoned tail.
TEST(CapacityContract,
     DiagnosticHighWaterPropagatesAndOlderSnapshotTailStaysUntouched) {
    harkentest::EngineSession session(harkentest::MakeNullConfig(2, 256, 48000));
    ASSERT_EQ(VN_OK, session.InitResult());

    const std::vector<float> shortSound = harkentest::MakeDC(64, 0.5f);
    const VnPCMDesc desc = harkentest::MonoDesc(shortSound, 48000);
    ASSERT_EQ(VN_OK, Vn_RegisterPCM(harkentest::ObjectId(1), &desc));
    const VnPlayDesc play = harkentest::MakePlayDesc(harkentest::ObjectId(1));
    VnVoiceHandle handle = 0;
    ASSERT_EQ(VN_OK, harkentest::PlayRaw(&play, &handle));
    session.Engine()->nullBackend.Pump(1);
    ASSERT_EQ(VN_OK, Vn_Update());

    VnSnapshot current{};
    current.structSize = sizeof(VnSnapshot);
    ASSERT_EQ(VN_OK, Vn_CaptureSnapshot(&current));
    EXPECT_GT(current.notificationQueueHighWater, 0u);

    constexpr std::uint32_t kPreviousSnapshotSize = 4288;
    constexpr std::uint8_t kPoison = 0xA5;
    VnSnapshot older;
    std::memset(&older, kPoison, sizeof(older));
    older.structSize = kPreviousSnapshotSize;
    ASSERT_EQ(VN_OK, Vn_CaptureSnapshot(&older));
    EXPECT_EQ(0xA5A5A5A5u, older.logRingHighWater);
    EXPECT_EQ(0xA5A5A5A5u, older.notificationQueueHighWater);
}

// --- per-quantum producer budget ---
//
// The budget bounds what one block may produce, which is a different quantity
// from what the ring can hold at a drain. These tests are the only place the two
// are kept apart: an implementation that reported occupancy under the budget's
// name would satisfy every other assertion in this file.

TEST(CapacityContract, LogRingBudgetTakesCapacityAndRefusesTheNextInSameQuantum) {
    harken::LogRing ring;
    ring.EnableQuantumBudget();
    ring.BeginQuantum();

    harken::LogRecord record{};
    record.level = VN_LOG_INFO;
    record.code = 1;
    for (std::uint32_t i = 0; i < harken::LogRing::kCapacity; ++i) {
        ASSERT_TRUE(ring.Push(record)) << "record " << i << " of the budget";
    }
    EXPECT_EQ(0u, ring.QuantumBudgetDropCount())
        << "the budget is capacity, so capacity records must all be taken";

    EXPECT_FALSE(ring.Push(record)) << "the record past capacity must be refused";
    EXPECT_EQ(1u, ring.QuantumBudgetDropCount());
    EXPECT_EQ(harken::LogRing::kCapacity, ring.QuantumProducedHighWater());

    // A new quantum restores the allowance; the drop total does not reset,
    // because it is read after the fact to answer "did this ever happen".
    ring.BeginQuantum();
    EXPECT_TRUE(ring.Push(record)) << "the next quantum must start with a full "
                                      "allowance, not a spent one";
    EXPECT_EQ(1u, ring.QuantumBudgetDropCount())
        << "budget drops accumulate across quanta";
    EXPECT_EQ(harken::LogRing::kCapacity, ring.QuantumProducedHighWater())
        << "the produced high-water is monotone";
}

// The logic-side ring is pushed from API calls that belong to no block. If the
// budget were on by default, those pushes would be refused for being outside a
// quantum that does not exist -- so the default has to be off, and this is what
// says so.
TEST(CapacityContract, ARingWithoutTheBudgetKeepsItsOldSemantics) {
    harken::LogRing ring;
    harken::LogRecord record{};
    record.level = VN_LOG_INFO;
    record.code = 7;

    for (std::uint32_t i = 0; i < harken::LogRing::kCapacity * 2u; ++i) {
        EXPECT_TRUE(ring.Push(record)) << "push " << i
                                       << " on an unbudgeted ring must be taken";
    }
    EXPECT_EQ(0u, ring.QuantumBudgetDropCount());
    EXPECT_EQ(0u, ring.QuantumProducedHighWater());

    // Overwrite still happens: capacity is unchanged, only the budget is absent.
    harken::LogRecord out{};
    while (ring.TryPop(out)) {
    }
    EXPECT_GT(ring.DroppedCount(), 0u)
        << "an unbudgeted ring must still overwrite when it laps the reader";
}

// The queue's budget is its resolved capacity -- the requested depth rounded up
// to a power of two -- not the request. Asking for 3 and getting a budget of 3
// would refuse a record the queue could hold.
TEST(CapacityContract, NotificationBudgetUsesResolvedCapacityNotTheRequest) {
    harken::NotificationQueue queue(3);
    ASSERT_EQ(4u, queue.Capacity()) << "3 must resolve up to 4";
    queue.EnableQuantumBudget();
    queue.BeginQuantum();

    VnNotification notification{};
    notification.type = VN_NOTIFY_VOICE_ENDED;
    for (std::uint32_t i = 0; i < queue.Capacity(); ++i) {
        ASSERT_TRUE(queue.Push(notification)) << "notification " << i;
    }
    EXPECT_FALSE(queue.Push(notification));
    EXPECT_EQ(1u, queue.QuantumBudgetDropCount());
    EXPECT_EQ(queue.Capacity(), queue.QuantumProducedHighWater());

    queue.BeginQuantum();
    EXPECT_TRUE(queue.Push(notification));
    EXPECT_EQ(1u, queue.QuantumBudgetDropCount());
}

// The two drop counters answer different questions and must not move together.
// Overwrite drops come from draining too late; budget drops come from producing
// too much in one block. A single counter could not tell them apart.
TEST(CapacityContract, OverwriteDropsAndBudgetDropsAreCountedApart) {
    harken::NotificationQueue queue(4);
    queue.EnableQuantumBudget();

    VnNotification notification{};
    notification.type = VN_NOTIFY_VOICE_ENDED;

    // Four quanta of one record each: never over budget, but nothing is drained
    // between them, so the ring laps and the consumer sees overwrite drops.
    for (std::uint32_t block = 0; block < 8; ++block) {
        queue.BeginQuantum();
        ASSERT_TRUE(queue.Push(notification)) << "block " << block;
    }
    EXPECT_EQ(0u, queue.QuantumBudgetDropCount())
        << "one record per quantum can never exceed a budget of four";
    VnNotification out{};
    while (queue.TryPop(out)) {
    }
    EXPECT_GT(queue.DroppedCount(), 0u)
        << "eight records through a four-slot ring must have overwritten";
}

// Through a real engine: two consecutive blocks prove the allowance is per block
// and not a session total, and prove the counters reach the public surface.
TEST(CapacityContract, QuantumBudgetCountersArePublishedAndStartAtZero) {
    harkentest::EngineSession session(harkentest::MakeNullConfig(2, 256, 48000));
    ASSERT_EQ(VN_OK, session.InitResult());
    harken::Engine* engine = session.Engine();

    engine->nullBackend.Pump(1);
    VnSnapshot first{};
    first.structSize = sizeof(VnSnapshot);
    ASSERT_EQ(VN_OK, Vn_CaptureSnapshot(&first));
    EXPECT_EQ(0u, first.logQuantumBudgetDropCount)
        << "an ordinary block must not exceed either budget";
    EXPECT_EQ(0u, first.notificationQuantumBudgetDropCount);

    // A second block: if the reset were missing, production would accumulate
    // across blocks and the high-water would keep climbing on identical work.
    engine->nullBackend.Pump(1);
    VnSnapshot second{};
    second.structSize = sizeof(VnSnapshot);
    ASSERT_EQ(VN_OK, Vn_CaptureSnapshot(&second));
    EXPECT_EQ(0u, second.logQuantumBudgetDropCount);
    EXPECT_EQ(0u, second.notificationQuantumBudgetDropCount);
    EXPECT_EQ(first.logQuantumProducedHighWater,
              second.logQuantumProducedHighWater)
        << "two identical blocks must produce the same per-quantum peak; a "
           "climbing peak means the quantum is never reset";
}

// A tight arena makes the real mixer emit one log and one degradation
// notification on every block. Each block must open an independent producer
// quantum before those records are generated; otherwise the second block
// would report a produced high-water of two.
TEST(CapacityContract, QuantumBudgetResetsAcrossIndependentRenderBlocks) {
    VnConfig config = harkentest::MakeNullConfig(2, 256, 48000);
    harkentest::EngineSession session(config);
    ASSERT_EQ(VN_OK, session.InitResult());
    harken::Engine* engine = session.Engine();
    engine->mixer.ArenaForTests().SetCapacityForTests(64);

    for (std::uint32_t block = 0; block < 2; ++block) {
        engine->nullBackend.Pump(1);

        VnSnapshot snapshot{};
        snapshot.structSize = sizeof(VnSnapshot);
        ASSERT_EQ(VN_OK, Vn_CaptureSnapshot(&snapshot));
        EXPECT_EQ(0u, snapshot.logQuantumBudgetDropCount)
            << "log budget drop in block " << block;
        EXPECT_EQ(0u, snapshot.notificationQuantumBudgetDropCount)
            << "notification budget drop in block " << block;
        EXPECT_EQ(1u, snapshot.logQuantumProducedHighWater)
            << "log production did not reset before block " << block;
        EXPECT_EQ(1u, snapshot.notificationQuantumProducedHighWater)
            << "notification production did not reset before block " << block;
        EXPECT_EQ(static_cast<std::uint64_t>(block + 1u),
                  snapshot.arenaOverflowCount)
            << "tight-arena degradation did not occur exactly once in block "
            << block;
    }
}

// The four producer-budget fields are audio-owned facts. Publish a small
// first-block value, then change the live transport counters without rendering
// another block: capture must retain the first payload rather than rereading
// the mutable rings from the logic thread.
TEST(CapacityContract,
     QuantumBudgetSnapshotUsesThePublishedPayloadNotLiveTransportGetters) {
    harkentest::EngineSession session(harkentest::MakeNullConfig(2, 256, 48000));
    ASSERT_EQ(VN_OK, session.InitResult());
    harken::Engine* engine = session.Engine();

    harken::LogRecord log{};
    log.level = VN_LOG_INFO;
    log.code = 1;
    engine->logRing.BeginQuantum();
    ASSERT_TRUE(engine->logRing.Push(log));

    VnNotification notification{};
    notification.type = VN_NOTIFY_VOICE_ENDED;
    engine->notifications.BeginQuantum();
    ASSERT_TRUE(engine->notifications.Push(notification));

    engine->nullBackend.Pump(1);

    VnSnapshot published{};
    published.structSize = sizeof(VnSnapshot);
    ASSERT_EQ(VN_OK, Vn_CaptureSnapshot(&published));
    EXPECT_EQ(0u, published.logQuantumBudgetDropCount);
    EXPECT_EQ(0u, published.notificationQuantumBudgetDropCount);
    EXPECT_EQ(1u, published.logQuantumProducedHighWater);
    EXPECT_EQ(1u, published.notificationQuantumProducedHighWater);

    // The null backend is caller-thread pumped, so this intentional transport
    // mutation has no callback racing it. Do not publish a block that could
    // replace the captured payload.
    engine->logRing.BeginQuantum();
    for (std::uint32_t i = 0; i < harken::LogRing::kCapacity; ++i) {
        ASSERT_TRUE(engine->logRing.Push(log));
    }
    ASSERT_FALSE(engine->logRing.Push(log));

    engine->notifications.BeginQuantum();
    for (std::uint32_t i = 0; i < engine->notifications.Capacity(); ++i) {
        ASSERT_TRUE(engine->notifications.Push(notification));
    }
    ASSERT_FALSE(engine->notifications.Push(notification));

    EXPECT_GT(engine->logRing.QuantumBudgetDropCount(),
              published.logQuantumBudgetDropCount);
    EXPECT_GT(engine->notifications.QuantumBudgetDropCount(),
              published.notificationQuantumBudgetDropCount);
    EXPECT_GT(engine->logRing.QuantumProducedHighWater(),
              published.logQuantumProducedHighWater);
    EXPECT_GT(engine->notifications.QuantumProducedHighWater(),
              published.notificationQuantumProducedHighWater);

    VnSnapshot recaptured{};
    recaptured.structSize = sizeof(VnSnapshot);
    ASSERT_EQ(VN_OK, Vn_CaptureSnapshot(&recaptured));
    EXPECT_EQ(published.logQuantumBudgetDropCount,
              recaptured.logQuantumBudgetDropCount);
    EXPECT_EQ(published.notificationQuantumBudgetDropCount,
              recaptured.notificationQuantumBudgetDropCount);
    EXPECT_EQ(published.logQuantumProducedHighWater,
              recaptured.logQuantumProducedHighWater);
    EXPECT_EQ(published.notificationQuantumProducedHighWater,
              recaptured.notificationQuantumProducedHighWater);
}

// Budget drops are cumulative audio-owned facts, so publish a nonzero value
// before the first block and then advance the live counters without another
// publication. The public snapshot must retain the published nonzero values.
TEST(CapacityContract,
     QuantumBudgetDropCountersUsePublishedPayloadWhenNonzero) {
    harkentest::EngineSession session(harkentest::MakeNullConfig(2, 256, 48000));
    ASSERT_EQ(VN_OK, session.InitResult());
    harken::Engine* engine = session.Engine();

    harken::LogRecord log{};
    log.level = VN_LOG_INFO;
    log.code = 1;
    engine->logRing.BeginQuantum();
    for (std::uint32_t i = 0; i < harken::LogRing::kCapacity; ++i) {
        ASSERT_TRUE(engine->logRing.Push(log));
    }
    ASSERT_FALSE(engine->logRing.Push(log));

    VnNotification notification{};
    notification.type = VN_NOTIFY_VOICE_ENDED;
    engine->notifications.BeginQuantum();
    for (std::uint32_t i = 0; i < engine->notifications.Capacity(); ++i) {
        ASSERT_TRUE(engine->notifications.Push(notification));
    }
    ASSERT_FALSE(engine->notifications.Push(notification));

    engine->nullBackend.Pump(1);

    VnSnapshot published{};
    published.structSize = sizeof(VnSnapshot);
    ASSERT_EQ(VN_OK, Vn_CaptureSnapshot(&published));
    EXPECT_EQ(1u, published.logQuantumBudgetDropCount);
    EXPECT_EQ(1u, published.notificationQuantumBudgetDropCount);
    EXPECT_EQ(harken::LogRing::kCapacity,
              published.logQuantumProducedHighWater);
    EXPECT_EQ(engine->notifications.Capacity(),
              published.notificationQuantumProducedHighWater);

    // The null backend is caller-thread pumped, so this intentional transport
    // mutation has no callback racing it. Do not publish another block.
    engine->logRing.BeginQuantum();
    for (std::uint32_t i = 0; i < harken::LogRing::kCapacity; ++i) {
        ASSERT_TRUE(engine->logRing.Push(log));
    }
    ASSERT_FALSE(engine->logRing.Push(log));
    engine->notifications.BeginQuantum();
    for (std::uint32_t i = 0; i < engine->notifications.Capacity(); ++i) {
        ASSERT_TRUE(engine->notifications.Push(notification));
    }
    ASSERT_FALSE(engine->notifications.Push(notification));

    EXPECT_GT(engine->logRing.QuantumBudgetDropCount(),
              published.logQuantumBudgetDropCount);
    EXPECT_GT(engine->notifications.QuantumBudgetDropCount(),
              published.notificationQuantumBudgetDropCount);

    VnSnapshot recaptured{};
    recaptured.structSize = sizeof(VnSnapshot);
    ASSERT_EQ(VN_OK, Vn_CaptureSnapshot(&recaptured));
    EXPECT_EQ(published.logQuantumBudgetDropCount,
              recaptured.logQuantumBudgetDropCount);
    EXPECT_EQ(published.notificationQuantumBudgetDropCount,
              recaptured.notificationQuantumBudgetDropCount);
    EXPECT_EQ(published.logQuantumProducedHighWater,
              recaptured.logQuantumProducedHighWater);
    EXPECT_EQ(published.notificationQuantumProducedHighWater,
              recaptured.notificationQuantumProducedHighWater);
}

// An older caller's struct stops before these fields, so the engine must not
// write them. The tail is poisoned first: anything the engine touches past the
// declared size shows up as a changed byte.
TEST(CapacityContract, QuantumBudgetFieldsAreNotWrittenForAnOlderVintage) {
    harkentest::EngineSession session(harkentest::MakeNullConfig(2, 256, 48000));
    ASSERT_EQ(VN_OK, session.InitResult());
    session.Engine()->nullBackend.Pump(1);

    constexpr std::uint8_t kPoison = 0xA5;
    const std::uint32_t olderSize = static_cast<std::uint32_t>(
        offsetof(VnSnapshot, logQuantumBudgetDropCount));
    std::vector<std::uint8_t> storage(sizeof(VnSnapshot), kPoison);
    auto* snapshot = reinterpret_cast<VnSnapshot*>(storage.data());
    snapshot->structSize = olderSize;
    ASSERT_EQ(VN_OK, Vn_CaptureSnapshot(snapshot));

    for (std::size_t i = olderSize; i < sizeof(VnSnapshot); ++i) {
        ASSERT_EQ(kPoison, storage[i])
            << "byte " << i << " past the caller's declared size was written";
    }
}

} // namespace
