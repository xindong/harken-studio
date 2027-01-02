#include <harken/Harken.h>
#include <harken/HarkenDevelopment.h>

#include "MonitorCaptureHubTestHooks.h"
#include "MonitorCaptureHub.h"
#include "Common/TestUtil.h"
#include "AllocationProbe.h"

#include <gtest/gtest.h>

#include <array>
#include <atomic>
#include <chrono>
#include <thread>
#include <vector>

namespace {

VnMonitorSessionDesc MakeSessionDesc() {
    VnMonitorSessionDesc desc{};
    desc.structSize = sizeof(desc);
    desc.requestedStreamKindMask = VN_MONITOR_STREAM_STATE;
    desc.requestedPermissionMask = VN_MONITOR_PERM_OBSERVE_STATE;
    desc.consumerQueueBytes = 4096;
    return desc;
}

struct PollArgs {
    std::array<unsigned char, 64> buffer{};
    VnMonitorPollDesc desc{};
    VnMonitorPollResult result{};

    PollArgs() {
        desc.structSize = sizeof(desc);
        desc.buffer = buffer.data();
        desc.bufferBytes = buffer.size();
        result.structSize = sizeof(result);
    }
};

void WaitPollEntered(std::uint32_t count) {
    const auto start = std::chrono::steady_clock::now();
    while (harken::monitor::PollEnteredForTests() < count &&
           std::chrono::steady_clock::now() - start <
               std::chrono::seconds(2)) {
        std::this_thread::yield();
    }
}

} // namespace

TEST(MonitorHubSession, NoEngineReturnsNotInitialized) {
    VnMonitorCapabilities caps{};
    caps.structSize = sizeof(caps);
    EXPECT_EQ(VN_NOT_INITIALIZED, Vn_MonitorGetCapabilities(&caps));
    VnMonitorSessionHandle handle = 1;
    VnMonitorSessionDesc desc = MakeSessionDesc();
    EXPECT_EQ(VN_NOT_INITIALIZED, Vn_MonitorOpenSession(&desc, &handle));
}

TEST(MonitorHubSession, CaptureResourcesStartWithFirstConsumer) {
    harkentest::EngineSession engine(harkentest::MakeNullConfig());
    ASSERT_EQ(VN_OK, engine.InitResult());
    EXPECT_FALSE(harken::monitor::DrainRunningForTests());
    EXPECT_FALSE(harken::monitor::CaptureResourcesAllocatedForTests());
    ASSERT_EQ(VN_OK, Vn_Update());
    EXPECT_FALSE(harken::monitor::CaptureResourcesAllocatedForTests());
    VnMonitorSessionDesc desc = MakeSessionDesc();
    VnMonitorSessionHandle session = 0;
    ASSERT_EQ(VN_OK, Vn_MonitorOpenSession(&desc, &session));
    EXPECT_TRUE(harken::monitor::DrainRunningForTests());
    EXPECT_TRUE(harken::monitor::CaptureResourcesAllocatedForTests());
    EXPECT_EQ(0u, harken::monitor::InternalQueuedCountForTests(0));
    EXPECT_EQ(0u, harken::monitor::InternalQueuedCountForTests(1));
    ASSERT_EQ(VN_OK, Vn_MonitorCloseSession(session));
    ASSERT_EQ(VN_OK, Vn_Term());
    EXPECT_FALSE(harken::monitor::DrainRunningForTests());
    EXPECT_FALSE(harken::monitor::CaptureResourcesAllocatedForTests());
}

