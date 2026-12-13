#pragma once

#include "../PlayableRuntime.h"

namespace harken {
struct ContainerPlaybackRow;
struct EngineOrdinaryChildHandoff;
struct PlayableInstanceView;

// Yield lets the caller continue processing. Wait retains the current frontier
// and consumes this service pass without admitting a different successor.
enum class LoopStep { Yield, Wait, Adopt, Select, Complete, Reject };

struct LoopDecision {
    LoopStep step;
    PlayableControlReason reason = PlayableControlReason::None;
};

LoopDecision DecideContainerLoop(const PlayableInstanceView& instance,
                                 const ContainerPlaybackRow& playback,
                                 const EngineOrdinaryChildHandoff* next) noexcept;
} // namespace harken
