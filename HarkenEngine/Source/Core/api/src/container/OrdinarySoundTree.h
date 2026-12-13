#pragma once

#include "../Engine.h"
#include "../HarkenApiInternal.h"
#include "../playback/ChildHandoff.h"
#include "../playback/PreparationContracts.h"
#include "../schedule/MaterializedSchedule.h"
#include "FrontierPath.h"
#include "TrackPlayback.h"
#include "TraversalPlan.h"

namespace harken_api {

template <typename World>
bool IsOrdinarySoundTree(const harken::PlayableExecutionAuthority& authority, const World& world,
    const harken::PlayableRefV1& root, std::uint32_t depth = 0, bool finite = false) noexcept {
    if (root.kind == harken::PlayableKindV1::Sound) return true;
    const harken::ContainerProgramViewV3* program = nullptr;
    if (depth >= harken::kSelectionPathNodeCapacity || root.kind != harken::PlayableKindV1::Container ||
        !ResolveSharedContainerProgram(authority, world, root, &program) || program == nullptr ||
        (program->mode != harken::ContainerModeV1::Random && program->mode != harken::ContainerModeV1::Sequence)) return false;
    if (finite && ReadPlayableLoopCount(world, program->containerStableId) == 0) return false;
    for (std::uint32_t index = 0; index < program->childCount; ++index)
        if (!IsOrdinarySoundTree(authority, world, program->children[index].playable, depth + 1u, finite)) return false;
    return true;
}

template <typename World>
bool IsMixedOrdinaryNativeTree(const harken::PlayableExecutionAuthority& authority, const World& world,
    const harken::PlayableRefV1& root) noexcept {
    const harken::ContainerProgramViewV3* program = nullptr;
    if (root.kind != harken::PlayableKindV1::Container ||
        !ResolveSharedContainerProgram(authority, world, root, &program) || program == nullptr ||
        (program->mode != harken::ContainerModeV1::Random && program->mode != harken::ContainerModeV1::Sequence)) return false;
    bool sound = false, native = false;
    for (std::uint32_t index = 0; index < program->childCount; ++index) {
        const auto& child = program->children[index].playable;
        if (child.kind == harken::PlayableKindV1::Sound) { sound = true; continue; }
        const harken::ContainerProgramViewV3* nested = nullptr;
        if (child.kind != harken::PlayableKindV1::Container ||
            !ResolveSharedContainerProgram(authority, world, child, &nested) || nested == nullptr ||
            (nested->mode != harken::ContainerModeV1::SequenceQueue && nested->mode != harken::ContainerModeV1::RandomQueue &&
             nested->mode != harken::ContainerModeV1::VariableControl)) return false;
        native = true;
    }
    return sound && native;
}

} // namespace harken_api