TEST(MonitorHubSession, RemotePermissionsDoNotRestrictLocalConsumer) {
    harkentest::EngineSession engine(harkentest::MakeNullConfig());
    ASSERT_EQ(VN_OK, engine.InitResult());
    VnMonitorSessionDesc desc = MakeSessionDesc();
    desc.requestedPermissionMask |= VN_MONITOR_PERM_CAPTURE_CONTROL;
    VnMonitorSessionHandle remote = 0;
    VnMonitorSessionHandle local = 0;
    ASSERT_EQ(VN_OK, harken::monitor::OpenRemoteSession(
                         &desc, VN_MONITOR_PERM_OBSERVE_STATE, 42, &remote));
    ASSERT_EQ(VN_OK, Vn_MonitorOpenSession(&desc, &local));
    VnMonitorCaptureControlStatus lease{};
    lease.structSize = sizeof(lease);
    EXPECT_EQ(VN_MONITOR_PERMISSION_DENIED,
              Vn_MonitorAcquireCaptureControl(remote, &lease));
    ASSERT_EQ(VN_OK, Vn_MonitorAcquireCaptureControl(local, &lease));
    const std::uint64_t generation = lease.leaseGeneration;
    ASSERT_EQ(VN_OK, Vn_MonitorCloseSession(remote));
    ASSERT_EQ(VN_OK, Vn_MonitorGetCaptureControlStatus(local, &lease));
    EXPECT_EQ(generation, lease.leaseGeneration);
    EXPECT_EQ(1u, lease.held);
    EXPECT_EQ(VN_OK, Vn_MonitorCloseSession(local));
}

TEST(MonitorHubSession, TypedLocalRawPermissionRequiresBothRequestAndAllowedStream) {
    harkentest::EngineSession engine(harkentest::MakeNullConfig());
    ASSERT_EQ(VN_OK, engine.InitResult());
    struct PrincipalScope {
        ~PrincipalScope() { harken::monitor::ClearHostPrincipalForTests(); }
    } principal;
    for (unsigned mode = 0; mode != 4; ++mode) {
        SCOPED_TRACE(mode);
        harken::monitor::SetHostPrincipalForTests(true, VN_MONITOR_STREAM_EVENT |
            (mode == 1 ? 0u : VN_MONITOR_STREAM_OPTIONAL_AUDIO));
        VnMonitorSessionDescV2 desc{};
        desc.structSize = sizeof(desc);
        desc.requestedExecutionFactVersion = 1;
        desc.requestedStreamKindMask = VN_MONITOR_STREAM_EVENT |
            (mode == 3 ? 0u : VN_MONITOR_STREAM_OPTIONAL_AUDIO);
        desc.requestedPermissionMask = VN_MONITOR_PERM_OBSERVE_EVENTS |
            (mode == 2 ? 0u : VN_MONITOR_PERM_RAW_AUDIO);
        desc.requestRawAudio = 1;
        VnMonitorSessionHandle handle = 0;
        ASSERT_EQ(VN_OK, Vn_MonitorOpenSession(reinterpret_cast<const VnMonitorSessionDesc*>(&desc), &handle));
        VnMonitorSubscriptionStatusV2 status{};
        status.structSize = sizeof(status);
        ASSERT_EQ(VN_OK, Vn_MonitorGetSubscriptionStatus(handle,
            reinterpret_cast<VnMonitorSubscriptionStatus*>(&status)));
        EXPECT_EQ(mode == 0 ? VN_MONITOR_PERM_RAW_AUDIO : 0u, status.acceptedPermissionMask & VN_MONITOR_PERM_RAW_AUDIO);
        EXPECT_EQ(mode == 0 ? VN_MONITOR_STREAM_OPTIONAL_AUDIO : 0u,
            status.resolvedStreamKindMask & VN_MONITOR_STREAM_OPTIONAL_AUDIO);
        EXPECT_EQ(0u, status.unsupportedPermissionMask & VN_MONITOR_PERM_RAW_AUDIO);
        EXPECT_EQ(mode == 1 || mode == 3 ? VN_MONITOR_PERM_RAW_AUDIO : 0u,
            status.deniedPermissionMask & VN_MONITOR_PERM_RAW_AUDIO);
        EXPECT_EQ(mode == 0 ? 2u : 3u, status.rawAudioDecision);
        EXPECT_EQ(VN_OK, Vn_MonitorCloseSession(handle));
    }
    harken::monitor::ClearHostPrincipalForTests();
    auto legacy = MakeSessionDesc();
    legacy.requestedStreamKindMask = VN_MONITOR_STREAM_OPTIONAL_AUDIO;
    legacy.requestedPermissionMask = VN_MONITOR_PERM_RAW_AUDIO;
    legacy.requestRawAudio = 1;
    VnMonitorSessionHandle handle = 0;
    ASSERT_EQ(VN_OK, Vn_MonitorOpenSession(&legacy, &handle));
    VnMonitorSubscriptionStatus status{};
    status.structSize = sizeof(status);
    ASSERT_EQ(VN_OK, Vn_MonitorGetSubscriptionStatus(handle, &status));
    EXPECT_EQ(0u, status.acceptedPermissionMask & VN_MONITOR_PERM_RAW_AUDIO);
    EXPECT_EQ(VN_MONITOR_PERM_RAW_AUDIO, status.unsupportedPermissionMask & VN_MONITOR_PERM_RAW_AUDIO);
    EXPECT_EQ(3u, status.rawAudioDecision);
    EXPECT_EQ(VN_OK, Vn_MonitorCloseSession(handle));
}

