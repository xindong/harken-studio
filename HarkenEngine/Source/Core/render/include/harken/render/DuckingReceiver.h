#ifndef HARKEN_RENDER_DUCKING_RECEIVER_H
#define HARKEN_RENDER_DUCKING_RECEIVER_H

#include "harken/core/EngineConfig.h"

#include <algorithm>
#include <array>
#include <bit>
#include <cassert>
#include <cmath>
#include <cstdint>
#include <limits>
#if defined(_M_X64) || defined(__x86_64__)
#include <emmintrin.h>
#endif

namespace harken {

// Exact zero detection: retain subnormal samples and ignore only the sign of zero.
inline bool SignalPlaneIsSilent(const float* samples, std::uint32_t frames) noexcept {
    if (frames == 0) return true;
    if ((std::bit_cast<std::uint32_t>(samples[0]) & 0x7fffffffu) != 0) return false;
    std::uint32_t bits = 0;
    for (std::uint32_t n = 0; n < frames; ++n) bits |= std::bit_cast<std::uint32_t>(samples[n]);
    return (bits & 0x7fffffffu) == 0;
}


inline constexpr double kDuckingBaselineSlope = 1.4142135623730950488;
inline constexpr float kDuckingDefaultAttackMs = 4.156241f;
inline constexpr float kDuckingDefaultReleaseMs = 1.031215f;
// Every receiver recovers with this time constant. A shorter recovery lets the
// gain follow the low-frequency ripple of a decaying sidechain tail.
inline constexpr double kDuckingReleaseMs = 40.0;
// Compare the side RMS to the unducked main peak. The same normalization
// drives the curve and transient thresholds, even for quiet pairs.
inline constexpr double kDuckingReference = .72;

inline double DuckingRelativeDepth(double normalizedEnergy) noexcept {
    const double ratio = std::sqrt(normalizedEnergy) / kDuckingReference;
    return .75 * ratio * ratio * ratio;
}

struct DuckingPreparedParameters {
    std::uint32_t sampleRate = 0;
    double energyRise = 0;
    double energyFall = 0;
    double mainFall = 0, oneWayFall = 0;
    double attack = 0;
    double release = 0;
    double baseline = 0, transition = 0;
    std::uint32_t rearmFrames = 0, transientFrames = 0, tailFrames = 0, transitionFrames = 0;
};

// Parameter-domain transcendental work belongs to unpublished preparation.
// The authored release time is still validated as part of the input format,
// but recovery always uses kDuckingReleaseMs.
inline bool PrepareDuckingParameters(std::uint32_t sampleRate, float attackMs,
                                    float releaseMs,
                                    DuckingPreparedParameters& out) noexcept {
    if (sampleRate == 0 || !std::isfinite(attackMs) ||
        !std::isfinite(releaseMs) || attackMs < .1f || attackMs > 500.0f ||
        releaseMs < .1f || releaseMs > 5000.0f) return false;
    DuckingPreparedParameters next;
    next.sampleRate = sampleRate;
    next.energyRise = std::exp(-1000.0 / (sampleRate * 2.0));
    next.energyFall = std::exp(-1000.0 / (sampleRate * .5));
    next.mainFall = std::pow(.990, 48000.0 / sampleRate);
    next.oneWayFall = std::exp(-1000.0 / (sampleRate * 2.073));
    next.attack = std::exp(-1000.0 / (sampleRate * static_cast<double>(attackMs)));
    next.release = std::exp(-1000.0 / (sampleRate * kDuckingReleaseMs));
    next.baseline = std::exp(-1000.0 / (sampleRate * 50.0));
    next.transition = std::exp(-1000.0 / (sampleRate * .75));
    const auto frames = [sampleRate](double ms) {
        return std::max(1u, static_cast<std::uint32_t>(sampleRate * ms / 1000.0 + .5));
    };
    next.rearmFrames = frames(45);
    next.transientFrames = frames(25);
    next.tailFrames = frames(15);
    next.transitionFrames = frames(5);
    out = next;
    return true;
}

// Each send can announce a new impact even when another send masks its onset.
// The signed mix remains the only input to the attenuation curve.
inline double DuckingImpactEnergy(double energy, double& baseline, double coefficient) noexcept {
    baseline = energy + coefficient * (baseline - energy);
    if (baseline < 1e-20) baseline = 0;
    return energy > baseline * 5 ? energy : 0;
}

struct DuckingSustain {
    double baseline = 0, output = 1;
    std::uint32_t rearm = 0, transient = 0, tail = 0, transition = 0;
    bool smoothing = false;

