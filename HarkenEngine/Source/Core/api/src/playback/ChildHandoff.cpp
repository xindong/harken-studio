#include "ChildHandoff.h"
#include "../Engine.h"
#include <algorithm>

namespace harken {
bool IsOrdinaryContainerStart(const EnginePlayableServiceRow& row) noexcept {
    return row.ordinaryLifecycleOwned && !row.queueMode &&
           !row.variableControlInstance.Valid();
}

PlayableInstanceHandle ResolveOrdinaryChildParent(
    const PlayableInstanceTable& instances, const ContainerPlaybackTable& containers,
    const EnginePlayableServiceRow& row,
    PlayableInstanceHandle selected, std::uint64_t expectedEpoch) noexcept {
    const auto child = instances.Classify(selected);
    if (child.live)
        return (expectedEpoch == 0 || child.scheduleEpoch == expectedEpoch) ? child.parent : 0;

    // A completed nested frontier can release its instance before this service
    // visits again. Recover its parent only through the matching consumed receipt.
    for (std::uint32_t index = row.containerInstanceCount; index-- > 0;) {
        const auto instance = row.containerInstances[index];
        const auto owner = instances.Classify(instance);
        ContainerPlaybackRow playback{};
        if (owner.live && containers.Capture(instance, &playback) &&
            playback.expectedScheduleEpoch == owner.scheduleEpoch && playback.activeChild == 0 &&
            playback.lastConsumedChild == selected && playback.lastConsumedChildEpoch != 0 &&
            (expectedEpoch == 0 || playback.lastConsumedChildEpoch == expectedEpoch) &&
            playback.lastConsumedOutcomeOrdinal != 0) return instance;
    }
    return 0;
}

bool CaptureOrdinaryContainerNavigation(
    const PlayableInstanceTable& instances, const ContainerPlaybackTable& containers,
    const EnginePlayableServiceRow& row,
    OrdinaryContainerNavigation& path) noexcept {
    path.count = 0;
    if (!IsOrdinaryContainerStart(row) || row.rootInstance == 0 ||
        row.root.kind != PlayableKindV1::Container ||
        row.selectionCount > row.selectionPath.size()) return false;
    auto current = row.frontierChildService.Valid()
        ? ResolveOrdinaryChildParent(instances, containers, row, row.frontierChildService.owner, row.frontierChildService.epoch)
        : ResolveOrdinaryChildParent(instances, containers, row, row.activeLeafInstance);
    bool rootFound = false;
    for (std::uint32_t step = 0;
         current != 0 && step < instances.Capacity(); ++step) {
        const auto view = instances.Classify(current);
        if (!view.live) return false;
        if (view.kind == PlayableKind::Container) {
            if (path.count == path.nodes.size()) return false;
            path.nodes[path.count++].instance = current;
        }
        if (current == row.rootInstance) {
            rootFound = view.kind == PlayableKind::Container;
            break;
        }
        current = view.parent;
    }
    if (!rootFound || path.count == 0 || path.count > row.selectionCount) return false;
    std::reverse(path.nodes.begin(), path.nodes.begin() + path.count);
    std::uint32_t prefix = 0;
    while (prefix < row.containerInstanceCount &&
           row.containerInstances[prefix] != row.rootInstance) ++prefix;
    if (prefix == row.containerInstanceCount ||
        prefix > row.selectionCount - path.count) return false;
    // Accepted instances own completion even after authoring changes. Current
    // program authority is checked when admitting the next selected frontier.
    for (std::uint32_t index = 0; index < path.count; ++index) {
        auto& node = path.nodes[index];
        node.pathPrefixCount = prefix + index;
        const auto instance = instances.Classify(node.instance);
        ContainerPlaybackRow playback{};
        const auto& selected = row.selectionPath[prefix + index];
        if (!containers.Capture(node.instance, &playback) ||
            playback.expectedScheduleEpoch != instance.scheduleEpoch ||
            playback.containerStableId == VnObjectId{} || playback.programSemanticFingerprint == 0 ||
            selected.kind != PlayableKindV1::Container ||
            selected.objectId != playback.containerStableId ||
            selected.childOrdinal != row.selectedChildOrdinals[prefix + index] ||
            (index == 0 && !row.parentService.Valid() && (playback.containerStableId != row.root.stableId ||
                (row.root.expectedProgramSemanticFingerprint != 0 &&
                 playback.programSemanticFingerprint !=
                    row.root.expectedProgramSemanticFingerprint))) ||
            (playback.mode != static_cast<std::uint8_t>(ContainerModeV1::Random) &&
             playback.mode != static_cast<std::uint8_t>(ContainerModeV1::Sequence))) {
            return false;
        }
    }
    return true;
}
} // namespace harken
