#include "TimelineWorker.h"
#include "../HarkenApiInternal.h"
#include "../MonitorSeam.h"
#include "../playback/StreamPreparation.h"

namespace harken::detail {
namespace {
thread_local bool g_onTimelineWorker = false;
}

bool OnTimelineWorker() noexcept { return g_onTimelineWorker; }

std::uint64_t HandoffReserve(const Engine& engine) noexcept {
    return std::min<std::uint64_t>(engine.config.scheduleHorizonFrames / 4u,
                                   engine.config.mixRate.SampleRate() / 10u);
}

std::uint64_t HandoffArmLead(const Engine& engine) noexcept {
    const auto lead = std::uint64_t{engine.timelinePool.PublishLeadQuanta()};
    return (lead + std::max(lead, 2 * engine.controlUpdateQuanta)) * engine.config.blockFrames;
}

ActionTimelineWorker::~ActionTimelineWorker() {
    // Admission is normally revoked under control. An unpublished worker
    // can also be destroyed directly during initialization rollback.
    stopping_.store(true, std::memory_order_release);
    wake_.Signal();
    thread_.join();
    CancelOpens();
}

void ActionTimelineWorker::RequestStop() noexcept {
    if (stopping_.exchange(true, std::memory_order_acq_rel)) return;
    Disarm();
    // A callback may still hold the wake pointer. Keep it and any
    // pending opens alive for the next control pass and normal teardown.
    wake_.Signal();
}

void ActionTimelineWorker::Arm() noexcept {
    if (stopping_.load(std::memory_order_acquire)) return;
    armed_ = true;
    engine_.mixer.SetTimelineWake(&wake_);
}

bool ActionTimelineWorker::CanResumePreparation() const noexcept {
    return armed_ && !stopping_.load(std::memory_order_acquire) && !engine_.callerOwnsTimeline &&
        !(engine_.trace && tracing::Active(engine_.trace.get()));
}

void ActionTimelineWorker::WatchPreparation() noexcept {
    if (!watchingPreparation_) engine_.streams.WatchPreparation();
    watchingPreparation_ = true;
}

void ActionTimelineWorker::BeginPass(std::uint64_t rendered) noexcept {
    watchingPreparation_ = false;
    if (!armed_ || !engine_.config.hostDevice) return;
    const auto now = Clock::now();
    if (rendered != lastRendered_) {
        const auto elapsed = rendered > lastRendered_ ? rendered - lastRendered_ : 0;
        const auto blocks = std::min<std::uint64_t>(elapsed, PullLead());
        burst_ = !OnTimelineWorker() && lastPass_ != Clock::time_point{} &&
            now - lastPass_ < burstInterval_ * static_cast<std::int64_t>(blocks);
    }
    lastRendered_ = rendered;
    if (requestedThrough_ <= engine_.timelinePool.PublishCutoffFrame()) requestedThrough_ = 0;
    InvalidateOffer();
}

std::uint64_t ActionTimelineWorker::RequestedCutoff(std::uint64_t requested) noexcept {
    if (!burst_ && !requestedThrough_) return requested;
    // Reapply the ordinary deferred/aggregate blockers on each pass.
    requestedThrough_ = std::max(requestedThrough_, requested);
    return requestedThrough_;
}

std::uint64_t ActionTimelineWorker::Offer(std::uint64_t safe, std::uint64_t frame) noexcept {
    if (!armed_ || !engine_.config.hostDevice) return safe;
    // Measure from completed preparation. A costly pass is not a slow host.
    lastPass_ = Clock::now();
    offeredThrough_ = safe;
    const auto block = std::uint64_t{engine_.config.blockFrames};
    const auto lead = std::uint64_t{engine_.timelinePool.PublishLeadQuanta()};
    // Once the handoff enters the ordinary preparation interval, give
    // it the same protection as a paced handoff, even if the worker
    // does not get another turn before a short host stall.
    if (safe <= frame || safe - frame <= HandoffReserve(engine_) + HandoffArmLead(engine_)) return safe;
    // A prepared nested Queue can extend far beyond the publication
    // lead even at normal speed. Keep those pages writable for new
    // Actions and recheck all blockers before publishing them.
    requestedThrough_ = std::max(requestedThrough_, safe);
    return frame + lead * block;
}

std::uint64_t ActionTimelineWorker::PullLead() const noexcept {
    const auto lead = engine_.timelinePool.PublishLeadQuanta();
    return lead + std::max(1u, lead / 2u);
}

void ActionTimelineWorker::DisarmIfIdle() noexcept {
    PruneOpens();
    if (engine_.playableInstances.LiveCount() || engine_.actionDeferredRecords.LiveCount() ||
        engine_.activeImmediateEntryAttemptCount) return;
    Disarm();
}

void ActionTimelineWorker::Disarm() noexcept {
    engine_.mixer.SetTimelineWake(nullptr);
    armed_ = false;
    watchingPreparation_ = false;
    burst_ = false;
    requestedThrough_ = 0;
    lastPass_ = {};
    InvalidateOffer();
}

void ActionTimelineWorker::Run() noexcept {
    g_onTimelineWorker = true;
    bool retry = false;
    while (!stopping_.load(std::memory_order_acquire)) {
        // A consumed wake still owns the last rendered block if the caller
        // holds the gate. Keep it pending without blocking stop requests.
        if (!wake_.Wait(std::chrono::milliseconds(retry ? 1 : 1000)) && !retry) continue;
        std::unique_lock lock(TimelineControlMutex(), std::try_to_lock);
        retry = !lock.owns_lock();
        if (retry || stopping_.load(std::memory_order_acquire) || !armed_) continue;
        if (engine_.suspended || engine_.callbackFatalSticky || engine_.runtimeRecreateRequired ||
            (engine_.trace && tracing::Active(engine_.trace.get())) ||
            engine_.gameOutputStartup.Opening()) continue;

        const auto rendered = engine_.mixer.BlocksRendered();
        // A completed read on the observed block is not another host pull.
        // Service it without waiting for the burst timer or resetting cadence.
        const auto observed = engine_.scheduleSourceObservedAudioSequence;
        const bool preparation = rendered == observed && watchingPreparation_ &&
            engine_.streams.PreparationAdvanced();
        if (!preparation && rendered <= observed) {
            DisarmIfIdle();
            continue;
        }
        try {
            if (!preparation && engine_.config.hostDevice && Clock::now() - lastPass_ < burstInterval_) {
                // The host is pulling a burst. Never race its next
                // preparation pass or change its measured update cadence.
                // If the caller falls behind, release only the already
                // checked prefix from its most recent control operation.
                if (rendered - engine_.scheduleSourceObservedAudioSequence > PullLead() &&
                    offeredThrough_ > engine_.timelinePool.PublishCutoffFrame()) {
                    engine_.timelineService->PublishOffer(offeredThrough_);
                    InvalidateOffer();
                }
                // A burst may end on this block without another signal.
                retry = true;
                continue;
            }
            // Consume only audio-clock work. Notifications, user logs,
            // pending pack revisions and game controls stay on Vn_Update.
            monitor::IdentityMutationScope identity;
            engine_.commands.ReclaimGroupStops();
            // A transferred ring must be promoted after prebuffering even
            // if the game stops pumping updates before the scheduled start.
            engine_.streams.ServiceTransferredPreparations();
            engine_.variables.AcknowledgeFinishedTimelineReadUses(rendered);
            const auto block = engine_.config.blockFrames;
            const auto frame = rendered > UINT64_MAX / block ? UINT64_MAX : rendered * block;
            engine_.selectionMemory.ApplyDue(frame);
            engine_.queueInstances.ApplyDue(frame);
            engine_.timelineService->Service();
            // A prepared source remains invisible to the audio thread
            // until its command range has been accepted.
            engine_.AcceptSourceCommandPublications();
            DisarmIfIdle();
        } catch (...) {
            engine_.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
        }
    }
}

} // namespace harken::detail