    double Process(double& gain, double desired, double energy, const DuckingPreparedParameters& p,
                   const double* impacts, std::uint32_t n, double scaleSquared) noexcept {
        const bool active = energy * scaleSquared > .0001;
        const double onset = impacts ? impacts[n] : DuckingImpactEnergy(energy, baseline, p.baseline);
        const bool impact = onset * scaleSquared > .045;
        if (impacts) baseline = 0;
        if (impact || (active && !rearm)) transient = p.transientFrames;
        if (active) {
            rearm = p.rearmFrames;
            tail = p.tailFrames;
        }
        const bool sustain = tail && !transient;
        if (sustain != smoothing) {
            // A quiet tail must release from the audible gain. Only a new
            // transient needs to catch up with the fast detector trajectory.
            if (!sustain && !transient)
                gain = desired + p.release * (output - desired);
            if (sustain && !transition) output = gain;
            transition = sustain || !transient ? 0 : p.transitionFrames;
            smoothing = sustain;
        }
        if (smoothing) output = gain + p.release * (output - gain);
        else if (transition) {
            output = gain + p.transition * (output - gain);
            --transition;
        } else output = gain;
        if (rearm) --rearm;
        if (tail) --tail;
        if (transient) --transient;
        return output;
    }
};

struct DuckingDormantState {
    std::array<double, kMaxChannels> energy{};
    double mainEnvelope = 0, preReference = 0, postReference = 0, gain = 1;
    std::uint32_t channels = 0, sampleRate = 0;
};

// One instance belongs to a target definition, not to an input connection or
// a voice. It produces one trajectory shared by all target members/channels.
class DuckingReceiver {
public:
    void SetParameters(const DuckingPreparedParameters& parameters) noexcept {
        if (parameters.sampleRate != m_parameters.sampleRate) Reset();
        m_parameters = parameters;
    }

    void Reset() noexcept {
        m_energy.fill(0);
        m_mainEnvelope = m_preReference = m_postReference = 0;
        m_gain = 1;
        m_sustain = {};
        m_channels = 0;
    }

    // Audio-boundary adoption keeps the newly prepared parameter values.
    void AdoptStateFrom(const DuckingReceiver& previous) noexcept {
        assert(m_parameters.sampleRate == previous.m_parameters.sampleRate);
        m_energy = previous.m_energy;
        m_mainEnvelope = previous.m_mainEnvelope;
        m_preReference = previous.m_preReference;
        m_postReference = previous.m_postReference;
        m_gain = previous.m_gain;
        m_sustain = previous.m_sustain;
        m_channels = previous.m_channels;
    }

    // A lone send uses the receiver's PCM envelope. When a second send
    // appears, seed only the retained connection's independent detector.
    void ExportSingleSendDetector(std::array<double, kMaxChannels>& energy, double& baseline) const noexcept {
        energy = m_energy;
        baseline = m_sustain.baseline;
    }

    // Audio owner only, after all actual main/detector/reference inputs are
    // proven silent. Probe the real branch and FP environment on a copy;
    // changing channels here would reset history and invalidate the proof.
    bool CaptureDormantState(std::uint32_t channels, bool connected, bool feedback,
                             double slope, bool boundMain,
                             DuckingDormantState& out) const noexcept {
        if (channels == 0 || channels != m_channels || channels > kMaxChannels ||
            !std::isfinite(m_mainEnvelope) || !std::isfinite(m_preReference) ||
            !std::isfinite(m_postReference) || !std::isfinite(m_gain)) return false;
        for (double energy : m_energy) if (!std::isfinite(energy)) return false;
        if (m_sustain.rearm || m_sustain.transient || m_sustain.transition ||
            m_sustain.tail || m_sustain.baseline != 0) return false;
        auto trial = *this;
        float zero = 0;
        const float* planes[kMaxChannels];
        std::fill_n(planes, channels, &zero);
        double reference = 0, gain = 1;
        if (!trial.Process(planes, connected ? planes : nullptr, channels, 1,
            feedback ? &reference : nullptr, feedback ? &reference : nullptr,
            slope, &gain, boundMain)) return false;
        const auto same = [](double a, double b) {
            return std::bit_cast<std::uint64_t>(a) == std::bit_cast<std::uint64_t>(b);
        };
        if (trial.m_sustain.rearm || trial.m_sustain.transient || trial.m_sustain.baseline != 0) return false;
        if (!same(m_mainEnvelope, trial.m_mainEnvelope) ||
            !same(m_preReference, trial.m_preReference) ||
            !same(m_postReference, trial.m_postReference) || !same(m_gain, trial.m_gain)) return false;
        for (std::uint32_t ch = 0; ch < kMaxChannels; ++ch)
            if (!same(m_energy[ch], trial.m_energy[ch])) return false;
        out = {m_energy, m_mainEnvelope, m_preReference, m_postReference, m_gain,
               m_channels, m_parameters.sampleRate};
        return true;
    }

