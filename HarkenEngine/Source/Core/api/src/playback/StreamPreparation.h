#pragma once

#include "../Engine.h"

namespace harken::detail {
#if defined(HARKEN_TEST_PACK_RESOURCE_OBSERVATION)
void ObserveVariableRollbackSnapshotForTest(Engine& engine, EngineActionPlayScratch& scratch);
void ObserveDirectStartPublicationForTest(Engine& engine, EnginePlayableServiceRow& row);
#endif

// A private Action reservation may resolve resident and already opened
// media, but must not perform cold I/O on the submitting thread.
class ImmediateMediaProbe {
public:
    explicit ImmediateMediaProbe(Engine& engine) noexcept : engine_(&engine), outer_(active_) {
        active_ = this;
    }
    ~ImmediateMediaProbe() { active_ = outer_; }
    ImmediateMediaProbe(const ImmediateMediaProbe&) = delete;
    ImmediateMediaProbe& operator=(const ImmediateMediaProbe&) = delete;
    static ImmediateMediaProbe* For(const Engine& engine) noexcept {
        return active_ && active_->engine_ == &engine ? active_ : nullptr;
    }
    bool cold = false;
    StreamManager::ReplacementRequest* initial = nullptr;
private:
    const Engine* engine_;
    ImmediateMediaProbe* outer_;
    inline static thread_local ImmediateMediaProbe* active_ = nullptr;
};

VnResult ResolveScheduledStream(Engine& engine, const PackPartitionLease& lease,
                                const std::shared_ptr<const PackMediaRange>& range,
                                StreamManager::StreamFacts* facts,
                                std::shared_ptr<const PackMediaRange>* prepared);
} // namespace harken::detail
