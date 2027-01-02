#ifndef HARKEN_RENDER_PREPARED_EFFECT_PARAM_H
#define HARKEN_RENDER_PREPARED_EFFECT_PARAM_H

#include "harken/render/BuiltinEffects.h"

namespace harken {

// The host has validated the slot and type. Run its pre-write step only
// for applicable commands so a draining voice can snapshot the old tail.
template <class BeforeWrite>
inline void ApplyPreparedEffectParam(
    const InsertEffect& fx, std::uint32_t effectType, std::uint32_t paramIndex,
    float value, const BiquadCoeffs& coeffs, std::uint32_t tailFrames,
    std::uint32_t transitionFrames, BeforeWrite beforeWrite) {
    switch (effectType) {
    case VN_EFFECT_THREE_BAND_TONE:
        beforeWrite();
        ToneApplyPreparedParam(fx.state, paramIndex, value, coeffs, tailFrames);
        return;
    case VN_EFFECT_FEEDBACK_DELAY:
        beforeWrite();
        DelayApplyPreparedParam(fx.state, paramIndex, value, transitionFrames);
        return;
    case VN_EFFECT_GAIN:
        beforeWrite();
        GainApplyPreparedParam(fx.state, coeffs.b0, transitionFrames);
        return;
    case VN_EFFECT_LIMITER:
        beforeWrite();
        LimiterRequestPreparedParam(fx.state, paramIndex, coeffs.b0,
                                    transitionFrames);
        return;
    case VN_EFFECT_COMPRESSOR:
        // Only the dedicated command carries all nine prepared floats.
        return;
    default:
        if (fx.setParam != nullptr) {
            beforeWrite();
            fx.setParam(fx.state, paramIndex, value);
        }
    }
}

inline void ApplyPreparedEffectParam(
    const InsertEffect& fx, const CompressorPreparedParameters& prepared,
    std::uint32_t transitionFrames) {
    CompressorRequestPreparedParameters(
        static_cast<CompressorState*>(fx.state), prepared, transitionFrames);
}

} // namespace harken

#endif // HARKEN_RENDER_PREPARED_EFFECT_PARAM_H
