#include "../Engine.h"

namespace harken {
void Engine::SetPlayableServiceOccupied(EnginePlayableServiceRow& row, bool occupied) noexcept {
    assert(row.identity.slot < playableServices.size() &&
        &playableServices[row.identity.slot] == &row);
    const auto identity = CapturePlayableServiceWorkIdentity(row.identity.slot);
    if (!occupied) {
        ForgetScheduleAggregateDue(row);
        SetPlayableServiceSourceExits(row, false);
        SetRootArmRetirementWatch(row, false);
    }
    SetPlayableServiceNeedsWork(row, occupied);
    const bool recorded = playableServiceWork.SetMembership(identity, RuntimeActivitySet::Active,
        occupied, [&](PlayableServiceWorkIdentity current) noexcept {
            return current == CapturePlayableServiceWorkIdentity(current.slot);
        });
    assert(recorded);
    if (!recorded) {
        RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
        return;
    }
    if (occupied) LinkPlayableServiceCohort(row);
    else UnlinkPlayableServiceCohort(row);
}

void Engine::SetPlayableServiceNeedsWork(EnginePlayableServiceRow& row, bool pending) noexcept {
    const auto identity = CapturePlayableServiceWorkIdentity(row.identity.slot);
    const bool recorded = playableServiceWork.SetMembership(identity, RuntimeActivitySet::Dirty,
        pending, [&](PlayableServiceWorkIdentity current) noexcept {
            return current == CapturePlayableServiceWorkIdentity(current.slot);
        });
    assert(recorded);
    if (!recorded) RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
    if (pending) {
        // Source receipts wake the exact registered parent before the child
        // can retire. Keep its deadline until service actually handles it.
        auto* parent = ResolvePlayableService(row.parentService);
        if (parent != nullptr && scheduleAggregateDue.Prepared(
                CapturePlayableServiceWorkIdentity(parent->identity.slot))) {
            const auto parentIdentity = CapturePlayableServiceWorkIdentity(parent->identity.slot);
            if (!playableServiceWork.MarkDirty(parentIdentity,
                    [&](PlayableServiceWorkIdentity current) noexcept {
                        return current == CapturePlayableServiceWorkIdentity(current.slot);
                    })) RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
        }
        // Shared source groups can span several real parent services.
        // Their exact synchronization owner must observe the same wake.
        auto* sourceOwner = ResolvePlayableService(row.scheduleSourceSyncOwner);
        if (sourceOwner != nullptr && sourceOwner != &row) {
            const auto ownerIdentity = CapturePlayableServiceWorkIdentity(sourceOwner->identity.slot);
            if (!playableServiceWork.MarkDirty(ownerIdentity,
                    [&](PlayableServiceWorkIdentity current) noexcept {
                        return current == CapturePlayableServiceWorkIdentity(current.slot);
                    })) RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
        }
    }
}

void Engine::SetPlayableServiceSourceExits(EnginePlayableServiceRow& row, bool present) noexcept {
    // NextBlock navigates source-exit owners; the child descriptors own the work.
    const auto identity = CapturePlayableServiceWorkIdentity(row.identity.slot);
    const bool recorded = playableServiceWork.SetMembership(identity, RuntimeActivitySet::NextBlock,
        present, [&](PlayableServiceWorkIdentity current) noexcept {
            return current == CapturePlayableServiceWorkIdentity(current.slot);
        });
    assert(recorded);
    if (!recorded) RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
}

void Engine::SetPlayableServiceCohortRoot(EnginePlayableServiceRow& row,
    ActionFiringHandle root) noexcept {
    assert(row.identity.slot < playableServices.size() &&
        &playableServices[row.identity.slot] == &row);
    if (row.pendingImmediateCohortRoot_ == root) return;
    const bool occupied = row.cohortLinked_;
    UnlinkPlayableServiceCohort(row);
    row.pendingImmediateCohortRoot_ = root;
    if (occupied) LinkPlayableServiceCohort(row);
}

auto Engine::NextOccupiedPlayableCohortService(
    ActionFiringHandle root, PlayableCohortCursor* cursor) noexcept -> EnginePlayableServiceRow* {
    // Exhaustion is sticky, even if a callback later inserts another row.
    if (cursor == nullptr || cursor->nextSlot == UINT32_MAX) return nullptr;
    auto slot = playableCohortBuckets_[PlayableCohortBucket(root)].head;
    if (cursor->previous.Valid() && cursor->previous.slot < playableServices.size()) {
        const auto& previous = playableServices[cursor->previous.slot];
        if (previous.identity == cursor->previous && previous.cohortLinked_ &&
            previous.partition.Valid() && previous.pendingImmediateCohortRoot_ == root)
            slot = previous.cohortNext_;
    }
    // Follow current links, never a successor saved before native service callbacks.
    while (slot != UINT32_MAX) {
        auto& row = playableServices[slot];
        if (slot >= cursor->nextSlot && row.cohortLinked_ &&
            row.pendingImmediateCohortRoot_ == root &&
            CapturePlayableServiceWorkIdentity(slot).Valid()) {
            cursor->nextSlot = slot + 1u;
            cursor->previous = row.identity;
            return &row;
        }
        slot = row.cohortNext_;
    }
    cursor->nextSlot = UINT32_MAX;
    return nullptr;
}

void Engine::LinkPlayableServiceCohort(EnginePlayableServiceRow& row) noexcept {
    if (row.cohortLinked_) return;
    const auto slot = row.identity.slot;
    auto& bucket = playableCohortBuckets_[PlayableCohortBucket(row.pendingImmediateCohortRoot_)];
    // New higher slots, including ordinary root-zero services, append without a scan.
    if (bucket.tail != UINT32_MAX && bucket.tail < slot) {
        row.cohortPrevious_ = bucket.tail;
        row.cohortNext_ = UINT32_MAX;
        playableServices[bucket.tail].cohortNext_ = slot;
        bucket.tail = slot;
        row.cohortLinked_ = true;
        return;
    }
    auto* next = &bucket.head;
    auto previous = UINT32_MAX;
    while (*next != UINT32_MAX && *next < slot) {
        previous = *next;
        next = &playableServices[previous].cohortNext_;
    }
    row.cohortPrevious_ = previous;
    row.cohortNext_ = *next;
    if (*next != UINT32_MAX) playableServices[*next].cohortPrevious_ = slot;
    else bucket.tail = slot;
    *next = slot;
    row.cohortLinked_ = true;
}

void Engine::UnlinkPlayableServiceCohort(EnginePlayableServiceRow& row) noexcept {
    if (!row.cohortLinked_) return;
    auto& bucket = playableCohortBuckets_[PlayableCohortBucket(row.pendingImmediateCohortRoot_)];
    if (row.cohortPrevious_ == UINT32_MAX)
        bucket.head = row.cohortNext_;
    else playableServices[row.cohortPrevious_].cohortNext_ = row.cohortNext_;
    if (row.cohortNext_ != UINT32_MAX)
        playableServices[row.cohortNext_].cohortPrevious_ = row.cohortPrevious_;
    else bucket.tail = row.cohortPrevious_;
    row.cohortPrevious_ = UINT32_MAX;
    row.cohortNext_ = UINT32_MAX;
    row.cohortLinked_ = false;
}
} // namespace harken