TEST(MonitorHubSession, FailedFirstCaptureAllocationReleasesResourcesAndAllowsRetry) {
    harkentest::EngineSession engine(harkentest::MakeNullConfig());
    ASSERT_EQ(VN_OK, engine.InitResult());
    VnMonitorSessionDesc desc = MakeSessionDesc();
    VnMonitorSessionHandle session = 0;
    harken::monitor::SetFailCaptureResourcesForTests(true);
    EXPECT_EQ(VN_MONITOR_BUDGET_EXCEEDED, Vn_MonitorOpenSession(&desc, &session));
    EXPECT_EQ(0u, session);
    EXPECT_FALSE(harken::monitor::DrainRunningForTests());
    EXPECT_FALSE(harken::monitor::CaptureResourcesAllocatedForTests());
    EXPECT_EQ(0u, harken::monitor::ProducerRingCapacityForTests());
    ASSERT_EQ(VN_OK, Vn_Update());
    ASSERT_EQ(VN_OK, Vn_MonitorOpenSession(&desc, &session));
    EXPECT_TRUE(harken::monitor::DrainRunningForTests());
    EXPECT_TRUE(harken::monitor::CaptureResourcesAllocatedForTests());
    EXPECT_EQ(VN_OK, Vn_MonitorCloseSession(session));
}

