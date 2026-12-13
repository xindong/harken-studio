#pragma once

#include "../Engine.h"
#include "../HarkenApiInternal.h"
#include "../container/TrackPlayback.h"
#include "../control/Audibility.h"
#include "../playback/ChildHandoff.h"
#include "../playback/InitialFrontier.h"
#include "../schedule/MaterializedSchedule.h"

namespace harken_api {

template <typename LiveMatch, typename PendingMatch, typename ParkedMatch>
bool StopTargetSetTouchesGuardedVoice(harken::Engine& engine,
                                      LiveMatch&& liveMatch,
                                      PendingMatch&& pendingMatch,
                                      ParkedMatch&& parkedMatch) {
    bool blocked = false;
    engine.ledger.ForEachLive(
        [&](VnVoiceHandle render, std::uint32_t, std::uint64_t, bool) {
            if (blocked || !liveMatch(render)) {
                return;
            }
            harken::CompletionMutationBinding binding{};
            blocked =
                !engine.ledger.CaptureCompletionMutationForRender(render,
                                                                   &binding) ||
                CompletionMutationBindingBlocks(engine, binding);
        });
    for (const auto& rec : engine.pendingStarts) {
        if (blocked) break;
        const auto slot = engine.pendingStarts.IndexOf(rec);
        if (!rec.active || !pendingMatch(slot, rec)) {
            continue;
        }
        harken::CompletionMutationBinding binding{};
        blocked =
            !engine.ledger.CaptureCompletionMutationForSlot(slot, &binding) ||
            CompletionMutationBindingBlocks(engine, binding);
    }
    for (const auto& rec : engine.parkRecords) {
        if (blocked) break;
        const auto slot = engine.parkRecords.IndexOf(rec);
        if (!rec.active || !parkedMatch(slot, rec)) {
            continue;
        }
        harken::CompletionMutationBinding binding{};
        blocked =
            !engine.ledger.CaptureCompletionMutationForSlot(slot, &binding) ||
            CompletionMutationBindingBlocks(engine, binding);
    }
    return blocked;
}

template <typename World>
bool QueueTargetEntersControl(const World& world, harken::PlayableRefV1 target) noexcept {
    for (std::size_t depth = 0; depth < harken::kSelectionPathNodeCapacity; ++depth) {
        if (target.kind != harken::PlayableKindV1::Container) break;
        const auto* program = FindVariableControlNestedContainer(world, target);
        if (!program) break;
        if (program->mode == harken::ContainerModeV1::VariableControl) return true;
        if (program->childCount != 1 || !program->children) break;
        target = program->children[0].playable;
    }
    return false;
}

} // namespace harken_api
