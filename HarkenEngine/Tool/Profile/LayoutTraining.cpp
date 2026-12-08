#include "Engine.h"
#include "TrainingPack.h"
#include <chrono>
#include <thread>
#include <cstdio>
#include <stdexcept>
#include <string>

namespace {
using namespace harken::training;

void Train(std::span<const std::string> args) {
    VnConfig config{};
    config.structSize = sizeof(config);
    config.deviceMode = VN_DEVICE_NULL;
    config.sampleRate = 48000;
    config.blockFrames = 256;
    config.onNotification = [](const VnNotification*, void*) {};
    config.maxStreams = 16;
    config.maxVoices = 256;
    config.maxPacks = 16;
    config.maxActions = 256;
    config.maxActionFirings = 512;
    Require(Vn_Init(&config) == VN_OK, "init");
    struct Session { ~Session() { Vn_Term(); } } session;

    const auto report = Activate(args);
    VnPostActionDesc post{};
    post.structSize = sizeof(post);
    post.actionId = VN_OBJECT_ID(Number(args[4]), Number(args[5]));
    VnActionFiringHandle firing{};
    Require(Vn_PostAction(&post, &firing) == VN_OK, "post action");
    auto& engine = *harken::detail::ActiveEngine();
    bool audible = false;
    auto pump = [&] {
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
        Require(Vn_Update() == VN_OK, "update");
        engine.nullBackend.Pump(1);
        Require(Vn_Update() == VN_OK, "post-render update");
    };
    for (unsigned block = 0; block < 96; ++block) {
        pump();
        for (unsigned sample = 0; sample < config.blockFrames * 2; ++sample)
            audible |= engine.nullBackend.LastBlock()[sample] != 0.0f;
    }
    Require(audible, "training action produced no audio");
    Require(Vn_StopActionFiring(firing, 0) == VN_OK, "stop");
    VnActionFiringInfo info{};
    info.structSize = sizeof(info);
    for (unsigned block = 0; block < 96; ++block) {
        pump();
        Require(Vn_QueryActionFiring(firing, &info) == VN_OK, "query action");
        if (info.state == VN_ACTION_FIRING_TERMINAL_RETAINED) break;
    }
    if (info.state != VN_ACTION_FIRING_TERMINAL_RETAINED)
        std::fprintf(stderr, "stop state=%u live=%u reason=%u\n", info.state, info.livePlayableCount, info.terminalReason);
    Require(info.state == VN_ACTION_FIRING_TERMINAL_RETAINED, "action did not stop");
    Require(Vn_ReleaseActionFiring(firing) == VN_OK, "release");
    Unload(report);
}
}

int wmain(int argc, wchar_t** argv) {
    if (argc != 7) return 2;
    try {
        Train(harken::training::Utf8Arguments(argc, argv));
        return 0;
    } catch (const std::exception& e) {
        std::fprintf(stderr, "Layout training failed: %s\n", e.what());
        return 1;
    }
}