TEST(MonitorHubSession, OpenPollZeroClose) {
    harkentest::EngineSession engine(harkentest::MakeNullConfig());
    ASSERT_EQ(VN_OK, engine.InitResult());
    VnMonitorCapabilities caps{};
    caps.structSize = sizeof(caps);
    EXPECT_EQ(VN_OK, Vn_MonitorGetCapabilities(&caps));
    EXPECT_EQ((1u << 0) | (1u << 1) | (1u << 2) | (1u << 3) | (1u << 4) |
                  (1u << 5) | (1u << 6) | (1u << 7) | (1u << 8) | (1u << 9) |
                  (1u << 10) | (1u << 11) | (1u << 12) | (1u << 13) |
                  (1u << 14) | (1u << 15) | (1u << 16) | (1u << 17) |
                  (1u << 18),
              caps.monitorImplemented);
    EXPECT_EQ(VN_MONITOR_HARD_PROCESS_SESSION_SLOTS,
              caps.resolvedProcessSessionSlots);
    EXPECT_EQ(VN_MONITOR_HARD_PROCESS_QUEUE_BYTES,
              caps.resolvedProcessQueueBytes);

    VnMonitorCapabilities dirtyCaps = caps;
    dirtyCaps.reserved0 = 1;
    EXPECT_EQ(VN_INVALID_ARG, Vn_MonitorGetCapabilities(&dirtyCaps));

    VnMonitorSessionDesc desc = MakeSessionDesc();
    desc.requestedPermissionMask =
        VN_MONITOR_PERM_OBSERVE_STATE;
    VnMonitorSessionHandle handle = 0;
    EXPECT_EQ(VN_OK, Vn_MonitorOpenSession(&desc, &handle));
    EXPECT_NE(0u, handle);

    VnMonitorSessionDesc dirtyDesc = MakeSessionDesc();
    dirtyDesc.reserved0 = 1;
    VnMonitorSessionHandle dirtyHandle = 0;
    EXPECT_EQ(VN_INVALID_ARG, Vn_MonitorOpenSession(&dirtyDesc, &dirtyHandle));

    VnMonitorSubscriptionStatus status{};
    status.structSize = sizeof(status);
    EXPECT_EQ(VN_OK, Vn_MonitorGetSubscriptionStatus(handle, &status));
    EXPECT_NE(0u, status.monitorSessionEpoch);
    EXPECT_EQ(VN_MONITOR_PERM_OBSERVE_STATE, status.acceptedPermissionMask);
    EXPECT_EQ(0u, status.unsupportedPermissionMask);
    EXPECT_EQ(0u, status.deniedPermissionMask);
    EXPECT_EQ(0u, status.rawAudioDecision);
    EXPECT_EQ(0u, status.symbolsDecision);

    PollArgs dirtyPoll;
    dirtyPoll.desc.reserved0 = 1;
    EXPECT_EQ(VN_INVALID_ARG,
              Vn_MonitorPoll(handle, &dirtyPoll.desc, &dirtyPoll.result));

    PollArgs poll;
    EXPECT_EQ(VN_OK, Vn_MonitorPoll(handle, &poll.desc, &poll.result));
    EXPECT_EQ(0u, poll.result.recordsWritten);
    EXPECT_EQ(0u, poll.result.recordsRemaining);
    EXPECT_EQ(0u, poll.result.bytesWritten);

    uint32_t required = 99;
    EXPECT_EQ(VN_OK, Vn_MonitorGetConsumerStatus(handle, nullptr, 0, &required));
    EXPECT_EQ(0u, required);

    EXPECT_EQ(VN_OK, Vn_MonitorCloseSession(handle));
    EXPECT_EQ(VN_MONITOR_STALE_SESSION, Vn_MonitorCloseSession(handle));
    EXPECT_EQ(VN_MONITOR_STALE_SESSION,
              Vn_MonitorPoll(handle, &poll.desc, &poll.result));
    EXPECT_EQ(VN_MONITOR_STALE_SESSION,
              Vn_MonitorGetSubscriptionStatus(handle, &status));
}

TEST(MonitorHubSession, PollDeliversQueuedRecordsWhenAllocationFails) {
    harkentest::EngineSession engine(harkentest::MakeNullConfig());
    ASSERT_EQ(VN_OK, engine.InitResult());
    auto desc = MakeSessionDesc();
    desc.requestedStreamKindMask = VN_MONITOR_STREAM_TIME_SERIES;
    desc.requestedPermissionMask = VN_MONITOR_PERM_OBSERVE_MEASUREMENTS;
    VnMonitorSessionHandle handle = 0;
    ASSERT_EQ(VN_OK, Vn_MonitorOpenSession(&desc, &handle));
    harken::monitor::StopDrainForTests();
    ASSERT_TRUE(harken::monitor::PublishSyntheticTimeSeriesForTests(2));
    harken::monitor::DrainOnceForTests();
    std::array<unsigned char, 4096> buffer{};
    PollArgs poll;
    poll.desc.buffer = buffer.data();
    poll.desc.bufferBytes = harken::monitor::PackedTimeSeriesBytesForTests();

    const auto allocationCount = allocation_probe::count;
    allocation_probe::failAt = allocationCount + 1;
    allocation_probe::enabled = true;
    VnResult result = VN_IN_USE;
    bool threw = false;
    try { result = Vn_MonitorPoll(handle, &poll.desc, &poll.result); }
    catch (const std::bad_alloc&) { threw = true; }
    allocation_probe::enabled = false;
    allocation_probe::failAt = 0;
    EXPECT_FALSE(threw);
    EXPECT_EQ(allocationCount, allocation_probe::count);
    EXPECT_EQ(VN_OK, result);
    EXPECT_EQ(1u, poll.result.recordsWritten);
    EXPECT_EQ(1u, poll.result.recordsRemaining);
    EXPECT_EQ(poll.desc.bufferBytes, poll.result.bytesWritten);
    EXPECT_EQ(poll.desc.bufferBytes, poll.result.nextRecordBytes);
    const auto sequence = poll.result.lastDeliverySequence;
    EXPECT_EQ(VN_OK, Vn_MonitorPoll(handle, &poll.desc, &poll.result));
    if (!threw) {
        EXPECT_EQ(1u, poll.result.recordsWritten);
        EXPECT_EQ(0u, poll.result.recordsRemaining);
        EXPECT_GT(poll.result.firstDeliverySequence, sequence);
    }
    EXPECT_EQ(VN_OK, Vn_MonitorCloseSession(handle));
}

