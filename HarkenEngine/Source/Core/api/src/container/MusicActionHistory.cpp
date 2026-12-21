#include "MusicActionHistory.h"
#include "MusicRuntime.h"
#include "../action/ActionAdmissionPlan.h"
#include "../action/ActionReservation.h"
#include "../action/ActionSelection.h"
#include "../action/ImmediatePlan.h"

namespace harken_api {
namespace mu = harken::music;

VnResult MusicResetKey(harken::Engine& engine, const harken::PackPartitionLease& lease,
    const harken::ActionStepProgramViewV1& step, VnEmitterHandle emitter, mu::SelectionKey* out) noexcept {
    if (!lease.leaseToken) return VN_UNKNOWN_ID;
    harken::PackPlaybackView view;
    if (!engine.packComposition.PlaybackViewAtLease(lease, &view)) return VN_BAD_PACK;
    mu::ResolvedNode node;
    const auto status = ResolveActionMusicTarget(view, step.target, node);
    if (status != VN_OK) return status;
    if (node.handle->self.kind != harken::PlayableKindV1::Container ||
        node.handle->detail >= node.program->containers.size()) return VN_BAD_PACK;
    if (step.scope != harken::ActionScopeV1::Global &&
        (step.scope != harken::ActionScopeV1::Emitter || !emitter)) return VN_INVALID_ARG;
    mu::Identity identity{};
    identity.world = lease.compositeGeneration;
    identity.project = view.ProjectId();
    identity.emitter = emitter;
    auto key = mu::SelectionKeyFor(identity, node);
    // An explicitly scoped reset must never clear a different scope.
    key.memoryScope = step.scope == harken::ActionScopeV1::Global ?
        harken::MemoryScopeV1::Global : harken::MemoryScopeV1::Emitter;
    key.scope = key.memoryScope == harken::MemoryScopeV1::Global ? 0 : emitter;
    if (out) *out = key;
    return VN_OK;
}

VnResult PrepareMusicResets(ImmediateActionPlan& plan) noexcept try {
    if (!plan.musicResetCount) return VN_OK;
    auto& engine = *plan.engine;
    auto& session = EnsureMusicSession(engine);
    const auto sequence = ActionPlanCommitSequence(plan, engine.logicCommits.Current());
    if (!sequence) return VN_RUNTIME_RECREATE_REQUIRED;
    // The same candidate history is used by all plays in this Action. A
    // rejected sibling cannot invalidate a reservation of an older Action.
    auto working = std::make_shared<mu::SelectionHistory>(session.history);
    std::uint32_t count = 0;
    for (std::uint32_t i = 0; i < plan.stepCount; ++i) {
        const auto& p = engine.actionStepPlanScratch[i];
        if (p.deferred || p.container || p.step->opcode != harken::ActionOpcodeV1::Reset) continue;
        const auto& firing = engine.actionFiringPlanScratch[p.firingIndex];
        mu::SelectionReset reset;
        const auto resolved = MusicResetKey(engine, firing.owner.pack, *p.step, plan.emitter, &reset.key);
        if (resolved != VN_OK) return resolved;
        reset.mixFrame = p.deferredFrame ? p.deferredFrame :
            plan.admittedImmediateFrame ? plan.admittedImmediateFrame : ActionImmediateStartFrame(engine);
        reset.commitSequence = sequence;
        reset.executionOrdinal = p.executionOrdinal;
        const auto result = mu::ReserveSelectionReset(reset, *working);
        if (result != VN_OK) return result;
        ++count;
    }
    if (count != plan.musicResetCount) return VN_DEVICE_ERROR;
    plan.musicHistory = std::move(working);
    return VN_OK;
} catch (...) {
    harken::detail::RecordCurrentLogicAllocFailure(harken::detail::LogicAllocSite::EngineStorage);
    return VN_OUT_OF_MEMORY;
}

void CommitMusicHistory(ImmediateActionPlan& plan) noexcept {
    if (!plan.musicHistory) return;
    plan.engine->musicSession->history = std::move(*plan.musicHistory);
    plan.musicHistory.reset();
}

VnResult ScheduleDeferredMusicReset(harken::Engine& engine, const harken::ActionDeferredRecord& record,
    harken::LogicCommitSequence sequence) noexcept try {
    mu::SelectionReset reset;
    const auto status = MusicResetKey(engine, record.targetPackLease, record.step, record.emitter, &reset.key);
    if (status != VN_OK) return status;
    reset.mixFrame = record.intendedBoundaryFrame;
    reset.commitSequence = sequence;
    reset.executionOrdinal = record.executionOrdinal;
    return mu::ReserveSelectionReset(reset, EnsureMusicSession(engine).history);
} catch (...) {
    harken::detail::RecordCurrentLogicAllocFailure(harken::detail::LogicAllocSite::EngineStorage);
    return VN_OUT_OF_MEMORY;
}
} // namespace harken_api
