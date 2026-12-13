#pragma once

#include "../playback/PlaybackTypes.h"

namespace harken {
bool ActionDeferredOwnerCurrent(const Engine& engine,
                                const ActionDeferredRecord& record) noexcept;

ActionFiringStepResult DeferredActionResult(
    const ActionDeferredRecord& record, ActionStepState state,
    VnResult result, ActionTerminalReason reason) noexcept;

bool ReleaseActionDeferredTargetLease(
    Engine& engine, ActionDeferredRecordToken token,
    const ActionDeferredRecord& record) noexcept;

bool RetryActionDeferredClaim(
    Engine& engine, DeferredIntentToken poolToken,
    ActionDeferredRecordToken recordToken,
    std::uint64_t retryQuantum) noexcept;

bool TransitionActionDeferredStep(
    Engine& engine, const ActionDeferredRecord& record,
    const ActionFiringStepResult& result) noexcept;

bool CancelActionDeferredTree(Engine& engine,
                              ActionFiringHandle root) noexcept;

} // namespace harken
