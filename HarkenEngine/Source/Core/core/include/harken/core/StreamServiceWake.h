#pragma once

#include <atomic>
#include <chrono>
#if defined(_WIN32)
#include "harken/core/WindowsEvent.h"
#include <algorithm>
#elif defined(__APPLE__)
#include <dispatch/dispatch.h>
#include <new>
#else
#include <semaphore>
#endif

namespace harken {

namespace detail { struct HostPacingTestAccess; }

class StreamServiceWake {
public:
#if defined(__APPLE__)
    StreamServiceWake() : m_token(dispatch_semaphore_create(0)) {
        if (!m_token) throw std::bad_alloc{};
    }
    ~StreamServiceWake() { dispatch_release(m_token); }
#endif

    void Signal() noexcept {
        if (m_pending.exchange(true, std::memory_order_release)) return;
#if defined(_WIN32)
        m_token.Signal();
#elif defined(__APPLE__)
        dispatch_semaphore_signal(m_token);
#else
        m_token.release();
#endif
    }

    bool Wait(std::chrono::milliseconds timeout) noexcept {
#if defined(_WIN32)
        const auto ms = std::clamp<std::int64_t>(timeout.count(), 0, UINT32_MAX - 1);
        const bool signaled = m_token.Wait(static_cast<std::uint32_t>(ms));
#elif defined(__APPLE__)
        const auto until = dispatch_time(DISPATCH_TIME_NOW,
            std::chrono::duration_cast<std::chrono::nanoseconds>(timeout).count());
        const bool signaled = dispatch_semaphore_wait(m_token, until) == 0;
#else
        const bool signaled = m_token.try_acquire_for(timeout);
#endif
        // A timeout never consumes a racing producer's token. After a successful
        // wait, clearing the latch acquires every publication it coalesced.
        if (signaled) m_pending.exchange(false, std::memory_order_acquire);
        return signaled;
    }

private:
    friend struct detail::HostPacingTestAccess;
    std::atomic<bool> m_pending{false};
#if defined(_WIN32)
    detail::WindowsEvent m_token{false};
#elif defined(__APPLE__)
    dispatch_semaphore_t m_token;
#else
    std::binary_semaphore m_token{0};
#endif
};

// Several voices can cross their refill watermark in the same render block.
// Publish every read immediately, then wake their shared manager once.
class StreamRefillWakeBatch {
public:
    StreamRefillWakeBatch() noexcept : m_previous(s_current) { s_current = this; }
    ~StreamRefillWakeBatch() {
        s_current = m_previous;
        if (m_pending) m_pending->Signal();
    }

    StreamRefillWakeBatch(const StreamRefillWakeBatch&) = delete;
    StreamRefillWakeBatch& operator=(const StreamRefillWakeBatch&) = delete;

    static void Request(StreamServiceWake& wake) noexcept {
        auto* batch = s_current;
        if (!batch) {
            wake.Signal();
            return;
        }
        if (batch->m_pending && batch->m_pending != &wake)
            batch->m_pending->Signal();
        batch->m_pending = &wake;
    }

private:
    inline static thread_local StreamRefillWakeBatch* s_current = nullptr;
    StreamRefillWakeBatch* m_previous;
    StreamServiceWake* m_pending = nullptr;
};

} // namespace harken

