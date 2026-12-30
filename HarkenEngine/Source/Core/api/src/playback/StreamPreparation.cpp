#include "../schedule/TimelineWorker.h"
#include "StreamPreparation.h"
#include "harken/media/DeferredStreamBatch.h"

namespace harken::detail {
VnResult ActionTimelineWorker::ResolveStream(const PackPartitionLease& lease, const std::shared_ptr<const PackMediaRange>& range,
                       StreamManager::StreamFacts* facts, std::shared_ptr<const PackMediaRange>* prepared) {
    const auto record = currentDeferred_ ? currentDeferred_->record : ActionDeferredRecordToken{};
    const auto resolve = [&](std::shared_ptr<StreamManager::SourceOpen>& job) {
        bool waiting = false;
        auto result = engine_.streams.ResolvePackSource(range, facts, prepared, &job, &waiting);
        // A busy resolver relinquishes the job. Replace it before the group
        // checks readiness so completed siblings cannot conceal this retry.
        if (currentDeferred_ && waiting && !job)
            result = engine_.streams.ResolvePackSource(range, facts, prepared, &job, &waiting);
        if (currentDeferred_) {
            currentDeferred_->waitingForOpen |= waiting;
            currentDeferred_->capacityBlocked |= result == VN_BACKPRESSURE && !waiting;
        }
        return result;
    };
    auto it = std::find_if(opens_.begin(), opens_.end(), [&](const PendingOpen& entry) {
        return entry.job->input == range && entry.record.slot == record.slot &&
            entry.record.generation == record.generation &&
            (record.Valid() || entry.lease.leaseToken == lease.leaseToken);
    });
    if (it != opens_.end()) {
        const auto result = resolve(it->job);
        if (result == VN_OK && !it->record.Valid() && range->external) {
            // Selection rollback destroys the local voice, including its lease.
            // Keep the range through stream-floor retries and sibling opens.
            it->preparation = *prepared;
            it->fileIndex = facts->fileIndex;
            it->sourceGeneration = facts->sourceGeneration;
        } else if (!it->job || (result != VN_BACKPRESSURE && !it->record.Valid())) {
            if (it->job) it->job->cancelled.store(true, std::memory_order_release);
            opens_.erase(it);
        }
        return result;
    }
    if (!armed_) return engine_.streams.ResolvePackSource(range, facts, prepared);
    std::shared_ptr<StreamManager::SourceOpen> job;
    const auto result = resolve(job);
    if (job) {
        // Delayed actions and embedded codecs may open only during service.
        tracing::MarkAsyncMedia(engine_.trace.get());
        try { opens_.push_back({record, lease, job}); }
        catch (...) {
            job->cancelled.store(true, std::memory_order_release);
            return VN_OUT_OF_MEMORY;
        }
    }
    return result;
}

bool ActionTimelineWorker::OpenCompleted(ActionDeferredRecordToken record) const noexcept {
    bool found = false;
    ActionDeferredRecord held{};
    if (record.Valid() && engine_.actionDeferredRecords.Capture(record, &held) &&
        held.playInputs && held.playInputs->prebuffer && held.playInputs->prebuffer->HasReadiness()) {
        // A completed header does not guarantee that every selected leaf has
        // enough decoded samples for this boundary. Faults settle on claim.
        if (held.playInputs->prebuffer->Readiness() == VN_BACKPRESSURE) return false;
        found = true;
    }
    for (const auto& entry : opens_) {
        if (entry.record.slot != record.slot || entry.record.generation != record.generation) continue;
        if (!entry.job->complete.load(std::memory_order_acquire) || entry.job->result == VN_BACKPRESSURE)
            return false;
        found = true;
    }
    return found;
}

void ActionTimelineWorker::PruneUnselectedOpens(ActionDeferredRecordToken record,
    const PackPartitionLease& lease, std::uint32_t playCount) noexcept {
    // The surviving direct Sounds can share a source, including the
    // stopped Sound's range. A composite can still select it on retry.
    std::erase_if(opens_, [&](const PendingOpen& entry) {
        if (entry.record.slot != record.slot || entry.record.generation != record.generation) return false;
        for (std::uint32_t i = 0; i < playCount; ++i) {
            const auto& target = engine_.actionStepPlanScratch[i].step->target;
            PCMRegistry::PackReference reference;
            if (target.kind != ActionTargetKindV1::Sound ||
                engine_.packs.LookupExactClosureReference(lease.resourceClosureToken, target.stableId,
                    engine_.registry, &reference) != VN_OK || reference.Range() == entry.job->input) return false;
        }
        entry.job->cancelled.store(true, std::memory_order_release);
        return true;
    });
}

void ActionTimelineWorker::CancelOpens() noexcept {
    for (auto& entry : opens_) entry.job->cancelled.store(true, std::memory_order_release);
    opens_.clear();
}

void ActionTimelineWorker::PruneOpens() noexcept {
    if (opens_.empty()) return;
    std::erase_if(opens_, [&](const PendingOpen& entry) {
        if (entry.record.Valid()) {
            ActionDeferredRecord record{};
            ActionFiringSnapshot firing{};
            if (engine_.actionDeferredRecords.Capture(entry.record, &record) &&
                engine_.actionFirings.Capture(record.firing, &firing) &&
                firing.cancellationEpoch == record.ownerCancellationEpoch &&
                firing.state == ActionFiringState::Active) return false;
        } else if (engine_.packComposition.ValidateLease(entry.lease) == VN_OK &&
                   (!entry.preparation || engine_.streams.NeedsPreparationLease(
                       entry.fileIndex, entry.sourceGeneration))) return false;
        entry.job->cancelled.store(true, std::memory_order_release);
        return true;
    });
}

VnResult ResolveScheduledStream(Engine& engine, const PackPartitionLease& lease,
                                const std::shared_ptr<const PackMediaRange>& range,
                                StreamManager::StreamFacts* facts,
                                std::shared_ptr<const PackMediaRange>* prepared) {
    std::shared_ptr<const PackMediaRange> pin;
    if (auto* probe = ImmediateMediaProbe::For(engine); probe && engine.streams.NeedsAsyncOpen(range, pin)) {
        probe->cold = true;
        return VN_BACKPRESSURE;
    }
    auto* worker = ActionTimelineWorker::CurrentService();
    return worker ? worker->ResolveStream(lease, range, facts, prepared)
                  : engine.streams.ResolvePackSource(range, facts, prepared);
}
} // namespace harken::detail
