#include "HeapProbe.h"
#include "Common/TestUtil.h"
#include "Common/ObjectIdTestSupport.h"
#include "DeviceBackend.h"
#include "UnitTest/AllocationProbe.h"
#include "UnitTest/VoicePoolReleaseTestAccess.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <new>
#include <thread>
#include <vector>

namespace {
using namespace heap_probe;

void Block(void* state, std::uint64_t) noexcept {
    static_cast<Window*>(state)->Visit();
}

void Process(void* state, float* const*, std::uint32_t, std::uint32_t, std::uint32_t) {
    if (harken::RenderWorkerPool::CurrentRenderThread())
        static_cast<Window*>(state)->Visit();
}

struct FakeDevice {
    harken::DeviceBackendTestState state;
    explicit FakeDevice(bool fake) {
        if (fake) harken::SetDeviceBackendTestState(&state);
    }
    ~FakeDevice() { harken::SetDeviceBackendTestState(nullptr); }
};

enum class Driver { Null, Host, Device };

void Exercise(Driver mode, unsigned workers, unsigned frames) {
    const bool fake = mode == Driver::Device;
    FakeDevice seam(fake);
    constexpr unsigned voices = 64;
    auto config = harkentest::MakeNullConfigLayout(
        voices, 256, 48000, VN_CHANNEL_LAYOUT_STEREO, VN_CHANNEL_LAYOUT_STEREO);
    config.deviceMode = fake ? VN_DEVICE_REAL : mode == Driver::Host ? VN_DEVICE_HOST : VN_DEVICE_NULL;
    config.renderWorkerCount = workers;
    config.fxSlotsPerVoice = 1;
    harkentest::EngineSession session(config);
    ASSERT_EQ(session.InitResult(), VN_OK);
    auto* engine = session.Engine();
    const std::vector<float> samples(48000, 0.25f / voices);
    const auto desc = harkentest::MonoDesc(samples, 48000);
    const auto sound = harkentest::ObjectId(51);
    ASSERT_EQ(Vn_RegisterPCM(sound, &desc), VN_OK);
    std::array<VnVoiceHandle, voices> handles{};
    auto play = harkentest::MakePlayDesc(sound);
    for (auto& h : handles) ASSERT_EQ(harkentest::PlayRaw(&play, &h), VN_OK);
    ASSERT_EQ(Vn_Update(), VN_OK);

    PlatformHook platform;
    Window window(workers);
    std::array<float, 4096> output{};
    auto pull = [&](unsigned n) {
        if (fake) return engine->device.PumpCallbackForTests(output.data(), n);
        if (mode == Driver::Host) return Vn_RenderHostOutput(output.data(), n, 2) == VN_OK;
        engine->nullBackend.Pump(1);
        std::copy_n(engine->nullBackend.LastBlock(), 512, output.begin());
        return true;
    };
    // Setup and teardown happen while no callback is in flight. The device
    // driver uses a single dedicated thread for the complete series.
    auto exercise = [&] {
        ASSERT_TRUE(pull(256));
        ASSERT_EQ(engine->voices.RenderWorkerCount(), workers);
        ASSERT_TRUE(engine->voices.DeferredRenderReady());
        engine->mixer.SetTimelineFinalizedHookForTest(&Block, &window);
        if (workers) {
            for (auto h : handles) {
                auto* ctx = engine->voices.Resolve(harkentest::RenderHandle(engine, h));
                ASSERT_NE(ctx, nullptr);
                ctx->fxSlots[0].process = &Process;
                ctx->fxSlots[0].state = &window;
            }
        }
        // Back-to-back null pulls can starve an entire worker on a busy host.
        // Pace the driver outside the render call. The source covers the
        // initial pull, 64 control pulls and 96 measured pulls at 256 frames.
        const auto paceWorkers = [&] {
            if (workers) std::this_thread::sleep_for(std::chrono::milliseconds(1));
        };
        // A timed-out job may still own the effect slots and lane records.
        // Never inspect the controls until all dispatched writes are visible.
        for (unsigned i = 0; i < 64 && !window.Ready(); ++i) {
            paceWorkers();
            ASSERT_TRUE(pull(256));
            ASSERT_TRUE(engine->voices.DeferredRenderReady());
        }
        ASSERT_TRUE(window.Open());
        const auto before = engine->mixer.BlocksRendered();
        // Keep one continuous observation window. A worker that ran controls
        // can still lose every job claim in the first 32 blocks.
        unsigned calls = 0;
        do {
            paceWorkers();
            ASSERT_TRUE(pull(frames));
            ASSERT_TRUE(std::all_of(output.begin(), output.begin() + frames * 2,
                [](float value) { return value == 0.25f; }));
            ++calls;
            if (!workers) break;
            ASSERT_TRUE(engine->voices.DeferredRenderReady());
            if (calls >= 32 && std::all_of(window.lanes.begin() + 1,
                                          window.lanes.begin() + window.count,
                                          [](const auto& lane) { return lane.work != 0; })) break;
        } while (calls < 96);
        const auto after = engine->mixer.BlocksRendered();
        EXPECT_EQ(after - before, (calls * frames + 255) / 256);
        EXPECT_EQ(window.lanes[0].work, after - before);
        std::printf("render driver=%u requested=%u calls=%u blocks=%llu..%llu samples=%u\n",
            static_cast<unsigned>(mode), frames, calls, static_cast<unsigned long long>(before),
            static_cast<unsigned long long>(after), frames * calls * 2);
    };
    if (fake) {
        std::thread callback(exercise);
        callback.join();
        EXPECT_NE(window.lanes[0].thread, std::this_thread::get_id());
        EXPECT_GT(seam.state.callbackAttemptWhileOpenCount, 0u);
    } else exercise();
    engine->mixer.SetTimelineFinalizedHookForTest(nullptr, nullptr);
    if (workers) {
        using Access = harken::detail::VoicePoolReleaseTestAccess;
        std::array<std::thread::id, 4> ids{};
        for (unsigned i = 0; i < workers; ++i)
            ids[i] = Access::WorkerThread(engine->voices, i);
        Access::JoinWorkers(engine->voices);
        for (unsigned i = 0; i < workers; ++i) {
            EXPECT_EQ(Access::WorkerThread(engine->voices, i), std::thread::id{});
            window.Joined(i + 1, ids[i]);
        }
    }
    const bool clean = window.Close();
    window.Print(::testing::UnitTest::GetInstance()->current_test_info()->name());
    EXPECT_TRUE(clean);
}

TEST(HeapIntercept, NullSerial) { Exercise(Driver::Null, 0, 256); }
TEST(HeapIntercept, NullWorkers) { Exercise(Driver::Null, 4, 256); }
TEST(HeapIntercept, DeviceCallback) { Exercise(Driver::Device, 0, 256); }
TEST(HeapIntercept, HostPulls) {
    for (unsigned frames : {1u, 255u, 256u, 257u, 480u, 1024u, 2048u}) {
        SCOPED_TRACE(frames);
        Exercise(Driver::Host, 0, frames);
    }
}

TEST(HeapIntercept, RejectsMissingWorkOrControlsAndIgnoresUntaggedTraffic) {
    PlatformHook platform;
    Window missing(1);
    {
        harken::memguard::AudioThreadScope audio;
        missing.Visit();
    }
    EXPECT_FALSE(missing.Open());
    Window empty(0);
    {
        harken::memguard::AudioThreadScope audio;
        empty.Visit();
        ASSERT_TRUE(empty.Open());
    }
    EXPECT_FALSE(empty.Close());
    Window measured(0);
    {
        harken::memguard::AudioThreadScope audio;
        measured.Visit();
        ASSERT_TRUE(measured.Open());
    }
    ::operator delete(::operator new(33));
    {
        harken::memguard::AudioThreadScope audio;
        measured.Visit();
    }
    EXPECT_TRUE(measured.Close());
}

TEST(HeapIntercept, DirectHeapTrafficIsNotHiddenByCppDeduplication) {
    if (!kExpectCHeap) GTEST_SKIP() << "C heap not covered on this build";
    PlatformHook platform;
    Window window(0);
    {
        harken::memguard::AudioThreadScope audio;
        window.Visit();
        ASSERT_TRUE(window.Open());
        window.Visit();
        auto* volatile allocate = &std::malloc;
        auto* volatile resize = &std::realloc;
        auto* volatile release = &std::free;
        void* p = allocate(29);
        void* q = resize(p, 71);
        release(q ? q : p);
    }
    EXPECT_FALSE(window.Close());
    const auto& lane = window.lanes[0];
    ASSERT_EQ(lane.hits, 3u);
    EXPECT_EQ(lane.events[lane.size - 3].type, Type::Malloc);
    EXPECT_EQ(lane.events[lane.size - 2].type, Type::Realloc);
    EXPECT_EQ(lane.events[lane.size - 1].type, Type::Free);
    window.Print("direct_heap");
}

TEST(HeapIntercept, IndependentDeleteInsideTlsFilterRemainsVisible) {
    PlatformHook platform;
    Window window(0);
    harken::memguard::AudioThreadScope audio;
    window.Visit();
    ASSERT_TRUE(window.Open());
    window.Visit();
    // The filter frees an unrelated object. Only the allocator's own
    // malloc/free should be suppressed by C++ event de-duplication.
    allocation_probe::countContext = ::operator new(23);
    allocation_probe::countIf = [](void* p) noexcept { ::operator delete(p); return false; };
    allocation_probe::enabled = true;
    ::operator delete(::operator new(31));
    allocation_probe::enabled = false;
    allocation_probe::countIf = nullptr;
    allocation_probe::countContext = nullptr;
    EXPECT_FALSE(window.Close());
    EXPECT_EQ(window.lanes[0].hits, 4u);
}

TEST(HeapIntercept, TaggedTrafficFailsTheWindowAndPreservesTlsInjection) {
    PlatformHook platform;
    Window window(0);
    bool failed = false;
    {
        harken::memguard::AudioThreadScope audio;
        window.Visit();
        ASSERT_TRUE(window.Open());
        window.Visit();
        allocation_probe::count = allocation_probe::bytes = 0;
        allocation_probe::enabled = true;
        allocation_probe::failAt = 1;
        try { ::operator delete(::operator new(27)); }
        catch (const std::bad_alloc&) { failed = true; }
        ::operator delete[](::operator new[](31, std::align_val_t{64}), std::align_val_t{64});
        allocation_probe::enabled = false;
    }
    EXPECT_FALSE(window.Close());
    EXPECT_TRUE(failed);
    EXPECT_EQ(allocation_probe::count, 2u);
    EXPECT_EQ(allocation_probe::bytes, 58u);
    EXPECT_EQ(window.lanes[0].hits, 3u);
    window.Print("injected");
}
} // namespace
