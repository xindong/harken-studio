#pragma once

#include "../Engine.h"
#include "harken/core/MusicPlan.h"

namespace harken_api {
struct ImmediateActionPlan;

harken::EngineMusicSession& EnsureMusicSession(harken::Engine& engine);
VnResult MusicResetKey(harken::Engine&, const harken::PackPartitionLease&,
    const harken::ActionStepProgramViewV1&, VnEmitterHandle, harken::music::SelectionKey* out = nullptr) noexcept;

VnResult PrepareMusicResets(ImmediateActionPlan& plan) noexcept;
void CommitMusicHistory(ImmediateActionPlan& plan) noexcept;
VnResult ScheduleDeferredMusicReset(harken::Engine& engine, const harken::ActionDeferredRecord& record,
    harken::LogicCommitSequence sequence) noexcept;
} // namespace harken_api