    // Only for an unpublished receiver with matching identity and parameters.
    bool RestoreDormantState(const DuckingDormantState& saved) noexcept {
        if (saved.sampleRate == 0 || saved.sampleRate != m_parameters.sampleRate ||
            saved.channels == 0 || saved.channels > kMaxChannels) return false;
        m_energy = saved.energy;
        m_mainEnvelope = saved.mainEnvelope;
        m_preReference = saved.preReference;
        m_postReference = saved.postReference;
        m_gain = saved.gain;
        m_sustain = {};
        m_channels = saved.channels;
        return true;
    }

    // References are admitted members' absolute sums at pre/post Out Vol,
    // before output filters. They affect only cyclic receivers. No signed
    // sidechain sample is replaced by an absolute per-source detector.
    // The owner derives slope from the complete prepared feedback component.
    bool Process(const float* const* main, const float* const* sidechain,
                 std::uint32_t channels, std::uint32_t frames,
                 const double* preReference, const double* postReference,
                 double slope, double* gains, bool boundMain = false,
                 const double* impacts = nullptr) noexcept {
        const bool feedback = preReference != nullptr && postReference != nullptr;
        if (m_parameters.sampleRate == 0 || main == nullptr || gains == nullptr ||
            channels == 0 || channels > kMaxChannels ||
            ((preReference == nullptr) != (postReference == nullptr)) ||
            !std::isfinite(slope) || slope < 0 || slope > kDuckingBaselineSlope)
            return false;
        for (std::uint32_t ch = 0; ch < channels; ++ch)
            if (main[ch] == nullptr || (sidechain != nullptr && sidechain[ch] == nullptr))
                return false;
        if (channels != m_channels) {
            Reset();
            m_channels = channels;
        }
        std::uint32_t active[kMaxChannels]{};
        std::uint32_t activeCount = 0;
        for (std::uint32_t ch = 0; ch < channels; ++ch) {
            if (channels > 2 && m_energy[ch] == 0 && SignalPlaneIsSilent(main[ch], frames) &&
                (sidechain == nullptr || SignalPlaneIsSilent(sidechain[ch], frames))) continue;
            active[activeCount++] = ch;
        }
        if (feedback || !sidechain) {
            // Detach from the audible gain, not the hidden unsmoothed trajectory.
            if (m_sustain.smoothing || m_sustain.transition) m_gain = m_sustain.output;
            m_sustain = {};
        }
        const auto process = [&]<bool Two, bool BoundMain>() {
#if defined(_M_X64) || defined(__x86_64__)
            const auto ch0 = active[0], ch1 = active[1];
            __m128d energyState = _mm_set_pd(m_energy[ch1], m_energy[ch0]);
            const auto rise = _mm_set1_pd(m_parameters.energyRise), fall = _mm_set1_pd(m_parameters.energyFall);
            const auto magnitudeMask = _mm_castsi128_pd(_mm_set1_epi64x(0x7fffffffffffffffLL));
            const auto limit = _mm_set1_pd(1.7976931348623157e308);
            __m128d pairedEnergy[kMaxChannels / 2];
            if constexpr (!Two) {
                for (std::uint32_t i = 0; i + 1 < activeCount; i += 2)
                    pairedEnergy[i / 2] = _mm_set_pd(m_energy[active[i + 1]], m_energy[active[i]]);
            }
#endif
            double mainEnvelope = m_mainEnvelope, preEnvelope = m_preReference, postEnvelope = m_postReference, gain = m_gain;
            for (std::uint32_t n = 0; n < frames; ++n) {
                double mainPeak = 0, sideEnergy = 0;
#if defined(_M_X64) || defined(__x86_64__)
                if constexpr (Two) {
                    auto mains = _mm_set_pd(main[ch1][n], main[ch0][n]);
                    mains = _mm_and_pd(mains, magnitudeMask);
                    if constexpr (BoundMain) {
                        const auto ordered = _mm_cmpord_pd(mains, mains);
                        mains = _mm_and_pd(_mm_min_pd(mains,
                            _mm_set1_pd(std::numeric_limits<float>::max())), ordered);
                    } else {
                        mains = _mm_and_pd(mains, _mm_cmple_pd(mains, limit));
                    }
                    mainPeak = _mm_cvtsd_f64(_mm_max_sd(mains, _mm_unpackhi_pd(mains, mains)));
                    auto sides = sidechain != nullptr ? _mm_set_pd(sidechain[ch1][n], sidechain[ch0][n]) : _mm_setzero_pd();
                    sides = _mm_and_pd(sides, _mm_cmple_pd(_mm_and_pd(sides, magnitudeMask), limit));
                    const auto energies = _mm_mul_pd(sides, sides);
                    const auto rising = _mm_cmpgt_pd(energies, energyState);
                    const auto coefficient = _mm_or_pd(_mm_and_pd(rising, rise), _mm_andnot_pd(rising, fall));
                    energyState = _mm_add_pd(energies, _mm_mul_pd(coefficient, _mm_sub_pd(energyState, energies)));
                    sideEnergy = _mm_cvtsd_f64(_mm_max_sd(energyState, _mm_unpackhi_pd(energyState, energyState)));
                } else
#endif
                {
                std::uint32_t index = 0;
#if defined(_M_X64) || defined(__x86_64__)
                for (; index + 1 < activeCount; index += 2) {
                    const auto a = active[index], b = active[index + 1];
                    auto mains = _mm_and_pd(_mm_set_pd(main[b][n], main[a][n]), magnitudeMask);
                    if constexpr (BoundMain) {
                        const auto ordered = _mm_cmpord_pd(mains, mains);
                        mains = _mm_and_pd(_mm_min_pd(mains,
                            _mm_set1_pd(std::numeric_limits<float>::max())), ordered);
                    } else {
                        mains = _mm_and_pd(mains, _mm_cmple_pd(mains, limit));
                    }
                    mainPeak = std::max(mainPeak,
                        _mm_cvtsd_f64(_mm_max_sd(mains, _mm_unpackhi_pd(mains, mains))));
                    auto sides = sidechain != nullptr ? _mm_set_pd(sidechain[b][n], sidechain[a][n]) : _mm_setzero_pd();
                    sides = _mm_and_pd(sides, _mm_cmple_pd(_mm_and_pd(sides, magnitudeMask), limit));
                    const auto energies = _mm_mul_pd(sides, sides);
                    auto& state = pairedEnergy[index / 2];
                    const auto rising = _mm_cmpgt_pd(energies, state);
                    const auto coefficient = _mm_or_pd(_mm_and_pd(rising, rise), _mm_andnot_pd(rising, fall));
                    state = _mm_add_pd(energies, _mm_mul_pd(coefficient, _mm_sub_pd(state, energies)));
                    sideEnergy = std::max(sideEnergy,
                        _mm_cvtsd_f64(_mm_max_sd(state, _mm_unpackhi_pd(state, state))));
                }
#endif
                for (; index < activeCount; ++index) {
                    const auto ch = active[index];
                    double mainSample = main[ch][n];
                    if constexpr (BoundMain) {
                        constexpr double maxSample = std::numeric_limits<float>::max();
                        mainSample = std::clamp(mainSample, -maxSample, maxSample);
                    }
                    if (std::isfinite(mainSample)) mainPeak = std::max(mainPeak, std::abs(mainSample));
                    double side = sidechain != nullptr ? sidechain[ch][n] : 0;
                    if (!std::isfinite(side)) side = 0;
                    const double energy = side * side;
                    const double coefficient = energy > m_energy[ch]
                        ? m_parameters.energyRise : m_parameters.energyFall;
                    m_energy[ch] = energy + coefficient * (m_energy[ch] - energy);
                    sideEnergy = std::max(sideEnergy, m_energy[ch]);
                }
                }
                mainEnvelope = std::max(mainPeak, mainEnvelope *
                    (feedback ? m_parameters.mainFall : m_parameters.oneWayFall));
                double depth = 0, scaleSquared = 0;
                // A temporary feedforward interval still consumes audio time.
                // Do not resurrect a frozen reference when a return path reopens.
                preEnvelope *= m_parameters.mainFall;
                postEnvelope *= m_parameters.mainFall;
                if (feedback) {
                    const double pre = std::isfinite(preReference[n])
                        ? std::max(0.0, preReference[n]) : 0;
                    const double post = std::isfinite(postReference[n])
                        ? std::max(0.0, postReference[n]) : 0;
                    preEnvelope = std::max(pre, preEnvelope);
                    postEnvelope = std::max(post, postEnvelope);
                    // Preserve the linear law used to bound feedback.
                    const double denominator = std::max(std::max(mainEnvelope, 1e-9),
                                                        std::max(preEnvelope, postEnvelope));
                    depth = slope * std::sqrt(sideEnergy) / denominator;
                } else if (mainEnvelope > 1e-9) {
                    const double scale = kDuckingReference / mainEnvelope;
                    scaleSquared = scale * scale;
                    depth = DuckingRelativeDepth(sideEnergy * scaleSquared);
                }
                // A removed input is distinct from a still-connected zero signal.
                // Consume detector time above, but do not re-attack stale energy
                // when leaving a feedback component after its last input is gone.
                const double desired = sidechain == nullptr ? 1.0 : std::max(0.0, 1.0 - depth);
                const double coefficient = desired < gain
                    ? m_parameters.attack : m_parameters.release;
                gain = desired + coefficient * (gain - desired);
                gains[n] = (feedback || !sidechain) ? gain
                    : m_sustain.Process(gain, desired, sideEnergy, m_parameters, impacts, n, scaleSquared);
            }
#if defined(_M_X64) || defined(__x86_64__)
            if constexpr (Two) {
                m_energy[ch0] = _mm_cvtsd_f64(energyState);
                m_energy[ch1] = _mm_cvtsd_f64(_mm_unpackhi_pd(energyState, energyState));
            } else {
                for (std::uint32_t i = 0; i + 1 < activeCount; i += 2) {
                    m_energy[active[i]] = _mm_cvtsd_f64(pairedEnergy[i / 2]);
                    m_energy[active[i + 1]] = _mm_cvtsd_f64(_mm_unpackhi_pd(pairedEnergy[i / 2], pairedEnergy[i / 2]));
                }
            }
#endif
            m_mainEnvelope = mainEnvelope;
            m_preReference = preEnvelope;
            m_postReference = postEnvelope;
            m_gain = gain;
        };
#if defined(_M_X64) || defined(__x86_64__)
        if (activeCount == 2) {
            if (boundMain) process.template operator()<true, true>();
            else process.template operator()<true, false>();
        } else
#endif
        {
            if (boundMain) process.template operator()<false, true>();
            else process.template operator()<false, false>();
        }
        return true;
    }

    // Do not narrow the gain before multiplication: a deep gain can still
    // produce representable PCM when multiplied by a large finite sample.
    static void Apply(float* samples, const double* gains, std::uint32_t frames) noexcept {
        for (std::uint32_t n = 0; n < frames; ++n)
            samples[n] = static_cast<float>(static_cast<double>(samples[n]) * gains[n]);
    }
    static void Apply(float* const* planes, std::uint32_t channels,
                      std::uint32_t frames, const double* gains) noexcept {
        for (std::uint32_t ch = 0; ch < channels; ++ch)
            Apply(planes[ch], gains, frames);
    }

private:
    DuckingPreparedParameters m_parameters{};
    DuckingSustain m_sustain{};
    std::array<double, kMaxChannels> m_energy{};
    double m_mainEnvelope = 0, m_preReference = 0, m_postReference = 0, m_gain = 1;
    std::uint32_t m_channels = 0;
};

} // namespace harken

#endif // HARKEN_RENDER_DUCKING_RECEIVER_H
