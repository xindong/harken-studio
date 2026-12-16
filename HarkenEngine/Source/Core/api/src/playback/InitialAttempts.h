#pragma once

#include "../Engine.h"
#include "../HarkenApiInternal.h"
#include "../schedule/LeafPreparation.h"
#include "ChildHandoff.h"
#include "FrontierOwnership.h"

namespace harken_api {

template<class Visitor>
bool VisitInitialScheduleAttempts(harken::Engine& engine,
    harken::EngineActionPlayScratch& root, Visitor&& visit, std::size_t depth = 0) noexcept {
    if (depth >= engine.actionPlayScratch.size() || !visit(root)) return false;
    if (root.storage.scheduleChildren == nullptr) return true;
    const auto& children = *root.storage.scheduleChildren;
    if (children.count > children.owners.size()) return false;
    for (std::uint32_t index = 0; index < children.count; ++index) {
        const auto& owner = children.owners[index];
        auto* child = FindFrontierAttempt(engine, owner.child);
        if (owner.engine != &engine || child == nullptr ||
            FindFrontierAttempt(engine, owner.parent) != &root ||
            !VisitInitialScheduleAttempts(engine, *child, visit, depth + 1u)) return false;
    }
    return true;
}

template <typename Visitor>
bool VisitInitialAttemptServices(harken::Engine& engine,
    harken::EngineActionPlayScratch& attempt, Visitor&& visit) noexcept {
    if (attempt.frontierServiceCount > attempt.storage.frontierServices.size()) return false;
    if (attempt.row != nullptr && !visit(*attempt.row)) return false;
    for (std::uint32_t index = 0; index < attempt.frontierServiceCount; ++index) {
        auto* service = engine.ResolvePlayableService(attempt.storage.frontierServices[index].service);
        if (service == nullptr || service == attempt.row || !visit(*service)) return false;
    }
    return true;
}

template<class Visitor>
bool VisitPrivateInitialForest(harken::Engine& engine,
    harken::EngineActionPlayScratch& root, Visitor&& visit, std::size_t depth = 0) noexcept {
    if (depth >= engine.actionPlayScratch.size() || !visit(root)) return false;
    if (root.storage.scheduleChildren == nullptr) return true;
    const auto& children = *root.storage.scheduleChildren;
    if (children.count > children.owners.size()) return false;
    for (std::uint32_t index = 0; index < children.count; ++index) {
        const auto& owner = children.owners[index];
        if (owner.engine != &engine || FindFrontierAttempt(engine, owner.parent) != &root) return false;
        if (!owner.child.Valid()) continue;
        auto* child = FindFrontierAttempt(engine, owner.child);
        if (child == nullptr || !VisitPrivateInitialForest(engine, *child, visit, depth + 1u)) return false;
    }
    return true;
}

template <std::size_t Capacity>
bool CancelPreparedMemberStorage(
    harken::Engine& engine, std::size_t logicalBase, std::uint32_t& count,
    const std::array<std::size_t, Capacity>& physicalSlots,
    const std::array<harken::EnginePlayableMemberReference, Capacity>& priorReferences) noexcept {
    while (count != 0) {
        const auto index = count - 1u;
        const auto slot = physicalSlots[index];
        const auto& reference = engine.ReadPlayableMemberReference(logicalBase + index);
        harken::EnginePlayableServiceRow* owner = nullptr;
        std::size_t resolved = 0;
        if (!engine.ResolvePlayableMember(reference, &owner, &resolved) || resolved != slot) return false;
        if (reference.memberOffset < owner->memberPrograms.size() &&
            !engine.ReleaseMemberProgram(*owner, reference.memberOffset)) return false;
        if (!engine.ReleasePlayableMember(*owner, reference.memberOffset)) return false;
        if (!engine.SetPlayableMemberReference(logicalBase + index, priorReferences[index])) return false;
        --count;
    }
    return true;
}

} // namespace harken_api
