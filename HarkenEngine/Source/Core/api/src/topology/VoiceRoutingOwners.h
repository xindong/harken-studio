#pragma once

#include "../Engine.h"

namespace harken::detail {

// IsAlive includes prepared voices. Until the ledger binds this generation,
// the mirror may still contain the previous occupant's sends for rollback.
template <class Installed, class Prepared>
bool VisitVoiceRoutingOwners(const Engine& engine, Installed&& installed, Prepared&& prepared) {
    const auto visit = [&](const auto& owner) {
        const auto render = owner.renderHandle;
        if (!render || !engine.voices.IsAlive(render)) return true;
        const auto slot = static_cast<std::uint32_t>(render);
        if (engine.ledger.CurrentRenderHandle(slot) == render)
            return installed(render, BusSlotRef{owner.busIndex, owner.busGeneration}, engine.voiceMirror.Sends(slot));

        VoicePool::PreparedRoutingV1 routing;
        std::span<const PlaybackPathRow> path;
        if (!engine.voices.CapturePreparedRoutingV1(render, &routing, &path)) return true;
        return prepared(routing, path);
    };
    for (const auto& facts : engine.voicePlayFacts)
        if (facts.valid && !visit(facts)) return false;
    for (const auto& identity : engine.timelineVoiceInstallIdentities)
        if (!visit(identity)) return false;
    return true;
}

} // namespace harken::detail
