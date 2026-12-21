#pragma once

#if defined(_WIN32)
#include <cstdint>

namespace harken::detail {
class WindowsEvent {
public:
    explicit WindowsEvent(bool manualReset);
    ~WindowsEvent();
    WindowsEvent(const WindowsEvent&) = delete;
    WindowsEvent& operator=(const WindowsEvent&) = delete;

    void Signal() noexcept;
    bool Wait(std::uint32_t milliseconds = UINT32_MAX) noexcept;

private:
    void* handle_ = nullptr;
};
}
#endif
