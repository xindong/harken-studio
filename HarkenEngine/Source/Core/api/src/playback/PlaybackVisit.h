#pragma once

#include "../Engine.h"
#include "../HarkenApiInternal.h"
#include "../container/FrontierPath.h"
#include "ChildHandoff.h"
#include "ServicePreparation.h"

namespace harken_api {

// One stack-bound visit. References remain valid only while the coordinator
// owns the control lane. No visit state is retained by the render thread.
struct PlaybackVisit {
    harken::Engine& engine;
    harken::EnginePlayableServiceRow& row;
    std::uint64_t observedAudioSequence;
    std::uint64_t* blockingFrame;
    std::uint64_t* requiredPublicationFrame;
    std::uint64_t blockFrames;
    harken::EnginePlayableServiceReference& repeatedService;
    harken::EnginePlayableServiceReference& previousService;
    std::uint32_t& queueSettlementPasses;
    harken::EnginePlayableServiceReference currentService;
    bool hasScheduleAggregateAncestor{};
    harken::EnginePlayableServiceRow* aggregateParent{};
    const harken::EngineScheduleAggregateChild* ownedScheduleChild{};
    bool startedRootSound{};
    PlayableStorageBases storageBases{};

    void blockAt(std::uint64_t frame) const noexcept {
        if (blockingFrame != nullptr) {
            *blockingFrame = std::min(*blockingFrame, frame);
        }
    }
    void blockPublication() const noexcept { blockAt(row.startFrame); }
    void requirePublication(std::uint64_t frame) const noexcept {
        if (requiredPublicationFrame != nullptr) {
            *requiredPublicationFrame =
                std::max(*requiredPublicationFrame,
                    hasScheduleAggregateAncestor || row.scheduleVariableChildren != nullptr
                    ? RollingPlayablePublicationFrame(engine, observedAudioSequence, frame) : frame);
        }
    }
    void requireRollingPublication(std::uint64_t frame) const noexcept {
        // A live arrival can retain WindowStart. Follow actual audio while
        // leaving later completion pages available for atomic replacement.
        requirePublication(RollingPlayablePublicationFrame(engine, observedAudioSequence, frame));
    }
};

// Next finishes this visit, including any deferral or explicitly queued
// repeat. Proceed runs the next operation on the very same service.
enum class RowStep { Proceed, Next, Abort };

} // namespace harken_api
