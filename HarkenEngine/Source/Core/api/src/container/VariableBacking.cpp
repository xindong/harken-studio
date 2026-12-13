#include "../Engine.h"

namespace harken {
bool Engine::AllowNativeBackingAllocation() noexcept {
    ++nativeBackingAllocationCountForTest;
    if (forcePreparedScheduleAllocationFailureForTest) return false;
    if (nativeBackingAllocationFailureCountdownForTest == 0) {
        detail::RecordLogicAllocFailure(detail::LogicAllocSite::EngineStorage);
        return false;
    }
    if (nativeBackingAllocationFailureCountdownForTest > 0) --nativeBackingAllocationFailureCountdownForTest;
    return true;
}

bool Engine::PrepareVariableControlOwners(EnginePlayableServiceRow& row,
    std::uint32_t controllers, std::uint32_t containers) noexcept {
    if (controllers > kMaxKnownScheduleLeaves + 64u || containers > kMaxKnownScheduleLeaves + 64u)
        return false;
    if (controllers <= row.variableControlControllers.size() && containers <= row.variableControlContainers.size())
        return true;
    if (memguard::IsAudioTagged() || nativeRuntimeBackingInUse != nullptr) return false;
    try {
        const auto grow = [&](auto& column, std::uint32_t count) {
            if (count <= column.size()) return true;
            if (count > column.capacity() && !AllowNativeBackingAllocation()) return false;
            column.resize(count);
            return true;
        };
        return grow(row.variableControlControllers, controllers) && grow(row.variableControlContainers, containers);
    } catch (...) { harken::detail::RecordCurrentLogicAllocFailure(harken::detail::LogicAllocSite::EngineStorage); return false; }
}

bool Engine::PrepareVariableControlInitialArms(EnginePlayableServiceRow& row, std::uint32_t count) noexcept {
    if (count > config.maxKnownScheduleLeaves + config.maxVariableControlLiveRows) return false;
    auto& arms = row.variableControlInitialArms;
    if (count <= arms.size()) return true;
    if (memguard::IsAudioTagged()) return false;
    if (nativeRuntimeBackingInUse != nullptr) {
        EngineVariableInitialArms* selected = nullptr;
        for (auto& root : nativeRuntimeBackingInUse->rootInitialArms) {
            if (root.service != row.identity) continue;
            if (root.arms.size() < count) return false;
            selected = &root.arms;
            break;
        }
        if (selected == nullptr) {
            for (auto& candidate : nativeRuntimeBackingInUse->initialArms) {
                if (candidate.storage.use_count() != 1 || candidate.size() < count) continue;
                if (selected == nullptr || candidate.size() < selected->size()) selected = &candidate;
            }
        }
        if (selected == nullptr) return false;
        std::fill(selected->storage->begin(), selected->storage->end(), TimelineArmToken{});
        if (arms.storage)
            std::copy(arms.storage->begin(), arms.storage->end(), selected->storage->begin());
        arms.storage = selected->storage;
        return true;
    }
    try {
        if (!arms.storage) {
            if (!AllowNativeBackingAllocation()) return false;
            arms.storage = std::make_shared<EngineVariableInitialArms::Values>(count);
        } else {
            if (count > arms.storage->capacity() && !AllowNativeBackingAllocation()) return false;
            arms.storage->resize(count);
        }
    }
    catch (...) { harken::detail::RecordCurrentLogicAllocFailure(harken::detail::LogicAllocSite::EngineStorage); return false; }
    return true;
}

bool Engine::ReleasePendingVariableNativeBacking(OriginalPendingVariableGroupHolder& group) noexcept {
    for (const auto& slot : group.nativeReplacementSlots) if (slot.borrower.Valid()) return false;
    for (const auto& slot : group.queueRoleReservations) {
        if (slot.borrower.Valid() || slot.state == QueueRoleReservationSlot::State::Borrowed ||
            (slot.state == QueueRoleReservationSlot::State::Available
                ? slot.directory.size() != slot.capacity :
                slot.state != QueueRoleReservationSlot::State::Consumed || !slot.directory.Empty())) return false;
    }
    std::vector<NativeReplacementSlot>().swap(group.nativeReplacementSlots);
    std::vector<QueueRoleReservationSlot>().swap(group.queueRoleReservations);
    group.nativeRuntimeBacking.reset();
    group.replacementControls.Release();
    return true;
}
} // namespace harken
