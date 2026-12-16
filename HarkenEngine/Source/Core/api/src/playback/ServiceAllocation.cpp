#include "../Engine.h"

namespace harken {
bool Engine::EnsureActionPlaySlot(std::uint32_t slot, bool needsContainerState) noexcept {
    needsContainerState |= actionPlayScratch.HasPreparedBacking();
    if (actionPlayScratch.IsConstructed(slot) &&
        (!needsContainerState || actionPlayStorage[slot].containerStoragePrepared)) {
        if (needsContainerState) actionPlayScratch[slot].PrepareQueueScratchArrays();
        return true;
    }
    if (slot >= actionPlayScratch.size() || memguard::IsAudioTagged() ||
        actionPlayScratch.PreparedUseActive()) return false;
    if (!actionPlayStorage.Emplace(slot, config.maxPlayableInstances, playableStorage.memberStride,
            std::max(config.maxTransactionEvents, config.maxKnownScheduleLeaves * 4u),
            &actionPlayOwnerLimits, false)) return false;
    if (needsContainerState && !actionPlayStorage[slot].PrepareContainerStorage()) return false;
    if (!pendingOrdinarySelections.Emplace(slot) || !preparedPendingVariableGroups.Emplace(slot)) return false;
    if (!actionPlayScratch.Emplace(slot, actionPlayStorage[slot])) return false;
    if (needsContainerState) actionPlayScratch[slot].PrepareQueueScratchArrays();
    return true;
}

bool Engine::PreparePrivateInitialVcLaneStorage(EngineActionPlayScratch& scratch) noexcept {
    auto& held = scratch.privateInitialVcPageCohort;
    if (memguard::IsAudioTagged() || !scratch.prepared || !scratch.variableControl ||
        held.backing != EngineActionPlayScratch::PrivateInitialVcPageCohort::Backing::None ||
        held.sequence != 0 || held.laneMemberCount != 0 || held.laneOwnedGroupCount != 0 ||
        held.laneArmPreparationCount != 0 || held.laneMembersDeclared ||
        held.laneTransferRequired || held.pageTransferRequired || held.laneAcceptedOriginals) return false;
    auto& storage = scratch.storage;
    const auto capacity = storage.privateInitialVcLaneCapacity;
    try {
        const auto grow = [capacity](auto& column) {
            if (column.size() >= capacity) return;
            detail::CheckedGrow(column, capacity, detail::LogicAllocSite::PrivateVcLaneStorage);
            column.resize(capacity);
        };
        grow(storage.privateInitialVcLaneMembers);
        grow(storage.privateInitialVcLaneGroups);
        grow(storage.privateInitialVcArmPreparations);
        // No reader borrows these arrays before cohort preparation. Retain
        // their full backing once prepared, including across failed retries.
        held.laneMemberManifests = storage.privateInitialVcLaneMembers;
        return true;
    } catch (...) { harken::detail::RecordCurrentLogicAllocFailure(harken::detail::LogicAllocSite::EngineStorage); return false; }
}

bool Engine::PrepareActionPlayBacking(std::uint32_t low, std::uint32_t high,
    StableSlotStorage<EngineActionPlayScratch>::Preparation* out, PreparedTreeWidth* tree) noexcept {
    if (out == nullptr || out->Valid() || memguard::IsAudioTagged() ||
        actionPlayScratch.PreparedUseActive()) return false;
    // Generic allowances promise full storage, including existing Sound rows
    // that can become reusable while the allowance remains outstanding.
    for (auto& scratch : actionPlayScratch) {
        if (!scratch.storage.PrepareContainerStorage()) return false;
        scratch.PrepareQueueScratchArrays();
    }
    const auto width = std::max(RequiredDeferredTreeWidth(), tree ? tree->width : 0u);
    if (!actionPlayScratch.PrepareBacking(low, high,
            [this, width](const auto& scratch) noexcept { return CanPrepareIdleTree(scratch, width); },
            [this, width](std::uint32_t slot) noexcept { return PrepareIdleTree(slot, width); }, out, width != 0))
        return false;
    if (!tree || !tree->width) return true;
    try {
        tree->widthEntry = deferredTreeWidths.insert(tree->width);
        tree->widths = &deferredTreeWidths;
        return true;
    } catch (...) {
        detail::RecordCurrentLogicAllocFailure(detail::LogicAllocSite::ActionPlayContainerStorage);
        return false;
    }
}

bool Engine::RecordOriginalWorldNoPackPreparation(EngineActionPlayScratch& scratch,
    const ActionObjectRefV1& target, const PlayableWorldViewV1& world) noexcept {
    if (packComposition.Authority() == PackAuthorityMode::Pack ||
        scratch.packLeaseOwned || scratch.packLease.leaseToken != 0 ||
        scratch.storage.originalPackLease.Valid() || scratch.storage.originalDeferredPackRecord.Valid() ||
        scratch.storage.generation == 0 || scratch.storage.phase == EngineFrontierAttemptPhase::Free ||
        scratch.storage.phase == EngineFrontierAttemptPhase::Quarantined ||
        !std::any_of(actionPlayScratch.begin(), actionPlayScratch.end(),
            [&scratch](const auto& actual) noexcept { return &actual == &scratch; })) return false;
    if (world.generation == 0) return false;
    auto& original = scratch.storage.originalWorldNoPackPreparation;
    if (original.receiver_ != nullptr)
        return original.receiver_ == this && original.storage_ == &scratch.storage &&
            original.storageGeneration_ == scratch.storage.generation &&
            original.worldGeneration_ == world.generation && original.project_ == world.identity.projectId &&
            original.worldFingerprint_ == world.identity.runtimeSemanticFingerprint &&
            original.target_.kind == target.kind && original.target_.stableId == target.stableId &&
            original.target_.expectedProgramSemanticFingerprint == target.expectedProgramSemanticFingerprint;
    original.receiver_ = this;
    original.storage_ = &scratch.storage;
    original.storageGeneration_ = scratch.storage.generation;
    original.worldGeneration_ = world.generation;
    original.project_ = world.identity.projectId;
    original.worldFingerprint_ = world.identity.runtimeSemanticFingerprint;
    original.target_ = target;
    return true;
}

bool Engine::PrepareOriginalPlayableServiceStorage(EnginePlayableServiceRow& row,
    PlayableInstanceHandle owner, std::uint64_t epoch, EnginePlayableStartRow& invocation,
    bool rootService, EngineActionPlayScratch::PreparedVariableControlOwnerContext* context,
    EngineActionPlayStorage* preparingStorage,
    const EnginePlayableServiceRow* preparingParent) noexcept {
    if (owner == 0 || epoch == 0 || row.phase != EnginePlayableStartPhase::Free ||
        row.actionPrepared || row.partition.Valid() || row.quarantined || invocation.quarantined ||
        invocation.generation == 0 || invocation.serviceCount == UINT32_MAX ||
        (rootService ? invocation.serviceCount != 0 : invocation.serviceCount == 0) ||
        row.identity.slot >= playableServices.size() ||
        &playableServices[row.identity.slot] != &row ||
        invocation.slot >= playableStarts.size() || &playableStarts[invocation.slot] != &invocation)
        return false;
    const OriginalPlayableServiceLifetimeHolder* parentOriginal = nullptr;
    if (preparingParent != nullptr) {
        if (!MatchesOriginalPlayableServiceStorage(*preparingParent) ||
            preparingParent->invocation != &invocation ||
            preparingParent->invocationGeneration != invocation.generation) return false;
        parentOriginal = &originalPlayableServiceLifetimeHolders[preparingParent->identity.slot];
    }
    if (preparingStorage != nullptr) {
        const bool actualStorage = std::any_of(actionPlayStorage.begin(), actionPlayStorage.end(),
            [preparingStorage](const auto& actual) noexcept { return &actual == preparingStorage; });
        if (!actualStorage || preparingStorage->generation == 0 ||
            preparingStorage->phase == EngineFrontierAttemptPhase::Free ||
            preparingStorage->phase == EngineFrontierAttemptPhase::Quarantined) return false;
        const auto& association = preparingStorage->originalInvocationStorage;
        if (association.engine_ != nullptr) return false;
        if (!preparingStorage->originalPendingVariableProducer.Empty()) return false;
        if (nextOriginalPendingVariableProducerMarker == UINT64_MAX) {
            RequireRecreation(VN_RUNTIME_FAULT_GENERATION_EXHAUSTED);
            return false;
        }
        if (preparingStorage->originalDeferredPackRecord.Valid() &&
            OriginalPreparingPackOwner(*preparingStorage) == nullptr) {
            RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
            return false;
        }
        if (auto* issuedPack = OriginalPreparingPackOwner(*preparingStorage)) {
            const auto& owner = *issuedPack;
            if (owner.receiver_ != this || !packComposition.MatchesOriginalLease(owner.native_) ||
                (preparingStorage->originalPackLease.Valid() &&
                 preparingStorage->originalPackLeaseGeneration != preparingStorage->generation) ||
                invocation.originalPackLease.Valid()) return false;
            const auto& pack = packComposition.originalLeaseRecords_[owner.native_.index_];
            if (pack.phase != PackComposition::OriginalLeasePhase::Live ||
                (pack.originalInvocation != nullptr && !pack.originalInvocationEnded)) return false;
        }
    }
    const bool inheritPackDuty = parentOriginal != nullptr && parentOriginal->packDutyOwner_ != nullptr &&
        (preparingStorage == nullptr || OriginalPreparingPackOwner(*preparingStorage) == nullptr);
    const bool inheritWorldDuty = parentOriginal != nullptr && parentOriginal->HasOriginalWorldNoPackDuty() &&
        (preparingStorage == nullptr || (!HasOriginalWorldNoPackPreparation(*preparingStorage) &&
            OriginalPreparingPackOwner(*preparingStorage) == nullptr));
    if ((inheritPackDuty || inheritWorldDuty) &&
        !MatchesOriginalPlayableServicePackDuty(*parentOriginal)) return false;
    auto& original = originalPlayableServiceLifetimeHolders[row.identity.slot];
    if (original.engine_ != nullptr || original.baseline_.Valid()) return false;
    if (!playableServiceWork.Prepare({row.identity.generation, row.identity.slot, 0}))
        return false;
    const auto partition = context == nullptr
        ? playablePartitions.Reserve(row.identity, nullptr, &original.baseline_)
        : context->ReserveOriginalService(playablePartitions, this, row, &original.baseline_);
    if (!partition.Valid()) {
        if (playablePartitions.OriginalStorageIssuerExhausted()) RequireRecreation(VN_RUNTIME_FAULT_GENERATION_EXHAUSTED);
        return false;
    }
    row.invocation = &invocation;
    row.invocationGeneration = invocation.generation;
    ++invocation.serviceCount;
    if (rootService) {
        invocation.rootService = row.identity;
        invocation.deferredTreeOwner = preparingDeferredTreeOwner;
    }
    row.partition = partition;
    row.ownerInstance = owner;
    row.ownerEpoch = epoch;
    row.actionPrepared = true;
    SetPlayableServiceOccupied(row, true);
    original.engine_ = this;
    original.service_ = &row;
    original.invocation_ = &invocation;
    original.reference_ = {row.identity, owner, epoch, invocation.generation};
    if (preparingStorage != nullptr) {
        auto& association = preparingStorage->originalInvocationStorage;
        association.engine_ = this;
        association.attempt_ = preparingStorage;
        association.attemptGeneration_ = preparingStorage->generation;
        association.invocation_ = &invocation;
        association.invocationGeneration_ = invocation.generation;
        if (rootService) {
            invocation.preparingStorage = preparingStorage;
            invocation.preparingStorageGeneration = preparingStorage->generation;
        }
        if (auto* issuedPack = OriginalPreparingPackOwner(*preparingStorage)) {
            auto& pack = packComposition.originalLeaseRecords_[issuedPack->native_.index_];
            pack.originalPreparingStorage = preparingStorage;
            pack.originalPreparingGeneration = preparingStorage->generation;
            pack.originalInvocation = &invocation;
            pack.originalInvocationGeneration = invocation.generation;
            pack.originalInvocationSlot = invocation.slot;
            pack.originalInvocationEnded = false;
            original.packDuty_ = preparingStorage->originalPackLease.Valid()
                ? OriginalPlayableServicePackDuty::OriginalScratchOwns
                : OriginalPlayableServicePackDuty::OriginalDeferredRecordOwns;
            original.packDutyOwner_ = issuedPack;
            original.packDutyLease_ = issuedPack->OriginalLease();
            original.packDutyNativeRow_ = issuedPack->native_.index_;
            original.packDutyNativeToken_ = issuedPack->native_.token_;
            original.packDutyNativeIncarnation_ = issuedPack->native_.incarnation_;
            original.packDutyDeferredRecord_ = preparingStorage->originalDeferredPackRecord;
        }
    }
    if (inheritPackDuty) {
        // The same native invocation owns the parent's actual lease episode.
        original.packDuty_ = parentOriginal->packDuty_;
        original.packDutyOwner_ = parentOriginal->packDutyOwner_;
        original.packDutyLease_ = parentOriginal->packDutyLease_;
        original.packDutyNativeRow_ = parentOriginal->packDutyNativeRow_;
        original.packDutyNativeToken_ = parentOriginal->packDutyNativeToken_;
        original.packDutyNativeIncarnation_ = parentOriginal->packDutyNativeIncarnation_;
        original.packDutyDeferredRecord_ = parentOriginal->packDutyDeferredRecord_;
    }
    original.preparingStorage_ = preparingStorage != nullptr ? preparingStorage :
        parentOriginal == nullptr ? nullptr : parentOriginal->preparingStorage_;
    original.preparingStorageGeneration_ = preparingStorage != nullptr ? preparingStorage->generation :
        parentOriginal == nullptr ? 0 : parentOriginal->preparingStorageGeneration_;
    if (preparingStorage != nullptr && HasOriginalWorldNoPackPreparation(*preparingStorage)) {
        const auto& duty = preparingStorage->originalWorldNoPackPreparation;
        original.packDuty_ = OriginalPlayableServicePackDuty::WorldNoPack;
        original.worldNoPackGeneration_ = duty.worldGeneration_;
        original.worldNoPackProject_ = duty.project_;
        original.worldNoPackFingerprint_ = duty.worldFingerprint_;
        original.worldNoPackTarget_ = duty.target_;
    } else if (inheritWorldDuty) {
        // Continuation scratch may have no new authority. It inherits the
        // parent's frozen world, just as a child inherits a Pack lease.
        original.packDuty_ = OriginalPlayableServicePackDuty::WorldNoPack;
        original.worldNoPackGeneration_ = parentOriginal->worldNoPackGeneration_;
        original.worldNoPackProject_ = parentOriginal->worldNoPackProject_;
        original.worldNoPackFingerprint_ = parentOriginal->worldNoPackFingerprint_;
        original.worldNoPackTarget_ = parentOriginal->worldNoPackTarget_;
    }
    if (context != nullptr) {
        const bool recorded = context->RecordOriginalServiceAssociation();
        assert(recorded);
        (void)recorded;
    }
    if (preparingStorage != nullptr) {
        auto& producer = preparingStorage->originalPendingVariableProducer;
        producer.engine_ = this;
        producer.storage_ = preparingStorage;
        producer.storageGeneration_ = preparingStorage->generation;
        producer.service_ = &row;
        producer.invocation_ = &invocation;
        producer.reference_ = original.reference_;
        producer.marker_ = ++nextOriginalPendingVariableProducerMarker;
    }
    if (originalPlayableServiceReservedHookForTest != nullptr)
        originalPlayableServiceReservedHookForTest(*this, original, originalPlayableServiceReservedContextForTest);
    return true;
}

bool Engine::MatchesOriginalPlayableServicePackDuty(
    const OriginalPlayableServiceLifetimeHolder& original) const noexcept {
    if (original.engine_ != this || original.service_ == nullptr ||
        original.service_->identity.slot >= originalPlayableServiceLifetimeHolders.size() ||
        &originalPlayableServiceLifetimeHolders[original.service_->identity.slot] != &original ||
        !MatchesOriginalPlayableServiceStorage(*original.service_)) return false;
    if (original.packDuty_ == OriginalPlayableServicePackDuty::WorldNoPack)
        return original.worldNoPackGeneration_ != 0 && original.packDutyOwner_ == nullptr &&
            original.invocation_->packLease.leaseToken == 0 && !original.invocation_->originalPackLease.Valid();
    const auto* owner = original.packDutyOwner_;
    if (owner == nullptr || owner->receiver_ != this ||
        !packComposition.MatchesOriginalLease(owner->native_) ||
        owner->native_.index_ != original.packDutyNativeRow_ ||
        owner->native_.token_ != original.packDutyNativeToken_ ||
        owner->native_.incarnation_ != original.packDutyNativeIncarnation_ ||
        !packComposition.SameFullOriginalLease(owner->OriginalLease(), original.packDutyLease_)) return false;
    const auto& pack = packComposition.originalLeaseRecords_[owner->native_.index_];
    if (pack.phase != PackComposition::OriginalLeasePhase::Live ||
        pack.originalInvocation != original.invocation_ ||
        pack.originalInvocationGeneration != original.reference_.invocationGeneration ||
        pack.originalInvocationSlot != original.invocation_->slot || pack.originalInvocationEnded) return false;
    if (original.packDuty_ == OriginalPlayableServicePackDuty::OriginalInvocationOwns)
        return owner == &original.invocation_->originalPackLease &&
            packComposition.SameFullOriginalLease(original.invocation_->packLease, original.packDutyLease_);
    // Nested services retain their own scratch; the invocation identifies the actual lease owner.
    const auto* storage = original.invocation_->preparingStorage;
    const auto generation = original.invocation_->preparingStorageGeneration;
    if (storage == nullptr || storage->generation != generation ||
        pack.originalPreparingStorage != storage ||
        pack.originalPreparingGeneration != generation ||
        !OriginalPreparingStorageBelongsToInvocation(*storage, *original.invocation_)) return false;
    if (original.packDuty_ == OriginalPlayableServicePackDuty::OriginalScratchOwns)
        return owner == &storage->originalPackLease &&
            storage->originalPackLeaseGeneration == generation &&
            !original.packDutyDeferredRecord_.Valid();
    if (original.packDuty_ != OriginalPlayableServicePackDuty::OriginalDeferredRecordOwns ||
        !MatchesOriginalDeferredPackRecord(original.packDutyDeferredRecord_) ||
        storage->originalDeferredPackRecord.slot != original.packDutyDeferredRecord_.slot ||
        storage->originalDeferredPackRecord.generation != original.packDutyDeferredRecord_.generation)
        return false;
    const auto& deferred = originalDeferredPackHolders[original.packDutyDeferredRecord_.slot];
    const auto state = actionDeferredRecords.State(original.packDutyDeferredRecord_);
    return !deferred.transferred_ && !deferred.returned_ && owner == &deferred.original_ &&
        (state == ActionDeferredRecordState::Claimed || state == ActionDeferredRecordState::CancelRequested);
}

bool Engine::BorrowOriginalPlayableServiceLifetime(const OriginalPlayableServiceLifetimeHolder& original,
    OriginalPlayableServiceLifetimePin* out) noexcept {
    if (out == nullptr || out->engine_ != nullptr || out->original_ != nullptr || out->storage_.Valid() ||
        original.engine_ != this || original.service_ == nullptr ||
        !MatchesOriginalPlayableServiceStorage(*original.service_) ||
        !MatchesOriginalPlayableServicePackDuty(original)) return false;
    OriginalPlayableServiceLifetimePin loan;
    if (!playablePartitions.BorrowOriginalStorage(original.baseline_, &loan.storage_)) return false;
    loan.engine_ = this;
    loan.original_ = &original;
    loan.reference_ = original.reference_;
    loan.partition_ = original.service_->partition;
    *out = std::move(loan);
    return true;
}

bool Engine::MatchesOriginalPlayableServiceLifetime(const OriginalPlayableServiceLifetimePin& loan) const noexcept {
    const auto* original = loan.original_;
    if (loan.engine_ != this || original == nullptr || original->engine_ != this ||
        original->service_ == nullptr || original->reference_.token.slot >= originalPlayableServiceLifetimeHolders.size() ||
        &originalPlayableServiceLifetimeHolders[original->reference_.token.slot] != original ||
        !MatchesOriginalPlayableServiceStorage(*original->service_) ||
        !MatchesOriginalPlayableServicePackDuty(*original)) return false;
    return original->reference_.token == loan.reference_.token &&
        original->reference_.owner == loan.reference_.owner && original->reference_.epoch == loan.reference_.epoch &&
        original->reference_.invocationGeneration == loan.reference_.invocationGeneration &&
        original->service_->partition.slot == loan.partition_.slot &&
        original->service_->partition.generation == loan.partition_.generation &&
        playablePartitions.OriginalStorageMatches(loan.storage_, loan.partition_, loan.reference_.token);
}

auto Engine::ResolvePendingSelectionCensusProducer(
    const EngineInitialSelectionProducer& cell) noexcept -> EnginePendingSelectionBatch* {
    if (cell.returned || !cell.token.Valid() || !actionPlayScratch.IsConstructed(cell.token.slot) ||
        !actionPlayStorage.IsConstructed(cell.token.slot)) return nullptr;
    auto& scratch = actionPlayScratch[cell.token.slot];
    auto& storage = actionPlayStorage[cell.token.slot];
    auto* row = ResolvePlayableService(cell.service);
    if (&scratch.storage != &storage || storage.generation != cell.token.generation ||
        storage.phase == EngineFrontierAttemptPhase::Free || scratch.row != row || row == nullptr ||
        !row->InvocationValid() || row->Invocation().actionFiring != cell.firing ||
        !storage.initialSelection.BoundFor(cell.token.generation) ||
        !SameSelectionProducerIdentity(storage.initialSelection.identity, cell.identity)) return nullptr;
    EnginePendingSelectionBatch* batch = nullptr;
    if (!cell.variableControl) {
        auto* holder = PendingOrdinarySelectionFor(storage);
        if (holder == nullptr || !MatchesPendingOrdinarySelection(*holder, storage, *row) ||
            !SameSelectionServiceReference(holder->reference, cell.service)) return nullptr;
        batch = &storage.initialSelectionBatch;
    } else {
        auto* prepared = PreparedPendingVariableGroupFor(storage);
        if (prepared == nullptr || (row->identity.slot >= acceptedPendingVariableGroups.size())) return nullptr;
        auto& accepted = acceptedPendingVariableGroups[row->identity.slot];
        const bool hasPrepared = !prepared->Empty();
        const bool hasAccepted = !accepted.Empty();
        if (hasPrepared == hasAccepted) return nullptr;
        auto& holder = hasPrepared ? *prepared : accepted;
        const auto root = row->Invocation().variableControlOuterRootInstance != 0
            ? row->Invocation().variableControlOuterRootInstance : row->rootInstance;
        if (holder.engine != this || !holder.cut.Valid() || !holder.producer.Valid() ||
            holder.producer.original_ != &storage.originalPendingVariableProducer || !holder.service.Valid() ||
            !playableInstances.IsOriginalLifetimePinFor(holder.root, root) ||
            !SameSelectionServiceReference(holder.reference, cell.service) ||
            !SameSelectionServiceReference(holder.service.FactoryReference(), cell.service)) return nullptr;
        // Before acceptance the storage owns it; afterwards only the VC holder does.
        if (hasPrepared) {
            if (!holder.initialSelectionBatch.Empty()) return nullptr;
            batch = &storage.initialSelectionBatch;
        } else {
            if (!storage.initialSelectionBatch.Empty() || !holder.accepted) return nullptr;
            batch = &holder.initialSelectionBatch;
        }
    }
    return batch->MatchesOwner(&selectionMemory, cell.identity) ? batch : nullptr;
}
} // namespace harken
