#include "TransitionFadePath.h"

#include "Core/CurveSemantics.h"

#include <algorithm>

namespace harken::studio {

QPainterPath transitionFadePath(const TransitionFadeDef& fade, TransitionFadeSide side,
                                double from, double to, const TransitionFadeMapping& map)
{
    constexpr int kSamples = 128;
    const bool active = fade.durationSeconds > 0.0f;
    const double start = active ? fade.offsetSeconds : 0.0;
    const double before = side == TransitionFadeSide::Out ? 1.0 : 0.0;
    QPainterPath path(map(std::min(from, start), before));
    path.lineTo(map(start, before));
    for (int step = 1; active && step < kSamples; ++step) {
        const float progress = float(step) / kSamples;
        const double value = curveBezierValueAt(fade.curve, fade.handles, progress);
        path.lineTo(map(start + double(progress) * fade.durationSeconds,
                        side == TransitionFadeSide::Out ? 1.0 - value : value));
    }
    const double end = start + (active ? double(fade.durationSeconds) : 0.0);
    path.lineTo(map(end, 1.0 - before));
    path.lineTo(map(std::max(to, end), 1.0 - before));
    return path;
}

}
