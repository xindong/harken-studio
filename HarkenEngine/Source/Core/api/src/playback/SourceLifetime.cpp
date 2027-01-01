#include "../Engine.h"

namespace harken {
bool Engine::OriginalPreparingInvocationStorageReady(const EngineActionPlayStorage& storage) const noexcept {
    const auto& original = storage.originalInvocationStorage;
    if (original.engine_ == nullptr) return true;
    if (original.engine_ != this || original.attempt_ != &storage ||
        original.attemptGeneration_ != storage.generation || original.invocation_ == nullptr ||
        original.invocation_->slot >= playableStarts.size() ||
        &playableStarts[original.invocation_->slot] != original.invocation_) return false;
    if (original.ended_) return true;
    if (original.invocation_->generation != original.invocationGeneration_ ||
        original.invocation_->serviceCount == 0) return false;
    std::uint32_t actualServices = 0;
    for (const auto& row : playableServices) {
        if (!row.partition.Valid() || row.invocation != original.invocation_ ||
            row.invocationGeneration != original.invocationGeneration_) continue;
        if (!CanReclaimOriginalPlayableServiceStorage(row)) return false;
        ++actualServices;
    }
    return actualServices == original.invocation_->serviceCount;
}

void Engine::ObserveOriginalPreparingStorageWait(const EnginePlayableServiceRow& row) noexcept {
    if (!MatchesOriginalPlayableServiceStorage(row) || CanReclaimOriginalPlayableServiceStorage(row)) return;
    const auto& serviceOriginal = originalPlayableServiceLifetimeHolders[row.identity.slot];
    auto* storage = serviceOriginal.preparingStorage_;
    if (storage == nullptr || storage->generation != serviceOriginal.preparingStorageGeneration_) return;
    auto& original = storage->originalInvocationStorage;
    if (original.engine_ == this && original.attempt_ == storage &&
        original.attemptGeneration_ == storage->generation && original.invocation_ == row.invocation &&
        original.invocationGeneration_ == row.invocationGeneration && !original.ended_)
        original.blocked_ = originalPlayableServiceLifetimeHolders[row.identity.slot].reference_;
}

bool Engine::HasObservedOriginalPreparingStorageWait(const EngineActionPlayStorage& storage) const noexcept {
    const auto& original = storage.originalInvocationStorage;
    if (original.engine_ != this || original.attempt_ != &storage ||
        original.attemptGeneration_ != storage.generation || original.ended_ || !original.blocked_.Valid())
        return false;
    if (original.blocked_.token.slot >= playableServices.size()) return false;
    const auto* row = &playableServices[original.blocked_.token.slot];
    return row->identity == original.blocked_.token && row->ownerInstance == original.blocked_.owner &&
        row->ownerEpoch == original.blocked_.epoch && row->invocation == original.invocation_ &&
        row->invocationGeneration == original.invocationGeneration_ &&
        MatchesOriginalPlayableServiceStorage(*row) && !CanReclaimOriginalPlayableServiceStorage(*row);
}

void Engine::TransferOriginalPreparingInvocationStorage(EngineActionPlayStorage& storage,
    EnginePlayableStartRow& invocation) noexcept {
    auto& original = storage.originalInvocationStorage;
    if (original.engine_ != this || original.attempt_ != &storage ||
        original.attemptGeneration_ != storage.generation || original.invocation_ != &invocation ||
        original.invocationGeneration_ != invocation.generation || invocation.packLease.leaseToken == 0) return;
    if (auto* issuedPack = OriginalPreparingPackOwner(storage)) {
        auto& owner = *issuedPack;
        const auto& pack = packComposition.originalLeaseRecords_[owner.native_.index_];
        const bool exact = owner.receiver_ == this && packComposition.MatchesOriginalLease(owner.native_) &&
            (!storage.originalPackLease.Valid() || storage.originalPackLeaseGeneration == storage.generation) &&
            pack.originalPreparingStorage == &storage && pack.originalPreparingGeneration == storage.generation &&
            pack.originalInvocation == &invocation && pack.originalInvocationGeneration == invocation.generation &&
            pack.originalInvocationSlot == invocation.slot && !pack.originalInvocationEnded &&
            packComposition.SameFullOriginalLease(pack.lease, invocation.packLease) &&
            !invocation.originalPackLease.Valid();
        assert(exact);
        if (!exact) { RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE); return; }
        // All staged duties refer to this one genuine owner before moving it.
        for (const auto& service : originalPlayableServiceLifetimeHolders) {
            if (service.engine_ != this || service.invocation_ != &invocation ||
                service.reference_.invocationGeneration != invocation.generation ||
                service.packDutyOwner_ != &owner) continue;
            const bool dutyReady = MatchesOriginalPlayableServicePackDuty(service);
            assert(dutyReady);
            if (!dutyReady) { RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE); return; }
        }
        invocation.originalPackLease = std::move(owner);
        // The native move is the only ownership transfer; no lease is acquired.
        for (auto& service : originalPlayableServiceLifetimeHolders) {
            if (service.engine_ != this || service.invocation_ != &invocation ||
                service.reference_.invocationGeneration != invocation.generation ||
                service.packDutyOwner_ != &owner) continue;
            service.packDuty_ = OriginalPlayableServicePackDuty::OriginalInvocationOwns;
            service.packDutyOwner_ = &invocation.originalPackLease;
            service.packDutyDeferredRecord_ = {};
        }
        if (MatchesOriginalDeferredPackRecord(storage.originalDeferredPackRecord)) {
            auto& original = originalDeferredPackHolders[storage.originalDeferredPackRecord.slot];
            original.transferred_ = true;
        }
        storage.originalPackLeaseGeneration = 0;
        storage.originalDeferredPackRecord = {};
    }
    if (invocation.preparingStorage == &storage &&
        invocation.preparingStorageGeneration == storage.generation) {
        invocation.preparingStorage = nullptr;
        invocation.preparingStorageGeneration = 0;
    }
    original.ForgetAfterScratchExit();
}

