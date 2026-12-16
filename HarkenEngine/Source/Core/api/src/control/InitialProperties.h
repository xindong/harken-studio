#pragma once

#include "../Engine.h"
#include "../HarkenApiInternal.h"
#include "VoiceControl.h"

namespace harken_api {

// Translates a set of primed resolved values into wire commands pushed
// into the already-admitted start batch: one command per non-tone target,
// one per touched physical tone section (the section command carries the
// full resolved tuple, so members beyond the first dedupe away). rampMs 0
// throughout — initial instantiation snaps (section 9.2).
template <typename Writer>
bool PushPrimedParamCommandsWith(
    harken::Engine& engine, VnVoiceHandle render,
    const harken::ParamSystem::PrimedValue* primed, std::uint32_t count,
    Writer& writer) {
    for (std::uint32_t i = 0; i < count; ++i) {
        if (primed[i].targetId == harken::kTargetVoiceVolume &&
            !harken::VoiceVolumeTargetConvertible(engine, render, primed[i].resolved)) {
            return false;
        }
    }
    std::uint8_t toneSectionsPushed = 0;
    for (std::uint32_t i = 0; i < count; ++i) {
        harken::ParamCommit commit;
        commit.handle = render;
        commit.targetId = primed[i].targetId;
        commit.resolved = primed[i].resolved;
        commit.pan2d = primed[i].pan2d;
        commit.rampMs = 0;
        const std::uint32_t toneSection =
            ToneSectionOfTarget(commit.targetId);
        if (toneSection < 4) {
            const std::uint8_t bit =
                static_cast<std::uint8_t>(1u << toneSection);
            if ((toneSectionsPushed & bit) != 0) {
                continue;
            }
            toneSectionsPushed |= bit;
        }
        harken::CommandRecord command;
        if (MakeParamCommand(engine, commit, &command)) {
            (void)writer.Push(command);
        }
    }
    return true;
}

// Evaluates a freshly started voice's bindings NOW and pushes the
// resolved initial targets into the already-admitted start batch
// (section 5.7 first-block correctness: a voice never renders a block
// with unbound initial values; initial instantiation snaps).
template <typename Writer>
bool PushPrimedInitialValuesWith(harken::Engine& engine, VnVoiceHandle render,
                                 Writer& writer,
                                 const harken::VariableReadCutReader* reader = nullptr,
                                 bool includeUnchanged = false,
                                 std::uint32_t initialTargetMask = 0) {
    float voiceDb = 0.0f;
    if (!engine.params.TryPeekResolvedVolume(
            render, &engine.emitters, &voiceDb, reader) ||
        !harken::VoiceVolumeTargetConvertible(engine, render, voiceDb)) {
        return false;
    }
    harken::ParamSystem::PrimedValue primed[harken::kBuiltinTargetCount];
    std::uint32_t count = 0;
    if (reader != nullptr) {
        if (!engine.params.TryPrimeVoiceBindings(render, *reader, primed,
                harken::kBuiltinTargetCount, &count, includeUnchanged, initialTargetMask)) return false;
    } else {
        count = engine.params.PrimeVoiceBindings(
            render, &engine.emitters, primed, harken::kBuiltinTargetCount, initialTargetMask);
    }
    return PushPrimedParamCommandsWith(engine, render, primed, count, writer);
}

} // namespace harken_api
