#pragma once

#include "harken/core/CurrentWorld.h"
#include <algorithm>
#include <numeric>
#include <span>

namespace harken::detail {

inline std::span<std::uint32_t> SequenceQueueChildIndices(
    const ContainerProgramViewV3& program, std::span<std::uint32_t> scratch) noexcept {
    if (!program.children || program.childCount > scratch.size()) return {};
    auto order = scratch.first(program.childCount);
    const auto* children = program.children;
    if (std::all_of(children, children + program.childCount, [&](const auto& child) {
            return child.authoredStableOrder < program.childCount;
        })) {
        std::fill(order.begin(), order.end(), UINT32_MAX);
        for (std::uint32_t i = 0; i < program.childCount; ++i) {
            auto& index = order[children[i].authoredStableOrder];
            if (index != UINT32_MAX) return {};
            index = i;
        }
    } else {
        std::iota(order.begin(), order.end(), 0u);
        std::sort(order.begin(), order.end(), [&](auto a, auto b) {
            return children[a].authoredStableOrder < children[b].authoredStableOrder;
        });
        for (std::size_t i = 1; i < order.size(); ++i)
            if (children[order[i - 1]].authoredStableOrder == children[order[i]].authoredStableOrder) return {};
    }
    return order;
}

} // namespace harken::detail
