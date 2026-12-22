#pragma once

#include "harken/core/MusicProgramCodec.h"

namespace harkentest::musicgain {
namespace m = harken::music;

// Segment 13 has x = (12 + 3t^2 - 2t^3)/16 and y = (144 + 25t^3)/256.
// Its first-quarter sample is deliberately between points on a 128-entry LUT.
constexpr float quarterX = 389.f / 512, quarterY = (144.f + 25.f / 64) / 256;
constexpr float middleX = 25.f / 32, middleY = (144.f + 25.f / 8) / 256;

inline void AddCurves(m::MusicProgramStorage& p) {
    for (m::U32 i = 0; i < 2; ++i) {
        const auto first = static_cast<m::U32>(p.points.size());
        const auto handles = static_cast<m::U32>(p.handles.size());
        p.curves.push_back({7 + i, {first, 17}, {handles, 16}});
        for (m::U32 j = 0; j <= 16; ++j) {
            const float x = static_cast<float>(j) / 16;
            const float y = i ? 1 - x * x : x * x;
            p.points.push_back({x, y});
            if (j) {
                const auto& left = p.points[first + j - 1];
                p.handles.push_back({left.x, left.y, x, j == 13 ? left.y : y});
            }
        }
    }
}
} // namespace harkentest::musicgain