TEST(MonitorHubSession, ConcurrentPollRejected) {
    harkentest::EngineSession engine(harkentest::MakeNullConfig());
    ASSERT_EQ(VN_OK, engine.InitResult());
    VnMonitorSessionDesc desc = MakeSessionDesc();
    VnMonitorSessionHandle handle = 0;
    ASSERT_EQ(VN_OK, Vn_MonitorOpenSession(&desc, &handle));

    harken::monitor::ResetPollEnteredForTests();
    harken::monitor::SetPollStallForTests(true);
    std::atomic<VnResult> firstResult{VN_OK};
    std::thread first([&]() {
        PollArgs poll;
        firstResult.store(Vn_MonitorPoll(handle, &poll.desc, &poll.result));
    });
    WaitPollEntered(1);
    PollArgs poll;
    EXPECT_EQ(VN_MONITOR_CONCURRENT_POLL,
              Vn_MonitorPoll(handle, &poll.desc, &poll.result));
    harken::monitor::SetPollStallForTests(false);
    first.join();
    EXPECT_EQ(VN_OK, firstResult.load());
    EXPECT_EQ(VN_OK, Vn_MonitorCloseSession(handle));
}

TEST(MonitorHubSession, ControlApiWrongThread) {
    harkentest::EngineSession engine(harkentest::MakeNullConfig());
    ASSERT_EQ(VN_OK, engine.InitResult());
    std::atomic<VnResult> result{VN_OK};
    std::thread worker([&]() {
        VnMonitorCapabilities caps{};
        caps.structSize = sizeof(caps);
        result.store(Vn_MonitorGetCapabilities(&caps));
    });
    worker.join();
    EXPECT_EQ(VN_MONITOR_WRONG_THREAD, result.load());
}

