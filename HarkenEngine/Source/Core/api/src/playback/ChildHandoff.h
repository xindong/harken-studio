#pragma once

#include <harken/core/CurrentSelection.h>
#include <harken/core/PlayableInstanceTable.h>
#include <array>
#include <cstdint>

namespace harken {
class ContainerPlaybackTable;
struct EnginePlayableServiceRow;

struct OrdinaryContainerNavigationNode {
    PlayableInstanceHandle instance = 0;
    std::uint32_t pathPrefixCount = 0;
};

struct OrdinaryContainerNavigation {
    std::array<OrdinaryContainerNavigationNode,
               kSelectionPathNodeCapacity> nodes{};
    std::uint32_t count = 0;
};

bool IsOrdinaryContainerStart(const EnginePlayableServiceRow& row) noexcept;

PlayableInstanceHandle ResolveOrdinaryChildParent(
    const PlayableInstanceTable& instances, const ContainerPlaybackTable& containers,
    const EnginePlayableServiceRow& row, PlayableInstanceHandle selected,
    std::uint64_t expectedEpoch = 0) noexcept;

bool CaptureOrdinaryContainerNavigation(
    const PlayableInstanceTable& instances, const ContainerPlaybackTable& containers,
    const EnginePlayableServiceRow& row, OrdinaryContainerNavigation& path) noexcept;
} // namespace harken
