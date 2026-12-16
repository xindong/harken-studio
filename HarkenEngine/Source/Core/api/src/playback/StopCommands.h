#pragma once

#include "../Engine.h"
#include "../HarkenApiInternal.h"

namespace harken {

TimelineArmOperationDisposition WithdrawOrdinarySelection(Engine& engine,
    const EngineOrdinaryChildHandoff& handoff, std::size_t first) noexcept;

struct PreparedPlayableStopCommands {
    PlayableInstanceHandle root = 0;
    std::uint64_t epoch = 0;
    std::vector<CommandRecord> commands;
    bool ready = false;
};

} // namespace harken

namespace harken::detail {

bool HasTimelineWorker(const Engine& engine) noexcept;

} // namespace harken::detail
