#pragma once

#include <array>
#include <atomic>
#include <cstdint>
#include <thread>

namespace heap_probe {

enum class Type : unsigned {
    New, NewArray, NewAligned, NewAlignedArray,
    Delete, DeleteArray, DeleteAligned, DeleteAlignedArray,
    Malloc, Realloc, Free, Count
};
constexpr unsigned kTypes = static_cast<unsigned>(Type::Count);
constexpr unsigned kCpp = static_cast<unsigned>(Type::Malloc);
#if (defined(_MSC_VER) && defined(_DEBUG)) || defined(HARKEN_HEAP_WRAP) || defined(HARKEN_HEAP_INTERPOSE)
constexpr bool kExpectCHeap = true;
#else
constexpr bool kExpectCHeap = false;
#endif
enum class Step { Challenge, Observe, Return, Work, Hit, Joined };
struct Event {
    std::uint64_t tick;
    std::uint64_t tid;
    Step step;
    Type type;
    unsigned operation;
};

struct Lane {
    std::thread::id thread{};
    std::uint64_t tid{};
    std::array<Event, 96> events{};
    unsigned size{}, operations{}, work{}, hits{};
    bool overflow{}, joined{};
    void Append(Step step, Type type = Type::Count) noexcept;
    bool Controlled(unsigned types) const noexcept;
};

// A single test process observes one engine at a time. Each lane has one writer
// until the backend stops and the worker set has been joined.
struct Window {
    explicit Window(unsigned workers) noexcept;
    Window(const Window&) = delete;
    Window& operator=(const Window&) = delete;
    ~Window();

    std::array<Lane, 5> lanes{};
    const unsigned count;
    static constexpr unsigned types = kExpectCHeap ? kTypes : kCpp;
    std::atomic<bool> invalid{false};
    std::uint64_t opened{}, closed{};
    void Visit() noexcept;
    bool Ready() const noexcept;
    bool Open() noexcept;
    void Joined(unsigned index, std::thread::id thread) noexcept;
    bool Close() noexcept;
    void Print(const char* scenario) const;
};

// Preserve the existing TLS allocation/failure injection. A backing malloc
// inside a C++ operation must not become a second user event.
struct BackingCall {
    BackingCall() noexcept;
    ~BackingCall();
    BackingCall(const BackingCall&) = delete;
    BackingCall& operator=(const BackingCall&) = delete;
};
void Observe(Type event) noexcept;
std::uint64_t ThreadId() noexcept;
unsigned ProcessId() noexcept;
bool CHeapInstalled() noexcept;
class PlatformHook {
public:
    PlatformHook() noexcept;
    ~PlatformHook();
    PlatformHook(const PlatformHook&) = delete;
    PlatformHook& operator=(const PlatformHook&) = delete;
private:
    [[maybe_unused]] bool restoreGuard_{};
};
} // namespace heap_probe