void Engine::EndOriginalPreparingInvocationStorage(EnginePlayableStartRow& invocation) noexcept {
    assert(invocation.serviceCount == 0);
    auto* packOwner = &invocation.originalPackLease;
    if (!packOwner->Valid() && invocation.preparingStorage != nullptr &&
        invocation.preparingStorageGeneration == invocation.preparingStorage->generation)
        if (auto* issuedPack = OriginalPreparingPackOwner(*invocation.preparingStorage)) packOwner = issuedPack;
    if (packOwner->Valid()) {
        auto& pack = packComposition.originalLeaseRecords_[packOwner->native_.index_];
        const bool exact = packOwner->receiver_ == this && packComposition.MatchesOriginalLease(packOwner->native_) &&
            pack.originalInvocation == &invocation && pack.originalInvocationGeneration == invocation.generation &&
            pack.originalInvocationSlot == invocation.slot && !pack.originalInvocationEnded;
        assert(exact);
        if (exact) pack.originalInvocationEnded = true;
        else RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
    }
    // End only already-issued associations at this actual final native exit.
    for (auto& storage : actionPlayStorage) {
        auto& original = storage.originalInvocationStorage;
        if (original.engine_ != this || original.attempt_ != &storage ||
            original.attemptGeneration_ != storage.generation || original.invocation_ != &invocation ||
            original.invocationGeneration_ != invocation.generation) continue;
        original.ended_ = true;
        original.blocked_ = {};
    }
}

