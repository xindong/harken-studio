#include "HeapProbe.h"
#include "harken/core/AllocGuard.h"

#include <cstdlib>
#if defined(_WIN32)
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#if defined(_MSC_VER) && defined(_DEBUG)
#include <crtdbg.h>
#endif
#elif defined(__APPLE__)
#include <pthread.h>
#include <unistd.h>
#else
#include <sys/syscall.h>
#include <unistd.h>
#endif

namespace heap_probe {
unsigned ProcessId() noexcept {
#if defined(_WIN32)
    return GetCurrentProcessId();
#else
    return static_cast<unsigned>(getpid());
#endif
}

std::uint64_t ThreadId() noexcept {
#if defined(_WIN32)
    return GetCurrentThreadId();
#elif defined(__APPLE__)
    std::uint64_t id = 0;
    pthread_threadid_np(nullptr, &id);
    return id;
#else
    return static_cast<std::uint64_t>(syscall(SYS_gettid));
#endif
}

#if defined(_MSC_VER) && defined(_DEBUG)
namespace {
_CRT_ALLOC_HOOK previous{};
int __cdecl CrtEvent(int kind, void* data, std::size_t bytes, int block,
                     long request, const unsigned char* file, int line) {
    if (block != _CRT_BLOCK) {
        if (kind == _HOOK_ALLOC) Observe(Type::Malloc);
        if (kind == _HOOK_REALLOC) Observe(Type::Realloc);
        if (kind == _HOOK_FREE) Observe(Type::Free);
    }
    return previous ? previous(kind, data, bytes, block, request, file, line) : TRUE;
}
} // namespace

// The ordinary guard aborts on a tagged positive control. Its death tests run
// separately. Borrow the same CRT facility only in this dedicated executable.
PlatformHook::PlatformHook() noexcept : restoreGuard_(harken::memguard::IsArmed()) {
    if (restoreGuard_) harken::memguard::Uninstall();
    previous = _CrtGetAllocHook();
    _CrtSetAllocHook(CrtEvent);
}
PlatformHook::~PlatformHook() {
    _CrtSetAllocHook(previous);
    if (restoreGuard_) harken::memguard::Install();
}
bool CHeapInstalled() noexcept { return _CrtGetAllocHook() == CrtEvent; }
#elif defined(HARKEN_HEAP_INTERPOSE)
using Sink = void (*)(Type) noexcept;
extern "C" void SetTestHeapSink(Sink listener) noexcept;
PlatformHook::PlatformHook() noexcept { SetTestHeapSink(Observe); }
PlatformHook::~PlatformHook() { SetTestHeapSink(nullptr); }
bool CHeapInstalled() noexcept { return true; } // Confirm with per-thread positive controls.
#else
PlatformHook::PlatformHook() noexcept = default;
PlatformHook::~PlatformHook() = default;
bool CHeapInstalled() noexcept {
#if defined(HARKEN_HEAP_WRAP)
    return true; // Link strategy only. Every operation still needs a local control.
#else
    return false;
#endif
}
#endif
} // namespace heap_probe

#if defined(HARKEN_HEAP_WRAP)
extern "C" {
void* __real_malloc(std::size_t);
void* __real_realloc(void*, std::size_t);
void __real_free(void*);
void* __wrap_malloc(std::size_t n) {
    heap_probe::Observe(heap_probe::Type::Malloc);
    return __real_malloc(n);
}
void* __wrap_realloc(void* p, std::size_t n) {
    heap_probe::Observe(heap_probe::Type::Realloc);
    return __real_realloc(p, n);
}
void __wrap_free(void* p) {
    heap_probe::Observe(heap_probe::Type::Free);
    __real_free(p);
}
}
#endif
