#ifndef HARKEN_CORE_MUSIC_TIME_H
#define HARKEN_CORE_MUSIC_TIME_H

#include "harken/core/MusicPlan.h"
#include <compare>

namespace harken::music {

// Floor coordinates. The common denominator is lcm(960 * 1e6, 1e9).
struct Instant {
    static constexpr U64 denominator = 24'000'000'000;
    I64 frame = 0;
    U64 fraction = 0;
    auto operator<=>(const Instant&) const = default;
};
bool ToInstant(I64 units, U32 mixRate, const Clock* ticks, Instant& out) noexcept;
bool Add(Instant a, Instant b, Instant& out) noexcept;
bool Subtract(Instant a, Instant b, Instant& out) noexcept;
bool Scale(Instant span, U64 count, Instant& out) noexcept;
bool NextGrid(const Clock&, I64 exitTick, Instant entry, U32 mixRate, I64 after,
              bool measure, Instant& out) noexcept;
inline bool ForecastablePitch(const KnownCompletionFactsV1& source) noexcept {
    if (source.pitchFixed) return !source.endMutationPossible;
    return source.endMutationPossible && source.resolvedSourceRatio > 0;
}
VnResult MapSource(const SoundFacts&, U64 elapsedFrames, Need&) noexcept;
VnResult Duration(const SoundFacts&, U64& frames) noexcept;

} // namespace harken::music
#endif