TEST(MonitorHubSession, CloseWhilePollInFlightChargesCapabilities) {
    harkentest::EngineSession engine(harkentest::MakeNullConfig());
    ASSERT_EQ(VN_OK, engine.InitResult());
    VnMonitorSessionDesc desc = MakeSessionDesc();
    VnMonitorSessionHandle handle = 0;
    ASSERT_EQ(VN_OK, Vn_MonitorOpenSession(&desc, &handle));

    VnMonitorCapabilities before{};
    before.structSize = sizeof(before);
    ASSERT_EQ(VN_OK, Vn_MonitorGetCapabilities(&before));
    EXPECT_EQ(VN_MONITOR_HARD_PROCESS_SESSION_SLOTS,
              before.resolvedProcessSessionSlots);
    EXPECT_EQ(VN_MONITOR_HARD_PROCESS_QUEUE_BYTES,
              before.resolvedProcessQueueBytes);

    harken::monitor::ResetPollEnteredForTests();
    harken::monitor::SetPollStallForTests(true);
    std::atomic<VnResult> pollResult{VN_OK};
    std::thread poller([&]() {
        PollArgs poll;
        pollResult.store(Vn_MonitorPoll(handle, &poll.desc, &poll.result));
    });
    WaitPollEntered(1);

    const auto allocationCount = allocation_probe::count;
    allocation_probe::failAt = allocationCount + 1;
    allocation_probe::enabled = true;
    VnResult closeResult = VN_IN_USE;
    bool closeThrew = false;
    try { closeResult = Vn_MonitorCloseSession(handle); }
    catch (const std::bad_alloc&) { closeThrew = true; }
    allocation_probe::enabled = false;
    allocation_probe::failAt = 0;
    EXPECT_FALSE(closeThrew);
    EXPECT_EQ(allocationCount, allocation_probe::count);
    EXPECT_EQ(VN_OK, closeResult);
    if (closeThrew) EXPECT_EQ(VN_OK, Vn_MonitorCloseSession(handle));
    EXPECT_EQ(VN_MONITOR_STALE_SESSION, Vn_MonitorCloseSession(handle));
    PollArgs stale;
    EXPECT_EQ(VN_MONITOR_STALE_SESSION,
              Vn_MonitorPoll(handle, &stale.desc, &stale.result));

    VnMonitorCapabilities during{};
    during.structSize = sizeof(during);
    ASSERT_EQ(VN_OK, Vn_MonitorGetCapabilities(&during));
    EXPECT_EQ(during.hardProcessSessionSlots, VN_MONITOR_HARD_PROCESS_SESSION_SLOTS);
    EXPECT_EQ(during.hardProcessQueueBytes, VN_MONITOR_HARD_PROCESS_QUEUE_BYTES);
    EXPECT_EQ(VN_MONITOR_HARD_PROCESS_SESSION_SLOTS,
              during.resolvedProcessSessionSlots);
    EXPECT_EQ(VN_MONITOR_HARD_PROCESS_QUEUE_BYTES,
              during.resolvedProcessQueueBytes);

    harken::monitor::SetPollStallForTests(false);
    poller.join();
    EXPECT_EQ(VN_OK, pollResult.load());

    VnMonitorCapabilities after{};
    after.structSize = sizeof(after);
    ASSERT_EQ(VN_OK, Vn_MonitorGetCapabilities(&after));
    EXPECT_EQ(after.resolvedProcessSessionSlots, after.hardProcessSessionSlots);
    EXPECT_EQ(after.resolvedProcessQueueBytes, after.hardProcessQueueBytes);
}

TEST(MonitorHubSession, SessionRetirementCap) {
    harkentest::EngineSession engine(harkentest::MakeNullConfig());
    ASSERT_EQ(VN_OK, engine.InitResult());
    VnMonitorSessionDesc desc = MakeSessionDesc();
    VnMonitorSessionHandle first = 0;
    VnMonitorSessionHandle second = 0;
    ASSERT_EQ(VN_OK, Vn_MonitorOpenSession(&desc, &first));
    ASSERT_EQ(VN_OK, Vn_MonitorOpenSession(&desc, &second));

    harken::monitor::ResetPollEnteredForTests();
    harken::monitor::SetPollStallForTests(true);
    std::vector<std::thread> polls;
    std::atomic<int> finished{0};
    for (VnMonitorSessionHandle handle : {first, second}) {
        polls.emplace_back([handle, &finished]() {
            PollArgs poll;
            (void)Vn_MonitorPoll(handle, &poll.desc, &poll.result);
            finished.fetch_add(1);
        });
    }
    WaitPollEntered(2);

    EXPECT_EQ(VN_OK, Vn_Term());
    PollArgs afterTermPoll;
    const VnResult afterTerm =
        Vn_MonitorPoll(first, &afterTermPoll.desc, &afterTermPoll.result);
    EXPECT_TRUE(afterTerm == VN_NOT_INITIALIZED ||
                afterTerm == VN_MONITOR_STALE_SESSION);

    VnMonitorCapabilities caps{};
    caps.structSize = sizeof(caps);
    EXPECT_EQ(VN_NOT_INITIALIZED, Vn_MonitorGetCapabilities(&caps));

    const VnConfig config = harkentest::MakeNullConfig();
    EXPECT_EQ(VN_OK, Vn_Init(&config));
    VnMonitorSessionHandle duringRetired = 0;
    EXPECT_EQ(VN_OK, Vn_MonitorOpenSession(&desc, &duringRetired));
    EXPECT_NE(0u, duringRetired);
    EXPECT_EQ(VN_OK, Vn_MonitorCloseSession(duringRetired));
    EXPECT_EQ(VN_OK, Vn_Term());

    harken::monitor::SetPollStallForTests(false);
    for (auto& thread : polls) {
        thread.join();
    }
    EXPECT_EQ(2, finished.load());
    EXPECT_EQ(VN_OK, Vn_Init(&config));
    VnMonitorSessionHandle restored = 0;
    EXPECT_EQ(VN_OK, Vn_MonitorOpenSession(&desc, &restored));
    EXPECT_NE(0u, restored);
    EXPECT_EQ(VN_OK, Vn_MonitorCloseSession(restored));
}

