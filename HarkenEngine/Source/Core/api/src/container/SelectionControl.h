#pragma once

#include "../playback/PlaybackTypes.h"

namespace harken {
bool PendingVariableReplacementEmptyCensus(const EngineActionPlayScratch& child) noexcept;

QueueResetStatusV1 ApplyQueueReset(Engine& engine,
                                   const QueueResetTargetV1& target,
                                   LogicCommitSequence sequence,
                                   bool* outIdempotent,
                                   const MonitorControlCause& cause = {},
                                   std::uint32_t stepIndex = UINT32_MAX,
                                   bool* generationExhausted = nullptr) noexcept;

} // namespace harken
