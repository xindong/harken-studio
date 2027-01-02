#pragma once

#include "../Engine.h"

namespace harken {

// Control-side lookups borrow live owners; never cache a generation across a placement or receipt.
class ParameterTargetView {
public:
    explicit ParameterTargetView(const Engine& engine) noexcept : engine_(engine) {}

    BusSlotRef FindBus(VnBusId id) const noexcept;
    VnVoiceHandle ProbeVoice(VnVoiceHandle instance, std::uint32_t generation) const noexcept;
    VnResult CheckProbeAttachment(std::uint32_t scope, VnObjectId stableId, VnVoiceHandle instance,
                                  std::uint32_t generation, std::uint32_t& busIndex) const noexcept;
    bool ResolveProbe(const BindingTable::Attachment& attachment, const BindingTable::Definition& definition,
                      VariableTargetLocator& target, std::uint32_t& revision) const noexcept;
    bool MatchesScope(VariableScopeKey scope, const VariableTargetLocator& target) const noexcept;
    bool CaptureVoiceEffect(const VariableTargetLocator& target, VariableNativeEffectIdentity& effect) const noexcept;
    VariableTimelineReadUseRef TimelineRead(const TimelineArmToken& arm) const noexcept;
    bool MatchesOriginalVoice(const Engine::OriginalPendingVariableLeafSource& source,
                              const TimelineArmToken& arm) const noexcept;

    template <typename Visitor>
    void ForEachVariableTarget(VnVariableId id, VariableScopeKey scope, Visitor&& visit) const noexcept {
        const bool global = scope.scope == VariableScopeV1::Global;
        const auto exactEmitter = (static_cast<std::uint64_t>(scope.emitterGeneration) << 32) | scope.emitterSlot;
        const auto matchesEmitter = [&](VnEmitterHandle emitter) {
            if (!global && emitter != exactEmitter) return false;
            return (global && emitter == 0) || engine_.emitters.IsLive(emitter);
        };
        engine_.params.ForEachVariableTarget(id,
            [&](VnVoiceHandle voice, VnEmitterHandle emitter, std::uint32_t targetId) {
                if (!matchesEmitter(emitter) || !engine_.voices.IsAlive(voice)) return;
                visit(VariableTargetLocator{VariableTargetScope::Voice, voice,
                    static_cast<std::uint32_t>(voice >> 32), targetId}, engine_.params.TargetRevision(voice, targetId));
            });
        if (global) {
            engine_.bindings.ForEachBusVariableTarget(id, [&](std::uint32_t bus, std::uint32_t targetId) {
                const auto generation = engine_.buses.GenerationAt(bus);
                visit(VariableTargetLocator{VariableTargetScope::Bus, bus, generation, targetId},
                      engine_.busTargets.TargetRevision(bus, generation, targetId));
            });
        }
        engine_.bindings.ForEachEffectVariableTarget(id, [&](EffectParamTargetStore::Scope kind,
                std::uint64_t object, std::uint32_t slot, std::uint32_t param, std::uint32_t type) {
            const bool voice = kind == EffectParamTargetStore::Scope::Voice;
            if (voice) {
                if (!engine_.voices.IsAlive(object) || !matchesEmitter(engine_.params.EmitterHandleOf(object))) return;
            } else if (!global) return;
            const auto generation = voice ? static_cast<std::uint32_t>(object >> 32)
                                          : engine_.buses.GenerationAt(static_cast<std::uint32_t>(object));
            std::uint32_t revision = 0;
            if (engine_.effectParamTargets.ExactTargetRevision(kind, object, generation, slot, param, type, &revision))
                visit(VariableTargetLocator{voice ? VariableTargetScope::VoiceEffect : VariableTargetScope::BusEffect,
                    object, generation, 0, slot, param, type}, revision);
        });
    }

private:
    const Engine& engine_;
};

} // namespace harken
