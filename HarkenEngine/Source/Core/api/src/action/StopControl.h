#pragma once

#include "../Engine.h"
#include "../HarkenApiInternal.h"
#include "../control/VoiceStopPlan.h"

namespace harken_api {

const harken::PackComposition::PublishedOwner* FindPublishedOwner(
    const harken::PackComposition::PublishedView& published,
    std::uint64_t packStableId);

VnResult AccumulatePlayableStop(harken::Engine& engine, harken::EngineActionStopScratch& scratch,
    std::uint32_t fadeMs, bool aggregate, std::uint32_t& commands, std::uint32_t& cancellations);

bool CommitPlayableStop(harken::Engine& engine, const harken::EngineActionStopScratch& scratch,
    std::uint32_t fadeMs, const harken::MonitorControlCause& cause, CapturedGroupStop* group = nullptr);

VnResult StopEmitterPlayablesCore(harken::Engine& engine, VnEmitterHandle emitter,
                                std::uint32_t fadeMs, std::uint32_t directCommandCount,
                                const harken::MonitorControlCause& cause, CapturedGroupStop& group);

VnResult StopAllPlayablesCore(harken::Engine &engine, std::uint32_t fadeMs,
                              std::uint32_t directCommandCount, const harken::MonitorControlCause& cause,
                              CapturedGroupStop& group);

} // namespace harken_api
