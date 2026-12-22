#include "harken/core/WindowsEvent.h"

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <cassert>
#include <new>

namespace harken::detail {
WindowsEvent::WindowsEvent(bool manualReset)
    : handle_(CreateEventW(nullptr, manualReset, FALSE, nullptr)) {
    if (!handle_) throw std::bad_alloc{};
}
WindowsEvent::~WindowsEvent() {
    CloseHandle(handle_);
}
void WindowsEvent::Signal() noexcept {
    const auto success = SetEvent(handle_);
    assert(success);
    (void)success;
}
bool WindowsEvent::Wait(std::uint32_t milliseconds) noexcept {
    const auto result = WaitForSingleObject(handle_, milliseconds);
    assert(result == WAIT_OBJECT_0 || result == WAIT_TIMEOUT);
    return result == WAIT_OBJECT_0;
}
}
#endif
