#include "WindowsOutputWatcher.h"

#include <harken/Harken.h>
#include <windows.h>
#include <mmdeviceapi.h>
#include <audioclient.h>
#include <audiopolicy.h>
#include <wrl.h>

#include <atomic>
#include <chrono>

namespace harken::studio::bridge::Detail {
namespace {

using namespace Microsoft::WRL;
using Clock = std::chrono::steady_clock;

class EndpointNotifications final : public RuntimeClass<RuntimeClassFlags<ClassicCom>, IMMNotificationClient> {
public:
    HRESULT STDMETHODCALLTYPE OnDefaultDeviceChanged(EDataFlow flow, ERole role, LPCWSTR) override
    {
        if (flow == eRender && role == eConsole)
            changed.store(true, std::memory_order_relaxed);
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE OnDeviceAdded(LPCWSTR) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE OnDeviceRemoved(LPCWSTR) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE OnDeviceStateChanged(LPCWSTR, DWORD) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE OnPropertyValueChanged(LPCWSTR, const PROPERTYKEY) override { return S_OK; }

    std::atomic<bool> changed{false};
};

ComPtr<IMMDeviceEnumerator> enumerator;
ComPtr<EndpointNotifications> notifications;
bool watching = false;
bool ownsComInit = false;
enum class Recovery { Settled, Reopen, CheckDefault };
Recovery recovery = Recovery::Settled;
Clock::time_point retryAt{};

// The runtime opens its playback stream in the process-specific default WASAPI session.
bool previewActiveOn(IMMDevice* device)
{
    ComPtr<IAudioSessionManager> manager;
    ComPtr<IAudioSessionControl> session;
    AudioSessionState state{};
    return SUCCEEDED(device->Activate(__uuidof(IAudioSessionManager), CLSCTX_INPROC_SERVER,
                                      nullptr, reinterpret_cast<void**>(manager.GetAddressOf()))) &&
           SUCCEEDED(manager->GetAudioSessionControl(nullptr, 0, &session)) &&
           SUCCEEDED(session->GetState(&state)) && state == AudioSessionStateActive;
}

bool acceptsSharedPlayback(IMMDevice* device)
{
    ComPtr<IAudioClient> client;
    if (FAILED(device->Activate(__uuidof(IAudioClient), CLSCTX_INPROC_SERVER,
                                nullptr, reinterpret_cast<void**>(client.GetAddressOf()))))
        return false;
    WAVEFORMATEX* format = nullptr;
    if (FAILED(client->GetMixFormat(&format)))
        return false;
    const HRESULT opened = client->Initialize(AUDCLNT_SHAREMODE_SHARED, AUDCLNT_STREAMFLAGS_NOPERSIST,
                                              0, 0, format, nullptr);
    CoTaskMemFree(format);
    return SUCCEEDED(opened);
}

bool subscribe()
{
    ComPtr<IMMDeviceEnumerator> devices;
    if (FAILED(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_INPROC_SERVER,
                                IID_PPV_ARGS(&devices))))
        return false;
    auto listener = Make<EndpointNotifications>();
    if (!listener || FAILED(devices->RegisterEndpointNotificationCallback(listener.Get())))
        return false;
    enumerator = std::move(devices);
    notifications = std::move(listener);
    return true;
}
}

void startWindowsOutputWatcher()
{
    const HRESULT init = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    ownsComInit = SUCCEEDED(init);
    watching = ownsComInit || init == RPC_E_CHANGED_MODE;
    recovery = Recovery::CheckDefault;
    if (watching && !subscribe())
        retryAt = Clock::now() + std::chrono::seconds(1);
}

void stopWindowsOutputWatcher()
{
    if (enumerator)
        enumerator->UnregisterEndpointNotificationCallback(notifications.Get());
    notifications.Reset();
    enumerator.Reset();
    if (ownsComInit)
        CoUninitialize();
    ownsComInit = watching = false;
    recovery = Recovery::Settled;
    retryAt = {};
}

void serviceWindowsOutputChange(bool outputRequested)
{
    if (!watching)
        return;
    if (!notifications) {
        if (Clock::now() < retryAt)
            return;
        if (!subscribe()) {
            retryAt = Clock::now() + std::chrono::seconds(1);
            return;
        }
        recovery = Recovery::CheckDefault;
    }
    if (notifications->changed.exchange(false, std::memory_order_relaxed)) {
        recovery = outputRequested ? Recovery::Reopen : Recovery::CheckDefault;
        retryAt = {};
    }
    if (!outputRequested || recovery == Recovery::Settled || Clock::now() < retryAt)
        return;

    ComPtr<IMMDevice> device;
    enumerator->GetDefaultAudioEndpoint(eRender, eConsole, &device);
    if (device && previewActiveOn(device.Get())) {
        recovery = Recovery::Settled;
        return;
    }

    retryAt = Clock::now() + std::chrono::seconds(1);
    if (recovery == Recovery::CheckDefault && (!device || !acceptsSharedPlayback(device.Get())))
        return;
    if (Vn_Suspend() == VN_OK && Vn_Resume() == VN_OK)
        recovery = Recovery::CheckDefault;
    else
        recovery = Recovery::Reopen;
}

}