bool Engine::ReclaimOriginalPlayableServiceStorage(EnginePlayableServiceRow& row,
    std::uint64_t completedSequence, bool published) noexcept {
    if (!CanReclaimOriginalPlayableServiceStorage(row) ||
        playablePartitions.CommitProofHeld(row.partition, row.identity) ||
        playablePartitions.Published(row.partition, row.identity) != published ||
        (published && !playablePartitions.CanRelease(row.partition, row.identity, completedSequence)))
        return false;
    if (!published && !playablePartitions.RollbackCommit(row.partition, row.identity)) return false;
    auto& original = originalPlayableServiceLifetimeHolders[row.identity.slot];
    original.ClearIdentity();
    original.baseline_.Return();
    // All native gates and last fallible pack/bank work already completed.
    // This producer-only final prefix cannot reenter a new structural borrow.
    return published ? playablePartitions.Release(row.partition, row.identity, completedSequence)
                     : playablePartitions.Cancel(row.partition, row.identity);
}

bool Engine::PrepareQueueSelectionStorage(const ContainerWorldInstallViewV1& world) noexcept {
    if (memguard::IsAudioTagged() || queueProjectionInUse) return false;
    std::uint32_t required = 0;
    for (std::uint32_t index = 0; index < world.containerCount; ++index) {
        const auto& program = world.containers[index];
        if (program.mode == ContainerModeV1::SequenceQueue ||
            program.mode == ContainerModeV1::RandomQueue)
            required = std::max(required, program.childCount);
    }
    if (required > kHardContainerChildCapacity) return false;
    try {
        if (queueSelectionChildScratch.size() < required) queueSelectionChildScratch.resize(required);
        if (queueRemainingScratch.size() < required) queueRemainingScratch.resize(required);
        if (queuePermutationScratch.size() < required) queuePermutationScratch.resize(required);
        if (queueProjectionScratch.size() <= required) queueProjectionScratch.resize(required + 1u);
        return true;
    } catch (...) { harken::detail::RecordCurrentLogicAllocFailure(harken::detail::LogicAllocSite::EngineStorage);
        return false;
    }
}

bool Engine::PrepareOriginalDecisionReservation(const DecisionReserveRequest& request,
    PreparedDecisionReservation* prepared) noexcept {
    OriginalDecisionLifetimePin actual;
    if (!decisions.PrepareReservation(request, prepared, &actual)) return false;
    const auto token = prepared->Token();
    // A free native row cannot coexist with a valid prior original cap.
    // The successful native factory already checked output and marker limits.
    assert(token.Valid() && token.slot < originalSingleDecisionBaselines.size() &&
        !originalSingleDecisionBaselines[token.slot].Valid());
    originalSingleDecisionBaselines[token.slot] = std::move(actual);
    return true;
}

bool Engine::PrepareOriginalSourceRowBacking(std::uint32_t count, bool fullSourceCommandBacking) noexcept {
    if (count > timelineArms.Capacity()) {
        try {
            if (initialRootArmPublicationRows.size() < count) initialRootArmPublicationRows.resize(count);
            if (!initialFrontierArmPins.empty() && initialFrontierArmPins.size() < count)
                initialFrontierArmPins.resize(count);
            if (!initialRootArmPublicationInputs.empty() && initialRootArmPublicationInputs.size() < count)
                initialRootArmPublicationInputs.resize(count);
#if HARKEN_ENGINE_DEV
            monitorPlaybackEvents.reserve(static_cast<std::size_t>(count) + playableInstances.ConstructedEntryCount());
#endif
        } catch (...) {
            detail::RecordCurrentLogicAllocFailure(detail::LogicAllocSite::EngineStorage);
            return false;
        }
        if ((pendingVariableLeafSources.size() != 0 && !pendingVariableLeafSources.ConstructThrough(count)) ||
            (pendingVariableFutureSources.size() != 0 && !pendingVariableFutureSources.ConstructThrough(count))) return false;
    }
    // Ordinary construction prepares the record; the actual private capture
    // prepares only the holder it needs before issuing its original loans.
    for (; originalSourceBackingPrefix < count; ++originalSourceBackingPrefix)
        if (!originalSourceSubmissions.PrepareRecordBacking(originalSourceBackingPrefix)) return false;
    // A full allowance still promises both capture paths without growth.
    // Include old holes on every retry, not just the newly constructed suffix.
    if (fullSourceCommandBacking)
        for (std::uint32_t slot = 0; slot < count; ++slot)
            if (!originalSinglePreparationHolders.Emplace(slot) ||
                !originalQueueSourcePreparationHolders.Emplace(slot) ||
                !originalSourceSubmissions.PrepareSlotBacking(slot)) return false;
    return true;
}

