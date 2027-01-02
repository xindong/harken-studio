#pragma once

#include "Engine.h"
#include "TimelineControl.h"
#include "schedule/TimelineWorker.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <thread>
#include <utility>
#include <vector>

namespace harkentest {

// Marks a read that a fixture is holding on purpose. It counts as settled only
// while the predicate holds, so a released read is waited for again.
class ParkedRead {
public:
    explicit ParkedRead(std::function<bool()> held) : held_(std::move(held)) {
        std::lock_guard lock(mutex_);
        reads_.push_back(this);
    }
    ~ParkedRead() {
        std::lock_guard lock(mutex_);
        reads_.erase(std::find(reads_.begin(), reads_.end(), this));
    }
    ParkedRead(const ParkedRead&) = delete;
    ParkedRead& operator=(const ParkedRead&) = delete;

    static std::size_t Count() {
        std::lock_guard lock(mutex_);
        return std::count_if(reads_.begin(), reads_.end(), [](const auto* read) { return read->held_(); });
    }

private:
    inline static std::mutex mutex_;
    inline static std::vector<const ParkedRead*> reads_;
    std::function<bool()> held_;
};

} // namespace harkentest

namespace harken::detail {

struct HostPacingTestAccess {
    // Runs ordinary service passes and checks after each one for reads that can
    // still make progress. It never asks for more data than playback would, and
    // never blocks, so the caller's deadline holds even if the manager stalls.
    class ReadPasses {
    public:
        explicit ReadPasses(StreamManager& streams) : streams_(streams) {}
        // The manager may still complete an abandoned request, so leave it alive.
        ~ReadPasses() { if (posted_) static_cast<void>(request_.release()); }
        ReadPasses(const ReadPasses&) = delete;
        ReadPasses& operator=(const ReadPasses&) = delete;

        // Empty until a pass has completed, then whether the reads had settled.
        std::optional<bool> Poll() {
            std::unique_lock lock(streams_.m_mutex, std::try_to_lock);
            if (!lock.owns_lock()) return std::nullopt;
            if (posted_ && request_->done) {
                posted_ = false;
                return request_->result != VN_OK || ReadsSettledLocked(streams_);
            }
            if (streams_.WorkerState() != StreamWorkerState::Ready) return true;
            if (!posted_) {
                *request_ = {StreamManager::Request::Kind::Reap};
                streams_.m_requests.push_back(request_.get());
                posted_ = true;
                streams_.m_serviceWake.Signal();
            }
            return std::nullopt;
        }

    private:
        StreamManager& streams_;
        std::unique_ptr<StreamManager::Request> request_ =
            std::make_unique<StreamManager::Request>(StreamManager::Request::Kind::Reap);
        bool posted_ = false;
    };

    // Caller holds m_mutex. The manager resizes its reader pools outside that
    // mutex, so lanes and pool widths also need m_ioMutex.
    static bool ReadsSettledLocked(StreamManager& streams) {
        std::lock_guard lock(streams.m_ioMutex);
        const auto growing = [&](const auto& pool) {
            return pool.waiting && pool.width < streams.m_startWidthLimit;
        };
        if (!streams.m_requests.empty() || streams.m_cleanup ||
            growing(streams.m_openReaders) || growing(streams.m_prepareReaders)) return false;
        std::size_t running = 0, steadyRunning = 0, steadyThreads = 0;
        bool steadyQueued = false;
        for (std::size_t i = 0; i < streams.m_ioLanes.size(); ++i) {
            const auto& lane = streams.m_ioLanes[i];
            if (!lane) continue;
            if (i >= static_cast<std::size_t>(streams.FirstSteadyLane())) ++steadyThreads;
            const auto state = lane->state.load(std::memory_order_acquire);
            if (state == 1 || state == 3) return false;
            running += state == 2;
        }
        for (const auto& slot : streams.m_slots) {
            const auto state = slot.io.state.load(std::memory_order_acquire);
            if (state == 3) return false;
            steadyQueued = steadyQueued || state == 1;
            steadyRunning += state == 2;
        }
        // Work queued behind readers that are all held cannot start.
        if (steadyQueued && steadyRunning < steadyThreads) return false;
        return running + steadyRunning <= harkentest::ParkedRead::Count();
    }