TEST(MonitorHubSession, PollAcrossTermRetirement) {
    const auto config = harkentest::MakeNullConfig();
    harkentest::EngineSession engine(config);
    ASSERT_EQ(VN_OK, engine.InitResult());
    auto desc = MakeSessionDesc();
    desc.requestedStreamKindMask = VN_MONITOR_STREAM_TIME_SERIES;
    desc.requestedPermissionMask = VN_MONITOR_PERM_OBSERVE_MEASUREMENTS;
    VnMonitorSessionHandle oldHandle = 0;
    ASSERT_EQ(VN_OK, Vn_MonitorOpenSession(&desc, &oldHandle));
    harken::monitor::StopDrainForTests();
    ASSERT_TRUE(harken::monitor::PublishSyntheticTimeSeriesForTests(2));
    harken::monitor::DrainOnceForTests();

    std::array<unsigned char, 4096> oldBytes{};
    PollArgs oldPoll;
    oldPoll.desc.buffer = oldBytes.data();
    oldPoll.desc.bufferBytes = oldBytes.size();
    VnResult status = VN_IN_USE;
    VnMonitorSessionHandle fresh = 0;
    {
        // Unblock before joining, including on a fatal assertion.
        std::jthread poller;
        struct ResumePoll {
            ~ResumePoll() { harken::monitor::SetPollStallForTests(false); }
        } resume;
        harken::monitor::ResetPollEnteredForTests();
        harken::monitor::SetPollStallForTests(true);
        poller = std::jthread([&] {
            status = Vn_MonitorPoll(oldHandle, &oldPoll.desc, &oldPoll.result);
        });
        WaitPollEntered(1);
        ASSERT_EQ(1u, harken::monitor::PollEnteredForTests());
        ASSERT_EQ(VN_OK, Vn_Term());
        PollArgs stale;
        EXPECT_EQ(VN_NOT_INITIALIZED, Vn_MonitorPoll(oldHandle, &stale.desc, &stale.result));
        ASSERT_EQ(VN_OK, Vn_Init(&config));
        ASSERT_EQ(VN_OK, Vn_MonitorOpenSession(&desc, &fresh));
        ASSERT_NE(oldHandle, fresh);
        harken::monitor::StopDrainForTests();
        ASSERT_TRUE(harken::monitor::PublishSyntheticTimeSeriesForTests(1));
        harken::monitor::DrainOnceForTests();
    }

    // The retired poll must drain exactly the old pair, leaving the new record untouched.
    ASSERT_EQ(VN_OK, status);
    EXPECT_EQ(2u, oldPoll.result.recordsWritten);
    EXPECT_EQ(0u, oldPoll.result.recordsRemaining);
    EXPECT_EQ(2u * harken::monitor::PackedTimeSeriesBytesForTests(), oldPoll.result.bytesWritten);
    EXPECT_EQ(oldPoll.result.firstDeliverySequence + 1, oldPoll.result.lastDeliverySequence);
    PollArgs current;
    current.desc.buffer = oldBytes.data();
    current.desc.bufferBytes = oldBytes.size();
    EXPECT_EQ(VN_MONITOR_STALE_SESSION, Vn_MonitorPoll(oldHandle, &current.desc, &current.result));
    ASSERT_EQ(VN_OK, Vn_MonitorPoll(fresh, &current.desc, &current.result));
    EXPECT_EQ(1u, current.result.recordsWritten);
    EXPECT_EQ(0u, current.result.recordsRemaining);
    EXPECT_EQ(harken::monitor::PackedTimeSeriesBytesForTests(), current.result.bytesWritten);
    EXPECT_EQ(VN_OK, Vn_MonitorCloseSession(fresh));
}
