#include "harken/core/MusicTime.h"
#include "harken/core/ClockKernel.h"
#include "harken/core/ResamplerAdvance.h"
#include "harken/core/detail/MusicGain.h"

#include <algorithm>
#include <cmath>

namespace harken::music {

bool ToInstant(I64 units, U32 rate, const Clock* clock, Instant& out) noexcept {
    if (!rate || (clock && clock->microsPerQuarter <= 0)) return false;
    if (!units) { out = {}; return true; }
    // Timing only needs the forward map. ClockKernel also guarantees an
    // inverse, which excludes valid grids with several ticks per frame.
    constexpr U64 ticks = kClockPulsesPerQuarter * 1'000'000;
    constexpr U64 nanos = 1'000'000'000;
    static_assert(Instant::denominator % ticks == 0 && Instant::denominator % nanos == 0);
    const U64 base = clock ? ticks : nanos;
    const U64 scale = clock ? static_cast<U64>(clock->microsPerQuarter) : 1;
    const U64 length = units < 0 ? 0 - static_cast<U64>(units) : static_cast<U64>(units);
    // Divide both factors before multiplication. Each residual product is
    // bounded by base * UINT32_MAX, even for INT64_MIN and a very slow clock.
    if (scale / base > INT64_MAX / rate) return false;
    const U64 sub = (scale % base) * rate;
    const U64 whole = (scale / base) * rate + sub / base;
    const U64 part = sub % base;
    const U64 residual = (length % base) * part;
    U64 fraction = residual % base;
    U64 extra = (length / base) * part + residual / base;
    if (units < 0 && fraction) {
        ++extra;
        fraction = base - fraction;
    }
    // INT64_MIN and INT64_MAX are reserved timeline sentinels.
    const U64 limit = units < 0 ? INT64_MAX : INT64_MAX - 1;
    if (extra > limit || whole > (limit - extra) / length) return false;
    const auto frames = static_cast<I64>(whole * length + extra);
    out = {units < 0 ? -frames : frames, fraction * (Instant::denominator / base)};
    return true;
}

bool Add(Instant a, Instant b, Instant& out) noexcept {
    if (a.fraction >= Instant::denominator || b.fraction >= Instant::denominator) return false;
    const auto fraction = a.fraction + b.fraction;
    if (fraction >= Instant::denominator) {
        if (a.frame != INT64_MAX) ++a.frame;
        else if (b.frame != INT64_MAX) ++b.frame;
        else return false;
    }
    if ((b.frame > 0 && a.frame > INT64_MAX - b.frame) ||
        (b.frame < 0 && a.frame < INT64_MIN - b.frame)) return false;
    out = {a.frame + b.frame, fraction % Instant::denominator};
    return true;
}

bool Subtract(Instant a, Instant b, Instant& out) noexcept {
    if (a.fraction >= Instant::denominator || b.fraction >= Instant::denominator) return false;
    if (a.fraction < b.fraction) {
        if (a.frame != INT64_MIN) --a.frame;
        else if (b.frame != INT64_MAX) ++b.frame;
        else return false;
        a.fraction += Instant::denominator;
    }
    if ((b.frame < 0 && a.frame > INT64_MAX + b.frame) ||
        (b.frame > 0 && a.frame < INT64_MIN + b.frame)) return false;
    out = {a.frame - b.frame, a.fraction - b.fraction};
    return true;
}

bool Scale(Instant span, U64 count, Instant& out) noexcept {
    Instant total{};
    while (count) {
        if ((count & 1u) && !Add(total, span, total)) return false;
        count >>= 1;
        if (count && !Add(span, span, span)) return false;
    }
    out = total;
    return true;
}

bool NextGrid(const Clock& clock, I64 exitTick, Instant entry, U32 rate,
              I64 after, bool measure, Instant& out) noexcept {
    if (clock.numerator == 0 || clock.denominator == 0 || 3840 % clock.denominator ||
        exitTick < 0) return false;
    const I64 interval = I64{3840} / clock.denominator * (measure ? clock.numerator : 1u);
    auto point = [&](I64 tick, Instant& result) {
        return ToInstant(tick, rate, &clock, result) && Add(entry, result, result);
    };
    if (!point(exitTick, out) || out.frame <= after) return false;
    if (entry.frame > after) { out = entry; return true; }
    // Keep Exit as a final candidate even off the authored grid.
    I64 low = 1, high = exitTick / interval;
    while (low <= high) {
        const auto middle = low + (high - low) / 2;
        Instant candidate{};
        if (!point(middle * interval, candidate)) return false;
        if (candidate.frame > after) {
            out = candidate;
            high = middle - 1;
        } else low = middle + 1;
    }
    return true;
}

static bool SourceRate(const KnownCompletionFactsV1& source, double& ratio) noexcept {
    if (!source.mixRate || !source.sourceRate || !source.pcmFrameCount ||
        source.sourceStartFrame >= source.pcmFrameCount || !std::isfinite(source.pitchRatio) ||
        source.pitchRatio <= 0 || (source.loopCount != 1 &&
        (source.loopEndFrame <= source.loopStartFrame || source.loopEndFrame > source.pcmFrameCount ||
         source.sourceStartFrame >= source.loopEndFrame))) return false;
    ratio = source.resolvedSourceRatio != 0 ? source.resolvedSourceRatio :
        static_cast<double>(source.pitchRatio) * (static_cast<double>(source.sourceRate) / source.mixRate);
    return std::isfinite(ratio) && ratio > 0;
}

VnResult Duration(const SoundFacts& facts, U64& frames) noexcept {
    const auto& s = facts.source;
    double ratio{};
    if (!SourceRate(s, ratio)) return VN_INVALID_ARG;
    // A sampled binding gives the planner a revocable forecast. It cannot
    // certify fixed completion for the activation or media lifetime.
    if (!ForecastablePitch(s))
        return VN_CAPABILITY_UNAVAILABLE;
    if (s.loopCount == 0) { frames = s.authoredDurationFrames; return VN_OK; }
    if (s.residentExactMedia && s.pitchFixed && !s.endMutationPossible) {
        return ResolveFixedSourceDuration(s, &frames) == CompletionPredictability::KnownFinite
            ? VN_OK : VN_INVALID_ARG;
    }
    // Metadata may describe a stream. Predict its source position without
    // treating it as proof of resident media availability or completion.
    U64 total = s.pcmFrameCount - s.sourceStartFrame;
    if (s.loopCount > 1) {
        const auto length = s.loopEndFrame - s.loopStartFrame;
        if ((UINT64_MAX - total) / length < s.loopCount - 1u) return VN_INVALID_ARG;
        total += (s.loopCount - 1u) * length;
    }
    if (!FixedSourceOutputFrames(total, ratio, &frames, s.sourcePhase)) return VN_INVALID_ARG;
    frames = std::min(frames, s.authoredDurationFrames);
    return frames ? VN_OK : VN_INVALID_ARG;
}

VnResult MapSource(const SoundFacts& facts, U64 elapsed, Need& need) noexcept {
    auto source = facts.source;
    double ratio{};
    if (!SourceRate(source, ratio) || elapsed >= source.authoredDurationFrames) return VN_INVALID_ARG;
    if (elapsed && !ForecastablePitch(source))
        return VN_CAPABILITY_UNAVAILABLE;
    SourcePhaseStep step{};
    U64 consumed{};
    if (!DecodeSourcePhaseStep(ratio, &step) ||
        !TryJumpSourcePhase(step, source.sourcePhase, elapsed, &consumed, &source.sourcePhase))
        return VN_INVALID_ARG;
    MapLoopedSourceFrame(source.sourceStartFrame, source.loopCount, consumed,
        source.pcmFrameCount, source.loopStartFrame, source.loopEndFrame,
        &source.sourceStartFrame, &source.loopCount);
    if (source.sourceStartFrame >= source.pcmFrameCount) return VN_INVALID_ARG;
    source.resolvedSourceRatio = ratio;
    if (source.authoredDurationFrames != forever) source.authoredDurationFrames -= elapsed;
    source.absoluteLogicalStartFrame = need.required.first;
    need.source = source;
    need.contentRevision = facts.contentRevision;
    need.resourceClosureToken = facts.resourceClosureToken;
    need.sourceGeneration = facts.sourceGeneration;
    need.decodeEpoch = facts.decodeEpoch;
    need.prerollStartFrame = source.sourceStartFrame - std::min(source.sourceStartFrame, facts.decodePrerollFrames);
    need.range = {source.sourceStartFrame, source.loopCount == 1 ? source.pcmFrameCount : source.loopEndFrame};
    return VN_OK;
}

float GainPhase(const GainWindow& gain, U64 frame) noexcept {
    if (frame > INT64_MAX) return gain.kind == GainKind::Restore ? 0 : 1;
    const auto t = static_cast<I64>(frame);
    if (gain.kind == GainKind::Restore) {
        if (t >= gain.last) return 0;
        if (t >= gain.first) {
            const double left = static_cast<double>(gain.last - t) / (gain.last - gain.first);
            return static_cast<float>(gain.phaseBegin * left);
        }
        if (t <= gain.originalFirst || gain.originalLast <= gain.originalFirst) return 0;
        return static_cast<float>(std::clamp((static_cast<double>(t) - gain.originalFirst) /
            (static_cast<double>(gain.originalLast) - gain.originalFirst), 0.0, 1.0));
    }
    if (t < gain.first) return 0;
    if (t >= gain.last || gain.last <= gain.first) return 1;
    const bool anchored = gain.originalLast > gain.originalFirst;
    const double first = anchored ? gain.originalFirst : gain.first;
    const double last = anchored ? gain.originalLast : gain.last;
    double at = static_cast<double>(t);
    if (anchored && gain.first > gain.originalFirst && t < gain.sync) {
        const double end = std::min(gain.sync, gain.originalLast);
        at = first + (end - first) * ((at - gain.first) / (static_cast<double>(gain.sync) - gain.first));
    }
    const auto fraction = std::clamp((at - first) / (last - first), 0.0, 1.0);
    return static_cast<float>(gain.phaseBegin + (1.0 - gain.phaseBegin) * fraction);
}

float EvaluateGain(const GainWindow& gain, U64 frame) noexcept {
    if (gain.kind == GainKind::Constant) return gain.from;
    const auto x = GainPhase(gain, frame);
    float level;
    if (gain.program && gain.curve != absent && EvaluateMusicCurve(*gain.program, gain.curve, x, level))
        return level;
    return gain.from + x * (gain.to - gain.from);
}

float EvaluateGain(const PlannedLeaf& leaf, U64 frame) noexcept {
    if (!leaf.need.required.Contains(frame)) return 0.0f;
    float level = 1.0f;
    for (const auto& window : leaf.gains) level *= EvaluateGain(window, frame);
    return level;
}

} // namespace harken::music
