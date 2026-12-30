#pragma once

#include "../Engine.h"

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
    std::uint64_t retryQuantum, bool waitingForOpen = false) noexcept;

bool TransitionActionDeferredStep(
    Engine& engine, const ActionDeferredRecord& record,
    const ActionFiringStepResult& result) noexcept;

bool StopAllActionTrees(Engine& engine, const MonitorControlCause& cause) noexcept;

bool CancelActionDeferredTree(Engine& engine,
                              ActionFiringHandle root) noexcept;

} // namespace harken
