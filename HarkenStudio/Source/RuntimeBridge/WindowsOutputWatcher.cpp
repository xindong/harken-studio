#include "WindowsOutputWatcher.h"

#include <harken/Harken.h>
#include <windows.h>
#include <mmdeviceapi.h>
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
bool reopenPending = false;
Clock::time_point retryAt{};

// The runtime opens its playback stream in the process-specific default WASAPI session.
bool previewActiveOnDefaultOutput()
{
    ComPtr<IMMDevice> device;
    ComPtr<IAudioSessionManager> manager;
    ComPtr<IAudioSessionControl> session;
    AudioSessionState state{};
    return SUCCEEDED(enumerator->GetDefaultAudioEndpoint(eRender, eConsole, &device)) &&
           SUCCEEDED(device->Activate(__uuidof(IAudioSessionManager), CLSCTX_INPROC_SERVER,
                                      nullptr, reinterpret_cast<void**>(manager.GetAddressOf()))) &&
           SUCCEEDED(manager->GetAudioSessionControl(nullptr, 0, &session)) &&
           SUCCEEDED(session->GetState(&state)) && state == AudioSessionStateActive;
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
    ownsComInit = watching = reopenPending = false;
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
        reopenPending = outputRequested;
    }
    if (notifications->changed.exchange(false, std::memory_order_relaxed)) {
        reopenPending = outputRequested;
        retryAt = {};
    }
    if (!outputRequested || !reopenPending || Clock::now() < retryAt)
        return;

    if (Vn_Suspend() == VN_OK && Vn_Resume() == VN_OK && previewActiveOnDefaultOutput())
        reopenPending = false;
    else
        retryAt = Clock::now() + std::chrono::seconds(1);
}

}
