// Allocation-guard scope re-entrancy: the audio tag is a per-thread
// depth count, so a nested scope's exit must not untag the thread while
// an outer scope is still live — the device callback wraps the mixer's
// per-block scope and relies on exactly this.
#include "harken/core/AllocGuard.h"
#include "AudioAllocationReport.h"
#include "Common/TestUtil.h"
#include "DeviceBackend.h"
#include "MemguardControl.h"

#include <array>
#include <thread>

#include <gtest/gtest.h>
#include <cstdlib>

namespace {

TEST(MemguardScope, AllocationObserverDetectsRealLogicAllocAndRealloc) {
    using namespace harken::memguard;
    const bool alreadyArmed = IsArmed();
    Install();
#if defined(_MSC_VER) && defined(_DEBUG)
    ASSERT_TRUE(IsArmed());
#else
    if (!IsArmed()) GTEST_SKIP() << "Debug CRT allocation observer unavailable";
#endif
    AllocationObservation observed{};
    void* allocation = nullptr;
    void* resized = nullptr;
    {
        AllocationObservationScope scope(observed);
        allocation = std::malloc(37);
        resized = std::realloc(allocation, 91);
    }
    std::free(resized != nullptr ? resized : allocation);
    if (!alreadyArmed) Uninstall();
    ASSERT_TRUE(observed.available);
    ASSERT_NE(nullptr, allocation);
    ASSERT_NE(nullptr, resized);
    EXPECT_EQ(1u, observed.logic.allocations);
    EXPECT_EQ(1u, observed.logic.reallocations);
    EXPECT_EQ(37u, observed.logic.allocationBytes);
    EXPECT_EQ(91u, observed.logic.reallocationBytes);
    EXPECT_EQ(0u, observed.audio.allocations + observed.audio.reallocations);
    EXPECT_EQ(0u, observed.audio.allocationBytes + observed.audio.reallocationBytes);
}

TEST(MemguardScope, UnarmedAllocationObserverIsUnavailable) {
    using namespace harken::memguard;
    const bool alreadyArmed = IsArmed();
    Uninstall();
    AllocationObservation observed{};
    {
        AllocationObservationScope scope(observed);
    }
    if (alreadyArmed) Install();
    EXPECT_FALSE(observed.available);
}

TEST(MemguardScope, NestedScopeExitKeepsTheOuterTagLive) {
    using harken::memguard::AudioThreadScope;
    using harken::memguard::IsAudioTagged;

    EXPECT_FALSE(IsAudioTagged());
    {
        AudioThreadScope outer;
        EXPECT_TRUE(IsAudioTagged());
        {
            AudioThreadScope inner;
            EXPECT_TRUE(IsAudioTagged());
        }
        // The regression this pins: a flag-based tag went false here.
        EXPECT_TRUE(IsAudioTagged());
    }
    EXPECT_FALSE(IsAudioTagged());
}

TEST(MemguardScope, DeeperNestingUnwindsInOrder) {
    using harken::memguard::AudioThreadScope;
    using harken::memguard::IsAudioTagged;

    AudioThreadScope a;
    {
        AudioThreadScope b;
        {
            AudioThreadScope c;
            EXPECT_TRUE(IsAudioTagged());
        }
        EXPECT_TRUE(IsAudioTagged());
    }
    EXPECT_TRUE(IsAudioTagged());
}

TEST(MemguardScope, ReportUsesOnlyExecutedWorkInOneInstallation) {
    using namespace harken::memguard;
    harken::EngineConfig config{};
    config.renderWorkerCount = 4;
    const GuardSnapshot old{true, true, 5, 19};
    harkenhost::AudioAllocationReport window{old, old, 40, 41, true};
    EXPECT_TRUE(window.Covered());
    EXPECT_FALSE(window.Hit());
    const auto frozen = window.Fields("null", config);
    EXPECT_NE(std::string::npos, frozen.find("\"audio_alloc_hits\":0"));
    EXPECT_NE(std::string::npos, frozen.find("\"worker_coverage\":\"not_covered\""));
    ++window.end.hits;
    EXPECT_TRUE(window.Hit());
    EXPECT_NE(std::string::npos, window.Fields("null", config).find("\"audio_alloc_hits\":1"));
    EXPECT_NE(std::string::npos, frozen.find("\"audio_alloc_status\":\"observed_zero\""));
    ++window.end.installation;
    EXPECT_FALSE(window.Hit());
    EXPECT_FALSE(window.Covered());
    window.end = old;
    window.complete = false;
    EXPECT_FALSE(window.Covered());
    window.complete = true;
    window.lastBlock = window.firstBlock;
    EXPECT_FALSE(window.Covered());
    EXPECT_NE(std::string::npos, window.Fields("null", config).find("\"audio_alloc_hits\":null"));
}

TEST(MemguardScope, ReinstalledHookCannotCertifyAnInterruptedWindow) {
    using namespace harken::memguard;
    const bool wasArmed = IsArmed();
    Uninstall();
    const auto absent = ReadGuard();
    Install();
    const auto before = ReadGuard();
    AllocationObservation observation;
    {
        AllocationObservationScope scope(observation);
        Uninstall();
        Install();
    }
    const auto after = ReadGuard();
    if (!wasArmed) Uninstall();
    EXPECT_FALSE(absent.installed);
    EXPECT_EQ(before.supported, before.installed);
    EXPECT_FALSE(observation.available);
    const harkenhost::AudioAllocationReport missing{absent, absent, 1, 2, true};
    const harkenhost::AudioAllocationReport interrupted{before, after, 1, 2, true};
    EXPECT_FALSE(missing.Covered());
    EXPECT_FALSE(interrupted.Covered());
    EXPECT_NE(std::string::npos, missing.Fields("null", {}).find("\"audio_alloc_hits\":null"));
}

#if defined(_MSC_VER) && defined(_DEBUG)
TEST(MemguardScope, DisplacedCrtHookIsNotReportedAsInstalled) {
    using namespace harken::memguard;
    const bool wasArmed = IsArmed();
    Install();
    const auto before = ReadGuard();
    const auto hook = _CrtSetAllocHook(nullptr);
    const auto displaced = ReadGuard();
    _CrtSetAllocHook(hook);
    if (!wasArmed) Uninstall();
    EXPECT_TRUE(before.supported && before.installed);
    EXPECT_FALSE(displaced.installed);
    const harkenhost::AudioAllocationReport report{before, displaced, 0, 1, true};
    EXPECT_FALSE(report.Covered());
}
#endif

enum class Driver { Null, NullWithWorkers, Host, Callback };

void RunTaggedBlock(Driver driver, harkentest::MemguardControl* injection) {
    harken::DeviceBackendTestState device{};
    if (driver == Driver::Callback) harken::SetDeviceBackendTestState(&device);
    struct ResetDevice {
        ~ResetDevice() { harken::SetDeviceBackendTestState(nullptr); }
    } reset;
    auto config = harkentest::MakeNullConfigLayout(
        0, 256, 48000, VN_CHANNEL_LAYOUT_STEREO, VN_CHANNEL_LAYOUT_STEREO);
    if (driver == Driver::Host) config.deviceMode = VN_DEVICE_HOST;
    if (driver == Driver::Callback) config.deviceMode = VN_DEVICE_REAL;
    if (driver == Driver::NullWithWorkers) config.renderWorkerCount = 4;
    harkentest::EngineSession session(config);
    ASSERT_EQ(VN_OK, session.InitResult());
    auto* engine = session.Engine();
    struct Probe {
        harkentest::MemguardControl* injection;
        bool tagged = false;
        std::thread::id thread;
    } probe{injection, false, {}};
    engine->mixer.SetTimelineFinalizedHookForTest([](void* context, std::uint64_t) noexcept {
        auto& p = *static_cast<Probe*>(context);
        p.thread = std::this_thread::get_id();
        p.tagged = harken::memguard::IsAudioTagged();
        if (p.injection) p.injection->Fire();
    }, &probe);
    std::array<float, 512> output{};
    const harkenhost::AudioAllocationWindow window(engine);
    bool rendered = true;
    if (driver == Driver::Callback) {
        std::thread callback([&] {
            rendered = engine->device.PumpCallbackForTests(output.data(), 256);
        });
        callback.join();
    } else if (driver == Driver::Host) {
        rendered = Vn_RenderHostOutput(output.data(), 256, 2) == VN_OK;
    } else {
        engine->nullBackend.Pump(1);
    }
    const auto report = window.Finish(rendered);
    engine->mixer.SetTimelineFinalizedHookForTest(nullptr, nullptr);
    ASSERT_TRUE(rendered);
    EXPECT_TRUE(probe.tagged);
    EXPECT_EQ(driver != Driver::Callback, probe.thread == std::this_thread::get_id());
    EXPECT_EQ(report.firstBlock + 1, report.lastBlock);
    EXPECT_EQ(report.begin.supported, report.Covered());
    EXPECT_FALSE(report.Hit());
}

#if GTEST_HAS_DEATH_TEST && defined(_MSC_VER) && defined(_DEBUG)
TEST(MemguardScopeDeathTest, TaggedDriversCatchBothCrtEvents) {
    for (auto driver : {Driver::Null, Driver::NullWithWorkers, Driver::Host, Driver::Callback}) {
        SCOPED_TRACE(static_cast<int>(driver));
        EXPECT_EXIT(
            { harkentest::MemguardControl alloc(false); RunTaggedBlock(driver, &alloc); },
            ::testing::ExitedWithCode(harkentest::MemguardControl::kViolationExit),
            harkentest::MemguardControl::kAllocReport);
        EXPECT_EXIT(
            { harkentest::MemguardControl resize(true); RunTaggedBlock(driver, &resize); },
            ::testing::ExitedWithCode(harkentest::MemguardControl::kViolationExit),
            harkentest::MemguardControl::kReallocReport);
    }
}
#endif

TEST(MemguardScope, DriverCoverageRequiresAnInstalledHookAndAnExecutedBlock) {
    for (auto driver : {Driver::Null, Driver::NullWithWorkers, Driver::Host, Driver::Callback}) {
        SCOPED_TRACE(static_cast<int>(driver));
        RunTaggedBlock(driver, nullptr);
    }
}

} // namespace
