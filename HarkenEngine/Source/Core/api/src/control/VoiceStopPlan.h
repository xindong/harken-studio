#pragma once

#include "../Engine.h"
#include "../HarkenApiInternal.h"
#include "../playback/VoiceInstallPlan.h"

namespace harken_api {

struct CapturedGroupStop {
    std::vector<harken::CapturedStopTarget> targets;
    std::uint32_t slot = UINT32_MAX;
    std::uint32_t directTargets = 0;

    VnResult Prepare(harken::Engine& engine, VnEmitterHandle emitter,
                     std::uint32_t direct, std::uint32_t& commands, std::uint32_t fadeMs) {
        // StopAll must reach every captured target in the same render quantum.
        if (commands < 2 || (emitter != 0 && (!engine.config.automaticStopTransport ||
            AtomicBatchFitsCapacities(engine, commands)))) return VN_OK;
        slot = engine.commands.PrepareGroupStop();
        if (slot == UINT32_MAX) return VN_BACKPRESSURE;
        directTargets = direct;
        targets.reserve(commands);
        engine.ledger.ForEachLive([&](VnVoiceHandle render, std::uint32_t, std::uint64_t, bool) {
            if (emitter == 0 || engine.params.EmitterHandleOf(render) == emitter)
                targets.push_back({render, fadeMs});
        });
        if (targets.size() != direct) return VN_DEVICE_ERROR;
        commands = 1;
        return VN_OK;
    }

    bool Publish(harken::Engine& engine, const harken::MonitorControlCause& cause) {
        if (slot == UINT32_MAX) return false;
        for (std::uint32_t i = 0; i < directTargets; ++i) engine.ledger.MarkTerminating(targets[i].render, cause);
        if (!engine.commands.PublishGroupStop(slot, std::move(targets)))
            engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
        return true;
    }
};

// --- audibility parking / return (virtual voices) ---

// Fixed return hysteresis: park below the threshold, return at or above
// threshold + this (spec-fixed, not config), so a voice hovering at the
// threshold does not flap between live and parked.
inline constexpr float kParkReturnHysteresisDb = 6.0f;

enum class StreamVictimWaitResult : std::uint8_t {
    NotApplicable,
    Committed,
    Refused
};

enum class StreamVictimCompletionGuard : std::uint8_t {
    NotApplicable,
    Allowed,
    CompletionGuarded,
    Invalid,
};

} // namespace harken_api