bool Engine::CaptureOriginalSingleSourcePreparation(const CommandRecord& originalHeader,
    const TimelineArmTable::PreparedCommitProof& originalArm,
    const VoicePool::PreparedCommitProof& originalVoice,
    std::span<const EffectPoolBank::PreparedCommitProof> originalEffects) noexcept {
    const auto arm = originalArm.OriginalPreparedToken();
    const auto render = originalVoice.OriginalPreparedHandle();
    if (originalArm.Owner() != &timelineArms || originalVoice.Owner() != &voices ||
        !arm.Valid() || arm.slot >= timelineArms.ConstructedRowCount() ||
        render == 0 || render != ((static_cast<std::uint64_t>(arm.renderGeneration) << 32) | arm.renderSlot)) return false;
    if (!originalSinglePreparationHolders.Emplace(arm.slot)) return false;
    auto& holder = originalSinglePreparationHolders[arm.slot];
    if (holder.source_.Valid() || holder.body_.Valid() ||
        (holder.receiver_ != nullptr && !holder.returned_)) return false;
    VoiceReleaseObserver physicalRelease{};
    if (!voices.CaptureReleaseObserver(render, &physicalRelease)) return false;
    if (!originalSourceSubmissions.CapturePreparedSource(originalHeader, originalArm,
            originalVoice, originalEffects, &holder.source_, &holder.body_)) return false;
    // Both outputs and their observer now belong to this genuine factory.
    // There is no fallible operation after issuance and before registration.
    holder.retirement_.Release();
    holder.privateBoundRetirement_.Release();
    holder.receiver_ = this;
    originalSingleSourcePreparationSeen = true;
    holder.arm_ = arm;
    holder.sourceIdentity_ = originalHeader.payload.play.sourceIdentity;
    holder.physicalRelease_ = physicalRelease;
    holder.returned_ = false;
    holder.singleIssued_ = false;
    holder.originalOccurrence_ = {};
    holder.originalMutation_ = {};
    holder.originalLedgerInput_ = {};
    return true;
}

bool Engine::BindPrivateInitialNativePageSourceStart(EnginePreparedTimelineVoiceStart& start,
    const TimelineArmReaderPin& reader, const FrontierGroupBinding& binding, AudioSliceLease& lease,
    const PreparedTransactionBatch& events, std::uint32_t requestIndex, std::uint32_t eventOrdinal,
    ArmGroupToken group) noexcept {
    auto* holder = OriginalSinglePreparationForArm(start.arm);
    if (holder == nullptr || start.prepared || start.commandCount == 0 ||
        start.commands[0].opcode != kOpcodePlay ||
        holder->sourceIdentity_ != start.commands[0].payload.play.sourceIdentity) return false;
    const TimelineArmTable::GroupedPublicationAfterInstallation* publication = nullptr;
    if (!originalSourceSubmissions.BindPrivatePageGroupSourceStart(holder->source_, holder->body_,
            preparedVoiceCommandBatchProof, reader, binding, lease, timelinePool, decisions, events,
            requestIndex, eventOrdinal, armGroups, group, &publication) || publication == nullptr ||
        (start.initialVariableReadUse.Valid() &&
         !variables.CanBindFixedTimelineReadUseOnset(start.initialVariableReadUse, *publication))) return false;
    if (start.initialVariableReadUse.Valid())
        variables.ApplyFixedTimelineReadUseOnset(start.initialVariableReadUse, *publication);
    return true;
}

