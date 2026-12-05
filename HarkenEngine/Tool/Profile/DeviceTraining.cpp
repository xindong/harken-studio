#include "TrainingPack.h"
#include <windows.h>
#include <audiopolicy.h>
#include <mmdeviceapi.h>
#include <wrl/client.h>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <string>
#include <thread>
#include <vector>

namespace {
using namespace harken::training;
using Microsoft::WRL::ComPtr;
constexpr unsigned voices = 16;
std::atomic<unsigned> starvations{};

bool SessionActive() {
    const HRESULT apartment = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    Require(SUCCEEDED(apartment) || apartment == RPC_E_CHANGED_MODE, "endpoint COM initialization");
    struct Com {
        HRESULT result;
        ~Com() { if (SUCCEEDED(result)) CoUninitialize(); }
    } com{apartment};
    ComPtr<IMMDeviceEnumerator> enumerator;
    ComPtr<IMMDevice> device;
    ComPtr<IAudioSessionManager2> manager;
    ComPtr<IAudioSessionEnumerator> sessions;
    Require(SUCCEEDED(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL,
                                       IID_PPV_ARGS(&enumerator))), "enumerate devices");
    Require(SUCCEEDED(enumerator->GetDefaultAudioEndpoint(eRender, eConsole, &device)), "default endpoint");
    Require(SUCCEEDED(device->Activate(__uuidof(IAudioSessionManager2), CLSCTX_ALL, nullptr,
                                      reinterpret_cast<void**>(manager.GetAddressOf()))), "session manager");
    Require(SUCCEEDED(manager->GetSessionEnumerator(&sessions)), "enumerate sessions");
    int count{};
    Require(SUCCEEDED(sessions->GetCount(&count)), "session count");
    for (int i = 0; i < count; ++i) {
        ComPtr<IAudioSessionControl> session;
        ComPtr<IAudioSessionControl2> control;
        AudioSessionState state{};
        DWORD process{};
        if (SUCCEEDED(sessions->GetSession(i, &session)) && SUCCEEDED(session.As(&control)) &&
            SUCCEEDED(control->GetProcessId(&process)) && process == GetCurrentProcessId() &&
            SUCCEEDED(session->GetState(&state)) && state == AudioSessionStateActive)
            return true;
    }
    return false;
}

void Update() {
    Require(Vn_Update() == VN_OK, "update");
}

void Train(char** args) {
    VnConfig config{};
    config.structSize = sizeof(config);
    config.deviceMode = VN_DEVICE_REAL;
    config.sampleRate = 48000;
    config.blockFrames = 256;
    config.maxStreams = voices;
    config.maxVoices = 256;
    config.maxPacks = 16;
    config.maxActions = 256;
    config.maxActionFirings = 512;
    config.onNotification = [](const VnNotification* n, void*) {
        if (n->type == VN_NOTIFY_VOICE_STARVED) ++starvations;
    };
    Require(Vn_Init(&config) == VN_OK, "init real device");
    struct Engine {
        bool live{true};
        ~Engine() { if (live) Vn_Term(); }
    } engine;
    const auto report = Activate(args);
    std::array<VnActionFiringHandle, voices> firings{};
    for (unsigned i = 0; i < voices; ++i) {
        VnPostActionDesc post{};
        post.structSize = sizeof(post);
        post.actionId = VN_OBJECT_ID(Number(args[4 + 2 * i]), Number(args[5 + 2 * i]));
        Require(Vn_PostAction(&post, &firings[i]) == VN_OK, "post action");
    }
    const auto start = std::chrono::steady_clock::now();
    for (unsigned frame = 0; frame < 320; ++frame) {
        Update();
        std::this_thread::sleep_until(start + std::chrono::microseconds((frame + 1) * 1000000ull / 60));
    }
    Require(SessionActive(), "no active output session");
    for (auto firing : firings) {
        VnActionStepResult step{};
        step.structSize = sizeof(step);
        Require(Vn_QueryActionStep(firing, 0, &step) == VN_OK &&
                step.state == VN_ACTION_STEP_ACTIVE && step.producedPlayableInstance, "inactive playback step");
        Require(Vn_StopActionFiring(firing, 0) == VN_OK, "stop action");
    }
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(3);
    for (auto firing : firings) {
        VnActionFiringInfo state{};
        state.structSize = sizeof(state);
        for (;;) {
            Update();
            Require(Vn_QueryActionFiring(firing, &state) == VN_OK, "query firing");
            if (state.state == VN_ACTION_FIRING_TERMINAL_RETAINED) break;
            Require(std::chrono::steady_clock::now() < deadline, "stop timed out");
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
        Require(state.livePlayableCount == 0 && state.terminalReason == VN_ACTION_TERMINAL_STOP_REQUESTED,
                "incorrect stop result");
        Require(Vn_ReleaseActionFiring(firing) == VN_OK, "release firing");
    }
    Unload(report);
    const auto result = Vn_Term();
    engine.live = false;
    Require(result == VN_OK && starvations == 0, "shutdown or streaming underrun");
    std::puts("active_session=1 voices=16 frames=320 starvations=0 released=16");
}
}

int wmain(int argc, wchar_t** argv) {
    if (argc != 5 + 2 * voices) return 2;
    try {
        std::vector<std::string> strings;
        std::vector<char*> arguments;
        for (int i = 1; i < argc; ++i) {
            const int size = WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, argv[i], -1,
                                                 nullptr, 0, nullptr, nullptr);
            Require(size > 0, "invalid argument");
            auto& s = strings.emplace_back(size, '\0');
            Require(WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, argv[i], -1, s.data(), size,
                                        nullptr, nullptr) == size, "argument conversion");
        }
        for (auto& s : strings) arguments.push_back(s.data());
        Train(arguments.data());
    } catch (const std::exception& error) {
        std::fprintf(stderr, "Device training failed: %s\n", error.what());
        return 1;
    }
}
