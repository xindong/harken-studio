#include "Common/ObjectIdTestSupport.h"
#include "Common/TestUtil.h"
#include "UnitTest/AllocationProbe.h"
#include "schedule/TimelineWorker.h"
#include "harken/core/AllocGuard.h"

#include <new>
#include "harken/core/FloatMode.h"
#include <harken/Harken.h>
#include <harken/HarkenDevelopment.h>

#include <gtest/gtest.h>

#if defined(_M_ARM64) || defined(__aarch64__)
#define HARKEN_TEST_ARM64 1
#elif defined(_M_IX86) || defined(_M_X64) || defined(__i386__) ||            \
    defined(__x86_64__)
#define HARKEN_TEST_X86 1
#include <pmmintrin.h>
#include <xmmintrin.h>
#endif

#include <atomic>
#include <cstdint>
#include <thread>
#include <vector>

namespace {

using harkentest::EngineSession;
using harkentest::MakePlayDesc;
using harkentest::MonoDesc;

constexpr std::uint32_t kBlock = 256;
constexpr std::uint32_t kRate = 48000;
constexpr std::uint32_t kChannels = 2;
constexpr std::uint32_t kBlocks = 16;
constexpr std::uint32_t kTotalFrames = kBlock * kBlocks;

VnConfig HostConfig() {
    VnConfig config = harkentest::MakeNullConfigLayout(
        0, kBlock, kRate, VN_CHANNEL_LAYOUT_STEREO, VN_CHANNEL_LAYOUT_STEREO);
    config.deviceMode = VN_DEVICE_HOST;
    return config;
}

void PlaySine() {
    const std::vector<float> sine =
        harkentest::MakeSine(kTotalFrames * 2, 440.0, kRate, 0.5f);
    const VnPCMDesc pcm = MonoDesc(sine, kRate);
    ASSERT_EQ(VN_OK, Vn_RegisterPCM(harkentest::ObjectId(1), &pcm));
    const VnPlayDesc play = MakePlayDesc(harkentest::ObjectId(1));
    VnVoiceHandle handle = 0;
    ASSERT_EQ(VN_OK, harkentest::PlayRaw(&play, &handle));
}

std::vector<float> RenderBlockReference() {
    std::vector<float> reference;
    EngineSession session(harkentest::MakeNullConfigLayout(
        0, kBlock, kRate, VN_CHANNEL_LAYOUT_STEREO, VN_CHANNEL_LAYOUT_STEREO));
    EXPECT_EQ(VN_OK, session.InitResult());
    if (session.InitResult() != VN_OK) {
        return reference;
    }
    PlaySine();
    auto& backend = session.Engine()->nullBackend;
    for (std::uint32_t block = 0; block < kBlocks; ++block) {
        backend.Pump(1);
        const float* samples = backend.LastBlock();
        reference.insert(reference.end(), samples,
                         samples + kBlock * kChannels);
    }
    return reference;
}

bool AllSilent(const std::vector<float>& buffer) {
    for (const float sample : buffer) {
        if (sample != 0.0f) {
            return false;
        }
    }
    return true;
}

TEST(HostRender, SegmentedPullsDeliverTheBlockRenderedStream) {
    const std::vector<float> reference = RenderBlockReference();
    ASSERT_EQ(static_cast<std::size_t>(kTotalFrames) * kChannels,
              reference.size());
    ASSERT_FALSE(AllSilent(reference));

    const std::vector<std::vector<std::uint32_t>> patterns = {
        {kBlock},
        {1024},
        {1},
        {100, 700, 3, 512, 255, 257},
        {kTotalFrames},
    };
    for (const auto& pattern : patterns) {
        SCOPED_TRACE(testing::Message() << "first segment " << pattern[0]
                                        << " of " << pattern.size());
        EngineSession session(HostConfig());
        ASSERT_EQ(VN_OK, session.InitResult());
        ASSERT_NO_FATAL_FAILURE(PlaySine());
        std::vector<float> pulled(reference.size(), 9.0f);
        std::uint32_t done = 0;
        std::size_t step = 0;
        while (done < kTotalFrames) {
            std::uint32_t frames = pattern[step++ % pattern.size()];
            if (frames > kTotalFrames - done) {
                frames = kTotalFrames - done;
            }
            ASSERT_EQ(VN_OK,
                      Vn_RenderHostOutput(
                          pulled.data() +
                              static_cast<std::size_t>(done) * kChannels,
                          frames, kChannels));
            done += frames;
        }
        EXPECT_EQ(reference, pulled);
        EXPECT_EQ(0u, harken::memguard::HitCount());
    }
}

TEST(HostRender, InitRequiresExplicitFormatAndNoRenderWorkers) {
    VnConfig noRate = HostConfig();
    noRate.sampleRate = 0;
    VnConfig noLayout = HostConfig();
    noLayout.deviceChannelLayout = VN_CHANNEL_LAYOUT_DEFAULT;
    VnConfig workers = HostConfig();
    workers.renderWorkerCount = 1;
    for (const VnConfig& config : {noRate, noLayout, workers}) {
        EXPECT_EQ(VN_INVALID_CONFIG, Vn_Init(&config));
        EXPECT_EQ(VN_NOT_INITIALIZED, Vn_Term());
    }
}

TEST(HostRender, QueryReportsTheSessionFormat) {
    VnHostOutputFormatV1 format{};
    format.structSize = sizeof(format);
    EXPECT_EQ(VN_NOT_INITIALIZED, Vn_QueryHostOutputFormat(&format));
    {
        EngineSession session(harkentest::MakeNullConfig(0, kBlock, kRate));
        ASSERT_EQ(VN_OK, session.InitResult());
        EXPECT_EQ(VN_INVALID_CONFIG, Vn_QueryHostOutputFormat(&format));
    }
    EngineSession session(HostConfig());
    ASSERT_EQ(VN_OK, session.InitResult());
    EXPECT_EQ(VN_INVALID_ARG, Vn_QueryHostOutputFormat(nullptr));
    VnHostOutputFormatV1 small{};
    small.structSize = sizeof(small) - 4;
    EXPECT_EQ(VN_INVALID_ARG, Vn_QueryHostOutputFormat(&small));
    ASSERT_EQ(VN_OK, Vn_QueryHostOutputFormat(&format));
    EXPECT_EQ(kRate, format.sampleRate);
    EXPECT_EQ(kChannels, format.channelCount);
    EXPECT_EQ(static_cast<std::uint32_t>(VN_CHANNEL_LAYOUT_STEREO),
              format.channelLayout);
    EXPECT_EQ(kBlock, format.blockFrames);
}

TEST(HostRender, RefusedCallsWriteSilence) {
    constexpr std::uint32_t kFrames = 300;
    std::vector<float> buffer(kFrames * kChannels, 9.0f);
    auto refill = [&] { buffer.assign(buffer.size(), 9.0f); };

    EXPECT_EQ(VN_INVALID_ARG, Vn_RenderHostOutput(nullptr, kFrames, kChannels));
    EXPECT_EQ(VN_INVALID_ARG, Vn_RenderHostOutput(buffer.data(), kFrames, 0));

    EXPECT_EQ(VN_NOT_INITIALIZED,
              Vn_RenderHostOutput(buffer.data(), kFrames, kChannels));
    EXPECT_TRUE(AllSilent(buffer));
    {
        EngineSession session(harkentest::MakeNullConfig(0, kBlock, kRate));
        ASSERT_EQ(VN_OK, session.InitResult());
        refill();
        EXPECT_EQ(VN_NOT_INITIALIZED,
                  Vn_RenderHostOutput(buffer.data(), kFrames, kChannels));
        EXPECT_TRUE(AllSilent(buffer));
    }
    {
        EngineSession session(HostConfig());
        ASSERT_EQ(VN_OK, session.InitResult());
        ASSERT_NO_FATAL_FAILURE(PlaySine());
        std::vector<float> mono(kFrames, 9.0f);
        EXPECT_EQ(VN_INVALID_ARG,
                  Vn_RenderHostOutput(mono.data(), kFrames, 1));
        EXPECT_TRUE(AllSilent(mono));
        EXPECT_EQ(0u, session.Engine()->mixer.BlocksRendered());

        ASSERT_EQ(VN_OK, Vn_Suspend());
        refill();
        EXPECT_EQ(VN_NOT_INITIALIZED,
                  Vn_RenderHostOutput(buffer.data(), kFrames, kChannels));
        EXPECT_TRUE(AllSilent(buffer));
        EXPECT_EQ(0u, session.Engine()->mixer.BlocksRendered());

        ASSERT_EQ(VN_OK, Vn_Resume());
        refill();
        EXPECT_EQ(VN_OK,
                  Vn_RenderHostOutput(buffer.data(), kFrames, kChannels));
        EXPECT_FALSE(AllSilent(buffer));
        EXPECT_EQ(2u, session.Engine()->mixer.BlocksRendered());
    }
    refill();
    EXPECT_EQ(VN_NOT_INITIALIZED,
              Vn_RenderHostOutput(buffer.data(), kFrames, kChannels));
    EXPECT_TRUE(AllSilent(buffer));
}

TEST(HostRender, CallerProbeSeesOnlyEnabledCppAllocationsInsideThePull) {
    EngineSession session(HostConfig());
    ASSERT_EQ(VN_OK, session.InitResult());
    ASSERT_FALSE(allocation_probe::enabled);
    ASSERT_EQ(nullptr, allocation_probe::countIf);
    // Isolate the existing TLS probe. The CRT guard aborts on the first hit.
    const bool armed = harken::memguard::IsArmed();
    harken::memguard::Uninstall();
    auto& mixer = session.Engine()->mixer;
    mixer.SetTimelineFinalizedHookForTest([](void*, std::uint64_t) noexcept {
        constexpr auto alignment = std::align_val_t{64};
        ::operator delete(::operator new(11));
        ::operator delete[](::operator new[](13));
        ::operator delete(::operator new(17, alignment), alignment);
        ::operator delete[](::operator new[](19, alignment), alignment);
    }, nullptr);
    float buffer[kBlock * kChannels]{};
    const auto before = allocation_probe::count;
    const auto bytes = allocation_probe::bytes;
    const auto first = Vn_RenderHostOutput(buffer, kBlock, kChannels);
    const auto firstCount = allocation_probe::count;
    allocation_probe::enabled = true;
    const auto measured = Vn_RenderHostOutput(buffer, kBlock, kChannels);
    allocation_probe::enabled = false;
    const auto measuredCount = allocation_probe::count;
    const auto last = Vn_RenderHostOutput(buffer, kBlock, kChannels);
    mixer.SetTimelineFinalizedHookForTest(nullptr, nullptr);
    if (armed) harken::memguard::Install();
    EXPECT_EQ(VN_OK, first);
    EXPECT_EQ(VN_OK, measured);
    EXPECT_EQ(VN_OK, last);
    EXPECT_EQ(before, firstCount);
    EXPECT_EQ(before + 4, measuredCount);
    EXPECT_EQ(measuredCount, allocation_probe::count);
    EXPECT_EQ(bytes + 60, allocation_probe::bytes);
}

TEST(HostRender, RenderingAllocatesNothingOnTheCallingThread) {
    EngineSession session(HostConfig());
    ASSERT_EQ(VN_OK, session.InitResult());
    ASSERT_NO_FATAL_FAILURE(PlaySine());
    std::vector<float> buffer(2048 * kChannels);
    ASSERT_FALSE(allocation_probe::enabled);
    ASSERT_EQ(nullptr, allocation_probe::countIf);
    const auto before = allocation_probe::count;
    allocation_probe::enabled = true;
    VnResult result = VN_OK;
    for (const std::uint32_t frames : {1u, 255u, 256u, 257u, 1024u, 2048u, 480u}) {
        const VnResult rendered =
            Vn_RenderHostOutput(buffer.data(), frames, kChannels);
        if (rendered != VN_OK) {
            result = rendered;
        }
    }
    allocation_probe::enabled = false;
    EXPECT_EQ(VN_OK, result);
    EXPECT_EQ(before, allocation_probe::count);
    EXPECT_FALSE(AllSilent(buffer));
}

#if defined(HARKEN_TEST_ARM64) || defined(HARKEN_TEST_X86)
TEST(HostRender, RenderingRestoresTheCallerFloatMode) {
    EngineSession session(HostConfig());
    ASSERT_EQ(VN_OK, session.InitResult());
    ASSERT_NO_FATAL_FAILURE(PlaySine());
    std::vector<float> buffer(1024 * kChannels);
#if defined(HARKEN_TEST_ARM64)
    constexpr std::uint64_t kFlushToZero = std::uint64_t{1} << 24;
    const std::uint64_t original = harken::floatmode::detail::ReadFpcr();
    const std::uint64_t caller = original & ~kFlushToZero;
    harken::floatmode::detail::WriteFpcr(caller);
    const VnResult result = Vn_RenderHostOutput(buffer.data(), 1024, kChannels);
    const std::uint64_t after = harken::floatmode::detail::ReadFpcr();
    harken::floatmode::detail::WriteFpcr(original);
#else
    const unsigned int original = _mm_getcsr();
    const unsigned int caller =
        original & ~(_MM_FLUSH_ZERO_MASK | _MM_DENORMALS_ZERO_MASK);
    _mm_setcsr(caller);
    const VnResult result = Vn_RenderHostOutput(buffer.data(), 1024, kChannels);
    const unsigned int after = _mm_getcsr();
    _mm_setcsr(original);
#endif
    EXPECT_EQ(VN_OK, result);
    EXPECT_EQ(caller, after);
}
#endif

#if HARKEN_ENGINE_DEV
TEST(HostRender, PreviewPumpLeavesTheSampleClockToTheHost) {
    EngineSession session(HostConfig());
    ASSERT_EQ(VN_OK, session.InitResult());
    ASSERT_NO_FATAL_FAILURE(PlaySine());
    VnPreview_PumpNullMixer(4);
    EXPECT_EQ(0u, session.Engine()->mixer.BlocksRendered());
    std::vector<float> buffer(kBlock * kChannels);
    EXPECT_EQ(VN_OK, Vn_RenderHostOutput(buffer.data(), kBlock, kChannels));
    EXPECT_EQ(1u, session.Engine()->mixer.BlocksRendered());
}
#endif

struct TermInCallback {
    int calls = 0;
    VnResult term = VN_DEVICE_ERROR;
    VnResult renderAfterTerm = VN_OK;
    bool silentAfterTerm = false;
};

void TermFromNotification(const VnNotification*, void* userData) {
    auto* state = static_cast<TermInCallback*>(userData);
    if (state->calls++ != 0) {
        return;
    }
    state->term = Vn_Term();
    std::vector<float> buffer(kBlock * kChannels, 9.0f);
    state->renderAfterTerm =
        Vn_RenderHostOutput(buffer.data(), kBlock, kChannels);
    state->silentAfterTerm = AllSilent(buffer);
}

TEST(HostRender, TermInsideACallbackRevokesRenderingBeforeItReturns) {
    TermInCallback state;
    VnConfig config = HostConfig();
    config.onNotification = &TermFromNotification;
    config.notificationUserData = &state;
    ASSERT_EQ(VN_OK, Vn_Init(&config));
    const std::vector<float> click = harkentest::MakeDC(64, 0.5f);
    const VnPCMDesc pcm = MonoDesc(click, kRate);
    ASSERT_EQ(VN_OK, Vn_RegisterPCM(harkentest::ObjectId(1), &pcm));
    const VnPlayDesc play = MakePlayDesc(harkentest::ObjectId(1));
    VnVoiceHandle handle = 0;
    ASSERT_EQ(VN_OK, harkentest::PlayRaw(&play, &handle));
    std::vector<float> buffer(kBlock * kChannels);
    ASSERT_EQ(VN_OK, Vn_RenderHostOutput(buffer.data(), kBlock, kChannels));

    EXPECT_EQ(VN_OK, Vn_Update());
    ASSERT_EQ(1, state.calls);
    EXPECT_EQ(VN_OK, state.term);
    EXPECT_EQ(VN_NOT_INITIALIZED, state.renderAfterTerm);
    EXPECT_TRUE(state.silentAfterTerm);
    EXPECT_EQ(VN_NOT_INITIALIZED, Vn_Term());
}

TEST(HostRender, SessionReleaseAllowsControlProgressAndReopenAfterDirectAndCallbackTerm) {
    VnVoiceHandle previous = 0;
    for (const bool deferred : {false, true, false}) {
        SCOPED_TRACE(deferred);
        struct Probe {
            unsigned releases = 0;
            bool detached = false;
            bool controlAvailable = false;
        } probe;
        VnMediaSourceResolverV1 resolver{sizeof(resolver), 0, &probe,
            +[](void*, VnObjectId, const char*, VnByteSourceDescV1*) -> VnResult { return VN_CONTENT_NOT_LOADED; },
            +[](void* context) {
                auto& result = *static_cast<Probe*>(context);
                ++result.releases;
                // A release may depend on another thread finishing a control
                // borrow. A bounded observation also detects recursive ownership.
                std::thread observer([&] {
                    std::unique_lock lock(harken::detail::TimelineControlMutex(), std::try_to_lock);
                    result.controlAvailable = lock.owns_lock();
                    if (lock) result.detached = harken::detail::EngineForCurrentOperation() == nullptr;
                });
                observer.join();
            }};
        TermInCallback callback;
        auto config = HostConfig();
        if (deferred) {
            config.onNotification = &TermFromNotification;
            config.notificationUserData = &callback;
        }
        EngineSession session(config);
        ASSERT_EQ(VN_OK, session.InitResult());
        {
            std::lock_guard lock(harken::detail::TimelineControlMutex());
            const auto* engine = harken::detail::EngineForCurrentOperation();
            ASSERT_NE(nullptr, engine);
            ASSERT_NE(nullptr, harken::detail::TimelineWorkerFor(*engine));
            ASSERT_FALSE(engine->callerOwnsTimeline);
        }
        ASSERT_EQ(VN_OK, Vn_SetMediaSourceResolverV1(&resolver));
        const auto sound = harkentest::ObjectId(1);
        const auto click = harkentest::MakeDC(64, .5f);
        const auto pcm = MonoDesc(click, kRate);
        ASSERT_EQ(VN_OK, Vn_RegisterPCM(sound, &pcm));
        const auto play = MakePlayDesc(sound);
        VnVoiceHandle handle = 0;
        ASSERT_EQ(VN_OK, harkentest::PlayRaw(&play, &handle));
        if (previous) {
            EXPECT_NE(previous, handle);
            EXPECT_EQ(VN_STALE_HANDLE, Vn_Stop(previous, 0));
        }
        previous = handle;
        float buffer[kBlock * kChannels]{};
        ASSERT_EQ(VN_OK, Vn_RenderHostOutput(buffer, kBlock, kChannels));
        ASSERT_EQ(0u, probe.releases);
        if (deferred) {
            EXPECT_EQ(VN_OK, Vn_Update());
            ASSERT_EQ(VN_OK, callback.term);
            EXPECT_EQ(1, callback.calls);
        } else {
            EXPECT_EQ(VN_OK, Vn_Term());
        }
        session.Release();
        EXPECT_EQ(VN_NOT_INITIALIZED, Vn_Term());
        EXPECT_EQ(1u, probe.releases);
        EXPECT_TRUE(probe.controlAvailable);
        if (probe.controlAvailable) EXPECT_TRUE(probe.detached);
    }
}

void ThrowFromNotification(const VnNotification*, void* userData) {
    ++*static_cast<int*>(userData);
    throw 1;
}

TEST(HostRender, ACallbackFailureEndsRenderingUntilTerm) {
    int calls = 0;
    VnConfig config = HostConfig();
    config.onNotification = &ThrowFromNotification;
    config.notificationUserData = &calls;
    ASSERT_EQ(VN_OK, Vn_Init(&config));
    const std::vector<float> click = harkentest::MakeDC(64, 0.5f);
    const VnPCMDesc pcm = MonoDesc(click, kRate);
    ASSERT_EQ(VN_OK, Vn_RegisterPCM(harkentest::ObjectId(1), &pcm));
    const VnPlayDesc play = MakePlayDesc(harkentest::ObjectId(1));
    VnVoiceHandle handle = 0;
    ASSERT_EQ(VN_OK, harkentest::PlayRaw(&play, &handle));
    std::vector<float> buffer(kBlock * kChannels);
    ASSERT_EQ(VN_OK, Vn_RenderHostOutput(buffer.data(), kBlock, kChannels));

    (void)Vn_Update();
    ASSERT_EQ(1, calls);
    EXPECT_EQ(VN_NOT_INITIALIZED, Vn_Update());
    std::fill(buffer.begin(), buffer.end(), 9.0f);
    EXPECT_EQ(VN_NOT_INITIALIZED,
              Vn_RenderHostOutput(buffer.data(), kBlock, kChannels));
    EXPECT_TRUE(AllSilent(buffer));
    EXPECT_EQ(VN_OK, Vn_Term());
}

TEST(HostRender, LifecycleChangesWaitForTheRenderThread) {
    std::atomic<bool> stop{false};
    std::atomic<std::uint32_t> unexpected{0};
    std::atomic<std::uint64_t> rendered{0};
    std::thread renderThread([&] {
        std::vector<float> buffer(1024 * kChannels);
        while (!stop.load()) {
            const VnResult result =
                Vn_RenderHostOutput(buffer.data(), 1024, kChannels);
            if (result == VN_OK) {
                rendered.fetch_add(1);
            } else if (result != VN_NOT_INITIALIZED) {
                unexpected.fetch_add(1);
            }
        }
    });
    const VnConfig config = HostConfig();
    for (int session = 0; session < 3; ++session) {
        ASSERT_EQ(VN_OK, Vn_Init(&config));
        const std::uint64_t before = rendered.load();
        while (rendered.load() < before + 8) {
            std::this_thread::yield();
        }
        for (int cycle = 0; cycle < 50; ++cycle) {
            ASSERT_EQ(VN_OK, Vn_Suspend());
            ASSERT_EQ(VN_OK, Vn_Resume());
            ASSERT_EQ(VN_OK, Vn_Update());
        }
        ASSERT_EQ(VN_OK, Vn_Term());
    }
    stop.store(true);
    renderThread.join();
    EXPECT_EQ(0u, unexpected.load());
}

} // namespace