bool Engine::BorrowOriginalSingleSourcePreparation(const OriginalSinglePreparationHolder& original,
    PreparedSingleCurrentOriginBundle::SourcePin* source,
    PreparedSingleCurrentOriginBundle::BodyPin* body) noexcept {
    if (source == nullptr || body == nullptr || source->Valid() || body->Valid() ||
        OriginalSinglePreparationForArm(original.arm_) != &original) return false;
    PreparedSingleCurrentOriginBundle::SourcePin sourceLoan;
    PreparedSingleCurrentOriginBundle::BodyPin bodyLoan;
    if (!original.source_.Borrow(&sourceLoan) || !original.body_.Borrow(&bodyLoan)) return false;
    *source = std::move(sourceLoan);
    *body = std::move(bodyLoan);
    return true;
}

bool Engine::CaptureOriginalQueueSourcePreparation(const CommandRecord& originalHeader,
    const TimelineArmTable::PreparedCommitProof& originalArm,
    const VoicePool::PreparedCommitProof& originalVoice,
    std::span<const EffectPoolBank::PreparedCommitProof> originalEffects,
    bool retainOriginalSingle, EngineOriginalQueueSourcePreparation** issued) noexcept {
    const auto arm = originalArm.OriginalPreparedToken();
    const auto render = originalVoice.OriginalPreparedHandle();
    if ((issued != nullptr && *issued != nullptr) ||
        originalArm.Owner() != &timelineArms || originalVoice.Owner() != &voices ||
        !arm.Valid() || arm.slot >= timelineArms.ConstructedRowCount() ||
        render == 0 || render != ((static_cast<std::uint64_t>(arm.renderGeneration) << 32) | arm.renderSlot)) return false;
    if (!originalQueueSourcePreparationHolders.Emplace(arm.slot)) return false;
    auto& holder = originalQueueSourcePreparationHolders[arm.slot];
    if (holder.source_.Valid() || holder.body_.Valid() || holder.compositeLedgerCommit_.Valid() ||
        holder.compositeLedgerOriginal_.Valid() ||
        (holder.receiver_ != nullptr && !holder.returned_)) return false;
    VoiceReleaseObserver physicalRelease{};
    if (!voices.CaptureReleaseObserver(render, &physicalRelease)) return false;
    if (retainOriginalSingle) {
        if (!CaptureOriginalSingleSourcePreparation(originalHeader, originalArm, originalVoice, originalEffects)) return false;
        auto* single = OriginalSinglePreparationForArm(arm);
        if (single == nullptr || !BorrowOriginalSingleSourcePreparation(*single, &holder.source_, &holder.body_)) return false;
    } else if (!originalSourceSubmissions.CapturePreparedSource(originalHeader, originalArm,
            originalVoice, originalEffects, &holder.source_, &holder.body_)) return false;
    holder.receiver_ = this;
    originalQueueSourcePreparationSeen = true;
    holder.arm_ = arm;
    holder.sourceIdentity_ = originalHeader.payload.play.sourceIdentity;
    holder.physicalRelease_ = physicalRelease;
    holder.returned_ = false;
    holder.compositeLedgerInput_ = {};
    if (issued != nullptr) *issued = &holder;
#if defined(HARKEN_TEST_CORE_INJECTION)
    if (originalQueueSourcePreparationHookForTest != nullptr)
        originalQueueSourcePreparationHookForTest(*this, holder, originalQueueSourcePreparationContextForTest);
#endif
    return true;
}

bool Engine::ReturnOriginalQueueSourcePreparationAfterPhysicalRelease(TimelineArmToken arm) noexcept {
    if (!arm.Valid() || !originalQueueSourcePreparationHolders.IsConstructed(arm.slot)) return true;
    auto& holder = originalQueueSourcePreparationHolders[arm.slot];
    if (holder.receiver_ == nullptr || !SameOriginalSingleArm(holder.arm_, arm)) return true;
    if (holder.receiver_ != this) return false;
    if (holder.returned_) return true;
    if (!holder.physicalRelease_.Valid() || !voices.ReleaseObserved(holder.physicalRelease_) ||
        OriginalQueueSourcePreparationForArm(arm) != &holder) return false;
    holder.Return();
    return true;
}
} // namespace harken
