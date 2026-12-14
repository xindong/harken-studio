#include "RandomSequencePlayback.h"
#include "../Engine.h"

namespace harken {
LoopDecision DecideContainerLoop(const PlayableInstanceView& instance,
                                 const ContainerPlaybackRow& playback,
                                 const EngineOrdinaryChildHandoff* next) noexcept {
    constexpr LoopDecision refused{LoopStep::Reject, PlayableControlReason::StartRefused};
    constexpr LoopDecision stale{LoopStep::Reject, PlayableControlReason::ContentRevision};
    if (!instance.live || playback.expectedScheduleEpoch != instance.scheduleEpoch) return stale;
    if (instance.terminalOutcome.kind != PlayableTerminalKind::None &&
        instance.terminalOutcome.kind != PlayableTerminalKind::NaturalCompletion) return refused;

    if (playback.loopLimit != 0 && playback.completedSelections >= playback.loopLimit) {
        if (playback.activeChild != 0 || playback.lastConsumedOutcomeOrdinal == 0) return refused;
        return {LoopStep::Complete};
    }
    if (playback.phase != ContainerPlaybackPhase::WaitingForNextFrontier ||
        playback.activeChild != 0) return {LoopStep::Yield};
    if (playback.lastConsumedOutcomeOrdinal == 0) return refused;
    if (!next) return {LoopStep::Select};
    if (next->predecessor != playback.lastConsumedChild ||
        next->predecessorEpoch != playback.lastConsumedChildEpoch) return stale;
    if (next->published.empty() || next->withdrawFrom == 0) return {LoopStep::Wait};
    return {LoopStep::Adopt};
}
} // namespace harken
