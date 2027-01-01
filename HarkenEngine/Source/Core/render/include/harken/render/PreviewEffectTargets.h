#pragma once

#include "harken/render/EffectChainUpdate.h"
#include "harken/render/EffectPool.h"

namespace harken {

inline bool SamePreviewEffectIdentity(const EffectPoolBank& bank, const EffectInstanceRef& current,
                                      const PreviewEffectChainEntry& target) noexcept {
    return current.type == target.effectType &&
        (target.effectType == kEffectTypeNone || bank.ObjectIdentity(current).effectId == target.effectId);
}

// Logic only. Retained instances are borrowed until adoption. Only a newly
// acquired target may be reset or have its prepared controls applied here.
inline VnResult PreparePreviewLimiterTarget(EffectPoolBank& bank, EffectChainUpdate& update,
                                            std::uint32_t slot, std::uint32_t sampleRate,
                                            VnObjectId projectId) {
    const auto& target = update.targets[slot];
    const bool same = SamePreviewEffectIdentity(bank, update.oldRefs[slot], target);
    const auto bit = 1u << slot;
    if (!same) update.changedMask |= bit;
    if (target.effectType == kEffectTypeNone) {
        update.targetRefs[slot] = {};
        return VN_OK;
    }
    auto& params = update.preparedParams[slot];
    if (target.effectType != VN_EFFECT_LIMITER ||
        !PrepareLimiterParam(kLimiterParamCeilingDb, target.ceilingDb, sampleRate, &params[0]) ||
        !PrepareLimiterParam(kLimiterParamReleaseMs, target.releaseMs, sampleRate, &params[1]))
        return VN_INVALID_ARG;
    if (same) return VN_OK;

    const auto ref = bank.Acquire(VN_EFFECT_LIMITER, {target.effectId, projectId});
    if (ref.type == kEffectTypeNone) return VN_NO_EFFECT;
    update.targetRefs[slot] = ref;
    update.ownedTargets |= bit;
    auto* state = bank.LiveStateFor(ref);
    BuildEffect(ref.type, state).reset(state);
    LimiterApplyPreparedParam(state, kLimiterParamCeilingDb, params[0]);
    LimiterApplyPreparedParam(state, kLimiterParamReleaseMs, params[1]);
    return VN_OK;
}

// The host has established that the command was never published. Audio
// retirement must still use the host's own rendezvous and retry rules.
inline void CancelUnpublishedPreviewTargets(EffectPoolBank& bank, EffectChainUpdate& update) noexcept {
    for (std::uint32_t i = 0; i < update.targetRefs.size(); ++i)
        if ((update.ownedTargets & (1u << i)) != 0) bank.Recycle(update.targetRefs[i]);
    update.ownedTargets = 0;
}

} // namespace harken