    // Mirrors the conditions under which the timeline worker has work to do.
    static bool TimelineSettled() {
        std::unique_lock lock(TimelineControlMutex(), std::try_to_lock);
        if (!lock.owns_lock()) return false;
        const auto* engine = EngineForCurrentOperation();
        const auto* worker = engine ? TimelineWorkerFor(*engine) : nullptr;
        if (!worker || !worker->armed_ || worker->stopping_.load(std::memory_order_acquire) ||
            engine->suspended || engine->callbackFatalSticky || engine->runtimeRecreateRequired ||
            (engine->trace && tracing::Active(engine->trace.get()))) return true;
        return engine->mixer.BlocksRendered() <= engine->scheduleSourceObservedAudioSequence &&
            !(worker->watchingPreparation_ && engine->streams.PreparationAdvanced());
    }

    // The worker tells a paced host from a burst by the time since its last
    // pass. Moving that point back is what a real pause would do.
    static StreamManager* Elapse(std::chrono::microseconds time) {
        std::lock_guard lock(TimelineControlMutex());
        auto* engine = EngineForCurrentOperation();
        if (!engine) return nullptr;
        auto* worker = TimelineWorkerFor(*engine);
        if (worker && worker->lastPass_ != ActionTimelineWorker::Clock::time_point{}) worker->lastPass_ -= time;
        return &engine->streams;
    }

    static bool OpenBackpressured() {
        std::unique_lock lock(TimelineControlMutex(), std::try_to_lock);
        if (!lock) return false;
        const auto* engine = EngineForCurrentOperation();
        const auto* worker = engine ? TimelineWorkerFor(*engine) : nullptr;
        return worker && std::any_of(worker->opens_.begin(), worker->opens_.end(), [](const auto& entry) {
            return entry.job && entry.job->complete.load(std::memory_order_acquire) &&
                entry.job->result == VN_BACKPRESSURE;
        });
    }

    static bool WakeConsumed(const StreamServiceWake& wake) noexcept {
        return !wake.m_pending.load(std::memory_order_acquire);
    }

    static bool Stopping(StreamManager& streams) {
        std::lock_guard lock(streams.m_mutex);
        return streams.m_shutdown;
    }
};

} // namespace harken::detail

namespace harkentest {

template<class Predicate> bool WaitFor(Predicate ready, std::chrono::milliseconds limit = std::chrono::seconds(4)) {
    const auto until = std::chrono::steady_clock::now() + limit;
    while (!ready()) {
        if (std::chrono::steady_clock::now() >= until) return ready();
        std::this_thread::yield();
    }
    return true;
}

enum class TimelineGate { Free, HeldByCaller };

// Stands in for the time between two pulls of a paced host. Background work
// runs until it is finished or deliberately held, and the engine sees the
// interval as elapsed. No wall-clock time is spent once everything is idle.
inline void ElapseHostTime(std::chrono::microseconds time, TimelineGate gate = TimelineGate::Free) {
    using Access = harken::detail::HostPacingTestAccess;
    auto* streams = Access::Elapse(time);
    if (!streams) return;
    // A stalled worker fails the test once instead of once per audio block.
    const auto limit = testing::Test::HasFailure() ? std::chrono::milliseconds(5) : std::chrono::seconds(4);
    Access::ReadPasses passes(*streams);
    // Reads and the timeline can start each other's work, so both must be idle
    // after two passes in a row.
    bool confirmed = false;
    EXPECT_TRUE(WaitFor([&] {
        const auto reads = passes.Poll();
        if (!reads) return false;
        const bool idle = *reads && (gate == TimelineGate::HeldByCaller || Access::TimelineSettled());
        return std::exchange(confirmed, idle) && idle;
    }, limit)) << "background work did not settle";
    Access::Elapse(time);
}

inline void ElapseHostFrames(std::uint64_t frames, std::uint32_t sampleRate = 48000) {
    ElapseHostTime(std::chrono::microseconds(frames * 1000000 / sampleRate));
}

} // namespace harkentest
