// Standalone on-device process. No simulator, null, or fake-device fallback.
#include "HeapProbe.h"
#include "Engine.h"
#include <harken/Harken.h>

#include <chrono>
#include <cstdio>
#include <thread>
#if defined(__APPLE__)
#include <TargetConditionals.h>
#endif

namespace {
struct CallbackProbe {
    heap_probe::Window window{0};
    std::atomic<unsigned> callbacks{};

    static void Block(void* context, std::uint64_t) noexcept {
        auto& probe = *static_cast<CallbackProbe*>(context);
        probe.window.Visit();
        if (probe.callbacks.load(std::memory_order_relaxed) == 0 && !probe.window.Open())
            probe.window.invalid.store(true);
        probe.callbacks.fetch_add(1, std::memory_order_release);
    }
};
} // namespace

int main() {
#if defined(__APPLE__) && TARGET_OS_SIMULATOR
    std::puts("device=not_covered simulator");
    return 77;
#endif
    VnConfig config{};
    config.structSize = sizeof(config);
    config.deviceMode = VN_DEVICE_REAL;
    config.sampleRate = 48000;
    config.blockFrames = 256;
    config.mixChannelLayout = config.deviceChannelLayout = VN_CHANNEL_LAYOUT_STEREO;
    config.renderWorkerCount = 0;
    if (Vn_Init(&config) != VN_OK) {
        std::puts("device=not_covered init");
        return 77;
    }
    if (Vn_Suspend() != VN_OK) {
        Vn_Term();
        return 1;
    }
    // The engine is quiescent while the callback observer is installed.
    heap_probe::PlatformHook platform;
    static CallbackProbe probe;
    auto* engine = harken::detail::ActiveEngine();
    engine->mixer.SetTimelineFinalizedHookForTest(&CallbackProbe::Block, &probe);
    const bool resumed = Vn_Resume() == VN_OK;
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(4);
    while (resumed && probe.callbacks.load(std::memory_order_acquire) < 9 &&
           std::chrono::steady_clock::now() < deadline)
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    const bool stopped = resumed && Vn_Suspend() == VN_OK;
    const bool terminated = Vn_Term() == VN_OK;
    if (!stopped || !terminated) return 1;
    const bool clean = probe.window.Close();
    probe.window.Print("real_device");
    return clean && probe.window.lanes[0].work >= 8 &&
        probe.window.lanes[0].tid != heap_probe::ThreadId() ? 0 : 1;
}
