#pragma once

#include "../Engine.h"
#include <harken/core/StreamServiceWake.h>
#include <chrono>
#include <mutex>
#include <thread>

namespace harken::detail {
std::uint64_t HandoffReserve(const Engine& engine) noexcept;
std::uint64_t HandoffArmLead(const Engine& engine) noexcept;
std::recursive_mutex& TimelineControlMutex() noexcept;

// Only the control lane may change timeline ownership. The render thread
// signals progress after publishing a block and never waits for the worker.
class ActionTimelineWorker {
public:
    explicit ActionTimelineWorker(Engine& engine)
        : engine_(engine), thread_([this] { Run(); }) {}

    ~ActionTimelineWorker();

    struct DeferredScope {
        explicit DeferredScope(ActionDeferredRecordToken token)
            : previous(currentDeferred_), record(token) { currentDeferred_ = this; }
        ~DeferredScope() { currentDeferred_ = previous; }
        DeferredScope* previous;
        ActionDeferredRecordToken record;
        bool waitingForOpen = false;
        bool capacityBlocked = false;
    };

    static bool WaitingForOpen(ActionDeferredRecordToken record) noexcept {
        return currentDeferred_ && currentDeferred_->record.slot == record.slot &&
            currentDeferred_->record.generation == record.generation &&
            currentDeferred_->waitingForOpen && !currentDeferred_->capacityBlocked;
    }

    bool OpenCompleted(ActionDeferredRecordToken record) const noexcept;
    void PruneUnselectedOpens(ActionDeferredRecordToken record,
                              const PackPartitionLease& lease, std::uint32_t playCount) noexcept;

    struct ServiceScope {
        explicit ServiceScope(ActionTimelineWorker* worker) : previous(currentService_) {
            // Trace controls when service runs, not where an external read executes.
            currentService_ = worker && (worker->armed_ || !worker->opens_.empty()) ? worker : nullptr;
        }
        ~ServiceScope() { currentService_ = previous; }
        ActionTimelineWorker* previous;
    };

    static ActionTimelineWorker* CurrentService() noexcept { return currentService_; }

    VnResult ResolveStream(const PackPartitionLease& lease, const std::shared_ptr<const PackMediaRange>& range,
                           StreamManager::StreamFacts* facts, std::shared_ptr<const PackMediaRange>* prepared);

    void CancelOpens() noexcept;

    void PruneOpens() noexcept;

    void RequestStop() noexcept;

    void Arm() noexcept;
    bool CanResumePreparation() const noexcept;
    void WatchPreparation() noexcept;

    // During offline pulls several audio blocks can pass in the time
    // needed to prepare one successor. Do the costly preparation while
    // the host is servicing the timeline, but keep later pages writable.
    void BeginPass(std::uint64_t rendered) noexcept;

    bool Burst() const noexcept { return burst_; }

    std::uint64_t RequestedCutoff(std::uint64_t requested) noexcept;

    std::uint64_t Offer(std::uint64_t safe, std::uint64_t frame) noexcept;

    // Any intervening control operation may change the safe cutoff.
    void InvalidateOffer() noexcept { offeredThrough_ = 0; }
    void ResetPublication() noexcept { requestedThrough_ = offeredThrough_ = 0; }

private:
    friend struct HostPacingTestAccess;
    using Clock = std::chrono::steady_clock;

    std::uint64_t PullLead() const noexcept;

    void DisarmIfIdle() noexcept;

    void Disarm() noexcept;

    void Run() noexcept;

    Engine& engine_;
    // Below one quarter of a block period, a host can outrun preparation.
    const std::chrono::microseconds burstInterval_{
        250000ull * engine_.config.blockFrames / engine_.config.mixRate.SampleRate()};
    Clock::time_point lastPass_{};
    std::uint64_t lastRendered_ = 0;
    std::uint64_t requestedThrough_ = 0;
    std::uint64_t offeredThrough_ = 0;
    struct PendingOpen {
        ActionDeferredRecordToken record;
        PackPartitionLease lease;
        std::shared_ptr<StreamManager::SourceOpen> job;
        std::shared_ptr<const PackMediaRange> preparation{};
        std::uint32_t fileIndex = 0;
        std::uint64_t sourceGeneration = 0;
    };
    inline static thread_local ActionTimelineWorker* currentService_ = nullptr;
    inline static thread_local DeferredScope* currentDeferred_ = nullptr;
    std::vector<PendingOpen> opens_;
    bool armed_ = false;
    bool watchingPreparation_ = false;
    bool burst_ = false;
    StreamServiceWake& wake_ = engine_.streams.TimelineWake();
    std::atomic<bool> stopping_{false};
    std::thread thread_;
};

void ArmTimelineWorker() noexcept;
ActionTimelineWorker* TimelineWorkerFor(const Engine& engine) noexcept;
} // namespace harken::detail
