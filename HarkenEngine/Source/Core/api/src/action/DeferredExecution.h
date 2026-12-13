#pragma once

#include "../playback/PlaybackTypes.h"

namespace harken {
SelectionMemoryStatusV1 ApplySelectionMemoryReset(
    Engine& engine, const SelectionMemoryKeyV1& key,
    LogicCommitSequence sequence, std::uint32_t eventIndex,
    std::uint64_t executeFrame, bool* outIdempotent,
    const MonitorControlCause& cause = {},
    std::uint32_t stepIndex = UINT32_MAX) noexcept;

ActionTerminalReason ActionDeferredTerminalReason(VnResult result) noexcept;

TimelineDeferredMaterializeStatus MaterializeActionDeferredClaim(
    Engine& engine, const DeferredIntentClaim& claim,
    std::uint64_t currentQuantum,
    std::uint64_t* newPageStartBlocker) noexcept;

enum class ActionDeferredCancelMatch : std::uint8_t {
    Tree = 0,
    DirectWorld = 1,
    Emitter = 2,
    All = 3,
};

bool CancelActionDeferred(Engine& engine, ActionDeferredCancelMatch match,
                          std::uint64_t value,
                          ActionTerminalReason reason) noexcept;

bool DrainCancelledActionDeferredClaims(Engine& engine) noexcept;

} // namespace harken
